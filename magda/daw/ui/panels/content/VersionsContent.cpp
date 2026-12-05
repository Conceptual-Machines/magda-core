// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "VersionsContent.hpp"

#include "../../themes/ActiveTheme.hpp"
#include "../../themes/FontManager.hpp"
#include "core/StringTable.hpp"
#include "ui/components/common/MagdaAlertWindow.hpp"
#include "ui/windows/MenuManager.hpp"

namespace magda::daw::ui {

namespace {
constexpr int kPad = 10;
constexpr int kBarHeight = 46;
constexpr int kRowHeight = 46;
constexpr int kNumberWidth = 22;
constexpr int kDotSize = 7;

juce::String numbered(const juce::String& key, int number) {
    return tr(key).replace("{0}", juce::String(number));
}

juce::String dot() {
    return juce::String(juce::CharPointer_UTF8(" \xc2\xb7 "));
}

juce::String whenText(juce::Time time) {
    const auto sameDay = [](juce::Time a, juce::Time b) {
        return a.getYear() == b.getYear() && a.getDayOfYear() == b.getDayOfYear();
    };
    const auto now = juce::Time::getCurrentTime();
    const auto clock = time.formatted("%H:%M");
    if (sameDay(time, now))
        return tr("versions.today") + " " + clock;
    if (sameDay(time, now - juce::RelativeTime::days(1)))
        return tr("versions.yesterday") + " " + clock;
    return time.formatted("%d %b %H:%M");
}

juce::String titleOf(const ProjectVersion& version) {
    if (version.beforeRestoring != 0)
        return numbered("versions.before_restoring", version.beforeRestoring);
    return version.message.isEmpty() ? tr("versions.no_message") : version.message;
}

juce::String detailOf(const ProjectVersion& version) {
    auto text = whenText(version.time);
    if (version.restoredFrom != 0)
        text << dot() << numbered("versions.from", version.restoredFrom);
    if (version.beforeRestoring != 0)
        text << dot() << tr("versions.automatic");
    return text;
}

/// Two lines, title over detail, in @p area.
void drawTwoLines(juce::Graphics& g, juce::Rectangle<int> area, const juce::String& title,
                  const juce::Font& titleFont, juce::Colour titleColour, const juce::String& detail,
                  juce::Colour detailColour) {
    const auto& fonts = FontManager::getInstance();
    auto top = area.removeFromTop(area.getHeight() / 2 + 1);
    g.setFont(titleFont);
    g.setColour(titleColour);
    g.drawText(title, top.withTrimmedBottom(1), juce::Justification::bottomLeft, true);
    g.setFont(fonts.getUIFont(11.0f));
    g.setColour(detailColour);
    g.drawText(detail, area.withTrimmedTop(1), juce::Justification::topLeft, true);
}
}  // namespace

/** @brief The version rows, newest first; the hovered row shows Restore. */
class VersionsContent::VersionList : public juce::Component {
  public:
    explicit VersionList(VersionsContent& owner) : owner_(owner) {
        restoreButton_.setButtonText(tr("versions.restore.button"));
        restoreButton_.setLookAndFeel(&owner_.buttonLook_);
        restoreButton_.addMouseListener(this, false);
        restoreButton_.onClick = [this] {
            if (hovered_ >= 0 && hovered_ < static_cast<int>(owner_.versions_.size()))
                owner_.confirmRestore(rowVersion(hovered_));
        };
        addChildComponent(restoreButton_);
        applyColours();
    }

    ~VersionList() override {
        restoreButton_.setLookAndFeel(nullptr);
    }

    void applyColours() {
        restoreButton_.setColour(juce::TextButton::buttonColourId,
                                 ActiveTheme::getColour(ActiveTheme::SURFACE));
        restoreButton_.setColour(juce::TextButton::textColourOffId, ActiveTheme::getTextColour());
        restoreButton_.setColour(juce::ComboBox::outlineColourId, ActiveTheme::getBorderColour());
    }

    void update() {
        setSize(getWidth(), static_cast<int>(owner_.versions_.size()) * kRowHeight);
        setHovered(-1);
        repaint();
    }

    void paint(juce::Graphics& g) override {
        const auto& fonts = FontManager::getInstance();
        const int count = static_cast<int>(owner_.versions_.size());
        for (int row = 0; row < count; ++row) {
            const auto& version = rowVersion(row);
            auto area = rowBounds(row);
            if (row == hovered_) {
                g.setColour(ActiveTheme::getColour(ActiveTheme::SURFACE_HOVER));
                g.fillRect(area);
            }
            g.setColour(ActiveTheme::getBorderColour());
            g.fillRect(area.removeFromBottom(1));
            area.reduce(kPad, 0);
            g.setFont(fonts.getUIFont(12.0f));
            g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_DIM));
            g.drawText("v" + juce::String(version.number), area.removeFromLeft(kNumberWidth),
                       juce::Justification::centredLeft, false);
            area.removeFromLeft(8);
            if (row == hovered_)
                area.removeFromRight(restoreButton_.getWidth() + 8);
            const bool plain = version.beforeRestoring == 0 && version.message.isNotEmpty();
            auto titleFont = fonts.getUIFont(12.0f);
            drawTwoLines(g, area, titleOf(version), plain ? titleFont : titleFont.italicised(),
                         ActiveTheme::getColour(plain ? ActiveTheme::TEXT_PRIMARY
                                                      : ActiveTheme::TEXT_SECONDARY),
                         detailOf(version), ActiveTheme::getColour(ActiveTheme::TEXT_DIM));
        }
    }

    void mouseMove(const juce::MouseEvent& e) override {
        const auto y = e.getEventRelativeTo(this).y;
        setHovered(y >= 0 && y < getHeight() ? y / kRowHeight : -1);
    }

    void mouseExit(const juce::MouseEvent&) override {
        if (!isMouseOver(true))
            setHovered(-1);
    }

  private:
    VersionsContent& owner_;
    juce::TextButton restoreButton_;
    int hovered_ = -1;

    const ProjectVersion& rowVersion(int row) const {
        return owner_.versions_[owner_.versions_.size() - 1 - static_cast<size_t>(row)];
    }

    juce::Rectangle<int> rowBounds(int row) const {
        return {0, row * kRowHeight, getWidth(), kRowHeight};
    }

    void setHovered(int row) {
        if (row == hovered_)
            return;
        hovered_ = row;
        restoreButton_.setVisible(row >= 0);
        if (row >= 0) {
            const auto area = rowBounds(row).withTrimmedBottom(1).reduced(kPad, 0);
            restoreButton_.setBounds(
                area.withLeft(area.getRight() - 64).withSizeKeepingCentre(64, 22));
        }
        repaint();
    }
};

VersionsContent::VersionsContent() : list_(std::make_unique<VersionList>(*this)) {
    setName("Versions");

    messageEditor_.setTextToShowWhenEmpty(tr("versions.placeholder"),
                                          ActiveTheme::getColour(ActiveTheme::TEXT_DIM));
    messageEditor_.setFont(FontManager::getInstance().getUIFont(12.0f));
    messageEditor_.setIndents(8, 6);
    messageEditor_.onReturnKey = [this] { commit(); };
    addAndMakeVisible(messageEditor_);

    commitButton_.setButtonText(tr("versions.commit.button"));
    commitButton_.setLookAndFeel(&buttonLook_);
    commitButton_.onClick = [this] { commit(); };
    addAndMakeVisible(commitButton_);

    viewport_.setViewedComponent(list_.get(), false);
    viewport_.setScrollBarsShown(true, false);
    addAndMakeVisible(viewport_);

    applyColours();
    ProjectManager::getInstance().addListener(this);
}

VersionsContent::~VersionsContent() {
    ProjectManager::getInstance().removeListener(this);
    commitButton_.setLookAndFeel(nullptr);
}

void VersionsContent::applyColours() {
    messageEditor_.setColour(juce::TextEditor::backgroundColourId,
                             ActiveTheme::getColour(ActiveTheme::INPUT_BACKGROUND));
    messageEditor_.setColour(juce::TextEditor::outlineColourId, ActiveTheme::getBorderColour());
    messageEditor_.setColour(juce::TextEditor::textColourId, ActiveTheme::getTextColour());
    commitButton_.setColour(juce::TextButton::buttonColourId,
                            ActiveTheme::getColour(ActiveTheme::BUTTON_ACTIVE));
    commitButton_.setColour(juce::TextButton::textColourOffId, ActiveTheme::getTextColour());
    list_->applyColours();
}

void VersionsContent::lookAndFeelChanged() {
    applyColours();
}

void VersionsContent::paint(juce::Graphics& g) {
    g.fillAll(ActiveTheme::getPanelBackgroundColour());
    g.setColour(ActiveTheme::getBorderColour());
    g.fillRect(0, kBarHeight - 1, getWidth(), 1);

    auto row = workingRowBounds();
    g.setColour(ActiveTheme::getColour(ActiveTheme::SURFACE));
    g.fillRect(row);
    g.setColour(ActiveTheme::getBorderColour());
    g.fillRect(row.removeFromBottom(1));
    row.reduce(kPad, 0);

    const bool uncommitted = working_.since != 0 && working_.matches == 0;
    const auto accent = ActiveTheme::getColour(ActiveTheme::ACCENT_ATTENTION);
    const auto dim = ActiveTheme::getColour(ActiveTheme::TEXT_DIM);
    g.setColour(uncommitted ? accent : dim);
    g.fillEllipse(row.removeFromLeft(kDotSize).withSizeKeepingCentre(kDotSize, kDotSize).toFloat());
    row.removeFromLeft(8);

    juce::String detail = tr("versions.working.none");
    if (working_.matches != 0)
        detail = numbered("versions.working.matches", working_.matches);
    else if (uncommitted)
        detail = numbered("versions.working.since", working_.since);
    drawTwoLines(g, row, tr("versions.working"), FontManager::getInstance().getUIFont(12.0f),
                 ActiveTheme::getTextColour(), detail, uncommitted ? accent : dim);
}

void VersionsContent::resized() {
    auto bar = getLocalBounds().removeFromTop(kBarHeight).withTrimmedBottom(1).reduced(kPad);
    commitButton_.setBounds(bar.removeFromRight(
        juce::GlyphArrangement::getStringWidthInt(FontManager::getInstance().getUIFontBold(12.0f),
                                                  commitButton_.getButtonText()) +
        24));
    bar.removeFromRight(6);
    messageEditor_.setBounds(bar);

    viewport_.setBounds(getLocalBounds().withTrimmedTop(workingRowBounds().getBottom()));
    list_->setSize(viewport_.getMaximumVisibleWidth(), list_->getHeight());
}

juce::Rectangle<int> VersionsContent::workingRowBounds() const {
    return {0, kBarHeight, getWidth(), kRowHeight};
}

void VersionsContent::onActivated() {
    if (stale_)
        refresh();
}

void VersionsContent::visibilityChanged() {
    if (stale_)
        refresh();
}

void VersionsContent::refresh() {
    if (!isShowing()) {
        stale_ = true;
        return;
    }
    stale_ = false;
    auto& projects = ProjectManager::getInstance();
    versions_ = projects.getVersions();
    working_ = projects.getWorkingVersionState();
    list_->update();
    list_->setSize(viewport_.getMaximumVisibleWidth(), list_->getHeight());
    repaint();
}

void VersionsContent::commit() {
    auto& projects = ProjectManager::getInstance();
    if (!projects.hasOpenProject() || !projects.getCurrentProjectFile().existsAsFile()) {
        juce::AlertWindow::showMessageBoxAsync(juce::AlertWindow::InfoIcon,
                                               tr("versions.commit.title"),
                                               tr("versions.alert.save_first"));
        return;
    }
    if (!projects.commitVersion(messageEditor_.getText().trim())) {
        juce::AlertWindow::showMessageBoxAsync(
            juce::AlertWindow::WarningIcon, tr("versions.commit.title"),
            tr("versions.alert.commit_failed") + " " + projects.getLastError());
        return;
    }
    messageEditor_.clear();
}

void VersionsContent::confirmRestore(const ProjectVersion& version) {
    auto body = version.message.isNotEmpty() && version.beforeRestoring == 0
                    ? tr("versions.restore.goes_back").replace("{0}", version.message)
                    : numbered("versions.restore.goes_back_plain", version.number);
    if (working_.matches == 0 && !versions_.empty())
        body << " " << numbered("versions.restore.saved_first", versions_.back().number + 1);
    body << " " << tr("versions.restore.undo_cleared");

    const int number = version.number;
    auto* prompt = new MagdaAlertWindow(numbered("versions.restore.title", number), body,
                                        juce::MessageBoxIconType::NoIcon, this);
    prompt->addButton(tr("versions.restore.button"), 1);
    prompt->addButton(tr("dialogs.cancel"), 0);
    prompt->enterModalState(true, juce::ModalCallbackFunction::create([prompt, number](int result) {
                                delete prompt;
                                if (result == 1)
                                    MenuManager::getInstance().restoreVersion(number);
                            }),
                            false);
}

void VersionsContent::projectOpened(const ProjectInfo&) {
    refresh();
}

void VersionsContent::projectSaved(const ProjectInfo&) {
    refresh();
}

void VersionsContent::projectClosed() {
    refresh();
}

void VersionsContent::projectDirtyStateChanged(bool) {
    refresh();
}

void VersionsContent::projectVersionsChanged() {
    refresh();
}

}  // namespace magda::daw::ui
