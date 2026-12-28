// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>
#include <cstdlib>
#include <memory>
#include <utility>
#include <vector>

// For the access(X_OK) check on the staged bridge in McpPage.
#if !JUCE_WINDOWS && !JUCE_MAC
    #include <unistd.h>
#endif

#include "../../../api/remote_api_host.hpp"
#include "../../../api/remote_audit.hpp"
#include "../../../api/remote_clients.hpp"
#include "../../../audio/MidiBridge.hpp"
#include "../../panels/RemoteApiPopover.hpp"
#include "../../themes/ActiveTheme.hpp"
#include "../../themes/DialogLookAndFeel.hpp"
#include "../../themes/FontManager.hpp"
#include "SettingsSections.hpp"
#include "SettingsToolbar.hpp"
#include "core/AppPaths.hpp"
#include "core/Config.hpp"
#include "core/StringTable.hpp"
#include "core/TechnicalText.hpp"
#include "osc_app.hpp"
#include "ui/components/common/HelpText.hpp"
#include "ui/themes/SettingsLookAndFeel.hpp"

namespace magda {

namespace {

void styleLabel(juce::Label& label, float size = 12.0f) {
    label.setFont(FontManager::getInstance().getUIFont(size));
    label.setColour(juce::Label::textColourId, ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY));
    label.setJustificationType(juce::Justification::centredLeft);
}

/**
 * @brief One sentence, wrapped into `//` lines for a JSON snippet the user pastes.
 *
 * The English text used to be three hand-wrapped comment lines in the source.
 * A translator gets one sentence and no way to know where the line breaks
 * belong, so the wrapping happens here instead. A language that does not put
 * spaces between words falls out as a single long line, which is still valid
 * where this lands.
 */
juce::String commentBlock(const juce::String& sentence) {
    constexpr int kWrapColumn = 68;

    juce::String out;
    juce::String line;
    // Split on any whitespace, not just spaces: a translation that arrives with
    // its own line breaks would otherwise put one inside a token and emit a
    // continuation line with no `//` in front of it, which is no longer JSON.
    for (const auto& word : juce::StringArray::fromTokens(sentence, " \n\t", {})) {
        if (word.isEmpty())
            continue;
        if (line.isNotEmpty() && line.length() + 1 + word.length() > kWrapColumn) {
            out << "// " << line << "\n";
            line.clear();
        }
        line << (line.isEmpty() ? "" : " ") << word;
    }
    if (line.isNotEmpty())
        out << "// " << line << "\n";
    return out;
}

/** @brief A boxed, read-only block of text with its caption and buttons in a header. */
class CodeBox : public juce::Component {
  public:
    static constexpr int kHeaderHeight = 34;

    CodeBox() {
        caption_.setFont(FontManager::getInstance().getUIFont(12.5f));
        caption_.setColour(juce::Label::textColourId,
                           ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY));
        addAndMakeVisible(caption_);

        text_.setMultiLine(true, true);
        text_.setReadOnly(true);
        text_.setScrollbarsShown(false);
        text_.setCaretVisible(false);
        text_.setFont(FontManager::getInstance().getMonoFont(11.5f));
        text_.setColour(juce::TextEditor::backgroundColourId, juce::Colours::transparentBlack);
        text_.setColour(juce::TextEditor::outlineColourId, juce::Colours::transparentBlack);
        text_.setColour(juce::TextEditor::focusedOutlineColourId, juce::Colours::transparentBlack);
        text_.setColour(juce::TextEditor::textColourId,
                        ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY));
        addAndMakeVisible(text_);
    }

    void setCaption(const juce::String& caption) {
        caption_.setText(caption, juce::dontSendNotification);
    }
    void setText(const juce::String& text) {
        if (text != text_.getText())
            text_.setText(text, juce::dontSendNotification);
    }
    juce::String getText() const {
        return text_.getText();
    }
    void addButton(juce::TextButton& button) {
        buttons_.push_back(&button);
        addAndMakeVisible(button);
    }

    void paint(juce::Graphics& g) override {
        const auto box = getLocalBounds().toFloat().reduced(0.5f);
        g.setColour(ActiveTheme::getBackgroundColour());
        g.fillRoundedRectangle(box, 6.0f);
        g.setColour(ActiveTheme::getBorderColour());
        g.drawRoundedRectangle(box, 6.0f, 1.0f);
        g.fillRect(1, kHeaderHeight, getWidth() - 2, 1);
    }

    void resized() override {
        auto header = getLocalBounds().removeFromTop(kHeaderHeight).reduced(8, 3);
        for (auto it = buttons_.rbegin(); it != buttons_.rend(); ++it) {
            const int w = juce::GlyphArrangement::getStringWidthInt(
                              FontManager::getInstance().getUIFont(13.5f), (*it)->getButtonText()) +
                          28;
            (*it)->setBounds(header.removeFromRight(w));
            header.removeFromRight(4);
        }
        caption_.setBounds(header.withTrimmedLeft(2));
        text_.setBounds(getLocalBounds().withTrimmedTop(kHeaderHeight + 1).reduced(8, 6));
    }

  private:
    juce::Label caption_;
    juce::TextEditor text_;
    std::vector<juce::TextButton*> buttons_;
};

/// A home-relative path, as the mock shows it: ~/Library/... rather than /Users/name/...
juce::String shortenedPath(const juce::File& file) {
    const auto home =
        juce::File::getSpecialLocation(juce::File::userHomeDirectory).getFullPathName();
    const auto path = file.getFullPathName();
    return path.startsWith(home) ? "~" + path.substring(home.length()) : path;
}

}  // namespace
// ============================================================================
// TransportPage — the shape both remote transports share (#2142)
//
// MCP and the WebSocket are two listeners, each with its own port, its own
// credential, and its own switch. What a user does with either is the same
// though: turn it on, see whether it came up, copy the thing a client needs,
// and occasionally throw the credential away. So the widgets and the layout
// live here and the two subclasses supply only what differs — the status
// sentence and the text in the copyable field.
//
// Everything reads live state through `activeHost()` on a one-second tick
// rather than on notifications. Starting a listener is not instantaneous and
// the port is only known once bound, so a slow poll keeps the status honest
// without polling hard at something that changes twice a session.
// ============================================================================

class TransportPage : public juce::Component, private juce::Timer {
  public:
    TransportPage(magda::remote::Transport transport, juce::String keyPrefix)
        : transport_(transport), keyPrefix_(std::move(keyPrefix)) {
        titleLabel_.setText(
            named("enable").replace("{1}", magda::technicalText(magda::TechnicalTextToken::Api)),
            juce::dontSendNotification);
        styleLabel(titleLabel_, 13.0f);
        addAndMakeVisible(titleLabel_);

        blurbLabel_.setFont(FontManager::getInstance().getUIFont(11.5f));
        blurbLabel_.setColour(juce::Label::textColourId,
                              ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
        blurbLabel_.setJustificationType(juce::Justification::topLeft);
        blurbLabel_.setBorderSize({});
        blurbLabel_.setText(named("blurb"), juce::dontSendNotification);
        addAndMakeVisible(blurbLabel_);

        // Applied on the spot: this toggle owns a socket, and one that leaves it
        // in the opposite state to what the checkbox shows is worse than no
        // feedback at all. Only this transport is touched — the other one keeps
        // listening, and its clients never notice.
        enableToggle_.onClick = [this]() { applyEnabled(enableToggle_.getToggleState()); };
        addAndMakeVisible(enableToggle_);

        // Rotation is not a routine action, so it asks first and says what it
        // costs. Every client connected over *this* transport was admitted by
        // the credential being thrown away, so every one of them is dropped — a
        // well-behaved client re-reads the discovery record and reconnects on
        // its own, but a user who pressed this by accident would otherwise
        // watch their session silently disconnect with no explanation.
        rotateButton_.setButtonText(tr("connections.rotate"));
        rotateButton_.setTooltip(tr("connections.rotate.tooltip"));
        rotateButton_.onClick = [this]() { confirmRotate(); };
        addAndMakeVisible(rotateButton_);

        field_.setCaption(named("field_caption"));
        field_.addButton(copyButton_);
        addAndMakeVisible(field_);

        copyButton_.setButtonText(tr("connections.copy"));
        copyButton_.onClick = [this]() {
            juce::SystemClipboard::copyTextToClipboard(field_.getText());
            copyButton_.setButtonText(tr("connections.copied"));
            // Back to "Copy" on the next refresh tick, so the confirmation is
            // visible without a second timer to manage.
            copiedAt_ = juce::Time::getCurrentTime();
        };

        hintLabel_.setFont(FontManager::getInstance().getUIFont(11.5f));
        hintLabel_.setColour(juce::Label::textColourId,
                             ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
        hintLabel_.setJustificationType(juce::Justification::topLeft);
        hintLabel_.setBorderSize({});
        hintLabel_.setText(
            named("hint").replace("{1}", magda::technicalText(magda::TechnicalTextToken::Magda)),
            juce::dontSendNotification);
        addAndMakeVisible(hintLabel_);

        enableToggle_.setToggleState(enabledInConfig(), juce::dontSendNotification);
    }

    ~TransportPage() override {
        stopTimer();
    }

    juce::Component& getToolbar() {
        return status_;
    }

    void resized() override {
        auto bounds = getLocalBounds().reduced(0, 8);

        auto row = bounds.removeFromTop(58);
        rowRule_ = row.getBottom() - 1;
        enableToggle_.setBounds(row.removeFromRight(36).withSizeKeepingCentre(36, 22));
        row.removeFromRight(10);
        const int rotateW =
            juce::GlyphArrangement::getStringWidthInt(FontManager::getInstance().getUIFont(13.5f),
                                                      rotateButton_.getButtonText()) +
            28;
        rotateButton_.setBounds(row.removeFromRight(rotateW).withSizeKeepingCentre(rotateW, 30));
        row.removeFromRight(16);
        titleLabel_.setBounds(row.removeFromTop(26).withTrimmedTop(6));
        blurbLabel_.setBounds(row);
        bounds.removeFromTop(14);

        field_.setBounds(bounds.removeFromTop(fieldHeight()));
        bounds.removeFromTop(10);
        if (auto* second = secondBox()) {
            second->setBounds(bounds.removeFromTop(CodeBox::kHeaderHeight + 34));
            bounds.removeFromTop(10);
        }
        hintLabel_.setBounds(bounds.removeFromTop(56));
    }

    void paint(juce::Graphics& g) override {
        g.setColour(ActiveTheme::getBorderColour().withMultipliedAlpha(0.6f));
        g.fillRect(0, rowRule_, getWidth(), 1);
    }

  protected:
    /**
     * @brief Start refreshing. The last thing every subclass constructor does.
     *
     * Not folded into this constructor: it drives `fieldText`, which is pure
     * virtual, and calling it before the subclass exists would dispatch to
     * nothing.
     */
    void beginRefreshing() {
        refresh();
        startTimer(1000);
    }

    /// What goes in the copyable field, and whether there is anything worth
    /// copying — false greys the button out rather than handing over a
    /// placeholder.
    virtual juce::String fieldText(bool running, bool& copyable) const = 0;

    /// The field's height: a config snippet needs lines, a URL one.
    virtual int fieldHeight() const {
        return CodeBox::kHeaderHeight + 34;
    }

    /// A second box under the field, or nothing.
    virtual CodeBox* secondBox() {
        return nullptr;
    }

    /// Called on each refresh tick, for whatever a subclass shows besides the field.
    virtual void refreshExtra(bool running) {
        juce::ignoreUnused(running);
    }

    /// This transport's port, or 0.
    int port() const {
        auto* host = magda::remote::activeHost();
        if (host == nullptr)
            return 0;
        return transport_ == magda::remote::Transport::WebSocket ? host->boundPort()
                                                                 : host->mcpPort();
    }

    /// A `connections.<prefix>.<leaf>` string.
    juce::String key(const char* leaf) const {
        return tr("connections." + keyPrefix_ + "." + leaf);
    }

    /// The same, with this transport's name substituted for `{0}`.
    ///
    /// "MCP" and "WebSocket" are product names, not words to translate, so no
    /// string spells either of them: they arrive through `technicalText` like
    /// every other technical term. A string that names a second such term uses
    /// `{1}` and substitutes it at its own call site, since which term that is
    /// differs between the two transports.
    juce::String named(const char* leaf) const {
        return key(leaf).replace("{0}", displayName());
    }

    /// This transport's name, as it is written in every language.
    juce::String displayName() const {
        return magda::technicalText(transport_ == magda::remote::Transport::WebSocket
                                        ? magda::TechnicalTextToken::WebSocket
                                        : magda::TechnicalTextToken::Mcp);
    }

  private:
    bool enabledInConfig() const {
        const auto& config = magda::Config::getInstance();
        return transport_ == magda::remote::Transport::WebSocket
                   ? config.getRemoteApiWebSocketEnabled()
                   : config.getRemoteApiMcpEnabled();
    }

    bool isRunning() const {
        auto* host = magda::remote::activeHost();
        return host != nullptr && host->isRunning(transport_);
    }

    void timerCallback() override {
        if (copiedAt_ != juce::Time() &&
            juce::Time::getCurrentTime().toMilliseconds() - copiedAt_.toMilliseconds() > 1200) {
            copyButton_.setButtonText(tr("connections.copy"));
            copiedAt_ = juce::Time();
        }
        refresh();
    }

    void applyEnabled(bool enabled) {
        auto& config = magda::Config::getInstance();
        if (transport_ == magda::remote::Transport::WebSocket)
            config.setRemoteApiWebSocketEnabled(enabled);
        else
            config.setRemoteApiMcpEnabled(enabled);
        config.save();

        // Absent in the headless CLI and in tests. The config is still written,
        // so the next launch honours it — there is simply no live listener here
        // to reconcile.
        if (auto* host = magda::remote::activeHost()) {
            if (enabled)
                host->startTransport(transport_);
            else
                host->stopTransport(transport_);
        }
        refresh();
    }

    /// How many clients this rotation would drop. Per transport, because that is
    /// all it drops.
    int connectedHere() const {
        auto* host = magda::remote::activeHost();
        if (host == nullptr)
            return 0;

        const juce::String name = transport_ == magda::remote::Transport::WebSocket
                                      ? magda::remote::TRANSPORT_WEBSOCKET
                                      : magda::remote::TRANSPORT_MCP;
        int count = 0;
        for (const auto& connection : host->clients().connections())
            if (connection.transport == name)
                ++count;
        return count;
    }

    void confirmRotate() {
        if (!isRunning())
            return;

        const auto transportName = displayName();
        const auto connected = connectedHere();
        auto message = tr("connections.rotate_message").replace("{0}", transportName);
        if (connected > 0) {
            // Singular and plural as separate keys rather than one string with a
            // count in it: a language whose plural rules are not English's has
            // no way to recover the distinction from "{0} clients".
            message += " " + (connected == 1 ? tr("connections.rotate_one_connected")
                                             : tr("connections.rotate_many_connected")
                                                   .replace("{0}", juce::String(connected)));
        }
        message += " " + tr("connections.rotate_reconnect");

        juce::Component::SafePointer<TransportPage> safeThis(this);
        juce::AlertWindow::showAsync(
            juce::MessageBoxOptions()
                .withIconType(juce::MessageBoxIconType::QuestionIcon)
                .withTitle(tr("connections.rotate_title").replace("{0}", transportName))
                .withMessage(message)
                .withButton(tr("connections.rotate_confirm"), 1)
                .withButton(tr("connections.rotate_cancel"), 0),
            [safeThis](int result) {
                if (result != 1 || safeThis == nullptr)
                    return;
                // Re-fetched rather than captured: this callback runs after the
                // dialog returns, and the host can be gone by then — the user
                // may have switched the transport off while the box was up.
                if (auto* live = magda::remote::activeHost())
                    live->rotateToken(safeThis->transport_);
                safeThis->refresh();
            });
    }

    void refresh() {
        const auto running = isRunning();
        const auto enabled = enabledInConfig();

        // Enabled and not listening: at startup "not up yet", a second later a
        // taken port, the one failure a user can act on.
        if (running)
            status_.setStatus("127.0.0.1:" + juce::String(port()), true);
        else
            status_.setStatus(key(enabled ? "status_enabled" : "status_off"), false);

        bool copyable = false;
        const auto text = fieldText(running, copyable);
        field_.setText(text);
        copyButton_.setEnabled(copyable);
        refreshExtra(running);

        // Nothing to rotate when nothing is listening: there is no live
        // credential, and minting one would publish a record for a closed port.
        rotateButton_.setEnabled(running);
    }

    const magda::remote::Transport transport_;
    const juce::String keyPrefix_;

    SettingsStatusBadge status_;
    juce::Label titleLabel_;
    juce::Label blurbLabel_;
    juce::ToggleButton enableToggle_;
    juce::TextButton rotateButton_;
    CodeBox field_;
    juce::TextButton copyButton_;
    juce::Label hintLabel_;
    juce::Time copiedAt_;
    int rowRule_ = 0;
};

// ============================================================================
// McpPage — the endpoint an AI host connects to (#1856, #1858)
//
// The config snippet is composed from the running install rather than
// documented, because the one thing a user cannot look up is where their own
// copy of the bridge lives.
// ============================================================================

class McpPage : public TransportPage {
  public:
    McpPage() : TransportPage(magda::remote::Transport::Mcp, "mcp") {
        beginRefreshing();
    }

  private:
    int fieldHeight() const override {
        return CodeBox::kHeaderHeight + 150;
    }

    /**
     * @brief Where this install's bridge lives.
     *
     * A user pastes whatever this returns into their MCP host's config, so the
     * requirement is stronger than "find the binary": the path has to still be
     * valid tomorrow, in another process, with MAGDA closed. Two of the three
     * platforms cannot meet that with the copy staged beside MAGDA, and each
     * fails differently — see the branches below.
     *
     * `appBundle` is only good enough for the fallbacks. `currentApplicationFile`
     * returns the `.app` itself on macOS, so its parent is `/Applications` rather
     * than the directory holding the binary; on Linux it resolves through
     * `dladdr` to argv[0], which under an AppImage is the outer launcher. Where
     * the real binary's directory is what's wanted, `paths::executableDir()`
     * handles both.
     *
     * A plausible-but-wrong path is the worst outcome available here: it fails
     * at launch, inside another application, with no hint of where it came from.
     * Every branch returns something that exists or nothing at all.
     */
    static juce::File bridgeExecutable() {
        const auto appBundle = juce::File::getSpecialLocation(juce::File::currentApplicationFile);

#if JUCE_MAC
        // Installed: /Applications/MAGDA.app/Contents/MacOS/magda-mcp
        if (const auto bundled = appBundle.getChildFile("Contents/MacOS/magda-mcp");
            bundled.existsAsFile())
            return bundled;
        // Unbundled, as a console or test build produces.
        return appBundle.getParentDirectory().getChildFile("magda-mcp");
#elif JUCE_WINDOWS
        // Installed under %ProgramData%, deliberately not beside MAGDA.exe. The
        // default install path is C:\Program Files\MAGDA, and an MCP host that
        // splits its configured command on whitespace rather than taking an argv
        // array turns that space into two broken arguments. %ProgramData% is a
        // fixed name on every supported Windows and carries no user name, so it
        // is space-free whoever is logged in.
        if (const auto installed = commonDataBridge(); installed.existsAsFile())
            return installed;
        // A build tree, where the bridge is staged beside the host binary.
        return appBundle.getParentDirectory().getChildFile("magda-mcp.exe");
#else
        // Inside an AppImage the bridge is present, but only at a /tmp/.mount_…
        // path: torn down when MAGDA exits, and named differently every launch.
        // An MCP host stores an absolute path and runs it on its own schedule,
        // so that path is worthless to it. Stage a copy that outlives the mount.
        if (isRunningFromAppImage())
            return stagedBridgeExecutable();

        // `paths::executableDir()` resolves /proc/self/exe rather than argv[0],
        // which is what an ordinary install needs and what a build tree gets too.
        if (const auto sibling = paths::executableDir().getChildFile("magda-mcp");
            sibling.existsAsFile())
            return sibling;
        return appBundle.getParentDirectory().getChildFile("magda-mcp");
#endif
    }

#if JUCE_WINDOWS
    /// Where the installer puts the bridge: `commonApplicationDataDirectory` is
    /// %ProgramData%, and `magda-installer.nsi` writes `MAGDA\bin` under it.
    static juce::File commonDataBridge() {
        return juce::File::getSpecialLocation(juce::File::commonApplicationDataDirectory)
            .getChildFile("MAGDA")
            .getChildFile("bin")
            .getChildFile("magda-mcp.exe");
    }
#endif

#if !JUCE_WINDOWS && !JUCE_MAC
    /// The type-2 AppImage runtime exports both of these; neither is set for an
    /// ordinary install.
    static bool isRunningFromAppImage() {
        return std::getenv("APPIMAGE") != nullptr || std::getenv("APPDIR") != nullptr;
    }

    /// Whether this process could actually exec the file. `juce::File` can set
    /// the execute bit but not ask about it, and the question here is the
    /// effective one — owner, group, and mode together — which is what
    /// `access(2)` answers.
    static bool isExecutable(const juce::File& file) {
        return ::access(file.getFullPathName().toRawUTF8(), X_OK) == 0;
    }

    /**
     * @brief The AppImage's bridge, copied to a path that outlives the mount.
     *
     * `dataDir()` is the natural home. It already outlives any one run, and the
     * bridge resolves it independently — `MAGDA_DATA_DIR`, then `config.json`,
     * then the OS default — to find the discovery record. A copy sitting there
     * is no further from MAGDA than one sitting beside it.
     *
     * Re-staged whenever the copy no longer matches the binary in the mount, so
     * upgrading the AppImage upgrades the bridge without the user having to know
     * a copy was ever made. Size plus modification time identifies the build —
     * the squashfs carries the build's timestamps, so a rebuild moves both — and
     * the execute bit is checked alongside them, because a copy that is the
     * right build but no longer runnable is no more use than a stale one.
     *
     * Returns {} if the copy cannot be made, which the page renders as its
     * "point this somewhere yourself" fallback rather than a path that will not
     * run.
     *
     * Done once per session. `fieldText()` runs on a one-second timer for as
     * long as the page is open, and a data dir that cannot be written to would
     * otherwise mean a failed multi-megabyte copy every tick — on the message
     * thread. A stage that did not work now will not work a second from now.
     * (This also pins the answer if the data dir is repointed in Preferences,
     * which already needs a restart to take full effect.)
     */
    static juce::File stagedBridgeExecutable() {
        static const juce::File staged = stageBridgeOutOfAppImage();
        return staged;
    }

    static juce::File stageBridgeOutOfAppImage() {
        const auto source = paths::executableDir().getChildFile("magda-mcp");
        if (!source.existsAsFile())
            return {};

        const auto staged = paths::dataDir().getChildFile("bin").getChildFile("magda-mcp");

        // Size and mtime say it is the right build; the execute bit says a host
        // can actually launch it. A restored backup, an rsync without -p, or a
        // move across filesystems can preserve the first two and drop the third,
        // and publishing a path that cannot be executed fails inside the host
        // with nothing pointing back here. Repair the bit if it is ours to
        // repair, and re-stage from scratch if it is not.
        if (staged.existsAsFile() && staged.getSize() == source.getSize() &&
            staged.getLastModificationTime() == source.getLastModificationTime() &&
            (isExecutable(staged) || staged.setExecutePermission(true)))
            return staged;

        if (!staged.getParentDirectory().createDirectory())
            return {};

        // Build the replacement beside the destination, then rename over it.
        // JUCE's POSIX copy deletes the destination before it starts writing, so
        // copying straight onto `staged` would throw away a working bridge to
        // make room for one that might not finish — and that path is the one
        // every already-configured host has been told to launch. rename(2)
        // within a directory is atomic, so a host starting mid-upgrade gets
        // either the old bridge or the new one, never a partial file.
        const auto incoming = staged.getSiblingFile("magda-mcp.incoming").getNonexistentSibling();

        // The copy is a stream copy into a fresh file, so it carries neither the
        // execute bit nor the timestamp and both have to be put back: the first
        // to run at all, the second so the next launch can tell this copy from
        // the one a newer AppImage would bring.
        if (!source.copyFileTo(incoming) || !incoming.setExecutePermission(true) ||
            !incoming.moveFileTo(staged)) {
            incoming.deleteFile();
            return {};
        }

        // Best-effort, and deliberately not a reason to fail: a filesystem that
        // will not take a timestamp costs a re-stage on each launch, which is
        // wasteful but works. Failing here would leave the user with no bridge
        // at all over a field that only feeds the freshness check.
        staged.setLastModificationTime(source.getLastModificationTime());

        return staged;
    }
#endif

    juce::String fieldText(bool /*running*/, bool& copyable) const override {
        const auto bridge = bridgeExecutable();
        const auto haveBridge = bridge != juce::File() && bridge.existsAsFile();

        // Named as it will be typed, JSON-escaped so a Windows path's
        // backslashes survive being pasted.
        auto* server = new juce::DynamicObject();
        server->setProperty(
            "command",
            haveBridge ? bridge.getFullPathName()
                       : "/path/to/" + magda::technicalText(magda::TechnicalTextToken::MagdaMcp));
        auto* servers = new juce::DynamicObject();
        servers->setProperty("magda", juce::var(server));
        auto* root = new juce::DynamicObject();
        root->setProperty("mcpServers", juce::var(servers));

        auto snippet = juce::JSON::toString(juce::var(root), false);
        if (!haveBridge) {
            // A wrong path is worse than an obvious placeholder: it fails inside
            // another application, at launch, with nothing pointing back here.
            snippet =
                commentBlock(
                    key("bridge_missing")
                        .replace("{0}", magda::technicalText(magda::TechnicalTextToken::MagdaMcp))
                        .replace("{1}", magda::technicalText(magda::TechnicalTextToken::Magda))) +
                snippet;
        }

        // Nothing worth copying when the path is a placeholder.
        copyable = haveBridge;
        return snippet;
    }
};

// ============================================================================
// WebSocketPage — the socket a script or a control surface connects to
//
// The transport the remote API had first, and the one that had no page of its
// own while the feature was filed under AI: everything here was reachable only
// by finding the discovery record and reading it by hand.
//
// What it publishes is the URL, not the token. The token changes every run and
// is written to an owner-only file precisely so it never has to be copied
// around; a client reads it there. Showing it would invite pasting it into
// something that outlives the run it belongs to.
// ============================================================================

class WebSocketPage : public TransportPage {
  public:
    WebSocketPage() : TransportPage(magda::remote::Transport::WebSocket, "ws") {
        setUpTokenBox();
        beginRefreshing();
    }

  private:
    juce::String fieldText(bool running, bool& copyable) const override {
        if (!running) {
            copyable = false;
            return key("url_pending");
        }

        copyable = true;
        return "ws://127.0.0.1:" + juce::String(port()) + "/rpc?client=my-tool";
    }

    // The record, not the token: it is regenerated every run, so the path is
    // the durable thing and the credential inside it is not.
    CodeBox* secondBox() override {
        return &tokenBox_;
    }

    void refreshExtra(bool running) override {
        auto* host = magda::remote::activeHost();
        tokenFile_ = running && host != nullptr ? host->tokenFile() : juce::File();
        tokenBox_.setText(tokenFile_ == juce::File() ? key("url_pending")
                                                     : shortenedPath(tokenFile_));
        revealButton_.setEnabled(tokenFile_.existsAsFile());
        copyPathButton_.setEnabled(tokenFile_ != juce::File());
    }

    void setUpTokenBox() {
        tokenBox_.setCaption(key("token_caption"));
        revealButton_.setButtonText(tr("connections.reveal"));
        revealButton_.onClick = [this] { tokenFile_.revealToUser(); };
        tokenBox_.addButton(revealButton_);
        copyPathButton_.setButtonText(tr("connections.copy_path"));
        copyPathButton_.onClick = [this] {
            juce::SystemClipboard::copyTextToClipboard(tokenFile_.getFullPathName());
        };
        tokenBox_.addButton(copyPathButton_);
        addAndMakeVisible(tokenBox_);
    }

    CodeBox tokenBox_;
    juce::TextButton revealButton_;
    juce::TextButton copyPathButton_;
    juce::File tokenFile_;
};

// ============================================================================
// RemoteClientsPage — who may do what, and what they have done (#1860)
//
// The permission model is only worth having if the user can see and change it,
// and this is the only place that is true. Two halves: a row per client MAGDA
// has heard from, with a checkbox per scope; and a tail of the audit log
// underneath, so "why did my assistant say it could not do that" has an answer
// on the same screen as the checkbox that fixes it.
//
// Everything here reads live state through `activeHost()` and refreshes on a
// timer rather than on notifications, because the things it displays change on
// transport threads and a UI that repainted from those would need a hop per
// event for no benefit at one second's resolution.
// ============================================================================

/// The client grid's columns: the name takes what the scopes and actions leave.
struct ClientColumns {
    // Six scopes and the actions fit the 760 px minimum window (#3623).
    static constexpr int kScopeWidth = 60;
    static constexpr int kActionsWidth = 130;

    static juce::Rectangle<int> scope(juce::Rectangle<int> row, std::size_t index) {
        const auto count = static_cast<int>(magda::remote::allScopeValues().size());
        const int scopesX = row.getRight() - kActionsWidth - count * kScopeWidth;
        return {scopesX + static_cast<int>(index) * kScopeWidth, row.getY(), kScopeWidth,
                row.getHeight()};
    }
    static juce::Rectangle<int> name(juce::Rectangle<int> row) {
        return row.withRight(scope(row, 0).getX() - 8);
    }
    static juce::Rectangle<int> actions(juce::Rectangle<int> row) {
        return row.removeFromRight(kActionsWidth);
    }
};

/// The audit tail, newest first, as rows of time, client and what happened.
class ActivityList : public juce::Component {
  public:
    static constexpr int kRowHeight = 24;

    void setEntries(std::vector<magda::remote::AuditEntry> entries) {
        entries_ = std::move(entries);
        setSize(getWidth(), static_cast<int>(entries_.size()) * kRowHeight);
        repaint();
    }

    void paint(juce::Graphics& g) override {
        int y = 0;
        for (const auto& entry : entries_) {
            auto row = juce::Rectangle<int>(0, y, getWidth(), kRowHeight);
            g.setColour(ActiveTheme::getBorderColour().withMultipliedAlpha(0.6f));
            g.fillRect(row.removeFromBottom(1));
            g.setFont(FontManager::getInstance().getMonoFont(11.0f));
            g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_DIM));
            g.drawText(juce::Time(entry.timestampMs).toString(false, true, true, true),
                       row.removeFromLeft(80), juce::Justification::centredLeft);
            g.setFont(FontManager::getInstance().getUIFont(12.0f));
            g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY));
            g.drawText(entry.client, row.removeFromLeft(juce::jmin(220, row.getWidth() / 3)),
                       juce::Justification::centredLeft, true);
            auto what = entry.operation;
            if (entry.outcome != magda::remote::AuditOutcome::Ok)
                what << "  " << magda::remote::toString(entry.outcome);
            if (entry.detail.isNotEmpty())
                what << " (" << entry.detail << ")";
            g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
            g.drawText(what, row, juce::Justification::centredLeft, true);
            y += kRowHeight;
        }
    }

  private:
    std::vector<magda::remote::AuditEntry> entries_;
};

class RemoteClientsPage : public juce::Component, private juce::Timer {
  public:
    RemoteClientsPage() {
        forgetDisconnectedButton_.setButtonText(tr("connections.clients.forget_disconnected"));
        forgetDisconnectedButton_.onClick = [this] { forgetDisconnected(); };
        toolbar_.addButton(forgetDisconnectedButton_);

        clientsHeader_.setText(tr("connections.clients.client"), juce::dontSendNotification);
        daw::ui::SettingsLookAndFeel::markSectionHeader(clientsHeader_);
        addAndMakeVisible(clientsHeader_);

        blurbLabel_.setFont(FontManager::getInstance().getUIFont(12.0f));
        blurbLabel_.setColour(juce::Label::textColourId,
                              ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
        blurbLabel_.setBorderSize({});
        blurbLabel_.setJustificationType(juce::Justification::topLeft);
        blurbLabel_.setText(tr("connections.clients.blurb"), juce::dontSendNotification);
        addAndMakeVisible(blurbLabel_);

        clientsViewport_.setViewedComponent(&clientsHolder_, false);
        clientsViewport_.setScrollBarsShown(true, false);
        addAndMakeVisible(clientsViewport_);

        emptyLabel_.setFont(FontManager::getInstance().getUIFont(11.0f));
        emptyLabel_.setColour(juce::Label::textColourId,
                              ActiveTheme::getColour(ActiveTheme::TEXT_DIM));
        emptyLabel_.setJustificationType(juce::Justification::centred);
        emptyLabel_.setText(tr("connections.clients.none"), juce::dontSendNotification);
        addAndMakeVisible(emptyLabel_);

        activityCaption_.setText(tr("connections.clients.activity"), juce::dontSendNotification);
        daw::ui::SettingsLookAndFeel::markSectionHeader(activityCaption_);
        addAndMakeVisible(activityCaption_);

        activityViewport_.setViewedComponent(&activityList_, false);
        activityViewport_.setScrollBarsShown(true, false);
        addAndMakeVisible(activityViewport_);

        rebuild();
        startTimer(1000);
    }

    ~RemoteClientsPage() override {
        stopTimer();
    }

    juce::Component& getToolbar() {
        return toolbar_;
    }

    void resized() override {
        auto bounds = getLocalBounds().reduced(0, 8);
        blurbLabel_.setBounds(bounds.removeFromTop(50));
        bounds.removeFromTop(8);

        // The activity tail takes a fixed share off the bottom; the client list
        // gets whatever is left, which is the part that grows with use.
        auto activity = bounds.removeFromBottom(juce::jmin(150, bounds.getHeight() / 2));
        activityViewport_.setBounds(activity);
        activityList_.setSize(activity.getWidth() - activityViewport_.getScrollBarThickness(),
                              activityList_.getHeight());
        activityCaption_.setBounds(bounds.removeFromBottom(30));
        bounds.removeFromBottom(12);

        headerRow_ = bounds.removeFromTop(36);
        clientsHeader_.setBounds(headerRow_);
        clientsViewport_.setBounds(bounds);
        emptyLabel_.setBounds(bounds);
        layoutRows();
    }

    // The scope names over their columns, on the header's rule.
    void paintOverChildren(juce::Graphics& g) override {
        g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
        g.setFont(FontManager::getInstance().getUIFontMedium(11.0f).withExtraKerningFactor(0.08f));
        const auto row = headerRow_.withTrimmedRight(clientsViewport_.getScrollBarThickness())
                             .withTrimmedBottom(6);
        const auto& scopes = magda::remote::allScopeValues();
        // A hyphenated name takes two lines, so the narrow columns hold it whole.
        for (std::size_t i = 0; i < scopes.size(); ++i)
            g.drawFittedText(magda::remote::scopeName(scopes[i]).toUpperCase().replace("-", "\n"),
                             ClientColumns::scope(row, i), juce::Justification::centredBottom, 2,
                             0.85f);
    }

  private:
    /// One client: its name, whether it is connected, a checkbox per scope, and
    /// a line per open connection with its own disconnect (#3625).
    class ClientRow : public juce::Component {
      public:
        static constexpr int HEIGHT = 46;
        static constexpr int LINE_HEIGHT = 22;

        explicit ClientRow(juce::String clientName) : name_(std::move(clientName)) {
            nameLabel_.setText(name_, juce::dontSendNotification);
            nameLabel_.setFont(FontManager::getInstance().getUIFont(13.0f));
            nameLabel_.setBorderSize({});
            nameLabel_.setColour(juce::Label::textColourId,
                                 ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY));
            addAndMakeVisible(nameLabel_);

            statusLabel_.setFont(FontManager::getInstance().getUIFont(11.0f));
            statusLabel_.setBorderSize({});
            statusLabel_.setColour(juce::Label::textColourId,
                                   ActiveTheme::getColour(ActiveTheme::TEXT_DIM));
            addAndMakeVisible(statusLabel_);

            for (const auto scope : magda::remote::allScopeValues()) {
                auto toggle = std::make_unique<juce::ToggleButton>();
                // Not translated, deliberately. These are the wire names: the
                // same tokens appear in the API docs, in a client's own error
                // handling, and in the activity tail below as `tracks.create
                // denied (edit)`. A translated checkbox beside an untranslated
                // refusal would break the one link this page exists to make.
                // The name is the column header; the wire name stays the tooltip.
                toggle->setTooltip(magda::remote::scopeName(scope));
                daw::ui::SettingsLookAndFeel::markCheckBox(*toggle);
                // `read` is what being admitted means, so it is shown ticked
                // and cannot be cleared — a row granting nothing at all would
                // be indistinguishable from a client that was never granted,
                // while still being one that can connect.
                if (scope == magda::remote::Scope::Read) {
                    toggle->setToggleState(true, juce::dontSendNotification);
                    toggle->setEnabled(false);
                } else {
                    toggle->onClick = [this]() { commitScopes(); };
                }
                addAndMakeVisible(*toggle);
                toggles_.push_back(std::move(toggle));
            }

            disconnectButton_.setButtonText(tr("connections.clients.disconnect"));
            daw::ui::SettingsLookAndFeel::markLinkButton(disconnectButton_);
            disconnectButton_.onClick = [this]() {
                if (auto* host = magda::remote::activeHost())
                    host->clients().disconnectClient(name_);
            };
            addAndMakeVisible(disconnectButton_);

            forgetButton_.setButtonText(tr("connections.clients.forget"));
            daw::ui::SettingsLookAndFeel::markLinkButton(forgetButton_);
            forgetButton_.onClick = [this]() {
                if (auto* host = magda::remote::activeHost())
                    host->clients().forget(name_);
            };
            addAndMakeVisible(forgetButton_);
        }

        const juce::String& clientName() const {
            return name_;
        }

        int preferredHeight() const {
            return lines_.empty() ? HEIGHT
                                  : HEIGHT + static_cast<int>(lines_.size()) * LINE_HEIGHT + 4;
        }

        /// Push current state in. Called every tick, so it must not fight the
        /// user: a toggle is only written when it actually differs. Returns true
        /// when the row's height changed.
        bool update(magda::remote::ScopeSet scopes,
                    const std::vector<magda::remote::ConnectedClient>& connections,
                    bool recentlyStateless) {
            juce::StringArray transportNames;
            for (const auto& connection : connections)
                transportNames.addIfNotAlreadyThere(connection.transport);
            if (recentlyStateless)
                transportNames.addIfNotAlreadyThere(magda::remote::TRANSPORT_MCP);
            const auto transports = transportNames.joinIntoString(", ");
            const auto& values = magda::remote::allScopeValues();
            for (std::size_t index = 0; index < toggles_.size() && index < values.size(); ++index) {
                const auto granted = scopes.has(values[index]);
                if (toggles_[index]->getToggleState() != granted)
                    toggles_[index]->setToggleState(granted, juce::dontSendNotification);
            }

            // A sessionless MCP client counts as connected as the footer counts it, with
            // nothing to disconnect.
            const auto connected = !connections.empty() || recentlyStateless;
            statusLabel_.setText(
                connected ? tr("connections.clients.connected").replace("{0}", transports)
                          : tr("connections.clients.not_connected"),
                juce::dontSendNotification);
            statusLabel_.setColour(juce::Label::textColourId,
                                   ActiveTheme::getColour(ActiveTheme::TEXT_DIM));
            connected_ = connected;
            disconnectButton_.setVisible(!connections.empty());
            const auto heightChanged = syncLines(connections);
            repaint();
            return heightChanged;
        }

        void resized() override {
            auto row = getLocalBounds();
            auto name = ClientColumns::name(row).withTrimmedLeft(4);
            nameLabel_.setBounds(name.removeFromTop(24).withTrimmedTop(6));
            statusLabel_.setBounds(name.withTrimmedLeft(12).removeFromTop(16));
            for (std::size_t i = 0; i < toggles_.size(); ++i)
                toggles_[i]->setBounds(ClientColumns::scope(row, i).reduced(0, 8));
            auto top = row.removeFromTop(HEIGHT);
            auto actions = ClientColumns::actions(top).reduced(0, 10);
            forgetButton_.setBounds(actions.removeFromRight(52));
            disconnectButton_.setBounds(actions.removeFromRight(76));
            for (auto& line : lines_) {
                auto lineActions = ClientColumns::actions(row.removeFromTop(LINE_HEIGHT));
                lineActions.removeFromRight(52);
                line.disconnect->setBounds(lineActions.removeFromRight(76));
            }
        }

        void paint(juce::Graphics& g) override {
            g.setColour(ActiveTheme::getBorderColour().withMultipliedAlpha(0.6f));
            g.fillRect(0, getHeight() - 1, getWidth(), 1);
            const auto status = statusLabel_.getBounds().toFloat();
            g.setColour(connected_ ? ActiveTheme::getColour(ActiveTheme::ACCENT_POSITIVE)
                                   : ActiveTheme::getColour(ActiveTheme::TEXT_DIM));
            g.fillEllipse(juce::Rectangle<float>(6.0f, 6.0f)
                              .withCentre({status.getX() - 7.0f, status.getCentreY()}));

            g.setFont(FontManager::getInstance().getUIFont(11.0f));
            g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_DIM));
            auto y = HEIGHT;
            for (const auto& line : lines_) {
                g.drawText(line.text,
                           ClientColumns::name({0, y, getWidth(), LINE_HEIGHT}).withTrimmedLeft(20),
                           juce::Justification::centredLeft, true);
                y += LINE_HEIGHT;
            }
        }

      private:
        struct ConnectionLine {
            juce::String connectionId;
            juce::String text;
            std::unique_ptr<juce::TextButton> disconnect;
        };

        static juce::String describe(const magda::remote::ConnectedClient& connection) {
            const auto kind = connection.transport == magda::remote::TRANSPORT_WEBSOCKET
                                  ? tr("connections.clients.kind_websocket")
                                  : (connection.connectionId.startsWith("mcp:stream:")
                                         ? tr("connections.clients.kind_mcp_stream")
                                         : tr("connections.clients.kind_mcp_session"));
            return tr("connections.clients.connection_line")
                .replace("{0}", kind)
                .replace("{1}",
                         juce::Time(connection.connectedAtMs).toString(false, true, true, true));
        }

        /// Rebuilt only when the set of connections changes, so a tick never
        /// replaces a button under the pointer.
        bool syncLines(const std::vector<magda::remote::ConnectedClient>& connections) {
            auto unchanged = connections.size() == lines_.size();
            for (std::size_t i = 0; unchanged && i < connections.size(); ++i)
                unchanged = lines_[i].connectionId == connections[i].connectionId;
            if (unchanged)
                return false;

            const auto before = preferredHeight();
            lines_.clear();
            for (const auto& connection : connections) {
                ConnectionLine line;
                line.connectionId = connection.connectionId;
                line.text = describe(connection);
                line.disconnect =
                    std::make_unique<juce::TextButton>(tr("connections.clients.disconnect"));
                daw::ui::SettingsLookAndFeel::markLinkButton(*line.disconnect);
                line.disconnect->onClick = [id = connection.connectionId]() {
                    if (auto* host = magda::remote::activeHost())
                        host->clients().disconnect(id);
                };
                addAndMakeVisible(*line.disconnect);
                lines_.push_back(std::move(line));
            }
            resized();
            return preferredHeight() != before;
        }

        void commitScopes() {
            auto* host = magda::remote::activeHost();
            if (host == nullptr)
                return;

            magda::remote::ScopeSet scopes;
            const auto& values = magda::remote::allScopeValues();
            for (std::size_t index = 0; index < toggles_.size() && index < values.size(); ++index)
                scopes.set(values[index], toggles_[index]->getToggleState());
            // `setScopes` forces `read` back on and persists, so this is the
            // whole of applying a change — there is no separate save step, and
            // the next request the client makes reads the new grant.
            host->clients().setScopes(name_, scopes);
        }

        const juce::String name_;
        juce::Label nameLabel_;
        juce::Label statusLabel_;
        std::vector<std::unique_ptr<juce::ToggleButton>> toggles_;
        juce::TextButton disconnectButton_;
        juce::TextButton forgetButton_;
        std::vector<ConnectionLine> lines_;
        bool connected_ = false;
    };

    void timerCallback() override {
        rebuild();
    }

    /**
     * @brief Reconcile the rows with the registry, and refresh the activity tail.
     *
     * Rows are rebuilt only when the *set* of client names changes, not on every
     * tick: recreating a row under the pointer would swallow the click that was
     * about to land on one of its checkboxes.
     */
    void rebuild() {
        auto* host = magda::remote::activeHost();
        if (host == nullptr) {
            if (!rows_.empty()) {
                rows_.clear();
                clientsHolder_.removeAllChildren();
            }
            emptyLabel_.setText(
                tr("connections.clients.unavailable")
                    .replace("{0}", magda::technicalText(magda::TechnicalTextToken::Api)),
                juce::dontSendNotification);
            emptyLabel_.setVisible(true);
            return;
        }

        const auto grants = host->clients().grants();
        const auto connections = host->clients().connections();
        const auto active = magda::activeRemoteClients(*host);

        // The union of the two, not just the grants. `forget()` drops a grant
        // without disconnecting — deliberately, since the client reverts to
        // read-only rather than being cut off — and a list built from grants
        // alone would make that row vanish while its client was still
        // connected, leaving no way to disconnect it until it happened to ask
        // for something and recreate its entry.
        juce::StringArray names;
        for (const auto& grant : grants)
            names.addIfNotAlreadyThere(grant.name);
        for (const auto& connection : connections)
            names.addIfNotAlreadyThere(connection.name);
        for (const auto& client : active)
            names.addIfNotAlreadyThere(client.name);
        names.sort(false);

        if (names != rowNames_) {
            rowNames_ = names;
            rows_.clear();
            clientsHolder_.removeAllChildren();
            for (const auto& name : rowNames_) {
                auto row = std::make_unique<ClientRow>(name);
                clientsHolder_.addAndMakeVisible(*row);
                rows_.push_back(std::move(row));
            }
            layoutRows();
        }

        emptyLabel_.setVisible(rows_.empty());
        emptyLabel_.setText(tr("connections.clients.none"), juce::dontSendNotification);

        // Driven by the rows rather than by the grants, because a row can exist
        // without one: a client that was forgotten while still connected keeps
        // its row until it disconnects. It shows the read-only default, which is
        // what it will actually get on its next request.
        bool relayout = false;
        for (const auto& row : rows_) {
            const auto& name = row->clientName();

            auto scopes = magda::remote::defaultClientScopes();
            for (const auto& grant : grants) {
                if (grant.name == name) {
                    scopes = grant.scopes;
                    break;
                }
            }

            std::vector<magda::remote::ConnectedClient> own;
            for (const auto& connection : connections)
                if (connection.name == name)
                    own.push_back(connection);
            std::ranges::sort(own, {}, &magda::remote::ConnectedClient::connectedAtMs);
            const auto recentlyStateless =
                own.empty() && std::ranges::any_of(active, [&name](const auto& client) {
                    return client.name == name;
                });
            relayout = row->update(scopes, own, recentlyStateless) || relayout;
        }
        if (relayout)
            layoutRows();

        refreshActivity(host->audit());
    }

    ClientRow* rowFor(const juce::String& name) {
        for (auto& row : rows_) {
            if (row->clientName() == name)
                return row.get();
        }
        return nullptr;
    }

    void layoutRows() {
        const auto width = juce::jmax(0, clientsViewport_.getMaximumVisibleWidth());
        int y = 0;
        for (auto& row : rows_) {
            row->setBounds(0, y, width, row->preferredHeight());
            y += row->preferredHeight();
        }
        clientsHolder_.setSize(width, y);
    }

    void refreshActivity(const magda::remote::RemoteAuditLog& log) {
        // Cheap change detection: the counter only moves when something was
        // recorded, so a quiet session never rebuilds this string.
        const auto recorded = log.totalRecorded();
        if (recorded == shownActivity_)
            return;
        shownActivity_ = recorded;

        // Newest first.
        auto entries = log.recent(kActivityLines);
        std::reverse(entries.begin(), entries.end());
        activityList_.setEntries(std::move(entries));
    }

    void forgetDisconnected() {
        auto* host = magda::remote::activeHost();
        if (host == nullptr)
            return;
        const auto connections = host->clients().connections();
        for (const auto& grant : host->clients().grants()) {
            const bool connected = std::any_of(
                connections.begin(), connections.end(),
                [&grant](const auto& connection) { return connection.name == grant.name; });
            if (!connected)
                host->clients().forget(grant.name);
        }
        rebuild();
    }

    static constexpr std::size_t kActivityLines = 200;

    SettingsToolbar toolbar_;
    juce::TextButton forgetDisconnectedButton_;
    juce::Label clientsHeader_;
    juce::Rectangle<int> headerRow_;
    juce::Label blurbLabel_;
    juce::Viewport clientsViewport_;
    juce::Component clientsHolder_;
    juce::Label emptyLabel_;
    std::vector<std::unique_ptr<ClientRow>> rows_;
    juce::StringArray rowNames_;

    juce::Label activityCaption_;
    juce::Viewport activityViewport_;
    ActivityList activityList_;
    std::uint64_t shownActivity_ = 0;
};  // =============================================================================
// OscSurfacesPage (#1757 §4, #2091, #2096)
// =============================================================================

/**
 * The OSC settings, and the first UI any of them have had: everything below was
 * reachable only by hand-editing the config file, which made a shipped feature
 * effectively unavailable.
 *
 * Nothing here reconfigures the OSC stack directly. `Config::save` notifies its
 * listeners, and both `OscService` and `OscFeedbackProjector` are among them, so
 * a field that loses focus rebinds the socket or re-aims the senders without
 * this page knowing either exists. What it does know is how to ask them what
 * happened, through `osc_app`, which is what the status area reports.
 *
 * There is no "send feedback to" field, and that is #2096: MAGDA reads its own
 * datagrams, so it answers whoever is talking. What the status area shows
 * instead is the surfaces it has heard from — which is the question anyone
 * debugging a silent surface actually has, and one a message counter could
 * never answer.
 */
class OscSurfacesPage : public juce::Component, private juce::Timer {
  public:
    OscSurfacesPage() {
        auto& config = Config::getInstance();

        enable_.setButtonText(
            tr("connections.osc.enable")
                .replace("{0}", magda::technicalText(magda::TechnicalTextToken::Osc)));
        enable_.setToggleState(config.getOscEnabled(), juce::dontSendNotification);
        enable_.onClick = [this] {
            Config::getInstance().setOscEnabled(enable_.getToggleState());
            commit();
            dimWhenOff();
        };
        addAndMakeVisible(enable_);

        // Which interfaces the socket answers on is the whole of OSC's access
        // control — the protocol has no authentication — and there are exactly
        // two answers worth offering. So this is a list and not free text: a
        // typo in a hand-typed address fails closed, which looks like MAGDA
        // being broken rather than like a typo.
        //
        // An address that is neither, set by hand in the config file for a
        // machine with several interfaces, is added as a third entry and
        // selected, so opening this page does not quietly replace it.
        // The addresses are substituted rather than written into the strings:
        // they are protocol, not prose, and a translator has no reason to guess
        // that the dots in 127.0.0.1 are load-bearing.
        bindAddress_.addItem(tr("connections.osc.bind_all").replace("{0}", kAllInterfacesAddress),
                             kBindAll);
        bindAddress_.addItem(tr("connections.osc.bind_loopback").replace("{0}", kLoopbackAddress),
                             kBindLoopback);

        const juce::String configured(config.getOscBindAddress());
        if (configured == kLoopbackAddress) {
            bindAddress_.setSelectedId(kBindLoopback, juce::dontSendNotification);
        } else if (configured.isEmpty() || configured == kAllInterfacesAddress) {
            bindAddress_.setSelectedId(kBindAll, juce::dontSendNotification);
        } else {
            bindAddress_.addItem(configured, kBindCustom);
            bindAddress_.setSelectedId(kBindCustom, juce::dontSendNotification);
        }

        bindAddress_.onChange = [this] {
            Config::getInstance().setOscBindAddress(selectedBindAddress());
            commit();
        };
        addAndMakeVisible(bindAddress_);
        addLabel(bindLabel_, tr("connections.osc.bind_address"));

        setUpPortField(receivePort_, config.getOscReceivePort(),
                       [](int port) { Config::getInstance().setOscReceivePort(port); });
        addLabel(receiveLabel_, tr("connections.osc.receive_port"));

        setUpPortField(feedbackPort_, config.getOscFeedbackPort(),
                       [](int port) { Config::getInstance().setOscFeedbackPort(port); });
        addLabel(feedbackPortLabel_, tr("connections.osc.feedback_port"));

        setHelp({&bindAddress_, &bindLabel_}, tr("connections.osc.bind_address.tooltip"));
        setHelp({&receivePort_, &receiveLabel_}, tr("connections.osc.receive_port.tooltip"));
        setHelp({&feedbackPort_, &feedbackPortLabel_}, tr("connections.osc.feedback_port.tooltip"));

        surfacesHeader_.setText(tr("connections.osc.surfaces"), juce::dontSendNotification);
        daw::ui::SettingsLookAndFeel::markSectionHeader(surfacesHeader_);
        addAndMakeVisible(surfacesHeader_);

        status_.setJustificationType(juce::Justification::topLeft);
        status_.setBorderSize({});
        addAndMakeVisible(status_);

        for (auto* field : {&receivePort_, &feedbackPort_}) {
            field->setJustification(juce::Justification::centredRight);
            field->setIndents(8, 4);
        }

        applyTheme();
        dimWhenOff();
        refreshStatus();
        startTimer(kStatusIntervalMs);
    }

    ~OscSurfacesPage() override {
        stopTimer();
    }

    /// Both a theme switch and a change of UI font family arrive here —
    /// `MainWindow::refreshThemedLookAndFeels` sends a look-and-feel change for
    /// each — so this is the one hook that keeps the page in step.
    void lookAndFeelChanged() override {
        applyTheme();
    }

    juce::Component& getToolbar() {
        return badge_;
    }

    void resized() override {
        rowLines_.clear();
        auto area = getLocalBounds().reduced(0, 8);

        auto enableRow = takeRow(area);
        enable_.setBounds(enableRow.reduced(0, 7));

        // The port settings sit under the switch, indented: they belong to it.
        layoutRow(area, bindLabel_, bindAddress_, 230);
        layoutRow(area, receiveLabel_, receivePort_, 80);
        layoutRow(area, feedbackPortLabel_, feedbackPort_, 80);

        area.removeFromTop(22);
        surfacesHeader_.setBounds(area.removeFromTop(30));
        area.removeFromTop(8);
        status_.setBounds(area);
    }

    void paint(juce::Graphics& g) override {
        g.setColour(ActiveTheme::getBorderColour().withMultipliedAlpha(0.6f));
        for (const auto& line : rowLines_)
            g.fillRect(line);
    }

  private:
    static constexpr int kRowHeight = 36;
    static constexpr int kIndent = 16;
    static constexpr int kStatusIntervalMs = 1000;

    /// The size `DialogLookAndFeel` gives a combo box and a button, so the
    /// labels and text fields beside them have to be told it: a `juce::Label`
    /// left alone is 14, and a `juce::TextEditor` is whatever the platform
    /// default font happens to be, which is not Inter at all.
    static constexpr float kFieldFontSize = 13.0f;
    static constexpr float kStatusFontSize = 12.0f;

    static constexpr int kBindAll = 1;
    static constexpr int kBindLoopback = 2;
    static constexpr int kBindCustom = 3;
    static constexpr const char* kAllInterfacesAddress = "0.0.0.0";
    static constexpr const char* kLoopbackAddress = "127.0.0.1";

    /**
     * @brief Fonts, and the one colour this page caches.
     *
     * Called at construction and again on every look-and-feel change. A font or
     * a colour taken once in a constructor is the standing bug in this
     * codebase's dialogs: `setColour` on a component survives a look-and-feel
     * change, so it goes stale exactly when the theme moves, and a `juce::Font`
     * captured at construction ignores a change of UI font family.
     */
    void applyTheme() {
        const auto fieldFont = FontManager::getInstance().getUIFont(kFieldFontSize);
        for (auto* label : {&bindLabel_, &receiveLabel_, &feedbackPortLabel_})
            label->setFont(fieldFont);
        for (auto* editor : {&receivePort_, &feedbackPort_})
            editor->applyFontToAllText(fieldFont);

        status_.setFont(FontManager::getInstance().getUIFont(kStatusFontSize));
        status_.setColour(juce::Label::textColourId,
                          ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
    }

    /// The address behind the selected entry. The two presets are spelled out
    /// in the item text for the user, so the address itself cannot be read back
    /// out of it; the custom entry is the address, because that is what it was
    /// built from.
    std::string selectedBindAddress() const {
        switch (bindAddress_.getSelectedId()) {
            case kBindLoopback:
                return kLoopbackAddress;
            case kBindCustom:
                return bindAddress_.getItemText(bindAddress_.indexOfItemId(kBindCustom))
                    .toStdString();
            default:
                return kAllInterfacesAddress;
        }
    }

    void addLabel(juce::Label& label, const juce::String& text) {
        label.setText(text, juce::dontSendNotification);
        label.setJustificationType(juce::Justification::centredLeft);
        addAndMakeVisible(label);
    }

    juce::Rectangle<int> takeRow(juce::Rectangle<int>& area) {
        auto row = area.removeFromTop(kRowHeight);
        rowLines_.push_back(row.withTop(row.getBottom() - 1));
        return row;
    }

    void layoutRow(juce::Rectangle<int>& area, juce::Label& label, juce::Component& field,
                   int fieldWidth) {
        auto row = takeRow(area).withTrimmedLeft(kIndent);
        field.setBounds(row.removeFromRight(fieldWidth).reduced(0, 5));
        label.setBounds(row);
    }

    void dimWhenOff() {
        const float alpha = Config::getInstance().getOscEnabled() ? 1.0f : 0.45f;
        for (juce::Component* c : std::initializer_list<juce::Component*>{
                 &bindLabel_, &bindAddress_, &receiveLabel_, &receivePort_, &feedbackPortLabel_,
                 &feedbackPort_})
            c->setAlpha(alpha);
    }

    /// A port field, with the same rule at both: a number the OS could bind, or
    /// the stored value put back. Committing on focus loss rather than on every
    /// keystroke, so typing "9" on the way to "9001" does not rebind the socket
    /// to port 9.
    void setUpPortField(juce::TextEditor& field, int initial, std::function<void(int)> store) {
        field.setInputRestrictions(5, "0123456789");
        field.setText(juce::String(initial), juce::dontSendNotification);
        field.onFocusLost = [this, &field, store = std::move(store)] {
            const int port = field.getText().getIntValue();
            if (port > 0 && port <= 65535) {
                store(port);
                commit();
            } else {
                refreshFields();
            }
        };
        field.onReturnKey = [&field] { field.giveAwayKeyboardFocus(); };
        addAndMakeVisible(field);
    }

    /// Persist, which is also what reconfigures: `Config::save` notifies the
    /// listeners, and the OSC service and the feedback projector are two of them.
    void commit() {
        Config::getInstance().save();
        refreshStatus();
    }

    void refreshFields() {
        auto& config = Config::getInstance();
        receivePort_.setText(juce::String(config.getOscReceivePort()), juce::dontSendNotification);
        feedbackPort_.setText(juce::String(config.getOscFeedbackPort()),
                              juce::dontSendNotification);
    }

    void timerCallback() override {
        refreshStatus();
    }

    void refreshStatus() {
        juce::String text;
        if (osc_app::isListening()) {
            badge_.setStatus(osc_app::boundAddress() + ":" + juce::String(osc_app::boundPort()),
                             true);
            text << tr("connections.osc.status_received")
                        .replace("{0}", juce::String(osc_app::acceptedMessageCount()))
                 << "\n\n";
        } else if (Config::getInstance().getOscEnabled()) {
            // Enabled and not listening means the port was taken, which is the
            // one failure a user can act on and the one they cannot see.
            badge_.setStatus(tr("connections.osc.status_off").trimCharactersAtEnd("."), false);
            text << tr("connections.osc.status_bind_failed") << "\n\n";
        } else {
            badge_.setStatus(tr("connections.osc.status_off").trimCharactersAtEnd("."), false);
        }

        const auto surfaces = osc_app::surfaces();
        if (surfaces.empty()) {
            // The state a silent surface is actually in, and the one a message
            // counter reading zero could never distinguish from a dropped
            // packet: nothing has ever arrived, so there is nobody to answer.
            text << tr("connections.osc.surfaces_none")
                        .replace("{0}", magda::technicalText(magda::TechnicalTextToken::Magda));
        } else {
            const auto now = juce::Time::currentTimeMillis();
            for (const auto& surface : surfaces)
                text << tr("connections.osc.surface_line")
                            .replace("{0}", surface.host)
                            .replace("{1}", juce::String(surface.received))
                            .replace("{2}", juce::String(surface.sent))
                            .replace("{3}", lastSeenText(now - surface.lastSeenMs))
                     << "\n";
        }

        status_.setText(text, juce::dontSendNotification);
    }

    /// "just now" up to a few seconds, then whole seconds, then minutes. The
    /// number matters only for telling "talking" from "went away", so it is not
    /// worth a unit past that.
    static juce::String lastSeenText(juce::int64 ageMs) {
        if (ageMs < 3000)
            return tr("connections.osc.seen_now");
        if (ageMs < 60000)
            return tr("connections.osc.seen_seconds").replace("{0}", juce::String(ageMs / 1000));
        return tr("connections.osc.seen_minutes").replace("{0}", juce::String(ageMs / 60000));
    }

    SettingsStatusBadge badge_;
    juce::ToggleButton enable_;
    juce::Label bindLabel_, receiveLabel_, feedbackPortLabel_;
    juce::ComboBox bindAddress_;
    juce::TextEditor receivePort_, feedbackPort_;
    juce::Label surfacesHeader_;
    juce::Label status_;
    std::vector<juce::Rectangle<int>> rowLines_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(OscSurfacesPage)
};
// =============================================================================
// Connections section (#3162)
// =============================================================================

namespace {

/**
 * @brief MCP, WebSocket, OSC and remote clients.
 *
 * Commit-on-change: every control owns a socket or a live grant, and a switch
 * whose result needs OK to show is one nobody trusts.
 */
/**
 * @brief The Ableton Link settings (#929, #3189), worded as Ableton's integration guidelines ask:
 *        "Ableton Link", then Enabled or Disabled.
 */
class AbletonLinkPage : public juce::Component, private ConfigListener {
  public:
    AbletonLinkPage() {
        title_.setText(magda::technicalText(magda::TechnicalTextToken::AbletonLink),
                       juce::dontSendNotification);
        addAndMakeVisible(title_);

        enable_.onClick = [this] {
            Config::getInstance().setAbletonLinkEnabled(enable_.getToggleState());
            Config::getInstance().save();
        };
        addAndMakeVisible(enable_);

        startStopLabel_.setText(tr("connections.link.start_stop"), juce::dontSendNotification);
        addAndMakeVisible(startStopLabel_);

        startStop_.onClick = [this] {
            Config::getInstance().setAbletonLinkStartStopSync(startStop_.getToggleState());
            Config::getInstance().save();
        };
        addAndMakeVisible(startStop_);

        offsetLabel_.setText(tr("connections.link.latency_offset"), juce::dontSendNotification);
        addAndMakeVisible(offsetLabel_);

        // On leaving the field, so typing "-1" on the way to "-12" does not move the audio.
        offset_.setInputRestrictions(4, "-0123456789");
        offset_.setJustification(juce::Justification::centred);
        offset_.onFocusLost = [this] { commitOffset(); };
        offset_.onReturnKey = [this] { offset_.giveAwayKeyboardFocus(); };
        addAndMakeVisible(offset_);

        for (auto* blurb : {&blurb_, &optionsBlurb_}) {
            blurb->setJustificationType(juce::Justification::topLeft);
            blurb->setBorderSize({});
            addAndMakeVisible(*blurb);
        }
        blurb_.setText(
            tr("connections.link.blurb")
                .replace("{0}", magda::technicalText(magda::TechnicalTextToken::AbletonLink)),
            juce::dontSendNotification);
        optionsBlurb_.setText(
            tr("connections.link.options_blurb")
                .replace("{0}", magda::technicalText(magda::TechnicalTextToken::Magda)),
            juce::dontSendNotification);

        applyTheme();
        configChanged();
        Config::getInstance().addListener(this);
    }

    ~AbletonLinkPage() override {
        Config::getInstance().removeListener(this);
    }

    void lookAndFeelChanged() override {
        applyTheme();
    }

    void resized() override {
        auto area = getLocalBounds().reduced(0, 8);
        rowLines_.clear();
        const auto layoutRow = [this, &area](juce::Label& label, juce::Component& control,
                                             int width) {
            auto row = area.removeFromTop(kRowHeight);
            rowLines_.push_back(row.withTop(row.getBottom() - 1));
            control.setBounds(row.removeFromRight(width).reduced(0, 7));
            label.setBounds(row);
        };
        layoutRow(title_, enable_, kToggleWidth);
        layoutRow(startStopLabel_, startStop_, kToggleWidth);
        layoutRow(offsetLabel_, offset_, kOffsetWidth);
        area.removeFromTop(10);
        blurb_.setBounds(area.removeFromTop(48));
        optionsBlurb_.setBounds(area.removeFromTop(48));
    }

    void paint(juce::Graphics& g) override {
        g.setColour(ActiveTheme::getBorderColour().withMultipliedAlpha(0.6f));
        for (const auto& line : rowLines_)
            g.fillRect(line);
    }

  private:
    static constexpr int kRowHeight = 36;
    static constexpr int kToggleWidth = 120;
    static constexpr int kOffsetWidth = 64;

    static void showSwitch(juce::ToggleButton& button, bool on) {
        button.setToggleState(on, juce::dontSendNotification);
        button.setButtonText(tr(on ? "connections.link.enabled" : "connections.link.disabled"));
    }

    void configChanged() override {
        const auto& config = Config::getInstance();
        showSwitch(enable_, config.getAbletonLinkEnabled());
        showSwitch(startStop_, config.getAbletonLinkStartStopSync());
        if (!offset_.hasKeyboardFocus(false))
            offset_.setText(juce::String(config.getAbletonLinkLatencyOffsetMs()),
                            juce::dontSendNotification);
    }

    /// A number within range, or the stored value put back.
    void commitOffset() {
        auto& config = Config::getInstance();
        if (offset_.getText().containsAnyOf("0123456789")) {
            config.setAbletonLinkLatencyOffsetMs(offset_.getText().getIntValue());
            config.save();
        } else {
            configChanged();
        }
    }

    void applyTheme() {
        for (auto* label : {&title_, &startStopLabel_, &offsetLabel_})
            styleLabel(*label, 13.0f);
        offset_.applyFontToAllText(FontManager::getInstance().getUIFont(13.0f));
        for (auto* blurb : {&blurb_, &optionsBlurb_}) {
            blurb->setFont(FontManager::getInstance().getUIFont(12.0f));
            blurb->setColour(juce::Label::textColourId,
                             ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
        }
    }

    juce::Label title_;
    juce::ToggleButton enable_;
    juce::Label startStopLabel_;
    juce::ToggleButton startStop_;
    juce::Label offsetLabel_;
    juce::TextEditor offset_;
    juce::Label blurb_;
    juce::Label optionsBlurb_;
    std::vector<juce::Rectangle<int>> rowLines_;
};

/**
 * @brief Where MIDI clock is sent, and the input whose clock is followed (#3190).
 *
 * Rebuilt asynchronously on a Config or device change, so a toggle is never destroyed inside
 * its own click.
 */
class MidiClockPage : public juce::Component,
                      private ConfigListener,
                      private MidiBridge::Listener,
                      private juce::AsyncUpdater {
  public:
    MidiClockPage() {
        followLabel_.setText(tr("connections.midi_clock.follow"), juce::dontSendNotification);
        addAndMakeVisible(followLabel_);
        follow_.onChange = [this] { commitFollow(); };
        addAndMakeVisible(follow_);

        sendHeader_.setText(tr("connections.midi_clock.send"), juce::dontSendNotification);
        addAndMakeVisible(sendHeader_);
        noOutputs_.setText(tr("connections.midi_clock.no_outputs"), juce::dontSendNotification);
        addChildComponent(noOutputs_);

        for (auto* blurb : {&followBlurb_, &sendBlurb_}) {
            blurb->setJustificationType(juce::Justification::topLeft);
            blurb->setBorderSize({});
            addAndMakeVisible(*blurb);
        }
        followBlurb_.setText(
            tr("connections.midi_clock.follow_blurb")
                .replace("{0}", magda::technicalText(magda::TechnicalTextToken::AbletonLink)),
            juce::dontSendNotification);
        sendBlurb_.setText(tr("connections.midi_clock.send_blurb"), juce::dontSendNotification);

        applyTheme();
        refresh();
        Config::getInstance().addListener(this);
        MidiBridge::getInstance().addMidiDeviceListListener(this);
    }

    ~MidiClockPage() override {
        MidiBridge::getInstance().removeMidiDeviceListListener(this);
        Config::getInstance().removeListener(this);
        cancelPendingUpdate();
    }

    int preferredHeight() const {
        const auto rows = std::max<int>(1, static_cast<int>(outputs_.size()));
        return 16 + kRowHeight + kBlurbHeight + kHeaderHeight + (rows * kRowHeight) + kBlurbHeight;
    }

    void lookAndFeelChanged() override {
        applyTheme();
    }

    void resized() override {
        auto area = getLocalBounds().reduced(0, 8);
        rowLines_.clear();

        auto row = area.removeFromTop(kRowHeight);
        rowLines_.push_back(row.withTop(row.getBottom() - 1));
        follow_.setBounds(row.removeFromRight(kComboWidth).reduced(0, 6));
        followLabel_.setBounds(row);
        followBlurb_.setBounds(area.removeFromTop(kBlurbHeight).withTrimmedTop(8));

        sendHeader_.setBounds(area.removeFromTop(kHeaderHeight));
        if (outputs_.empty())
            noOutputs_.setBounds(area.removeFromTop(kRowHeight));
        for (auto& output : outputs_) {
            auto line = area.removeFromTop(kRowHeight);
            rowLines_.push_back(line.withTop(line.getBottom() - 1));
            output->setBounds(line.reduced(0, 6));
        }
        sendBlurb_.setBounds(area.removeFromTop(kBlurbHeight).withTrimmedTop(8));
    }

    void paint(juce::Graphics& g) override {
        g.setColour(ActiveTheme::getBorderColour().withMultipliedAlpha(0.6f));
        for (const auto& line : rowLines_)
            g.fillRect(line);
    }

  private:
    static constexpr int kRowHeight = 36;
    static constexpr int kHeaderHeight = 28;
    static constexpr int kBlurbHeight = 56;
    static constexpr int kComboWidth = 240;

    void configChanged() override {
        triggerAsyncUpdate();
    }
    void midiDeviceListChanged() override {
        triggerAsyncUpdate();
    }
    void handleAsyncUpdate() override {
        refresh();
    }

    /// A device the settings name that is not plugged in now keeps its place, marked as such.
    static juce::String shown(const juce::String& name, bool connected) {
        return connected ? name : tr("connections.midi_clock.not_connected").replace("{0}", name);
    }

    void refresh() {
        const auto& config = Config::getInstance();

        juce::StringArray inputs;
        for (const auto& device : juce::MidiInput::getAvailableDevices())
            if (config.isMidiInputActive(device.name))
                inputs.addIfNotAlreadyThere(device.name);
        const auto connectedInputs = inputs.size();
        const juce::String followed(config.getMidiClockInput());
        if (followed.isNotEmpty() && !inputs.contains(followed, true))
            inputs.add(followed);

        inputs_ = inputs;
        follow_.clear(juce::dontSendNotification);
        follow_.addItem(tr("connections.midi_clock.none"), 1);
        for (auto index = 0; index < inputs_.size(); ++index)
            follow_.addItem(shown(inputs_[index], index < connectedInputs), index + 2);
        const auto selected = inputs_.indexOf(followed, true);
        follow_.setSelectedId(followed.isEmpty() || selected < 0 ? 1 : selected + 2,
                              juce::dontSendNotification);

        juce::StringArray outputs;
        for (const auto& device : juce::MidiOutput::getAvailableDevices())
            outputs.addIfNotAlreadyThere(device.name);
        const auto connectedOutputs = outputs.size();
        juce::StringArray sending;
        for (const auto& name : config.getMidiClockOutputs())
            sending.add(juce::String(name));
        for (const auto& name : sending)
            outputs.addIfNotAlreadyThere(name, true);

        outputNames_ = outputs;
        outputs_.clear();
        for (auto index = 0; index < outputNames_.size(); ++index) {
            auto toggle = std::make_unique<juce::ToggleButton>(
                shown(outputNames_[index], index < connectedOutputs));
            toggle->setToggleState(sending.contains(outputNames_[index], true),
                                   juce::dontSendNotification);
            toggle->onClick = [this] { commitOutputs(); };
            addAndMakeVisible(*toggle);
            outputs_.push_back(std::move(toggle));
        }
        noOutputs_.setVisible(outputs_.empty());
        applyTheme();
        resized();
        repaint();
    }

    void commitFollow() {
        const auto index = follow_.getSelectedId() - 2;
        auto& config = Config::getInstance();
        config.setMidiClockInput(index >= 0 && index < inputs_.size() ? inputs_[index].toStdString()
                                                                      : std::string());
        config.save();
    }

    void commitOutputs() {
        std::vector<std::string> names;
        for (std::size_t index = 0; index < outputs_.size(); ++index)
            if (outputs_[index]->getToggleState())
                names.push_back(outputNames_[static_cast<int>(index)].toStdString());
        auto& config = Config::getInstance();
        config.setMidiClockOutputs(std::move(names));
        config.save();
    }

    void applyTheme() {
        styleLabel(followLabel_, 13.0f);
        styleLabel(noOutputs_, 13.0f);
        daw::ui::SettingsLookAndFeel::markSectionHeader(sendHeader_);
        for (auto& output : outputs_)
            output->setColour(juce::ToggleButton::textColourId,
                              ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY));
        for (auto* blurb : {&followBlurb_, &sendBlurb_}) {
            blurb->setFont(FontManager::getInstance().getUIFont(12.0f));
            blurb->setColour(juce::Label::textColourId,
                             ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
        }
    }

    juce::Label followLabel_;
    juce::ComboBox follow_;
    juce::StringArray inputs_;
    juce::Label followBlurb_;
    juce::Label sendHeader_;
    juce::Label noOutputs_;
    juce::StringArray outputNames_;
    std::vector<std::unique_ptr<juce::ToggleButton>> outputs_;
    juce::Label sendBlurb_;
    std::vector<juce::Rectangle<int>> rowLines_;
};

class ConnectionsSection : public SettingsSection {
  public:
    ConnectionsSection() : SettingsSection(SettingsSectionId::Connections) {}

    juce::String getTitle() const override {
        return tr("settings.section.connections");
    }
    // Transports first, then the grants that apply to whichever was used.
    std::vector<Tab> getTabs() override {
        return {{magda::technicalText(magda::TechnicalTextToken::Mcp),
                 &mcpPage_,
                 {},
                 &mcpPage_.getToolbar()},
                {magda::technicalText(magda::TechnicalTextToken::WebSocket),
                 &webSocketPage_,
                 {},
                 &webSocketPage_.getToolbar()},
                {magda::technicalText(magda::TechnicalTextToken::Osc),
                 &oscPage_,
                 {},
                 &oscPage_.getToolbar()},
                {tr("connections.tab.clients"),
                 &remoteClientsPage_,
                 {},
                 &remoteClientsPage_.getToolbar()},
                {magda::technicalText(magda::TechnicalTextToken::AbletonLink), &linkPage_},
                {tr("connections.tab.midi_clock"), &midiClockPage_,
                 [this](int) { return midiClockPage_.preferredHeight(); }, nullptr}};
    }
    bool appliesImmediately() const override {
        return true;
    }
    int findTab(const juce::String& name) override {
        return name == "Clients" ? 3 : -1;
    }

  private:
    McpPage mcpPage_;
    WebSocketPage webSocketPage_;
    OscSurfacesPage oscPage_;
    RemoteClientsPage remoteClientsPage_;
    AbletonLinkPage linkPage_;
    MidiClockPage midiClockPage_;
};

}  // namespace

std::unique_ptr<SettingsSection> createConnectionsSection() {
    return std::make_unique<ConnectionsSection>();
}

}  // namespace magda
