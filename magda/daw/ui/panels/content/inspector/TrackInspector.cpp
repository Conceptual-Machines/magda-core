// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "TrackInspector.hpp"

#include <BinaryData.h>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <ranges>
#include <vector>

#include "../../../audio/MidiBridge.hpp"
#include "../../../components/common/MasterSpeakerButton.hpp"
#include "../../../components/mixer/LevelMeterScale.hpp"
#include "../../../engine/AudioEngine.hpp"
#include "../../components/chain/layout/NodeHeaderStyles.hpp"
#include "../../components/common/ColourSwatch.hpp"
#include "../../components/common/Toast.hpp"
#include "../../components/mixer/RoutingSyncHelper.hpp"
#include "../../components/mixer/SendRowControls.hpp"
#include "../../state/TimelineController.hpp"
#include "../../themes/ActiveTheme.hpp"
#include "../../themes/DialogLookAndFeel.hpp"
#include "../../themes/FontManager.hpp"
#include "../../themes/SmallButtonLookAndFeel.hpp"
#include "core/AutomationManager.hpp"
#include "core/ClipManager.hpp"
#include "core/Config.hpp"
#include "core/StringTable.hpp"
#include "core/TechnicalText.hpp"
#include "core/TrackAvailability.hpp"
#include "core/TrackPropertyCommands.hpp"
#include "core/UndoManager.hpp"
#include "project/ProjectManager.hpp"

namespace magda::daw::ui {
namespace {

// The role icon's place on the name field, from its left edge.
constexpr int kRoleIconSize = 18;
constexpr int kRoleIconInset = 6;

/// A routing icon that opens the MIDI channel menu, badged with the channel once one is set
/// (#2209). Dim at rest, like the icons beside it.
class MidiChannelIcon final : public juce::DrawableButton {
  public:
    explicit MidiChannelIcon(const juce::String& name)
        : juce::DrawableButton(name, juce::DrawableButton::ImageFitted) {
        setMouseCursor(juce::MouseCursor::PointingHandCursor);
    }

    /// Also after the icon image is rebuilt, which dims it.
    void setChannel(int channel) {
        channel_ = channel;
        updateAlpha();
        repaint();
    }

    void mouseEnter(const juce::MouseEvent& e) override {
        juce::DrawableButton::mouseEnter(e);
        updateAlpha();
    }

    void mouseExit(const juce::MouseEvent& e) override {
        juce::DrawableButton::mouseExit(e);
        updateAlpha();
    }

    int channel() const {
        return channel_;
    }

    void paintOverChildren(juce::Graphics& g) override {
        if (channel_ == 0)
            return;
        const auto text = juce::String(channel_);
        const auto font = FontManager::getInstance().getUIFontBold(8.0f);
        const auto width =
            std::max(10.0f, juce::GlyphArrangement::getStringWidth(font, text) + 4.0f);
        const auto badge = juce::Rectangle<float>(width, 10.0f)
                               .withPosition(static_cast<float>(getWidth()) - width,
                                             static_cast<float>(getHeight()) - 10.0f);
        g.setColour(ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY));
        g.fillRoundedRectangle(badge, 3.0f);
        g.setColour(ActiveTheme::getColour(ActiveTheme::BACKGROUND));
        g.setFont(font);
        g.drawText(text, badge, juce::Justification::centred, false);
    }

  private:
    // Brighter under the mouse, so the icon reads as a control.
    void updateAlpha() {
        setAlpha(channel_ != 0 ? 1.0f : (isMouseOver() ? 0.75f : 0.38f));
    }

    int channel_ = 0;
};
void useLocalizedLabelPainter(juce::Label& label) {
    label.setLookAndFeel(&DialogLookAndFeel::getInstance());
}

void clearLocalizedLabelPainter(juce::Label& label) {
    label.setLookAndFeel(nullptr);
}

// Inspector-tuned metrics for the shared track_controls layout. The control
// sizes match the arrange track headers; only the row height differs.
magda::track_controls::Metrics inspectorControlMetrics() {
    magda::track_controls::Metrics m;
    m.rowH = 22;
    m.buttonW = 26;
    m.buttonH = 22;  // the gain / pan row height, so the whole row lines up
    m.cellW = 26;
    m.gap = 4;
    m.rowGap = 4;
    m.iconW = 16;
    m.ddGap = 4;
    return m;
}

/// The enable switch for @p trackId, saying why when a missing device holds it off (#3101).
void showTrackEnabled(SvgButton& button, magda::TrackId trackId) {
    auto& tracks = magda::TrackManager::getInstance();
    button.setToggleState(tracks.isTrackEnabled(trackId), juce::dontSendNotification);
    const auto missing = magda::unavailableDevicesText(tracks.getUnavailableDeviceNames(trackId));
    button.setTooltip(missing.isNotEmpty() ? missing : tr("tracks.enable.tooltip"));
}

/// Switch each of @p trackIds, and say why for any that is refused.
template <typename TrackIds> void requestTracksEnabled(const TrackIds& trackIds, bool enabled) {
    juce::StringArray refusals;
    for (const auto trackId : trackIds)
        if (const auto refusal = magda::switchTrackEnabled(trackId, enabled); refusal.isNotEmpty())
            refusals.addIfNotAlreadyThere(refusal);
    if (!refusals.isEmpty())
        Toast::showGlobal(refusals.joinIntoString("\n"), 5000);
}
}  // namespace

TrackInspector::TrackInspector() {
    addChildComponent(masterView_);

    // Track name
    trackNameLabel_.setText(tr("inspector.name"), juce::dontSendNotification);
    trackNameLabel_.setFont(FontManager::getInstance().getUIFont(11.0f));
    addAndMakeVisible(trackNameLabel_);

    trackNameValue_.setFont(FontManager::getInstance().getTrackNameFont(13.0f));
    trackNameValue_.setEditable(true);
    trackNameValue_.onTextChange = [this]() {
        // The master track cannot be renamed; its name is fixed.
        if (selectedTrackId_ != magda::INVALID_TRACK_ID &&
            selectedTrackId_ != magda::MASTER_TRACK_ID) {
            magda::UndoManager::getInstance().executeCommand(
                std::make_unique<magda::SetTrackNameCommand>(selectedTrackId_,
                                                             trackNameValue_.getText()));
        }
    };
    addAndMakeVisible(trackNameValue_);
    trackNameValue_.setTooltip(tr("inspector.track_name.tooltip"));
    addChildComponent(roleIcon_);
    nameBorder_ = trackNameValue_.getBorderSize();
    nameHoverListener_.onCheck = [this] { return refreshNameHover(); };
    trackNameValue_.addMouseListener(&nameHoverListener_, true);
    roleIcon_.setShowsEmptySlot(false);
    roleIcon_.addMouseListener(&nameHoverListener_, false);
    trackNameValue_.onEditorShow = [this] { applyNameIndent(); };

    // Colour swatch
    colourSwatch_ = std::make_unique<magda::ColourSwatch>();
    auto* swatch = static_cast<magda::ColourSwatch*>(colourSwatch_.get());
    swatch->setTooltip(tr("tracks.colour.tooltip"));
    swatch->onColourClicked = [this, swatch]() { showColourMenu(swatch); };
    // Right-clicking the name also picks the colour.
    namePopupListener_.onPopup = [this]() { showColourMenu(&trackNameValue_); };
    trackNameValue_.addMouseListener(&namePopupListener_, false);
    addAndMakeVisible(*colourSwatch_);

    // MAGDA glyph shown in the master track's (empty) colour-swatch slot.
    masterGlyph_ =
        std::make_unique<juce::DrawableButton>("masterGlyph", juce::DrawableButton::ImageFitted);
    {
        auto glyph = juce::Drawable::createFromImageData(BinaryData::BoldMGlyph_svg,
                                                         BinaryData::BoldMGlyph_svgSize);
        if (glyph)
            glyph->replaceColour(juce::Colour(0xFF0A0A0A), ActiveTheme::getSecondaryTextColour());
        masterGlyph_->setImages(glyph.get());
    }
    masterGlyph_->setEdgeIndent(0);
    masterGlyph_->setInterceptsMouseClicks(false, false);
    masterGlyph_->setColour(juce::DrawableButton::backgroundColourId,
                            juce::Colours::transparentBlack);
    addChildComponent(*masterGlyph_);

    // Mute button (arrange track-header style)
    muteButton_ = std::make_unique<SvgButton>(
        "mute", BinaryData::master_on_svg, BinaryData::master_on_svgSize,
        BinaryData::master_off_svg, BinaryData::master_off_svgSize);
    configureMasterSpeakerButton(*muteButton_);
    // v1: mute, solo, record, monitor and automation keep the neutral chip and carry their
    // state in the glyph. Paddings land the track headers' glyph sizes on 26x22 buttons.
    muteButton_->setIconPadding(7.0f);
    muteButton_->setTooltip(tr("tracks.mute.tooltip"));
    muteButton_->onClick = [this]() {
        if (selectedTrackId_ != magda::INVALID_TRACK_ID) {
            if (selectedTrackId_ == magda::MASTER_TRACK_ID)
                magda::UndoManager::getInstance().executeCommand(
                    std::make_unique<magda::SetMasterMuteCommand>(muteButton_->getToggleState()));
            else
                magda::UndoManager::getInstance().executeCommand(
                    std::make_unique<magda::SetTrackMuteCommand>(selectedTrackId_,
                                                                 muteButton_->getToggleState()));
        }
    };
    addAndMakeVisible(*muteButton_);

    // Speaker icon button (used for master mute instead of "M" text)
    speakerButton_ = magda::makeMasterSpeakerButton();
    speakerButton_->setIconPadding(7.0f);
    speakerButton_->onClick = [this]() {
        magda::UndoManager::getInstance().executeCommand(
            std::make_unique<magda::SetMasterMuteCommand>(speakerButton_->getToggleState()));
    };
    addChildComponent(*speakerButton_);  // Hidden by default

    // Chord audition: the same 3-state control (Silent / Audible / Solo) as the
    // chord track header, folding mute / solo / monitor into one chord glyph.
    chordSpeakerButton_ = std::make_unique<ChordAuditionControl>();
    chordSpeakerButton_->getTrackId = [this]() { return selectedTrackId_; };
    addChildComponent(*chordSpeakerButton_);  // Hidden by default

    // Solo button (arrange track-header style)
    soloButton_ =
        std::make_unique<SvgButton>("solo", BinaryData::solo_svg, BinaryData::solo_svgSize);
    configureSoloButton(*soloButton_);
    soloButton_->setIconPadding(6.5f);
    soloButton_->setTooltip(tr("tracks.solo.tooltip"));
    soloButton_->onClick = [this]() {
        if (selectedTrackId_ != magda::INVALID_TRACK_ID) {
            magda::UndoManager::getInstance().executeCommand(
                std::make_unique<magda::SetTrackSoloCommand>(selectedTrackId_,
                                                             soloButton_->getToggleState()));
        }
    };
    addAndMakeVisible(*soloButton_);

    // Record button (arrange track-header style)
    recordButton_ = std::make_unique<SvgButton>("record", BinaryData::track_record_svg,
                                                BinaryData::track_record_svgSize);
    configureRecordArmButton(*recordButton_);
    recordButton_->setIconPadding(6.5f);
    recordButton_->setTooltip(tr("tracks.record.tooltip"));
    recordButton_->onClick = [this]() {
        DBG("TrackInspector::recordButton clicked - trackId="
            << selectedTrackId_ << " toggleState=" << (int)recordButton_->getToggleState());
        if (selectedTrackId_ != magda::INVALID_TRACK_ID) {
            magda::TrackManager::getInstance().setTrackRecordArmed(selectedTrackId_,
                                                                   recordButton_->getToggleState());
        }
    };
    addAndMakeVisible(*recordButton_);

    // Track enable/disable: the same chain power as the track chain header's power button,
    // and drawn like it: the power glyph, green while on, on the neutral chip.
    enableButton_ =
        std::make_unique<SvgButton>("enable", BinaryData::power_svg, BinaryData::power_svgSize);
    enableButton_->setNormalBackgroundColor(ActiveTheme::getColour(ActiveTheme::SURFACE));
    enableButton_->setTintedChip(ActiveTheme::DEVICE_GREEN);
    enableButton_->setBorderColor(ActiveTheme::getColour(ActiveTheme::BORDER));
    enableButton_->setStateColourReplacement(juce::Colour(0xFFE6E6E6), ActiveTheme::ICON_NEUTRAL,
                                             ActiveTheme::DEVICE_GREEN);
    enableButton_->setBorderThickness(1.0f);
    enableButton_->setIconPadding(6.5f);
    enableButton_->setTooltip(tr("tracks.enable.tooltip"));
    enableButton_->setClickingTogglesState(true);
    enableButton_->onClick = [this]() {
        if (selectedTrackId_ != magda::INVALID_TRACK_ID) {
            requestTracksEnabled(std::vector{selectedTrackId_}, enableButton_->getToggleState());
            showTrackEnabled(*enableButton_, selectedTrackId_);
        }
    };
    addAndMakeVisible(*enableButton_);

    // Input-monitor: 3-state control (Off / In / Auto). It reads/writes the mode
    // itself; the lambdas resolve single- vs multi-track selection dynamically so
    // they don't need rewiring when the selection changes.
    monitorButton_.getTrackId = [this]() {
        if (isMultiTrackMode_ && !selectedTrackIds_.empty())
            return *selectedTrackIds_.begin();
        return selectedTrackId_;
    };
    monitorButton_.getTargets = [this]() {
        if (isMultiTrackMode_)
            return std::vector<magda::TrackId>(selectedTrackIds_.begin(), selectedTrackIds_.end());
        return std::vector<magda::TrackId>{selectedTrackId_};
    };
    monitorButton_.setIconPadding(7.0f);  // wide glyph: width-limited, so not raised with the row
    addAndMakeVisible(monitorButton_);

    // Automation indicator — mirrors the arrange track-header automation button.
    // Lights purple when the track has automation, and clicking it collapses /
    // expands the "Automated" section below.
    automationIndicator_ = std::make_unique<SvgButton>("Automation", BinaryData::automation_svg,
                                                       BinaryData::automation_svgSize);
    automationIndicator_->setBorderColor(ActiveTheme::getColour(ActiveTheme::BORDER));
    automationIndicator_->setNormalBackgroundColor(ActiveTheme::getColour(ActiveTheme::SURFACE));
    automationIndicator_->setActiveBackgroundColor(ActiveTheme::SURFACE);
    automationIndicator_->setStateColourReplacement(
        juce::Colour(0xFFB3B3B3), ActiveTheme::ICON_NEUTRAL, ActiveTheme::ACCENT_MODULATION);
    automationIndicator_->setIconPadding(7.0f);
    automationIndicator_->setTooltip(tr("inspector.automated.tooltip"));
    automationIndicator_->onClick = [this]() {
        automatedSectionExpanded_ = !automatedSectionExpanded_;
        updateAutomatedParametersSummary();
        resized();
        repaint();
    };
    addChildComponent(*automationIndicator_);

    // Gain label (TCP style - draggable dB display)
    gainLabel_ =
        std::make_unique<magda::DraggableValueLabel>(magda::DraggableValueLabel::Format::Decibels);
    gainLabel_->setRange(-60.0, 6.0, 0.0);  // -60 to +6 dB, default 0 dB
    gainLabel_->setFillProportionMapper(magda::level_meter_scale::dbFillProportion);
    gainLabel_->onValueChange = [this]() {
        if (selectedTrackId_ != magda::INVALID_TRACK_ID) {
            double db = gainLabel_->getValue();
            float gain = (db <= -60.0f) ? 0.0f : std::pow(10.0f, static_cast<float>(db) / 20.0f);
            if (selectedTrackId_ == magda::MASTER_TRACK_ID)
                magda::UndoManager::getInstance().executeCommand(
                    std::make_unique<magda::SetMasterVolumeCommand>(gain));
            else
                magda::UndoManager::getInstance().executeCommand(
                    std::make_unique<magda::SetTrackVolumeCommand>(selectedTrackId_, gain));
        }
    };
    gainLabel_->setTooltip(tr("tracks.volume.tooltip"));
    addAndMakeVisible(*gainLabel_);

    // Pan label (TCP style - draggable L/C/R display)
    panLabel_ =
        std::make_unique<magda::DraggableValueLabel>(magda::DraggableValueLabel::Format::Pan);
    panLabel_->setRange(-1.0, 1.0, 0.0);  // -1 (L) to +1 (R), default center
    panLabel_->onValueChange = [this]() {
        if (selectedTrackId_ == magda::INVALID_TRACK_ID)
            return;
        auto pan = static_cast<float>(panLabel_->getValue());
        if (panLabel_->isDragging()) {
            // Apply directly during drag (no undo command per pixel)
            if (selectedTrackId_ == magda::MASTER_TRACK_ID)
                magda::TrackManager::getInstance().setMasterPan(pan);
            else
                magda::TrackManager::getInstance().setTrackPan(selectedTrackId_, pan);
        } else {
            // Non-drag changes (keyboard edit, double-click reset)
            if (selectedTrackId_ == magda::MASTER_TRACK_ID)
                magda::UndoManager::getInstance().executeCommand(
                    std::make_unique<magda::SetMasterPanCommand>(pan));
            else
                magda::UndoManager::getInstance().executeCommand(
                    std::make_unique<magda::SetTrackPanCommand>(selectedTrackId_, pan));
        }
    };
    panLabel_->onDragEnd = [this](double startValue) {
        if (selectedTrackId_ == magda::INVALID_TRACK_ID)
            return;
        auto oldPan = static_cast<float>(startValue);
        auto newPan = static_cast<float>(panLabel_->getValue());
        if (selectedTrackId_ == magda::MASTER_TRACK_ID)
            magda::UndoManager::getInstance().executeCommand(
                std::make_unique<magda::SetMasterPanCommand>(oldPan, newPan));
        else
            magda::UndoManager::getInstance().executeCommand(
                std::make_unique<magda::SetTrackPanCommand>(selectedTrackId_, oldPan, newPan));
    };
    panLabel_->setTooltip(tr("tracks.pan.tooltip"));
    addAndMakeVisible(*panLabel_);

    automatedSectionLabel_.setText(tr("inspector.automated"), juce::dontSendNotification);
    automatedSectionLabel_.setFont(FontManager::getInstance().getUIFont(11.0f));
    automatedSectionLabel_.setColour(juce::Label::textColourId,
                                     ActiveTheme::getSecondaryTextColour());
    addAndMakeVisible(automatedSectionLabel_);

    automatedParamsLabel_.setFont(FontManager::getInstance().getUIFont(10.0f));
    automatedParamsLabel_.setColour(juce::Label::textColourId, ActiveTheme::getTextColour());
    automatedParamsLabel_.setJustificationType(juce::Justification::topLeft);
    addAndMakeVisible(automatedParamsLabel_);

    // Section headers fold their section, like the clip inspector's
    for (auto* header : {&routingHeader_, &sendsHeader_, &fxHeader_, &clipsHeader_}) {
        header->onCollapsedChanged = [this]() {
            showTrackControls(controlsShown_);
            repaint();
        };
        addChildComponent(*header);
    }
    routingHeader_.setText(tr("inspector.routing"));
    sendsHeader_.setText(tr("inspector.sends"));
    fxHeader_.setText(tr("inspector.fx"));
    clipsHeader_.setText(tr("inspector.clips"));

    // Input type selector (hidden, kept for internal state)
    inputTypeSelector_ = std::make_unique<magda::InputTypeSelector>();

    // Audio input selector
    audioInputSelector_ =
        std::make_unique<magda::RoutingSelector>(magda::RoutingSelector::Type::AudioIn);
    audioInputSelector_->setSelectedId(1);
    audioInputSelector_->setEnabled(false);  // Disabled by default (MIDI input active)
    addAndMakeVisible(*audioInputSelector_);

    // MIDI input selector
    inputSelector_ = std::make_unique<magda::RoutingSelector>(magda::RoutingSelector::Type::MidiIn);
    addAndMakeVisible(*inputSelector_);

    // Audio output selector
    outputSelector_ =
        std::make_unique<magda::RoutingSelector>(magda::RoutingSelector::Type::AudioOut);
    addAndMakeVisible(*outputSelector_);

    // MIDI output selector
    midiOutputSelector_ =
        std::make_unique<magda::RoutingSelector>(magda::RoutingSelector::Type::MidiOut);
    midiOutputSelector_->setSelectedId(1);   // "None"
    midiOutputSelector_->setEnabled(false);  // Disabled by default
    addAndMakeVisible(*midiOutputSelector_);
    for (auto* selector : {audioInputSelector_.get(), inputSelector_.get(), outputSelector_.get(),
                           midiOutputSelector_.get()})
        selector->setFieldStyle(true);

    // Column header labels for routing selectors. "Audio" and "MIDI" are kept
    // as fixed technical tokens so the paired headers render at the same base
    // (Latin) size — a translated "Audio" would scale with the localized font
    // and tower over the fixed "MIDI" next to it.
    addAndMakeVisible(audioColumnLabel_);
    addAndMakeVisible(midiColumnLabel_);

    // I/O routing icons (non-interactive visual indicators). The tint is baked
    // into the drawables, so applyThemeColours rebuilds them on theme change.
    // On a track with MIDI, each icon opens its MIDI channel menu (#2209).
    auto inputDrawable = std::make_unique<MidiChannelIcon>("inputIcon");
    inputDrawable->setTooltip("MIDI input channel");
    inputDrawable->onClick = [this] { showMidiChannelMenu(true); };
    inputIcon_ = std::move(inputDrawable);
    addAndMakeVisible(*inputIcon_);

    auto outputDrawable = std::make_unique<MidiChannelIcon>("outputIcon");
    outputDrawable->setTooltip("MIDI Out channel");
    outputDrawable->onClick = [this] { showMidiChannelMenu(false); };
    outputIcon_ = std::move(outputDrawable);
    addAndMakeVisible(*outputIcon_);

    // Send/Receive section
    addSendButton_ =
        std::make_unique<SvgButton>("AddSend", BinaryData::add_svg, BinaryData::add_svgSize);
    addSendButton_->setTooltip(tr("tracks.add_send.tooltip"));
    addSendButton_->setIconPadding(5.0f);
    addSendButton_->setNormalBackgroundColor(ActiveTheme::SURFACE);
    addSendButton_->setBorderColor(ActiveTheme::BORDER);
    addSendButton_->setOriginalColor(ActiveTheme::getSecondaryTextColour());
    addSendButton_->onClick = [this]() { showAddSendMenu(); };
    sendsHeader_.setAccessory(addSendButton_.get(), 22);

    noSendsLabel_.setText(tr("inspector.no_sends"), juce::dontSendNotification);
    noSendsLabel_.setFont(FontManager::getInstance().getUIFont(10.0f));
    noSendsLabel_.setColour(juce::Label::textColourId, ActiveTheme::getSecondaryTextColour());
    addAndMakeVisible(noSendsLabel_);

    // Clips section
    clipCountLabel_.setText(tr("inspector.clip_count.other").replace("{0}", "0"),
                            juce::dontSendNotification);
    clipCountLabel_.setFont(FontManager::getInstance().getUIFont(12.0f));
    clipCountLabel_.setColour(juce::Label::textColourId, ActiveTheme::getTextColour());
    addAndMakeVisible(clipCountLabel_);

    // FX section; the track's latency is the header's caption
    noFxLabel_.setText(tr("inspector.no_fx"), juce::dontSendNotification);
    noFxLabel_.setFont(FontManager::getInstance().getUIFont(10.0f));
    addChildComponent(noFxLabel_);

    fxViewport_.setViewedComponent(&fxList_, false);
    fxViewport_.setScrollBarsShown(true, false);
    fxViewport_.setScrollBarThickness(6);
    addChildComponent(fxViewport_);
    fxList_.onHeightChanged = [this]() { resized(); };

    modulation_.onPreferredHeightChanged = [this] {
        resized();
        repaint();
    };
    addChildComponent(modulation_);
    articulations_.onPreferredHeightChanged = [this] {
        resized();
        repaint();
    };
    addChildComponent(articulations_);
    masterView_.onPreferredHeightChanged = [this] {
        if (masterView_.isVisible())
            setPreferredHeight(masterView_.getPreferredHeight());
    };

    for (auto* label : {&trackNameLabel_, &trackNameValue_, &noSendsLabel_, &clipCountLabel_,
                        &automatedSectionLabel_, &automatedParamsLabel_, &noFxLabel_}) {
        useLocalizedLabelPainter(*label);
    }

    applyThemeColours();
    applyHeaderStyle();
    magda::Config::getInstance().addListener(this);

    sectionMenu_ = std::make_unique<InspectorSectionMenu>(
        *this, InspectorSectionMenu::Inspector::Track,
        std::vector<const juce::Component*>{&masterView_, &masterView_.modulation(), &modulation_,
                                            &articulations_});
    sectionMenu_->onSectionsChanged = [this] {
        modulation_.refresh();
        masterView_.modulation().refresh();
        showTrackControls(controlsShown_);
        if (masterView_.isVisible())
            masterView_.refresh();
        repaint();
    };
}

void TrackInspector::showColourMenu(juce::Component* target) {
    if (const auto* track = magda::TrackManager::getInstance().getTrack(selectedTrackId_);
        track != nullptr && track->isSeparator())
        return;

    if ((selectedTrackId_ == magda::INVALID_TRACK_ID && selectedTrackIds_.empty()) ||
        selectedTrackId_ == magda::MASTER_TRACK_ID)
        return;

    auto menu = juce::PopupMenu();
    menu.addItem(1, "None");
    menu.addSeparator();

    // Helper to create a colour chip icon for menu items
    auto makeChip = [](juce::Colour colour) {
        juce::Image chip(juce::Image::ARGB, 14, 14, true);
        juce::Graphics cg(chip);
        cg.setColour(colour);
        cg.fillRoundedRectangle(0.0f, 0.0f, 14.0f, 14.0f, 2.0f);
        auto drawable = std::make_unique<juce::DrawableImage>();
        drawable->setImage(chip);
        return drawable;
    };

    const auto palette =
        magda::ProjectManager::getInstance().getCurrentProjectInfo().defaults.colourPalette;
    for (size_t i = 0; i < palette.size(); ++i) {
        const auto colour = juce::Colour(palette[i].colour);
        menu.addItem(static_cast<int>(i + 2), palette[i].name, true, false, makeChip(colour));
    }

    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(target), [this, palette](
                                                                                   int result) {
        auto* swatch = static_cast<magda::ColourSwatch*>(colourSwatch_.get());
        if (result == 0)
            return;
        auto trackIds = selectedTrackIds_.empty()
                            ? std::unordered_set<magda::TrackId>{selectedTrackId_}
                            : selectedTrackIds_;
        if (result == 1) {
            // "None"
            swatch->clearColour();
            for (auto tid : trackIds) {
                magda::UndoManager::getInstance().executeCommand(
                    std::make_unique<magda::SetTrackColourCommand>(tid, juce::Colour(0xFF444444)));
            }
        } else {
            const auto idx = static_cast<size_t>(result - 2);
            if (idx < palette.size()) {
                const auto colour = juce::Colour(palette[idx].colour);
                swatch->setColour(colour);
                for (auto tid : trackIds) {
                    magda::UndoManager::getInstance().executeCommand(
                        std::make_unique<magda::SetTrackColourCommand>(tid, colour));
                }
            }
        }
    });
}

void TrackInspector::applyHeaderStyle() {
    const auto& config = magda::Config::getInstance();
    const auto valueFont = FontManager::getInstance().getMonoFont(11.0f);
    gainLabel_->setFont(valueFont);
    panLabel_->setFont(valueFont);

    // Full bar fills the name field with the track colour; Spine leaves the colour to the
    // swatch beside it, which stays the colour picker in both modes.
    const auto* track = isMultiTrackMode_ || selectedTrackId_ == magda::MASTER_TRACK_ID
                            ? nullptr
                            : magda::TrackManager::getInstance().getTrack(selectedTrackId_);
    const bool fullBar = config.getTrackColourStyle() == "full" && track != nullptr &&
                         !track->isSeparator() && track->colour != juce::Colour(0xFF444444);
    if (nameFilled_ != fullBar) {
        nameFilled_ = fullBar;
        resized();
    }
    // The field itself is painted rounded in paint(); the label only draws the text.
    nameFill_ = ActiveTheme::getColour(ActiveTheme::SURFACE);
    nameTrackColour_ = fullBar ? track->colour : juce::Colour();
    nameOutline_ = fullBar ? juce::Colours::transparentBlack : ActiveTheme::getBorderColour();
    trackNameValue_.setColour(juce::Label::backgroundColourId, juce::Colours::transparentBlack);
    trackNameValue_.setColour(juce::Label::outlineColourId, juce::Colours::transparentBlack);
    trackNameValue_.setColour(juce::Label::textColourId, fullBar ? magda::trackHeadNameColour()
                                                                 : ActiveTheme::getTextColour());
    repaint();
}

void TrackInspector::configChanged() {
    applyHeaderStyle();
}

void TrackInspector::applyThemeColours() {
    const auto primary = ActiveTheme::getTextColour();
    const auto secondary = ActiveTheme::getSecondaryTextColour();
    const auto surface = ActiveTheme::getColour(ActiveTheme::SURFACE);
    const auto border = ActiveTheme::getBorderColour();

    for (auto* label : {&trackNameLabel_, &noSendsLabel_, &automatedSectionLabel_, &noFxLabel_})
        label->setColour(juce::Label::textColourId, secondary);

    for (auto* label : {&automatedParamsLabel_, &clipCountLabel_})
        label->setColour(juce::Label::textColourId, primary);

    trackNameValue_.setColour(juce::Label::textColourId, primary);
    trackNameValue_.setColour(juce::Label::backgroundColourId, surface);
    trackNameValue_.setColour(juce::Label::outlineColourId, border);
    trackNameValue_.setColour(juce::Label::textWhenEditingColourId, primary);
    trackNameValue_.setColour(juce::Label::backgroundWhenEditingColourId, surface);
    trackNameValue_.setColour(juce::Label::outlineWhenEditingColourId,
                              ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY));

    for (auto& label : sendDestLabels_)
        label->setColour(juce::Label::textColourId, primary);

    if (soloButton_) {
        soloButton_->setBorderColor(border);
        soloButton_->setNormalBackgroundColor(surface);
    }
    if (recordButton_) {
        recordButton_->setBorderColor(border);
        recordButton_->setNormalBackgroundColor(surface);
    }
    if (enableButton_) {
        enableButton_->setBorderColor(border);
        enableButton_->setNormalBackgroundColor(surface);
    }
    if (addSendButton_)
        addSendButton_->setOriginalColor(secondary);

    rebuildRoutingIcons();
}

void TrackInspector::showMidiChannelMenu(bool input) {
    const auto* track = magda::TrackManager::getInstance().getTrack(selectedTrackId_);
    if (track == nullptr)
        return;

    // Item ids are the channel plus one.
    const auto current = input ? track->midiInputChannel : track->midiOutputChannel;
    juce::PopupMenu menu;
    menu.addSectionHeader(input ? "MIDI input channel" : "MIDI Out channel");
    menu.addItem(1, input ? "Any" : "As is", true, current == 0);
    menu.addSeparator();
    for (int channel = 1; channel <= 16; ++channel)
        menu.addItem(channel + 1, juce::String(channel), true, current == channel);

    auto* target = input ? inputIcon_.get() : outputIcon_.get();
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(target),
                       [input, trackId = selectedTrackId_,
                        icon = juce::Component::SafePointer(target)](int result) {
                           // The menu took the mouse without the icon hearing it leave.
                           if (auto* channelIcon =
                                   dynamic_cast<MidiChannelIcon*>(icon.getComponent()))
                               channelIcon->setChannel(channelIcon->channel());
                           if (result == 0)
                               return;
                           auto& tracks = magda::TrackManager::getInstance();
                           if (input)
                               tracks.setTrackMidiInputChannel(trackId, result - 1);
                           else
                               tracks.setTrackMidiOutputChannel(trackId, result - 1);
                       });
}

void TrackInspector::rebuildRoutingIcons() {
    magda::track_controls::applyRoutingIconImage(inputIcon_.get(), BinaryData::Input_svg,
                                                 BinaryData::Input_svgSize);
    magda::track_controls::applyRoutingIconImage(outputIcon_.get(), BinaryData::Output_svg,
                                                 BinaryData::Output_svgSize);
    for (auto* component : {inputIcon_.get(), outputIcon_.get()})
        if (auto* icon = dynamic_cast<MidiChannelIcon*>(component))
            icon->setChannel(icon->channel());
}

void TrackInspector::lookAndFeelChanged() {
    applyThemeColours();
    applyHeaderStyle();
    repaint();
}

void TrackInspector::midiDeviceListChanged() {
    juce::MessageManager::callAsync([this]() { populateMidiInputOptions(); });
}

void TrackInspector::hardwareChannelsChanged() {
    updateRoutingSelectorsFromTrack();
    if (masterView_.isVisible())
        masterView_.refresh();
}

TrackInspector::~TrackInspector() {
    for (auto* label : {&trackNameLabel_, &trackNameValue_, &noSendsLabel_, &clipCountLabel_,
                        &automatedSectionLabel_, &automatedParamsLabel_, &noFxLabel_}) {
        clearLocalizedLabelPainter(*label);
    }
    for (auto& label : sendDestLabels_)
        clearLocalizedLabelPainter(*label);

    magda::Config::getInstance().removeListener(this);
    magda::MidiBridge::getInstance().removeMidiDeviceListListener(this);
    if (audioEngine_) {
        if (auto* hardware = audioEngine_->getAudioIO())
            hardware->removeListener(this);
    }
    stopTimer();
    magda::AutomationManager::getInstance().removeListener(this);
    magda::TrackManager::getInstance().removeListener(this);
}

void TrackInspector::timerCallback() {
    if (!audioEngine_)
        return;

    size_t inputCount = magda::MidiBridge::getInstance().getAvailableMidiInputs().size();
    size_t outputCount = magda::MidiBridge::getAvailableMidiOutputs().size();

    if (inputCount != lastMidiInputCount_ || outputCount != lastMidiOutputCount_) {
        lastMidiInputCount_ = inputCount;
        lastMidiOutputCount_ = outputCount;
        populateMidiInputOptions();
        populateMidiOutputOptions();
        if (selectedTrackId_ != magda::INVALID_TRACK_ID)
            updateRoutingSelectorsFromTrack();
    }
}

void TrackInspector::onActivated() {
    magda::TrackManager::getInstance().addListener(this);
    magda::AutomationManager::getInstance().addListener(this);
    populateRoutingSelectors();
    updateFromSelectedTrack();
    // Poll for MIDI device changes every 2 seconds (matching TrackHeadersPanel)
    startTimerHz(1);
}

void TrackInspector::onDeactivated() {
    stopTimer();
    magda::AutomationManager::getInstance().removeListener(this);
    magda::TrackManager::getInstance().removeListener(this);
}

bool TrackInspector::refreshNameHover() {
    const bool overName = trackNameValue_.isMouseOver(true) || roleIcon_.isMouseOver(true);
    const bool hovered = roleIcon_.pointerRestsAtSlot(overName, kRoleIconSize);
    if (hovered == nameHovered_)
        return overName;
    nameHovered_ = hovered;
    roleIcon_.setShowsEmptySlot(hovered);
    applyNameIndent();
    return overName;
}

void TrackInspector::applyNameIndent() {
    const bool iconShows = roleIcon_.isVisible() && (roleIcon_.hasRole() || nameHovered_);
    const int left = iconShows ? kRoleIconInset + kRoleIconSize + 4 : nameBorder_.getLeft();
    if (trackNameValue_.getBorderSize().getLeft() != left) {
        auto border = nameBorder_;
        border.setLeft(left);
        trackNameValue_.setBorderSize(border);
    }
    if (auto* editor = trackNameValue_.getCurrentTextEditor())
        editor->setIndents(left, editor->getTopIndent());
}

void TrackInspector::paint(juce::Graphics& g) {
    g.fillAll(ActiveTheme::getColour(ActiveTheme::BACKGROUND));

    // The name field, rounded like the button chips beside it.
    if (trackNameValue_.isVisible()) {
        const auto field = trackNameValue_.getBounds().toFloat();
        const float radius = juce::jlimit(2.0f, 8.0f, field.getHeight() * 0.15f);
        if (nameFilled_)
            g.setGradientFill(magda::deriveTrackHeadGradient(nameTrackColour_, 0.0f, field));
        else
            g.setColour(nameFill_);
        g.fillRoundedRectangle(field, radius);
        g.setColour(nameOutline_);
        g.drawRoundedRectangle(field.reduced(0.5f), radius, 1.0f);
    }

    // Draw section separators
    g.setColour(ActiveTheme::getColour(ActiveTheme::BORDER));
    auto area = getLocalBounds().reduced(8);
    for (int y : sectionSeparatorYs_) {
        g.drawHorizontalLine(y, static_cast<float>(area.getX()),
                             static_cast<float>(area.getRight()));
    }
}

void TrackInspector::resized() {
    masterView_.setBounds(getLocalBounds());

    // The FX list takes what the other sections leave, and scrolls past that. Measured
    // without a height limit, so the panel can scroll when even its least does not fit.
    constexpr int kUnlimited = 1 << 20;
    const int fxPreferred = fxList_.preferredHeight();
    const int fxLeast = std::min(
        fxPreferred, 3 * (magda::MiniChainRow::kCollapsedHeight + magda::MiniChainList::kRowGap));
    const int others = kUnlimited - layoutSections(0, kUnlimited);
    layoutSections(std::clamp(getHeight() - others, fxLeast, fxPreferred), getHeight());
    setPreferredHeight(masterView_.isVisible() ? masterView_.getPreferredHeight()
                                               : others + (fxViewport_.isVisible() ? fxLeast : 0));
}

int TrackInspector::layoutSections(int fxListHeight, int height) {
    auto bounds = juce::Rectangle<int>(getWidth(), height).reduced(8);
    sectionSeparatorYs_.clear();
    const int separatorPadding = 6;

    // Track properties layout (TCP style)
    trackNameLabel_.setBounds(bounds.removeFromTop(16));
    auto nameRow = bounds.removeFromTop(24);
    if (selectedTrackId_ == magda::MASTER_TRACK_ID) {
        // Right-align the glyph flush to the row edge in a 22px cell, matching
        // the volume row's speaker mute button below it so the two line up.
        masterGlyph_->setBounds(nameRow.removeFromRight(22).withSizeKeepingCentre(22, 22));
        nameRow.removeFromRight(4);
    } else {
        // The colour shows as a spine on the left (Spine) or fills the name field (Full bar);
        // right-clicking the name picks it.
        if (colourSwatch_->isVisible() && !nameFilled_) {
            colourSwatch_->setBounds(nameRow.removeFromLeft(6));
            nameRow.removeFromLeft(6);
        }
        // Enable/disable switch on the right, same position as the clip
        // inspector's toggle.
        if (enableButton_->isVisible()) {
            enableButton_->setBounds(nameRow.removeFromRight(28));
            nameRow.removeFromRight(6);
        }
        if (nameFilled_)
            colourSwatch_->setBounds({});  // Full bar: the name field is the colour.
    }
    trackNameValue_.setBounds(nameRow);
    if (roleIcon_.isVisible()) {
        roleIcon_.setBounds(nameRow.withTrimmedLeft(kRoleIconInset)
                                .withWidth(kRoleIconSize)
                                .withSizeKeepingCentre(kRoleIconSize, kRoleIconSize));
        roleIcon_.toFront(false);
    }
    applyNameIndent();

    bounds.removeFromTop(separatorPadding);
    sectionSeparatorYs_.push_back(bounds.getY());
    bounds.removeFromTop(separatorPadding);

    const auto& p = policy_;
    const auto m = inspectorControlMetrics();

    // Mix rows — which controls exist comes from the shared policy; the
    // shared layout reflows to one or two rows depending on the panel width,
    // so nothing is hidden when the panel gets narrow.
    if (p.gain) {
        track_controls::MixControls mix;
        mix.gain = gainLabel_.get();
        switch (p.muteStyle) {
            case magda::TrackControlsPolicy::MuteStyle::MasterSpeaker:
                mix.pan = speakerButton_.get();  // speaker mute rides the pan cell
                break;
            case magda::TrackControlsPolicy::MuteStyle::ChordAudition:
                // Full row height, like the pan label and master speaker, so
                // the chip doesn't sit squat next to the gain field.
                mix.pan = chordSpeakerButton_.get();
                break;
            case magda::TrackControlsPolicy::MuteStyle::Standard:
                if (p.pan)
                    mix.pan = panLabel_.get();
                break;
        }
        if (p.mute && p.muteStyle == magda::TrackControlsPolicy::MuteStyle::Standard)
            mix.buttons.push_back(muteButton_.get());
        if (p.solo)
            mix.buttons.push_back(soloButton_.get());
        if (p.record)
            mix.buttons.push_back(recordButton_.get());
        if (p.monitor)
            mix.buttons.push_back(&monitorButton_);
        if (p.automation)
            mix.trailing = automationIndicator_.get();

        track_controls::layoutMixControls(bounds, mix, m);
        bounds.removeFromTop(separatorPadding);
        sectionSeparatorYs_.push_back(bounds.getY());
        bounds.removeFromTop(separatorPadding);
    }

    if (automatedSectionLabel_.isVisible()) {
        automatedSectionLabel_.setBounds(bounds.removeFromTop(16));
        bounds.removeFromTop(2);
        automatedParamsLabel_.setBounds(bounds.removeFromTop(automatedParamsLabel_.getHeight()));
        bounds.removeFromTop(separatorPadding);
        sectionSeparatorYs_.push_back(bounds.getY());
        bounds.removeFromTop(separatorPadding);
    }

    // Routing section — column labels above, then the input/output rows. Row
    // composition comes from the policy; the shared routing-row layout splits
    // the width between whichever dropdowns exist.
    // A folded section keeps its header and a tighter separator.
    const auto endSection = [&](bool open) {
        const int pad = open ? separatorPadding : 2;
        bounds.removeFromTop(pad);
        sectionSeparatorYs_.push_back(bounds.getY());
        bounds.removeFromTop(pad);
    };
    if (routingHeader_.isVisible())
        routingHeader_.setBounds(bounds.removeFromTop(CollapsibleSectionHeader::kHeight));

    if (p.anyRouting()) {
        const int selectorHeight = 22;
        const int columnHeaderHeight = 14;
        const int numCols = ((p.audioIn || p.audioOut) ? 1 : 0) + ((p.midiIn || p.midiOut) ? 1 : 0);
        const int ddW = track_controls::routingDropdownWidth(bounds.getWidth(), numCols, m);

        if (audioColumnLabel_.isVisible() || midiColumnLabel_.isVisible()) {
            auto headerRow = bounds.removeFromTop(columnHeaderHeight);
            if (audioColumnLabel_.isVisible()) {
                audioColumnLabel_.setBounds(headerRow.removeFromLeft(ddW));
                headerRow.removeFromLeft(m.ddGap);
            }
            if (midiColumnLabel_.isVisible())
                midiColumnLabel_.setBounds(headerRow.removeFromLeft(ddW));
            bounds.removeFromTop(2);
        }

        if (p.anyInput()) {
            auto inputRow = bounds.removeFromTop(selectorHeight);
            track_controls::layoutRoutingRow(
                inputRow, p.audioIn ? audioInputSelector_.get() : nullptr,
                p.midiIn ? inputSelector_.get() : nullptr, inputIcon_.get(), m);
            bounds.removeFromTop(4);
        }
        if (p.anyOutput()) {
            auto outputRow = bounds.removeFromTop(selectorHeight);
            track_controls::layoutRoutingRow(
                outputRow, p.audioOut ? outputSelector_.get() : nullptr,
                p.midiOut ? midiOutputSelector_.get() : nullptr, outputIcon_.get(), m);
        }
    }
    if (routingHeader_.isVisible())
        endSection(!routingHeader_.isCollapsed());

    if (fxHeader_.isVisible()) {
        fxHeader_.setBounds(bounds.removeFromTop(CollapsibleSectionHeader::kHeight));
        const bool open = !fxHeader_.isCollapsed();
        if (open && fxList_.isEmpty()) {
            noFxLabel_.setBounds(bounds.removeFromTop(16));
        } else if (open) {
            fxViewport_.setBounds(bounds.removeFromTop(fxListHeight));
            const bool scrolls = fxListHeight < fxList_.preferredHeight();
            fxList_.setSize(fxViewport_.getWidth() -
                                (scrolls ? fxViewport_.getScrollBarThickness() + 2 : 0),
                            fxList_.preferredHeight());
        }
        endSection(open);
    }

    // Send/Receive section — only lay out if visible
    if (sendsHeader_.isVisible()) {
        sendsHeader_.setBounds(bounds.removeFromTop(CollapsibleSectionHeader::kHeight));
        const bool open = !sendsHeader_.isCollapsed();

        if (open && sendDestLabels_.empty()) {
            noSendsLabel_.setBounds(bounds.removeFromTop(16));
            noSendsLabel_.setVisible(true);
        } else if (open) {
            noSendsLabel_.setVisible(false);

            // Two columns rather than one long one. A track is capped at
            // MAX_SENDS_PER_TRACK, so this is four rows at worst and cannot
            // grow past the panel (#2425). One column where two will not fit,
            // because the name is the part that pays for the second.
            constexpr int columnGap = 8;
            constexpr int rowHeight = 22;
            constexpr int levelWidth = 52;
            constexpr int deleteWidth = 20;
            constexpr int leastName = 40;
            constexpr int entryLeast = leastName + levelWidth + deleteWidth + 8;

            const auto columns = bounds.getWidth() >= 2 * entryLeast + columnGap ? 2 : 1;
            const auto entryWidth = (bounds.getWidth() - (columns - 1) * columnGap) / columns;

            for (size_t i = 0; i < sendDestLabels_.size(); i += static_cast<size_t>(columns)) {
                auto sendRow = bounds.removeFromTop(rowHeight);

                for (auto column = 0; column < columns; ++column) {
                    const auto index = i + static_cast<size_t>(column);
                    if (index >= sendDestLabels_.size())
                        break;

                    auto entry = sendRow.removeFromLeft(entryWidth);
                    sendRow.removeFromLeft(columnGap);

                    // Right to left: the delete button and the level keep their
                    // widths and the name takes what is left, so a long track
                    // name elides instead of pushing the controls off the edge.
                    sendDeleteButtons_[index]->setBounds(entry.removeFromRight(deleteWidth));
                    entry.removeFromRight(4);
                    sendLevelLabels_[index]->setBounds(entry.removeFromRight(levelWidth));
                    entry.removeFromRight(4);
                    sendDestLabels_[index]->setBounds(entry);
                }

                bounds.removeFromTop(4);
            }
        }
        endSection(open);
    }

    if (modulation_.isVisible()) {
        modulation_.setBounds(bounds.removeFromTop(modulation_.getPreferredHeight()));
        endSection(true);
    }

    // Clips section — only lay out if visible
    if (clipsHeader_.isVisible()) {
        clipsHeader_.setBounds(bounds.removeFromTop(CollapsibleSectionHeader::kHeight));
        if (!clipsHeader_.isCollapsed())
            clipCountLabel_.setBounds(bounds.removeFromTop(20));
        if (articulations_.isVisible())
            endSection(!clipsHeader_.isCollapsed());
    }

    if (articulations_.isVisible())
        articulations_.setBounds(bounds.removeFromTop(articulations_.getPreferredHeight()));

    // No rule under the last section when the ones that end the panel are hidden.
    if (!clipsHeader_.isVisible() && !articulations_.isVisible())
        sectionSeparatorYs_.pop_back();

    return bounds.getHeight();
}

void TrackInspector::setSelectedTrack(magda::TrackId trackId) {
    bool wasMulti = isMultiTrackMode_;
    isMultiTrackMode_ = false;
    selectedTrackIds_.clear();
    selectedTrackId_ = trackId;

    // Bind automation targets so the inspector gain/pan mirror the track
    // header's purple/grey state automatically via the observer. Skip the
    // master track (no automation lanes for master volume/pan).
    if (trackId != magda::INVALID_TRACK_ID && trackId != magda::MASTER_TRACK_ID) {
        magda::AutomationTarget volTarget;
        volTarget.kind = magda::ControlTarget::Kind::TrackVolume;
        volTarget.devicePath = magda::ChainNodePath::trackLevel(trackId);
        gainLabel_->setAutomationTarget(volTarget);
        magda::AutomationTarget panTarget;
        panTarget.kind = magda::ControlTarget::Kind::TrackPan;
        panTarget.devicePath = magda::ChainNodePath::trackLevel(trackId);
        panLabel_->setAutomationTarget(panTarget);
    } else {
        gainLabel_->clearAutomationTarget();
        panLabel_->clearAutomationTarget();
    }

    // Restore single-track callbacks if switching from multi-track mode
    if (wasMulti) {
        muteButton_->onClick = [this]() {
            if (selectedTrackId_ != magda::INVALID_TRACK_ID) {
                if (selectedTrackId_ == magda::MASTER_TRACK_ID)
                    magda::UndoManager::getInstance().executeCommand(
                        std::make_unique<magda::SetMasterMuteCommand>(
                            muteButton_->getToggleState()));
                else
                    magda::UndoManager::getInstance().executeCommand(
                        std::make_unique<magda::SetTrackMuteCommand>(
                            selectedTrackId_, muteButton_->getToggleState()));
            }
        };
        soloButton_->onClick = [this]() {
            if (selectedTrackId_ != magda::INVALID_TRACK_ID) {
                magda::UndoManager::getInstance().executeCommand(
                    std::make_unique<magda::SetTrackSoloCommand>(selectedTrackId_,
                                                                 soloButton_->getToggleState()));
            }
        };
        enableButton_->onClick = [this]() {
            if (selectedTrackId_ != magda::INVALID_TRACK_ID) {
                requestTracksEnabled(std::vector{selectedTrackId_},
                                     enableButton_->getToggleState());
                showTrackEnabled(*enableButton_, selectedTrackId_);
            }
        };
        trackNameValue_.setEditable(true);

        gainLabel_->clearTextOverride();
        gainLabel_->onValueChange = [this]() {
            if (selectedTrackId_ != magda::INVALID_TRACK_ID) {
                double db = gainLabel_->getValue();
                float gain =
                    (db <= -60.0f) ? 0.0f : std::pow(10.0f, static_cast<float>(db) / 20.0f);
                if (selectedTrackId_ == magda::MASTER_TRACK_ID)
                    magda::UndoManager::getInstance().executeCommand(
                        std::make_unique<magda::SetMasterVolumeCommand>(gain));
                else
                    magda::UndoManager::getInstance().executeCommand(
                        std::make_unique<magda::SetTrackVolumeCommand>(selectedTrackId_, gain));
            }
        };

        panLabel_->clearTextOverride();
        panLabel_->onValueChange = [this]() {
            if (selectedTrackId_ == magda::INVALID_TRACK_ID)
                return;
            auto pan = static_cast<float>(panLabel_->getValue());
            if (panLabel_->isDragging()) {
                if (selectedTrackId_ == magda::MASTER_TRACK_ID)
                    magda::TrackManager::getInstance().setMasterPan(pan);
                else
                    magda::TrackManager::getInstance().setTrackPan(selectedTrackId_, pan);
            } else {
                if (selectedTrackId_ == magda::MASTER_TRACK_ID)
                    magda::UndoManager::getInstance().executeCommand(
                        std::make_unique<magda::SetMasterPanCommand>(pan));
                else
                    magda::UndoManager::getInstance().executeCommand(
                        std::make_unique<magda::SetTrackPanCommand>(selectedTrackId_, pan));
            }
        };
        panLabel_->onDragEnd = [this](double startValue) {
            if (selectedTrackId_ == magda::INVALID_TRACK_ID)
                return;
            auto oldPan = static_cast<float>(startValue);
            auto newPan = static_cast<float>(panLabel_->getValue());
            if (selectedTrackId_ == magda::MASTER_TRACK_ID)
                magda::UndoManager::getInstance().executeCommand(
                    std::make_unique<magda::SetMasterPanCommand>(oldPan, newPan));
            else
                magda::UndoManager::getInstance().executeCommand(
                    std::make_unique<magda::SetTrackPanCommand>(selectedTrackId_, oldPan, newPan));
        };

        recordButton_->onClick = [this]() {
            if (selectedTrackId_ != magda::INVALID_TRACK_ID) {
                magda::TrackManager::getInstance().setTrackRecordArmed(
                    selectedTrackId_, recordButton_->getToggleState());
            }
        };
        // monitorButton_ handles its own clicks via the control (getTrackId /
        // getTargets wired in the constructor); no per-mode rewiring needed.
    }

    // The master's own view holds its mods and macros.
    const bool master = trackId == magda::MASTER_TRACK_ID;
    modulation_.setOwner(master ? magda::ChainNodePath{}
                                : magda::ChainNodePath::trackLevel(trackId));
    if (master)
        masterView_.modulation().setOwner(magda::ChainNodePath::trackLevel(trackId));

    updateFromSelectedTrack();
}

void TrackInspector::setSelectedTracks(const std::unordered_set<magda::TrackId>& trackIds) {
    isMultiTrackMode_ = true;
    selectedTrackIds_ = trackIds;
    selectedTrackId_ = magda::INVALID_TRACK_ID;
    syncMasterView();
    modulation_.setOwner({});
    // Multi-track selection has no single target to mirror, so clear any
    // binding left from single-track mode.
    gainLabel_->clearAutomationTarget();
    panLabel_->clearAutomationTarget();
    updateFromMultiTrackSelection();
}

// ============================================================================
// TrackManagerListener Interface
// ============================================================================

void TrackInspector::tracksChanged() {
    updateFromSelectedTrack();
}

void TrackInspector::trackPropertyChanged(int trackId) {
    if (isMultiTrackMode_) {
        // Don't refresh during an active drag — it would reset text overrides and base values
        if (gainLabel_->isDragging() || panLabel_->isDragging())
            return;
        if (selectedTrackIds_.count(static_cast<magda::TrackId>(trackId)) > 0) {
            updateFromMultiTrackSelection();
        }
        return;
    }
    if (static_cast<magda::TrackId>(trackId) == selectedTrackId_) {
        if (gainLabel_->isDragging() || panLabel_->isDragging())
            return;
        updateFromSelectedTrack();
    }
}

void TrackInspector::trackDevicesChanged(magda::TrackId trackId) {
    if (trackId == selectedTrackId_ && masterView_.isVisible())
        masterView_.refresh();
    if (trackId == selectedTrackId_) {
        rebuildSendsUI();

        // Adding, removing or replacing a device can hold the track off or let it go (#3101).
        showTrackEnabled(*enableButton_, selectedTrackId_);

        syncFxList();
        updateLatency();
        if (!isMultiTrackMode_)
            activeModulation().refresh();

        // Adding/removing/editing an External Instrument insert changes the
        // read-only mirror on the track MIDI-out / audio-in, so re-apply it.
        if (!isMultiTrackMode_)
            showTrackControls(true);
    }
}

void TrackInspector::devicePropertyChanged(const magda::ChainNodePath& devicePath) {
    if (isMultiTrackMode_ || devicePath.trackId != selectedTrackId_)
        return;

    // Fires from a row's own bypass toggle, so the row is synced, not rebuilt.
    if (const auto* device =
            magda::TrackManager::getInstance().getDeviceInChainByPath(devicePath)) {
        if (selectedTrackId_ == magda::MASTER_TRACK_ID)
            masterView_.syncBypass(devicePath.getDeviceId(), device->bypassed);
        else
            fxList_.syncBypass(devicePath.getDeviceId(), device->bypassed);
    }

    // An External Instrument's send/return picker changed: re-apply the
    // read-only mirror on this track's MIDI-out / audio-in.
    showTrackControls(true);
}

void TrackInspector::deviceModifiersChanged(magda::TrackId trackId) {
    if (!isMultiTrackMode_ && trackId == selectedTrackId_)
        activeModulation().refresh();
}

void TrackInspector::modulationNamesChanged(magda::TrackId trackId) {
    deviceModifiersChanged(trackId);
}

void TrackInspector::macroValueChanged(magda::TrackId trackId, magda::ChainScope, int, int, float) {
    if (!isMultiTrackMode_ && trackId == selectedTrackId_)
        activeModulation().refreshMacroValues();
}

void TrackInspector::trackSelectionChanged(magda::TrackId trackId) {
    // Not used - selection is managed externally
    (void)trackId;
}

void TrackInspector::masterChannelChanged() {
    if (selectedTrackId_ == magda::MASTER_TRACK_ID) {
        if (gainLabel_->isDragging())
            return;
        updateFromSelectedTrack();
    }
}

void TrackInspector::deviceParameterChanged(const magda::ChainNodePath& devicePath, int paramIndex,
                                            float newValue) {
    // Not relevant for track inspector
    (void)devicePath;
    (void)paramIndex;
    (void)newValue;
}

void TrackInspector::automationLanesChanged() {
    updateAutomatedParametersSummary();
    resized();
    repaint();
}

void TrackInspector::automationLanePropertyChanged(magda::AutomationLaneId laneId) {
    juce::ignoreUnused(laneId);
    updateAutomatedParametersSummary();
    resized();
    repaint();
}

// ============================================================================
// Private Methods
// ============================================================================

void TrackInspector::updateAutomatedParametersSummary() {
    if (isMultiTrackMode_ || selectedTrackId_ == magda::INVALID_TRACK_ID) {
        if (automationIndicator_)
            automationIndicator_->setActive(false);
        automatedSectionLabel_.setVisible(false);
        automatedParamsLabel_.setVisible(false);
        return;
    }

    auto& automationManager = magda::AutomationManager::getInstance();
    auto laneIds = automationManager.getLanesForTrack(selectedTrackId_);
    if (selectedTrackId_ == magda::MASTER_TRACK_ID) {
        for (auto laneId : automationManager.getEditScopedLanes())
            laneIds.push_back(laneId);
    }

    juce::StringArray names;
    for (auto laneId : laneIds) {
        if (const auto* lane = automationManager.getLane(laneId))
            names.addIfNotAlreadyThere(lane->getDisplayName());
    }

    // Automation button lights purple whenever the track has automation.
    const bool hasAutomation = !names.isEmpty();
    if (automationIndicator_)
        automationIndicator_->setActive(hasAutomation);

    // The "Automated" section is shown only when there's automation and the
    // button hasn't collapsed it.
    if (!hasAutomation || !automatedSectionExpanded_) {
        automatedSectionLabel_.setVisible(false);
        automatedParamsLabel_.setVisible(false);
        return;
    }

    constexpr int maxShown = 4;
    juce::String text;
    const int shown = std::min(maxShown, names.size());
    for (int i = 0; i < shown; ++i) {
        if (i > 0)
            text << "\n";
        text << "- " << names[i];
    }
    if (names.size() > maxShown)
        text << "\n+ " << juce::String(names.size() - maxShown) << " more";

    automatedParamsLabel_.setText(text, juce::dontSendNotification);
    automatedParamsLabel_.setSize(1, (shown + (names.size() > maxShown ? 1 : 0)) * 14);
    automatedSectionLabel_.setVisible(true);
    automatedParamsLabel_.setVisible(true);
}

void TrackInspector::syncMasterView() {
    const bool master = !isMultiTrackMode_ && selectedTrackId_ == magda::MASTER_TRACK_ID;
    masterView_.setVisible(master);
    using Inspector = InspectorSectionMenu::Inspector;
    sectionMenu_->setInspector(master ? Inspector::Master : Inspector::Track);
    if (master) {
        masterView_.setAudioEngine(audioEngine_);
        masterView_.refresh();
        masterView_.toFront(false);
    }
}

void TrackInspector::updateFromSelectedTrack() {
    syncMasterView();
    if (selectedTrackId_ == magda::INVALID_TRACK_ID) {
        showTrackControls(false);
        updateAutomatedParametersSummary();
        return;
    }

    // Master track — show basic controls from MasterChannelState
    if (selectedTrackId_ == magda::MASTER_TRACK_ID) {
        const auto& master = magda::TrackManager::getInstance().getMasterChannel();
        trackNameValue_.setText(magda::technicalText(magda::TechnicalTextToken::Master),
                                juce::dontSendNotification);
        trackNameValue_.setEditable(false);  // master cannot be renamed
        syncMasterSpeakerButton(*speakerButton_, master.muted);
        soloButton_->setToggleState(false, juce::dontSendNotification);
        recordButton_->setToggleState(false, juce::dontSendNotification);

        float gainDb = (master.volume <= 0.0f) ? -60.0f : 20.0f * std::log10(master.volume);
        gainLabel_->setValue(gainDb, juce::dontSendNotification);

        clipCountLabel_.setText(tr("inspector.clip_count.other").replace("{0}", "0"),
                                juce::dontSendNotification);
        updateRoutingSelectorsFromTrack();

        showTrackControls(true);
        updateAutomatedParametersSummary();
        resized();
        repaint();
        return;
    }

    const auto* track = magda::TrackManager::getInstance().getTrack(selectedTrackId_);
    if (track) {
        // Update colour swatch
        auto* swatch = static_cast<magda::ColourSwatch*>(colourSwatch_.get());
        if (track->colour == juce::Colour(0xFF444444))
            swatch->clearColour();
        else
            // The picked colour, which the name field fades into.
            swatch->setColour(track->colour);

        trackNameValue_.setText(track->name, juce::dontSendNotification);
        trackNameValue_.setEditable(true);  // re-enable after a master selection
        roleIcon_.setTrack(track->id, track->role);
        applyNameIndent();
        applyHeaderStyle();
        muteButton_->setToggleState(track->muted, juce::dontSendNotification);
        showTrackEnabled(*enableButton_, selectedTrackId_);
        chordSpeakerButton_->refresh();
        soloButton_->setToggleState(track->soloed, juce::dontSendNotification);
        recordButton_->setToggleState(track->recordArmed, juce::dontSendNotification);

        // Update monitor button
        monitorButton_.refresh();

        // Convert linear gain to dB for display
        float gainDb = (track->volume <= 0.0f) ? -60.0f : 20.0f * std::log10(track->volume);
        gainLabel_->setValue(gainDb, juce::dontSendNotification);
        panLabel_->setValue(track->pan, juce::dontSendNotification);

        // Update clip count
        auto clips = magda::ClipManager::getInstance().getClipsOnTrack(selectedTrackId_);
        int clipCount = static_cast<int>(clips.size());
        juce::String clipText =
            tr(clipCount == 1 ? "inspector.clip_count.one" : "inspector.clip_count.other")
                .replace("{0}", juce::String(clipCount));
        clipCountLabel_.setText(clipText, juce::dontSendNotification);

        syncFxList();
        updateLatency();

        // Update routing selectors to match track state
        updateRoutingSelectorsFromTrack();

        // Update send level values in-place (don't rebuild — that destroys mid-drag labels)
        const auto& sends = track->sends;
        if (sends.size() == sendLevelLabels_.size()) {
            for (size_t i = 0; i < sends.size(); ++i) {
                magda::setSendLevelLabelValue(*sendLevelLabels_[i], sends[i].level);
            }
        } else {
            rebuildSendsUI();
        }

        showTrackControls(true);
        updateAutomatedParametersSummary();
    } else {
        showTrackControls(false);
        updateAutomatedParametersSummary();
    }

    resized();
    repaint();
}

void TrackInspector::updateFromMultiTrackSelection() {
    if (selectedTrackIds_.empty()) {
        showTrackControls(false);
        resized();
        repaint();
        return;
    }

    auto& tm = magda::TrackManager::getInstance();

    // Header: "N tracks selected"
    int count = static_cast<int>(selectedTrackIds_.size());
    trackNameLabel_.setText(tr("inspector.selection"), juce::dontSendNotification);
    trackNameValue_.setText(tr("inspector.tracks_selected").replace("{0}", juce::String(count)),
                            juce::dontSendNotification);
    trackNameValue_.setEditable(false);

    // Check button states: "on" only if ALL selected tracks share that state
    const auto trackFor = [&tm](magda::TrackId tid) { return tm.getTrack(tid); };
    const auto stillExists = [](const magda::TrackInfo* track) { return track != nullptr; };
    const auto trackEnabled = [&tm](const magda::TrackInfo* track) {
        return tm.isTrackEnabled(track->id);
    };

    std::vector<const magda::TrackInfo*> tracks;
    std::ranges::copy(selectedTrackIds_ | std::views::transform(trackFor) |
                          std::views::filter(stillExists),
                      std::back_inserter(tracks));

    const bool allMuted = std::ranges::all_of(tracks, &magda::TrackInfo::muted);
    const bool allSoloed = std::ranges::all_of(tracks, &magda::TrackInfo::soloed);
    const bool allRecordArmed = std::ranges::all_of(tracks, &magda::TrackInfo::recordArmed);
    const bool allEnabled = std::ranges::all_of(tracks, trackEnabled);

    muteButton_->setToggleState(allMuted, juce::dontSendNotification);
    soloButton_->setToggleState(allSoloed, juce::dontSendNotification);
    recordButton_->setToggleState(allRecordArmed, juce::dontSendNotification);
    enableButton_->setToggleState(allEnabled, juce::dontSendNotification);
    monitorButton_.refresh();

    // Rewire button callbacks for multi-track mode
    muteButton_->onClick = [this]() {
        bool newState = muteButton_->getToggleState();
        for (auto tid : selectedTrackIds_) {
            magda::UndoManager::getInstance().executeCommand(
                std::make_unique<magda::SetTrackMuteCommand>(tid, newState));
        }
    };
    soloButton_->onClick = [this]() {
        bool newState = soloButton_->getToggleState();
        for (auto tid : selectedTrackIds_) {
            magda::UndoManager::getInstance().executeCommand(
                std::make_unique<magda::SetTrackSoloCommand>(tid, newState));
        }
    };
    recordButton_->onClick = [this]() {
        bool newState = recordButton_->getToggleState();
        for (auto tid : selectedTrackIds_) {
            magda::TrackManager::getInstance().setTrackRecordArmed(tid, newState);
        }
    };
    enableButton_->onClick = [this]() {
        // Locals only once a track switches: its notification rewires this callback.
        const auto trackIds = selectedTrackIds_;
        auto& button = *enableButton_;
        requestTracksEnabled(trackIds, button.getToggleState());
        auto& tracks = magda::TrackManager::getInstance();
        button.setToggleState(
            std::ranges::all_of(trackIds,
                                [&tracks](auto tid) { return tracks.isTrackEnabled(tid); }),
            juce::dontSendNotification);
    };
    // monitorButton_ cycles/menus itself; getTargets returns the multi-track
    // selection, so a change applies to all selected tracks at once.

    // Volume/Pan: check if all values are the same or mixed
    float firstVolDb = 0.0f;
    float firstPan = 0.0f;
    bool volumeMixed = false;
    bool panMixed = false;
    bool first = true;
    for (auto tid : selectedTrackIds_) {
        const auto* track = tm.getTrack(tid);
        if (!track)
            continue;
        float volDb = (track->volume <= 0.0f) ? -60.0f : 20.0f * std::log10(track->volume);
        if (first) {
            firstVolDb = volDb;
            firstPan = track->pan;
            first = false;
        } else {
            if (std::abs(volDb - firstVolDb) > 0.01f)
                volumeMixed = true;
            if (std::abs(track->pan - firstPan) > 0.01f)
                panMixed = true;
        }
    }

    if (volumeMixed) {
        gainLabel_->setTextOverride("mixed");
    } else {
        gainLabel_->clearTextOverride();
        gainLabel_->setValue(firstVolDb, juce::dontSendNotification);
    }

    if (panMixed) {
        panLabel_->setTextOverride("mixed");
    } else {
        panLabel_->clearTextOverride();
        panLabel_->setValue(firstPan, juce::dontSendNotification);
    }

    // Wire up volume/pan for relative multi-track adjustment
    // Capture base values when drag starts, then apply delta to all tracks
    gainLabel_->onValueChange = [this]() {
        // On first call of a new drag, capture base values
        if (multiTrackBaseVolumes_.empty()) {
            auto& tmInner = magda::TrackManager::getInstance();
            for (auto tid : selectedTrackIds_) {
                const auto* track = tmInner.getTrack(tid);
                if (track)
                    multiTrackBaseVolumes_[tid] = track->volume;
            }
            multiTrackDragStartDb_ = gainLabel_->getValue();
        }
        double delta = gainLabel_->getValue() - multiTrackDragStartDb_;
        for (auto& [tid, baseVol] : multiTrackBaseVolumes_) {
            float baseDb = (baseVol <= 0.0f) ? -60.0f : 20.0f * std::log10(baseVol);
            float newDb = juce::jlimit(-60.0f, 6.0f, static_cast<float>(baseDb + delta));
            float newGain = (newDb <= -60.0f) ? 0.0f : std::pow(10.0f, newDb / 20.0f);
            magda::UndoManager::getInstance().executeCommand(
                std::make_unique<magda::SetTrackVolumeCommand>(tid, newGain));
        }
        gainLabel_->clearTextOverride();
        // Clear base values when drag ends so next drag re-captures
        if (!gainLabel_->isDragging())
            multiTrackBaseVolumes_.clear();
    };

    panLabel_->onValueChange = [this]() {
        if (multiTrackBasePans_.empty()) {
            auto& tmInner = magda::TrackManager::getInstance();
            for (auto tid : selectedTrackIds_) {
                const auto* track = tmInner.getTrack(tid);
                if (track)
                    multiTrackBasePans_[tid] = track->pan;
            }
            multiTrackDragStartPan_ = panLabel_->getValue();
        }
        double delta = panLabel_->getValue() - multiTrackDragStartPan_;
        for (auto& [tid, basePan] : multiTrackBasePans_) {
            float newPan = juce::jlimit(-1.0f, 1.0f, static_cast<float>(basePan + delta));
            magda::TrackManager::getInstance().setTrackPan(tid, newPan);
        }
        panLabel_->clearTextOverride();
        if (!panLabel_->isDragging())
            multiTrackBasePans_.clear();
    };
    panLabel_->onDragEnd = [this](double /*startValue*/) {
        // Create undo commands for all tracks using pre-drag base values
        for (auto& [tid, basePan] : multiTrackBasePans_) {
            auto* track = magda::TrackManager::getInstance().getTrack(tid);
            if (track)
                magda::UndoManager::getInstance().executeCommand(
                    std::make_unique<magda::SetTrackPanCommand>(tid, basePan, track->pan));
        }
        multiTrackBasePans_.clear();
    };

    // Show the shared multi-selection controls; hide routing/sends/clips.
    showTrackControls(true);

    resized();
    repaint();
}

void TrackInspector::showTrackControls(bool show) {
    // Which controls exist for the selection comes from the shared
    // TrackControlsPolicy — the same rules drive the arrange track headers,
    // so the two views can't drift apart.
    policy_ = magda::TrackControlsPolicy::hidden();
    if (show) {
        if (isMultiTrackMode_) {
            policy_ = magda::TrackControlsPolicy::forMultiSelection();
        } else if (selectedTrackId_ == magda::MASTER_TRACK_ID) {
            policy_ = magda::TrackControlsPolicy::forType(magda::TrackType::Master);
        } else if (const auto* track =
                       magda::TrackManager::getInstance().getTrack(selectedTrackId_)) {
            policy_ = magda::TrackControlsPolicy::forTrack(*track);
        }
    }
    const bool takesMidi = policy_.midiIn;
    // A folded section keeps its header but none of its controls; a hidden one loses both.
    using magda::inspector_sections::isShown;
    using magda::inspector_sections::Section;
    routingHeader_.setVisible(policy_.anyRouting() && isShown(Section::TrackRouting));
    sendsHeader_.setVisible(policy_.sends && isShown(Section::TrackSends));
    addSendButton_->setVisible(sendsHeader_.isVisible());
    if (!routingHeader_.isVisible() || routingHeader_.isCollapsed())
        policy_.audioIn = policy_.midiIn = policy_.audioOut = policy_.midiOut = false;
    if (!sendsHeader_.isVisible() || sendsHeader_.isCollapsed())
        policy_.sends = false;

    const auto& p = policy_;
    using MuteStyle = magda::TrackControlsPolicy::MuteStyle;
    const bool isMaster = p.muteStyle == MuteStyle::MasterSpeaker;
    isChordTrack_ = p.muteStyle == MuteStyle::ChordAudition;
    controlsShown_ = show;

    // A separator has its name and nothing else to inspect (#3228).
    const auto* selected =
        isMultiTrackMode_ ? nullptr : magda::TrackManager::getInstance().getTrack(selectedTrackId_);
    const bool isSeparator = selected != nullptr && selected->isSeparator();

    trackNameLabel_.setVisible(show);
    trackNameValue_.setVisible(show);
    // No colour, no swatch: the name takes its slot, and right-clicking the name picks one.
    const bool hasColour = static_cast<magda::ColourSwatch*>(colourSwatch_.get())->hasColour();
    colourSwatch_->setVisible(show && !isMaster && !isSeparator && hasColour);
    masterGlyph_->setVisible(show && isMaster);
    roleIcon_.setVisible(show && !isMaster && selected != nullptr && !isSeparator &&
                         selected->type != magda::TrackType::Chord);

    muteButton_->setVisible(p.mute && p.muteStyle == MuteStyle::Standard);
    enableButton_->setVisible(p.mute && p.muteStyle == MuteStyle::Standard);
    speakerButton_->setVisible(p.mute && isMaster);
    chordSpeakerButton_->setVisible(p.mute && isChordTrack_);
    soloButton_->setVisible(p.solo);
    recordButton_->setVisible(p.record);
    monitorButton_.setVisible(p.monitor);
    gainLabel_->setVisible(p.gain);
    panLabel_->setVisible(p.pan);
    // The automation indicator's active state is driven by
    // updateAutomatedParametersSummary; here it only loses its slot when the
    // type has no automation button at all.
    if (!p.automation)
        automationIndicator_->setVisible(false);

    audioInputSelector_->setVisible(p.audioIn);
    audioColumnLabel_.setVisible(p.audioIn);
    inputSelector_->setVisible(p.midiIn);
    midiColumnLabel_.setVisible(p.midiIn || p.midiOut);
    inputIcon_->setVisible(p.anyInput());
    outputSelector_->setVisible(p.audioOut);
    midiOutputSelector_->setVisible(p.midiOut);
    outputIcon_->setVisible(p.anyOutput());
    inputIcon_->setInterceptsMouseClicks(p.midiIn, false);
    outputIcon_->setInterceptsMouseClicks(p.midiOut, false);

    // An External Instrument insert owns the track's MIDI send + audio return.
    // The track-level MIDI-out and audio-in stay visible but go read-only and
    // mirror the device's selection (the synth audio returns via the insert,
    // not the record path), so the routing is only editable on the device.
    auto extRouting =
        (show && !isMaster)
            ? magda::TrackManager::getInstance().getExternalInstrumentRouting(selectedTrackId_)
            : magda::TrackManager::ExternalInstrumentRouting{};
    midiOutputSelector_->setReadOnly(extRouting.present, extRouting.midiOut);
    audioInputSelector_->setReadOnly(extRouting.present, extRouting.audioReturn);

    updateAddSendEnabled();
    noSendsLabel_.setVisible(p.sends);
    for (auto& l : sendDestLabels_)
        l->setVisible(p.sends);
    for (auto& l : sendLevelLabels_)
        l->setVisible(p.sends);
    for (auto& b : sendDeleteButtons_)
        b->setVisible(p.sends);

    // Clips / FX are inspector-only extras, not per-type track controls.
    const bool singleTrack = show && !isMaster && !isMultiTrackMode_ && !isSeparator;
    clipsHeader_.setVisible(singleTrack && isShown(Section::TrackClips));
    clipCountLabel_.setVisible(clipsHeader_.isVisible() && !clipsHeader_.isCollapsed());

    fxHeader_.setVisible(singleTrack && isShown(Section::TrackFx));
    const bool fxOpen = fxHeader_.isVisible() && !fxHeader_.isCollapsed();
    noFxLabel_.setVisible(fxOpen && fxList_.isEmpty());
    fxViewport_.setVisible(fxOpen && !fxList_.isEmpty());
    modulation_.setVisible(singleTrack && modulation_.hasContent());
    articulations_.setVisible(singleTrack && takesMidi && !isChordTrack_ &&
                              isShown(Section::TrackArticulations));
    articulations_.setTrack(articulations_.isVisible() ? selectedTrackId_
                                                       : magda::INVALID_TRACK_ID);
    if (!show || isMultiTrackMode_ || isSeparator) {
        automatedSectionLabel_.setVisible(false);
        automatedParamsLabel_.setVisible(false);
    }

    // Every section above decides its own visibility, and resized() lays out
    // only the sections that are visible -- so the bounds this just invalidated
    // have to be worked out again here. Without it a section that has become
    // visible keeps whatever bounds it last had, and the ones after it are
    // still placed for the height it used to take: sends landed on top of the
    // receives and clips text, and stayed there until the panel was resized by
    // hand, which is what ran the layout again.
    resized();
}

void TrackInspector::syncFxList() {
    if (const auto* track = magda::TrackManager::getInstance().getTrack(selectedTrackId_))
        fxList_.sync(*track, audioEngine_);
}

void TrackInspector::updateLatency() {
    const double latency =
        magda::TrackManager::getInstance().getTrackLatencySeconds(selectedTrackId_);
    fxHeader_.setCaption(tr("inspector.latency") + " " +
                         (latency > 0.0 ? juce::String(latency * 1000.0, 1) : juce::String("0")) +
                         magda::technicalTextSuffix(magda::TechnicalTextToken::Milliseconds));
}

void TrackInspector::updateAddSendEnabled() {
    if (addSendButton_ == nullptr)
        return;

    // TrackManager::addSend refuses past the aux limit, so a full track's
    // button says so rather than being pressed for nothing.
    const auto* track = selectedTrackId_ == magda::INVALID_TRACK_ID
                            ? nullptr
                            : magda::TrackManager::getInstance().getTrack(selectedTrackId_);

    const auto full = track != nullptr && static_cast<int>(track->sends.size()) >=
                                              magda::TrackManager::MAX_SENDS_PER_TRACK;
    addSendButton_->setEnabled(!full);
}

void TrackInspector::rebuildSendsUI() {
    updateAddSendEnabled();

    // Remove existing send UI components
    for (auto& l : sendDestLabels_) {
        clearLocalizedLabelPainter(*l);
        removeChildComponent(l.get());
    }
    for (auto& l : sendLevelLabels_)
        removeChildComponent(l.get());
    for (auto& b : sendDeleteButtons_)
        removeChildComponent(b.get());
    sendDestLabels_.clear();
    sendLevelLabels_.clear();
    sendDeleteButtons_.clear();

    // The rows above are gone whichever way this returns, and the sections
    // below them move up, so the layout runs on every path rather than only
    // the one that rebuilds something.
    const auto relayout = [this] {
        resized();
        repaint();
    };

    if (selectedTrackId_ == magda::INVALID_TRACK_ID) {
        relayout();
        return;
    }

    const auto* track = magda::TrackManager::getInstance().getTrack(selectedTrackId_);
    if (!track) {
        relayout();
        return;
    }

    // Aux tracks don't have sends
    if (track->type == magda::TrackType::Aux) {
        relayout();
        return;
    }

    for (const auto& send : track->sends) {
        // Destination name label
        auto destLabel = std::make_unique<juce::Label>();
        const auto* destTrack = magda::TrackManager::getInstance().getTrack(send.destTrackId);
        destLabel->setText(destTrack ? destTrack->name : "?", juce::dontSendNotification);
        destLabel->setFont(FontManager::getInstance().getUIFont(11.0f));
        destLabel->setColour(juce::Label::textColourId, ActiveTheme::getTextColour());
        useLocalizedLabelPainter(*destLabel);
        destLabel->setTooltip(tr("tracks.send_target.tooltip"));
        addAndMakeVisible(*destLabel);
        sendDestLabels_.push_back(std::move(destLabel));

        auto levelLabel = magda::makeSendLevelLabel(selectedTrackId_, send.busIndex, send.level);
        addAndMakeVisible(*levelLabel);
        sendLevelLabels_.push_back(std::move(levelLabel));

        auto deleteBtn = magda::makeSendRemoveButton(selectedTrackId_, send.busIndex);
        addAndMakeVisible(*deleteBtn);
        sendDeleteButtons_.push_back(std::move(deleteBtn));
    }

    relayout();
}

void TrackInspector::showAddSendMenu() {
    if (selectedTrackId_ == magda::INVALID_TRACK_ID)
        return;

    const auto* currentTrack = magda::TrackManager::getInstance().getTrack(selectedTrackId_);
    if (!currentTrack)
        return;

    juce::PopupMenu menu;
    auto& trackManager = magda::TrackManager::getInstance();
    const auto& allTracks = trackManager.getTracks();

    // Collect descendants to prevent routing cycles
    std::vector<magda::TrackId> descendants;
    if (selectedTrackId_ != magda::INVALID_TRACK_ID) {
        descendants = trackManager.getAllDescendants(selectedTrackId_);
    }

    int itemId = 1;
    std::vector<magda::TrackId> destTrackIds;

    auto addTracksOfType = [&](magda::TrackType type) {
        bool addedSeparator = false;
        for (const auto& track : allTracks) {
            if (track.type != type)
                continue;
            if (track.id == selectedTrackId_)
                continue;
            if (track.type == magda::TrackType::Master)
                continue;
            if (std::ranges::contains(descendants, track.id))
                continue;

            // Filter out tracks that already have a send from this track
            bool alreadyHasSend = false;
            for (const auto& send : currentTrack->sends) {
                if (send.destTrackId == track.id) {
                    alreadyHasSend = true;
                    break;
                }
            }
            if (alreadyHasSend)
                continue;

            if (!addedSeparator && itemId > 1) {
                menu.addSeparator();
                addedSeparator = true;
            }
            if (!addedSeparator) {
                addedSeparator = true;
            }

            menu.addItem(itemId, track.name);
            destTrackIds.push_back(track.id);
            ++itemId;
        }
    };

    addTracksOfType(magda::TrackType::Aux);
    addTracksOfType(magda::TrackType::Group);
    addTracksOfType(magda::TrackType::Media);

    if (menu.getNumItems() == 0) {
        menu.addItem(-1, "(No available tracks)", false);
    }

    // Capture selectedTrackId_ by value to avoid stale reference if selection
    // changes while the async menu is open
    TrackId sourceTrackId = selectedTrackId_;
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(addSendButton_.get()),
                       [sourceTrackId, destTrackIds](int result) {
                           if (result > 0 && result <= static_cast<int>(destTrackIds.size())) {
                               magda::UndoManager::getInstance().executeCommand(
                                   std::make_unique<magda::AddSendCommand>(
                                       sourceTrackId, destTrackIds[result - 1]));
                           }
                       });
}

void TrackInspector::populateRoutingSelectors() {
    if (!audioEngine_)
        return;

    // Register for device list changes (QWERTY keyboard toggle, etc.)
    magda::MidiBridge::getInstance().addMidiDeviceListListener(this);
    if (auto* hardware = audioEngine_->getAudioIO())
        hardware->addListener(this);

    // Populate all routing selectors
    populateAudioInputOptions();
    populateMidiInputOptions();
    populateAudioOutputOptions();
    populateMidiOutputOptions();

    // Audio input selector callbacks (mutually exclusive with MIDI input)
    audioInputSelector_->onEnabledChanged = [this](bool enabled) {
        if (selectedTrackId_ == magda::INVALID_TRACK_ID)
            return;

        if (enabled) {
            // Disable MIDI input (mutually exclusive)
            inputSelector_->setEnabled(false);
            // Preserve existing track input if already set, otherwise default
            auto* trackInfo = magda::TrackManager::getInstance().getTrack(selectedTrackId_);
            if (trackInfo && trackInfo->audioInputDevice.startsWith("track:"))
                magda::TrackManager::getInstance().setTrackAudioInput(selectedTrackId_,
                                                                      trackInfo->audioInputDevice);
            else
                magda::TrackManager::getInstance().setTrackAudioInput(selectedTrackId_, "default");
        } else {
            magda::TrackManager::getInstance().setTrackAudioInput(selectedTrackId_, "");
        }
    };

    audioInputSelector_->onSelectionChanged = [this](int selectedId) {
        if (selectedTrackId_ == magda::INVALID_TRACK_ID)
            return;

        DBG("TrackInspector::audioInput onSelectionChanged - selectedId=" << selectedId);

        if (selectedId == 1) {
            magda::TrackManager::getInstance().setTrackAudioInput(selectedTrackId_, "");
        } else if (selectedId >= 200) {
            // Track-as-input (resampling)
            auto it = inputTrackMapping_.find(selectedId);
            if (it != inputTrackMapping_.end()) {
                magda::TrackManager::getInstance().setTrackAudioInput(
                    selectedTrackId_, "track:" + juce::String(it->second));
            }
        } else if (selectedId >= 10) {
            // Map to a specific input device name
            auto it = inputChannelMapping_.find(selectedId);
            if (it != inputChannelMapping_.end()) {
                // Copy the string — the map can be repopulated during setTrackAudioInput
                // (via notifyTrackPropertyChanged → updateRoutingSelectorsFromTrack)
                juce::String deviceName = it->second;
                DBG("  -> mapped to device: '" << deviceName << "'");
                magda::TrackManager::getInstance().setTrackAudioInput(selectedTrackId_, deviceName);
            } else {
                DBG("  -> no mapping found, using default");
                magda::TrackManager::getInstance().setTrackAudioInput(selectedTrackId_, "default");
            }
        }
    };

    // MIDI input selector callbacks (mutually exclusive with audio input)
    inputSelector_->onEnabledChanged = [this](bool enabled) {
        if (selectedTrackId_ == magda::INVALID_TRACK_ID)
            return;

        if (enabled) {
            // Disable audio input (mutually exclusive)
            audioInputSelector_->setEnabled(false);
            magda::TrackManager::getInstance().setTrackAudioInput(selectedTrackId_, "");
            int selectedId = inputSelector_->getSelectedId();
            if (selectedId == 1) {
                magda::TrackManager::getInstance().setTrackMidiInput(selectedTrackId_, "all");
            } else if (selectedId >= 200) {
                // Preserve existing track input instead of forcing "all"
                auto it = midiInputTrackMapping_.find(selectedId);
                if (it != midiInputTrackMapping_.end()) {
                    magda::TrackManager::getInstance().setTrackMidiInput(
                        selectedTrackId_, "track:" + juce::String(it->second));
                } else {
                    magda::TrackManager::getInstance().setTrackMidiInput(selectedTrackId_, "all");
                }
            } else if (selectedId >= 10) {
                auto midiInputs = magda::MidiBridge::getInstance().getAvailableMidiInputs();
                int deviceIndex = selectedId - 10;
                if (deviceIndex >= 0 && deviceIndex < static_cast<int>(midiInputs.size())) {
                    magda::TrackManager::getInstance().setTrackMidiInput(
                        selectedTrackId_, midiInputs[deviceIndex].id);
                } else {
                    magda::TrackManager::getInstance().setTrackMidiInput(selectedTrackId_, "all");
                }
            } else {
                magda::TrackManager::getInstance().setTrackMidiInput(selectedTrackId_, "all");
            }
        } else {
            magda::TrackManager::getInstance().setTrackMidiInput(selectedTrackId_, "");
        }
    };

    inputSelector_->onSelectionChanged = [this](int selectedId) {
        if (selectedTrackId_ == magda::INVALID_TRACK_ID)
            return;

        if (selectedId == 2) {
            magda::TrackManager::getInstance().setTrackMidiInput(selectedTrackId_, "");
        } else if (selectedId == 1) {
            magda::TrackManager::getInstance().setTrackMidiInput(selectedTrackId_, "all");
        } else if (selectedId >= 200) {
            // Track-as-input (internal MIDI routing)
            auto it = midiInputTrackMapping_.find(selectedId);
            if (it != midiInputTrackMapping_.end()) {
                magda::TrackManager::getInstance().setTrackMidiInput(
                    selectedTrackId_, "track:" + juce::String(it->second));
            }
        } else if (selectedId >= 10) {
            auto midiInputs = magda::MidiBridge::getInstance().getAvailableMidiInputs();
            int deviceIndex = selectedId - 10;
            if (deviceIndex >= 0 && deviceIndex < static_cast<int>(midiInputs.size())) {
                magda::TrackManager::getInstance().setTrackMidiInput(selectedTrackId_,
                                                                     midiInputs[deviceIndex].id);
            }
        }
    };

    // Output selector callbacks
    outputSelector_->onEnabledChanged = [this](bool enabled) {
        if (selectedTrackId_ == magda::INVALID_TRACK_ID)
            return;

        if (enabled) {
            magda::TrackManager::getInstance().setTrackAudioOutput(selectedTrackId_, "master");
        } else {
            magda::TrackManager::getInstance().setTrackAudioOutput(selectedTrackId_, "");
        }
    };

    outputSelector_->onSelectionChanged = [this](int selectedId) {
        if (selectedTrackId_ == magda::INVALID_TRACK_ID)
            return;

        if (selectedId == 1) {
            // Master
            magda::TrackManager::getInstance().setTrackAudioOutput(selectedTrackId_, "master");
        } else if (selectedId == 2) {
            // None
            magda::TrackManager::getInstance().setTrackAudioOutput(selectedTrackId_, "");
        } else if (selectedId >= 200) {
            // Track destination (Group, Aux, Audio, Instrument)
            auto it = outputTrackMapping_.find(selectedId);
            if (it != outputTrackMapping_.end()) {
                magda::TrackManager::getInstance().setTrackAudioOutput(
                    selectedTrackId_, "track:" + juce::String(it->second));
            }
        } else if (selectedId >= 10) {
            // Hardware output — route to the mapped wave output device.
            // Copy the string — the map can be repopulated during setTrackAudioOutput
            // (via notifyTrackPropertyChanged → updateRoutingSelectorsFromTrack)
            auto it = outputChannelMapping_.find(selectedId);
            juce::String dest =
                it != outputChannelMapping_.end() ? it->second : juce::String("master");
            magda::TrackManager::getInstance().setTrackAudioOutput(selectedTrackId_, dest);
        }
    };

    // MIDI output selector callbacks
    midiOutputSelector_->onEnabledChanged = [this](bool enabled) {
        if (selectedTrackId_ == magda::INVALID_TRACK_ID)
            return;

        if (!enabled) {
            magda::TrackManager::getInstance().setTrackMidiOutput(selectedTrackId_, "");
        }
        // When enabling, don't set anything yet — user picks a device from dropdown
    };

    midiOutputSelector_->onSelectionChanged = [this](int selectedId) {
        if (selectedTrackId_ == magda::INVALID_TRACK_ID)
            return;

        if (selectedId == 1) {
            magda::TrackManager::getInstance().setTrackMidiOutput(selectedTrackId_, "");
        } else if (selectedId >= 200) {
            // "MIDI To track" — internal routing, mirror of the dest's MIDI input
            auto it = midiOutputTrackMapping_.find(selectedId);
            if (it != midiOutputTrackMapping_.end()) {
                magda::TrackManager::getInstance().routeMidiOutputToTrack(selectedTrackId_,
                                                                          it->second);
            }
        } else if (selectedId >= 10) {
            auto midiOutputs = magda::MidiBridge::getAvailableMidiOutputs();
            int deviceIndex = selectedId - 10;
            if (deviceIndex >= 0 && deviceIndex < static_cast<int>(midiOutputs.size())) {
                magda::TrackManager::getInstance().setTrackMidiOutput(selectedTrackId_,
                                                                      midiOutputs[deviceIndex].id);
            }
        }
    };
}

void TrackInspector::populateAudioInputOptions() {
    if (!audioInputSelector_ || !audioEngine_)
        return;
    audioInputSelector_->meterInputsFrom(audioEngine_->getAudioIO());
    magda::RoutingSyncHelper::populateAudioInputOptions(
        audioInputSelector_.get(),
        magda::RoutingSyncHelper::openDirection(audioEngine_->getAudioIO(), true), selectedTrackId_,
        &inputTrackMapping_, &inputChannelMapping_);
}

void TrackInspector::populateAudioOutputOptions() {
    if (!outputSelector_ || !audioEngine_)
        return;
    magda::RoutingSyncHelper::populateAudioOutputOptions(
        outputSelector_.get(), selectedTrackId_,
        magda::RoutingSyncHelper::openDirection(audioEngine_->getAudioIO(), false),
        outputTrackMapping_, &outputChannelMapping_);
}

void TrackInspector::populateMidiInputOptions() {
    if (!inputSelector_ || !audioEngine_)
        return;
    magda::RoutingSyncHelper::populateMidiInputOptions(inputSelector_.get(), selectedTrackId_,
                                                       &midiInputTrackMapping_);
}

void TrackInspector::populateMidiOutputOptions() {
    if (!midiOutputSelector_ || !audioEngine_)
        return;
    magda::RoutingSyncHelper::populateMidiOutputOptions(midiOutputSelector_.get(),
                                                        midiOutputTrackMapping_, selectedTrackId_);
}

void TrackInspector::updateRoutingSelectorsFromTrack() {
    if (selectedTrackId_ == magda::INVALID_TRACK_ID || !audioEngine_)
        return;

    const auto* track = magda::TrackManager::getInstance().getTrack(selectedTrackId_);
    if (!track)
        return;

    // Always re-populate audio input options so track-as-input entries are current
    populateAudioInputOptions();

    if (auto* icon = dynamic_cast<MidiChannelIcon*>(inputIcon_.get()))
        icon->setChannel(track->midiInputChannel);
    if (auto* icon = dynamic_cast<MidiChannelIcon*>(outputIcon_.get()))
        icon->setChannel(track->midiOutputChannel);

    magda::RoutingSyncHelper::syncSelectorsFromTrack(
        *track, audioInputSelector_.get(), inputSelector_.get(), outputSelector_.get(),
        midiOutputSelector_.get(), audioEngine_->getAudioIO(), selectedTrackId_,
        outputTrackMapping_, midiOutputTrackMapping_, &inputTrackMapping_, &inputChannelMapping_,
        &midiInputTrackMapping_, &outputChannelMapping_);
}

}  // namespace magda::daw::ui
