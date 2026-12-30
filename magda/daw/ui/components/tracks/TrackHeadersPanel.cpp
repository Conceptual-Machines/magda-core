// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "TrackHeadersPanel.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <ranges>
#include <utility>

#include "../../../audio/MidiBridge.hpp"
#include "../../../audio/TrackMeters.hpp"
#include "../../../core/AutomationCommands.hpp"
#include "../../../core/ClipCommands.hpp"
#include "../../../core/Config.hpp"
#include "../../../core/DeviceInfo.hpp"
#include "../../../core/GestureRouter.hpp"
#include "../../../core/ParameterUtils.hpp"
#include "../../../core/PluginPreferences.hpp"
#include "../../../core/PresetDrops.hpp"
#include "../../../core/RackInfo.hpp"
#include "../../../core/SelectionManager.hpp"
#include "../../../core/StringTable.hpp"
#include "../../../core/TechnicalText.hpp"
#include "../../../core/TrackAvailability.hpp"
#include "../../../core/TrackCommands.hpp"
#include "../../../core/TrackPropertyCommands.hpp"
#include "../../../core/TrackShade.hpp"
#include "../../../core/UndoManager.hpp"
#include "../../../engine/AudioEngine.hpp"
#include "../../../project/ProjectManager.hpp"
#include "../../layout/LayoutConfig.hpp"
#include "../../state/TimelineController.hpp"
#include "../../themes/ActiveTheme.hpp"
#include "../../themes/FontManager.hpp"
#include "../../themes/SmallButtonLookAndFeel.hpp"
#include "../../utils/SelectionPolicy.hpp"
#include "../automation/AutomationLaneComponent.hpp"
#include "../automation/AutomationMenu.hpp"
#include "../chain/ChainNodePathDrag.hpp"
#include "../chain/PluginDrop.hpp"
#include "../common/InternalFileDrag.hpp"
#include "../common/MasterSpeakerButton.hpp"
#include "../common/MidiActivityLed.hpp"
#include "../common/Toast.hpp"
#include "../mixer/LevelMeter.hpp"
#include "../mixer/LevelMeterScale.hpp"
#include "../mixer/RoutingSyncHelper.hpp"
#include "BinaryData.h"
#include "FileDropImport.hpp"
#include "TrackDecorationPaint.hpp"
#include "TrackSeparatorView.hpp"

namespace magda {

// dB conversion helpers for volume
namespace {

bool dragObjectToChainNodePathAt(const juce::DynamicObject& obj, int index, ChainNodePath& path) {
    path = {};
    const auto decoded = daw::ui::readChainNodePathFromDragInfo(obj, index);
    if (!decoded)
        return false;
    path = *decoded;
    return true;
}

std::vector<ChainNodePath> dragObjectToChainNodePaths(const juce::DynamicObject& obj) {
    std::vector<ChainNodePath> paths;
    const int count = std::max(1, static_cast<int>(obj.getProperty("pathCount")));
    for (int i = 0; i < count; ++i) {
        ChainNodePath path;
        if (dragObjectToChainNodePathAt(obj, i, path))
            paths.push_back(path);
    }
    return paths;
}

juce::String describeDraggedChainSelection(const juce::DynamicObject& obj) {
    const int count = std::max(1, static_cast<int>(obj.getProperty("pathCount")));
    if (count == 1)
        return "1 selected chain item";
    return juce::String(count) + " selected chain items";
}

std::pair<juce::String, juce::String> buildNewTrackGhostText(const juce::DynamicObject& obj) {
    const auto type = obj.getProperty("type").toString();
    const bool copy = juce::ModifierKeys::getCurrentModifiersRealtime().isAltDown();

    if (type == "chainElement" || type == "chainElements") {
        return {copy ? "Copy to New Track" : "Move to New Track",
                describeDraggedChainSelection(obj)};
    }

    auto name = obj.getProperty("name").toString();
    if (name.isEmpty())
        name = "Plugin";
    return {"Create New Track", "Add " + name};
}

// Monitor button: matches the TrackInspector's monitor button exactly so the
// two places the button appears (mixer track header + inspector) read the
// same way. Glyph changes per mode ("-", "I", "A") and the background
// turns green when monitoring is active (In or Auto), driven by toggleState.
constexpr float MIN_DB = level_meter_scale::minDb;
constexpr float MAX_DB = level_meter_scale::maxDb;

// Track-header control rows. Each row is laid out INDEPENDENTLY (no cross-row
// column alignment) — content inset by TH_PAD on both sides, the right-hand
// element right-aligned, the left content filling up to it:
//
//   [ ───── volume ───── ]      [ pan ]
//   [ M S R A ]                 [ monitor ]
//   [ audio in │ midi in ───── ] →|
//   [ audio out│ midi out ──── ] |→
//
// The right element (pan / monitor) is a fraction of the row so it shrinks on a
// narrow header; the M/S/R/A buttons are capped (never stretch) but shrink to
// fit so the automation button is never clipped. The routing dropdowns are
// equal and fill up to the right-pinned icon.
constexpr int TH_PAD = 2;         // left padding inside the control area (matches the right)
constexpr int TH_PAD_R = 2;       // right margin (small, so pan/monitor/icons reach the end)
constexpr int TH_ICON_SIZE = 26;  // I/O routing icon cell width, matching pan/automation
constexpr int TH_DD_GAP = 6;      // gap between the two routing dropdowns
constexpr int TH_BTN_MAX = 26;    // M/S/R button width
constexpr int TH_PAN_W = 26;      // pan + automation width (right-aligned pair)
// Compact name strip: holds the 18px label row with a little padding. Fixed
// (no longer tied to the 0dB meter fraction, which the old colour bar used) so
// the controls below get the rest of the track height at every size.
constexpr int TH_NAME_STRIP_H = 24;
constexpr int kRoleIconSize = 14;
constexpr int kNameIndent = 12;  // From the head's edge to the name, with no role icon
constexpr int kSpineW = 5;       // The Spine style's colour stripe on the outer edge
// Sends per row once there are more than a row's worth. Four rather than the
// five a narrow header fits, so the two rows are even and a track at the
// maximum of eight reads as four and four (#2425).
constexpr int kSendsPerRow = 4;

float gainToDb(float gain) {
    return level_meter_scale::gainToDb(gain);
}

float dbToGain(float db) {
    if (db <= MIN_DB)
        return 0.0f;
    return std::pow(10.0f, db / 20.0f);
}

// MIDI activity indicator - small blinking dot
class MidiActivityIndicator : public juce::Component {
  public:
    MidiActivityIndicator() = default;

    void setActivity(float level) {
        activity_ = juce::jlimit(0.0f, 1.0f, level);
        repaint();
    }

    // On a full-bar track colour the idle dot is a translucent white.
    void setOnColouredHead(bool coloured) {
        onColouredHead_ = coloured;
        repaint();
    }

    void trigger() {
        activity_ = 1.0f;
        repaint();
    }

    void paint(juce::Graphics& g) override {
        auto bounds = getLocalBounds().toFloat();

        // Calculate dot size and position (centered horizontally, at top)
        float dotSize = std::min(bounds.getWidth(), 8.0f);
        float dotX = bounds.getCentreX() - dotSize / 2.0f;
        float dotY = bounds.getY() + 2.0f;  // Small padding from top
        auto dotBounds = juce::Rectangle<float>(dotX, dotY, dotSize, dotSize);

        // Inactive state: neutral dimmed dot; on a full-bar head, in a dark socket (#3307).
        if (onColouredHead_) {
            g.setColour(headMarkSocket());
            g.fillEllipse(dotBounds);
            g.setColour(juce::Colours::white.withAlpha(0.45f));
            g.fillEllipse(dotBounds.reduced(1.5f));
        } else {
            g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_DIM).withAlpha(0.4f));
            g.fillEllipse(dotBounds);
        }

        // Active state: bright cyan glow
        if (activity_ > 0.01f) {
            auto activeColor = juce::Colour(0xFF00FFFF).withAlpha(activity_);
            g.setColour(activeColor);
            g.fillEllipse(dotBounds);
        }
    }

  private:
    float activity_ = 0.0f;
    bool onColouredHead_ = false;
};

// Session mode indicator button — shows resume icon, orange when track is in session mode
class SessionModeButton : public juce::Component, public juce::TooltipClient {
  public:
    SessionModeButton() {
        resumeDrawable_ =
            juce::Drawable::createFromImageData(BinaryData::resume_svg, BinaryData::resume_svgSize);
    }

    void setSessionMode(bool inSession) {
        if (inSession_ != inSession) {
            inSession_ = inSession;
            repaint();
        }
    }

    bool isInSessionMode() const {
        return inSession_;
    }

    void paint(juce::Graphics& g) override {
        if (!inSession_)
            return;  // show nothing when not in session mode

        auto bounds = getLocalBounds().toFloat();
        float iconSize = std::min(bounds.getWidth(), std::min(bounds.getHeight(), 12.0f));
        auto iconArea = bounds.withSizeKeepingCentre(iconSize, iconSize);
        if (resumeDrawable_) {
            // Keep the source SVG immutable and resolve its semantic fills at
            // draw time, matching the transport's SvgButton path.
            auto themedIcon = resumeDrawable_->createCopy();
            themedIcon->replaceColour(juce::Colour(0xFF1A1A1A),
                                      ActiveTheme::getColour(ActiveTheme::ACCENT_ATTENTION));
            themedIcon->replaceColour(juce::Colour(0xFFB3B3B3),
                                      ActiveTheme::getColour(ActiveTheme::TEXT_BRIGHT));
            ActiveTheme::applyToSvgIcon(*themedIcon);
            themedIcon->drawWithin(g, iconArea, juce::RectanglePlacement::centred, 1.0f);
        }
    }

    /// The button is blank while the track plays the arrangement.
    juce::String getTooltip() override {
        return inSession_ ? tr("tracks.back_to_arrangement.tooltip") : juce::String();
    }

    std::function<void()> onClick;

    void mouseDown(const juce::MouseEvent&) override {
        if (inSession_ && onClick)
            onClick();
    }

  private:
    bool inSession_ = false;
    std::unique_ptr<juce::Drawable> resumeDrawable_;
};

}  // namespace

namespace {
// Track name label that yields to selection-modifier clicks: Cmd/Shift+click
// must toggle / range-select the track (handled by the panel's child mouse
// listener), not open the rename editor.
class TrackNameLabel : public juce::Label {
  public:
    using juce::Label::Label;

    /** A 1px dark shadow under the name, for white text on a full-bar track colour. */
    void setTextShadow(bool shadow) {
        if (shadow_ != shadow) {
            shadow_ = shadow;
            repaint();
        }
    }

    void paint(juce::Graphics& g) override {
        if (shadow_ && !isBeingEdited()) {
            g.setColour(juce::Colours::black.withAlpha(0.3f));
            g.setFont(getFont());
            g.drawFittedText(getText(),
                             getBorderSize().subtractedFrom(getLocalBounds()).translated(0, 1),
                             getJustificationType(), 1, getMinimumHorizontalScale());
        }
        juce::Label::paint(g);
    }

  protected:
    juce::TextEditor* createEditorComponent() override {
        auto* editor = juce::Label::createEditorComponent();
        editor->setColour(juce::TextEditor::textColourId, ActiveTheme::getTextColour());
        editor->setColour(juce::TextEditor::backgroundColourId,
                          ActiveTheme::getColour(ActiveTheme::SURFACE));
        editor->setColour(juce::TextEditor::outlineColourId,
                          ActiveTheme::getColour(ActiveTheme::BORDER));
        editor->setColour(juce::TextEditor::focusedOutlineColourId,
                          ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY));
        editor->setColour(juce::CaretComponent::caretColourId,
                          ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY));
        editor->setColour(juce::TextEditor::highlightColourId,
                          ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY));
        editor->setColour(juce::TextEditor::highlightedTextColourId,
                          ActiveTheme::getColour(ActiveTheme::TEXT_BRIGHT));
        return editor;
    }

    void mouseUp(const juce::MouseEvent& e) override {
        if (magda::isToggleSelectClick(e.mods) || magda::isRangeSelectClick(e.mods))
            return;
        juce::Label::mouseUp(e);
    }

  private:
    bool shadow_ = false;
};
}  // namespace

TrackHeadersPanel::TrackHeader::TrackHeader(const juce::String& trackName) : name(trackName) {
    // Create UI components
    nameLabel = std::make_unique<TrackNameLabel>("trackName", trackName);
    nameLabel->setEditable(false, true);
    nameLabel->setColour(juce::Label::textColourId,
                         ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY));
    nameLabel->setColour(juce::Label::backgroundColourId, juce::Colours::transparentBlack);
    nameLabel->setColour(juce::Label::textWhenEditingColourId, ActiveTheme::getTextColour());
    nameLabel->setColour(juce::Label::backgroundWhenEditingColourId,
                         ActiveTheme::getColour(ActiveTheme::SURFACE));
    nameLabel->setColour(juce::Label::outlineWhenEditingColourId,
                         ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY));
    nameLabel->setFont(FontManager::getInstance().getTrackNameFont(12.0f));
    roleIcon = std::make_unique<TrackRoleIcon>();

    // Track mute: grey speaker while audible, crossed speaker (master_off) in yellow when muted.
    muteButton = std::make_unique<magda::SvgButton>(
        "mute", BinaryData::master_on_svg, BinaryData::master_on_svgSize,
        BinaryData::master_off_svg, BinaryData::master_off_svgSize);
    configureMasterSpeakerButton(*muteButton);
    muteButton->setIconPadding(5.0f);
    muteButton->setTooltip(tr("tracks.mute.tooltip"));

    // Master-only speaker mute (shown instead of the "M" button for the master),
    // one shared recipe with the inspector / mixer / master header.
    masterMuteButton = magda::makeMasterSpeakerButton();

    // Chord-track audition: one control folding mute / solo / monitor into a
    // 3-state axis (Silent / Audible / Solo). Left-click cycles, right-click opens
    // a dropdown. Self-styling; getTrackId is wired in the per-track setup below.
    chordAuditionButton = std::make_unique<magda::ChordAuditionControl>();

    // Track solo: a ring, grey at rest and amber when soloed.
    soloButton =
        std::make_unique<magda::SvgButton>("solo", BinaryData::solo_svg, BinaryData::solo_svgSize);
    configureSoloButton(*soloButton);
    soloButton->setTooltip(tr("tracks.solo.tooltip"));

    // Track record-arm: a dot, grey at rest and red when armed.
    recordButton = std::make_unique<magda::SvgButton>("record", BinaryData::track_record_svg,
                                                      BinaryData::track_record_svgSize);
    configureRecordArmButton(*recordButton);
    recordButton->setIconPadding(4.5f);
    recordButton->setTooltip(tr("tracks.record.tooltip"));

    // Monitor button (3-state: Off → In → Auto → Off). Matches the inspector
    // Input-monitor: 3-state control (Off / In / Auto). Off = grey glyph, In =
    // green chip, Auto = blue chip. Left-click cycles, right-click opens a menu.
    // getTrackId / getTargets are wired in the per-track setup below.
    monitorButton = std::make_unique<MonitorControl>();
    // Glyphs fit their own artwork, so paddings differ to land one visual size on 26x18
    // buttons: ring and dot 9px, speaker and automation about 10px wide, monitor 11px.
    monitorButton->setIconPadding(7.0f);

    // Automation button
    automationButton = std::make_unique<SvgButton>("Automation", BinaryData::automation_svg,
                                                   BinaryData::automation_svgSize);
    automationButton->setTooltip(tr("tracks.automation.tooltip"));
    automationButton->setEnabled(true);
    automationButton->setColour(juce::TextButton::buttonColourId,
                                ActiveTheme::getColour(ActiveTheme::SURFACE));
    automationButton->setColour(juce::TextButton::buttonOnColourId,
                                ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY));
    automationButton->setBorderColor(ActiveTheme::getColour(ActiveTheme::BORDER));
    automationButton->setNormalBackgroundColor(ActiveTheme::getColour(ActiveTheme::SURFACE));
    automationButton->setActiveBackgroundColor(ActiveTheme::SURFACE);
    automationButton->setStateColourReplacement(juce::Colour(0xFFB3B3B3), ActiveTheme::ICON_NEUTRAL,
                                                ActiveTheme::ACCENT_MODULATION);
    automationButton->setIconPadding(5.0f);

    // Volume label (shows dB, draggable)
    volumeLabel = std::make_unique<DraggableValueLabel>(DraggableValueLabel::Format::Decibels);
    volumeLabel->setRange(MIN_DB, MAX_DB, 0.0);  // -60 to +6 dB, default 0 dB
    volumeLabel->setFillProportionMapper(level_meter_scale::dbFillProportion);
    volumeLabel->setValue(gainToDb(volume), juce::dontSendNotification);
    volumeLabel->setTooltip(tr("tracks.volume.tooltip"));

    masterPeakLabel = std::make_unique<juce::Label>("masterPeak", "-inf");
    masterPeakLabel->setColour(juce::Label::textColourId,
                               ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
    masterPeakLabel->setColour(juce::Label::backgroundColourId, juce::Colours::transparentBlack);
    masterPeakLabel->setFont(FontManager::getInstance().getMonoFont(10.0f));
    masterPeakLabel->setJustificationType(juce::Justification::centredLeft);

    // Pan label (shows L/C/R, draggable)
    panLabel = std::make_unique<DraggableValueLabel>(DraggableValueLabel::Format::Pan);
    panLabel->setRange(-1.0, 1.0, 0.0);  // -1 (L) to +1 (R), default center
    panLabel->setValue(pan, juce::dontSendNotification);
    panLabel->setTooltip(tr("tracks.pan.tooltip"));

    // Collapse button for groups (chevron indicator)
    collapseButton =
        std::make_unique<juce::DrawableButton>("Collapse", juce::DrawableButton::ImageFitted);
    collapseButton->setColour(juce::DrawableButton::backgroundColourId,
                              juce::Colours::transparentBlack);
    collapseButton->setColour(juce::DrawableButton::backgroundOnColourId,
                              juce::Colours::transparentBlack);
    collapseButton->setEdgeIndent(1);
    collapseButton->setTooltip(tr("tracks.show_children.tooltip"));

    // Input type selector (hidden, kept for internal state)
    inputTypeSelector = std::make_unique<InputTypeSelector>();

    // Audio input selector
    audioInputSelector = std::make_unique<RoutingSelector>(RoutingSelector::Type::AudioIn);
    audioInputSelector->setSelectedId(1);
    audioInputSelector->setEnabled(false);  // Disabled by default (MIDI input active)

    // MIDI input selector
    inputSelector = std::make_unique<RoutingSelector>(RoutingSelector::Type::MidiIn);
    inputSelector->setSelectedId(1);
    inputSelector->setEnabled(midiInEnabled);

    // Output selector (audio output, always master)
    outputSelector = std::make_unique<RoutingSelector>(RoutingSelector::Type::AudioOut);
    outputSelector->setSelectedId(1);
    outputSelector->setEnabled(audioOutEnabled);

    // MIDI output selector
    midiOutputSelector = std::make_unique<RoutingSelector>(RoutingSelector::Type::MidiOut);
    midiOutputSelector->setSelectedId(1);   // "None"
    midiOutputSelector->setEnabled(false);  // Disabled by default

    for (auto* selector : {audioInputSelector.get(), inputSelector.get(), outputSelector.get(),
                           midiOutputSelector.get()})
        selector->setFieldStyle(true);

    // Send labels — created dynamically in setupTrackHeaderWithId based on actual sends

    // Meter component (stereo level display)
    meterComponent = std::make_unique<LevelMeter>();
    // Levels will be set by timerCallback reading from AudioBridge

    // MIDI activity indicator
    midiIndicator = std::make_unique<MidiActivityIndicator>();
    midiIndicator->setAlwaysOnTop(true);  // Ensure always visible on top

    // Session mode button (back to arrangement)
    sessionModeButton = std::make_unique<SessionModeButton>();

    // Column header labels for routing selectors
    audioColumnLabel = std::make_unique<juce::Label>("audioCol", "Audio");
    audioColumnLabel->setFont(FontManager::getInstance().getUIFont(8.0f));
    audioColumnLabel->setColour(juce::Label::textColourId,
                                ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
    audioColumnLabel->setJustificationType(juce::Justification::centred);

    midiColumnLabel = std::make_unique<juce::Label>("midiCol", "MIDI");
    midiColumnLabel->setFont(FontManager::getInstance().getUIFont(8.0f));
    midiColumnLabel->setColour(juce::Label::textColourId,
                               ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
    midiColumnLabel->setJustificationType(juce::Justification::centred);

    // I/O routing icons (non-interactive visual indicators)
    auto inputDrawable =
        std::make_unique<juce::DrawableButton>("inputIcon", juce::DrawableButton::ImageFitted);
    track_controls::applyRoutingIconImage(inputDrawable.get(), BinaryData::Input_svg,
                                          BinaryData::Input_svgSize);
    inputDrawable->setInterceptsMouseClicks(false, false);
    inputIcon = std::move(inputDrawable);

    auto outputDrawable =
        std::make_unique<juce::DrawableButton>("outputIcon", juce::DrawableButton::ImageFitted);
    track_controls::applyRoutingIconImage(outputDrawable.get(), BinaryData::Output_svg,
                                          BinaryData::Output_svgSize);
    outputDrawable->setInterceptsMouseClicks(false, false);
    outputIcon = std::move(outputDrawable);
}

TrackHeadersPanel::TrackHeadersPanel(AudioEngine* audioEngine) : audioEngine_(audioEngine) {
    DBG("TrackHeadersPanel created with audioEngine=" << (audioEngine ? "valid" : "NULL"));
    setSize(TRACK_HEADER_WIDTH, 400);
    setWantsKeyboardFocus(true);
    addMouseListener(this, true);  // Receive child clicks for track selection
    roleHoverListener_.onCheck = [this] { return refreshRoleHover(); };

    // Register as TrackManager listener
    TrackManager::getInstance().addListener(this);

    // Register as ViewModeController listener
    ViewModeController::getInstance().addListener(this);
    if (const auto mode = ViewModeController::getInstance().getViewMode(); showsTimeline(mode))
        currentViewMode_ = mode;

    // Register as SelectionManager listener
    SelectionManager::getInstance().addListener(this);

    // Register as AutomationManager listener
    AutomationManager::getInstance().addListener(this);
    Config::getInstance().addListener(this);
    TrackRowExtensions::getInstance().addChangeListener(this);
    TrackDecorations::getInstance().addChangeListener(this);
    showIORouting_ = Config::getInstance().getShowTrackIORouting();

    // Set up MIDI activity monitoring
    // MIDI activity is handled via the lock-free MidiActivityMonitor
    // (triggerMidiActivity → getMidiActivityCounter in timerCallback).
    // No onNoteEvent callback needed here.

    // Build tracks from TrackManager
    tracksChanged();

    // Start timer for metering updates (30 FPS)
    startTimerHz(30);

    refreshInputSelectors();

    // Listen for MIDI device list changes (e.g. QWERTY keyboard toggled)
    MidiBridge::getInstance().addMidiDeviceListListener(this);
    if (audioEngine_) {
        if (auto* hardware = audioEngine_->getAudioIO())
            hardware->addListener(this);
    }
}

void TrackHeadersPanel::midiDeviceListChanged() {
    juce::MessageManager::callAsync([this]() { refreshInputSelectors(); });
}

void TrackHeadersPanel::hardwareChannelsChanged() {
    const auto& trackManager = TrackManager::getInstance();
    for (size_t i = 0; i < trackHeaders.size() && i < visibleTrackIds_.size(); ++i)
        if (const auto* track = trackManager.getTrack(visibleTrackIds_[i]))
            updateRoutingSelectorFromTrack(*trackHeaders[i], track);
}

TrackHeadersPanel::~TrackHeadersPanel() {
    MidiBridge::getInstance().removeMidiDeviceListListener(this);
    if (audioEngine_) {
        if (auto* hardware = audioEngine_->getAudioIO())
            hardware->removeListener(this);
    }
    stopTimer();
    TrackManager::getInstance().removeListener(this);
    SelectionManager::getInstance().removeListener(this);
    ViewModeController::getInstance().removeListener(this);
    AutomationManager::getInstance().removeListener(this);
    Config::getInstance().removeListener(this);
    TrackDecorations::getInstance().removeChangeListener(this);
    TrackRowExtensions::getInstance().removeChangeListener(this);
}

void TrackHeadersPanel::timerCallback() {
    // A highlight fades on the meter clock; one more frame clears its last step.
    const bool highlighting =
        TrackDecorations::getInstance().anyHighlightAt(juce::Time::getMillisecondCounterHiRes());
    if (highlighting || highlighting_)
        repaint();
    highlighting_ = highlighting;

    // Get metering data from the audio engine (30 FPS timer)
    if (!audioEngine_)
        return;

    auto& meters = audioEngine_->meters();
    auto& meteringBuffer = meters.arrangement;

    // Decay rate for MIDI activity (fade out over time)
    const float midiDecayRate = 0.7f;  // Per frame decay (~100ms to near-zero at 30fps)

    // Check for MIDI device changes every 60 frames (2 seconds at 30 FPS)
    static int midiDeviceCheckCounter = 0;
    if (++midiDeviceCheckCounter >= 60) {
        midiDeviceCheckCounter = 0;

        // Check if MIDI device count has changed
        auto midiInputs = MidiBridge::getInstance().getAvailableMidiInputs();
        static size_t lastMidiDeviceCount = 0;
        if (midiInputs.size() != lastMidiDeviceCount) {
            lastMidiDeviceCount = midiInputs.size();
            refreshInputSelectors();
        }
    }

    // Update meters and MIDI activity for all visible tracks
    for (auto& header : trackHeaders) {
        // Update audio meters
        MeterData data;
        if (drainPeak(meteringBuffer, header->trackId, data)) {
            if (header->meterComponent) {
                static_cast<LevelMeter*>(header->meterComponent.get())
                    ->setLevels(data.peakL, data.peakR);
            }
            if (header->isMaster && header->masterPeakLabel) {
                const float peakDb = gainToDb(std::max(data.peakL, data.peakR));
                header->masterPeakLabel->setText(peakDb <= MIN_DB ? "-inf"
                                                                  : juce::String(peakDb, 1),
                                                 juce::dontSendNotification);
            }
        }

        // Check for new MIDI note-on (counter comparison), gated by monitor mode
        auto counter = meters.midiActivity.getActivityCounter(header->trackId);
        if (counter != header->lastMidiCounter) {
            header->lastMidiCounter = counter;

            // Never gated on selection: the same predicate as MidiInputRouter.
            const auto* trackInfo = TrackManager::getInstance().getTrack(header->trackId);
            if (trackInfo != nullptr &&
                daw::ui::showsLiveMidiActivity(*trackInfo, audioEngine_->isPlaying())) {
                header->midiActivity = 1.0f;
                header->midiHoldFrames = 4;  // Hold bright for ~130ms at 30fps
            }
        }

        // Decay only after hold expires
        if (header->midiHoldFrames > 0) {
            header->midiHoldFrames--;
        } else if (header->midiActivity > 0.01f) {
            header->midiActivity *= midiDecayRate;
        }

        // Update indicator
        if (header->midiIndicator) {
            static_cast<MidiActivityIndicator*>(header->midiIndicator.get())
                ->setActivity(header->midiActivity);
        }
    }
}

void TrackHeadersPanel::viewModeChanged(ViewMode mode, const AudioEngineProfile& /*profile*/) {
    if (!showsTimeline(mode) || mode == currentViewMode_)
        return;  // The arrangement is hidden in that mode; see MainView::viewModeChanged.
    currentViewMode_ = mode;
    tracksChanged();  // Rebuild with new visibility settings
}

void TrackHeadersPanel::populateAudioInputOptions(RoutingSelector* selector, TrackId trackId) {
    if (!selector || !audioEngine_)
        return;
    // If no trackId provided, find it from the existing trackHeaders
    if (trackId == INVALID_TRACK_ID) {
        for (const auto& h : trackHeaders) {
            if (h->audioInputSelector.get() == selector) {
                trackId = h->trackId;
                break;
            }
        }
    }
    selector->meterInputsFrom(audioEngine_->getAudioIO());
    RoutingSyncHelper::populateAudioInputOptions(
        selector, RoutingSyncHelper::openDirection(audioEngine_->getAudioIO(), true), trackId,
        &inputTrackMapping_, &inputChannelMapping_);
}

void TrackHeadersPanel::populateAudioOutputOptions(RoutingSelector* selector,
                                                   TrackId currentTrackId) {
    if (!selector || !audioEngine_)
        return;
    RoutingSyncHelper::populateAudioOutputOptions(
        selector, currentTrackId,
        RoutingSyncHelper::openDirection(audioEngine_->getAudioIO(), false), outputTrackMapping_,
        &outputChannelMapping_);
}

void TrackHeadersPanel::populateMidiInputOptions(RoutingSelector* selector, TrackId trackId) {
    if (!selector || !audioEngine_)
        return;
    // If no trackId provided, find it from the existing trackHeaders
    if (trackId == INVALID_TRACK_ID) {
        for (const auto& h : trackHeaders) {
            if (h->inputSelector.get() == selector) {
                trackId = h->trackId;
                break;
            }
        }
    }
    RoutingSyncHelper::populateMidiInputOptions(selector, trackId, &midiInputTrackMapping_);
}

void TrackHeadersPanel::populateMidiOutputOptions(RoutingSelector* selector, TrackId trackId) {
    if (!selector || !audioEngine_)
        return;
    // If no trackId provided, find it from the existing trackHeaders
    if (trackId == INVALID_TRACK_ID) {
        for (const auto& h : trackHeaders) {
            if (h->midiOutputSelector.get() == selector) {
                trackId = h->trackId;
                break;
            }
        }
    }
    RoutingSyncHelper::populateMidiOutputOptions(selector, midiOutputTrackMapping_, trackId);
}

void TrackHeadersPanel::refreshInputSelectors() {
    for (auto& header : trackHeaders) {
        if (header->audioInputSelector)
            populateAudioInputOptions(header->audioInputSelector.get());
        if (header->inputSelector)
            populateMidiInputOptions(header->inputSelector.get());
    }

    repaint();
}

void TrackHeadersPanel::setupRoutingCallbacks(TrackHeader& header, TrackId trackId) {
    if (!audioEngine_)
        return;

    // Audio input selector callbacks (mutually exclusive with MIDI input)
    header.audioInputSelector->onEnabledChanged = [this, trackId](bool enabled) {
        if (enabled) {
            // Disable MIDI input (mutually exclusive) — find header by trackId
            for (auto& h : trackHeaders) {
                if (h->trackId == trackId) {
                    h->inputSelector->setEnabled(false);
                    break;
                }
            }
            // Preserve existing track input if already set, otherwise default
            auto* trackInfo = TrackManager::getInstance().getTrack(trackId);
            if (trackInfo && trackInfo->audioInputDevice.startsWith("track:"))
                TrackManager::getInstance().setTrackAudioInput(trackId,
                                                               trackInfo->audioInputDevice);
            else
                TrackManager::getInstance().setTrackAudioInput(trackId, "default");
        } else {
            TrackManager::getInstance().setTrackAudioInput(trackId, "");
        }
    };

    header.audioInputSelector->onSelectionChanged = [this, trackId](int selectedId) {
        if (selectedId == 1) {
            TrackManager::getInstance().setTrackAudioInput(trackId, "");
        } else if (selectedId >= 200) {
            // Track-as-input (resampling)
            auto it = inputTrackMapping_.find(selectedId);
            if (it != inputTrackMapping_.end()) {
                TrackManager::getInstance().setTrackAudioInput(trackId,
                                                               "track:" + juce::String(it->second));
            }
        } else if (selectedId >= 10) {
            // Map to a specific input device name
            auto it = inputChannelMapping_.find(selectedId);
            if (it != inputChannelMapping_.end())
                TrackManager::getInstance().setTrackAudioInput(trackId, it->second);
            else
                TrackManager::getInstance().setTrackAudioInput(trackId, "default");
        }
    };

    // MIDI input selector callbacks (mutually exclusive with audio input)
    // Capture midiInputTrackMapping_ by value so each header has its own snapshot
    // (the shared member is rebuilt per-header in populateMidiInputOptions)
    header.inputSelector->onEnabledChanged =
        [this, trackId, midiInMapping = midiInputTrackMapping_](bool enabled) {
            if (enabled) {
                // Disable audio input (mutually exclusive) — find header by trackId
                int selectedId = 1;
                for (auto& h : trackHeaders) {
                    if (h->trackId == trackId) {
                        h->audioInputSelector->setEnabled(false);
                        selectedId = h->inputSelector->getSelectedId();
                        break;
                    }
                }
                TrackManager::getInstance().setTrackAudioInput(trackId, "");
                if (selectedId == 1) {
                    TrackManager::getInstance().setTrackMidiInput(trackId, "all");
                } else if (selectedId >= 200) {
                    // Preserve existing track input instead of forcing "all"
                    auto it = midiInMapping.find(selectedId);
                    if (it != midiInMapping.end()) {
                        TrackManager::getInstance().setTrackMidiInput(
                            trackId, "track:" + juce::String(it->second));
                    } else {
                        TrackManager::getInstance().setTrackMidiInput(trackId, "all");
                    }
                } else if (selectedId >= 10) {
                    auto midiInputs = MidiBridge::getInstance().getAvailableMidiInputs();
                    int deviceIndex = selectedId - 10;
                    if (deviceIndex >= 0 && deviceIndex < static_cast<int>(midiInputs.size())) {
                        TrackManager::getInstance().setTrackMidiInput(trackId,
                                                                      midiInputs[deviceIndex].id);
                    } else {
                        TrackManager::getInstance().setTrackMidiInput(trackId, "all");
                    }
                } else {
                    TrackManager::getInstance().setTrackMidiInput(trackId, "all");
                }
            } else {
                TrackManager::getInstance().setTrackMidiInput(trackId, "");
            }
        };

    header.inputSelector->onSelectionChanged = [trackId, midiInMapping = midiInputTrackMapping_](
                                                   int selectedId) {
        if (selectedId == 2) {
            TrackManager::getInstance().setTrackMidiInput(trackId, "");
        } else if (selectedId == 1) {
            TrackManager::getInstance().setTrackMidiInput(trackId, "all");
        } else if (selectedId >= 200) {
            // Track-as-input (internal MIDI routing)
            auto it = midiInMapping.find(selectedId);
            if (it != midiInMapping.end()) {
                TrackManager::getInstance().setTrackMidiInput(trackId,
                                                              "track:" + juce::String(it->second));
            }
        } else if (selectedId >= 10) {
            auto midiInputs = MidiBridge::getInstance().getAvailableMidiInputs();
            int deviceIndex = selectedId - 10;
            if (deviceIndex >= 0 && deviceIndex < static_cast<int>(midiInputs.size())) {
                TrackManager::getInstance().setTrackMidiInput(trackId, midiInputs[deviceIndex].id);
            }
        }
    };

    // Output selector callbacks
    header.outputSelector->onEnabledChanged = [trackId](bool enabled) {
        if (enabled) {
            TrackManager::getInstance().setTrackAudioOutput(trackId, "master");
        } else {
            TrackManager::getInstance().setTrackAudioOutput(trackId, "");
        }
    };

    // Capture outputTrackMapping_ by value so each header has its own snapshot
    // (the shared member is rebuilt per-header in populateAudioOutputOptions)
    header.outputSelector->onSelectionChanged = [this, trackId,
                                                 mapping = outputTrackMapping_](int selectedId) {
        if (selectedId == 1) {
            // Master
            TrackManager::getInstance().setTrackAudioOutput(trackId, "master");
        } else if (selectedId == 2) {
            // None
            TrackManager::getInstance().setTrackAudioOutput(trackId, "");
        } else if (selectedId >= 200) {
            // Track destination (Group, Aux, Audio, Instrument)
            auto it = mapping.find(selectedId);
            if (it != mapping.end()) {
                TrackManager::getInstance().setTrackAudioOutput(
                    trackId, "track:" + juce::String(it->second));
            }
        } else if (selectedId >= 10) {
            // Hardware output — route to the mapped wave output device. Read
            // the shared member (rebuilt whenever options are, and identical
            // for every header) and copy the string — setTrackAudioOutput can
            // trigger a re-population that invalidates the iterator.
            auto it = outputChannelMapping_.find(selectedId);
            juce::String dest =
                it != outputChannelMapping_.end() ? it->second : juce::String("master");
            TrackManager::getInstance().setTrackAudioOutput(trackId, dest);
        }
    };

    // MIDI output selector callbacks
    header.midiOutputSelector->onEnabledChanged = [trackId](bool enabled) {
        if (!enabled) {
            TrackManager::getInstance().setTrackMidiOutput(trackId, "");
        }
        // When enabling, don't set anything yet — user picks a device from dropdown
    };

    // Capture midiOutputTrackMapping_ by value so each header has its own snapshot
    // (the shared member is rebuilt per-header in populateMidiOutputOptions)
    header.midiOutputSelector->onSelectionChanged =
        [trackId, midiOutMapping = midiOutputTrackMapping_](int selectedId) {
            if (selectedId == 1) {
                // None
                TrackManager::getInstance().setTrackMidiOutput(trackId, "");
            } else if (selectedId >= 200) {
                // "MIDI To track" — internal routing, mirror of the dest's MIDI input
                auto it = midiOutMapping.find(selectedId);
                if (it != midiOutMapping.end()) {
                    TrackManager::getInstance().routeMidiOutputToTrack(trackId, it->second);
                }
            } else if (selectedId >= 10) {
                auto midiOutputs = MidiBridge::getAvailableMidiOutputs();
                int deviceIndex = selectedId - 10;
                if (deviceIndex >= 0 && deviceIndex < static_cast<int>(midiOutputs.size())) {
                    TrackManager::getInstance().setTrackMidiOutput(trackId,
                                                                   midiOutputs[deviceIndex].id);
                }
            }
        };
}

void TrackHeadersPanel::tracksChanged() {
    // Clear existing track headers
    for (auto& header : trackHeaders) {
        removeChildComponent(header->nameLabel.get());
        removeChildComponent(header->roleIcon.get());
        removeChildComponent(header->muteButton.get());
        removeChildComponent(header->masterMuteButton.get());
        removeChildComponent(header->soloButton.get());
        removeChildComponent(header->recordButton.get());
        removeChildComponent(header->monitorButton.get());
        removeChildComponent(header->automationButton.get());
        removeChildComponent(header->chordAuditionButton.get());
        removeChildComponent(header->volumeLabel.get());
        removeChildComponent(header->panLabel.get());
        removeChildComponent(header->masterPeakLabel.get());
        removeChildComponent(header->collapseButton.get());
        removeChildComponent(header->audioInputSelector.get());
        removeChildComponent(header->inputSelector.get());
        removeChildComponent(header->outputSelector.get());
        removeChildComponent(header->midiOutputSelector.get());
    }
    trackHeaders.clear();
    visibleTrackIds_.clear();
    selectedTrackIndices_.clear();

    // Build visible tracks list (respecting hierarchy)
    auto& trackManager = TrackManager::getInstance();
    auto topLevelTracks = trackManager.getVisibleTopLevelTracks(currentViewMode_);

    // Helper lambda to add track and its visible children recursively
    std::function<void(TrackId, int)> addTrackRecursive = [&](TrackId trackId, int depth) {
        const auto* track = trackManager.getTrack(trackId);
        if (!track || !track->isVisibleIn(currentViewMode_))
            return;

        if (!occupiesArrangementRow(track->type))
            return;  // Rendered in the aux strip instead — see the predicate.

        visibleTrackIds_.push_back(trackId);

        auto header = std::make_unique<TrackHeader>(track->name);
        header->trackId = trackId;
        header->depth = depth;
        header->isGroup = track->isGroup() || track->hasChildren();
        header->isMultiOut = (track->type == TrackType::MultiOut);
        header->isMaster = (track->type == TrackType::Master);
        header->isChordTrack = (track->type == TrackType::Chord);
        header->isSeparator = track->isSeparator();
        header->isGroupTrack = track->isGroup();
        header->policy = TrackControlsPolicy::forTrack(*track);
        header->isCollapsed = track->isCollapsedIn(currentViewMode_);
        header->muted = track->muted;
        header->solo = track->soloed;
        header->frozen = track->frozen;
        refreshAvailability(*header);
        header->volume = track->volume;
        header->pan = track->pan;

        // Set track colour on swatch
        header->trackColour = track->colour;

        // Use height from view settings
        header->height = track->viewSettings.getHeight(currentViewMode_);
        header->accessoryHeight = TrackRowExtensions::getInstance().accessoryHeight(trackId);

        // Set up callbacks with track ID (not index)
        setupTrackHeaderWithId(*header, trackId);

        if (header->isSeparator) {
            addAndMakeVisible(*header->nameLabel);
            trackHeaders.push_back(std::move(header));
            return;
        }

        // Add components
        addAndMakeVisible(*header->nameLabel);
        header->roleIcon->setTrack(trackId, track->role);
        addChildComponent(*header->roleIcon);
        header->nameLabel->addMouseListener(&roleHoverListener_, true);
        header->roleIcon->setShowsEmptySlot(false);
        header->roleIcon->addMouseListener(&roleHoverListener_, false);
        if (header->isMaster) {
            addChildComponent(*header->muteButton);
            addAndMakeVisible(*header->masterMuteButton);
        } else {
            addAndMakeVisible(*header->muteButton);
            addChildComponent(*header->masterMuteButton);
        }
        addAndMakeVisible(*header->soloButton);
        addAndMakeVisible(*header->recordButton);
        addAndMakeVisible(*header->monitorButton);
        addAndMakeVisible(*header->automationButton);
        addChildComponent(*header->chordAuditionButton);
        addAndMakeVisible(*header->volumeLabel);
        addAndMakeVisible(*header->panLabel);
        addChildComponent(*header->masterPeakLabel);
        addAndMakeVisible(*header->audioInputSelector);
        addAndMakeVisible(*header->inputSelector);
        addAndMakeVisible(*header->outputSelector);
        addAndMakeVisible(*header->midiOutputSelector);
        addAndMakeVisible(*header->audioColumnLabel);
        addAndMakeVisible(*header->midiColumnLabel);
        addAndMakeVisible(*header->inputIcon);
        addAndMakeVisible(*header->outputIcon);
        for (auto& sendLabel : header->sendLabels) {
            addChildComponent(*sendLabel);  // Hidden by default; shown when track has sends
        }
        addAndMakeVisible(*header->meterComponent);
        addAndMakeVisible(*header->midiIndicator);
        addAndMakeVisible(*header->sessionModeButton);

        // Wire session mode button
        auto* smBtn = static_cast<SessionModeButton*>(header->sessionModeButton.get());
        smBtn->setSessionMode(track->playbackMode == TrackPlaybackMode::Session);
        smBtn->onClick = [this, trackId, smBtn]() {
            if (audioEngine_)
                audioEngine_->stopSessionTrack(trackId);
            smBtn->setSessionMode(false);  // hide immediately; the timer resyncs state
        };

        // Add collapse button for groups and tracks with multi-out children
        if (header->isGroup || track->hasChildren()) {
            updateCollapseButtonIcon(*header);
            header->collapseButton->onClick = [this, trackId]() { handleCollapseToggle(trackId); };
            addAndMakeVisible(*header->collapseButton);
        }

        // Update UI state
        header->muteButton->setToggleState(track->muted, juce::dontSendNotification);
        header->masterMuteButton->setToggleState(track->muted, juce::dontSendNotification);
        header->soloButton->setToggleState(track->soloed, juce::dontSendNotification);
        header->recordButton->setToggleState(track->recordArmed, juce::dontSendNotification);
        if (header->isChordTrack)
            header->chordAuditionButton->refresh();
        header->volumeLabel->setValue(gainToDb(track->volume), juce::dontSendNotification);
        header->panLabel->setValue(track->pan, juce::dontSendNotification);

        // Sync monitor button state
        header->monitorButton->refresh();

        trackHeaders.push_back(std::move(header));

        // Add children if group/instrument is not collapsed
        if (track->hasChildren() && !track->isCollapsedIn(currentViewMode_)) {
            for (auto childId : track->childIds) {
                addTrackRecursive(childId, depth + 1);
            }
        }
    };

    // Add all visible top-level tracks (and their children)
    for (auto trackId : topLevelTracks) {
        addTrackRecursive(trackId, 0);
    }

    // Sync routing selectors to match each track's saved input/output state
    for (size_t i = 0; i < trackHeaders.size(); ++i) {
        const auto* trk = trackManager.getTrack(visibleTrackIds_[i]);
        if (trk)
            updateRoutingSelectorFromTrack(*trackHeaders[i], trk);
    }

    // Sync automation lane visibility from AutomationManager
    syncAutomationLaneVisibility();
    rebuildLaneHeaderButtons();

    trackShades_ = trackShades(visibleTrackIds_);

    syncAccessories();
    updateTrackHeaderLayout();
    updateHeaderSelectionColours();
    namesAtBuild_.take();
    repaint();
}

void TrackHeadersPanel::changeListenerCallback(juce::ChangeBroadcaster* source) {
    if (source == &TrackDecorations::getInstance()) {
        for (auto& header : trackHeaders)
            applyDecorations(*header);
        updateTrackHeaderLayout();
        repaint();
        return;
    }
    const auto& extensions = TrackRowExtensions::getInstance();
    for (auto& header : trackHeaders)
        header->accessoryHeight = extensions.accessoryHeight(header->trackId);
    syncAccessories();
    updateTrackHeaderLayout();
    repaint();
    if (onLayoutChanged)
        onLayoutChanged();
}

void TrackHeadersPanel::syncAccessories() {
    const auto exists = [](TrackId id) {
        return TrackManager::getInstance().getTrack(id) != nullptr;
    };
    for (auto* accessory : accessories_.sync(TrackRowExtensions::getInstance().accessorySources(),
                                             visibleTrackIds_, exists))
        addAndMakeVisible(accessory);
}

void TrackHeadersPanel::layoutAccessories() {
    std::unordered_map<TrackId, int> rowOf;
    for (size_t i = 0; i < visibleTrackIds_.size(); ++i)
        rowOf[visibleTrackIds_[i]] = static_cast<int>(i);

    // Registrations stack in id order; all() is sorted by id first.
    std::unordered_map<TrackId, int> stacked;
    for (const auto& [key, placed] : accessories_.all()) {
        const auto row = rowOf.find(key.second);
        if (row == rowOf.end())
            continue;
        const auto area = getAccessoryArea(row->second);
        int& top = stacked[key.second];
        placed.component->setBounds(area.getX(), area.getY() + top, area.getWidth(),
                                    juce::jmin(placed.height, area.getHeight() - top));
        top += placed.height;
    }
}

bool TrackHeadersPanel::isFromAccessory(const juce::MouseEvent& event) const {
    for (const auto& [key, placed] : accessories_.all())
        if (event.originalComponent == placed.component.get() ||
            placed.component->isParentOf(event.originalComponent))
            return true;
    return false;
}

juce::Rectangle<int> TrackHeadersPanel::getAccessoryArea(int trackIndex) const {
    if (trackIndex < 0 || trackIndex >= static_cast<int>(trackHeaders.size()))
        return {};
    const auto& header = *trackHeaders[static_cast<size_t>(trackIndex)];
    const auto controls = getTrackHeaderArea(trackIndex);
    const auto strip = controls.withY(controls.getBottom()).withHeight(header.accessoryHeight);
    // Clear of the group strips on the nesting side, as the controls are.
    return SideColumn(!headersOnRight_).trimmed(strip, headerIndent(header));
}

void TrackHeadersPanel::rebuildIfRenamed() {
    if (namesAtBuild_.isStale())
        tracksChanged();
}

void TrackHeadersPanel::trackPropertyChanged(int trackId) {
    const auto* track = TrackManager::getInstance().getTrack(trackId);
    if (!track)
        return;
    accessories_.trackChanged(trackId);

    // Find the index in our visible tracks list
    int index = -1;
    for (size_t i = 0; i < visibleTrackIds_.size(); ++i) {
        if (visibleTrackIds_[i] == trackId) {
            index = static_cast<int>(i);
            break;
        }
    }

    if (index >= 0 && index < static_cast<int>(trackHeaders.size())) {
        auto& header = *trackHeaders[index];

        // A new colour can change which neighbours match.
        if (header.trackColour != track->colour)
            trackShades_ = trackShades(visibleTrackIds_);

        header.name = track->name;
        header.muted = track->muted;
        header.solo = track->soloed;
        header.frozen = track->frozen;
        refreshAvailability(header);
        header.volume = track->volume;
        header.pan = track->pan;

        // Note: Don't update height here - height should only change via:
        // 1. tracksChanged() (initial load)
        // 2. setTrackHeight() (user resize)
        // Updating height on every property change would reset user's resize

        header.nameLabel->setText(track->name, juce::dontSendNotification);
        const bool hadRole = header.roleIcon->hasRole();
        header.roleIcon->setTrack(header.trackId, track->role);
        if (header.isSeparator || hadRole != header.roleIcon->hasRole()) {
            updateTrackHeaderLayout();
            repaint();
        }
        header.muteButton->setToggleState(track->muted, juce::dontSendNotification);
        header.masterMuteButton->setToggleState(track->muted, juce::dontSendNotification);
        header.soloButton->setToggleState(track->soloed, juce::dontSendNotification);
        header.recordButton->setToggleState(track->recordArmed, juce::dontSendNotification);
        if (header.isChordTrack)
            header.chordAuditionButton->refresh();

        header.volumeLabel->setValue(gainToDb(track->volume), juce::dontSendNotification);
        header.panLabel->setValue(track->pan, juce::dontSendNotification);

        // Update monitor button
        if (header.monitorButton) {
            header.monitorButton->refresh();
        }

        // Update track colour
        header.trackColour = track->colour;
        updateHeaderSelectionColours();

        // Update session mode button
        if (header.sessionModeButton) {
            static_cast<SessionModeButton*>(header.sessionModeButton.get())
                ->setSessionMode(track->playbackMode == TrackPlaybackMode::Session);
        }

        // Update routing selectors to match track state
        updateRoutingSelectorFromTrack(header, track);

        // MultiOut children: show where audio actually goes (parent's output destination)
        if (header.isMultiOut && track->hasParent()) {
            juce::String outputName = magda::technicalText(magda::TechnicalTextToken::Master);
            if (auto* parent = TrackManager::getInstance().getTrack(track->parentId)) {
                if (parent->hasParent()) {
                    if (auto* group = TrackManager::getInstance().getTrack(parent->parentId)) {
                        if (group->isGroup())
                            outputName = group->name;
                    }
                }
            }
            header.outputSelector->setOptions({{1, outputName}});
            header.outputSelector->setSelectedId(1);
            header.outputSelector->setEnabled(false);
        }

        // Update send labels from track data
        if (track->sends.size() == header.sendLabels.size()) {
            // Same count — update levels in-place (avoids destroying labels mid-drag)
            for (const auto& [label, send] : std::views::zip(header.sendLabels, track->sends))
                label->setValue(gainToDb(send.level), juce::dontSendNotification);
        } else {
            // Send count changed — full rebuild
            rebuildSendLabels(header, trackId);
        }

        updateTrackHeaderLayout();
        repaint();
    }
}

void TrackHeadersPanel::trackDevicesChanged(TrackId trackId) {
    // Sends were added or removed — rebuild send labels for this track
    for (size_t i = 0; i < visibleTrackIds_.size(); ++i) {
        if (visibleTrackIds_[i] == trackId && i < trackHeaders.size()) {
            rebuildSendLabels(*trackHeaders[i], trackId);
            refreshAvailability(*trackHeaders[i]);
            updateTrackHeaderLayout();
            repaint();
            break;
        }
    }
}

void TrackHeadersPanel::devicePropertyChanged(const magda::ChainNodePath& devicePath) {
    // An External Instrument's send/return picker changed: re-lay-out so the
    // track-level read-only MIDI-out / audio-in mirror picks up the new
    // value. Gated on the routing actually differing from the mirrored one -
    // this fires for EVERY device property change (per-tick gain drags
    // included) and a full header re-layout each tick is wasteful.
    for (size_t i = 0; i < visibleTrackIds_.size(); ++i) {
        if (visibleTrackIds_[i] == devicePath.trackId && i < trackHeaders.size()) {
            const auto& header = *trackHeaders[i];
            const auto routing =
                TrackManager::getInstance().getExternalInstrumentRouting(devicePath.trackId);
            if (routing.present != header.extRoutingPresent ||
                routing.midiOut != header.extRoutingMidiOut ||
                routing.audioReturn != header.extRoutingAudioReturn) {
                updateTrackHeaderLayout();
                repaint();
            }
            break;
        }
    }
}

void TrackHeadersPanel::updateRoutingSelectorFromTrack(TrackHeader& header,
                                                       const TrackInfo* track) {
    if (!track || !audioEngine_)
        return;
    RoutingSyncHelper::syncSelectorsFromTrack(
        *track, header.audioInputSelector.get(), header.inputSelector.get(),
        header.outputSelector.get(), header.midiOutputSelector.get(), audioEngine_->getAudioIO(),
        header.trackId, outputTrackMapping_, midiOutputTrackMapping_, &inputTrackMapping_,
        &inputChannelMapping_, &midiInputTrackMapping_, &outputChannelMapping_);
}

int TrackHeadersPanel::lastRowOfGroup(int groupRow) const {
    const int level = trackHeaders[static_cast<size_t>(groupRow)]->depth;
    int lastRow = groupRow;
    while (lastRow + 1 < static_cast<int>(trackHeaders.size()) &&
           trackHeaders[static_cast<size_t>(lastRow + 1)]->depth > level)
        ++lastRow;
    return lastRow;
}

void TrackHeadersPanel::refreshAvailability(TrackHeader& header) {
    auto& tracks = TrackManager::getInstance();
    header.enabled = tracks.isTrackEnabled(header.trackId);
    header.unavailable = unavailableDevicesText(tracks.getUnavailableDeviceNames(header.trackId));
    applyDecorations(header);
}

/// A lock leaves the controls in view but takes no input; selection and menus still work.
void TrackHeadersPanel::applyDecorations(TrackHeader& header) {
    if (header.nameLabel == nullptr)
        return;
    header.nameLabel->setTooltip(track_decoration::tooltipWith(header.unavailable, header.trackId));
    const bool locked = TrackDecorations::getInstance().isLocked(header.trackId);
    header.nameLabel->setEditable(false, !locked);

    std::vector<juce::Component*> controls{
        header.muteButton.get(),          header.masterMuteButton.get(),
        header.chordAuditionButton.get(), header.soloButton.get(),
        header.recordButton.get(),        header.monitorButton.get(),
        header.volumeLabel.get(),         header.panLabel.get(),
        header.automationButton.get(),    header.audioInputSelector.get(),
        header.inputSelector.get(),       header.outputSelector.get(),
        header.midiOutputSelector.get(),  header.sessionModeButton.get(),
    };
    for (auto& send : header.sendLabels)
        controls.push_back(send.get());
    for (auto* control : controls) {
        if (control == nullptr)
            continue;
        control->setInterceptsMouseClicks(!locked, !locked);
        control->setAlpha(locked ? track_decoration::kLockedAlpha : 1.0f);
    }
}

void TrackHeadersPanel::paintDecorations(juce::Graphics& g) {
    auto& registry = TrackDecorations::getInstance();
    const double now = juce::Time::getMillisecondCounterHiRes();
    for (size_t i = 0; i < trackHeaders.size(); ++i) {
        const auto& header = *trackHeaders[i];
        if (header.isSeparator)
            continue;
        const auto decorations = registry.on(header.trackId);
        const auto glow = registry.highlightAt(header.trackId, now);
        if (decorations.empty() && !glow)
            continue;

        auto area = getTrackHeaderArea(static_cast<int>(i));
        if (!area.intersects(getLocalBounds()))
            continue;
        if (showIORouting_)
            SideColumn(headersOnRight_).removeFrom(area, IO_COLUMN_WIDTH);
        const auto bgArea = SideColumn(!headersOnRight_).trimmed(area, headerIndent(header));

        track_decoration::paintEdges(g, bgArea, !headersOnRight_, decorations);
        track_decoration::paintBadges(g, header.badgeArea, decorations,
                                      registry.isLocked(header.trackId),
                                      ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
        if (glow)
            track_decoration::paintHighlight(g, bgArea, *glow);
    }
}

/// Over the controls, so the whole head reads as off; the band says why (#3101).
void TrackHeadersPanel::paintDisabledHeaders(juce::Graphics& g) {
    for (size_t i = 0; i < trackHeaders.size(); ++i) {
        const auto& header = *trackHeaders[i];
        if (header.enabled || header.isSeparator)
            continue;

        auto area = getTrackHeaderArea(static_cast<int>(i));
        if (!area.intersects(getLocalBounds()))
            continue;
        if (showIORouting_)
            SideColumn(headersOnRight_).removeFrom(area, IO_COLUMN_WIDTH);
        auto bgArea = SideColumn(!headersOnRight_).trimmed(area, headerIndent(header));

        g.setColour(juce::Colours::black.withAlpha(0.35f));
        g.fillRect(bgArea);

        const bool missing = header.unavailable.isNotEmpty();
        const auto band = bgArea.removeFromBottom(juce::jmin(16, bgArea.getHeight() / 2));
        g.setColour(juce::Colours::black.withAlpha(0.6f));
        g.fillRect(band);
        g.setColour(ActiveTheme::getColour(missing ? ActiveTheme::STATUS_WARNING
                                                   : ActiveTheme::TEXT_SECONDARY));
        g.setFont(FontManager::getInstance().getUIFont(10.0f));
        g.drawText(missing ? header.unavailable : tr("tracks.disabled"), band.reduced(6, 0),
                   juce::Justification::centredLeft, true);
    }
}

void TrackHeadersPanel::paintOverChildren(juce::Graphics& g) {
    paintDisabledHeaders(g);
    paintDecorations(g);

    // Full bar selection: one light rim in the bar's tone round the whole header, drawn over the
    // children so the meter on the outer edge sits inside it. A selected group's rim takes in
    // its whole wrapper, in either colour style.
    const bool fullBar = Config::getInstance().getTrackColourStyle() == "full";
    for (int index : selectedTrackIndices_) {
        if (index < 0 || index >= static_cast<int>(trackHeaders.size()))
            continue;
        const auto& header = *trackHeaders[static_cast<size_t>(index)];
        if (header.isMaster || header.trackColour == juce::Colour(0xFF444444) ||
            (!fullBar && !header.isGroupTrack))
            continue;

        auto area = getTrackHeaderArea(index);
        int indent = headerIndent(header);
        if (header.isGroupTrack) {
            const int lastRow = lastRowOfGroup(index);
            area = area.withBottom(getTrackYPosition(lastRow) + getTrackTotalHeight(lastRow));
            indent = header.depth * INDENT_WIDTH;  // Its strip is part of it.
        }
        if (!area.intersects(getLocalBounds()))
            continue;
        if (showIORouting_)
            SideColumn(headersOnRight_).removeFrom(area, IO_COLUMN_WIDTH);
        const auto bgArea = SideColumn(!headersOnRight_).trimmed(area, indent);
        g.setColour(
            deriveShadedTrackSwatch(header.trackColour, shadeOf(trackShades_, header.trackId))
                .brighter(0.6f));
        g.drawRect(bgArea, 1);
    }
}

void TrackHeadersPanel::paint(juce::Graphics& g) {
    g.fillAll(ActiveTheme::getColour(ActiveTheme::PANEL_BACKGROUND));

    // Draw border
    g.setColour(ActiveTheme::getColour(ActiveTheme::BORDER));
    g.drawRect(getLocalBounds(), 1);

    // Draw track headers and automation lane headers, for the rows the repaint covers: a
    // meter repaints a few pixels many times a second. A child's group strip reaches back
    // across the row above, hence the previous row's top.
    const auto clip = g.getClipBounds();
    int rowTop = 0;
    int previousRowTop = 0;
    for (size_t i = 0; i < trackHeaders.size(); ++i) {
        const int rowBottom = rowTop + getTrackTotalHeight(static_cast<int>(i));
        const bool inClip = rowBottom > clip.getY() && previousRowTop < clip.getBottom();
        previousRowTop = std::exchange(rowTop, rowBottom);
        if (!inClip)
            continue;

        auto headerArea = getTrackHeaderArea(static_cast<int>(i));
        if (headerArea.intersects(getLocalBounds())) {
            paintTrackHeader(g, *trackHeaders[i], headerArea,
                             selectedTrackIndices_.count(static_cast<int>(i)) > 0);

            // Draw resize handle
            if (!trackHeaders[i]->isSeparator) {
                auto resizeArea = getResizeHandleArea(static_cast<int>(i));
                paintResizeHandle(g, resizeArea);
            }
        }

        // Draw automation lane headers for this track
        paintAutomationLaneHeaders(g, static_cast<int>(i));

        paintGroupStrips(g, static_cast<int>(i));
    }

    // Draw drag-and-drop feedback on top
    paintDragFeedback(g);

    // Ghost-header preview (drag-to-create flows — files or devices).
    // Colours match what TrackManager::createTrack will assign (project palette
    // indexed by track count), so the preview is a faithful prediction.
    if (!ghostHeaderLabels_.isEmpty()) {
        const auto& projectDefaults =
            ProjectManager::getInstance().getCurrentProjectInfo().defaults;
        int topY = 0;
        for (int i = static_cast<int>(trackHeaders.size()) - 1; i >= 0; --i) {
            if (!trackHeaders[i]->isMaster) {
                topY = getTrackYPosition(i) + getTrackTotalHeight(i);
                break;
            }
        }
        const int ghostHeight = DEFAULT_TRACK_HEIGHT;
        const int w = getWidth();
        // Master is stored separately in TrackManager, so `trackHeaders.size()`
        // would include it and drift by one from the colour index used in
        // `TrackManager::createTrack`. Use `getNumTracks()` for a faithful match.
        const int baseIndex = TrackManager::getInstance().getNumTracks();

        for (int i = 0; i < ghostHeaderLabels_.size(); ++i) {
            const int y0 = topY + i * ghostHeight;
            const auto tint = juce::Colour(projectDefaults.colourForIndex(baseIndex + i));
            const bool isNewTrackDropTarget = pluginDragActive_ && pluginDropTrackIndex_ < 0;
            const auto outlineColour =
                isNewTrackDropTarget ? juce::Colours::deepskyblue : tint.withAlpha(0.7f);

            juce::Rectangle<int> headerRect(0, y0, w, ghostHeight);
            g.setColour(tint.withAlpha(isNewTrackDropTarget ? 0.24f : 0.18f));
            g.fillRect(headerRect);
            g.setColour(outlineColour.withAlpha(isNewTrackDropTarget ? 0.9f : 0.7f));
            g.drawRect(headerRect.reduced(isNewTrackDropTarget ? 2 : 0),
                       isNewTrackDropTarget ? 2 : 1);

            // Accent stripe on the left so it reads as a track header.
            g.setColour(isNewTrackDropTarget ? juce::Colours::deepskyblue : tint);
            g.fillRect(0, y0, isNewTrackDropTarget ? 6 : 4, ghostHeight);

            auto textArea = headerRect.reduced(14, 10);
            if (isNewTrackDropTarget) {
                auto badge = textArea.removeFromLeft(26).withSizeKeepingCentre(20, 20);
                g.setColour(juce::Colours::deepskyblue.withAlpha(0.18f));
                g.fillRoundedRectangle(badge.toFloat(), 4.0f);
                g.setColour(juce::Colours::deepskyblue.withAlpha(0.95f));
                g.drawRoundedRectangle(badge.toFloat(), 4.0f, 1.5f);
                g.setFont(FontManager::getInstance().getUIFontBold(17.0f));
                g.drawFittedText("+", badge, juce::Justification::centred, 1);
                textArea.removeFromLeft(6);
            }

            g.setColour(isNewTrackDropTarget ? juce::Colours::white : tint.brighter(0.4f));
            g.setFont(FontManager::getInstance().getUIFontBold(13.0f));
            const auto detail =
                i < ghostHeaderDetailLabels_.size() ? ghostHeaderDetailLabels_[i] : juce::String();
            if (detail.isNotEmpty()) {
                auto titleArea = textArea.removeFromTop(22);
                g.drawFittedText(ghostHeaderLabels_[i], titleArea, juce::Justification::centredLeft,
                                 1);
                g.setColour(juce::Colours::white.withAlpha(0.7f));
                g.setFont(FontManager::getInstance().getUIFont(11.0f));
                g.drawFittedText(detail, textArea, juce::Justification::centredLeft, 1);
            } else {
                g.drawFittedText(ghostHeaderLabels_[i], textArea, juce::Justification::centredLeft,
                                 1);
            }
        }
    }

    // Draw plugin drop highlight
    if (pluginDragActive_) {
        if (pluginDropTrackIndex_ < 0) {
            // Targeting empty area: ghost header(s) show where the new track
            // will land. Only fall back to a "line at the bottom" when the
            // ghost is scrolled out of the visible viewport.
            int lineY = 0;
            for (int i = static_cast<int>(trackHeaders.size()) - 1; i >= 0; --i) {
                if (!trackHeaders[i]->isMaster) {
                    lineY = getTrackYPosition(i) + getTrackTotalHeight(i);
                    break;
                }
            }

            auto* vp = findParentComponentOfClass<juce::Viewport>();
            const int visibleBottom = vp ? (vp->getViewPositionY() + vp->getHeight()) : getHeight();
            const bool ghostVisible = !ghostHeaderLabels_.isEmpty() && lineY < visibleBottom;

            if (!ghostVisible) {
                const int drawY = juce::jmax(0, visibleBottom - 3);
                g.setColour(juce::Colours::yellow.withAlpha(0.9f));
                g.fillRect(0, drawY, getWidth(), 3);
            }
        } else if (pluginDropTrackIndex_ < static_cast<int>(trackHeaders.size())) {
            // Targeting an existing track: highlight it. The hovered-track
            // rectangle is the only indicator — no redundant horizontal line.
            auto area = getTrackHeaderArea(pluginDropTrackIndex_);
            g.setColour(juce::Colours::yellow.withAlpha(0.10f));
            g.fillRect(area);
            g.setColour(juce::Colours::yellow.withAlpha(0.65f));
            g.drawRect(area, 1);

            auto pill = area.reduced(10, 8).removeFromTop(20);
            pill.setLeft(juce::jmax(pill.getX(), pill.getRight() - 78));
            g.setColour(juce::Colours::yellow.withAlpha(0.16f));
            g.fillRoundedRectangle(pill.toFloat(), 4.0f);
            g.setColour(juce::Colours::yellow.withAlpha(0.85f));
            g.drawRoundedRectangle(pill.toFloat(), 4.0f, 1.0f);
            g.setFont(FontManager::getInstance().getUIFontBold(10.0f));
            g.drawFittedText(juce::ModifierKeys::getCurrentModifiersRealtime().isAltDown()
                                 ? "COPY HERE"
                                 : "MOVE HERE",
                             pill.reduced(5, 1), juce::Justification::centred, 1);
        }
    }
}

void TrackHeadersPanel::resized() {
    updateTrackHeaderLayout();
}

void TrackHeadersPanel::refreshHeaderSideLayout() {
    updateTrackHeaderLayout();
    repaint();
}

void TrackHeadersPanel::setGhostHeaders(const juce::StringArray& labels,
                                        const juce::StringArray& detailLabels) {
    if (ghostHeaderLabels_ == labels && ghostHeaderDetailLabels_ == detailLabels)
        return;
    ghostHeaderLabels_ = labels;
    ghostHeaderDetailLabels_ = detailLabels;
    repaint();
}

// Names read light on every head; a full-bar head gives them its own name colour. Values are
// JetBrains Mono.
void TrackHeadersPanel::updateHeaderSelectionColours() {
    const auto& config = Config::getInstance();
    const bool fullBar = config.getTrackColourStyle() == "full";
    const auto valueFont = FontManager::getInstance().getMonoFont(10.0f);
    for (auto& header : trackHeaders) {
        header->volumeLabel->setFont(valueFont);
        header->panLabel->setFont(valueFont);
        const bool colouredHead =
            fullBar && !header->isMaster && header->trackColour != juce::Colour(0xFF444444);
        header->nameLabel->setColour(juce::Label::textColourId,
                                     colouredHead
                                         ? trackHeadNameColour()
                                         : ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY));
        header->nameLabel->setColour(juce::Label::textWhenEditingColourId,
                                     ActiveTheme::getTextColour());
        header->nameLabel->setColour(juce::Label::backgroundWhenEditingColourId,
                                     ActiveTheme::getColour(ActiveTheme::SURFACE));
        header->nameLabel->setColour(juce::Label::outlineWhenEditingColourId,
                                     ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY));
        static_cast<TrackNameLabel*>(header->nameLabel.get())
            ->setTextShadow(colouredHead && !ThemeManager::isLightTheme());
        static_cast<MidiActivityIndicator*>(header->midiIndicator.get())
            ->setOnColouredHead(colouredHead);
    }
}

void TrackHeadersPanel::configChanged() {
    updateHeaderSelectionColours();
    repaint();
}

void TrackHeadersPanel::lookAndFeelChanged() {
    sliderLookAndFeel_.refreshThemeColours();
    // Per-track header labels cache concrete text colours, so a repaint alone
    // won't refresh them after a theme switch. Name labels are selection-aware
    // (handled by updateHeaderSelectionColours); the compact peak and column
    // labels are plain secondary-text labels.
    updateHeaderSelectionColours();
    const auto secondary = ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY);
    for (auto& header : trackHeaders) {
        if (!header)
            continue;
        if (header->masterPeakLabel)
            header->masterPeakLabel->setColour(juce::Label::textColourId, secondary);
        if (header->audioColumnLabel)
            header->audioColumnLabel->setColour(juce::Label::textColourId, secondary);
        if (header->midiColumnLabel)
            header->midiColumnLabel->setColour(juce::Label::textColourId, secondary);
        // The routing icons and collapse chevrons bake the palette into their
        // drawables at construction; rebuild them with the active palette.
        track_controls::applyRoutingIconImage(header->inputIcon.get(), BinaryData::Input_svg,
                                              BinaryData::Input_svgSize);
        track_controls::applyRoutingIconImage(header->outputIcon.get(), BinaryData::Output_svg,
                                              BinaryData::Output_svgSize);
        if (header->collapseButton)
            updateCollapseButtonIcon(*header);
    }
}

void TrackHeadersPanel::selectTrack(int index) {
    if (index >= 0 && index < static_cast<int>(trackHeaders.size())) {
        selectedTrackIndices_.clear();
        selectedTrackIndices_.insert(index);
        updateHeaderSelectionColours();

        // Notify SelectionManager of selection change (which syncs with TrackManager)
        TrackId trackId = trackHeaders[index]->trackId;
        SelectionManager::getInstance().selectTrack(trackId);

        if (onTrackSelected) {
            onTrackSelected(index);
        }

        grabKeyboardFocus();
        repaint();
    }
}

void TrackHeadersPanel::trackSelectionChanged(TrackId trackId) {
    selectedTrackIndices_.clear();
    for (size_t i = 0; i < visibleTrackIds_.size(); ++i) {
        if (visibleTrackIds_[i] == trackId) {
            selectedTrackIndices_.insert(static_cast<int>(i));
            break;
        }
    }
    updateHeaderSelectionColours();
    repaint();
}

void TrackHeadersPanel::selectionTypeChanged(SelectionType /*newType*/) {
    // Handled by trackSelectionChanged / multiTrackSelectionChanged
}

void TrackHeadersPanel::multiTrackSelectionChanged(const std::unordered_set<TrackId>& trackIds) {
    selectedTrackIndices_.clear();
    for (size_t i = 0; i < visibleTrackIds_.size(); ++i) {
        if (trackIds.count(visibleTrackIds_[i]) > 0) {
            selectedTrackIndices_.insert(static_cast<int>(i));
        }
    }
    updateHeaderSelectionColours();
    repaint();
}

int TrackHeadersPanel::getNumTracks() const {
    return static_cast<int>(trackHeaders.size());
}

void TrackHeadersPanel::setTrackHeight(int trackIndex, int height) {
    if (trackIndex >= 0 && trackIndex < static_cast<int>(trackHeaders.size())) {
        height = trackHeaders[trackIndex]->isSeparator
                     ? juce::jlimit(kSeparatorRowHeight, kMaxSeparatorRowHeight, height)
                     : juce::jlimit(MIN_TRACK_HEIGHT, MAX_TRACK_HEIGHT, height);
        if (trackHeaders[trackIndex]->height == height)
            return;
        trackHeaders[trackIndex]->height = height;

        // Persist to TrackManager so height survives tracksChanged() rebuilds
        TrackId trackId = trackHeaders[trackIndex]->trackId;
        TrackManager::getInstance().setTrackHeight(trackId, currentViewMode_, height);

        updateTrackHeaderLayout();
        repaint();

        if (onTrackHeightChanged) {
            onTrackHeightChanged(trackIndex, height);
        }
    }
}

int TrackHeadersPanel::getTrackHeight(int trackIndex) const {
    if (trackIndex >= 0 && trackIndex < static_cast<int>(trackHeaders.size())) {
        return trackHeaders[trackIndex]->height;
    }
    return DEFAULT_TRACK_HEIGHT;
}

int TrackHeadersPanel::getTotalTracksHeight() const {
    int totalHeight = 0;
    for (size_t i = 0; i < trackHeaders.size(); ++i) {
        totalHeight += getTrackTotalHeight(static_cast<int>(i));
    }
    return totalHeight;
}

int TrackHeadersPanel::getTrackYPosition(int trackIndex) const {
    int yPosition = 0;
    for (int i = 0; i < trackIndex && i < static_cast<int>(trackHeaders.size()); ++i) {
        yPosition += getTrackTotalHeight(i);
    }
    return yPosition;
}

int TrackHeadersPanel::getTrackRowHeight(int trackIndex) const {
    if (trackIndex < 0 || trackIndex >= static_cast<int>(trackHeaders.size()))
        return 0;
    const auto& header = *trackHeaders[static_cast<size_t>(trackIndex)];
    return static_cast<int>(header.height * verticalZoom) + header.accessoryHeight;
}

int TrackHeadersPanel::getTrackTotalHeight(int trackIndex) const {
    if (trackIndex < 0 || trackIndex >= static_cast<int>(trackHeaders.size())) {
        return 0;
    }

    int totalHeight = getTrackRowHeight(trackIndex);

    // Add visible automation lanes
    if (trackIndex < static_cast<int>(visibleTrackIds_.size())) {
        TrackId trackId = visibleTrackIds_[trackIndex];
        totalHeight += getVisibleAutomationLanesHeight(trackId);
    }

    return totalHeight;
}

int TrackHeadersPanel::getVisibleAutomationLanesHeight(TrackId trackId) const {
    int totalHeight = 0;

    auto it = visibleAutomationLanes_.find(trackId);
    if (it != visibleAutomationLanes_.end()) {
        auto& manager = AutomationManager::getInstance();
        for (auto laneId : it->second) {
            const auto* lane = manager.getLane(laneId);
            if (lane && lane->visible) {
                int laneHeight = lane->expanded ? (AutomationLaneComponent::HEADER_HEIGHT +
                                                   static_cast<int>(lane->height * verticalZoom) +
                                                   AutomationLaneComponent::RESIZE_HANDLE_HEIGHT)
                                                : AutomationLaneComponent::HEADER_HEIGHT;
                totalHeight += laneHeight;
            }
        }
    }

    return totalHeight;
}

void TrackHeadersPanel::syncAutomationLaneVisibility() {
    visibleAutomationLanes_.clear();

    auto& manager = AutomationManager::getInstance();
    if (!manager.isGlobalLaneVisibilityEnabled()) {
        updateAutomationButtonStates();
        return;  // Global override: treat all lanes as hidden
    }

    for (auto trackId : visibleTrackIds_) {
        auto laneIds = manager.getLanesForTrack(trackId);
        for (auto laneId : laneIds) {
            const auto* lane = manager.getLane(laneId);
            if (lane && lane->visible) {
                visibleAutomationLanes_[trackId].push_back(laneId);
            }
        }
    }

    // Labels refresh their own automation visual state via the observer
    // pattern (DraggableValueLabel subscribes to AutomationManager when
    // bound to a target), so no manual push is needed here.
    updateAutomationButtonStates();
}

void TrackHeadersPanel::updateAutomationButtonStates() {
    auto& manager = AutomationManager::getInstance();
    for (auto& header : trackHeaders) {
        const bool hasLanes = !manager.getLanesForTrack(header->trackId).empty();
        if (header->automationButton)
            header->automationButton->setActive(hasLanes);
    }
}

void TrackHeadersPanel::automationLanesChanged() {
    syncAutomationLaneVisibility();
    rebuildLaneHeaderButtons();
    updateTrackHeaderLayout();
    if (onLayoutChanged)
        onLayoutChanged();
    repaint();
}

void TrackHeadersPanel::automationLanePropertyChanged(AutomationLaneId /*laneId*/) {
    syncAutomationLaneVisibility();
    rebuildLaneHeaderButtons();
    updateTrackHeaderLayout();
    if (onLayoutChanged)
        onLayoutChanged();
    repaint();
}

void TrackHeadersPanel::automationValueChanged(AutomationLaneId laneId, double normalizedValue) {
    // Pure-callback path that keeps volume/pan faders following automation
    // without polling. Fires on drag preview, stopped-rebake commits, and
    // playback writes (via AutomationPlaybackEngine's parameter
    // listener). We only care about track-level lanes — device parameter
    // lanes route through DeviceSlotComponent.
    const auto* lane = AutomationManager::getInstance().getLane(laneId);
    if (!lane)
        return;

    if (lane->target.kind != ControlTarget::Kind::TrackVolume &&
        lane->target.kind != ControlTarget::Kind::TrackPan)
        return;

    // Overridden state covers both "user dragging right now" and "user
    // released and the lane is latched to their value" — in either case we
    // must not yank the control back to the curve.
    if (AutomationManager::getInstance().getVisualState(lane->target) ==
        AutomationVisualState::Overridden)
        return;

    int index = -1;
    for (size_t i = 0; i < visibleTrackIds_.size(); ++i) {
        if (visibleTrackIds_[i] == lane->target.devicePath.trackId) {
            index = static_cast<int>(i);
            break;
        }
    }
    if (index < 0 || index >= static_cast<int>(trackHeaders.size()))
        return;

    auto& header = *trackHeaders[index];
    if (lane->target.kind == ControlTarget::Kind::TrackVolume) {
        // MAGDA normalized (FaderDB) → real dB for the draggable dB label.
        auto paramInfo = ParameterPresets::faderVolume(-1, "Volume");
        float dB = ParameterUtils::normalizedToReal(static_cast<float>(normalizedValue), paramInfo);
        if (header.volumeLabel)
            header.volumeLabel->setValue(dB, juce::dontSendNotification);
        // Keep the cached gain in sync so a later non-automation property
        // refresh doesn't snap the fader back to the stale value.
        header.volume = dbToGain(dB);
    } else {
        auto paramInfo = ParameterPresets::pan(-1, "Pan");
        float pan =
            ParameterUtils::normalizedToReal(static_cast<float>(normalizedValue), paramInfo);
        if (header.panLabel)
            header.panLabel->setValue(pan, juce::dontSendNotification);
        header.pan = pan;
    }
}

void TrackHeadersPanel::setVerticalZoom(double zoom) {
    zoom = juce::jlimit(0.5, 3.0, zoom);
    if (std::abs(zoom - verticalZoom) < 0.001)
        return;
    verticalZoom = zoom;
    updateTrackHeaderLayout();
    repaint();
}

void TrackHeadersPanel::setupTrackHeader(TrackHeader& header, int trackIndex) {
    // Name label callback
    header.nameLabel->onTextChange = [this, trackIndex]() {
        if (trackIndex < static_cast<int>(trackHeaders.size())) {
            auto& header = *trackHeaders[trackIndex];
            header.name = header.nameLabel->getText();

            if (onTrackNameChanged) {
                onTrackNameChanged(trackIndex, header.name);
            }
        }
    };

    // Mute button callback
    header.muteButton->onClick = [this, trackIndex]() {
        if (trackIndex < static_cast<int>(trackHeaders.size())) {
            auto& header = *trackHeaders[trackIndex];
            header.muted = header.muteButton->getToggleState();

            if (onTrackMutedChanged) {
                onTrackMutedChanged(trackIndex, header.muted);
            }
        }
    };

    // Solo button callback
    header.soloButton->onClick = [this, trackIndex]() {
        if (trackIndex < static_cast<int>(trackHeaders.size())) {
            auto& header = *trackHeaders[trackIndex];
            header.solo = header.soloButton->getToggleState();

            if (onTrackSoloChanged) {
                onTrackSoloChanged(trackIndex, header.solo);
            }
        }
    };

    // Volume label callback
    header.volumeLabel->onValueChange = [this, trackIndex]() {
        if (trackIndex < static_cast<int>(trackHeaders.size())) {
            auto& header = *trackHeaders[trackIndex];
            // Convert dB to linear gain
            header.volume = dbToGain(static_cast<float>(header.volumeLabel->getValue()));

            if (onTrackVolumeChanged) {
                onTrackVolumeChanged(trackIndex, header.volume);
            }
        }
    };

    // Pan label callback
    header.panLabel->onValueChange = [this, trackIndex]() {
        if (trackIndex < static_cast<int>(trackHeaders.size())) {
            auto& header = *trackHeaders[trackIndex];
            header.pan = static_cast<float>(header.panLabel->getValue());

            if (onTrackPanChanged) {
                onTrackPanChanged(trackIndex, header.pan);
            }
        }
    };

    // Populate input options and output options
    populateMidiInputOptions(header.inputSelector.get());
    populateAudioOutputOptions(header.outputSelector.get());
}

void TrackHeadersPanel::setupTrackHeaderWithId(TrackHeader& header, int trackId) {
    // Bind volume/pan labels to their automation targets so mouseDown/mouseUp
    // automatically suppress baking for the duration of a user gesture (kills
    // fader fighting during playback) and so the label can self-paint the
    // "automated" purple highlight based on AutomationManager state.
    AutomationTarget volTarget;
    volTarget.kind = ControlTarget::Kind::TrackVolume;
    volTarget.devicePath = magda::ChainNodePath::trackLevel(trackId);
    header.volumeLabel->setAutomationTarget(volTarget);

    AutomationTarget panTarget;
    panTarget.kind = ControlTarget::Kind::TrackPan;
    panTarget.devicePath = magda::ChainNodePath::trackLevel(trackId);
    header.panLabel->setAutomationTarget(panTarget);

    // Right-click the volume / pan readouts to show (or create) their
    // automation lane, mirroring the send-label menu in the inspector.
    auto showAutomationLaneMenu = [](const AutomationTarget& target) {
        auto& autoMgr = AutomationManager::getInstance();
        const bool hasLane = autoMgr.getLaneForTarget(target) != magda::INVALID_AUTOMATION_LANE_ID;
        juce::PopupMenu menu;
        menu.addItem(1, hasLane ? "Show Automation Lane" : "Add Automation Lane");
        if (hasLane)
            menu.addItem(2, "Delete Automation Lane");
        menu.showMenuAsync(juce::PopupMenu::Options(), [target](int result) {
            auto& mgr = AutomationManager::getInstance();
            if (result == 1) {
                auto id = mgr.getOrCreateLane(target, AutomationLaneType::Absolute);
                mgr.setLaneVisible(id, true);
            } else if (result == 2) {
                auto id = mgr.getLaneForTarget(target);
                if (id != magda::INVALID_AUTOMATION_LANE_ID)
                    mgr.deleteLane(id);
            }
        });
    };
    header.volumeLabel->onRightClick = [showAutomationLaneMenu, volTarget]() {
        showAutomationLaneMenu(volTarget);
    };
    header.panLabel->onRightClick = [showAutomationLaneMenu, panTarget]() {
        showAutomationLaneMenu(panTarget);
    };

    // Name label callback - updates TrackManager
    header.nameLabel->onTextChange = [this, trackId]() {
        int index = getVisibleHeaderIndex(trackId);
        if (index >= 0) {
            auto& header = *trackHeaders[index];
            header.name = header.nameLabel->getText();
            UndoManager::getInstance().executeCommand(
                std::make_unique<SetTrackNameCommand>(trackId, header.name));
        }
    };

    // Multi-track helper: when the user edits a strip whose track is part of
    // a multi-selection, the same edit fans out to every selected track. Plain
    // edits on a non-selected (or singly-selected) track stay scoped to that
    // one track.
    auto getEditTargets = [](TrackId clickedId) -> std::vector<TrackId> {
        auto& sel = SelectionManager::getInstance();
        if (sel.isTrackSelected(clickedId) && sel.getSelectedTrackCount() > 1) {
            std::vector<TrackId> targets;
            for (auto tid : sel.getSelectedTracks())
                if (!TrackDecorations::getInstance().isLocked(tid))
                    targets.push_back(tid);
            return targets;
        }
        return {clickedId};
    };

    // Mute button callback - updates TrackManager
    header.muteButton->onClick = [this, trackId, getEditTargets]() {
        int index = getVisibleHeaderIndex(trackId);
        if (index >= 0) {
            auto& header = *trackHeaders[index];
            header.muted = header.muteButton->getToggleState();
            for (auto tid : getEditTargets(trackId))
                UndoManager::getInstance().executeCommand(
                    std::make_unique<SetTrackMuteCommand>(tid, header.muted));
        }
    };

    // Master uses the speaker toggle, which drives the master channel directly.
    header.masterMuteButton->onClick = [this, trackId]() {
        int index = getVisibleHeaderIndex(trackId);
        if (index >= 0) {
            auto& header = *trackHeaders[index];
            header.muted = header.masterMuteButton->getToggleState();
            UndoManager::getInstance().executeCommand(
                std::make_unique<SetMasterMuteCommand>(header.muted));
        }
    };

    // Chord-track audition control drives the track by id; it reads/writes the
    // flags itself (mute / solo / monitor) and groups them into one undo step.
    header.chordAuditionButton->getTrackId = [trackId]() { return trackId; };

    // Solo button callback - updates TrackManager
    header.soloButton->onClick = [this, trackId, getEditTargets]() {
        int index = getVisibleHeaderIndex(trackId);
        if (index >= 0) {
            auto& header = *trackHeaders[index];
            header.solo = header.soloButton->getToggleState();
            for (auto tid : getEditTargets(trackId))
                UndoManager::getInstance().executeCommand(
                    std::make_unique<SetTrackSoloCommand>(tid, header.solo));
        }
    };

    // Light up every other selected track's volume label the moment the user
    // presses this strip's slider, so the multi-track edit gesture is visible
    // immediately rather than only once a value actually changes.
    header.volumeLabel->onDragStart = [this, trackId]() {
        auto& sel = SelectionManager::getInstance();
        if (!sel.isTrackSelected(trackId) || sel.getSelectedTrackCount() <= 1)
            return;
        for (auto tid : sel.getSelectedTracks()) {
            if (tid == trackId)
                continue;
            int otherIdx = getVisibleHeaderIndex(tid);
            if (otherIdx >= 0)
                trackHeaders[otherIdx]->volumeLabel->setCoEditing(true);
        }
    };

    // Volume label callback - updates TrackManager. Multi-track: shift every
    // selected track by the same dB delta from its own pre-drag base, so the
    // relative balance between tracks is preserved.
    header.volumeLabel->onValueChange = [this, trackId]() {
        int index = getVisibleHeaderIndex(trackId);
        if (index < 0)
            return;
        auto& header = *trackHeaders[index];
        header.volume = dbToGain(static_cast<float>(header.volumeLabel->getValue()));

        auto& sel = SelectionManager::getInstance();
        const bool multi = sel.isTrackSelected(trackId) && sel.getSelectedTrackCount() > 1;

        if (multi) {
            if (multiTrackBaseVolumes_.empty()) {
                auto& tm = TrackManager::getInstance();
                for (auto tid : sel.getSelectedTracks())
                    if (auto* t = tm.getTrack(tid);
                        t != nullptr && !TrackDecorations::getInstance().isLocked(tid))
                        multiTrackBaseVolumes_[tid] = t->volume;
                multiTrackDragStartDb_ = header.volumeLabel->getValue();
            }
            // Light up the volume label on every other selected track so the
            // user can see which tracks are being moved together. Set on every
            // tick (idempotent thanks to setCoEditing's same-value guard) —
            // ensures the highlight survives any intervening state churn from
            // the cascade of trackPropertyChanged callbacks below.
            for (auto tid : sel.getSelectedTracks()) {
                if (tid == trackId)
                    continue;
                int otherIdx = getVisibleHeaderIndex(tid);
                if (otherIdx >= 0)
                    trackHeaders[otherIdx]->volumeLabel->setCoEditing(true);
            }
            const double delta = header.volumeLabel->getValue() - multiTrackDragStartDb_;
            for (auto& [tid, baseVol] : multiTrackBaseVolumes_) {
                float baseDb = (baseVol <= 0.0f) ? -60.0f : 20.0f * std::log10(baseVol);
                float newDb = juce::jlimit(-60.0f, 6.0f, static_cast<float>(baseDb + delta));
                float newGain = (newDb <= -60.0f) ? 0.0f : std::pow(10.0f, newDb / 20.0f);
                UndoManager::getInstance().executeCommand(
                    std::make_unique<SetTrackVolumeCommand>(tid, newGain));
            }
        } else {
            UndoManager::getInstance().executeCommand(
                std::make_unique<SetTrackVolumeCommand>(trackId, header.volume));
        }
    };
    header.volumeLabel->onDragEnd = [this](double) {
        for (auto& [tid, _] : multiTrackBaseVolumes_) {
            int idx = getVisibleHeaderIndex(tid);
            if (idx >= 0)
                trackHeaders[idx]->volumeLabel->setCoEditing(false);
        }
        multiTrackBaseVolumes_.clear();
    };

    // Same idea for pan — co-edit highlight engages on press, not on drag.
    header.panLabel->onDragStart = [this, trackId]() {
        auto& sel = SelectionManager::getInstance();
        if (!sel.isTrackSelected(trackId) || sel.getSelectedTrackCount() <= 1)
            return;
        for (auto tid : sel.getSelectedTracks()) {
            if (tid == trackId)
                continue;
            int otherIdx = getVisibleHeaderIndex(tid);
            if (otherIdx >= 0)
                trackHeaders[otherIdx]->panLabel->setCoEditing(true);
        }
    };

    // Pan label callback - updates TrackManager. Multi-track: shift every
    // selected track by the same delta from its own pre-drag base.
    header.panLabel->onValueChange = [this, trackId]() {
        int index = getVisibleHeaderIndex(trackId);
        if (index < 0)
            return;
        auto& header = *trackHeaders[index];
        header.pan = static_cast<float>(header.panLabel->getValue());

        auto& sel = SelectionManager::getInstance();
        const bool multi = sel.isTrackSelected(trackId) && sel.getSelectedTrackCount() > 1;

        if (multi) {
            if (multiTrackBasePans_.empty()) {
                auto& tm = TrackManager::getInstance();
                for (auto tid : sel.getSelectedTracks())
                    if (auto* t = tm.getTrack(tid);
                        t != nullptr && !TrackDecorations::getInstance().isLocked(tid))
                        multiTrackBasePans_[tid] = t->pan;
                multiTrackDragStartPan_ = header.panLabel->getValue();
            }
            for (auto tid : sel.getSelectedTracks()) {
                if (tid == trackId)
                    continue;
                int otherIdx = getVisibleHeaderIndex(tid);
                if (otherIdx >= 0)
                    trackHeaders[otherIdx]->panLabel->setCoEditing(true);
            }
            const double delta = header.panLabel->getValue() - multiTrackDragStartPan_;
            for (auto& [tid, basePan] : multiTrackBasePans_) {
                float newPan = juce::jlimit(-1.0f, 1.0f, static_cast<float>(basePan + delta));
                UndoManager::getInstance().executeCommand(
                    std::make_unique<SetTrackPanCommand>(tid, newPan));
            }
        } else {
            UndoManager::getInstance().executeCommand(
                std::make_unique<SetTrackPanCommand>(trackId, header.pan));
        }
    };
    header.panLabel->onDragEnd = [this](double) {
        for (auto& [tid, _] : multiTrackBasePans_) {
            int idx = getVisibleHeaderIndex(tid);
            if (idx >= 0)
                trackHeaders[idx]->panLabel->setCoEditing(false);
        }
        multiTrackBasePans_.clear();
    };

    // Record arm button callback - updates TrackManager
    header.recordButton->onClick = [this, trackId, getEditTargets]() {
        int index = getVisibleHeaderIndex(trackId);
        if (index >= 0) {
            bool armed = trackHeaders[index]->recordButton->getToggleState();
            for (auto tid : getEditTargets(trackId))
                TrackManager::getInstance().setTrackRecordArmed(tid, armed);
        }
    };

    // Monitor button callback - cycles Off → In → Auto → Off. In multi mode
    // every selected track is forced to the next mode of the clicked track,
    // so the group ends up homogeneous regardless of where each track started.
    // Monitor control drives the track by id; a change applies to the whole
    // multi-track edit set. It reads/writes the mode itself.
    header.monitorButton->getTrackId = [trackId]() { return trackId; };
    header.monitorButton->getTargets = [trackId, getEditTargets]() {
        return getEditTargets(trackId);
    };

    // Automation button - show automation lane menu. Alt/Option-click is a
    // shortcut to toggle global show/hide of ALL automation lanes (the menu's
    // own items stay per-track).
    header.automationButton->onClick = [this, trackId, &header]() {
        if (juce::ModifierKeys::getCurrentModifiers().isAltDown()) {
            auto& am = AutomationManager::getInstance();
            am.setGlobalLaneVisibility(!am.isGlobalLaneVisibilityEnabled());
            return;
        }
        showAutomationMenu(trackId, header.automationButton.get());
    };

    // Create send labels from actual track sends
    rebuildSendLabels(header, trackId);

    // Populate all routing selectors

    populateAudioInputOptions(header.audioInputSelector.get(), trackId);
    populateMidiInputOptions(header.inputSelector.get(), trackId);
    populateAudioOutputOptions(header.outputSelector.get(), trackId);
    populateMidiOutputOptions(header.midiOutputSelector.get(), trackId);

    // Set up routing callbacks (audio/MIDI input with mutual exclusion, outputs)
    setupRoutingCallbacks(header, trackId);
}

void TrackHeadersPanel::rebuildSendLabels(TrackHeader& header, TrackId trackId) {
    // Remove existing send labels from parent
    for (auto& label : header.sendLabels) {
        removeChildComponent(label.get());
    }
    header.sendLabels.clear();

    const auto* track = TrackManager::getInstance().getTrack(trackId);
    if (!track || track->type == TrackType::Aux)
        return;

    for (const auto& send : track->sends) {
        auto label = std::make_unique<DraggableValueLabel>(DraggableValueLabel::Format::Decibels);
        label->setRange(MIN_DB, MAX_DB, 0.0);
        float levelDb = gainToDb(send.level);
        label->setValue(levelDb, juce::dontSendNotification);

        int busIndex = send.busIndex;
        label->onValueChange = [trackId, busIndex, &header]() {
            // Find the label index by matching bus index
            const auto* track = TrackManager::getInstance().getTrack(trackId);
            if (!track)
                return;
            for (const auto& [label, send] : std::views::zip(header.sendLabels, track->sends)) {
                if (send.busIndex == busIndex) {
                    const float newLevel = dbToGain(static_cast<float>(label->getValue()));
                    UndoManager::getInstance().executeCommand(
                        std::make_unique<SetSendLevelCommand>(trackId, busIndex, newLevel));
                    break;
                }
            }
        };

        // Right-click to remove send
        label->onRightClick = [trackId, busIndex]() {
            juce::PopupMenu menu;
            menu.addItem(1, tr("tracks.remove_send_label"));
            menu.showMenuAsync(juce::PopupMenu::Options(), [trackId, busIndex](int result) {
                if (result == 1) {
                    UndoManager::getInstance().executeCommand(
                        std::make_unique<RemoveSendCommand>(trackId, busIndex));
                }
            });
        };

        label->setTooltip(tr("tracks.header_send.tooltip"));
        addChildComponent(*label);  // Hidden by default, layout will show if space allows
        header.sendLabels.push_back(std::move(label));
    }
    applyDecorations(header);
}

void TrackHeadersPanel::paintTrackHeader(juce::Graphics& g, const TrackHeader& header,
                                         juce::Rectangle<int> area, bool isSelected) {
    if (header.isSeparator) {
        if (isSelected) {
            g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_ICON_HOVER_BG));
            g.fillRect(area);
        }
        return;
    }

    // Calculate indent
    int indent = headerIndent(header);
    SideColumn outer(!headersOnRight_);  // outer edge: right normally, left when swapped
    // The I/O column sits on the lane side, the same edge updateTrackHeaderLayout carves.
    if (showIORouting_)
        paintIOColumn(g, SideColumn(headersOnRight_).removeFrom(area, IO_COLUMN_WIDTH), isSelected);

    // Track colour shows as a spine on the outer edge, or (full bar) as the head's fill.
    const bool fullBar = Config::getInstance().getTrackColourStyle() == "full";
    const bool coloured = !header.isMaster && header.trackColour != juce::Colour(0xFF444444);
    const auto swatch =
        deriveShadedTrackSwatch(header.trackColour, shadeOf(trackShades_, header.trackId));

    auto bgArea = outer.trimmed(area, indent);
    const auto bodyColour = isSelected ? ActiveTheme::getColour(ActiveTheme::DEVICE_ICON_HOVER_BG)
                            : header.isGroup
                                ? ActiveTheme::getColour(ActiveTheme::SURFACE).brighter(0.05f)
                                : ActiveTheme::getColour(ActiveTheme::TRACK_BACKGROUND);
    g.setColour(bodyColour);
    g.fillRect(bgArea);
    g.setColour(ActiveTheme::getColour(ActiveTheme::BORDER));
    g.drawRect(bgArea, 1);

    // A compact track is its name row alone, centred, so its band fills it (#3428).
    const bool compact = area.getHeight() < COMPACT_TRACK_HEIGHT;
    const int nameBandHeight = compact ? bgArea.getHeight() : TH_NAME_STRIP_H;
    if (!header.isMaster) {
        const auto nameBandArea = bgArea.withHeight(nameBandHeight);
        if (fullBar && coloured) {
            g.setGradientFill(deriveTrackHeadGradient(
                header.trackColour, shadeOf(trackShades_, header.trackId), nameBandArea.toFloat()));
            g.fillRect(nameBandArea);
            // Selection's light rim and underline draw over the children (paintOverChildren).
        } else if (isSelected) {
            // Spine: selection lifts the whole track, the head a step above the body.
            g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_LINE2));
            g.fillRect(nameBandArea);
        }

        if (!fullBar && coloured) {
            g.setColour(swatch);
            g.fillRect(headersOnRight_ ? bgArea.getRight() - kSpineW : bgArea.getX(), bgArea.getY(),
                       kSpineW, bgArea.getHeight());
        }
    }

    // Frozen overlay — dim the track header
    if (header.frozen) {
        g.setColour(juce::Colours::black.withAlpha(0.3f));
        g.fillRect(bgArea);
        // Cyan strip on outer edge to indicate frozen state
        g.setColour(juce::Colour(0xFF66CCDD).withAlpha(0.8f));
        int stripX = headersOnRight_ ? bgArea.getRight() - 3 : bgArea.getX();
        g.fillRect(stripX, bgArea.getY(), 3, bgArea.getHeight());
    }

    // Chain power off — dim the header like the mixer strip (visual cue that
    // the track's insert chain is gated; mute/solo/fader stay live).
    if (!header.isMaster && !TrackManager::getInstance().isChainEnabled(header.trackId)) {
        g.setColour(juce::Colours::black.withAlpha(0.35f));
        g.fillRect(bgArea);
    }
}

void TrackHeadersPanel::paintGroupStrips(juce::Graphics& g, int trackIndex) {
    const auto& header = *trackHeaders[static_cast<size_t>(trackIndex)];
    const auto& trackManager = TrackManager::getInstance();
    const auto* track = trackManager.getTrack(header.trackId);
    if (track == nullptr)
        return;

    const int rowTop = getTrackYPosition(trackIndex);
    const int rowEnd = rowTop + getTrackTotalHeight(trackIndex);
    const auto fillStrip = [&](const TrackInfo& group, int level, int top) {
        const int x =
            headersOnRight_ ? getWidth() - (level + 1) * INDENT_WIDTH : level * INDENT_WIDTH;

        // One gradient from the group's row to the end of its last track, whichever row this is.
        const int groupRow = getVisibleHeaderIndex(group.id);
        const int lastRow = lastRowOfGroup(groupRow);
        const float startY = static_cast<float>(getTrackYPosition(groupRow));
        const float endY =
            static_cast<float>(getTrackYPosition(lastRow) + getTrackTotalHeight(lastRow));

        if (group.colour != juce::Colour(0xFF444444))
            g.setGradientFill(groupWrapperGradient(
                deriveShadedTrackSwatch(group.colour, shadeOf(trackShades_, group.id)),
                {static_cast<float>(x), startY}, {static_cast<float>(x), endY}));
        else
            g.setColour(ActiveTheme::getColour(ActiveTheme::BORDER).withAlpha(0.5f));
        g.fillRect(x, top, INDENT_WIDTH, rowEnd - top);
    };

    // A group's strip starts beside its own row.
    if (header.isGroupTrack)
        fillStrip(*track, header.depth, rowTop);
    if (trackIndex == 0)
        return;

    // Its children's reach back to the end of the row above, across its resize handle, so
    // the rows meet and the strip is one piece down the group.
    const int top = getTrackHeaderArea(trackIndex - 1).getBottom();
    for (int level = header.depth - 1; level >= 0 && track->hasParent(); --level) {
        const auto* parent = trackManager.getTrack(track->parentId);
        if (parent == nullptr)
            return;
        fillStrip(*parent, level, top);
        track = parent;
    }
}

void TrackHeadersPanel::paintResizeHandle(juce::Graphics& g, juce::Rectangle<int> area) {
    g.setColour(ActiveTheme::getColour(ActiveTheme::BORDER));
    g.fillRect(area);
}

juce::Rectangle<int> TrackHeadersPanel::getTrackHeaderArea(int trackIndex) const {
    if (trackIndex < 0 || trackIndex >= static_cast<int>(trackHeaders.size())) {
        return {};
    }

    int yPosition = getTrackYPosition(trackIndex);
    int height = static_cast<int>(trackHeaders[trackIndex]->height * verticalZoom);

    return {0, yPosition, getWidth(), height - RESIZE_HANDLE_HEIGHT};
}

juce::Rectangle<int> TrackHeadersPanel::getResizeHandleArea(int trackIndex) const {
    if (trackIndex < 0 || trackIndex >= static_cast<int>(trackHeaders.size())) {
        return {};
    }

    const int rowBottom = getTrackYPosition(trackIndex) + getTrackRowHeight(trackIndex);
    return {0, rowBottom - RESIZE_HANDLE_HEIGHT, getWidth(), RESIZE_HANDLE_HEIGHT};
}

bool TrackHeadersPanel::isResizeHandleArea(const juce::Point<int>& point, int& trackIndex) const {
    const auto handleContainsPoint = [this, point](int i) {
        return getResizeHandleArea(i).contains(point);
    };
    const auto indices = std::views::iota(0, static_cast<int>(trackHeaders.size()));
    const auto match = std::ranges::find_if(indices, handleContainsPoint);
    if (match == indices.end())
        return false;
    trackIndex = *match;
    return true;
}

void TrackHeadersPanel::layoutMeterColumn(TrackHeader& header, juce::Rectangle<int>& workArea,
                                          const SideColumn& outer) {
    if (header.isMaster) {
        header.midiIndicator->setVisible(false);
        return;
    }

    const int meterWidth = 20;
    const int meterPadding = 2;

    // Only the level meter lives in this right-hand strip now; the MIDI indicator
    // moved up to the header bar (see name-row layout), so the controls can reach
    // right up to the meter instead of leaving a dead MIDI column. The passed
    // area is the full, un-inset header, so the meter sits flush against the
    // header's outer edge and spans its full height (no floating island on the
    // selected fill).
    auto meterArea = outer.removeFrom(workArea, meterWidth);
    outer.removeSpacing(workArea, meterPadding);

    // Audio meter spans full track height.
    // Leave the header's one-pixel bottom border exposed so it joins the
    // resize handle with the same apparent thickness as the control area.
    meterArea.removeFromBottom(1);
    if (auto* meter = dynamic_cast<LevelMeter*>(header.meterComponent.get())) {
        meter->setOrientation(LevelMeter::Orientation::Vertical);
        meter->setVerticalZeroDbY(static_cast<float>(header.nameRowBottomY - meterArea.getY()));
    }
    header.meterComponent->setBounds(meterArea);
    header.meterComponent->setVisible(header.policy.meter);
}

namespace {
constexpr int IO_PAD_X = 10;
constexpr int IO_SELECT_H = 24;
constexpr int IO_CAPTION_H = 12;
constexpr int IO_ICON_SLOT = 18;
constexpr int IO_SELECT_GAP = 6;

// The Audio and MIDI select columns of an I/O row, left of the direction icon.
struct IOColumns {
    juce::Rectangle<int> audio, midi, icon;
};

IOColumns splitIORow(juce::Rectangle<int> row, bool hasAudio, bool hasMidi) {
    IOColumns c;
    c.icon = row.removeFromRight(IO_ICON_SLOT);
    row.removeFromRight(4);
    if (hasAudio && hasMidi) {
        c.audio = row.removeFromLeft((row.getWidth() - IO_SELECT_GAP) / 2);
        row.removeFromLeft(IO_SELECT_GAP);
        c.midi = row;
    } else {
        (hasAudio ? c.audio : c.midi) = row;
    }
    return c;
}

void placeIOSelect(juce::Component* select, juce::Rectangle<int> bounds) {
    if (select == nullptr || bounds.isEmpty())
        return;
    select->setBounds(bounds);
    select->setVisible(true);
}
}  // namespace

void TrackHeadersPanel::layoutIOColumn(TrackHeader& header, juce::Rectangle<int> ioArea) {
    const auto& p = header.policy;
    const bool wantIn = !header.isMaster && p.anyInput();
    const bool wantOut = !header.isMaster && p.anyOutput();
    const int rows = (wantIn ? 1 : 0) + (wantOut ? 1 : 0);
    if (rows == 0)
        return;
    const bool hasAudio = (wantIn && p.audioIn) || (wantOut && p.audioOut);
    const bool hasMidi = (wantIn && p.midiIn) || (wantOut && p.midiOut);

    // Rows centre in the column, shrinking from 24px when a short track has less room.
    auto content = ioArea.reduced(IO_PAD_X, 0);
    content.removeFromLeft(1);    // the column's left border
    content.removeFromBottom(1);  // and its bottom border
    const int rowGap = 6;
    const int selectH =
        juce::jlimit(16, IO_SELECT_H, (content.getHeight() - 8 - (rows - 1) * rowGap) / rows);
    content = content.withSizeKeepingCentre(
        content.getWidth(), juce::jmin(content.getHeight(), rows * selectH + (rows - 1) * rowGap));

    const auto placeRow = [&](juce::Component* icon, juce::Component* audio,
                              juce::Component* midi) {
        if (content.getHeight() < selectH)
            return;
        const auto columns = splitIORow(content.removeFromTop(selectH), hasAudio, hasMidi);
        content.removeFromTop(rowGap);
        icon->setBounds(columns.icon.withSizeKeepingCentre(15, 15));
        icon->setVisible(true);
        placeIOSelect(audio, columns.audio);
        placeIOSelect(midi, columns.midi);
    };
    if (wantIn)
        placeRow(header.inputIcon.get(), p.audioIn ? header.audioInputSelector.get() : nullptr,
                 p.midiIn ? header.inputSelector.get() : nullptr);
    if (wantOut)
        placeRow(header.outputIcon.get(), p.audioOut ? header.outputSelector.get() : nullptr,
                 p.midiOut ? header.midiOutputSelector.get() : nullptr);
}

void TrackHeadersPanel::paintIOColumn(juce::Graphics& g, juce::Rectangle<int> ioArea,
                                      bool isSelected) const {
    const auto base = ActiveTheme::getColour(ActiveTheme::TRACK_BACKGROUND);
    g.setColour(isSelected ? base.interpolatedWith(
                                 ActiveTheme::getColour(ActiveTheme::DEVICE_ICON_HOVER_BG), 0.3f)
                           : base);
    g.fillRect(ioArea);
    g.setColour(ActiveTheme::getColour(ActiveTheme::BORDER));
    g.fillRect(headersOnRight_ ? ioArea.getRight() - 1 : ioArea.getX(), ioArea.getY(), 1,
               ioArea.getHeight());
    g.drawHorizontalLine(ioArea.getBottom() - 1, static_cast<float>(ioArea.getX()),
                         static_cast<float>(ioArea.getRight()));
}

void TrackHeadersPanel::paintIOLabels(juce::Graphics& g, juce::Rectangle<int> ioColumnStrip,
                                      juce::Rectangle<int> occupied) {
    auto content = ioColumnStrip.reduced(IO_PAD_X, 0).withTrimmedLeft(1);
    const auto columns =
        splitIORow(content.withSizeKeepingCentre(content.getWidth(), IO_CAPTION_H), true, true);
    if (!columns.audio.intersects(occupied.expanded(4, 0)))
        track_controls::paintIOColumnLabel(g, columns.audio, false);
    if (!columns.midi.intersects(occupied.expanded(4, 0)))
        track_controls::paintIOColumnLabel(g, columns.midi, true);
}

namespace {

// Header-tuned metrics for the shared track_controls layout.
track_controls::Metrics headerControlMetrics() {
    track_controls::Metrics m;
    m.rowH = 18;
    m.buttonW = TH_BTN_MAX;
    m.buttonH = 18;
    m.cellW = TH_PAN_W;
    // Gaps between the fixed-size control cells/rows scale with UI density; the
    // cell/button widths above stay put so the controls keep their hit targets.
    m.gap = densityScaled(4);
    m.rowGap = densityScaled(5);
    m.iconW = TH_ICON_SIZE;
    m.ddGap = densityScaled(TH_DD_GAP);
    return m;
}

}  // namespace

void TrackHeadersPanel::hideControlAreaComponents(TrackHeader& header) {
    header.muteButton->setVisible(false);
    header.masterMuteButton->setVisible(false);
    header.chordAuditionButton->setVisible(false);
    header.soloButton->setVisible(false);
    header.recordButton->setVisible(false);
    header.monitorButton->setVisible(false);
    header.automationButton->setVisible(false);
    header.volumeLabel->setVisible(false);
    header.panLabel->setVisible(false);
    header.masterPeakLabel->setVisible(false);
    header.audioInputSelector->setVisible(false);
    header.inputSelector->setVisible(false);
    header.outputSelector->setVisible(false);
    header.midiOutputSelector->setVisible(false);
    header.audioColumnLabel->setVisible(false);
    header.midiColumnLabel->setVisible(false);
    header.inputIcon->setVisible(false);
    header.outputIcon->setVisible(false);
    for (auto& sendLabel : header.sendLabels)
        sendLabel->setVisible(false);
}

track_controls::MixControls TrackHeadersPanel::mixControlsFor(TrackHeader& header) {
    const auto& p = header.policy;
    track_controls::MixControls c;
    if (p.gain)
        c.gain = header.volumeLabel.get();
    if (p.pan)
        c.pan = header.panLabel.get();
    if (p.mute && p.muteStyle == TrackControlsPolicy::MuteStyle::Standard)
        c.buttons.push_back(header.muteButton.get());
    if (p.solo)
        c.buttons.push_back(header.soloButton.get());
    if (p.record)
        c.buttons.push_back(header.recordButton.get());
    if (p.monitor)
        c.buttons.push_back(header.monitorButton.get());
    // The chord track's audition control folds in its monitor, so it sits where the monitor does.
    if (p.muteStyle == TrackControlsPolicy::MuteStyle::ChordAudition)
        c.buttons.push_back(header.chordAuditionButton.get());
    if (p.automation)
        c.trailing = header.automationButton.get();
    return c;
}

// Master track: volume row, horizontal peak meter row, compact peak readout row.
void TrackHeadersPanel::layoutMasterControlArea(TrackHeader& header, juce::Rectangle<int>& tcpArea,
                                                const SideColumn& inner) {
    const int areaWidth = tcpArea.getWidth();
    const int rowWidth = std::min(areaWidth, areaWidth >= 260 ? areaWidth : 120);
    const int iconSize = 20;
    const int colGap = 8;
    const int volumeH = 20;
    const int meterH = 20;
    const int readoutH = 12;
    const int rowGap = 4;
    const int readoutGap = 1;
    const int neededH = volumeH + rowGap + meterH + readoutGap + readoutH;

    auto grid = tcpArea.removeFromTop(std::min(neededH, tcpArea.getHeight()));
    auto content = inner.removeFrom(grid, rowWidth);
    const int leftW = std::max(1, content.getWidth() - iconSize - colGap);
    const int leftX = content.getX();
    const int iconX = content.getRight() - iconSize;
    int y = content.getY();

    header.volumeLabel->setBounds(leftX, y, leftW, volumeH);
    header.volumeLabel->setVisible(true);
    header.masterMuteButton->setBounds(iconX, y, iconSize, iconSize);
    header.masterMuteButton->setVisible(true);

    y += volumeH + rowGap;
    if (auto* meter = dynamic_cast<LevelMeter*>(header.meterComponent.get()))
        meter->setOrientation(LevelMeter::Orientation::Horizontal);
    header.meterComponent->setBounds(leftX, y, leftW, meterH);
    header.meterComponent->setVisible(true);
    header.sessionModeButton->setBounds(iconX, y + (meterH - iconSize) / 2, iconSize, iconSize);
    header.sessionModeButton->setVisible(true);

    y += meterH + readoutGap;
    header.masterPeakLabel->setBounds(leftX + 6, y, std::max(1, leftW - 6), readoutH);
    header.masterPeakLabel->setVisible(true);
}

void TrackHeadersPanel::layoutControlArea(TrackHeader& header, juce::Rectangle<int>& tcpArea,
                                          const SideColumn& inner, int trackHeight) {
    juce::ignoreUnused(trackHeight);

    // Start from a clean slate; the rows below only show what fits.
    hideControlAreaComponents(header);

    if (header.isMaster) {
        header.nameLabel->setVisible(false);
        header.roleIcon->setVisible(false);
        header.collapseButton->setVisible(false);
        layoutMasterControlArea(header, tcpArea, inner);
        return;
    }

    const auto& p = header.policy;
    const auto m = headerControlMetrics();
    const auto mix = mixControlsFor(header);

    if (p.muteStyle == TrackControlsPolicy::MuteStyle::ChordAudition)
        header.chordAuditionButton->refresh();

    // Rows are inset by the shared paddings; content is left-aligned in the
    // header column regardless of which side the headers sit on.
    auto paddedRow = [&inner](juce::Rectangle<int> row) {
        auto r = inner.removeFrom(row, row.getWidth());
        r.removeFromLeft(TH_PAD);
        r.removeFromRight(TH_PAD_R);
        return r;
    };

    // Gain row — always shown, pinned to the top. The remaining rows appear
    // only while the control area still has room for them, in priority order
    // (buttons, then output/input routing, then sends). No height tiers: a
    // row shows iff it fits.
    track_controls::layoutGainRow(paddedRow(tcpArea.removeFromTop(m.rowH)), mix, m);

    const bool wantButtons = !mix.buttons.empty() || mix.trailing != nullptr;
    const bool wantSends = p.sends && !header.sendLabels.empty();

    int remaining = tcpArea.getHeight();
    auto reserveRow = [&remaining, &m](bool want) {
        if (!want || remaining < m.rowGap + m.rowH)
            return false;
        remaining -= m.rowGap + m.rowH;
        return true;
    };
    const bool showButtons = reserveRow(wantButtons);
    const bool showSends = reserveRow(wantSends);

    // Sends past the fourth go on a second row. A single row fits five at the
    // narrowest header and silently dropped the rest, which is what made a
    // track with eight sends show five (#2425). The second row is reserved
    // like any other: it shows iff it fits.
    const auto sendCount = static_cast<int>(header.sendLabels.size());
    const bool showSecondSendRow = showSends && sendCount > kSendsPerRow && reserveRow(true);

    if (showButtons) {
        tcpArea.removeFromTop(m.rowGap);
        track_controls::layoutButtonRow(paddedRow(tcpArea.removeFromTop(m.rowH)), mix, m);
    }

    if (showSends) {
        constexpr int sendLabelWidth = 28;
        const auto perRow = showSecondSendRow ? kSendsPerRow : sendCount;

        auto placeRow = [&](int from, int to) {
            tcpArea.removeFromTop(m.rowGap);
            auto sendRow = paddedRow(tcpArea.removeFromTop(m.rowH));
            for (auto index = from; index < to; ++index) {
                if (sendRow.getWidth() < sendLabelWidth)
                    return;

                header.sendLabels[static_cast<std::size_t>(index)]->setBounds(
                    sendRow.removeFromLeft(sendLabelWidth));
                header.sendLabels[static_cast<std::size_t>(index)]->setVisible(true);
                sendRow.removeFromLeft(2);
            }
        };

        placeRow(0, std::min(perRow, sendCount));
        if (showSecondSendRow)
            placeRow(perRow, std::min(2 * perRow, sendCount));
    }

    // An External Instrument insert owns the track's MIDI send + audio return,
    // so the track-level audio-in and MIDI-out go read-only and mirror the
    // device's selection (editable only on the device). MIDI-in and audio-out
    // stay fully interactive.
    auto extRouting = TrackManager::getInstance().getExternalInstrumentRouting(header.trackId);
    header.extRoutingPresent = extRouting.present;
    header.extRoutingMidiOut = extRouting.midiOut;
    header.extRoutingAudioReturn = extRouting.audioReturn;
    header.audioInputSelector->setReadOnly(extRouting.present, extRouting.audioReturn);
    header.midiOutputSelector->setReadOnly(extRouting.present, extRouting.midiOut);
}

bool TrackHeadersPanel::refreshRoleHover() {
    bool moved = false;
    bool over = false;
    for (auto& header : trackHeaders) {
        const bool overName =
            !header->isChordTrack && !header->isSeparator &&
            (header->nameLabel->isMouseOver(true) || header->roleIcon->isMouseOver(true));
        over = over || overName;
        const bool hovered = header->roleIcon->pointerRestsAtSlot(overName, kRoleIconSize);
        if (hovered == header->roleHovered)
            continue;
        header->roleHovered = hovered;
        header->roleIcon->setShowsEmptySlot(hovered);
        moved = true;
    }
    if (moved)
        updateTrackHeaderLayout();
    return over;
}

void TrackHeadersPanel::updateTrackHeaderLayout() {
    headersOnRight_ = Config::getInstance().getScrollbarOnLeft();
    const bool fullBar = Config::getInstance().getTrackColourStyle() == "full";
    SideColumn outer(headersOnRight_);  // meters: right normally, left when swapped
    SideColumn inner(true);             // controls stay left-aligned in the header column

    for (size_t i = 0; i < trackHeaders.size(); ++i) {
        auto& header = *trackHeaders[i];
        auto headerArea = getTrackHeaderArea(static_cast<int>(i));

        if (!headerArea.isEmpty()) {
            if (header.isSeparator) {
                // Not the whole row: the rest of it has to take a drag, and an
                // unnamed one still needs somewhere to double-click.
                const int nameWidth =
                    juce::GlyphArrangement::getStringWidthInt(header.nameLabel->getFont(),
                                                              header.nameLabel->getText()) +
                    12;
                header.nameLabel->setBounds(headerArea.getX() + 4, headerArea.getY(),
                                            juce::jmax(60, nameWidth), headerArea.getHeight());
                continue;
            }

            const int trackHeight = headerArea.getHeight();
            // A compact track is its name row alone.
            const bool compact = trackHeight < COMPACT_TRACK_HEIGHT && !header.isMaster;

            // Compact name strip on top, controls fill the rest.
            const int nameRowHeight = TH_NAME_STRIP_H;
            header.nameRowBottomY = headerArea.getY() + (compact ? 0 : nameRowHeight);

            // Carve the meter from the un-inset header so it sits flush with
            // the outer edge and spans the full height; the remaining
            // controls keep the usual inset.
            auto fullArea = headerArea;
            const auto ioArea = showIORouting_ ? outer.removeFrom(fullArea, IO_COLUMN_WIDTH)
                                               : juce::Rectangle<int>();
            const auto decorations = TrackDecorations::getInstance().on(header.trackId);
            outer.removeFrom(fullArea, track_decoration::edgesWidth(decorations));
            layoutMeterColumn(header, fullArea, outer);
            auto workArea = fullArea.reduced(4);

            // Apply indentation on nesting side based on depth
            int indent = headerIndent(header);
            auto tcpArea = inner.trimmed(workArea, indent);

            // Name label in the top (coloured) area
            auto topArea = compact ? tcpArea : tcpArea.removeFromTop(nameRowHeight - 4);
            {
                const int nameRowH = 18;
                auto nameRow = compact ? topArea.withSizeKeepingCentre(topArea.getWidth(), nameRowH)
                                       : topArea.removeFromTop(nameRowH);
                // Header bar (right side): MIDI activity dot, with the back-to-
                // arrangement button just to its left. The session button is always
                // positioned but only paints when the track is in session mode.
                {
                    // Center the dot over the right-aligned TH_PAN_W column used by
                    // the rows below (pan/"C", automation, I/O) so it lines up with
                    // the button directly beneath it, not the panel's right edge.
                    nameRow.removeFromRight(TH_PAD_R);
                    auto midiDotArea = nameRow.removeFromRight(TH_PAN_W);
                    header.midiIndicator->setBounds(midiDotArea.withSizeKeepingCentre(10, 10));
                    header.midiIndicator->setVisible(header.inputSelector &&
                                                     header.inputSelector->isEnabled());
                    header.midiIndicator->toFront(false);

                    const int backSize = 14;
                    auto backArea = nameRow.removeFromRight(backSize + 2);
                    header.sessionModeButton->setBounds(
                        backArea.withSizeKeepingCentre(backSize, backSize));
                    // The chord track never plays session clips, so it gets no
                    // back-to-arrangement button.
                    header.sessionModeButton->setVisible(!header.isChordTrack);
                    header.sessionModeButton->toFront(false);
                }
                const int badges = track_decoration::badgesWidth(
                    decorations, TrackDecorations::getInstance().isLocked(header.trackId));
                header.badgeArea = badges > 0
                                       ? nameRow.removeFromRight(badges + 2).withTrimmedRight(2)
                                       : juce::Rectangle<int>();
                if (header.isGroup) {
                    // Clear the colour spine on the outer edge before the chevron
                    // so it doesn't collide with it.
                    nameRow.removeFromLeft(10);
                    auto btnArea = nameRow.removeFromLeft(COLLAPSE_BUTTON_SIZE);
                    int btnY = btnArea.getCentreY() - COLLAPSE_BUTTON_SIZE / 2;
                    header.collapseButton->setBounds(btnArea.getX(), btnY, COLLAPSE_BUTTON_SIZE,
                                                     COLLAPSE_BUTTON_SIZE);
                    nameRow.removeFromLeft(2);
                    header.collapseButton->setVisible(true);
                } else {
                    header.collapseButton->setVisible(false);
                }
                // Clear the colour spine on the outer edge (drawn in paintTrackHeader).
                const bool spineLeft = !header.isGroup && !headersOnRight_ && !fullBar &&
                                       header.trackColour != juce::Colour(0xFF444444);
                const int edge = header.isGroup ? 0 : spineLeft ? kSpineW + 2 : 3;
                nameRow.removeFromLeft(edge);
                // No role: the name keeps its indent until a hover shows the empty slot.
                const bool roleSlot = !header.isChordTrack;
                const bool roleShows =
                    roleSlot && (header.roleIcon->hasRole() || header.roleHovered);
                auto slot = nameRow.removeFromLeft(
                    roleShows ? kRoleIconSize
                              : juce::jmax(2, kNameIndent - (header.isGroup ? 3 : edge)));
                // Shown, it fills the row: a gap above or below it would be over neither.
                if (roleSlot)
                    header.roleIcon->setBounds(slot.withSizeKeepingCentre(
                        slot.getWidth(), roleShows ? slot.getHeight() : kRoleIconSize));
                header.roleIcon->setVisible(roleSlot);
                // The label covers the gap after the icon, so a still pointer stays over one of
                // them.
                header.nameLabel->setBorderSize({1, roleShows ? 8 : 5, 1, 5});
                auto nameArea = nameRow.withTrimmedRight(nameRow.getWidth() / 4);
                header.nameLabel->setBounds(nameArea);
                header.nameLabel->setVisible(true);
                header.nameLabel->setJustificationType(juce::Justification::centredLeft);
            }

            // Controls in the bottom area (below 0dB line)
            if (compact) {
                hideControlAreaComponents(header);
            } else {
                tcpArea.removeFromTop(6);
                layoutControlArea(header, tcpArea, inner, trackHeight);
            }
            // After the control area, which starts by hiding every selector.
            if (showIORouting_)
                layoutIOColumn(header, ioArea);
        }
    }

    layoutAccessories();
    // Position per-lane header buttons after track-row layout so their Y
    // positions line up with the painted lane header strips.
    positionLaneHeaderButtons();
}

AutomationLaneId TrackHeadersPanel::findLaneResizeHandleAt(juce::Point<int> pos) const {
    auto& manager = AutomationManager::getInstance();
    for (int trackIndex = 0; trackIndex < static_cast<int>(visibleTrackIds_.size()); ++trackIndex) {
        TrackId trackId = visibleTrackIds_[trackIndex];
        auto it = visibleAutomationLanes_.find(trackId);
        if (it == visibleAutomationLanes_.end())
            continue;

        int y = getTrackYPosition(trackIndex) + getTrackRowHeight(trackIndex);
        for (auto laneId : it->second) {
            const auto* lane = manager.getLane(laneId);
            if (!lane || !lane->visible)
                continue;
            // Only expanded lanes carry a resize handle — collapsed lanes
            // are just a thin header strip and shouldn't be resizable.
            int laneHeight = lane->expanded ? (AutomationLaneComponent::HEADER_HEIGHT +
                                               static_cast<int>(lane->height * verticalZoom) +
                                               AutomationLaneComponent::RESIZE_HANDLE_HEIGHT)
                                            : AutomationLaneComponent::HEADER_HEIGHT;
            if (lane->expanded) {
                int handleTop = y + laneHeight - AutomationLaneComponent::RESIZE_HANDLE_HEIGHT;
                int handleBottom = y + laneHeight;
                if (pos.y >= handleTop && pos.y < handleBottom)
                    return laneId;
            }
            y += laneHeight;
        }
    }
    return INVALID_AUTOMATION_LANE_ID;
}

juce::String TrackHeadersPanel::getTooltip() {
    const auto at = getMouseXYRelative();
    if (findLaneResizeHandleAt(at) != INVALID_AUTOMATION_LANE_ID)
        return tr("tracks.lane_height.tooltip");
    int index = 0;
    if (isResizeHandleArea(at, index))
        return tr("tracks.height.tooltip");
    for (int i = 0; i < static_cast<int>(trackHeaders.size()); ++i)
        if (getTrackHeaderArea(i).contains(at))
            return tr("tracks.header.tooltip");
    return tr("tracks.empty.tooltip");
}

void TrackHeadersPanel::mouseDown(const juce::MouseEvent& event) {
    // addMouseListener(this, true) makes clicks that land directly on the
    // panel arrive twice: once via the normal virtual and once via the
    // self-listener. Toggle selection is self-inverting, so the duplicate
    // delivery used to undo it instantly. Drop the second delivery of the
    // same physical event (identical event time).
    if (event.eventTime == lastMouseDownEventTime_ || isFromAccessory(event))
        return;
    lastMouseDownEventTime_ = event.eventTime;

    // Convert to panel coordinates (handles clicks forwarded from children)
    auto localEvent = event.getEventRelativeTo(this);
    auto pos = localEvent.getPosition();

    // Automation lane resize handle takes priority over track resize / selection
    if (auto laneId = findLaneResizeHandleAt(pos); laneId != INVALID_AUTOMATION_LANE_ID) {
        const auto* lane = AutomationManager::getInstance().getLane(laneId);
        if (lane) {
            isResizingLane_ = true;
            resizingLaneId_ = laneId;
            laneResizeStartY_ = localEvent.y;
            laneResizeStartHeight_ = lane->height;
            setMouseCursor(juce::MouseCursor::UpDownResizeCursor);
            return;
        }
    }

    // Handle vertical track height resizing and track selection
    int trackIndex = 0;
    if (isResizeHandleArea(pos, trackIndex)) {
        // Start resizing
        isResizing = true;
        resizingTrackIndex = trackIndex;
        resizeStartY = localEvent.y;
        resizeStartHeight = trackHeaders[trackIndex]->height;
        resizeAllTracks_ = localEvent.mods.isAltDown();
        setMouseCursor(juce::MouseCursor::UpDownResizeCursor);
    } else {
        // Find which track was clicked
        bool hitTrack = false;
        for (int i = 0; i < static_cast<int>(trackHeaders.size()); ++i) {
            if (getTrackHeaderArea(i).contains(pos)) {
                hitTrack = true;
                TrackId trackId = trackHeaders[i]->trackId;

                // Clicks bubbled up from child components (mute / solo /
                // automation button, name label, selectors, etc.) skip the
                // PLAIN selection branch — those controls have their own
                // purpose and shouldn't drag focus onto a track the user
                // wasn't intentionally selecting. Without this, e.g., clicking
                // the automation button on track B switches the chain panel
                // to track B and tears down any device editor open on track A.
                //
                // Cmd/Shift+click is the explicit multi-select gesture, so it
                // is allowed through even when it bubbles up from a child —
                // otherwise the user can almost never trigger it (most of the
                // visible header area is covered by interactive children). The
                // child's own onClick still fires (e.g. cmd-clicking the mute
                // button still toggles mute); accepted trade-off.
                const bool fromNameLabel =
                    event.originalComponent == trackHeaders[i]->nameLabel.get();
                const bool fromChild = event.originalComponent != this && !fromNameLabel;

                // Right-click is an action target, not a selection gesture. If
                // the clicked track is already part of a multi-selection, keep
                // that selection intact so context-menu actions can operate on
                // the full selected track set.
                if (event.mods.isPopupMenu()) {
                    if (!fromChild)
                        showContextMenu(i, pos);
                    break;
                }

                if (magda::isToggleSelectClick(event.mods)) {
                    // Cmd+click: toggle track in multi-selection
                    SelectionManager::getInstance().toggleTrackSelection(trackId);
                    grabKeyboardFocus();
                } else if (magda::isRangeSelectClick(event.mods)) {
                    // Shift+click: range select from anchor to clicked track
                    auto anchorTrack = SelectionManager::getInstance().getAnchorTrack();
                    int anchorIndex = -1;
                    for (size_t j = 0; j < visibleTrackIds_.size(); ++j) {
                        if (visibleTrackIds_[j] == anchorTrack) {
                            anchorIndex = static_cast<int>(j);
                            break;
                        }
                    }
                    if (anchorIndex >= 0) {
                        int lo = std::min(anchorIndex, i);
                        int hi = std::max(anchorIndex, i);
                        std::unordered_set<TrackId> rangeIds;
                        for (int k = lo; k <= hi; ++k) {
                            rangeIds.insert(trackHeaders[k]->trackId);
                        }
                        SelectionManager::getInstance().selectTracks(rangeIds);
                    } else {
                        selectTrack(i);
                    }
                    grabKeyboardFocus();
                } else if (!fromChild) {
                    // Plain click on a track that's already in multi-selection:
                    // defer single-selection to mouseUp so drag can keep multi-selection
                    if (selectedTrackIndices_.size() > 1 && selectedTrackIndices_.count(i) > 0) {
                        deferredSingleSelectIndex_ = i;
                    } else {
                        // Plain click: single selection
                        selectTrack(i);
                    }
                }

                if (event.originalComponent == this && !event.mods.isCommandDown() &&
                    !event.mods.isShiftDown()) {
                    // Record potential drag start (plain clicks or clicks on multi-selected track)
                    draggedTrackIndex_ = i;
                    dragStartX_ = localEvent.x;
                    dragStartY_ = localEvent.y;
                }
                break;
            }
        }

        // Right-click on the empty area below the tracks: offer Add Track so a
        // new track can be created without the gutter button (also the only
        // path when the project has no tracks yet).
        if (!hitTrack && event.mods.isPopupMenu())
            showAddTrackContextMenu(pos);
    }
}

void TrackHeadersPanel::mouseDrag(const juce::MouseEvent& event) {
    // Automation lane resize — mirrors AutomationLaneComponent's drag handler
    // but from the headers panel side. AutomationManager::setLaneHeight
    // notifies both panels so the lane's content component resizes too.
    if (isResizingLane_ && resizingLaneId_ != INVALID_AUTOMATION_LANE_ID) {
        const int deltaY = juce::roundToInt((event.y - laneResizeStartY_) / verticalZoom);
        int newHeight =
            juce::jlimit(AutomationLaneComponent::MIN_LANE_HEIGHT,
                         AutomationLaneComponent::MAX_LANE_HEIGHT, laneResizeStartHeight_ + deltaY);
        AutomationManager::getInstance().setLaneHeight(resizingLaneId_, newHeight);
        return;
    }

    // Handle vertical track height resizing
    if (isResizing && resizingTrackIndex >= 0) {
        // Heights are stored unzoomed, so un-scale the drag to keep the edge under the mouse.
        const int deltaY = juce::roundToInt((event.y - resizeStartY) / verticalZoom);
        // setTrackHeight applies each row's own limits.
        const int newHeight = resizeStartHeight + deltaY;
        if (resizeAllTracks_ && !trackHeaders[resizingTrackIndex]->isSeparator) {
            for (int i = 0; i < getNumTracks(); ++i)
                if (!trackHeaders[i]->isSeparator)
                    setTrackHeight(i, newHeight);
        } else {
            setTrackHeight(resizingTrackIndex, newHeight);
        }
        return;
    }

    // Handle drag-to-reorder
    if (draggedTrackIndex_ >= 0) {
        int deltaX = std::abs(event.x - dragStartX_);
        int deltaY = std::abs(event.y - dragStartY_);

        // Check if we've exceeded the drag threshold
        if (!isDraggingToReorder_ && (deltaX > DRAG_THRESHOLD || deltaY > DRAG_THRESHOLD)) {
            isDraggingToReorder_ = true;
            setMouseCursor(juce::MouseCursor::DraggingHandCursor);
        }

        if (isDraggingToReorder_) {
            currentDragY_ = event.y;
            calculateDropTarget(event.x, event.y);

            // Update cursor based on drop target type
            if (dropTargetType_ == DropTargetType::OntoGroup) {
                setMouseCursor(juce::MouseCursor::CopyingCursor);
            } else {
                setMouseCursor(juce::MouseCursor::DraggingHandCursor);
            }

            repaint();
        }
    }
}

void TrackHeadersPanel::mouseWheelMove(const juce::MouseEvent& event,
                                       const juce::MouseWheelDetails& wheel) {
    // Vertical track scroll resolves through GestureRouter (#1350) using the
    // same Arrangement ScrollVertical binding as the track body, so the headers
    // and content scroll in lockstep at one shared sensitivity.
    const auto gesture = GestureRouter::getInstance().resolve(GestureContext::Arrangement, wheel,
                                                              event.mods, event.getPosition());
    if (scrollTarget_ && gesture.type == GestureActionType::ScrollVertical) {
        auto pos = scrollTarget_->getViewPosition();
        // Preserve the original min-1px step so small wheel ticks still move.
        const float distance = gesture.magnitude;
        const int step = juce::roundToInt(distance < 0.0f ? juce::jmin(distance, -1.0f)
                                                          : juce::jmax(distance, 1.0f));
        scrollTarget_->setViewPosition(pos.x, pos.y - step);
    } else {
        juce::Component::mouseWheelMove(event, wheel);
    }
}

void TrackHeadersPanel::mouseDoubleClick(const juce::MouseEvent& event) {
    if (event.eventTime == lastDoubleClickEventTime_ || event.mods.isPopupMenu() ||
        onTrackHeaderDoubleClicked == nullptr)
        return;
    lastDoubleClickEventTime_ = event.eventTime;

    const auto pos = event.getEventRelativeTo(this).getPosition();
    int resizeIndex = 0;
    if (findLaneResizeHandleAt(pos) != INVALID_AUTOMATION_LANE_ID ||
        isResizeHandleArea(pos, resizeIndex))
        return;

    for (int i = 0; i < static_cast<int>(trackHeaders.size()); ++i) {
        if (getTrackHeaderArea(i).contains(pos)) {
            // Controls keep their own double-click (the name label renames); displays don't have
            // one.
            const auto& header = *trackHeaders[i];
            const auto* from = event.originalComponent;
            const bool passive =
                from == this || from == header.meterComponent.get() ||
                from == header.midiIndicator.get() || from == header.inputIcon.get() ||
                from == header.outputIcon.get() || from == header.audioColumnLabel.get() ||
                from == header.midiColumnLabel.get() || from == header.masterPeakLabel.get();
            if (passive && !header.isSeparator)
                onTrackHeaderDoubleClicked(header.trackId);
            return;
        }
    }
}

void TrackHeadersPanel::mouseUp(const juce::MouseEvent& /*event*/) {
    // Lane resize cleanup
    if (isResizingLane_) {
        isResizingLane_ = false;
        resizingLaneId_ = INVALID_AUTOMATION_LANE_ID;
        setMouseCursor(juce::MouseCursor::NormalCursor);
        return;
    }

    // Handle vertical track height resizing cleanup
    if (isResizing) {
        isResizing = false;
        resizeAllTracks_ = false;
        resizingTrackIndex = -1;
        setMouseCursor(juce::MouseCursor::NormalCursor);
        return;
    }

    // Handle drag-to-reorder completion
    if (isDraggingToReorder_) {
        executeDrop();
        deferredSingleSelectIndex_ = -1;  // Don't reduce to single after drag
    } else if (deferredSingleSelectIndex_ >= 0) {
        // No drag happened — reduce multi-selection to single click target
        selectTrack(deferredSingleSelectIndex_);
    }
    deferredSingleSelectIndex_ = -1;
    resetDragState();
}

void TrackHeadersPanel::mouseMove(const juce::MouseEvent& event) {
    // Automation lane resize hover
    if (findLaneResizeHandleAt(event.getPosition()) != INVALID_AUTOMATION_LANE_ID) {
        setMouseCursor(juce::MouseCursor::UpDownResizeCursor);
        return;
    }

    // Handle vertical track height resizing
    int trackIndex = 0;
    if (isResizeHandleArea(event.getPosition(), trackIndex)) {
        setMouseCursor(juce::MouseCursor::UpDownResizeCursor);
    } else {
        setMouseCursor(juce::MouseCursor::NormalCursor);
    }
}

// Setter methods
void TrackHeadersPanel::setTrackName(int trackIndex, const juce::String& name) {
    if (trackIndex >= 0 && trackIndex < static_cast<int>(trackHeaders.size())) {
        trackHeaders[trackIndex]->name = name;
        trackHeaders[trackIndex]->nameLabel->setText(name, juce::dontSendNotification);
    }
}

void TrackHeadersPanel::setTrackMuted(int trackIndex, bool muted) {
    if (trackIndex >= 0 && trackIndex < static_cast<int>(trackHeaders.size())) {
        auto& header = *trackHeaders[trackIndex];
        header.muted = muted;
        header.muteButton->setToggleState(muted, juce::dontSendNotification);
        if (header.isChordTrack)
            header.chordAuditionButton->refresh();
    }
}

void TrackHeadersPanel::setTrackSolo(int trackIndex, bool solo) {
    if (trackIndex >= 0 && trackIndex < static_cast<int>(trackHeaders.size())) {
        auto& header = *trackHeaders[trackIndex];
        header.solo = solo;
        header.soloButton->setToggleState(solo, juce::dontSendNotification);
        if (header.isChordTrack)
            header.chordAuditionButton->refresh();
    }
}

void TrackHeadersPanel::setTrackVolume(int trackIndex, float volume) {
    if (trackIndex >= 0 && trackIndex < static_cast<int>(trackHeaders.size())) {
        trackHeaders[trackIndex]->volume = volume;
        // Convert linear gain to dB
        trackHeaders[trackIndex]->volumeLabel->setValue(gainToDb(volume),
                                                        juce::dontSendNotification);
    }
}

void TrackHeadersPanel::setTrackPan(int trackIndex, float pan) {
    if (trackIndex >= 0 && trackIndex < static_cast<int>(trackHeaders.size())) {
        trackHeaders[trackIndex]->pan = pan;
        trackHeaders[trackIndex]->panLabel->setValue(pan, juce::dontSendNotification);
    }
}

int TrackHeadersPanel::getVisibleHeaderIndex(TrackId trackId) const {
    for (size_t i = 0; i < visibleTrackIds_.size(); ++i) {
        if (visibleTrackIds_[i] == trackId)
            return static_cast<int>(i);
    }
    return -1;
}

void TrackHeadersPanel::updateCollapseButtonIcon(TrackHeader& header) {
    auto colour = ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY);
    if (header.isCollapsed) {
        auto icon = juce::Drawable::createFromImageData(BinaryData::chevron_right_svg,
                                                        BinaryData::chevron_right_svgSize);
        icon->replaceColour(juce::Colour(0xFFB3B3B3), colour);
        ActiveTheme::applyToSvgIcon(*icon);
        header.collapseButton->setImages(icon.get());
    } else {
        auto icon = juce::Drawable::createFromImageData(BinaryData::chevron_down_svg,
                                                        BinaryData::chevron_down_svgSize);
        icon->replaceColour(juce::Colour(0xFFB3B3B3), colour);
        ActiveTheme::applyToSvgIcon(*icon);
        header.collapseButton->setImages(icon.get());
    }
}

void TrackHeadersPanel::handleCollapseToggle(TrackId trackId) {
    auto& trackManager = TrackManager::getInstance();
    const auto* track = trackManager.getTrack(trackId);
    if (track && (track->isGroup() || track->hasChildren())) {
        bool currentlyCollapsed = track->isCollapsedIn(currentViewMode_);
        trackManager.setTrackCollapsed(trackId, !currentlyCollapsed);
    }
}

/// A time selection counts only when it covers the track's row, and a loop only when it is on.
static TrackBounceRange trackBounceRangeAtRow(TrackId trackId, int row) {
    const auto* controller = TimelineController::getCurrent();
    if (controller == nullptr)
        return resolveTrackBounceRange(trackId, {}, {});
    const auto& selection = controller->getState().selection;
    const auto& loop = controller->getState().loop;
    BounceRange selected;
    if (selection.isVisuallyActive() && !selection.automationOnly && selection.includesTrack(row))
        selected = {selection.startBeats, selection.endBeats};
    BounceRange looped;
    if (loop.enabled && loop.isValid())
        looped = {loop.startBeats, loop.endBeats};
    return resolveTrackBounceRange(trackId, selected, looped);
}

void TrackHeadersPanel::showContextMenu(int trackIndex, juce::Point<int> position) {
    if (trackIndex < 0 || trackIndex >= static_cast<int>(trackHeaders.size()))
        return;

    auto& header = *trackHeaders[trackIndex];
    auto& trackManager = TrackManager::getInstance();
    const auto* track = trackManager.getTrack(header.trackId);
    if (!track)
        return;

    if (track->isSeparator()) {
        showTrackSeparatorMenu(track->id);
        return;
    }

    // Stable IDs for menu items. The *Base values are offsets for dynamic
    // entries (move-to-group adds the group trackId, sends add the dest
    // trackId or bus index). Keep static IDs strictly below MoveToGroupBase.
    enum MenuId : int {
        CollapseToggle = 1,
        RemoveFromGroup = 2,
        DeleteTrack = 3,
        DuplicateWithContent = 4,
        DuplicateNoContent = 5,
        ToggleIORouting = 6,
        DuplicateContentOnly = 7,
        ToggleFreeze = 8,
        PreferDrumGrid = 9,
        ToggleEnabled = 16,
        BounceToNewTrack = 17,
        GroupSelectedTracks = 10,
        UngroupTracks = 11,
        AddAudioTrack = 12,
        AddGroupTrack = 13,
        AddAuxTrack = 14,
        AddSeparatorTrack = 15,

        MoveToGroupBase = 100,
        AddSendBase = 500,
        RemoveSendBase = 600,
    };

    juce::PopupMenu menu;

    // Track type info
    menu.addSectionHeader(track->name);
    menu.addSeparator();

    // Add Track (mirrors the Track menu / "New Track" command)
    {
        juce::PopupMenu addTrackMenu;
        addTrackMenu.addItem(AddAudioTrack, "Audio Track");
        addTrackMenu.addItem(AddGroupTrack, "Group Track");
        addTrackMenu.addItem(AddAuxTrack, "Aux Track");
        addTrackMenu.addItem(AddSeparatorTrack, "Separator");
        menu.addSubMenu("Add Track", addTrackMenu);
        menu.addSeparator();
    }

    // Group operations
    if (track->isGroup()) {
        // Collapse/expand
        menu.addItem(CollapseToggle, track->isCollapsedIn(currentViewMode_)
                                         ? tr("tracks.expand_group")
                                         : tr("tracks.collapse_group"));
        if (!track->childIds.empty())
            menu.addItem(UngroupTracks, "Ungroup tracks");
        menu.addSeparator();
    }

    // Move to group submenu
    juce::PopupMenu moveToGroupMenu;
    const auto& allTracks = trackManager.getTracks();
    bool hasGroups = false;

    for (const auto& t : allTracks) {
        if (t.isGroup() && t.id != header.trackId) {
            // Don't allow moving a group into its own descendants
            if (track->isGroup()) {
                auto descendants = trackManager.getAllDescendants(header.trackId);
                if (std::ranges::contains(descendants, t.id))
                    continue;
            }
            moveToGroupMenu.addItem(MoveToGroupBase + t.id, t.name);
            hasGroups = true;
        }
    }

    if (hasGroups) {
        menu.addSubMenu(tr("tracks.move_to_group"), moveToGroupMenu);
    }

    // Remove from group (if track has a parent)
    if (!track->isTopLevel()) {
        menu.addItem(RemoveFromGroup, tr("tracks.remove_from_group"));
    }

    auto& selection = SelectionManager::getInstance();
    const bool canGroupSelectedTracks =
        selection.getSelectedTrackCount() >= 2 && selection.isTrackSelected(header.trackId);
    if (canGroupSelectedTracks)
        menu.addItem(GroupSelectedTracks, "Group tracks");

    menu.addSeparator();

    // Add Send submenu (list all available tracks as send destinations)
    {
        juce::PopupMenu sendMenu;
        const auto& allTracks = trackManager.getTracks();
        int sendItemId = AddSendBase;
        bool hasOptions = false;

        // Collect descendants to prevent routing cycles
        std::vector<TrackId> descendants;
        if (track->id != INVALID_TRACK_ID) {
            descendants = trackManager.getAllDescendants(track->id);
        }

        auto addSendTargets = [&](TrackType type) {
            bool addedSeparator = false;
            for (const auto& t : allTracks) {
                if (t.type != type || t.id == track->id || t.type == TrackType::Master)
                    continue;
                if (std::ranges::contains(descendants, t.id))
                    continue;

                bool alreadyConnected = false;
                for (const auto& s : track->sends) {
                    if (s.destTrackId == t.id) {
                        alreadyConnected = true;
                        break;
                    }
                }
                if (alreadyConnected)
                    continue;

                if (!addedSeparator && hasOptions) {
                    sendMenu.addSeparator();
                    addedSeparator = true;
                }
                sendMenu.addItem(sendItemId + t.id, t.name);
                hasOptions = true;
            }
        };

        addSendTargets(TrackType::Aux);
        addSendTargets(TrackType::Group);
        addSendTargets(TrackType::Media);

        if (hasOptions) {
            menu.addSubMenu(tr("tracks.add_send"), sendMenu);
        }

        // Remove Send submenu (list current sends)
        if (!track->sends.empty()) {
            juce::PopupMenu removeSendMenu;
            for (const auto& s : track->sends) {
                const auto* destTrack = trackManager.getTrack(s.destTrackId);
                juce::String destName = destTrack ? destTrack->name : "Unknown";
                removeSendMenu.addItem(RemoveSendBase + s.busIndex, destName);
            }
            menu.addSubMenu(tr("tracks.remove_send"), removeSendMenu);
        }
    }

    // Freeze/Unfreeze (for regular tracks only)
    if (track->type == TrackType::Media) {
        menu.addSeparator();
        menu.addItem(ToggleFreeze, track->frozen ? tr("tracks.unfreeze") : tr("tracks.freeze"));
    }

    // The item names the range, and the bounce renders the one it named.
    const auto bounce = trackBounceRangeAtRow(header.trackId, trackIndex);
    if (track->carriesSignal() && !header.isMaster) {
        const auto* label = bounce.extent == TrackBounceExtent::TimeSelection
                                ? "tracks.bounce_time_selection_to_new_track"
                            : bounce.extent == TrackBounceExtent::Loop
                                ? "tracks.bounce_loop_to_new_track"
                                : "tracks.bounce_to_new_track";
        const bool canBounce =
            trackManager.isTrackEnabled(track->id) &&
            BounceTrackRangeCommand::refusal(track->id, bounce.range, TrackBounceTarget::NewTrack)
                .isEmpty();
        menu.addItem(BounceToNewTrack, tr(label), canBounce);
        menu.addItem(ToggleEnabled, trackManager.isTrackEnabled(track->id) ? tr("tracks.disable")
                                                                           : tr("tracks.enable"));
    }

    menu.addSeparator();

    // Duplicate track (not for the singleton chord track)
    if (!header.isChordTrack) {
        menu.addItem(DuplicateWithContent, tr("tracks.duplicate"));
        menu.addItem(DuplicateNoContent, tr("tracks.duplicate_no_content"));
        menu.addItem(DuplicateContentOnly, tr("tracks.duplicate_content_only"));
    }

    // Delete track
    menu.addItem(DeleteTrack, tr("tracks.delete"));

    // The chord track has no audio I/O routing or drum-grid instrument, so it
    // omits Prefer Drum Grid and Show/Hide I/O.
    if (!header.isChordTrack) {
        menu.addSeparator();

        // Prefer Drum Grid for the track's primary instrument plugin. The flag
        // lives at the plugin-identifier level (user-global), so all tracks
        // using the same instrument get the same default editor.
        auto* primaryInstrument = TrackManager::getInstance().getPrimaryInstrument(header.trackId);
        if (primaryInstrument != nullptr) {
            const auto identifier =
                magda::PluginPreferences::identifierForDevice(*primaryInstrument);
            const bool prefersGrid =
                magda::PluginPreferences::getInstance().prefersDrumGrid(identifier);
            menu.addItem(PreferDrumGrid, "Prefer Drum Grid for " + primaryInstrument->name, true,
                         prefersGrid);
        }

        // Show/Hide I/O routing
        menu.addItem(ToggleIORouting,
                     showIORouting_ ? tr("tracks.hide_io_routing") : tr("tracks.show_io_routing"));
    }

    // Show menu and handle result
    menu.showMenuAsync(
        juce::PopupMenu::Options().withTargetScreenArea(
            localAreaToGlobal(juce::Rectangle<int>(position.x, position.y, 1, 1))),
        [this, trackId = header.trackId, bounceRange = bounce.range](int result) {
            // Force-dismiss the menu synchronously. JUCE's item-click path only
            // exits modal state and relies on async component destruction, which
            // leaves the popup visually lingering until the next input event.
            // dismissAllActiveMenus() routes through hide(nullptr, true) which
            // calls setVisible(false) immediately, so subsequent mutations that
            // rebuild the headers won't race the menu's close paint.
            juce::PopupMenu::dismissAllActiveMenus();

            if (result == CollapseToggle) {
                handleCollapseToggle(trackId);
            } else if (result == RemoveFromGroup) {
                UndoManager::getInstance().executeCommand(
                    std::make_unique<RemoveTrackFromGroupCommand>(trackId));
            } else if (result == GroupSelectedTracks) {
                auto& sel = SelectionManager::getInstance();
                std::vector<TrackId> selectedTracks(sel.getSelectedTracks().begin(),
                                                    sel.getSelectedTracks().end());
                auto cmd = std::make_unique<GroupTracksCommand>(selectedTracks, "Group");
                auto* cmdPtr = cmd.get();
                UndoManager::getInstance().executeCommand(std::move(cmd));
                TrackId groupId = cmdPtr->getCreatedGroupId();
                if (groupId != INVALID_TRACK_ID)
                    sel.selectTrack(groupId);
            } else if (result == UngroupTracks) {
                auto cmd = std::make_unique<UngroupTrackCommand>(trackId);
                auto childIds = cmd->getChildren();
                UndoManager::getInstance().executeCommand(std::move(cmd));
                if (!childIds.empty()) {
                    std::unordered_set<TrackId> selectedChildren(childIds.begin(), childIds.end());
                    SelectionManager::getInstance().selectTracks(selectedChildren);
                }
            } else if (result == DeleteTrack) {
                deleteTracksFromMenu(trackId);
            } else if (result == AddAudioTrack) {
                UndoManager::getInstance().executeCommand(
                    std::make_unique<CreateTrackCommand>(TrackType::Media));
            } else if (result == AddGroupTrack) {
                UndoManager::getInstance().executeCommand(
                    std::make_unique<CreateTrackCommand>(TrackType::Group));
            } else if (result == AddAuxTrack) {
                UndoManager::getInstance().executeCommand(
                    std::make_unique<CreateTrackCommand>(TrackType::Aux));
            } else if (result == AddSeparatorTrack) {
                // A divider belongs where it was asked for, not after everything.
                UndoManager::getInstance().executeCommand(std::make_unique<CreateTrackCommand>(
                    TrackType::Separator, juce::String(), trackId));
            } else if (result == DuplicateWithContent) {
                auto cmd = std::make_unique<DuplicateTrackCommand>(
                    trackId, /*duplicateContent=*/true, /*duplicateDevices=*/true);
                UndoManager::getInstance().executeCommand(std::move(cmd));
            } else if (result == DuplicateNoContent) {
                auto cmd = std::make_unique<DuplicateTrackCommand>(
                    trackId, /*duplicateContent=*/false, /*duplicateDevices=*/true);
                UndoManager::getInstance().executeCommand(std::move(cmd));
            } else if (result == DuplicateContentOnly) {
                auto cmd = std::make_unique<DuplicateTrackCommand>(
                    trackId, /*duplicateContent=*/true, /*duplicateDevices=*/false);
                UndoManager::getInstance().executeCommand(std::move(cmd));
            } else if (result == ToggleIORouting) {
                toggleIORouting();
            } else if (result == ToggleFreeze) {
                auto* t = TrackManager::getInstance().getTrack(trackId);
                if (t && audioEngine_ != nullptr)
                    audioEngine_->setTrackFrozen(trackId, !t->frozen);
            } else if (result == BounceToNewTrack) {
                const auto error = bounceTracksInApp({trackId}, bounceRange,
                                                     TrackBounceTarget::NewTrack, audioEngine_);
                if (error.isNotEmpty())
                    daw::ui::Toast::showGlobal(error, 5000);
            } else if (result == ToggleEnabled) {
                const bool enable = !TrackManager::getInstance().isTrackEnabled(trackId);
                if (const auto refusal = switchTrackEnabled(trackId, enable); refusal.isNotEmpty())
                    daw::ui::Toast::showGlobal(refusal, 5000);
            } else if (result == PreferDrumGrid) {
                if (auto* instrument = TrackManager::getInstance().getPrimaryInstrument(trackId)) {
                    auto& prefs = magda::PluginPreferences::getInstance();
                    const auto identifier =
                        magda::PluginPreferences::identifierForDevice(*instrument);
                    prefs.setPrefersDrumGrid(identifier, !prefs.prefersDrumGrid(identifier));
                }
            } else if (result >= RemoveSendBase) {
                int busIndex = result - RemoveSendBase;
                UndoManager::getInstance().executeCommand(
                    std::make_unique<RemoveSendCommand>(trackId, busIndex));
            } else if (result >= AddSendBase) {
                // Checked after RemoveSendBase to avoid collision when trackId
                // pushes the value past 600.
                TrackId auxId = result - AddSendBase;
                UndoManager::getInstance().executeCommand(
                    std::make_unique<AddSendCommand>(trackId, auxId));
            } else if (result >= MoveToGroupBase) {
                TrackId groupId = result - MoveToGroupBase;
                UndoManager::getInstance().executeCommand(
                    std::make_unique<AddTrackToGroupCommand>(trackId, groupId));
            }
        });
}

void TrackHeadersPanel::showAddTrackContextMenu(juce::Point<int> position) {
    showAddTrackMenu(localAreaToGlobal(juce::Rectangle<int>(position.x, position.y, 1, 1)));
}

void TrackHeadersPanel::showAddTrackMenu(juce::Rectangle<int> screenArea) {
    enum AddId : int { AddAudio = 1, AddGroup = 2, AddAux = 3, AddChord = 4, AddSeparator = 5 };

    juce::PopupMenu menu;
    menu.addItem(AddAudio, "Add Audio Track");
    menu.addItem(AddGroup, "Add Group Track");
    menu.addItem(AddAux, "Add Aux Track");
    // A project holds one chord track.
    menu.addItem(AddChord, "Add Chord Track",
                 TrackManager::getInstance().getChordTrackId() == INVALID_TRACK_ID);
    menu.addItem(AddSeparator, "Add Separator");

    menu.showMenuAsync(juce::PopupMenu::Options().withTargetScreenArea(screenArea), [](int result) {
        juce::PopupMenu::dismissAllActiveMenus();
        if (result == AddChord) {
            addChordTrackFromMenu();
            return;
        }
        TrackType type = TrackType::Media;
        if (result == AddGroup)
            type = TrackType::Group;
        else if (result == AddAux)
            type = TrackType::Aux;
        else if (result == AddSeparator)
            type = TrackType::Separator;
        else if (result != AddAudio)
            return;
        UndoManager::getInstance().executeCommand(std::make_unique<CreateTrackCommand>(type));
    });
}

void TrackHeadersPanel::toggleRouting(int trackIndex, RoutingType type) {
    if (trackIndex < 0 || trackIndex >= static_cast<int>(trackHeaders.size()))
        return;

    auto& header = *trackHeaders[trackIndex];

    switch (type) {
        case RoutingType::AudioIn:
            header.audioInEnabled = !header.audioInEnabled;
            header.audioInputSelector->setEnabled(header.audioInEnabled);
            break;
        case RoutingType::AudioOut:
            header.audioOutEnabled = !header.audioOutEnabled;
            header.outputSelector->setEnabled(header.audioOutEnabled);
            break;
        case RoutingType::MidiIn:
            header.midiInEnabled = !header.midiInEnabled;
            header.inputSelector->setEnabled(header.midiInEnabled);
            break;
        case RoutingType::MidiOut:
            header.midiOutEnabled = !header.midiOutEnabled;
            header.midiOutputSelector->setEnabled(header.midiOutEnabled);
            break;
    }

    // Recalculate layout to show/hide routing rows
    updateTrackHeaderLayout();
    repaint();
}

void TrackHeadersPanel::calculateDropTarget(int /*mouseX*/, int mouseY) {
    dropTargetType_ = DropTargetType::None;
    dropTargetIndex_ = -1;

    if (draggedTrackIndex_ < 0 || trackHeaders.empty())
        return;

    // The chord track has the top row whatever the track list says (#3228).
    if (trackHeaders[draggedTrackIndex_]->isChordTrack)
        return;

    // Iterate through track headers to find drop position
    for (int i = 0; i < static_cast<int>(trackHeaders.size()); ++i) {
        auto headerArea = getTrackHeaderArea(i);
        if (headerArea.isEmpty())
            continue;

        int headerTop = headerArea.getY();
        int headerBottom = headerArea.getBottom();
        int headerHeight = headerArea.getHeight();
        int quarterHeight = headerHeight / 4;

        // Skip selected tracks (all tracks being dragged together)
        bool isBeingDragged = (selectedTrackIndices_.size() > 1 &&
                               selectedTrackIndices_.count(draggedTrackIndex_) > 0)
                                  ? selectedTrackIndices_.count(i) > 0
                                  : (i == draggedTrackIndex_);
        if (isBeingDragged)
            continue;

        // Check if mouse is in this track's vertical range
        if (mouseY >= headerTop && mouseY <= headerBottom) {
            // Top quarter = insert before this track
            if (mouseY < headerTop + quarterHeight) {
                dropTargetType_ = DropTargetType::BetweenTracks;
                dropTargetIndex_ = trackHeaders[i]->isChordTrack ? i + 1 : i;
                return;
            }
            // Bottom quarter = insert after this track
            else if (mouseY > headerBottom - quarterHeight) {
                dropTargetType_ = DropTargetType::BetweenTracks;
                dropTargetIndex_ = i + 1;
                return;
            }
            // Middle half = drop onto group (if it is a group)
            else if (trackHeaders[i]->isGroup && canDropIntoGroup(draggedTrackIndex_, i)) {
                dropTargetType_ = DropTargetType::OntoGroup;
                dropTargetIndex_ = i;
                return;
            }
        }
    }

    // Check if mouse is below all tracks
    int totalHeight = getTotalTracksHeight();
    if (mouseY > totalHeight && !trackHeaders.empty()) {
        dropTargetType_ = DropTargetType::BetweenTracks;
        dropTargetIndex_ = static_cast<int>(trackHeaders.size());
    }
}

bool TrackHeadersPanel::canDropIntoGroup(int draggedIndex, int targetGroupIndex) const {
    if (draggedIndex < 0 || targetGroupIndex < 0)
        return false;
    if (draggedIndex >= static_cast<int>(trackHeaders.size()) ||
        targetGroupIndex >= static_cast<int>(trackHeaders.size()))
        return false;

    // Can't drop onto self
    if (draggedIndex == targetGroupIndex)
        return false;

    // Target must be a group
    if (!trackHeaders[targetGroupIndex]->isGroup)
        return false;

    if (const auto* dragged =
            TrackManager::getInstance().getTrack(trackHeaders[draggedIndex]->trackId);
        dragged != nullptr && !dragged->canJoinGroup())
        return false;

    // If dragging a group, can't drop into its own descendants
    const auto& draggedHeader = *trackHeaders[draggedIndex];
    if (draggedHeader.isGroup) {
        auto& trackManager = TrackManager::getInstance();
        auto descendants = trackManager.getAllDescendants(draggedHeader.trackId);
        TrackId targetId = trackHeaders[targetGroupIndex]->trackId;
        if (std::ranges::contains(descendants, targetId)) {
            return false;
        }
    }

    return true;
}

void TrackHeadersPanel::executeDrop() {
    if (draggedTrackIndex_ < 0 || dropTargetType_ == DropTargetType::None)
        return;

    auto& trackManager = TrackManager::getInstance();

    // Collect tracks to move: if dragged track is part of multi-selection, move all selected
    // tracks in display order; otherwise move just the single dragged track
    bool isMultiDrag =
        selectedTrackIndices_.size() > 1 && selectedTrackIndices_.count(draggedTrackIndex_) > 0;

    std::vector<TrackId> tracksToMove;
    if (isMultiDrag) {
        // Collect selected track IDs in display order (ascending index)
        std::vector<int> sortedIndices(selectedTrackIndices_.begin(), selectedTrackIndices_.end());
        std::ranges::sort(sortedIndices);
        for (int idx : sortedIndices) {
            if (idx >= 0 && idx < static_cast<int>(trackHeaders.size()))
                tracksToMove.push_back(trackHeaders[idx]->trackId);
        }
    } else {
        TrackId draggedTrackId = trackHeaders[draggedTrackIndex_]->trackId;
        tracksToMove.push_back(draggedTrackId);
    }

    std::erase_if(tracksToMove, [&trackManager](TrackId id) {
        const auto* track = trackManager.getTrack(id);
        return track != nullptr && track->type == TrackType::Chord;
    });

    if (tracksToMove.empty())
        return;

    // Verify all tracks exist
    for (auto tid : tracksToMove) {
        if (!trackManager.getTrack(tid))
            return;
    }

    // A single drag can fan out into several primitives (reparent + reorder),
    // so always wrap the whole gesture in one compound undo step.
    auto& undo = UndoManager::getInstance();
    undo.beginCompoundOperation("Move Tracks");

    if (dropTargetType_ == DropTargetType::BetweenTracks && dropTargetIndex_ >= 0) {
        // Determine the target parent based on drop position
        TrackId targetParentId = INVALID_TRACK_ID;

        if (dropTargetIndex_ < static_cast<int>(visibleTrackIds_.size())) {
            TrackId targetTrackId = visibleTrackIds_[dropTargetIndex_];
            const auto* targetTrack = trackManager.getTrack(targetTrackId);
            if (targetTrack) {
                targetParentId = targetTrack->parentId;
            }
        } else if (!visibleTrackIds_.empty()) {
            TrackId lastTrackId = visibleTrackIds_.back();
            const auto* lastTrack = trackManager.getTrack(lastTrackId);
            if (lastTrack) {
                targetParentId = lastTrack->parentId;
            }
        }

        // Calculate the initial target position in TrackManager order
        int baseTargetIndex = 0;
        if (dropTargetIndex_ >= static_cast<int>(visibleTrackIds_.size())) {
            baseTargetIndex = trackManager.getNumTracks();
        } else {
            TrackId targetTrackId = visibleTrackIds_[dropTargetIndex_];
            baseTargetIndex = trackManager.getTrackIndex(targetTrackId);
        }

        // The track just below the drop gap, used to position within a group.
        TrackId dropBeforeTrackId = INVALID_TRACK_ID;
        if (dropTargetIndex_ < static_cast<int>(visibleTrackIds_.size()))
            dropBeforeTrackId = visibleTrackIds_[dropTargetIndex_];

        // Move each track in display order, adjusting target index as we go
        int insertAt = baseTargetIndex;
        for (auto trackId : tracksToMove) {
            const auto* track = trackManager.getTrack(trackId);
            if (!track)
                continue;

            // Reorder within the same group: child display order lives in the
            // parent's childIds, not the flat track list, so moveTrack alone has
            // no visible effect. Insert before the sibling under the drop gap
            // (or append to the group when the gap is past its children).
            if (targetParentId != INVALID_TRACK_ID && track->parentId == targetParentId) {
                // If the drop gap sits on a track that is itself part of the
                // moving selection, the drop lands inside the block being moved.
                // Reordering relative to a sibling that is also about to move
                // scrambles the order, so treat it as a no-op.
                const bool dropInsideSelection =
                    dropBeforeTrackId != INVALID_TRACK_ID &&
                    std::ranges::contains(tracksToMove, dropBeforeTrackId);
                if (dropInsideSelection)
                    continue;

                TrackId beforeChildId = INVALID_TRACK_ID;
                const auto* beforeTrack = trackManager.getTrack(dropBeforeTrackId);
                if (beforeTrack != nullptr && beforeTrack->parentId == targetParentId)
                    beforeChildId = dropBeforeTrackId;
                undo.executeCommand(
                    std::make_unique<MoveChildWithinGroupCommand>(trackId, beforeChildId));
                continue;
            }

            // Update group membership if needed. addTrackToGroup detaches from the
            // current parent first, so a single command covers the reparent.
            if (track->canJoinGroup() && track->parentId != targetParentId) {
                if (targetParentId != INVALID_TRACK_ID)
                    undo.executeCommand(
                        std::make_unique<AddTrackToGroupCommand>(trackId, targetParentId));
                else
                    undo.executeCommand(std::make_unique<RemoveTrackFromGroupCommand>(trackId));
            }

            // Adjust insertion index: if track is currently above insertAt, removing it
            // shifts insertAt down by one
            int currentIndex = trackManager.getTrackIndex(trackId);
            int adjustedTarget = insertAt;
            if (currentIndex < adjustedTarget) {
                adjustedTarget--;
            }

            undo.executeCommand(std::make_unique<MoveTrackToIndexCommand>(trackId, adjustedTarget));

            // Next track goes after this one
            insertAt = trackManager.getTrackIndex(trackId) + 1;
        }
    } else if (dropTargetType_ == DropTargetType::OntoGroup && dropTargetIndex_ >= 0) {
        TrackId groupId = trackHeaders[dropTargetIndex_]->trackId;
        for (auto trackId : tracksToMove) {
            undo.executeCommand(std::make_unique<AddTrackToGroupCommand>(trackId, groupId));
        }
    }

    undo.endCompoundOperation();

    // TrackManager will notify listeners which triggers tracksChanged()
}

void TrackHeadersPanel::resetDragState() {
    isDraggingToReorder_ = false;
    draggedTrackIndex_ = -1;
    dragStartX_ = 0;
    dragStartY_ = 0;
    currentDragY_ = 0;
    dropTargetType_ = DropTargetType::None;
    dropTargetIndex_ = -1;
    setMouseCursor(juce::MouseCursor::NormalCursor);
    repaint();
}

void TrackHeadersPanel::paintDragFeedback(juce::Graphics& g) {
    if (!isDraggingToReorder_ || draggedTrackIndex_ < 0)
        return;

    // Draw semi-transparent overlay on all dragged tracks
    g.setColour(ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY).withAlpha(0.3f));
    bool isMultiDrag =
        selectedTrackIndices_.size() > 1 && selectedTrackIndices_.count(draggedTrackIndex_) > 0;
    if (isMultiDrag) {
        for (int idx : selectedTrackIndices_) {
            g.fillRect(getTrackHeaderArea(idx));
        }
    } else {
        g.fillRect(getTrackHeaderArea(draggedTrackIndex_));
    }

    // Draw appropriate drop indicator
    if (dropTargetType_ == DropTargetType::BetweenTracks) {
        paintDropIndicatorLine(g);
    } else if (dropTargetType_ == DropTargetType::OntoGroup) {
        paintDropTargetGroupHighlight(g);
    }
}

void TrackHeadersPanel::paintDropIndicatorLine(juce::Graphics& g) {
    if (dropTargetIndex_ < 0)
        return;

    int indicatorY = 0;
    if (dropTargetIndex_ >= static_cast<int>(trackHeaders.size())) {
        // At the end
        indicatorY = getTotalTracksHeight();
    } else {
        indicatorY = getTrackYPosition(dropTargetIndex_);
    }

    // Draw cyan line with arrow indicators
    g.setColour(ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY));

    // Main line
    g.fillRect(0, indicatorY - 2, getWidth(), 4);

    // Arrow on left side
    juce::Path leftArrow;
    leftArrow.addTriangle(0, indicatorY - 6, 12, indicatorY, 0, indicatorY + 6);
    g.fillPath(leftArrow);

    // Arrow on right side
    juce::Path rightArrow;
    rightArrow.addTriangle(getWidth(), indicatorY - 6, getWidth() - 12, indicatorY, getWidth(),
                           indicatorY + 6);
    g.fillPath(rightArrow);
}

void TrackHeadersPanel::paintDropTargetGroupHighlight(juce::Graphics& g) {
    if (dropTargetIndex_ < 0 || dropTargetIndex_ >= static_cast<int>(trackHeaders.size()))
        return;

    auto targetArea = getTrackHeaderArea(dropTargetIndex_);

    // Draw orange border around the group
    g.setColour(ActiveTheme::getColour(ActiveTheme::ACCENT_ATTENTION));
    g.drawRect(targetArea, 3);

    // Draw subtle fill
    g.setColour(ActiveTheme::getColour(ActiveTheme::ACCENT_ATTENTION).withAlpha(0.15f));
    g.fillRect(targetArea);
}

void TrackHeadersPanel::showAutomationMenu(TrackId trackId, juce::Component* relativeTo) {
    magda::showAutomationMenu(trackId, relativeTo, onShowAutomationLane);
}

// ============================================================================
// Automation Lane Header Painting
// ============================================================================

void TrackHeadersPanel::paintAutomationLaneHeaders(juce::Graphics& g, int trackIndex) {
    if (trackIndex < 0 || trackIndex >= static_cast<int>(visibleTrackIds_.size())) {
        return;
    }

    TrackId trackId = visibleTrackIds_[trackIndex];
    auto it = visibleAutomationLanes_.find(trackId);
    if (it == visibleAutomationLanes_.end() || it->second.empty()) {
        return;
    }

    auto& manager = AutomationManager::getInstance();

    // Calculate Y position: after track header
    int vpTop = getTrackYPosition(trackIndex) + getTrackRowHeight(trackIndex);

    int y = vpTop;

    for (auto laneId : it->second) {
        const auto* lane = manager.getLane(laneId);
        if (!lane || !lane->visible) {
            continue;
        }

        // Calculate lane height (same as in getVisibleAutomationLanesHeight)
        int laneHeight = lane->expanded ? (AutomationLaneComponent::HEADER_HEIGHT +
                                           static_cast<int>(lane->height * verticalZoom) +
                                           AutomationLaneComponent::RESIZE_HANDLE_HEIGHT)
                                        : AutomationLaneComponent::HEADER_HEIGHT;

        paintAutomationLaneHeader(g, *lane, y, getWidth(), laneHeight);

        y += laneHeight;
    }
}

// ============================================================================
// Automation Lane Header Buttons
// ============================================================================

AutoLaneHeaderButtons* TrackHeadersPanel::findLaneHeaderButtons(AutomationLaneId laneId) {
    for (auto& entry : laneHeaderButtons_) {
        if (entry->laneId == laneId)
            return entry.get();
    }
    return nullptr;
}

void TrackHeadersPanel::rebuildLaneHeaderButtons() {
    // Collect all currently-visible lane IDs.
    std::unordered_set<AutomationLaneId> wantedIds;
    for (const auto& [trackId, laneIds] : visibleAutomationLanes_) {
        for (auto id : laneIds)
            wantedIds.insert(id);
    }

    // Drop orphans — lanes that no longer exist or are hidden.
    std::erase_if(laneHeaderButtons_, [&](const std::unique_ptr<AutoLaneHeaderButtons>& entry) {
        return wantedIds.find(entry->laneId) == wantedIds.end();
    });

    auto& manager = AutomationManager::getInstance();

    // Create buttons for any new lanes.
    for (auto laneId : wantedIds) {
        if (findLaneHeaderButtons(laneId))
            continue;
        laneHeaderButtons_.push_back(makeAutoLaneHeaderButtons(laneId, *this));
    }

    // Sync toggle state from lane data.
    for (auto& entry : laneHeaderButtons_) {
        if (const auto* lane = manager.getLane(entry->laneId))
            syncAutoLaneHeaderButtonStates(*entry, *lane);
    }
}

void TrackHeadersPanel::positionLaneHeaderButtons() {
    auto& manager = AutomationManager::getInstance();

    for (int trackIndex = 0; trackIndex < static_cast<int>(visibleTrackIds_.size()); ++trackIndex) {
        TrackId trackId = visibleTrackIds_[trackIndex];
        auto it = visibleAutomationLanes_.find(trackId);
        if (it == visibleAutomationLanes_.end())
            continue;

        int y = getTrackYPosition(trackIndex) + getTrackRowHeight(trackIndex);

        for (auto laneId : it->second) {
            const auto* lane = manager.getLane(laneId);
            if (!lane || !lane->visible)
                continue;

            int laneHeight = lane->expanded ? (AutomationLaneComponent::HEADER_HEIGHT +
                                               static_cast<int>(lane->height * verticalZoom) +
                                               AutomationLaneComponent::RESIZE_HANDLE_HEIGHT)
                                            : AutomationLaneComponent::HEADER_HEIGHT;

            if (auto* entry = findLaneHeaderButtons(laneId))
                layoutAutoLaneHeaderButtons(*entry, *lane, y, getWidth());

            y += laneHeight;
        }
    }
}

// =============================================================================
// Keyboard Handling
// =============================================================================

bool TrackHeadersPanel::keyPressed(const juce::KeyPress& key) {
    // Forward all keys up the parent chain so shortcuts (delete, Cmd+D, etc.)
    // reach MainComponent's command handler.
    auto* parent = getParentComponent();
    while (parent != nullptr) {
        if (parent->keyPressed(key))
            return true;
        parent = parent->getParentComponent();
    }
    return false;
}

// =============================================================================
// Plugin Drag-and-Drop Implementation (DragAndDropTarget)
// =============================================================================

bool TrackHeadersPanel::isInterestedInDragSource(const SourceDetails& details) {
    if (dnd::isFilesDrag(details.description))
        return isInterestedInFileDrag(dnd::filesDragPaths(details.description));
    if (auto* obj = details.description.getDynamicObject()) {
        const auto type = obj->getProperty("type").toString();
        return type == "plugin" || type == "chainElement" || type == "chainElements";
    }
    return false;
}

bool TrackHeadersPanel::isInterestedInFileDrag(const juce::StringArray& files) {
    return hasClipFiles(files) || !chainDropPresets(files).empty();
}

void TrackHeadersPanel::fileDragEnter(const juce::StringArray& files, int x, int y) {
    beginFileDropFeedback(files, {x, y});
}

void TrackHeadersPanel::fileDragMove(const juce::StringArray& /*files*/, int x, int y) {
    updateFileDropFeedback({x, y});
}

void TrackHeadersPanel::fileDragExit(const juce::StringArray& /*files*/) {
    endFileDropFeedback();
}

void TrackHeadersPanel::filesDropped(const juce::StringArray& files, int x, int y) {
    endFileDropFeedback();
    dropFiles(files, {x, y});
}

void TrackHeadersPanel::beginFileDropFeedback(const juce::StringArray& files,
                                              juce::Point<int> point) {
    fileDropNewTrackLabels_.clear();
    for (const auto& ref : chainDropPresets(files))
        fileDropNewTrackLabels_.add(ref.name.fromLastOccurrenceOf("/", false, false));
    const double tempo = ProjectManager::getInstance().getCurrentProjectInfo().tempo;
    for (const auto& ghost : clipFileDropGhosts(files, tempo))
        fileDropNewTrackLabels_.add(ghost.name);

    pluginDropTrackIndex_ = -2;  // Not a row, so the first update always repaints
    updateFileDropFeedback(point);
}

void TrackHeadersPanel::updateFileDropFeedback(juce::Point<int> point) {
    pluginDragActive_ = true;
    const int prev = pluginDropTrackIndex_;
    pluginDropTrackIndex_ = droppableHeaderIndexAt(point);
    setGhostHeaders(pluginDropTrackIndex_ < 0 ? fileDropNewTrackLabels_ : juce::StringArray{});

    if (pluginDropTrackIndex_ != prev)
        repaint();
}

void TrackHeadersPanel::endFileDropFeedback() {
    pluginDragActive_ = false;
    pluginDropTrackIndex_ = -1;
    fileDropNewTrackLabels_.clear();
    setGhostHeaders({});
    repaint();
}

void TrackHeadersPanel::dropFiles(const juce::StringArray& files, juce::Point<int> point) {
    const auto presets = chainDropPresets(files);
    const int targetIndex = droppableHeaderIndexAt(point);
    const bool onTrack =
        targetIndex >= 0 && targetIndex < static_cast<int>(visibleTrackIds_.size());
    const TrackId trackId =
        onTrack ? visibleTrackIds_[static_cast<size_t>(targetIndex)] : INVALID_TRACK_ID;
    const auto showError = [](const PresetDropResult& r) {
        if (r.error.isNotEmpty() || r.errorTitle.isNotEmpty())
            juce::AlertWindow::showMessageBoxAsync(juce::AlertWindow::WarningIcon, r.errorTitle,
                                                   r.error);
    };

    if (!onTrack) {
        for (const auto& failure : createTracksFromPresets(presets))
            showError(failure);
    } else {
        const auto chainPath = ChainNodePath::trackLevel(trackId);
        int insertIndex =
            static_cast<int>(TrackManager::getInstance().getChainElements(trackId).size());
        for (const auto& ref : presets) {
            const auto result = dropPresetIntoChain(ref, chainPath, insertIndex);
            if (!result.applied)
                showError(result);
            insertIndex += result.elementsInserted;
        }
    }

    if (hasClipFiles(files)) {
        const auto* timeline = TimelineController::getCurrent();
        const double playheadBeat =
            timeline != nullptr ? timeline->getState().playhead.editPositionBeats : 0.0;
        importClipFiles(files, trackId, playheadBeat);
    }

    if (onTrack)
        TrackManager::getInstance().setSelectedTrack(trackId);
}

int TrackHeadersPanel::droppableHeaderIndexAt(juce::Point<int> point) const {
    // Master is skipped: a drop there creates a new track, like empty space.
    const auto acceptsDropAt = [this, point](int i) {
        return !trackHeaders[static_cast<size_t>(i)]->isMaster &&
               getTrackHeaderArea(i).contains(point);
    };
    const auto indices = std::views::iota(0, static_cast<int>(trackHeaders.size()));
    const auto match = std::ranges::find_if(indices, acceptsDropAt);
    return match == indices.end() ? -1 : *match;
}

void TrackHeadersPanel::itemDragEnter(const SourceDetails& details) {
    if (dnd::isFilesDrag(details.description)) {
        beginFileDropFeedback(dnd::filesDragPaths(details.description), details.localPosition);
        return;
    }
    pluginDragActive_ = true;
    pluginDropTrackIndex_ = droppableHeaderIndexAt(details.localPosition);

    // Ghost header for the new track that a drop on empty area would create.
    if (pluginDropTrackIndex_ < 0) {
        if (auto* obj = details.description.getDynamicObject()) {
            const auto text = buildNewTrackGhostText(*obj);
            setGhostHeaders({text.first}, {text.second});
        } else {
            setGhostHeaders({"Create New Track"});
        }
    } else {
        setGhostHeaders({});
    }

    repaint();
}

void TrackHeadersPanel::itemDragMove(const SourceDetails& details) {
    if (dnd::isFilesDrag(details.description)) {
        updateFileDropFeedback(details.localPosition);
        return;
    }
    int prev = pluginDropTrackIndex_;
    pluginDropTrackIndex_ = droppableHeaderIndexAt(details.localPosition);

    if (pluginDropTrackIndex_ < 0) {
        if (auto* obj = details.description.getDynamicObject()) {
            const auto text = buildNewTrackGhostText(*obj);
            setGhostHeaders({text.first}, {text.second});
        } else {
            setGhostHeaders({"Create New Track"});
        }
    } else if (prev < 0) {
        setGhostHeaders({});
    }

    if (pluginDropTrackIndex_ != prev)
        repaint();
}

void TrackHeadersPanel::itemDragExit(const SourceDetails& /*details*/) {
    pluginDragActive_ = false;
    pluginDropTrackIndex_ = -1;
    setGhostHeaders({});
    repaint();
}

void TrackHeadersPanel::itemDropped(const SourceDetails& details) {
    if (dnd::isFilesDrag(details.description)) {
        endFileDropFeedback();
        dropFiles(dnd::filesDragPaths(details.description), details.localPosition);
        return;
    }
    pluginDragActive_ = false;
    setGhostHeaders({});
    auto* obj = details.description.getDynamicObject();
    if (!obj) {
        pluginDropTrackIndex_ = -1;
        repaint();
        return;
    }

    // Determine which track header was dropped on (skip master — dropping
    // on master area creates a new track, same as empty space)
    const int targetIndex = droppableHeaderIndexAt(details.localPosition);

    const auto type = obj->getProperty("type").toString();
    if (type == "chainElement" || type == "chainElements") {
        auto sourcePaths = dragObjectToChainNodePaths(*obj);
        auto& tm = TrackManager::getInstance();
        const bool copy = juce::ModifierKeys::getCurrentModifiersRealtime().isAltDown();

        if (!sourcePaths.empty()) {
            TrackId targetTrackId = INVALID_TRACK_ID;
            std::unique_ptr<CompoundOperationScope> compoundScope;
            if (targetIndex >= 0 && targetIndex < static_cast<int>(visibleTrackIds_.size())) {
                targetTrackId = visibleTrackIds_[targetIndex];
            } else {
                compoundScope = std::make_unique<CompoundOperationScope>(
                    copy ? "Copy Devices to New Track" : "Move Devices to New Track");
                auto create = std::make_unique<CreateTrackCommand>(TrackType::Media, "Track");
                auto* createPtr = create.get();
                UndoManager::getInstance().executeCommand(std::move(create));
                targetTrackId = createPtr->getCreatedTrackId();
            }

            if (targetTrackId != INVALID_TRACK_ID) {
                ChainNodePath destinationPath;
                destinationPath.trackId = targetTrackId;
                const int insertIndex = static_cast<int>(tm.getChainElements(targetTrackId).size());

                if (copy) {
                    auto elements = tm.copyChainElements(sourcePaths);
                    auto command = std::make_unique<PasteChainElementsCommand>(
                        destinationPath, std::move(elements), insertIndex);
                    UndoManager::getInstance().executeCommand(std::move(command));
                } else {
                    auto command = std::make_unique<MoveChainElementsCommand>(
                        sourcePaths, destinationPath, insertIndex);
                    UndoManager::getInstance().executeCommand(std::move(command));
                }
                tm.setSelectedTrack(targetTrackId);
            }
        }

        pluginDropTrackIndex_ = -1;
        repaint();
        return;
    }

    auto device = TrackManager::deviceInfoFromPluginObject(*obj);

    if (targetIndex >= 0 && targetIndex < static_cast<int>(visibleTrackIds_.size())) {
        // Dropped on existing track header → add plugin to that track
        TrackId trackId = visibleTrackIds_[targetIndex];
        if (!daw::ui::warnIfDeviceRefused(ChainNodePath::trackLevel(trackId), device)) {
            auto cmd = std::make_unique<AddDeviceToTrackCommand>(trackId, device);
            UndoManager::getInstance().executeCommand(std::move(cmd));
            TrackManager::getInstance().setSelectedTrack(trackId);
        }

        DBG("Dropped plugin on track header: " << juce::String(device.name) << " -> track "
                                               << trackId);
    } else {
        // Dropped on empty area → create new track with plugin
        TrackType trackType = TrackType::Media;
        juce::String pluginName = obj->getProperty("name").toString();
        auto cmd = std::make_unique<CreateTrackWithDeviceCommand>(pluginName, trackType, device);
        UndoManager::getInstance().executeCommand(std::move(cmd));
    }

    pluginDropTrackIndex_ = -1;
    repaint();
}

bool TrackHeadersPanel::isIORoutingVisible() const {
    return showIORouting_;
}

void TrackHeadersPanel::toggleIORouting() {
    showIORouting_ = !showIORouting_;
    auto& config = Config::getInstance();
    config.setShowTrackIORouting(showIORouting_);
    config.save();
    resized();
    repaint();
    if (onIORoutingToggled)
        onIORoutingToggled();
}

}  // namespace magda
