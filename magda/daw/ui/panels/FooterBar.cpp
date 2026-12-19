// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "FooterBar.hpp"

#include <BinaryData.h>

#include <cmath>
#include <ranges>

#include "../../../agents/llama_model_manager.hpp"
#include "../../../agents/model_downloader.hpp"
#include "../../api/remote_api_host.hpp"
#include "../../api/remote_clients.hpp"
#include "../../api/remote_proposals.hpp"
#include "../../scripting_app.hpp"
#include "../themes/ActiveTheme.hpp"
#include "../themes/FontManager.hpp"
#include "../utils/ModelDownloadText.hpp"
#include "RemoteApiPopover.hpp"
#include "audio/midi/MidiDeviceMatch.hpp"
#include "core/Config.hpp"
#include "core/StringTable.hpp"
#include "core/TechnicalText.hpp"
#include "core/controllers/ControllerActivation.hpp"
#include "media_db/MediaDbContext.hpp"
#include "media_db/MediaModelDownloader.hpp"
#include "ui/state/ModeContent.hpp"
#include "ui/windows/CommandIDs.hpp"

namespace magda {

namespace {
constexpr int kBadgePadX = 8;
constexpr int kBadgeGap = 6;
constexpr int kBadgeHeight = 20;
constexpr int kBadgeDotSize = 6;
constexpr int kBadgeDotPad = 4;
constexpr int kStripLeftMargin = 12;
constexpr int kLocalModelButtonSize = 20;
constexpr int kLocalModelGap = 5;
constexpr int kLocalModelRightGap = 10;
}  // namespace

FooterBar::FooterBar(juce::ApplicationCommandManager* commands) : infoLine_(commands) {
    addChildComponent(infoLine_);
    setupButtons();
    setupLocalModelButtons();
    setupRemoteButton();
    remote::ProposalBoard::getInstance().addChangeListener(this);
    ViewModeController::getInstance().addListener(this);
    ModeContentRegistry::getInstance().addChangeListener(this);
    refreshRegisteredModes();
    BindingRegistry::getInstance().addListener(this);
    ControllerRegistry::getInstance().addListener(this);
    refreshLiveInputs();
    refreshControllerBadges();
    refreshLocalModelStatus();
    refreshRemoteStatus();
    startTimerHz(2);  // poll for MIDI device hot-plug
    updateButtonStates();
}

FooterBar::~FooterBar() {
    stopTimer();
    remote::ProposalBoard::getInstance().removeChangeListener(this);
    ControllerRegistry::getInstance().removeListener(this);
    BindingRegistry::getInstance().removeListener(this);
    ViewModeController::getInstance().removeListener(this);
    ModeContentRegistry::getInstance().removeChangeListener(this);
    // RAII cleanup handled automatically by ManagedChild
}

bool FooterBar::refreshLiveInputs() {
    auto fresh = juce::MidiInput::getAvailableDevices();
    bool changed = fresh.size() != liveInputs_.size();
    if (!changed) {
        for (int i = 0; i < fresh.size(); ++i) {
            if (fresh[i].identifier != liveInputs_[i].identifier ||
                fresh[i].name != liveInputs_[i].name) {
                changed = true;
                break;
            }
        }
    }
    liveInputs_ = std::move(fresh);
    return changed;
}

void FooterBar::refreshControllerBadges() {
    controllerBadges_.clear();

    // A Lua script and the controller-profile system are mutually exclusive
    // input layers — only one is actually driving the engine at a time. When
    // a script is loaded it owns the strip; the profile pills come back when
    // the script is unloaded.
    auto luaName = scripting_app::activeLuaScriptName();
    lastActiveLuaScriptName_ = luaName;
    if (luaName.isNotEmpty()) {
        ControllerBadge b;
        b.label = luaName;
        b.connected = true;
        auto ports = scripting_app::luaScriptPorts(luaName);
        if (ports.dawInputPort.isNotEmpty()) {
            b.connected = false;
            for (const auto& dev : liveInputs_) {
                if (magda::midi::matches(ports.dawInputPort, dev.identifier, dev.name)) {
                    b.connected = true;
                    break;
                }
            }
        }
        controllerBadges_.push_back(std::move(b));
    } else {
        for (const auto& c : ControllerRegistry::getInstance().all()) {
            if (!BindingRegistry::getInstance().hasAnyBindingForController(c.id))
                continue;

            ControllerBadge b;
            b.label = c.name;
            // Shared connectivity predicate (robust identifier-or-name match);
            // one definition for the footer, controllers dialog, and device dots.
            b.connected = magda::controllers::isControllerConnected(c, liveInputs_);
            controllerBadges_.push_back(std::move(b));
        }
    }

    resized();  // recompute badge hit areas
    repaint();
}

void FooterBar::bindingRegistryChanged(BindingScope /*scope*/) {
    refreshControllerBadges();
}

void FooterBar::controllerRegistryChanged() {
    refreshControllerBadges();
}

void FooterBar::timerCallback() {
    bool needsRefresh = refreshLiveInputs();
    // No listener API on LuaController — poll for a change in the active
    // script so a load / unload from the Controllers dialog reflects in the
    // footer without waiting for a binding-registry change.
    if (scripting_app::activeLuaScriptName() != lastActiveLuaScriptName_)
        needsRefresh = true;
    if (needsRefresh)
        refreshControllerBadges();

    if (refreshLocalModelStatus() | refreshRemoteStatus())
        repaint();
}

void FooterBar::mouseUp(const juce::MouseEvent& e) {
    if (controllerStripArea_.contains(e.getPosition()) && onControllersClicked)
        onControllersClicked();
    if (localModelStripArea_.contains(e.getPosition()) && onLocalModelsClicked)
        onLocalModelsClicked();
    if (linkBadge_ && linkBadge_->hitArea.contains(e.getPosition()) && onAbletonLinkClicked)
        onAbletonLinkClicked();
}

void FooterBar::setAbletonLink(bool on, std::size_t peers) {
    if (!on) {
        linkBadge_.reset();
    } else {
        linkBadge_ = ControllerBadge{
            .label = magda::technicalText(magda::TechnicalTextToken::AbletonLink) +
                     juce::String::fromUTF8(" · ") + juce::String(static_cast<int>(peers)),
            .connected = peers > 0};
    }
    resized();
    repaint();
}

void FooterBar::paint(juce::Graphics& g) {
    g.fillAll(ActiveTheme::getColour(ActiveTheme::PANEL_BACKGROUND));

    // Draw top border
    g.setColour(ActiveTheme::getColour(ActiveTheme::BORDER));
    g.drawLine(0.0f, 0.0f, static_cast<float>(getWidth()), 0.0f, 1.0f);

    if (registeredModesDividerX_ >= 0) {
        const auto top = static_cast<float>((getHeight() - BUTTON_SIZE) / 2 + 6);
        g.drawVerticalLine(registeredModesDividerX_, top, top + BUTTON_SIZE - 12);
    }

    // Enabled-controller badges, left of the local models.
    auto font = FontManager::getInstance().getUIFont(11.0f);
    g.setFont(font);
    std::vector<const ControllerBadge*> badges;
    for (const auto& b : controllerBadges_)
        badges.push_back(&b);
    if (linkBadge_)
        badges.push_back(&*linkBadge_);
    for (const auto* badge : badges) {
        const auto& b = *badge;
        if (b.hitArea.isEmpty())
            continue;
        // Pill background.
        g.setColour(ActiveTheme::getColour(ActiveTheme::SURFACE));
        g.fillRoundedRectangle(b.hitArea.toFloat(), 4.0f);

        // Connection dot — green when the live MIDI port is available, dim
        // grey when the controller is enabled but the port is unplugged.
        auto dotArea = juce::Rectangle<float>(
            static_cast<float>(b.hitArea.getX() + kBadgeDotPad),
            static_cast<float>(b.hitArea.getCentreY() - kBadgeDotSize / 2.0f),
            static_cast<float>(kBadgeDotSize), static_cast<float>(kBadgeDotSize));
        g.setColour(b.connected
                        ? ActiveTheme::getColour(ActiveTheme::ACCENT_POSITIVE).withAlpha(0.95f)
                        : ActiveTheme::getColour(ActiveTheme::TEXT_DIM).withAlpha(0.55f));
        g.fillEllipse(dotArea);

        // Label.
        g.setColour(ActiveTheme::getTextColour());
        auto textArea = b.hitArea;
        textArea.removeFromLeft(kBadgeDotPad + kBadgeDotSize + 4);
        textArea.removeFromRight(kBadgePadX / 2);
        g.drawText(b.label, textArea, juce::Justification::centredLeft, true);
    }

    // Local model buttons use icons for identity and a small dot for state.
    for (const auto& [buttonPtr, state] : std::views::zip(localModelButtons_, localModelStates_)) {
        const auto* button = buttonPtr.get();
        if (button == nullptr || !button->isVisible())
            continue;

        juce::Colour dotColour;
        switch (state) {
            case LocalModelState::Loaded:
                dotColour = ActiveTheme::getColour(ActiveTheme::ACCENT_POSITIVE).withAlpha(0.95f);
                break;
            case LocalModelState::Loading:
            case LocalModelState::Downloading:
                dotColour = ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY).withAlpha(0.95f);
                break;
            case LocalModelState::Idle:
                dotColour = juce::Colour(0xFFE5B84B);
                break;
            case LocalModelState::Unavailable:
                dotColour = ActiveTheme::getColour(ActiveTheme::TEXT_DIM).withAlpha(0.55f);
                break;
        }

        auto dotArea = button->getBounds().toFloat().removeFromBottom(8.0f).removeFromRight(8.0f);
        g.setColour(ActiveTheme::getColour(ActiveTheme::PANEL_BACKGROUND));
        g.fillEllipse(dotArea.expanded(1.5f));
        g.setColour(dotColour);
        g.fillEllipse(dotArea.reduced(1.5f));
    }

    if (remoteButton_ != nullptr && remoteButton_->isVisible()) {
        juce::Colour dotColour;
        switch (remoteState_) {
            case RemoteState::Proposal:
                dotColour = ActiveTheme::getColour(ActiveTheme::ACCENT_ATTENTION);
                break;
            case RemoteState::Connected:
                dotColour = ActiveTheme::getColour(ActiveTheme::ACCENT_POSITIVE).withAlpha(0.95f);
                break;
            case RemoteState::Listening:
                dotColour = ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY);
                break;
            case RemoteState::Off:
                dotColour = ActiveTheme::getColour(ActiveTheme::TEXT_DIM).withAlpha(0.55f);
                break;
        }
        auto dotArea =
            remoteButton_->getBounds().toFloat().removeFromBottom(8.0f).removeFromRight(8.0f);
        g.setColour(ActiveTheme::getColour(ActiveTheme::PANEL_BACKGROUND));
        g.fillEllipse(dotArea.expanded(1.5f));
        g.setColour(dotColour);
        g.fillEllipse(dotArea.reduced(1.5f));
    }

    paintLocalModelDownload(g);
}

void FooterBar::resized() {
    auto bounds = getLocalBounds();

    // Center the view mode buttons horizontally; registered modes sit apart, to their right
    int totalButtonsWidth = NUM_MODES * BUTTON_SIZE + (NUM_MODES - 1) * BUTTON_SPACING;
    int startX = (bounds.getWidth() - totalButtonsWidth) / 2;

    int buttonY = (bounds.getHeight() - BUTTON_SIZE) / 2;

    for (int i = 0; i < NUM_MODES; ++i) {
        int buttonX = startX + i * (BUTTON_SIZE + BUTTON_SPACING);
        modeButtons[static_cast<size_t>(i)]->setBounds(buttonX, buttonY, BUTTON_SIZE, BUTTON_SIZE);
    }

    int buttonX = startX + totalButtonsWidth + BUTTON_SPACING;
    registeredModesDividerX_ = registeredModeButtons_.empty() ? -1 : buttonX;
    buttonX += BUTTON_SPACING;
    for (auto& [mode, button] : registeredModeButtons_) {
        button->setBounds(buttonX, buttonY, BUTTON_SIZE, BUTTON_SIZE);
        buttonX += BUTTON_SIZE + BUTTON_SPACING;
    }

    int centreRight = buttonX - BUTTON_SPACING;
    if (exitModeButton_ != nullptr && dynamic_cast<SvgButton*>(exitModeButton_.get()) != nullptr) {
        exitModeButton_->setBounds(buttonX, buttonY, BUTTON_SIZE, BUTTON_SIZE);
    } else if (exitModeButton_ != nullptr) {
        constexpr int kExitButtonWidth = 96;
        constexpr int kExitButtonHeight = 20;
        exitModeButton_->setBounds(buttonX, (bounds.getHeight() - kExitButtonHeight) / 2,
                                   kExitButtonWidth, kExitButtonHeight);
    }
    if (exitModeButton_ != nullptr && exitModeButton_->isVisible())
        centreRight = exitModeButton_->getRight();

    infoLine_.setBounds(kStripLeftMargin, 0, juce::jmax(0, startX - 12 - kStripLeftMargin),
                        bounds.getHeight());

    const int modelStripWidth =
        NUM_LOCAL_MODELS * kLocalModelButtonSize + (NUM_LOCAL_MODELS - 1) * kLocalModelGap;
    const int collapseLeft = bounds.getRight();
    int modelX = collapseLeft - kLocalModelRightGap - modelStripWidth;
    const int modelY = (bounds.getHeight() - kLocalModelButtonSize) / 2;
    const int minModelX = centreRight + 12;
    const bool hasModelRoom = modelX >= minModelX;
    localModelStripArea_ =
        hasModelRoom ? juce::Rectangle<int>(modelX, modelY, modelStripWidth, kLocalModelButtonSize)
                     : juce::Rectangle<int>();

    const int remoteX = modelX - kLocalModelGap * 2 - kLocalModelButtonSize;
    const bool hasRemoteRoom = hasModelRoom && remoteX >= minModelX;
    if (remoteButton_ != nullptr) {
        remoteButton_->setBounds(hasRemoteRoom
                                     ? juce::Rectangle<int>(remoteX, modelY, kLocalModelButtonSize,
                                                            kLocalModelButtonSize)
                                     : juce::Rectangle<int>());
        remoteButton_->setVisible(hasRemoteRoom);
    }

    for (auto& button : localModelButtons_) {
        if (button == nullptr)
            continue;
        if (hasModelRoom) {
            button->setBounds(modelX, modelY, kLocalModelButtonSize, kLocalModelButtonSize);
            button->setVisible(true);
            modelX += kLocalModelButtonSize + kLocalModelGap;
        } else {
            button->setBounds({});
            button->setVisible(false);
        }
    }

    // Controller badges end just left of the local models. Each pill is a small
    // rounded box with a connection dot + label; badges that would reach the
    // centred view-mode buttons are dropped, last first.
    auto font = FontManager::getInstance().getUIFont(11.0f);
    const int badgeY = (bounds.getHeight() - kBadgeHeight) / 2;
    const int stripRight = (hasRemoteRoom  ? remoteX
                            : hasModelRoom ? localModelStripArea_.getX()
                                           : collapseLeft) -
                           12;
    const int stripLeftLimit = centreRight + 12;
    std::vector<int> badgeWidths;
    int stripWidth = 0;
    for (const auto& b : controllerBadges_) {
        int textW = juce::jmax(40, juce::GlyphArrangement::getStringWidthInt(font, b.label));
        int badgeW = kBadgeDotPad + kBadgeDotSize + 4 + textW + (kBadgePadX / 2);
        const int grown = stripWidth + (badgeWidths.empty() ? 0 : kBadgeGap) + badgeW;
        if (stripRight - grown < stripLeftLimit)
            break;
        stripWidth = grown;
        badgeWidths.push_back(badgeW);
    }
    int x = stripRight - stripWidth;
    controllerStripArea_ = juce::Rectangle<int>(x, badgeY, stripWidth, kBadgeHeight);
    for (size_t i = 0; i < controllerBadges_.size(); ++i) {
        auto& b = controllerBadges_[i];
        if (i >= badgeWidths.size()) {
            b.hitArea = {};  // no room: nothing to draw or click
            continue;
        }
        b.hitArea = juce::Rectangle<int>(x, badgeY, badgeWidths[i], kBadgeHeight);
        x += badgeWidths[i] + kBadgeGap;
    }

    if (linkBadge_) {
        const int textW = juce::GlyphArrangement::getStringWidthInt(font, linkBadge_->label);
        const int badgeW = kBadgeDotPad + kBadgeDotSize + 4 + textW + (kBadgePadX / 2);
        const int linkX = stripRight - stripWidth - (stripWidth > 0 ? kBadgeGap : 0) - badgeW;
        linkBadge_->hitArea = linkX < stripLeftLimit
                                  ? juce::Rectangle<int>()
                                  : juce::Rectangle<int>(linkX, badgeY, badgeW, kBadgeHeight);
    }
}

void FooterBar::viewModeChanged(ViewMode /*mode*/, const AudioEngineProfile& /*profile*/) {
    updateButtonStates();
}

void FooterBar::setupButtons() {
    // Icon data for each mode: Session=Live, Arrangement=Arrange, Mix
    struct IconData {
        const char* data;
        int size;
        ViewMode mode;
        const char* name;
        const char* tooltipKey;
        juce::Colour accent;
        int commandId;
    };

    const std::array<IconData, NUM_MODES> icons = {{
        {BinaryData::iconsessionboldm_svg, BinaryData::iconsessionboldm_svgSize, ViewMode::Live,
         "Session", "footer.tooltip.session", ActiveTheme::getColour(ActiveTheme::ACCENT_POSITIVE),
         CommandIDs::showLiveView},
        {BinaryData::iconarrangementboldm_svg, BinaryData::iconarrangementboldm_svgSize,
         ViewMode::Arrange, "Arrangement", "footer.tooltip.arrangement",
         ActiveTheme::getColour(ActiveTheme::ACCENT_ATTENTION), CommandIDs::showArrangeView},
        {BinaryData::iconmixboldm_svg, BinaryData::iconmixboldm_svgSize, ViewMode::Mix, "Mix",
         "footer.tooltip.mix", ActiveTheme::getColour(ActiveTheme::ACCENT_MODULATION),
         CommandIDs::showMixView},
    }};

    for (size_t i = 0; i < NUM_MODES; ++i) {
        // Create button using RAII wrapper
        modeButtons[i] = magda::ManagedChild<SvgButton>::create(icons[i].name, icons[i].data,
                                                                static_cast<size_t>(icons[i].size));

        modeButtons[i]->setTooltip(tr(icons[i].tooltipKey));
        InfoLine::setCommand(*modeButtons[i], icons[i].commandId);
        modeButtons[i]->setClickingTogglesState(false);
        modeButtons[i]->onClick = [mode = icons[i].mode]() {
            ViewModeController::getInstance().setViewMode(mode);
        };

        // Per-stage accent — same restrained palette the mixer uses for track
        // strips: muted normal/hover, full-strength accent on the active stage
        // with a low-alpha tint behind it.
        modeButtons[i]->setNormalColor(ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
        modeButtons[i]->setHoverColor(ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY));
        modeButtons[i]->setActiveColor(icons[i].accent);
        modeButtons[i]->setActiveBackgroundColor(icons[i].accent.withAlpha(0.2f));
        modeButtons[i]->setIconPadding(BUTTON_ICON_PADDING);

        addAndMakeVisible(*modeButtons[i]);  // Safe with ManagedChild
    }
}

void FooterBar::refreshRegisteredModes() {
    registeredModeButtons_.clear();
    for (const auto& [mode, content] : ModeContentRegistry::getInstance().all()) {
        if (content.iconSvg.isEmpty())
            continue;
        const auto svg = content.iconSvg.toStdString();
        auto button = std::make_unique<SvgButton>(content.label, svg.data(), svg.size());
        button->setTooltip(content.label);
        button->setClickingTogglesState(false);
        button->setNormalColor(ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
        button->setHoverColor(ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY));
        button->setActiveColor(content.accent);
        button->setActiveBackgroundColor(content.accent.withAlpha(0.2f));
        button->setIconPadding(BUTTON_ICON_PADDING);
        button->onClick = [mode = mode]() { ViewModeController::getInstance().setViewMode(mode); };
        addAndMakeVisible(*button);
        registeredModeButtons_.emplace_back(mode, std::move(button));
    }
    updateButtonStates();
    resized();
}

void FooterBar::updateExitModeButton(ViewMode currentMode) {
    const auto* content = ModeContentRegistry::getInstance().find(currentMode);
    if (content == nullptr || !ViewModeController::getInstance().isExclusive(currentMode)) {
        if (exitModeButton_)
            exitModeButton_->setVisible(false);
        return;
    }

    const auto text = "Exit " + content->label;
    if (content->exitIconSvg.isNotEmpty()) {
        const auto svg = content->exitIconSvg.toStdString();
        auto button = std::make_unique<SvgButton>(text, svg.data(), svg.size());
        button->setNormalColor(ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
        button->setHoverColor(ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY));
        // A secondary action beside the mode icons, so its glyph is drawn smaller.
        button->setIconPadding(7.0f);
        exitModeButton_ = std::move(button);
    } else {
        exitModeButton_ = std::make_unique<juce::TextButton>(text);
    }
    exitModeButton_->setTooltip(text);
    exitModeButton_->onClick = []() { ViewModeController::getInstance().exitExclusiveMode(); };
    addAndMakeVisible(*exitModeButton_);
    resized();
}

void FooterBar::changeListenerCallback(juce::ChangeBroadcaster* source) {
    if (source == &remote::ProposalBoard::getInstance()) {
        if (refreshRemoteStatus())
            repaint();
        return;
    }
    refreshRegisteredModes();
}

void FooterBar::updateButtonStates() {
    auto& controller = ViewModeController::getInstance();
    auto currentMode = controller.getViewMode();

    const std::array<ViewMode, NUM_MODES> modes = {ViewMode::Live, ViewMode::Arrange,
                                                   ViewMode::Mix};

    for (size_t i = 0; i < NUM_MODES; ++i) {
        bool isActive = (modes[i] == currentMode);
        modeButtons[i]->setActive(isActive);
        modeButtons[i]->setEnabled(controller.canSwitchTo(modes[i]));
    }

    for (auto& [mode, button] : registeredModeButtons_) {
        button->setActive(mode == currentMode);
        button->setEnabled(controller.canSwitchTo(mode));
    }
    updateExitModeButton(currentMode);

    repaint();
}

void FooterBar::setupLocalModelButtons() {
    struct LocalModelIcon {
        const char* name;
        const char* data;
        int size;
    };

    const std::array<LocalModelIcon, NUM_LOCAL_MODELS> icons = {{
        {"LocalLLM", BinaryData::aisounddesigner_svg, BinaryData::aisounddesigner_svgSize},
        {"SampleAnalyzer", BinaryData::database_svg, BinaryData::database_svgSize},
    }};

    for (size_t i = 0; i < icons.size(); ++i) {
        localModelButtons_[i] = std::make_unique<SvgButton>(icons[i].name, icons[i].data,
                                                            static_cast<size_t>(icons[i].size));
        localModelButtons_[i]->setNormalColor(ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
        localModelButtons_[i]->setHoverColor(ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY));
        localModelButtons_[i]->setPressedColor(ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY));
        localModelButtons_[i]->setIconPadding(3.0f);
        localModelButtons_[i]->onClick = [this, i]() {
            if (i == 0 && ModelDownloadManager::getInstance().status().transferring())
                showLocalModelDownloadMenu();
            else if (onLocalModelsClicked)
                onLocalModelsClicked();
        };
        addAndMakeVisible(*localModelButtons_[i]);
    }
}

bool FooterBar::refreshLocalModelStatus() {
    std::array<LocalModelState, NUM_LOCAL_MODELS> nextStates = localModelStates_;
    std::array<juce::String, NUM_LOCAL_MODELS> tooltips;

    auto& llama = LlamaModelManager::getInstance();
    const auto configuredModelPath = juce::String(Config::getInstance().getLocalModelPath());
    const bool hasConfiguredLocalModel =
        configuredModelPath.isNotEmpty() && juce::File(configuredModelPath).existsAsFile();

    const auto download = ModelDownloadManager::getInstance().status();
    float downloadFraction = 0.0f;

    if (download.transferring() || download.phase == ModelDownloadManager::Phase::Verifying) {
        nextStates[0] = LocalModelState::Downloading;
        const bool checking = !download.transferring();
        const auto reached = checking ? download.bytesChecked : download.bytesDone;
        if (download.bytesTotal > 0)
            downloadFraction = static_cast<float>(static_cast<double>(reached) /
                                                  static_cast<double>(download.bytesTotal));
        tooltips[0] = checking ? tr("footer.tooltip.model_checking")
                                     .replace("{0}", juce::String(downloadCheckedPercent(download)))
                               : tr("footer.tooltip.model_downloading")
                                     .replace("{0}", downloadProgressText(download, true));
    } else if (llama.isLoaded()) {
        nextStates[0] = LocalModelState::Loaded;
        tooltips[0] = "Local LLM: loaded";
    } else if (llama.isLoading()) {
        nextStates[0] = LocalModelState::Loading;
        tooltips[0] = "Local LLM: loading";
    } else if (hasConfiguredLocalModel) {
        nextStates[0] = LocalModelState::Idle;
        tooltips[0] = "Local LLM: configured";
    } else {
        nextStates[0] = LocalModelState::Unavailable;
        tooltips[0] = "Local LLM: not configured";
    }

    auto& mediaCtx = magda::media::MediaDbContext::getInstance();
    const bool analyzerInstalled = magda::media::MediaModelDownloader::isInstalled(
        magda::media::MediaModelDownloader::Bundle::SampleTagger);
    const bool analyzerLoaded = mediaCtx.isAudioEncoderLoaded() && mediaCtx.isTextEncoderLoaded() &&
                                mediaCtx.isTokenizerLoaded();

    if (analyzerLoaded) {
        nextStates[1] = LocalModelState::Loaded;
        tooltips[1] = "Sample Analyzer: loaded";
    } else if (mediaCtx.isLoadInProgress()) {
        nextStates[1] = LocalModelState::Loading;
        tooltips[1] = "Sample Analyzer: loading";
    } else if (analyzerInstalled) {
        nextStates[1] = LocalModelState::Idle;
        tooltips[1] = "Sample Analyzer: installed";
    } else {
        nextStates[1] = LocalModelState::Unavailable;
        tooltips[1] = "Sample Analyzer: not installed";
    }

    bool changed = nextStates != localModelStates_ ||
                   std::abs(downloadFraction - localModelDownloadFraction_) > 0.001f;
    localModelStates_ = nextStates;
    localModelDownloadFraction_ = downloadFraction;

    for (size_t i = 0; i < localModelButtons_.size(); ++i) {
        if (localModelButtons_[i] == nullptr)
            continue;
        if (localModelButtons_[i]->getTooltip() != tooltips[i]) {
            localModelButtons_[i]->setTooltip(tooltips[i]);
            changed = true;
        }
    }

    return changed;
}

void FooterBar::paintLocalModelDownload(juce::Graphics& g) const {
    const auto* button = localModelButtons_[0].get();
    if (button == nullptr || !button->isVisible() ||
        localModelStates_[0] != LocalModelState::Downloading)
        return;

    const auto bounds = button->getBounds().toFloat();
    const auto radius = bounds.getWidth() * 0.5f + 1.5f;
    const auto centre = bounds.getCentre();
    const juce::PathStrokeType stroke(1.5f, juce::PathStrokeType::curved,
                                      juce::PathStrokeType::rounded);

    juce::Path track;
    track.addCentredArc(centre.x, centre.y, radius, radius, 0.0f, 0.0f,
                        juce::MathConstants<float>::twoPi, true);
    g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_DIM).withAlpha(0.35f));
    g.strokePath(track, stroke);

    if (localModelDownloadFraction_ <= 0.0f)
        return;

    juce::Path progress;
    progress.addCentredArc(centre.x, centre.y, radius, radius, 0.0f, 0.0f,
                           juce::MathConstants<float>::twoPi * localModelDownloadFraction_, true);
    g.setColour(ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY));
    g.strokePath(progress, stroke);
}

void FooterBar::showLocalModelDownloadMenu() {
    juce::PopupMenu menu;
    menu.addItem(1, tr("footer.menu.cancel_download"));
    menu.addItem(2, tr("footer.menu.open_local_settings"));

    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(localModelButtons_[0].get()),
                       [safeThis = juce::Component::SafePointer<FooterBar>(this)](int result) {
                           if (result == 1)
                               ModelDownloadManager::getInstance().cancel();
                           else if (result == 2 && safeThis != nullptr &&
                                    safeThis->onLocalModelsClicked)
                               safeThis->onLocalModelsClicked();
                       });
}

void FooterBar::setupRemoteButton() {
    remoteButton_ = std::make_unique<SvgButton>("RemoteApi", BinaryData::remoteapi_svg,
                                                static_cast<size_t>(BinaryData::remoteapi_svgSize));
    remoteButton_->setNormalColor(ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
    remoteButton_->setHoverColor(ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY));
    remoteButton_->setPressedColor(ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY));
    remoteButton_->setIconPadding(3.0f);
    remoteButton_->onClick = [this] { showRemotePopover(); };
    addAndMakeVisible(*remoteButton_);
}

bool FooterBar::refreshRemoteStatus() {
    auto* host = remote::activeHost();
    const auto connected = host != nullptr ? activeRemoteClients(*host).size() : 0;
    auto next = RemoteState::Off;
    if (remote::ProposalBoard::getInstance().pending())
        next = RemoteState::Proposal;
    else if (connected > 0)
        next = RemoteState::Connected;
    else if (host != nullptr && host->isRunning())
        next = RemoteState::Listening;

    juce::String tooltip;
    switch (next) {
        case RemoteState::Proposal:
            tooltip = tr("footer.tooltip.remote_proposal");
            break;
        case RemoteState::Connected:
            tooltip = connected == 1
                          ? tr("footer.tooltip.remote_one_client")
                          : tr("footer.tooltip.remote_many_clients")
                                .replace("{0}", juce::String(static_cast<int>(connected)));
            break;
        case RemoteState::Listening:
            tooltip = tr("footer.tooltip.remote_listening");
            break;
        case RemoteState::Off:
            tooltip = tr("footer.tooltip.remote_off");
            break;
    }
    if (remoteButton_ != nullptr && remoteButton_->getTooltip() != tooltip)
        remoteButton_->setTooltip(tooltip);

    const bool changed = next != remoteState_;
    remoteState_ = next;
    return changed;
}

void FooterBar::showRemotePopover() {
    auto popover = std::make_unique<RemoteApiPopover>();
    juce::Component::SafePointer<FooterBar> safeThis(this);
    popover->onOpenSettings = [safeThis] {
        if (safeThis != nullptr && safeThis->onRemoteClientsClicked)
            safeThis->onRemoteClientsClicked();
    };
    juce::CallOutBox::launchAsynchronously(std::move(popover), remoteButton_->getScreenBounds(),
                                           nullptr);
}

}  // namespace magda
