// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "MixerView.hpp"

#include <algorithm>
#include <cmath>
#include <magda/sdk/lockfree/MeteringBuffer.hpp>
#include <set>
#include <unordered_map>

#include "../../audio/MidiBridge.hpp"
#include "../../audio/TrackMeters.hpp"
#include "../../core/MixerStripOrder.hpp"
#include "../../core/RackInfo.hpp"
#include "../../engine/AudioEngine.hpp"
#include "../../profiling/PerformanceProfiler.hpp"
#include "../components/common/MasterSpeakerButton.hpp"
#include "../components/mixer/LevelMeter.hpp"
#include "../components/mixer/LevelMeterScale.hpp"
#include "../components/mixer/RoutingSyncHelper.hpp"
#include "../components/tracks/TrackControlsPolicy.hpp"
#include "../themes/ActiveTheme.hpp"
#include "../themes/FontManager.hpp"
#include "../utils/SelectionPolicy.hpp"
#include "PinnedSectionDivider.hpp"
#include "PinnedSectionPolicy.hpp"
#include "components/chain/PluginDrop.hpp"
#include "components/chain/custom_ui/DeviceTelemetrySources.hpp"
#include "core/ChainNodePath.hpp"
#include "core/Config.hpp"
#include "core/DeviceStateCommands.hpp"
#include "core/SelectionManager.hpp"
#include "core/StringTable.hpp"
#include "core/TechnicalText.hpp"
#include "core/TrackAvailability.hpp"
#include "core/TrackCommands.hpp"
#include "core/TrackPropertyCommands.hpp"
#include "core/TrackShade.hpp"
#include "core/UndoManager.hpp"
#include "core/ViewModeController.hpp"
#include "ui/components/tracks/TrackDecorationPaint.hpp"

namespace magda {

namespace {
// I/O fields: two rows of the arrangement's field style, a touch shorter than its 24px.
constexpr int kIoFieldHeight = 22;
constexpr int kIoGap = 4;
}  // namespace

namespace {

constexpr const char* kOscilloscopeId = "oscilloscope";
constexpr const char* kSpectrumId = "spectrumanalyzer";

/// The device the engine renders for this track's mixer-analysis slot (#2585).
std::shared_ptr<daw::audio::MagdaDevice> renderedAnalyser(TrackId trackId, const char* pluginId) {
    auto& tracks = TrackManager::getInstance();
    const auto deviceId = tracks.findMixerAnalysisDevice(trackId, pluginId);
    auto* engine = tracks.getAudioEngine();
    if (deviceId == INVALID_DEVICE_ID || engine == nullptr)
        return {};

    return engine->renderedDevice(ChainNodePath::mixerAnalysisDevice(trackId, deviceId));
}

/// Patch the analyser's own document, which is what persists its settings and
/// what the device is rebuilt from (#2663).
void editAnalyserSettings(TrackId trackId, const char* pluginId,
                          const juce::NamedValueSet& settings) {
    const auto deviceId = TrackManager::getInstance().findMixerAnalysisDevice(trackId, pluginId);
    if (deviceId != INVALID_DEVICE_ID)
        writeDeviceSettings(ChainNodePath::mixerAnalysisDevice(trackId, deviceId), settings);
}

}  // namespace

// "Add Send" row — "Add Send" label on the left, square "+" on the right
// aligned with the existing send rows' delete (x) button. Whole row is one
// button; click anywhere fires the destination picker.
class AddSendButton : public juce::Button {
  public:
    AddSendButton() : juce::Button("AddSend") {
        setMouseCursor(juce::MouseCursor::PointingHandCursor);
        setTooltip(tr("tracks.add_send.tooltip"));
    }

    void paintButton(juce::Graphics& g, bool isHighlighted, bool isDown) override {
        // A track already at the aux limit cannot take another send. Faded
        // rather than only inert, because a button that looks pressable and
        // does nothing is worse than one that says why.
        const auto opacity = isEnabled() ? 1.0f : 0.35f;

        const auto box = getLocalBounds().toFloat().reduced(0.5f);
        auto fill = ActiveTheme::getColour(ActiveTheme::SURFACE);
        if (isDown)
            fill = fill.darker(0.2f);
        else if (isHighlighted)
            fill = fill.brighter(0.1f);
        g.setColour(fill.withMultipliedAlpha(opacity));
        g.fillRoundedRectangle(box, 4.0f);
        g.setColour(ActiveTheme::getColour(ActiveTheme::BORDER).withMultipliedAlpha(opacity));
        g.drawRoundedRectangle(box, 4.0f, 1.0f);

        auto bounds = getLocalBounds();
        constexpr int plusWidth = 16;  // matches send row's delete button width
        const auto plusRect = bounds.removeFromRight(plusWidth);
        g.setColour(
            ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY).withMultipliedAlpha(opacity));
        g.setFont(FontManager::getInstance().getUIFont(10.0f));
        g.drawText("Add Send", bounds.reduced(6, 0), juce::Justification::centredLeft);
        g.setFont(FontManager::getInstance().getUIFont(11.0f));
        g.drawText("+", plusRect, juce::Justification::centred);
    }
};

// dB conversion helpers
namespace {
constexpr float MIN_DB = level_meter_scale::minDb;
constexpr float MAX_DB = level_meter_scale::maxDb;
constexpr int DEFAULT_CHANNEL_WIDTH = 100;
constexpr int MIN_CHANNEL_WIDTH = 80;
constexpr int MAX_CHANNEL_WIDTH = 180;
constexpr int GROUP_STRIP_HEIGHT = 6;  // Over a group's children. At most the 6px head inset.

// Convert linear gain (0-1) to dB
float gainToDb(float gain) {
    return level_meter_scale::gainToDb(gain);
}

// Convert dB to linear gain
float dbToGain(float db) {
    if (db <= MIN_DB)
        return 0.0f;
    return std::pow(10.0f, db / 20.0f);
}

// Convert dB to normalized meter position (0-1) with power curve
// Used consistently for meters, labels, and faders across the app
float dbToMeterPos(float db) {
    return level_meter_scale::dbToMeterPos(db);
}

// Convert meter position back to dB (inverse of dbToMeterPos)
float meterPosToDb(float pos) {
    return level_meter_scale::meterPosToDb(pos);
}

// Multi-track edit fan-out: when a non-master strip is part of a
// multi-selection, every selected track receives the same edit. Otherwise
// only the clicked track is touched. Master is always single-track.
std::vector<TrackId> getMultiEditTargets(TrackId clickedId, bool isMaster) {
    auto& sel = SelectionManager::getInstance();
    if (!isMaster && sel.isTrackSelected(clickedId) && sel.getSelectedTrackCount() > 1) {
        std::vector<TrackId> targets;
        for (auto tid : sel.getSelectedTracks())
            if (!TrackDecorations::getInstance().isLocked(tid))
                targets.push_back(tid);
        return targets;
    }
    return {clickedId};
}

bool canEnterGroup(TrackId trackId, TrackId groupId) {
    auto& tm = TrackManager::getInstance();
    const auto* track = tm.getTrack(trackId);
    const auto* group = tm.getTrack(groupId);
    if (track == nullptr || group == nullptr || !group->isGroup() || !track->canJoinGroup() ||
        trackId == groupId)
        return false;
    return !std::ranges::contains(tm.getAllDescendants(trackId), groupId);
}

/** @brief The dragged strip, or the whole selection when it is part of one. */
std::vector<TrackId> stripsToMove(TrackId draggedId) {
    auto& selection = SelectionManager::getInstance();
    if (!selection.isTrackSelected(draggedId) || selection.getSelectedTrackCount() < 2)
        return {draggedId};

    auto& tm = TrackManager::getInstance();
    std::vector<TrackId> moving;
    for (const auto& track : tm.getTracks()) {
        const auto traits = traitsOf(track.type);
        if (!selection.isTrackSelected(track.id) || track.type == TrackType::Chord ||
            traits.sitsBesideMaster || traits.isDeviceOwned)
            continue;

        // A selected ancestor brings this one along.
        bool ancestorMoves = false;
        for (auto id = track.parentId; id != INVALID_TRACK_ID && !ancestorMoves;) {
            ancestorMoves = selection.isTrackSelected(id);
            const auto* parent = tm.getTrack(id);
            id = parent != nullptr ? parent->parentId : INVALID_TRACK_ID;
        }
        if (!ancestorMoves)
            moving.push_back(track.id);
    }
    return moving;
}

class StripDropLine : public juce::Component {
  public:
    StripDropLine() {
        setInterceptsMouseClicks(false, false);
    }
    void paint(juce::Graphics& g) override {
        g.fillAll(ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY));
    }
};

int clampMixerChannelWidth(TrackId trackId, int width) {
    const auto* track = TrackManager::getInstance().getTrack(trackId);
    return track != nullptr && track->isSeparator()
               ? juce::jlimit(TrackSeparatorView::WIDTH, TrackSeparatorView::MAX_WIDTH, width)
               : juce::jlimit(MIN_CHANNEL_WIDTH, MAX_CHANNEL_WIDTH, width);
}

int effectiveMixerChannelWidth(TrackId trackId) {
    const auto& metrics = MixerMetrics::getInstance();
    if (auto* track = TrackManager::getInstance().getTrack(trackId)) {
        if (track->mixerChannelWidth > 0)
            return clampMixerChannelWidth(trackId, track->mixerChannelWidth);
        if (track->isSeparator())
            return TrackSeparatorView::WIDTH;
    }
    return juce::jlimit(MIN_CHANNEL_WIDTH, MAX_CHANNEL_WIDTH,
                        metrics.channelWidth > 0 ? metrics.channelWidth : DEFAULT_CHANNEL_WIDTH);
}

int effectiveMixerFaderTopInset(TrackId trackId) {
    if (auto* track = TrackManager::getInstance().getTrack(trackId))
        return juce::jlimit(MixerMetrics::minFaderTopInset, MixerMetrics::maxFaderTopInset,
                            track->mixerFaderTopInset);
    return MixerMetrics::minFaderTopInset;
}

int storedMixerChannelWidth(TrackId trackId) {
    if (auto* track = TrackManager::getInstance().getTrack(trackId))
        return track->mixerChannelWidth;
    return 0;
}

int storedMixerFaderTopInset(TrackId trackId) {
    if (auto* track = TrackManager::getInstance().getTrack(trackId))
        return track->mixerFaderTopInset;
    return 0;
}

}  // namespace

// Use shared LevelMeter component (extracted to components/mixer/LevelMeter.hpp)
// MixerView::ChannelStrip::LevelMeter is declared as a forward in MixerView.hpp,
// so we alias it here to the shared component.
class MixerView::ChannelStrip::LevelMeter : public magda::LevelMeter {
  public:
    using magda::LevelMeter::LevelMeter;
};

// Send area resize handle (horizontal, between sends viewport and fader)
class MixerView::ChannelStrip::SendResizeHandle : public juce::Component,
                                                  public juce::SettableTooltipClient {
  public:
    SendResizeHandle() {
        setMouseCursor(juce::MouseCursor::UpDownResizeCursor);
        setTooltip(tr("mixer.fader_height.tooltip"));
    }

    void paint(juce::Graphics& g) override {
        // Single subtle line, highlights on hover
        g.setColour(isHovering_ ? ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY)
                                : ActiveTheme::getColour(ActiveTheme::SEPARATOR));
        int y = getHeight() / 2;
        g.fillRect(4, y, getWidth() - 8, 2);
    }

    void mouseEnter(const juce::MouseEvent& /*event*/) override {
        isHovering_ = true;
        repaint();
    }

    void mouseExit(const juce::MouseEvent& /*event*/) override {
        isHovering_ = false;
        repaint();
    }

    void mouseDown(const juce::MouseEvent& event) override {
        isDragging_ = true;
        dragStartY_ = event.getScreenY();
        lastMods_ = event.mods;
    }

    void mouseDrag(const juce::MouseEvent& event) override {
        if (!isDragging_ || !onResize)
            return;
        int deltaY = event.getScreenY() - dragStartY_;
        lastMods_ = event.mods;
        onResize(deltaY, event.mods);
    }

    void mouseUp(const juce::MouseEvent& event) override {
        isDragging_ = false;
        isHovering_ = false;
        if (onResizeEnd)
            onResizeEnd(event.mods);
        repaint();
    }

    void mouseDoubleClick(const juce::MouseEvent& event) override {
        if (onReset)
            onReset(event.mods);
    }

    std::function<void(int deltaY, const juce::ModifierKeys& mods)> onResize;
    std::function<void(const juce::ModifierKeys& mods)> onResizeEnd;
    std::function<void(const juce::ModifierKeys& mods)> onReset;

  private:
    bool isHovering_ = false;
    bool isDragging_ = false;
    juce::ModifierKeys lastMods_;
    int dragStartY_ = 0;
};

// dB scale component — draws tick marks and dB labels, resizes with fader area
class MixerView::ChannelStrip::DbScale : public juce::Component {
  public:
    DbScale() {
        setInterceptsMouseClicks(false, false);
    }

    void paint(juce::Graphics& g) override {
        auto bounds = getLocalBounds();
        if (bounds.isEmpty())
            return;

        const auto& metrics = MixerMetrics::getInstance();

        const float dbValues[] = {6.0f,   3.0f,   0.0f,   -3.0f,  -6.0f,
                                  -12.0f, -18.0f, -24.0f, -36.0f, -48.0f};

        // The scale sits to the right of the meter and spans the same vertical
        // travel — labels can overflow above/below by half a line.
        float paddingTop = metrics.labelTextHeight / 2.0f + 1.0f;
        float paddingBottom = metrics.labelTextHeight / 2.0f;
        float top = paddingTop;
        float height = static_cast<float>(bounds.getHeight()) - paddingTop - paddingBottom;
        auto totalWidth = static_cast<float>(bounds.getWidth());

        const float tickShort = metrics.tickWidth();  // regular tick: ~5px
        const float tickLong = tickShort * 1.8f;      // 0 dB tick is noticeably longer
        const float labelLeftPad = tickLong + 2.0f;   // labels start past the longest tick
        const float labelWidth = totalWidth - labelLeftPad;

        const juce::Font baseFont = FontManager::getInstance().getUIFont(metrics.labelFontSize);
        const juce::Font boldFont = baseFont.boldened();

        float minSpacing = metrics.labelTextHeight + 2.0f;
        float lastDrawnY = -1000.0f;

        for (float db : dbValues) {
            float faderPos = dbToMeterPos(db);
            float y = top + height * (1.0f - faderPos);

            if (std::abs(y - lastDrawnY) < minSpacing)
                continue;
            lastDrawnY = y;

            const bool isZero = std::abs(db) < 0.01f;
            float tickHeight = metrics.tickHeight();
            float tickW = isZero ? tickLong : tickShort;

            g.setColour(
                ActiveTheme::getColour(isZero ? ActiveTheme::TEXT_PRIMARY : ActiveTheme::BORDER));
            g.fillRect(0.0f, y - tickHeight / 2.0f, tickW, tickHeight);

            juce::String labelText;
            int dbInt = static_cast<int>(db);
            if (db <= MIN_DB) {
                labelText = juce::String::charToString(0x221E);
            } else {
                labelText = juce::String(std::abs(dbInt));
            }

            g.setFont(isZero ? boldFont : baseFont);
            g.setColour(ActiveTheme::getColour(isZero ? ActiveTheme::TEXT_PRIMARY
                                                      : ActiveTheme::TEXT_SECONDARY));

            float textHeight = metrics.labelTextHeight;
            float textY = y - textHeight / 2.0f;
            g.drawText(labelText, static_cast<int>(labelLeftPad), static_cast<int>(textY),
                       static_cast<int>(labelWidth), static_cast<int>(textHeight),
                       juce::Justification::centredLeft, false);
        }
    }
};

// Channel strip implementation
MixerView::ChannelStrip::ChannelStrip(const TrackInfo& track, AudioEngine* audioEngine,
                                      bool isMaster)
    : trackId_(track.id),
      trackType_(track.type),
      isMaster_(isMaster),
      isChildTrack_(track.hasParent()),
      trackColour_(track.colour),
      trackName_(track.name),
      audioEngine_(audioEngine) {
    setOpaque(true);
    addChildComponent(miniChain_);
    miniChain_.onHeightChanged = [this]() {
        if (auto* parent = findParentComponentOfClass<MixerView>())
            parent->relayoutAllStrips();
    };
    setupControls();
    updateFromTrack(track, true);
}

MixerView::ChannelStrip::~ChannelStrip() = default;

int MixerView::ChannelStrip::preferredChannelWidth() const {
    return effectiveMixerChannelWidth(trackId_);
}

int MixerView::ChannelStrip::faderTopInset() const {
    return effectiveMixerFaderTopInset(trackId_);
}

void MixerView::ChannelStrip::updateFromTrack(const TrackInfo& track, bool syncMiniChain) {
    bool wasChild = isChildTrack_;
    isChildTrack_ = track.hasParent();
    bool colourChanged = trackColour_ != track.colour;
    trackColour_ = track.colour;
    trackName_ = track.name;
    if (isChildTrack_ != wasChild || colourChanged) {
        applyLabelColour();
        repaint();
    }

    bool renamed = false;
    if (trackLabel) {
        const auto name = isMaster_ ? magda::technicalText(magda::TechnicalTextToken::Master)
                                    : juce::String(track.name);
        renamed = trackLabel->getText() != name;
        trackLabel->setText(name, juce::dontSendNotification);
    }
    if (roleIcon_) {
        const bool hadRole = roleIcon_->hasRole();
        roleIcon_->setTrack(track.id, track.role);
        // A set icon sits against the name, so a new name moves it too.
        if (hadRole != roleIcon_->hasRole() || (renamed && roleIcon_->hasRole()))
            resized();
    }

    auto& tracks = TrackManager::getInstance();
    if (const bool disabled = !tracks.isTrackEnabled(track.id); disabled != trackDisabled_) {
        trackDisabled_ = disabled;
        repaint();
    }
    unavailable_ = unavailableDevicesText(tracks.getUnavailableDeviceNames(track.id));
    if (volumeSlider && !volumeSlider->isBeingDragged()) {
        float db = gainToDb(track.volume);
        float faderPos = dbToMeterPos(db);
        volumeSlider->setValue(faderPos, juce::dontSendNotification);
    }
    if (panSlider && !panSlider->isBeingDragged()) {
        panSlider->setValue(track.pan, juce::dontSendNotification);
    }
    if (muteButton) {
        muteButton->setToggleState(track.muted, juce::dontSendNotification);
    }
    if (chordSpeakerButton) {
        chordSpeakerButton->refresh();
    }
    if (soloButton) {
        soloButton->setToggleState(track.soloed, juce::dontSendNotification);
    }
    if (recordButton) {
        recordButton->setToggleState(track.recordArmed, juce::dontSendNotification);
    }
    if (monitorButton) {
        monitorButton->refresh();
    }

    // Sync mini FX chain rows only when the device list may have changed. Mixer
    // property updates are frequent and should not rebuild chain signatures.
    if (syncMiniChain && !isMaster_)
        miniChain_.sync(track, audioEngine_);

    // Sync send slots
    if (!isMaster_) {
        bool sendsCountChanged = sendSlots_.size() != track.sends.size();
        if (sendsCountChanged) {
            rebuildSendSlots(track.sends);
        } else {
            // Update existing slots in-place
            for (size_t i = 0; i < sendSlots_.size(); ++i) {
                auto& slot = sendSlots_[i];
                const auto& send = track.sends[i];
                if (slot->levelLabel && !slot->levelLabel->isDragging())
                    setSendLevelLabelValue(*slot->levelLabel, send.level);
                // Update dest name
                if (slot->nameLabel && send.destTrackId != INVALID_TRACK_ID) {
                    if (auto* destTrack = TrackManager::getInstance().getTrack(send.destTrackId))
                        slot->nameLabel->setText(destTrack->name, juce::dontSendNotification);
                }
            }
        }

        // Sync routing selectors from current track state
        if (audioEngine_ && audioInSelector && audioOutSelector && midiInSelector &&
            midiOutSelector) {
            RoutingSyncHelper::syncSelectorsFromTrack(
                track, audioInSelector.get(), midiInSelector.get(), audioOutSelector.get(),
                midiOutSelector.get(), audioEngine_->getAudioIO(), trackId_, outputTrackMapping_,
                midiOutputTrackMapping_, &inputTrackMapping_, &inputChannelMapping_,
                &midiInputTrackMapping_, &outputChannelMapping_);
        }
    }

    applyDecorations();
    repaint();
}

/// A lock leaves the controls in view but takes no input; selection and menus still work.
void MixerView::ChannelStrip::applyDecorations() {
    if (trackLabel)
        trackLabel->setTooltip(track_decoration::tooltipWith(unavailable_, trackId_));
    const bool locked = !isMaster_ && TrackDecorations::getInstance().isLocked(trackId_);

    std::vector<juce::Component*> controls{
        panSlider.get(),          volumeSlider.get(),    muteButton.get(),
        chordSpeakerButton.get(), soloButton.get(),      recordButton.get(),
        monitorButton.get(),      audioInSelector.get(), audioOutSelector.get(),
        midiInSelector.get(),     midiOutSelector.get(), addSendButton_.get(),
    };
    for (auto& slot : sendSlots_) {
        controls.push_back(slot->levelLabel.get());
        controls.push_back(slot->removeButton.get());
    }
    for (auto* control : controls) {
        if (control == nullptr)
            continue;
        control->setInterceptsMouseClicks(!locked, !locked);
        control->setAlpha(locked ? track_decoration::kLockedAlpha : 1.0f);
    }

    const int badges = track_decoration::badgesWidth(
        isMaster_ ? std::vector<TrackDecoration>{} : TrackDecorations::getInstance().on(trackId_),
        locked);
    if (badges != badgeArea_.getWidth())
        resized();
}

void MixerView::ChannelStrip::setupControls() {
    // Track label
    trackLabel = std::make_unique<juce::Label>();
    trackLabel->setText(isMaster_ ? magda::technicalText(magda::TechnicalTextToken::Master)
                                  : trackName_,
                        juce::dontSendNotification);
    trackLabel->setJustificationType(juce::Justification::centred);
    trackLabel->setColour(juce::Label::textColourId,
                          ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY));
    trackLabel->setColour(juce::Label::backgroundColourId, juce::Colours::transparentBlack);
    trackLabel->setFont(FontManager::getInstance().getUIFont(10.0f));
    trackLabel->setInterceptsMouseClicks(false, false);
    addAndMakeVisible(*trackLabel);
    if (!isMaster_ && trackType_ != TrackType::Chord) {
        roleIcon_ = std::make_unique<TrackRoleIcon>();
        addAndMakeVisible(*roleIcon_);
    }

    // Pan slider (horizontal TextSlider)
    panSlider = std::make_unique<daw::ui::TextSlider>(daw::ui::TextSlider::Format::Pan);
    panSlider->setOrientation(daw::ui::TextSlider::Orientation::Horizontal);
    panSlider->setRange(-1.0, 1.0, 0.01);
    panSlider->setValue(0.0, juce::dontSendNotification);
    panSlider->setTooltip(tr("tracks.pan.tooltip"));
    panSlider->setFont(FontManager::getInstance().getUIFont(10.0f));
    panSlider->onValueChanged = [this](double val) {
        auto& sel = SelectionManager::getInstance();
        const bool multi =
            !isMaster_ && sel.isTrackSelected(trackId_) && sel.getSelectedTrackCount() > 1;
        if (multi) {
            if (multiTrackBasePans_.empty()) {
                auto& tm = TrackManager::getInstance();
                for (auto tid : sel.getSelectedTracks())
                    if (auto* t = tm.getTrack(tid);
                        t != nullptr && !TrackDecorations::getInstance().isLocked(tid))
                        multiTrackBasePans_[tid] = t->pan;
                multiTrackDragStartPan_ = val;
            }
            const double delta = val - multiTrackDragStartPan_;
            for (auto& [tid, basePan] : multiTrackBasePans_) {
                float newPan = juce::jlimit(-1.0f, 1.0f, static_cast<float>(basePan + delta));
                UndoManager::getInstance().executeCommand(
                    std::make_unique<SetTrackPanCommand>(tid, newPan));
            }
        } else {
            UndoManager::getInstance().executeCommand(
                std::make_unique<SetTrackPanCommand>(trackId_, static_cast<float>(val)));
        }
    };
    panSlider->onDragEnd = [this]() { multiTrackBasePans_.clear(); };
    if (!isMaster_) {
        AutomationTarget panTarget;
        panTarget.kind = ControlTarget::Kind::TrackPan;
        panTarget.devicePath = magda::ChainNodePath::trackLevel(trackId_);
        panSlider->setAutomationTarget(panTarget);
    }
    addAndMakeVisible(*panSlider);

    // Level meter
    levelMeter = std::make_unique<LevelMeter>();
    addAndMakeVisible(*levelMeter);

    // dB scale (ticks + labels between fader and meter)
    dbScale_ = std::make_unique<DbScale>();
    addAndMakeVisible(*dbScale_);

    // Peak / fader-value readout above the fader (replaces the old "-inf"
    // slot). Mono font keeps the digits in a tabular grid so they don't
    // shift sideways as the value changes.
    peakLabel = std::make_unique<ClickableLabel>();
    peakLabel->setText("-inf", juce::dontSendNotification);
    peakLabel->setJustificationType(juce::Justification::centred);
    peakLabel->setColour(juce::Label::textColourId,
                         ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY));
    peakLabel->setFont(FontManager::getInstance().getMonoFont(10.0f));
    peakLabel->setTooltip("Click to reset peak");
    peakLabel->onClick = [this]() { resetPeak(); };
    addAndMakeVisible(*peakLabel);

    // Volume slider (vertical TextSlider, 0-1 range with power curve mapping)
    volumeSlider = std::make_unique<daw::ui::TextSlider>(daw::ui::TextSlider::Format::Decibels);
    volumeSlider->setOrientation(daw::ui::TextSlider::Orientation::Vertical);
    volumeSlider->setRange(0.0, 1.0, 0.001);
    volumeSlider->setValue(dbToMeterPos(0.0f), juce::dontSendNotification);  // 0 dB
    volumeSlider->setFont(FontManager::getInstance().getUIFont(9.0f));
    // Display dB text via custom formatter
    volumeSlider->setValueFormatter([](double pos) -> juce::String {
        float db = meterPosToDb(static_cast<float>(pos));
        if (db <= MIN_DB)
            return "-inf";
        if (std::abs(db) < 0.05f)
            db = 0.0f;
        return {db, 1};
    });
    // Parse typed dB input
    volumeSlider->setValueParser([](const juce::String& text) -> double {
        auto t = text.trim();
        if (t.endsWithIgnoreCase("db"))
            t = t.dropLastCharacters(2).trim();
        if (t.equalsIgnoreCase("-inf") || t.equalsIgnoreCase("inf"))
            return 0.0;
        float db = t.getFloatValue();
        return static_cast<double>(dbToMeterPos(db));
    });
    volumeSlider->onValueChanged = [this](double pos) {
        const float currentDb = meterPosToDb(static_cast<float>(pos));
        const float currentGain = dbToGain(currentDb);

        auto& sel = SelectionManager::getInstance();
        const bool multi =
            !isMaster_ && sel.isTrackSelected(trackId_) && sel.getSelectedTrackCount() > 1;
        if (multi) {
            if (multiTrackBaseVolumes_.empty()) {
                auto& tm = TrackManager::getInstance();
                for (auto tid : sel.getSelectedTracks())
                    if (auto* t = tm.getTrack(tid);
                        t != nullptr && !TrackDecorations::getInstance().isLocked(tid))
                        multiTrackBaseVolumes_[tid] = t->volume;
                multiTrackDragStartDb_ = currentDb;
            }
            const double deltaDb = currentDb - multiTrackDragStartDb_;
            for (auto& [tid, baseVol] : multiTrackBaseVolumes_) {
                float baseDb = gainToDb(baseVol);
                float newDb = juce::jlimit(MIN_DB, MAX_DB, static_cast<float>(baseDb + deltaDb));
                float newGain = dbToGain(newDb);
                UndoManager::getInstance().executeCommand(
                    std::make_unique<SetTrackVolumeCommand>(tid, newGain));
            }
        } else {
            UndoManager::getInstance().executeCommand(
                std::make_unique<SetTrackVolumeCommand>(trackId_, currentGain));
        }
    };
    volumeSlider->onDragEnd = [this]() { multiTrackBaseVolumes_.clear(); };
    // Suppress the inner dB text — the readout is shown above the fader by
    // peakLabel, and the slider itself only paints the thumb on top of the
    // LevelMeter that shares its bounds.
    volumeSlider->setShowText(false);
    volumeSlider->setTooltip(tr("tracks.volume.tooltip"));
    if (!isMaster_) {
        AutomationTarget volTarget;
        volTarget.kind = ControlTarget::Kind::TrackVolume;
        volTarget.devicePath = magda::ChainNodePath::trackLevel(trackId_);
        volumeSlider->setAutomationTarget(volTarget);
    }
    addAndMakeVisible(*volumeSlider);

    // Mute speaker toggle, matching the track header and inspector controls.
    muteButton = std::make_unique<magda::SvgButton>(
        "mute", BinaryData::master_on_svg, BinaryData::master_on_svgSize,
        BinaryData::master_off_svg, BinaryData::master_off_svgSize);
    configureMasterSpeakerButton(*muteButton);
    muteButton->setTooltip(tr("tracks.mute.tooltip"));
    muteButton->onClick = [this]() {
        const bool newState = muteButton->getToggleState();
        for (auto tid : getMultiEditTargets(trackId_, isMaster_))
            UndoManager::getInstance().executeCommand(
                std::make_unique<SetTrackMuteCommand>(tid, newState));
    };
    addAndMakeVisible(*muteButton);

    // Chord-track audition: the same 3-state control (Silent / Audible / Solo) as
    // the chord track header, folding mute / solo / monitor into one chord glyph.
    chordSpeakerButton = std::make_unique<magda::ChordAuditionControl>();
    chordSpeakerButton->getTrackId = [this]() { return trackId_; };
    addChildComponent(*chordSpeakerButton);

    // Solo target toggle, matching the track header.
    soloButton =
        std::make_unique<magda::SvgButton>("solo", BinaryData::solo_svg, BinaryData::solo_svgSize);
    configureSoloButton(*soloButton);
    soloButton->setTooltip(tr("tracks.solo.tooltip"));
    soloButton->onClick = [this]() {
        const bool newState = soloButton->getToggleState();
        for (auto tid : getMultiEditTargets(trackId_, isMaster_))
            UndoManager::getInstance().executeCommand(
                std::make_unique<SetTrackSoloCommand>(tid, newState));
    };
    addAndMakeVisible(*soloButton);

    // Record arm button (not on master)
    if (!isMaster_) {
        recordButton = std::make_unique<magda::SvgButton>("record", BinaryData::track_record_svg,
                                                          BinaryData::track_record_svgSize);
        configureRecordArmButton(*recordButton);
        recordButton->setIconPadding(5.0f);
        recordButton->setTooltip(tr("tracks.record.tooltip"));
        recordButton->onClick = [this]() {
            const bool armed = recordButton->getToggleState();
            for (auto tid : getMultiEditTargets(trackId_, isMaster_))
                TrackManager::getInstance().setTrackRecordArmed(tid, armed);
        };
        addAndMakeVisible(*recordButton);

        // Input-monitor: 3-state control (Off / In / Auto). Off = grey glyph, In =
        // green chip, Auto = blue chip. Left-click cycles, right-click opens a menu.
        // A change applies to the whole multi-track edit set.
        monitorButton = std::make_unique<magda::MonitorControl>();
        monitorButton->getTrackId = [this]() { return trackId_; };
        monitorButton->getTargets = [this]() { return getMultiEditTargets(trackId_, isMaster_); };
        addAndMakeVisible(*monitorButton);

        // Send viewport (scrollable container for send slots)
        sendContainer_ = std::make_unique<juce::Component>();
        sendViewport_ = std::make_unique<juce::Viewport>();
        sendViewport_->setViewedComponent(sendContainer_.get(), false);
        sendViewport_->setScrollBarsShown(false, false, true, false);  // hidden but scrollable
        addAndMakeVisible(*sendViewport_);

        // "+ Add Send" button — visible whenever the Sends pane is on, sits
        // below any existing send rows. Shares the destination picker with
        // the strip's right-click "Add Send" submenu.
        addSendButton_ = std::make_unique<AddSendButton>();
        addSendButton_->onClick = [this]() { showAddSendMenu(); };
        addSendButton_->setVisible(false);
        addAndMakeVisible(*addSendButton_);

        // Mini Oscilloscope / Spectrum — rendered in compact mode, pointer to
        // the live plugin is wired by refreshMiniAnalyzers(). The chevron reveals
        // their controls stacked beneath; the strip relayouts taller to fit.
        auto relayoutOnExpand = [this]() {
            if (auto* parent = findParentComponentOfClass<MixerView>())
                parent->relayoutAllStrips();
        };
        miniOscilloscopeUI_ = std::make_unique<daw::ui::OscilloscopeUI>();
        miniOscilloscopeUI_->setCompact(true);
        miniOscilloscopeUI_->setPersistGlobalDefaults(false);
        miniOscilloscopeUI_->setVisible(false);
        miniOscilloscopeUI_->onControlsExpandedChanged = relayoutOnExpand;
        addAndMakeVisible(*miniOscilloscopeUI_);

        miniSpectrumUI_ = std::make_unique<daw::ui::SpectrumAnalyzerUI>();
        miniSpectrumUI_->setCompact(true);
        miniSpectrumUI_->setTrackId(trackId_);  // masking overlay (shown when popped out)
        miniSpectrumUI_->setPersistGlobalDefaults(false);
        miniSpectrumUI_->setVisible(false);
        miniSpectrumUI_->onControlsExpandedChanged = relayoutOnExpand;
        addAndMakeVisible(*miniSpectrumUI_);

        // Resize handle (thin horizontal bar above the fader). Controls
        // faderTopInset — drag down shrinks the fader, drag up grows it. Sends
        // auto-size to their slot count and are not user-resizable.
        sendResizeHandle_ = std::make_unique<SendResizeHandle>();
        sendResizeHandle_->onResize = [this](int deltaY, const juce::ModifierKeys& mods) {
            auto& metrics = MixerMetrics::getInstance();
            // Max inset: clamp so the fader region keeps at least 120px.
            int fixedHeight =
                38                        // colour bar + label
                + metrics.controlSpacing  // spacing after label
                + 2                       // gap before handle
                + 6                       // resize handle
                + 120                     // minimum fader region
                + 24                      // pan + gaps
                + metrics.buttonSize      // M/S row
                + (Config::getInstance().getMixerShowMonitor() ? metrics.buttonSize + 2
                                                               : 0)  // R/Mon row
                +
                (Config::getInstance().getMixerShowRouting() ? 2 * (kIoFieldHeight + kIoGap) : 0) +
                MainViewScrollContainer::SLIM_BAR_HEIGHT  // foot
                + metrics.channelPadding * 2;             // top+bottom padding
            // Sends viewport also eats vertical space when visible.
            int sendsHeight = 0;
            if (Config::getInstance().getMixerShowSends()) {
                for (size_t i = 0; i < sendSlots_.size(); ++i)
                    sendsHeight += 18 + 1;
            }
            int maxInset =
                juce::jmax(MixerMetrics::minFaderTopInset, getHeight() - fixedHeight - sendsHeight);
            const int limit = juce::jmin(maxInset, MixerMetrics::maxFaderTopInset);
            const bool sameValue = mods.isAltDown();
            if (faderHeightResizeTargets_.empty()) {
                if (sameValue) {
                    if (auto* parent = findParentComponentOfClass<MixerView>())
                        faderHeightResizeTargets_ = parent->getLayoutEditTargets(trackId_, true);
                    else
                        faderHeightResizeTargets_ = {trackId_};
                } else {
                    faderHeightResizeTargets_ = getMultiEditTargets(trackId_, isMaster_);
                }

                faderHeightResizeClickedStartInset_ = faderTopInset();
                faderHeightResizeStartValues_.clear();
                faderHeightResizeStartEffective_.clear();
                for (auto tid : faderHeightResizeTargets_) {
                    faderHeightResizeStartValues_[tid] = storedMixerFaderTopInset(tid);
                    faderHeightResizeStartEffective_[tid] = effectiveMixerFaderTopInset(tid);
                }
            }

            const int sameInset = juce::jlimit(MixerMetrics::minFaderTopInset, limit,
                                               faderHeightResizeClickedStartInset_ + deltaY);
            auto& tm = TrackManager::getInstance();
            for (auto tid : faderHeightResizeTargets_) {
                const int baseInset = sameValue ? faderHeightResizeClickedStartInset_
                                                : faderHeightResizeStartEffective_[tid];
                const int newInset =
                    juce::jlimit(MixerMetrics::minFaderTopInset, limit, baseInset + deltaY);
                tm.setTrackMixerFaderTopInset(tid, sameValue ? sameInset : newInset);
            }
            if (!faderHeightResizeTargets_.empty()) {
                if (onSendAreaResized)
                    onSendAreaResized();
            }
        };
        sendResizeHandle_->onResizeEnd = [this](const juce::ModifierKeys&) {
            std::vector<std::unique_ptr<UndoableCommand>> commands;
            for (auto tid : faderHeightResizeTargets_) {
                const auto oldIt = faderHeightResizeStartValues_.find(tid);
                if (oldIt == faderHeightResizeStartValues_.end())
                    continue;
                const int oldInset = oldIt->second;
                const int newInset = storedMixerFaderTopInset(tid);
                if (oldInset != newInset) {
                    commands.push_back(std::make_unique<SetTrackMixerFaderTopInsetCommand>(
                        tid, oldInset, newInset));
                }
            }

            faderHeightResizeTargets_.clear();
            faderHeightResizeStartValues_.clear();
            faderHeightResizeStartEffective_.clear();

            if (auto* parent = findParentComponentOfClass<MixerView>())
                parent->executeMixerLayoutCommands("Resize Mixer Fader Height",
                                                   std::move(commands));
        };
        sendResizeHandle_->onReset = [this](const juce::ModifierKeys& mods) {
            auto targets = mods.isAltDown() ? std::vector<TrackId>{}
                                            : getMultiEditTargets(trackId_, isMaster_);
            if (mods.isAltDown()) {
                if (auto* parent = findParentComponentOfClass<MixerView>())
                    targets = parent->getLayoutEditTargets(trackId_, true);
                else
                    targets = {trackId_};
            }
            std::vector<std::unique_ptr<UndoableCommand>> commands;
            for (auto tid : targets) {
                const int oldInset = storedMixerFaderTopInset(tid);
                if (oldInset != 0) {
                    commands.push_back(
                        std::make_unique<SetTrackMixerFaderTopInsetCommand>(tid, oldInset, 0));
                }
            }
            if (auto* parent = findParentComponentOfClass<MixerView>())
                parent->executeMixerLayoutCommands("Reset Mixer Fader Height", std::move(commands));
            if (onSendAreaResized)
                onSendAreaResized();
        };
        addAndMakeVisible(*sendResizeHandle_);

        // Audio/MIDI routing selectors (toggle + dropdown, not on master)
        audioInSelector = std::make_unique<RoutingSelector>(RoutingSelector::Type::AudioIn);
        addAndMakeVisible(*audioInSelector);

        audioOutSelector = std::make_unique<RoutingSelector>(RoutingSelector::Type::AudioOut);
        addAndMakeVisible(*audioOutSelector);

        midiInSelector = std::make_unique<RoutingSelector>(RoutingSelector::Type::MidiIn);
        addAndMakeVisible(*midiInSelector);

        midiOutSelector = std::make_unique<RoutingSelector>(RoutingSelector::Type::MidiOut);
        addAndMakeVisible(*midiOutSelector);

        // The arrangement's I/O field look.
        for (auto* selector : {audioInSelector.get(), audioOutSelector.get(), midiInSelector.get(),
                               midiOutSelector.get()})
            selector->setFieldStyle(true);

        // Populate routing options from real data and wire callbacks
        if (audioEngine_) {
            const auto* hardware = audioEngine_->getAudioIO();

            audioInSelector->meterInputsFrom(audioEngine_->getAudioIO());
            RoutingSyncHelper::populateAudioInputOptions(
                audioInSelector.get(), RoutingSyncHelper::openDirection(hardware, true), trackId_,
                &inputTrackMapping_, &inputChannelMapping_);
            RoutingSyncHelper::populateAudioOutputOptions(
                audioOutSelector.get(), trackId_, RoutingSyncHelper::openDirection(hardware, false),
                outputTrackMapping_, &outputChannelMapping_);
            RoutingSyncHelper::populateMidiInputOptions(midiInSelector.get(), trackId_,
                                                        &midiInputTrackMapping_);
            RoutingSyncHelper::populateMidiOutputOptions(midiOutSelector.get(),
                                                         midiOutputTrackMapping_, trackId_);
        }

        setupRoutingCallbacks();
    }

    // Listen recursively to all child clicks so Cmd/Shift-click anywhere on
    // the strip — including on the fader, mute button, etc. — reaches the
    // strip's mouseDown and can be routed to multi-selection. Without this,
    // most of the strip's surface is covered by interactive children that
    // would swallow the modifier click. The child's own mouseDown still
    // fires (so cmd-clicking mute still toggles mute); accepted trade-off.
    addMouseListener(this, true);
}

void MixerView::ChannelStrip::setupRoutingCallbacks() {
    if (!audioInSelector || !audioOutSelector || !midiInSelector || !midiOutSelector)
        return;

    // Audio input selector callbacks (mutually exclusive with MIDI input)
    audioInSelector->onEnabledChanged = [this](bool enabled) {
        if (enabled) {
            midiInSelector->setEnabled(false);
            auto* trackInfo = TrackManager::getInstance().getTrack(trackId_);
            if (trackInfo && trackInfo->audioInputDevice.startsWith("track:"))
                TrackManager::getInstance().setTrackAudioInput(trackId_,
                                                               trackInfo->audioInputDevice);
            else
                TrackManager::getInstance().setTrackAudioInput(trackId_, "default");
        } else {
            TrackManager::getInstance().setTrackAudioInput(trackId_, "");
        }
    };

    audioInSelector->onSelectionChanged = [this](int selectedId) {
        if (selectedId == 1) {
            TrackManager::getInstance().setTrackAudioInput(trackId_, "");
        } else if (selectedId >= 200) {
            auto it = inputTrackMapping_.find(selectedId);
            if (it != inputTrackMapping_.end()) {
                TrackManager::getInstance().setTrackAudioInput(trackId_,
                                                               "track:" + juce::String(it->second));
            }
        } else if (selectedId >= 10) {
            const auto it = inputChannelMapping_.find(selectedId);
            TrackManager::getInstance().setTrackAudioInput(
                trackId_, it != inputChannelMapping_.end() ? it->second : juce::String("default"));
        }
    };

    // MIDI input selector callbacks (mutually exclusive with audio input)
    midiInSelector->onEnabledChanged = [this](bool enabled) {
        if (enabled) {
            audioInSelector->setEnabled(false);
            TrackManager::getInstance().setTrackAudioInput(trackId_, "");
            int selectedId = midiInSelector->getSelectedId();
            if (selectedId == 1) {
                TrackManager::getInstance().setTrackMidiInput(trackId_, "all");
            } else if (selectedId >= 200) {
                // Preserve existing track input instead of forcing "all"
                auto it = midiInputTrackMapping_.find(selectedId);
                if (it != midiInputTrackMapping_.end()) {
                    TrackManager::getInstance().setTrackMidiInput(
                        trackId_, "track:" + juce::String(it->second));
                } else {
                    TrackManager::getInstance().setTrackMidiInput(trackId_, "all");
                }
            } else if (selectedId >= 10) {
                auto midiInputs = MidiBridge::getInstance().getAvailableMidiInputs();
                int deviceIndex = selectedId - 10;
                if (deviceIndex >= 0 && deviceIndex < static_cast<int>(midiInputs.size())) {
                    TrackManager::getInstance().setTrackMidiInput(trackId_,
                                                                  midiInputs[deviceIndex].id);
                } else {
                    TrackManager::getInstance().setTrackMidiInput(trackId_, "all");
                }
            } else {
                TrackManager::getInstance().setTrackMidiInput(trackId_, "all");
            }
        } else {
            TrackManager::getInstance().setTrackMidiInput(trackId_, "");
        }
    };

    midiInSelector->onSelectionChanged = [this](int selectedId) {
        if (selectedId == 2) {
            TrackManager::getInstance().setTrackMidiInput(trackId_, "");
        } else if (selectedId == 1) {
            TrackManager::getInstance().setTrackMidiInput(trackId_, "all");
        } else if (selectedId >= 200) {
            // Track-as-input (internal MIDI routing)
            auto it = midiInputTrackMapping_.find(selectedId);
            if (it != midiInputTrackMapping_.end()) {
                TrackManager::getInstance().setTrackMidiInput(trackId_,
                                                              "track:" + juce::String(it->second));
            }
        } else if (selectedId >= 10) {
            auto midiInputs = MidiBridge::getInstance().getAvailableMidiInputs();
            int deviceIndex = selectedId - 10;
            if (deviceIndex >= 0 && deviceIndex < static_cast<int>(midiInputs.size())) {
                TrackManager::getInstance().setTrackMidiInput(trackId_, midiInputs[deviceIndex].id);
            }
        }
    };

    // Output selector callbacks
    audioOutSelector->onEnabledChanged = [this](bool enabled) {
        if (enabled) {
            TrackManager::getInstance().setTrackAudioOutput(trackId_, "master");
        } else {
            TrackManager::getInstance().setTrackAudioOutput(trackId_, "");
        }
    };

    audioOutSelector->onSelectionChanged = [this](int selectedId) {
        if (selectedId == 1) {
            TrackManager::getInstance().setTrackAudioOutput(trackId_, "master");
        } else if (selectedId == 2) {
            TrackManager::getInstance().setTrackAudioOutput(trackId_, "");
        } else if (selectedId >= 200) {
            auto it = outputTrackMapping_.find(selectedId);
            if (it != outputTrackMapping_.end()) {
                TrackManager::getInstance().setTrackAudioOutput(
                    trackId_, "track:" + juce::String(it->second));
            }
        } else if (selectedId >= 10) {
            // Copy the string — the map can be repopulated during
            // setTrackAudioOutput (change notification re-syncs selectors)
            auto it = outputChannelMapping_.find(selectedId);
            juce::String dest =
                it != outputChannelMapping_.end() ? it->second : juce::String("master");
            TrackManager::getInstance().setTrackAudioOutput(trackId_, dest);
        }
    };

    // MIDI output selector callbacks
    midiOutSelector->onEnabledChanged = [this](bool enabled) {
        if (!enabled) {
            TrackManager::getInstance().setTrackMidiOutput(trackId_, "");
        }
    };

    midiOutSelector->onSelectionChanged = [this](int selectedId) {
        if (selectedId == 1) {
            TrackManager::getInstance().setTrackMidiOutput(trackId_, "");
        } else if (selectedId >= 200) {
            // "MIDI To track" — internal routing, mirror of the dest's MIDI input
            auto it = midiOutputTrackMapping_.find(selectedId);
            if (it != midiOutputTrackMapping_.end()) {
                TrackManager::getInstance().routeMidiOutputToTrack(trackId_, it->second);
            }
        } else if (selectedId >= 10) {
            auto midiOutputs = MidiBridge::getAvailableMidiOutputs();
            int deviceIndex = selectedId - 10;
            if (deviceIndex >= 0 && deviceIndex < static_cast<int>(midiOutputs.size())) {
                TrackManager::getInstance().setTrackMidiOutput(trackId_,
                                                               midiOutputs[deviceIndex].id);
            }
        }
    };
}

void MixerView::ChannelStrip::refreshMiniAnalyzers() {
    // One source per faceplate, over a query that finds the mixer-analysis
    // device again on every read: whichever engine renders it answers, and a
    // device rebuilt or removed under the strip is a rebind (#2585).
    if (miniOscilloscopeUI_) {
        if (miniOscilloscopeTelemetry_ == nullptr) {
            miniOscilloscopeTelemetry_ = std::make_shared<daw::ui::DeviceOscilloscopeTelemetry>(
                [trackId = trackId_] { return renderedAnalyser(trackId, kOscilloscopeId); });
            // An edited setting goes to the device's own document, addressed
            // when the edit happens: which device answers for the strip is the
            // model's to say (#2663).
            miniOscilloscopeUI_->onSettingsEdited =
                [trackId = trackId_](const juce::NamedValueSet& settings) {
                    editAnalyserSettings(trackId, kOscilloscopeId, settings);
                };
        }
        miniOscilloscopeUI_->setTelemetrySource(miniOscilloscopeTelemetry_);
    }

    if (miniSpectrumUI_) {
        if (miniSpectrumTelemetry_ == nullptr) {
            miniSpectrumTelemetry_ = std::make_shared<daw::ui::DeviceSpectrumTelemetry>(
                [trackId = trackId_] { return renderedAnalyser(trackId, kSpectrumId); });
            miniSpectrumUI_->onSettingsEdited =
                [trackId = trackId_](const juce::NamedValueSet& settings) {
                    editAnalyserSettings(trackId, kSpectrumId, settings);
                };
        }
        miniSpectrumUI_->setTelemetrySource(miniSpectrumTelemetry_);
    }

    refreshAnalyserSettings();
}

void MixerView::ChannelStrip::refreshAnalyserSettings() {
    // The controls show what the device holds, and the device is published
    // after the model change that added it -- so the read follows the device
    // rather than the notification (#2663).
    if (miniOscilloscopeUI_) {
        const auto* device = renderedAnalyser(trackId_, kOscilloscopeId).get();
        if (device != miniOscilloscopeDevice_) {
            miniOscilloscopeDevice_ = device;
            miniOscilloscopeUI_->refreshSettingsFromSource();
        }
    }

    if (miniSpectrumUI_) {
        const auto* device = renderedAnalyser(trackId_, kSpectrumId).get();
        if (device != miniSpectrumDevice_) {
            miniSpectrumDevice_ = device;
            miniSpectrumUI_->refreshSettingsFromSource();
        }
    }
}

void MixerView::ChannelStrip::showAddSendMenu() {
    if (isMaster_)
        return;
    juce::PopupMenu menu;
    const auto& tracks = TrackManager::getInstance().getTracks();
    std::set<TrackId> existingSendDests;
    if (auto* thisTrack = TrackManager::getInstance().getTrack(trackId_)) {
        for (const auto& send : thisTrack->sends)
            existingSendDests.insert(send.destTrackId);
    }
    for (const auto& t : tracks) {
        if (t.id != trackId_ && t.type != TrackType::Master && t.carriesSignal() &&
            existingSendDests.find(t.id) == existingSendDests.end()) {
            menu.addItem(t.id, t.name);
        }
    }
    if (menu.getNumItems() == 0)
        menu.addItem(-1, "(No tracks available)", false);
    menu.showMenuAsync(
        juce::PopupMenu::Options().withTargetComponent(addSendButton_.get()), [this](int result) {
            if (result > 0)
                UndoManager::getInstance().executeCommand(
                    std::make_unique<AddSendCommand>(trackId_, static_cast<TrackId>(result)));
        });
}

void MixerView::ChannelStrip::rebuildSendSlots(const std::vector<SendInfo>& sends) {
    // Remove old slots from send container
    for (auto& slot : sendSlots_) {
        if (sendContainer_) {
            sendContainer_->removeChildComponent(slot->nameLabel.get());
            sendContainer_->removeChildComponent(slot->levelLabel.get());
            sendContainer_->removeChildComponent(slot->removeButton.get());
        }
    }
    sendSlots_.clear();

    for (const auto& send : sends) {
        auto slot = std::make_unique<SendSlot>();
        slot->busIndex = send.busIndex;

        // Destination name label
        slot->nameLabel = std::make_unique<juce::Label>();
        juce::String destName = "Bus " + juce::String(send.busIndex);
        if (send.destTrackId != INVALID_TRACK_ID) {
            if (auto* destTrack = TrackManager::getInstance().getTrack(send.destTrackId))
                destName = destTrack->name;
        }
        slot->nameLabel->setText(destName, juce::dontSendNotification);
        slot->nameLabel->setFont(FontManager::getInstance().getUIFont(11.0f));
        slot->nameLabel->setColour(juce::Label::textColourId,
                                   ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY));
        slot->nameLabel->setJustificationType(juce::Justification::centredLeft);
        slot->nameLabel->setTooltip(tr("tracks.send_target.tooltip"));
        sendContainer_->addAndMakeVisible(*slot->nameLabel);

        slot->levelLabel = makeSendLevelLabel(trackId_, send.busIndex, send.level);
        sendContainer_->addAndMakeVisible(*slot->levelLabel);

        slot->removeButton = makeSendRemoveButton(trackId_, send.busIndex);
        sendContainer_->addAndMakeVisible(*slot->removeButton);

        sendSlots_.push_back(std::move(slot));
    }

    resized();
}

bool MixerView::ChannelStrip::isNestedInGroup() const {
    const auto* parent = dynamic_cast<ChannelStrip*>(getParentComponent());
    return parent != nullptr && !parent->groupChildren_.empty();
}

juce::String MixerView::ChannelStrip::getTooltip() {
    if (isMaster_ || getMouseXYRelative().y >= headHeight())
        return {};
    // The name label takes no clicks, so the strip shows its text about missing devices.
    const auto status = trackLabel != nullptr ? trackLabel->getTooltip() : juce::String();
    return status.isNotEmpty() ? status : tr("mixer.strip.tooltip");
}

int MixerView::ChannelStrip::headHeight() const {
    // Under a group's strip the head starts lower and ends level with its neighbours'.
    return isNestedInGroup() ? 30 - GROUP_STRIP_HEIGHT : 30;
}

bool MixerView::ChannelStrip::isFromNestedStrip(const juce::MouseEvent& event) const {
    for (const juce::Component* c = event.originalComponent; c != nullptr && c != this;
         c = c->getParentComponent()) {
        if (dynamic_cast<const ChannelStrip*>(c) != nullptr)
            return true;
    }
    return false;
}

void MixerView::ChannelStrip::setShade(float shade) {
    if (shade_ != shade) {
        shade_ = shade;
        repaint();
    }
}

void MixerView::ChannelStrip::setGroupDropTarget(bool isTarget) {
    if (isGroupDropTarget_ != isTarget) {
        isGroupDropTarget_ = isTarget;
        repaint();
    }
}

void MixerView::ChannelStrip::paint(juce::Graphics& g) {
    auto fullBounds = getLocalBounds();
    bool hasGroupChildren = !groupChildren_.empty();

    // The group's own controls column (leftmost channelWidth when group has children)
    auto ownBounds = hasGroupChildren ? fullBounds.withWidth(preferredChannelWidth()) : fullBounds;

    // Track colour: a Full bar head, or for Spine a line across the top of the strip.
    // Selection lifts the body, and the head as Spine does or with a light line on Full bar.
    const bool fullBar = Config::getInstance().getTrackColourStyle() == "full";
    const bool coloured = !isMaster_ && trackColour_ != juce::Colour(0xFF444444);
    const auto swatch = deriveShadedTrackSwatch(trackColour_, shade_);

    // A group's head and strip share one gradient across the whole group.
    const auto setHeadFill = [&] {
        if (hasGroupChildren)
            g.setGradientFill(groupWrapperGradient(
                swatch, {0.0f, 0.0f}, {static_cast<float>(fullBounds.getWidth()), 0.0f}));
        else
            g.setColour(swatch);
    };
    g.setColour(ActiveTheme::getColour(selected ? ActiveTheme::DEVICE_ICON_HOVER_BG
                                                : ActiveTheme::PANEL_BACKGROUND));
    g.fillRect(ownBounds);

    // Separator on right side of own column
    g.setColour(ActiveTheme::getColour(ActiveTheme::SEPARATOR));
    g.fillRect(ownBounds.getRight() - 1, 0, 1, ownBounds.getHeight());

    {
        const auto head = juce::Rectangle<int>(0, 0, ownBounds.getWidth(), headHeight());
        if (fullBar && coloured) {
            // The mixer's short head fades bottom up, and sooner than a track's (#3307).
            constexpr float kMixerHeadTintSpan = 0.15f;
            const auto area = head.toFloat();
            g.setGradientFill(deriveTrackHeadGradient(trackColour_, shade_, area.getBottomLeft(),
                                                      area.getTopLeft(), kMixerHeadTintSpan));
            g.fillRect(head);
            if (selected) {
                g.setColour(swatch.brighter(0.6f));
                g.fillRect(head.withTop(head.getBottom() - 2));
                if (!hasGroupChildren)
                    g.drawRect(ownBounds.withTrimmedTop(head.getHeight()).withTrimmedRight(1), 1);
            }
        } else if (selected) {
            g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_LINE2));
            g.fillRect(head);
        }
        g.setColour(ActiveTheme::getColour(ActiveTheme::SEPARATOR));
        g.fillRect(0, head.getBottom(), head.getWidth(), 1);
        if (!fullBar && coloured) {
            setHeadFill();
            g.fillRect(0, 0, head.getWidth(), 4);
        }
    }

    // Divider at the bottom of the sends region
    if (sendsRegionBottomY_ >= 0) {
        g.setColour(ActiveTheme::getColour(ActiveTheme::SEPARATOR));
        g.fillRect(0, sendsRegionBottomY_, ownBounds.getWidth() - 1, 1);
    }

    // dB ticks and labels are drawn by the DbScale component

    // The group's own column has a head like any track's; its children get a thin
    // strip in its colour.
    if (hasGroupChildren) {
        if (coloured)
            setHeadFill();
        else
            g.setColour(ActiveTheme::getColour(ActiveTheme::BORDER));
        g.fillRect(fullBounds.withTrimmedLeft(ownBounds.getWidth()).withHeight(GROUP_STRIP_HEIGHT));
    }

    // The foot the horizontal scrollbar overlays; the strip's layout stops above it.
    if (coloured) {
        g.setColour(swatch);
        g.fillRect(
            ownBounds.removeFromBottom(MainViewScrollContainer::SLIM_BAR_HEIGHT).reduced(0, 1));
    }
}

void MixerView::ChannelStrip::paintOverChildren(juce::Graphics& g) {
    paintDecorations(g);

    // A selected group's rim takes in its whole wrapper, children included.
    if (selected && !groupChildren_.empty()) {
        g.setColour(deriveShadedTrackSwatch(trackColour_, shade_).brighter(0.6f));
        g.drawRect(getLocalBounds().withTrimmedBottom(MainViewScrollContainer::SLIM_BAR_HEIGHT), 1);
    }

    if (isGroupDropTarget_) {
        const auto colour = ActiveTheme::getColour(ActiveTheme::ACCENT_ATTENTION);
        g.setColour(colour.withAlpha(0.15f));
        g.fillRect(getLocalBounds());
        g.setColour(colour);
        g.drawRect(getLocalBounds(), 2);
    }

    // Chain power off: dim the strip as a visual cue that the track's insert
    // chain is gated (the fader and mute stay live).
    if (!isMaster_ && !TrackManager::getInstance().isChainEnabled(trackId_)) {
        g.setColour(juce::Colours::black.withAlpha(0.35f));
        g.fillRect(getLocalBounds());
    }

    // A disabled track renders nothing; the label's tooltip names a missing device (#3101).
    if (trackDisabled_) {
        g.setColour(juce::Colours::black.withAlpha(0.45f));
        g.fillRect(getLocalBounds());
    }

    // The group is indicated by the strip over its children only; the full-height
    // coloured envelope border around them is intentionally omitted so the colour
    // stays on the top strip rather than the whole group.

    // Skip overlay for child tracks nested inside a group envelope
    if (!isChildTrack_)
        return;

    // Check if this strip is a child component of a group strip
    if (auto* parentStrip = dynamic_cast<ChannelStrip*>(getParentComponent())) {
        if (!parentStrip->groupChildren_.empty())
            return;  // Nested inside group — no overlay needed
    }

    // Semi-transparent overlay to dim child tracks (fallback for non-group children)
    g.setColour(juce::Colour(0x30000000));
    g.fillRect(getLocalBounds());

    // Left-edge bracket bar showing group membership
    g.setColour(trackColour_.withAlpha(0.8f));
    g.fillRect(0, 0, 3, getHeight());
}

void MixerView::ChannelStrip::paintDecorations(juce::Graphics& g) const {
    if (isMaster_)
        return;
    auto& registry = TrackDecorations::getInstance();
    const auto decorations = registry.on(trackId_);
    const auto glow = registry.highlightAt(trackId_, juce::Time::getMillisecondCounterHiRes());
    if (decorations.empty() && !glow)
        return;
    const int ownWidth = groupChildren_.empty() ? getWidth() : preferredChannelWidth();
    const auto own = juce::Rectangle<int>(0, 0, ownWidth, getHeight());
    track_decoration::paintEdges(g, own, true, decorations);
    track_decoration::paintBadges(g, badgeArea_, decorations, registry.isLocked(trackId_),
                                  trackLabel->findColour(juce::Label::textColourId));
    if (glow)
        track_decoration::paintHighlight(g, own, *glow);
}

void MixerView::ChannelStrip::resized() {
    const auto& metrics = MixerMetrics::getInstance();
    bool hasGroupChildren = !groupChildren_.empty();

    // If this is a group strip with children, position them below their strip
    if (hasGroupChildren) {
        int channelWidth = preferredChannelWidth();
        const int borderWidth = 2;
        int childTop = GROUP_STRIP_HEIGHT;
        int childHeight = getHeight() - childTop;  // feet stay level

        int childX = channelWidth;
        for (size_t i = 0; i < groupChildren_.size(); ++i) {
            bool isLast = (i == groupChildren_.size() - 1);
            int childWidth = channelWidth;
            if (auto* childStrip = dynamic_cast<ChannelStrip*>(groupChildren_[i]))
                childWidth = childStrip->preferredChannelWidth();
            int w = isLast ? childWidth - borderWidth : childWidth;
            groupChildren_[i]->setBounds(childX, childTop, w, childHeight);
            childX += childWidth;
        }
    }

    // For a group with children: own controls in the leftmost column
    // For everything else: full width, full height
    int ownWidth = hasGroupChildren ? preferredChannelWidth() : getWidth();
    int ownHeight = getHeight() - MainViewScrollContainer::SLIM_BAR_HEIGHT;

    auto bounds = juce::Rectangle<int>(0, 0, ownWidth, ownHeight).reduced(metrics.channelPadding);

    // Colour bar space + label at top of own bounds. Under a group's strip that space
    // is the strip, which keeps the name and fader level with the group's own.
    bounds.removeFromTop(isNestedInGroup() ? 6 - GROUP_STRIP_HEIGHT : 6);
    auto titleRow = bounds.removeFromTop(24);
    if (expandToggle_) {
        expandToggle_->setBounds(titleRow.removeFromLeft(16));
        expandToggle_->toFront(false);
        titleRow.removeFromRight(16);  // Keeps the name centred on the strip.
    }
    {
        const auto decorations = isMaster_ ? std::vector<TrackDecoration>{}
                                           : TrackDecorations::getInstance().on(trackId_);
        const int badges = track_decoration::badgesWidth(
            decorations, !isMaster_ && TrackDecorations::getInstance().isLocked(trackId_));
        badgeArea_ = titleRow.removeFromRight(badges);
    }
    if (roleIcon_) {
        constexpr int roleIconSize = 14;
        constexpr int roleIconGap = 4;
        if (roleIcon_->hasRole()) {
            // The icon leads the name and the two centre together, as in the track header.
            const auto textWidth =
                juce::roundToInt(std::ceil(juce::GlyphArrangement::getStringWidth(
                    trackLabel->getFont(), trackLabel->getText()))) +
                trackLabel->getBorderSize().getLeftAndRight();
            const int groupWidth =
                std::min(titleRow.getWidth(), roleIconSize + roleIconGap + textWidth);
            titleRow = titleRow.withSizeKeepingCentre(groupWidth, titleRow.getHeight());
            roleIcon_->setBounds(titleRow.removeFromLeft(roleIconSize)
                                     .withSizeKeepingCentre(roleIconSize, roleIconSize));
            titleRow.removeFromLeft(roleIconGap);
        } else {
            // Unassigned, it overlays the row's left edge and the name keeps its width.
            roleIcon_->setBounds(titleRow.withWidth(roleIconSize + 2)
                                     .withSizeKeepingCentre(roleIconSize, roleIconSize));
        }
        roleIcon_->toFront(false);
    }
    trackLabel->setBounds(titleRow);
    bounds.removeFromTop(metrics.controlSpacing);

    bool isMultiOut = trackType_ == TrackType::MultiOut;

    const auto& cfg = Config::getInstance();

    // Sends auto-size to their slot count (no user resize). The horizontal
    // handle sits just above the fader and controls faderTopInset — that is
    // the only thing the user can drag.
    if (!isMaster_ && sendViewport_) {
        const bool sendsVisible = Config::getInstance().getMixerShowSends();
        const bool showsSends = TrackControlsPolicy::forType(trackType_).sends;
        const int sendSlotHeight = 18;
        int containerWidth = bounds.getWidth();
        int totalContentHeight = 0;
        for (auto& slot : sendSlots_) {
            auto row = juce::Rectangle<int>(0, totalContentHeight, containerWidth, sendSlotHeight);
            slot->nameLabel->setBounds(row.removeFromLeft(row.getWidth() * 40 / 100));
            auto removeArea = row.removeFromRight(16);
            slot->removeButton->setBounds(removeArea);
            slot->levelLabel->setBounds(row);
            totalContentHeight += sendSlotHeight + 1;  // 1px gap
        }

        sendContainer_->setBounds(0, 0, containerWidth, totalContentHeight);

        bounds.removeFromTop(2);  // Gap between track header and sends/handle

        if (sendsVisible) {
            // Reserve uniform height across all strips so faders line up.
            // Height = Add Send row + max-sends-on-any-track slot rows.
            size_t maxSends = 0;
            for (const auto& t : TrackManager::getInstance().getTracks())
                maxSends = std::max(maxSends, t.sends.size());
            int uniformSendsRegion = sendSlotHeight;  // Add Send row itself
            if (maxSends > 0)
                uniformSendsRegion += 1 + static_cast<int>(maxSends) * (sendSlotHeight + 1) - 1;
            auto sendsRegion = bounds.removeFromTop(uniformSendsRegion);
            sendsRegionBottomY_ = sendsRegion.getBottom();

            if (addSendButton_) {
                addSendButton_->setBounds(sendsRegion.removeFromTop(sendSlotHeight));
                addSendButton_->setVisible(showsSends);

                // AddSendCommand would be refused past the aux limit, so the
                // button stops offering it.
                const auto* track = TrackManager::getInstance().getTrack(trackId_);
                addSendButton_->setEnabled(track == nullptr ||
                                           static_cast<int>(track->sends.size()) <
                                               TrackManager::MAX_SENDS_PER_TRACK);
            }
            if (totalContentHeight > 0 && showsSends) {
                sendsRegion.removeFromTop(1);  // 1px gap matching inter-slot spacing
                sendViewport_->setBounds(sendsRegion.removeFromTop(totalContentHeight));
                sendViewport_->setVisible(true);
            } else {
                sendViewport_->setVisible(false);
            }
        } else {
            sendViewport_->setVisible(false);
            if (addSendButton_)
                addSendButton_->setVisible(false);
            sendsRegionBottomY_ = -1;
        }

        // Breathing room between the sends area and what follows.
        if (sendsVisible)
            bounds.removeFromTop(6);
    }

    // Mini analyzers (Oscilloscope / Spectrum) sit below the sends.
    // Each takes a fixed compact height when its rail toggle is on.
    constexpr int miniAnalyzerHeight = 64;
    // The chord track emits no audio yet, so it never shows the osc / spectrum.
    // When they're globally enabled it still reserves the same empty space at
    // the top so its fader stays aligned with the audio channels.
    const bool isChord = trackType_ == TrackType::Chord;
    const bool oscEnabled = cfg.getMixerShowOscilloscope();
    const bool specEnabled = cfg.getMixerShowSpectrum();
    if (oscEnabled && miniOscilloscopeUI_) {
        if (isChord) {
            bounds.removeFromTop(miniAnalyzerHeight + 2);  // empty spacer
            miniOscilloscopeUI_->setVisible(false);
        } else {
            const int h = miniAnalyzerHeight + miniOscilloscopeUI_->compactExtraHeight();
            miniOscilloscopeUI_->setBounds(bounds.removeFromTop(h));
            miniOscilloscopeUI_->setVisible(true);
            bounds.removeFromTop(2);
        }
    } else if (miniOscilloscopeUI_) {
        miniOscilloscopeUI_->setVisible(false);
    }
    if (specEnabled && miniSpectrumUI_) {
        if (isChord) {
            bounds.removeFromTop(miniAnalyzerHeight + 2);  // empty spacer
            miniSpectrumUI_->setVisible(false);
        } else {
            const int h = miniAnalyzerHeight + miniSpectrumUI_->compactExtraHeight();
            miniSpectrumUI_->setBounds(bounds.removeFromTop(h));
            miniSpectrumUI_->setVisible(true);
            bounds.removeFromTop(2);
        }
    } else if (miniSpectrumUI_) {
        miniSpectrumUI_->setVisible(false);
    }

    if (!isMaster_ && sendViewport_) {
        // Mini FX chain: shown between the analyzers and the fader's top inset.
        // Faders line up across strips by reserving the max total chain
        // block height (sum of preferred heights, accounting for expanded
        // rows) of any visible strip.
        if (cfg.getMixerShowFxChain()) {
            int maxChainHeight = 0;
            if (auto* parent = findParentComponentOfClass<MixerView>()) {
                for (const auto& s : parent->channelStrips)
                    maxChainHeight = std::max(maxChainHeight, s->miniChain_.preferredHeight());
            }
            const int myHeight = isChord ? 0 : miniChain_.preferredHeight();
            miniChain_.setBounds(bounds.removeFromTop(myHeight));
            miniChain_.setVisible(!isChord);
            const int pad = maxChainHeight - myHeight;
            if (pad > 0)
                bounds.removeFromTop(pad);
            if (maxChainHeight > 0)
                bounds.removeFromTop(4);
        } else {
            miniChain_.setVisible(false);
        }

        bounds.removeFromTop(faderTopInset());

        if (sendResizeHandle_) {
            sendResizeHandle_->setVisible(true);
            sendResizeHandle_->setBounds(bounds.removeFromTop(6));
            sendResizeHandle_->setAlwaysOnTop(true);
        }
    }

    // Bottom section (removeFromBottom, so bottommost first):
    // R     | M
    // M     | S
    // Pan
    // Omidi | Oaudio
    // Imidi | Iaudio

    // M/S/R/M buttons — two rows of two, at the bottom
    {
        bounds.removeFromBottom(2);

        if (chordSpeakerButton)
            chordSpeakerButton->setVisible(isChord);

        if (isChord) {
            // Chord track: a single 3-state audition control folds in mute / solo
            // / monitor. No mute "M" / record / standalone solo or monitor button.
            muteButton->setVisible(false);
            if (recordButton)
                recordButton->setVisible(false);
            if (monitorButton)
                monitorButton->setVisible(false);
            soloButton->setVisible(false);

            auto row = bounds.removeFromBottom(metrics.buttonSize);
            chordSpeakerButton->setBounds(row);
        } else if (isMaster_) {
            muteButton->setVisible(false);
            soloButton->setVisible(false);
            if (recordButton)
                recordButton->setVisible(false);
            if (monitorButton)
                monitorButton->setVisible(false);
        } else if (!TrackControlsPolicy::forType(trackType_).record || !recordButton) {
            // M/S only — single row
            auto row = bounds.removeFromBottom(metrics.buttonSize);
            int halfWidth = (row.getWidth() - 2) / 2;
            muteButton->setBounds(row.removeFromLeft(halfWidth));
            row.removeFromLeft(2);
            soloButton->setBounds(row);
            soloButton->setVisible(true);
            if (recordButton)
                recordButton->setVisible(false);
            if (monitorButton)
                monitorButton->setVisible(false);
        } else {
            if (Config::getInstance().getMixerShowMonitor()) {
                // Bottom row: R | M(onitor)
                auto row2 = bounds.removeFromBottom(metrics.buttonSize);
                int halfWidth = (row2.getWidth() - 2) / 2;
                recordButton->setBounds(row2.removeFromLeft(halfWidth));
                recordButton->setVisible(true);
                row2.removeFromLeft(2);
                if (monitorButton) {
                    monitorButton->setBounds(row2);
                    monitorButton->setVisible(true);
                }

                bounds.removeFromBottom(2);

                // Top row: M | S
                auto row1 = bounds.removeFromBottom(metrics.buttonSize);
                halfWidth = (row1.getWidth() - 2) / 2;
                muteButton->setBounds(row1.removeFromLeft(halfWidth));
                row1.removeFromLeft(2);
                soloButton->setBounds(row1);
                soloButton->setVisible(true);
            } else {
                // Single row: M | S (R and monitor hidden)
                auto row = bounds.removeFromBottom(metrics.buttonSize);
                int halfWidth = (row.getWidth() - 2) / 2;
                muteButton->setBounds(row.removeFromLeft(halfWidth));
                row.removeFromLeft(2);
                soloButton->setBounds(row);
                soloButton->setVisible(true);
                if (recordButton)
                    recordButton->setVisible(false);
                if (monitorButton)
                    monitorButton->setVisible(false);
            }
        }
    }

    // Pan slider — above M/S/R/M (hidden for master and the chord track)
    if (isMaster_ || isChord) {
        panSlider->setVisible(false);
    } else {
        panSlider->setVisible(true);
        bounds.removeFromBottom(2);
        panSlider->setBounds(bounds.removeFromBottom(20));
        bounds.removeFromBottom(2);
    }

    // Routing selectors, above the pan and buttons as Session View has them
    if (audioInSelector && audioOutSelector && midiInSelector && midiOutSelector) {
        if (!TrackControlsPolicy::forType(trackType_).anyRouting()) {
            // No routing on the chord track or an aux (#3228). The rows stay
            // reserved so the fader ends level with the other strips'.
            audioInSelector->setVisible(false);
            audioOutSelector->setVisible(false);
            midiInSelector->setVisible(false);
            midiOutSelector->setVisible(false);
            if (Config::getInstance().getMixerShowRouting())
                bounds.removeFromBottom(2 * (kIoGap + kIoFieldHeight));
        } else if (Config::getInstance().getMixerShowRouting()) {
            bool showInputs = !isMultiOut;
            bool showMidi = !isMultiOut;

            audioOutSelector->setVisible(true);
            audioInSelector->setVisible(showInputs);
            midiInSelector->setVisible(showMidi);
            midiOutSelector->setVisible(showMidi);

            bounds.removeFromBottom(kIoGap);

            // Output row: Omidi | Oaudio
            auto outRow = bounds.removeFromBottom(kIoFieldHeight);
            if (showMidi) {
                int halfWidth = (outRow.getWidth() - 2) / 2;
                midiOutSelector->setBounds(outRow.removeFromLeft(halfWidth));
                outRow.removeFromLeft(2);
                audioOutSelector->setBounds(outRow);
            } else {
                audioOutSelector->setBounds(outRow);
            }

            bounds.removeFromBottom(kIoGap);

            // Input row: Imidi | Iaudio
            auto inRow = bounds.removeFromBottom(kIoFieldHeight);
            if (showInputs && showMidi) {
                int halfWidth = (inRow.getWidth() - 2) / 2;
                midiInSelector->setBounds(inRow.removeFromLeft(halfWidth));
                inRow.removeFromLeft(2);
                audioInSelector->setBounds(inRow);
            } else if (showInputs) {
                audioInSelector->setBounds(inRow);
            } else {
                // Multi-out: no inputs
            }
        } else {
            audioInSelector->setVisible(false);
            audioOutSelector->setVisible(false);
            midiInSelector->setVisible(false);
            midiOutSelector->setVisible(false);
        }
    }

    // Readout sits just below the fader. A small breathing strip is left
    // beneath it so the number doesn't kiss the pan slider above.
    const int labelHeight = 12;
    const int bottomStrip = 4;
    bounds.removeFromBottom(bottomStrip);
    peakLabel->setBounds(bounds.removeFromBottom(labelHeight));
    peakLabel->setVisible(!isChord);  // no peak readout without a meter

    // Reserve room above the meter so the top dB label (+6) isn't clipped by
    // the always-on-top resize handle: the scale draws half a line above the
    // meter top, and that overhang must land in clear space, not under chrome.
    bounds.removeFromTop(static_cast<int>(metrics.labelTextHeight / 2.0f + 2.0f));

    // New layout: meter fills the column on the left, slider overlays it, dB
    // scale (tick + label) sits on the right. The slider has no body of its
    // own — only the thumb is drawn (see TextSlider's vertical paint).
    faderRegion_ = bounds;
    auto layoutArea = bounds;

    const int scaleWidth = 28;  // wider column: narrower fader, bigger numbers
    const int scaleGap = metrics.tickToMeterGap;

    auto scaleColumn = layoutArea.removeFromRight(scaleWidth);
    layoutArea.removeFromRight(scaleGap);

    meterArea_ = layoutArea;
    faderArea_ = layoutArea;
    levelMeter->setBounds(meterArea_);
    // Chord track emits no audio yet: just the fader, no meter underlaid.
    levelMeter->setVisible(!isChord);
    volumeSlider->setBounds(faderArea_);
    volumeSlider->toFront(false);  // thumb sits on top of the meter

    if (dbScale_) {
        const int labelPad = static_cast<int>(metrics.labelTextHeight / 2.0f + 1.0f);
        dbScale_->setBounds(scaleColumn.getX(), meterArea_.getY() - labelPad,
                            scaleColumn.getWidth(), meterArea_.getHeight() + labelPad * 2);
    }
}

void MixerView::ChannelStrip::setMeterLevel(float level) {
    setMeterLevels(level, level);
}

void MixerView::ChannelStrip::setMeterLevels(float leftLevel, float rightLevel) {
    meterLevel = std::max(leftLevel, rightLevel);
    if (levelMeter) {
        levelMeter->setLevels(leftLevel, rightLevel);
    }

    // Update peak value
    float maxLevel = std::max(leftLevel, rightLevel);
    if (maxLevel > peakValue_) {
        peakValue_ = maxLevel;
        if (peakLabel) {
            float db = gainToDb(peakValue_);
            if (std::abs(db) < 0.05f)
                db = 0.0f;
            juce::String peakText;
            if (db <= MIN_DB) {
                peakText = "-inf";
            } else {
                peakText = juce::String(db, 1);
            }
            peakLabel->setText(peakText, juce::dontSendNotification);
        }
    }
}

void MixerView::ChannelStrip::resetPeak() {
    peakValue_ = 0.0f;
    if (peakLabel)
        peakLabel->setText("-inf", juce::dontSendNotification);
}

// The fader look-and-feel is a plain member, not a Component, so the theme
// broadcast never reaches it on its own.
void MixerView::lookAndFeelChanged() {
    mixerLookAndFeel_.refreshThemeColours();
}

void MixerView::changeListenerCallback(juce::ChangeBroadcaster*) {
    for (auto* strips : {&channelStrips, &pinnedStrips})
        for (auto& strip : *strips)
            strip->applyDecorations();
    repaint();
}

void MixerView::configChanged() {
    for (auto* strips : {&channelStrips, &pinnedStrips})
        for (auto& strip : *strips)
            strip->applyLabelColour();
    // The Session View drags the same width.
    if (Config::getInstance().getAuxSectionWidth() != laidOutAuxWidth_)
        resized();
    repaint();
}

void MixerView::ChannelStrip::lookAndFeelChanged() {
    // trackLabel and peakLabel cache a concrete text colour, so a repaint alone
    // won't refresh them after a theme switch.
    applyLabelColour();
    if (peakLabel)
        peakLabel->setColour(juce::Label::textColourId,
                             ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY));
}

void MixerView::ChannelStrip::setSelected(bool shouldBeSelected) {
    if (selected != shouldBeSelected) {
        selected = shouldBeSelected;
        repaint();
    }
}

void MixerView::ChannelStrip::applyLabelColour() {
    if (!trackLabel)
        return;
    const bool colouredHead = Config::getInstance().getTrackColourStyle() == "full" && !isMaster_ &&
                              trackColour_ != juce::Colour(0xFF444444);
    trackLabel->setColour(juce::Label::textColourId,
                          colouredHead ? trackHeadNameColour()
                                       : ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY));
}

void MixerView::ChannelStrip::mouseDrag(const juce::MouseEvent& event) {
    if (!headPressed_ || isFromNestedStrip(event))
        return;
    if (!headDragging_ && event.getDistanceFromDragStart() < 5)
        return;
    headDragging_ = true;
    if (onHeadDrag)
        onHeadDrag(trackId_, event);
}

void MixerView::ChannelStrip::mouseUp(const juce::MouseEvent& event) {
    if (!headPressed_ || isFromNestedStrip(event))
        return;
    headPressed_ = false;
    if (headDragging_) {
        headDragging_ = false;
        if (onHeadDrop)
            onHeadDrop(trackId_);
    }
}

void MixerView::ChannelStrip::mouseDown(const juce::MouseEvent& event) {
    // addMouseListener(this, true) makes clicks that land directly on the strip
    // arrive twice: once via the normal virtual and once via the self-listener.
    // Toggle selection is self-inverting, so the duplicate delivery used to undo
    // it instantly (Cmd+click multi-select never stuck). Drop the second
    // delivery of the same physical event (identical event time).
    if (event.eventTime == lastMouseDownEventTime_)
        return;
    lastMouseDownEventTime_ = event.eventTime;

    auto& selection = SelectionManager::getInstance();
    const bool fromChild = event.originalComponent != this;
    // A group parent strip listens recursively to its nested child strips, so a
    // click inside a child also fires the parent's handler. Only the strip that
    // actually owns the clicked component should act — otherwise shift/cmd
    // selection on a nested strip (e.g. a grouped multi-out channel) resolves to
    // the parent's track id and the child never gets selected.
    if (isFromNestedStrip(event))
        return;  // a nested child strip handles its own click

    headPressed_ = !event.mods.isPopupMenu() && !event.mods.isCommandDown() &&
                   !event.mods.isShiftDown() &&
                   (!fromChild || event.originalComponent == trackLabel.get()) &&
                   event.getEventRelativeTo(this).y < headHeight();
    headDragging_ = false;

    // Clicks on children are forwarded to us via addMouseListener so that
    // Cmd/Shift-click anywhere on the strip can drive multi-selection. A
    // plain click on a child must NOT also single-select the track (otherwise
    // clicking mute on track B would steal selection from track A).

    if (event.mods.isPopupMenu()) {
        if (fromChild) {
            return;  // children manage their own right-click behaviour
        }
        if (isMaster_) {
            return;  // master strip has nothing to offer here
        }

        const int ungroupTracksId = -103;
        const int groupSelectedTracksId = -102;
        const int deleteTrackId = -101;
        juce::PopupMenu menu;
        const auto* track = TrackManager::getInstance().getTrack(trackId_);
        const bool canUngroupTracks =
            track != nullptr && track->isGroup() && !track->childIds.empty();
        if (canUngroupTracks) {
            menu.addItem(ungroupTracksId, "Ungroup tracks");
            menu.addSeparator();
        }

        auto& sel = SelectionManager::getInstance();
        const bool canGroupSelectedTracks =
            sel.getSelectedTrackCount() >= 2 && sel.isTrackSelected(trackId_);
        if (canGroupSelectedTracks) {
            menu.addItem(groupSelectedTracksId, "Group tracks");
            menu.addSeparator();
        }
        menu.addItem(deleteTrackId, "Delete Track");

        menu.showMenuAsync(juce::PopupMenu::Options(), [this](int result) {
            if (result == -103) {
                auto cmd = std::make_unique<UngroupTrackCommand>(trackId_);
                auto childIds = cmd->getChildren();
                UndoManager::getInstance().executeCommand(std::move(cmd));
                if (!childIds.empty()) {
                    std::unordered_set<TrackId> selectedChildren(childIds.begin(), childIds.end());
                    SelectionManager::getInstance().selectTracks(selectedChildren);
                }
            } else if (result == -102) {
                auto& selection = SelectionManager::getInstance();
                std::vector<TrackId> selectedTracks(selection.getSelectedTracks().begin(),
                                                    selection.getSelectedTracks().end());
                auto cmd = std::make_unique<GroupTracksCommand>(selectedTracks, "Group");
                auto* cmdPtr = cmd.get();
                UndoManager::getInstance().executeCommand(std::move(cmd));
                TrackId groupId = cmdPtr->getCreatedGroupId();
                if (groupId != INVALID_TRACK_ID)
                    selection.selectTrack(groupId);
            } else if (result == -101) {
                deleteTracksFromMenu(trackId_);
            }
        });
    } else if (magda::isToggleSelectClick(event.mods)) {
        // Cmd+click: toggle this strip in the multi-selection
        selection.toggleTrackSelection(trackId_);
    } else if (!isMaster_ && magda::isRangeSelectClick(event.mods)) {
        // Shift+click: range-select from the anchor track to this one (using
        // the visible track order from TrackManager).
        auto& sel = SelectionManager::getInstance();
        TrackId anchor = sel.getAnchorTrack();
        const auto& tracks = TrackManager::getInstance().getTracks();
        int anchorIdx = -1, clickedIdx = -1;
        for (size_t i = 0; i < tracks.size(); ++i) {
            if (tracks[i].id == anchor)
                anchorIdx = static_cast<int>(i);
            if (tracks[i].id == trackId_)
                clickedIdx = static_cast<int>(i);
        }
        if (anchorIdx >= 0 && clickedIdx >= 0) {
            int lo = std::min(anchorIdx, clickedIdx);
            int hi = std::max(anchorIdx, clickedIdx);
            std::unordered_set<TrackId> rangeIds;
            for (int k = lo; k <= hi; ++k)
                rangeIds.insert(tracks[k].id);
            sel.selectTracks(rangeIds);
        } else if (onClicked) {
            onClicked(trackId_, isMaster_);
        }
    } else if (!fromChild && onClicked) {
        onClicked(trackId_, isMaster_);
    }
}

// MixerView implementation
MixerView::MixerView(AudioEngine* audioEngine) : audioEngine_(audioEngine) {
    Config::getInstance().addListener(this);
    TrackDecorations::getInstance().addChangeListener(this);

    // Create channel container
    channelContainer = std::make_unique<juce::Component>();
    channelContainer->setPaintingIsUnclipped(true);

    // Create viewport for scrollable channels
    channelViewport = std::make_unique<WheelForwardingViewport>();
    channelViewport->setViewedComponent(channelContainer.get(), false);
    channelViewport->setScrollBarsShown(false, false, false, true);
    addAndMakeVisible(*channelViewport);

    scrollContainer_ = std::make_unique<MainViewScrollContainer>(
        ZoomScrollBar::InteractionMode::ScrollOnly, ZoomScrollBar::InteractionMode::ScrollOnly);
    scrollContainer_->setAutoHideEnabled(Config::getInstance().getMainViewScrollbarsAutoHide());
    scrollContainer_->bindViewport(*channelViewport, true, false);
    addAndMakeVisible(*scrollContainer_);

    // Aux strips keep their own section beside the master and scroll on their own.
    pinnedContainer = std::make_unique<juce::Component>();
    pinnedViewport_ = std::make_unique<WheelForwardingViewport>();
    pinnedViewport_->setViewedComponent(pinnedContainer.get(), false);
    pinnedViewport_->setScrollBarsShown(false, false, false, true);
    addAndMakeVisible(*pinnedViewport_);

    pinnedScroll_ = std::make_unique<MainViewScrollContainer>(
        ZoomScrollBar::InteractionMode::ScrollOnly, ZoomScrollBar::InteractionMode::ScrollOnly);
    pinnedScroll_->bindViewport(*pinnedViewport_, true, false);
    addAndMakeVisible(*pinnedScroll_);

    pinnedDivider_ = std::make_unique<PinnedSectionDivider>();
    pinnedDivider_->currentWidth = [this] { return pinnedViewport_->getWidth(); };
    pinnedDivider_->relayout = [this] { resized(); };
    addChildComponent(*pinnedDivider_);

    // Create master strip (uses shared MasterChannelStrip component)
    masterStrip = std::make_unique<MasterChannelStrip>(MasterChannelStrip::Orientation::Vertical);
    masterStrip->onSendAreaResized = [this]() { relayoutAllStrips(); };
    masterStrip->setHardware(audioEngine_ != nullptr ? audioEngine_->getAudioIO() : nullptr);
    masterStrip->allVisibleLayoutTargetsProvider = [this]() {
        return getLayoutEditTargets(MASTER_TRACK_ID, true);
    };
    addAndMakeVisible(*masterStrip);

    // Channel resize handles are created lazily, one per top-level strip, in
    // layoutChannelResizeHandles().

    // Left-edge toggle rail
    toggleRail_ = std::make_unique<MixerToggleRail>();
    toggleRail_->onToggleChanged = [this]() {
        reconcileAnalysisDevices();
        resized();
        relayoutAllStrips();
    };
    addAndMakeVisible(*toggleRail_);

    widthPresets_ = std::make_unique<TrackWidthPresetButtons>();
    widthPresets_->onWidthChosen = [this](int width) { applyTrackWidthPreset(width); };
    toggleRail_->addAndMakeVisible(*widthPresets_);

    // Register as TrackManager listener
    TrackManager::getInstance().addListener(this);

    // Register as SelectionManager listener so multi-selected strips light up
    SelectionManager::getInstance().addListener(this);

    // Build channel strips from TrackManager
    rebuildChannelStrips();

    // Debug panel disabled - remove F12 toggle
    // debugPanel_ = std::make_unique<MixerDebugPanel>();
    // debugPanel_->setVisible(false);
    // debugPanel_->onMetricsChanged = [this]() { rebuildChannelStrips(); };
    // addAndMakeVisible(*debugPanel_);

    // Listen for MIDI device list changes, and for hardware channels opening or closing
    MidiBridge::getInstance().addMidiDeviceListListener(this);
    if (audioEngine_) {
        if (auto* hardware = audioEngine_->getAudioIO())
            hardware->addListener(this);
    }

    // The meter timer starts when the mixer is shown; see visibilityChanged().
}

void MixerView::midiDeviceListChanged() {
    juce::MessageManager::callAsync([this]() { tracksChanged(); });
}

void MixerView::hardwareChannelsChanged() {
    tracksChanged();
    masterStrip->refreshOutputSelector();
}

MixerView::~MixerView() {
    TrackDecorations::getInstance().removeChangeListener(this);
    Config::getInstance().removeListener(this);
    MidiBridge::getInstance().removeMidiDeviceListListener(this);
    if (audioEngine_) {
        if (auto* hardware = audioEngine_->getAudioIO())
            hardware->removeListener(this);
    }
    stopTimer();
    TrackManager::getInstance().removeListener(this);
    SelectionManager::getInstance().removeListener(this);

    // Explicitly clear all UI components before automatic member destruction
    // This ensures components release their LookAndFeel references before
    // mixerLookAndFeel_ is destroyed (member destruction happens in reverse order)
    for (auto& strip : channelStrips)
        strip->groupChildren_.clear();
    orderedStrips_.clear();
    channelStrips.clear();
    pinnedStrips.clear();
    masterStrip.reset();
    debugPanel_.reset();
    pinnedDivider_.reset();
    pinnedScroll_.reset();
    pinnedContainer.reset();
    pinnedViewport_.reset();
    scrollContainer_.reset();
    channelContainer.reset();
    channelViewport.reset();
    channelResizeHandles_.clear();
    toggleRail_.reset();
}

void MixerView::rebuildChannelStrips() {
    // Clear group children references before destroying strips
    for (auto& strip : channelStrips)
        strip->groupChildren_.clear();

    // Clear existing strips
    orderedStrips_.clear();
    channelStrips.clear();
    separatorViews_.clear();
    foldedChordStrip_.reset();
    stripDropTarget_ = {};
    if (stripDropLine_ != nullptr)
        stripDropLine_->setVisible(false);

    const auto& tracks = TrackManager::getInstance().getTracks();

    for (const auto& track : tracks) {
        if (track.isSeparator() && track.isVisibleIn(currentViewMode_)) {
            auto view = std::make_unique<TrackSeparatorView>(track.id);
            const TrackId separatorId = track.id;
            view->onDrag = [this, separatorId](const juce::MouseEvent& event) {
                if (event.getDistanceFromDragStart() >= 5)
                    updateStripDropTarget(separatorId, event);
            };
            view->onRelease = [this, separatorId](const juce::MouseEvent&) {
                dropDraggedStrip(separatorId);
            };
            separatorViews_.push_back(std::move(view));
            continue;
        }

        if (track.type == TrackType::Chord && track.isVisibleIn(currentViewMode_) &&
            track.isCollapsedIn(currentViewMode_)) {
            foldedChordStrip_ = std::make_unique<FoldedChordStrip>(track.id);
            continue;
        }

        // Hidden tracks, aux returns (drawn in their own section) and children
        // of a collapsed group are not strips. The rule lives in one place
        // because control surfaces address strips by position and have to agree
        // with what is on screen — see MixerStripOrder.hpp.
        if (!isMixerStrip(track, tracks, currentViewMode_))
            continue;

        auto strip = std::make_unique<ChannelStrip>(track, audioEngine_, false);
        strip->onClicked = [this](int trackId, bool isMaster) {
            // Find the index of this track in the visible strips
            for (size_t i = 0; i < channelStrips.size(); ++i) {
                if (channelStrips[i]->getTrackId() == trackId) {
                    selectChannel(static_cast<int>(i), isMaster);
                    break;
                }
            }
        };

        // Wire up send area resize callback (coalesced relayout of all strips)
        strip->onSendAreaResized = [this]() { relayoutAllStrips(); };

        strip->onHeadDrag = [this](TrackId id, const juce::MouseEvent& event) {
            updateStripDropTarget(id, event);
        };
        strip->onHeadDrop = [this](TrackId id) { dropDraggedStrip(id); };

        // Add expand/collapse toggle for tracks with children (groups, DrumGrid, etc.)
        if (track.hasChildren()) {
            bool isCollapsed = track.isCollapsedIn(currentViewMode_);
            TrackId trackId = track.id;
            strip->expandToggle_ = std::make_unique<FoldChevronButton>(
                isCollapsed ? FoldChevronButton::Direction::Right
                            : FoldChevronButton::Direction::Down);
            strip->expandToggle_->setTooltip(tr("tracks.show_children.tooltip"));
            strip->expandToggle_->onClick = [this, trackId]() {
                auto* t = TrackManager::getInstance().getTrack(trackId);
                if (t) {
                    bool collapsed = t->isCollapsedIn(currentViewMode_);
                    t->viewSettings.setCollapsed(currentViewMode_, !collapsed);
                }
                rebuildChannelStrips();
            };
            strip->addAndMakeVisible(*strip->expandToggle_);
        }

        if (track.type == TrackType::Chord) {
            const TrackId chordId = track.id;
            strip->expandToggle_ =
                std::make_unique<FoldChevronButton>(FoldChevronButton::Direction::Left);
            strip->expandToggle_->setTooltip("Fold the chord track");
            strip->expandToggle_->onClick = [chordId]() { setChordTrackFolded(chordId, true); };
            strip->addAndMakeVisible(*strip->expandToggle_);
        }

        channelStrips.push_back(std::move(strip));
    }

    // Second pass: build orderedStrips_ and wire up parent-child hierarchy.
    // Only real group children are nested for envelope rendering. Multi-out
    // tracks are routing-linked siblings, not child tracks, so they stay as
    // plain mixer strips like they do in arrangement/session.
    // Use addChildComponent (not addAndMakeVisible) to avoid intermediate layouts.

    std::unordered_map<int, ChannelStrip*> stripByTrackId;
    for (auto& strip : channelStrips)
        stripByTrackId[strip->getTrackId()] = strip.get();

    // In the order everything on screen has them: the chord track first.
    for (const auto listedId : TrackManager::getInstance().getVisibleTracks(currentViewMode_)) {
        const auto* trackInfo = TrackManager::getInstance().getTrack(listedId);
        if (trackInfo == nullptr)
            continue;

        const auto isThisSeparator = [listedId](const auto& view) {
            return view->getTrackId() == listedId;
        };
        if (const auto view = std::ranges::find_if(separatorViews_, isThisSeparator);
            view != separatorViews_.end()) {
            channelContainer->addChildComponent(**view);
            orderedStrips_.push_back(view->get());
            continue;
        }

        if (foldedChordStrip_ != nullptr && foldedChordStrip_->getTrackId() == listedId) {
            channelContainer->addChildComponent(*foldedChordStrip_);
            orderedStrips_.push_back(foldedChordStrip_.get());
            continue;
        }

        const auto stripIt = stripByTrackId.find(listedId);
        if (stripIt == stripByTrackId.end())
            continue;
        auto* strip = stripIt->second;

        // --- Nest inside parent group tracks ---
        if (trackInfo->hasParent()) {
            if (auto* parentTrack = TrackManager::getInstance().getTrack(trackInfo->parentId)) {
                if (parentTrack->isGroup() || parentTrack->hasChildren()) {
                    auto it = stripByTrackId.find(trackInfo->parentId);
                    if (it != stripByTrackId.end()) {
                        it->second->addChildComponent(*strip);
                        it->second->groupChildren_.push_back(strip);
                        continue;
                    }
                }
            }
        }

        // --- Top-level strip ---
        channelContainer->addChildComponent(*strip);
        orderedStrips_.push_back(strip);
    }

    // A group shows its children in childIds order, as the arrangement does.
    for (auto& strip : channelStrips) {
        const auto* group = TrackManager::getInstance().getTrack(strip->getTrackId());
        if (group == nullptr || strip->groupChildren_.empty())
            continue;
        std::ranges::stable_sort(strip->groupChildren_, {}, [group](juce::Component* child) {
            const auto* nested = dynamic_cast<ChannelStrip*>(child);
            const auto id = nested != nullptr ? nested->getTrackId() : INVALID_TRACK_ID;
            return std::ranges::distance(group->childIds.begin(),
                                         std::ranges::find(group->childIds, id));
        });
    }

    // Now make everything visible.
    // Group parent strips must not be opaque — they need to paint the envelope
    // border around/behind their children.
    for (auto* strip : orderedStrips_)
        strip->setVisible(true);
    for (auto& strip : channelStrips) {
        if (!strip->groupChildren_.empty())
            strip->setOpaque(false);
        for (auto* child : strip->groupChildren_)
            child->setVisible(true);
    }

    // Build the aux strips separately
    pinnedStrips.clear();
    for (const auto pinnedId : pinnedStripOrder(tracks, currentViewMode_)) {
        const auto* pinned = TrackManager::getInstance().getTrack(pinnedId);
        if (pinned == nullptr)
            continue;
        auto strip = std::make_unique<ChannelStrip>(*pinned, audioEngine_, false);
        strip->onClicked = [this](int trackId, bool isMaster) {
            for (size_t i = 0; i < channelStrips.size(); ++i) {
                if (channelStrips[i]->getTrackId() == trackId) {
                    selectChannel(static_cast<int>(i), isMaster);
                    return;
                }
            }
            for (const auto& pinnedStrip : pinnedStrips) {
                if (pinnedStrip->getTrackId() == trackId) {
                    // Select via TrackManager directly
                    SelectionManager::getInstance().selectTrack(trackId);
                    return;
                }
            }
        };
        pinnedContainer->addAndMakeVisible(*strip);
        pinnedStrips.push_back(std::move(strip));
    }

    // Update master strip visibility
    const auto& master = TrackManager::getInstance().getMasterChannel();
    bool masterVisible = master.isVisibleIn(currentViewMode_);
    masterStrip->setVisible(masterVisible);

    updateStripShades();

    // Sync selection with TrackManager's current selection
    trackSelectionChanged(TrackManager::getInstance().getSelectedTrack());

    // New tracks may need analyzer devices added (e.g. saved-on toggle).
    reconcileAnalysisDevices();

    // Newly built strips need their analyzer plugin pointers resolved. The
    // immediate refresh handles the steady-state case; the deferred one
    // catches project load, where PluginManagerSync may not yet have attached
    // the actual plugins to AudioBridge by the time we get here.
    for (auto& strip : channelStrips)
        strip->refreshMiniAnalyzers();
    for (auto& strip : pinnedStrips)
        strip->refreshMiniAnalyzers();
    if (masterStrip)
        masterStrip->refreshMiniAnalyzers();
    juce::Component::SafePointer<MixerView> safeThis(this);
    juce::MessageManager::callAsync([safeThis]() {
        if (auto* self = safeThis.getComponent()) {
            for (auto& strip : self->channelStrips)
                strip->refreshMiniAnalyzers();
            for (auto& strip : self->pinnedStrips)
                strip->refreshMiniAnalyzers();
            if (self->masterStrip)
                self->masterStrip->refreshMiniAnalyzers();
        }
    });

    namesAtBuild_.take();
    resized();
}

void MixerView::tracksChanged() {
    // Rebuild all channel strips when tracks are added/removed/reordered
    rebuildChannelStrips();
}

void MixerView::trackPropertyChanged(int trackId) {
    // Update the specific channel strip - find it by track ID since indices may differ
    const auto* track = TrackManager::getInstance().getTrack(trackId);
    if (!track)
        return;

    if (trackId == MASTER_TRACK_ID) {
        if (masterStrip) {
            masterStrip->resized();
            masterStrip->repaint();
            resized();
        }
        return;
    }

    // A new colour can change which neighbours match.
    const auto hasNewColour = [&](const auto& strips) {
        return std::ranges::any_of(strips, [&](const auto& strip) {
            return strip->getTrackId() == trackId && strip->getTrackColour() != track->colour;
        });
    };
    if (hasNewColour(channelStrips) || hasNewColour(pinnedStrips))
        updateStripShades();

    for (auto& strip : channelStrips) {
        if (strip->getTrackId() == trackId) {
            strip->updateFromTrack(*track);
            return;
        }
    }

    for (auto& strip : pinnedStrips) {
        if (strip->getTrackId() == trackId) {
            strip->updateFromTrack(*track);
            return;
        }
    }

    for (auto& view : separatorViews_) {
        if (view->getTrackId() == trackId) {
            view->repaint();
            return;
        }
    }

    if (foldedChordStrip_ != nullptr && foldedChordStrip_->getTrackId() == trackId)
        foldedChordStrip_->repaint();
}

void MixerView::trackDevicesChanged(TrackId trackId) {
    const auto* track = TrackManager::getInstance().getTrack(trackId);
    if (track) {
        for (auto& strip : channelStrips) {
            if (strip->getTrackId() == trackId) {
                strip->updateFromTrack(*track, true);
                break;
            }
        }
        for (auto& strip : pinnedStrips) {
            if (strip->getTrackId() == trackId) {
                strip->updateFromTrack(*track, true);
                break;
            }
        }
    }
    // Re-resolve the changed strip's mini analyzer plugin pointers
    if (trackId == MASTER_TRACK_ID) {
        if (masterStrip)
            masterStrip->refreshMiniAnalyzers();
    } else {
        for (auto& strip : channelStrips) {
            if (strip->getTrackId() == trackId) {
                strip->refreshMiniAnalyzers();
                break;
            }
        }
    }
    // Sends region is uniform across strips (max-sends-on-any-track), so a
    // change on one strip forces a relayout on every strip and the master.
    relayoutAllStrips();
}

void MixerView::devicePropertyChanged(const ChainNodePath& devicePath) {
    // A device's bypass/gain/label changed. Sync the matching mini-chain row's
    // bypass dot in place. We deliberately do NOT rebuild rows here: this fires
    // synchronously from a row's own bypass toggle, so a rebuild would destroy
    // the row mid-callback. setBypassedState only repaints, which is re-entrant-safe.
    const TrackId trackId = devicePath.trackId;
    const DeviceId deviceId = devicePath.getDeviceId();
    if (trackId == INVALID_TRACK_ID || deviceId == INVALID_DEVICE_ID)
        return;

    const auto* device = TrackManager::getInstance().getDeviceInChainByPath(devicePath);
    if (device == nullptr)
        return;

    for (auto& strip : channelStrips) {
        if (strip->getTrackId() == trackId) {
            strip->miniChain_.syncBypass(deviceId, device->bypassed);
            return;
        }
    }
    for (auto& strip : pinnedStrips) {
        if (strip->getTrackId() == trackId) {
            strip->miniChain_.syncBypass(deviceId, device->bypassed);
            return;
        }
    }
}

void MixerView::masterChannelChanged() {
    // Update master strip visibility
    const auto& master = TrackManager::getInstance().getMasterChannel();
    bool masterVisible = master.isVisibleIn(currentViewMode_);
    masterStrip->setVisible(masterVisible);
    resized();
}

void MixerView::paint(juce::Graphics& g) {
    MAGDA_MONITOR_SCOPE("UIFrame");
    g.fillAll(ActiveTheme::getColour(ActiveTheme::BACKGROUND));

    // Left border (visible when side panel is collapsed)
    g.setColour(ActiveTheme::getColour(ActiveTheme::SEPARATOR));
    g.fillRect(0, 0, 1, getHeight());

    // The master's foot, level with the channel strips'.
    if (masterStrip->isVisible()) {
        const auto strip = masterStrip->getBounds().toFloat();
        g.setColour(ActiveTheme::getColour(ActiveTheme::SESSION_CONTROL_BORDER));
        g.drawRoundedRectangle(
            strip.withY(strip.getBottom())
                .withHeight(static_cast<float>(MainViewScrollContainer::SLIM_BAR_HEIGHT))
                .reduced(0.5f, 1.5f),
            3.0f, 1.0f);
    }
}

void MixerView::paintOverChildren(juce::Graphics& g) {
    // Plugin drag overlay
    if (showPluginDropOverlay_) {
        if (const auto* strip = dropTargetStrip_.getComponent()) {
            // Highlight what shows of the strip being hovered
            auto stripBounds = getLocalArea(strip, strip->getLocalBounds());
            if (const auto* viewport = strip->findParentComponentOfClass<juce::Viewport>())
                stripBounds = stripBounds.getIntersection(viewport->getBounds());
            g.setColour(ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY).withAlpha(0.25f));
            g.fillRect(stripBounds);
            g.setColour(ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY).withAlpha(0.6f));
            g.drawRect(stripBounds, 2);
        } else {
            // Hovering empty area — show "new track" indicator at right edge of channel area
            auto vpBounds = channelViewport->getBounds();
            int indicatorWidth = DEFAULT_CHANNEL_WIDTH;
            int indicatorX = vpBounds.getRight() - indicatorWidth;
            // Clamp to viewport area
            indicatorX = std::max(indicatorX, vpBounds.getX());
            auto indicatorBounds = juce::Rectangle<int>(indicatorX, vpBounds.getY(), indicatorWidth,
                                                        vpBounds.getHeight());
            g.setColour(ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY).withAlpha(0.15f));
            g.fillRect(indicatorBounds);
            g.setColour(ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY).withAlpha(0.4f));
            g.drawRect(indicatorBounds, 2);

            // Draw "+" icon
            auto centre = indicatorBounds.getCentre().toFloat();
            g.setColour(ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY).withAlpha(0.7f));
            g.drawLine(centre.getX() - 10, centre.getY(), centre.getX() + 10, centre.getY(), 2.0f);
            g.drawLine(centre.getX(), centre.getY() - 10, centre.getX(), centre.getY() + 10, 2.0f);
        }
    }
}

int MixerView::orderedStripWidth(const juce::Component& strip) {
    if (const auto* channel = dynamic_cast<const ChannelStrip*>(&strip))
        return getTopLevelStripWidth(*channel);
    if (const auto* separator = dynamic_cast<const TrackSeparatorView*>(&strip))
        return effectiveMixerChannelWidth(separator->getTrackId());
    return FoldedChordStrip::WIDTH;
}

TrackId MixerView::getSelectedChannelTrackId() const {
    return selectedIsMaster ? INVALID_TRACK_ID : SelectionManager::getInstance().getSelectedTrack();
}

int MixerView::getTopLevelStripWidth(const ChannelStrip& strip) {
    int width = strip.preferredChannelWidth();
    for (auto* child : strip.groupChildren_) {
        if (auto* childStrip = dynamic_cast<ChannelStrip*>(child))
            width += childStrip->preferredChannelWidth();
        else
            width += DEFAULT_CHANNEL_WIDTH;
    }
    return width;
}

std::vector<TrackId> MixerView::getLayoutEditTargets(TrackId clickedId, bool allVisible) const {
    // A separator's range is its own, so it only ever resizes alone.
    const auto isSeparator = [](TrackId trackId) {
        const auto* track = TrackManager::getInstance().getTrack(trackId);
        return track != nullptr && track->isSeparator();
    };
    if (isSeparator(clickedId))
        return {clickedId};

    std::vector<TrackId> targets;
    auto& selection = SelectionManager::getInstance();
    if (!allVisible && selection.isTrackSelected(clickedId) &&
        selection.getSelectedTrackCount() > 1) {
        const auto& selected = selection.getSelectedTracks();
        targets.assign(selected.begin(), selected.end());
        std::erase_if(targets, isSeparator);
        return targets;
    }

    if (allVisible) {
        for (const auto& track : TrackManager::getInstance().getTracks()) {
            if (track.isVisibleIn(currentViewMode_) && !track.isSeparator())
                targets.push_back(track.id);
        }
        if (TrackManager::getInstance().getMasterChannel().isVisibleIn(currentViewMode_))
            targets.push_back(MASTER_TRACK_ID);
        return targets;
    }

    targets.push_back(clickedId);
    return targets;
}

void MixerView::applyChannelWidthDelta(TrackId clickedId, int deltaX,
                                       const juce::ModifierKeys& mods) {
    const bool sameValue = mods.isAltDown();
    if (channelWidthResizeTargets_.empty()) {
        channelWidthResizeTargets_ = getLayoutEditTargets(clickedId, sameValue);
        channelWidthResizeClickedStartWidth_ = effectiveMixerChannelWidth(clickedId);
        channelWidthResizeStartValues_.clear();
        channelWidthResizeStartEffective_.clear();
        for (auto tid : channelWidthResizeTargets_) {
            channelWidthResizeStartValues_[tid] = storedMixerChannelWidth(tid);
            channelWidthResizeStartEffective_[tid] = effectiveMixerChannelWidth(tid);
        }
    }

    const int sameWidth =
        clampMixerChannelWidth(clickedId, channelWidthResizeClickedStartWidth_ + deltaX);
    auto& tm = TrackManager::getInstance();

    for (auto tid : channelWidthResizeTargets_) {
        const int baseWidth = sameValue ? channelWidthResizeClickedStartWidth_
                                        : channelWidthResizeStartEffective_[tid];
        const int newWidth = clampMixerChannelWidth(tid, baseWidth + deltaX);
        tm.setTrackMixerChannelWidth(tid, sameValue ? sameWidth : newWidth);
    }

    isResizeDragging_ = true;
    if (!pendingResizeUpdate_) {
        pendingResizeUpdate_ = true;
        juce::Component::SafePointer<MixerView> safeThis(this);
        juce::MessageManager::callAsync([safeThis]() {
            if (auto* self = safeThis.getComponent()) {
                if (self->pendingResizeUpdate_) {
                    self->pendingResizeUpdate_ = false;
                    self->resized();
                }
            }
        });
    }
}

void MixerView::finishChannelWidthResize(const juce::ModifierKeys& /*mods*/) {
    isResizeDragging_ = false;
    pendingResizeUpdate_ = false;
    commitChannelWidthResize();
    resized();
}

void MixerView::resetChannelWidths(TrackId clickedId, const juce::ModifierKeys& mods) {
    std::vector<std::unique_ptr<UndoableCommand>> commands;
    for (auto tid : getLayoutEditTargets(clickedId, mods.isAltDown())) {
        const int oldWidth = storedMixerChannelWidth(tid);
        if (oldWidth != 0)
            commands.push_back(
                std::make_unique<SetTrackMixerChannelWidthCommand>(tid, oldWidth, 0));
    }
    executeMixerLayoutCommands("Reset Mixer Channel Width", std::move(commands));
    resized();
}

void MixerView::commitChannelWidthResize() {
    std::vector<std::unique_ptr<UndoableCommand>> commands;
    for (auto tid : channelWidthResizeTargets_) {
        const auto oldIt = channelWidthResizeStartValues_.find(tid);
        if (oldIt == channelWidthResizeStartValues_.end())
            continue;
        const int oldWidth = oldIt->second;
        const int newWidth = storedMixerChannelWidth(tid);
        if (oldWidth != newWidth) {
            commands.push_back(
                std::make_unique<SetTrackMixerChannelWidthCommand>(tid, oldWidth, newWidth));
        }
    }

    channelWidthResizeTargets_.clear();
    channelWidthResizeStartValues_.clear();
    channelWidthResizeStartEffective_.clear();
    executeMixerLayoutCommands("Resize Mixer Channel Width", std::move(commands));
}

void MixerView::applyTrackWidthPreset(int width) {
    std::vector<std::unique_ptr<UndoableCommand>> commands;
    for (auto tid : getLayoutEditTargets(MASTER_TRACK_ID, true)) {
        const int oldWidth = storedMixerChannelWidth(tid);
        if (tid != MASTER_TRACK_ID && oldWidth != width)
            commands.push_back(
                std::make_unique<SetTrackMixerChannelWidthCommand>(tid, oldWidth, width));
    }
    executeMixerLayoutCommands("Set Mixer Channel Widths", std::move(commands));
    resized();
}

void MixerView::executeMixerLayoutCommands(const juce::String& description,
                                           std::vector<std::unique_ptr<UndoableCommand>> commands) {
    if (commands.empty())
        return;

    auto& undo = UndoManager::getInstance();
    CompoundOperationScope scope(description);
    for (auto& command : commands)
        undo.executeCommand(std::move(command));
}

void MixerView::resized() {
    auto bounds = getLocalBounds();
    scrollContainer_->setBounds(getLocalBounds());
    scrollContainer_->setAutoHideEnabled(Config::getInstance().getMainViewScrollbarsAutoHide());
    pinnedScroll_->setBounds(getLocalBounds());
    pinnedScroll_->setAutoHideEnabled(Config::getInstance().getMainViewScrollbarsAutoHide());

    // Left-edge toggle rail (always visible)
    if (toggleRail_) {
        toggleRail_->setBounds(bounds.removeFromLeft(MixerToggleRail::RAIL_WIDTH));
        widthPresets_->setBounds(
            TrackWidthPresetButtons::boundsInRail(toggleRail_->getLocalBounds()));
    }

    // Master strip on the right (only if visible)
    if (masterStrip->isVisible()) {
        // Ends level with the channel strips, above their feet.
        masterStrip->setBounds(bounds.removeFromRight(effectiveMixerChannelWidth(MASTER_TRACK_ID))
                                   .withTrimmedBottom(MainViewScrollContainer::SLIM_BAR_HEIGHT));
    }

    // 1px left border padding (visible when side panel is collapsed)
    bounds.removeFromLeft(1);

    // If orderedStrips_ hasn't been populated yet, fall back to channelStrips
    if (orderedStrips_.empty() && !channelStrips.empty()) {
        for (auto& s : channelStrips)
            orderedStrips_.push_back(s.get());
    }

    // Size the channel container — group strips may be wider than channelWidth
    int containerWidth = 0;
    for (auto* strip : orderedStrips_) {
        int stripWidth = orderedStripWidth(*strip);
        containerWidth += stripWidth;
    }

    layoutPinnedStrips(bounds);

    const bool needsHorizontalScrollBar = containerWidth > bounds.getWidth();
    scrollContainer_->setAxisLayout(
        MainViewScrollContainer::Axis::Horizontal,
        bounds.withTop(bounds.getBottom() - MainViewScrollContainer::SLIM_BAR_HEIGHT),
        needsHorizontalScrollBar);
    scrollContainer_->setAxisLayout(MainViewScrollContainer::Axis::Vertical, {}, false);

    // Channel viewport takes the full height; the shared scrollbar overlays the strips' feet.
    channelViewport->setBounds(bounds);

    int containerHeight = bounds.getHeight();
    channelContainer->setSize(containerWidth, containerHeight);

    // Position all strips with cumulative x (group strips span multiple columns)
    int xPos = 0;
    for (auto* strip : orderedStrips_) {
        int stripWidth = orderedStripWidth(*strip);
        strip->setBounds(xPos, 0, stripWidth, containerHeight);
        xPos += stripWidth;
    }

    layoutChannelResizeHandles(containerHeight);
    scrollContainer_->syncFromViewport();
    scrollContainer_->toFront(false);
}

void MixerView::layoutPinnedStrips(juce::Rectangle<int>& bounds) {
    laidOutAuxWidth_ = Config::getInstance().getAuxSectionWidth();
    int pinnedWidth = 0;
    for (const auto& strip : pinnedStrips)
        pinnedWidth += strip->preferredChannelWidth();

    juce::Rectangle<int> area;
    if (pinnedWidth > 0) {
        const int available = bounds.getWidth() - PINNED_SPACER_WIDTH;
        const auto limits = pinned_section::sizeLimits(
            pinnedWidth, available, DEFAULT_CHANNEL_WIDTH, DEFAULT_CHANNEL_WIDTH);
        area = bounds.removeFromRight(
            pinned_section::visibleSize(limits, available / 4, laidOutAuxWidth_));
        pinnedDivider_->setBounds(bounds.removeFromRight(PINNED_SPACER_WIDTH));
        pinnedDivider_->setVisible(limits.min < limits.max);
    } else {
        pinnedDivider_->setVisible(false);
    }

    pinnedViewport_->setBounds(area);
    pinnedContainer->setSize(pinnedWidth, area.getHeight());
    int xPos = 0;
    for (auto& strip : pinnedStrips) {
        const int stripWidth = strip->preferredChannelWidth();
        strip->setBounds(xPos, 0, stripWidth, area.getHeight());
        xPos += stripWidth;
    }

    pinnedScroll_->setAxisLayout(
        MainViewScrollContainer::Axis::Horizontal,
        area.withTop(area.getBottom() - MainViewScrollContainer::SLIM_BAR_HEIGHT),
        pinnedWidth > area.getWidth());
    pinnedScroll_->setAxisLayout(MainViewScrollContainer::Axis::Vertical, {}, false);
    pinnedScroll_->syncFromViewport();
    pinnedScroll_->toFront(false);
}

void MixerView::wireChannelResizeHandle(ChannelResizeHandle& handle) {
    handle.onResize = [this, &handle](int deltaX, const juce::ModifierKeys& mods) {
        const TrackId trackId = handle.targetTrackId();
        if (trackId != INVALID_TRACK_ID)
            applyChannelWidthDelta(trackId, deltaX, mods);
    };
    handle.onResizeEnd = [this](const juce::ModifierKeys& mods) { finishChannelWidthResize(mods); };
    handle.onReset = [this, &handle](const juce::ModifierKeys& mods) {
        const TrackId trackId = handle.targetTrackId();
        if (trackId != INVALID_TRACK_ID)
            resetChannelWidths(trackId, mods);
    };
}

void MixerView::layoutChannelResizeHandles(int containerHeight) {
    // Keep one handle per top-level strip (grow/shrink the pool as strips
    // change). Each sits on its strip's right edge, so there's a grab point
    // between every pair of headers — and they all resize the shared width.
    while (channelResizeHandles_.size() < orderedStrips_.size()) {
        auto handle = std::make_unique<ChannelResizeHandle>();
        wireChannelResizeHandle(*handle);
        channelContainer->addAndMakeVisible(*handle);
        channelResizeHandles_.push_back(std::move(handle));
    }
    while (channelResizeHandles_.size() > orderedStrips_.size())
        channelResizeHandles_.pop_back();

    constexpr int handleWidth = 8;
    int xPos = 0;
    for (size_t i = 0; i < orderedStrips_.size(); ++i) {
        auto* strip = orderedStrips_[i];
        xPos += orderedStripWidth(*strip);
        auto* cs = dynamic_cast<ChannelStrip*>(strip);
        auto* separator = dynamic_cast<TrackSeparatorView*>(strip);
        channelResizeHandles_[i]->setVisible(cs != nullptr || separator != nullptr);
        channelResizeHandles_[i]->setTargetTrackId(cs          ? cs->getTrackId()
                                                   : separator ? separator->getTrackId()
                                                               : INVALID_TRACK_ID);
        channelResizeHandles_[i]->setBounds(xPos - handleWidth / 2, 0, handleWidth,
                                            containerHeight);
        channelResizeHandles_[i]->toFront(false);
    }
}

std::vector<MixerView::StripColumn> MixerView::stripColumns() const {
    std::vector<StripColumn> columns;
    const auto rangeOf = [this](const juce::Component& strip, int width) {
        const int left = channelContainer->getLocalPoint(&strip, juce::Point<int>()).x;
        return juce::Range<int>::withStartAndLength(left, width);
    };

    std::function<void(const ChannelStrip&, TrackId)> addChannel = [&](const ChannelStrip& strip,
                                                                       TrackId parentId) {
        const auto* track = TrackManager::getInstance().getTrack(strip.getTrackId());
        columns.push_back({rangeOf(strip, strip.preferredChannelWidth()), strip.getTrackId(),
                           parentId, track != nullptr && track->isGroup()});
        for (auto* child : strip.groupChildren_)
            if (const auto* nested = dynamic_cast<const ChannelStrip*>(child))
                addChannel(*nested, strip.getTrackId());
    };

    for (const auto* strip : orderedStrips_) {
        if (const auto* channel = dynamic_cast<const ChannelStrip*>(strip))
            addChannel(*channel, INVALID_TRACK_ID);
        else if (const auto* separator = dynamic_cast<const TrackSeparatorView*>(strip))
            columns.push_back({rangeOf(*strip, strip->getWidth()), separator->getTrackId()});
        else if (const auto* folded = dynamic_cast<const FoldedChordStrip*>(strip))
            columns.push_back({rangeOf(*strip, strip->getWidth()), folded->getTrackId()});
    }
    return columns;
}

MixerView::StripDropTarget MixerView::findStripDropTarget(TrackId draggedId, int x) const {
    auto& tm = TrackManager::getInstance();
    const auto* dragged = tm.getTrack(draggedId);
    if (dragged == nullptr || dragged->type == TrackType::Chord ||
        traitsOf(dragged->type).isDeviceOwned)
        return {};

    const auto columns = stripColumns();
    if (columns.empty())
        return {};

    const auto moving = stripsToMove(draggedId);
    const auto isChord = [&tm](TrackId id) {
        const auto* track = tm.getTrack(id);
        return track != nullptr && track->type == TrackType::Chord;
    };

    // The gap in front of the first column from here on that stays where it is. The
    // chord track keeps the first place, so nothing lands in front of it.
    const auto gapAt = [&](TrackId parentId, size_t from, int lineX) -> StripDropTarget {
        if (parentId != INVALID_TRACK_ID && !canEnterGroup(draggedId, parentId))
            return {};
        TrackId beforeId = INVALID_TRACK_ID;
        for (size_t j = from; j < columns.size() && beforeId == INVALID_TRACK_ID; ++j) {
            const auto& next = columns[j];
            if (next.parentId == parentId && !std::ranges::contains(moving, next.trackId) &&
                !isChord(next.trackId))
                beforeId = next.trackId;
        }
        return {.valid = true, .parentId = parentId, .beforeId = beforeId, .lineX = lineX};
    };

    if (x >= columns.back().x.getEnd())
        return gapAt(INVALID_TRACK_ID, columns.size(), columns.back().x.getEnd());

    for (size_t i = 0; i < columns.size(); ++i) {
        const auto& column = columns[i];
        if (!column.x.contains(x))
            continue;
        if (std::ranges::contains(moving, column.trackId))
            return {};

        const int quarter = column.x.getLength() / 4;
        if (x < column.x.getStart() + quarter && !isChord(column.trackId))
            return gapAt(column.parentId, i, column.x.getStart());

        if (x >= column.x.getEnd() - quarter || isChord(column.trackId)) {
            // Past a group's own column is in front of its first child.
            const bool opensGroup = column.isGroup && i + 1 < columns.size() &&
                                    columns[i + 1].parentId == column.trackId;
            return gapAt(opensGroup ? column.trackId : column.parentId, i + 1, column.x.getEnd());
        }

        const TrackId groupId = column.isGroup ? column.trackId : column.parentId;
        if (groupId != INVALID_TRACK_ID && dragged->parentId != groupId &&
            canEnterGroup(draggedId, groupId))
            return {.valid = true, .ontoGroup = true, .parentId = groupId};
        return {};
    }
    return {};
}

void MixerView::updateStripShades() {
    std::vector<TrackId> order;
    for (const auto& column : stripColumns())
        order.push_back(column.trackId);
    order.push_back(INVALID_TRACK_ID);  // The gap before the section beside the master.
    for (const auto& strip : pinnedStrips)
        order.push_back(strip->getTrackId());

    const auto shades = trackShades(order);
    for (auto* strips : {&channelStrips, &pinnedStrips})
        for (auto& strip : *strips)
            strip->setShade(shadeOf(shades, strip->getTrackId()));
}

void MixerView::showStripDropTarget(const StripDropTarget& target) {
    stripDropTarget_ = target;

    const TrackId groupId = target.valid && target.ontoGroup ? target.parentId : INVALID_TRACK_ID;
    for (auto& strip : channelStrips)
        strip->setGroupDropTarget(strip->getTrackId() == groupId);

    const bool showLine = target.valid && !target.ontoGroup;
    if (showLine && stripDropLine_ == nullptr) {
        stripDropLine_ = std::make_unique<StripDropLine>();
        channelContainer->addChildComponent(*stripDropLine_);
    }
    if (stripDropLine_ != nullptr) {
        stripDropLine_->setVisible(showLine);
        if (showLine) {
            stripDropLine_->setBounds(target.lineX - 2, 0, 4, channelContainer->getHeight());
            stripDropLine_->toFront(false);
        }
    }
}

void MixerView::updateStripDropTarget(TrackId draggedId, const juce::MouseEvent& event) {
    const auto inViewport = event.getEventRelativeTo(channelViewport.get()).getPosition();
    channelViewport->autoScroll(inViewport.x, inViewport.y, 30, 16);

    const int x = event.getEventRelativeTo(channelContainer.get()).x;
    showStripDropTarget(channelViewport->getViewArea().getHorizontalRange().contains(x)
                            ? findStripDropTarget(draggedId, x)
                            : StripDropTarget{});
}

void MixerView::dropDraggedStrip(TrackId draggedId) {
    const auto target = stripDropTarget_;
    showStripDropTarget({});
    if (!target.valid)
        return;

    auto moving = stripsToMove(draggedId);
    if (target.parentId != INVALID_TRACK_ID)
        std::erase_if(moving,
                      [&target](TrackId id) { return !canEnterGroup(id, target.parentId); });

    // Deferred: the strips rebuild in response, and the caller is one of them.
    const TrackId parentId = target.parentId;
    const TrackId beforeId = target.beforeId;
    juce::MessageManager::callAsync(
        [moving, parentId, beforeId] { moveTracksToPlace(moving, parentId, beforeId); });
}

void MixerView::reconcileAnalysisDevices() {
    auto& tm = TrackManager::getInstance();
    const auto& cfg = Config::getInstance();
    const bool wantOsc = cfg.getMixerShowOscilloscope();
    const bool wantSpec = cfg.getMixerShowSpectrum();

    auto reconcileOne = [&](TrackId tid, const juce::String& pluginId,
                            const juce::String& displayName, bool want) {
        DeviceId existing = tm.findMixerAnalysisDevice(tid, pluginId);
        const bool has = (existing != INVALID_DEVICE_ID);
        if (want && !has) {
            DeviceInfo device;
            device.name = displayName;
            device.manufacturer = "MAGDA";
            device.pluginId = pluginId;
            device.deviceType = DeviceType::Analysis;
            device.format = PluginFormat::Internal;
            tm.addDeviceToMixerAnalysis(tid, device);
        }
    };

    for (const auto& t : tm.getTracks()) {
        if (t.type == TrackType::Master || !t.carriesSignal())
            continue;
        reconcileOne(t.id, "oscilloscope", "Oscilloscope", wantOsc);
        reconcileOne(t.id, "spectrumanalyzer", "Spectrum Analyzer", wantSpec);
    }
    reconcileOne(MASTER_TRACK_ID, "oscilloscope", "Oscilloscope", wantOsc);
    reconcileOne(MASTER_TRACK_ID, "spectrumanalyzer", "Spectrum Analyzer", wantSpec);
}

void MixerView::relayoutAllStrips() {
    if (!pendingSendResizeUpdate_) {
        pendingSendResizeUpdate_ = true;
        juce::Component::SafePointer<MixerView> safeThis(this);
        juce::MessageManager::callAsync([safeThis]() {
            if (auto* self = safeThis.getComponent()) {
                if (self->pendingSendResizeUpdate_) {
                    self->pendingSendResizeUpdate_ = false;
                    for (auto& strip : self->channelStrips) {
                        strip->resized();
                        strip->repaint();
                    }
                    for (auto& strip : self->pinnedStrips) {
                        strip->resized();
                        strip->repaint();
                    }
                    if (self->masterStrip) {
                        self->masterStrip->resized();
                        self->masterStrip->repaint();
                    }
                }
            }
        });
    }
}

void MixerView::timerCallback() {
    // A highlight fades on the meter clock; one more frame clears its last step.
    const bool highlighting =
        TrackDecorations::getInstance().anyHighlightAt(juce::Time::getMillisecondCounterHiRes());
    if (highlighting || highlighting_)
        repaint();
    highlighting_ = highlighting;

    // Skip meter updates during resize drag to avoid repaints
    if (isResizeDragging_)
        return;

    // Read metering data from the audio engine
    if (!audioEngine_)
        return;

    auto& meters = audioEngine_->meters();
    auto& meteringBuffer = meters.mixer;

    // Auto-clear held peaks on the rising edge of playback so the readouts
    // reflect the current take rather than the loudest-ever value. Clicking a
    // peak label resets it manually at any time (see ClickableLabel wiring).
    const bool isPlaying = audioEngine_->isPlaying();
    if (isPlaying && !wasPlaying_) {
        for (auto& strip : channelStrips)
            strip->resetPeak();
        for (auto& strip : pinnedStrips)
            strip->resetPeak();
        if (masterStrip)
            masterStrip->resetPeak();
    }
    wasPlaying_ = isPlaying;

    // A faceplate whose device has just been published re-reads its settings
    // here: the model's notification ran before the publish (#2663).
    if (const auto published = audioEngine_->publishCount(); published != seenPublishCount_) {
        seenPublishCount_ = published;
        refreshAllAnalyserSettings();
    }

    // Update channel strip meters
    for (auto& strip : channelStrips) {
        int trackId = strip->getTrackId();
        MeterData data;
        if (drainPeak(meteringBuffer, trackId, data)) {
            strip->setMeterLevels(data.peakL, data.peakR);
        }
    }

    // Update aux channel strip meters
    for (auto& strip : pinnedStrips) {
        int trackId = strip->getTrackId();
        MeterData data;
        if (drainPeak(meteringBuffer, trackId, data)) {
            strip->setMeterLevels(data.peakL, data.peakR);
        }
    }

    // Update master strip meters
    if (masterStrip) {
        float masterPeakL = meters.getMasterPeakL();
        float masterPeakR = meters.getMasterPeakR();
        masterStrip->setPeakLevels(masterPeakL, masterPeakR);
    }
}

void MixerView::visibilityChanged() {
    if (!isVisible()) {
        stopTimer();
        return;
    }

    if (namesAtBuild_.isStale())
        rebuildChannelStrips();

    // The rings filled while nothing read them; what they hold is not what plays now.
    if (audioEngine_ != nullptr) {
        auto& ring = audioEngine_->meters().mixer;
        MeterData stale;
        for (auto* strips : {&channelStrips, &pinnedStrips})
            for (auto& strip : *strips)
                drainPeak(ring, strip->getTrackId(), stale);
        seenPublishCount_ = audioEngine_->publishCount();
    }
    refreshAllAnalyserSettings();
    startTimer(33);
}

void MixerView::refreshAllAnalyserSettings() {
    for (auto& strip : channelStrips)
        strip->refreshAnalyserSettings();
    for (auto& strip : pinnedStrips)
        strip->refreshAnalyserSettings();
    if (masterStrip)
        masterStrip->refreshAnalyserSettings();
}

bool MixerView::keyPressed(const juce::KeyPress& /*key*/) {
    // Debug panel disabled
    return false;
}

bool MixerView::isInChannelResizeZone(const juce::Point<int>& /*pos*/) {
    // Not used anymore - resize handle component handles this
    return false;
}

void MixerView::mouseMove(const juce::MouseEvent& /*event*/) {
    // Resize handled by ChannelResizeHandle
}

void MixerView::mouseDown(const juce::MouseEvent& /*event*/) {
    // Resize handled by ChannelResizeHandle
}

void MixerView::mouseDrag(const juce::MouseEvent& /*event*/) {
    // Resize handled by ChannelResizeHandle
}

void MixerView::mouseUp(const juce::MouseEvent& /*event*/) {
    // Resize handled by ChannelResizeHandle
}

// ChannelResizeHandle implementation
MixerView::ChannelResizeHandle::ChannelResizeHandle() {
    setTooltip(tr("mixer.strip_width.tooltip"));
}

void MixerView::ChannelResizeHandle::paint(juce::Graphics& /*g*/) {
    // Invisible — cursor change on hover is the only affordance
}

void MixerView::ChannelResizeHandle::mouseEnter(const juce::MouseEvent& /*event*/) {
    isHovering_ = true;
    setMouseCursor(juce::MouseCursor::LeftRightResizeCursor);
    repaint();
}

void MixerView::ChannelResizeHandle::mouseExit(const juce::MouseEvent& /*event*/) {
    isHovering_ = false;
    setMouseCursor(juce::MouseCursor::NormalCursor);
    repaint();
}

void MixerView::ChannelResizeHandle::mouseDown(const juce::MouseEvent& event) {
    isDragging_ = true;
    hasConfirmedHorizontalDrag_ = false;
    dragStartX_ = event.getScreenX();
    lastMods_ = event.mods;
}

void MixerView::ChannelResizeHandle::mouseDrag(const juce::MouseEvent& event) {
    if (!isDragging_ || !onResize)
        return;

    if (!hasConfirmedHorizontalDrag_) {
        int dx = std::abs(event.getDistanceFromDragStartX());
        int dy = std::abs(event.getDistanceFromDragStartY());
        if (dx < 4 && dy < 4)
            return;
        if (dy > dx) {
            isDragging_ = false;
            return;
        }
        hasConfirmedHorizontalDrag_ = true;
    }

    int deltaX = event.getScreenX() - dragStartX_;
    lastMods_ = event.mods;
    onResize(deltaX, event.mods);
}

void MixerView::ChannelResizeHandle::mouseUp(const juce::MouseEvent& event) {
    isDragging_ = false;
    if (onResizeEnd)
        onResizeEnd(event.mods);
    repaint();
}

void MixerView::ChannelResizeHandle::mouseDoubleClick(const juce::MouseEvent& event) {
    if (onReset)
        onReset(event.mods);
}

void MixerView::selectChannel(int index, bool isMaster) {
    // Deselect all channel strips (including aux)
    for (auto& strip : channelStrips) {
        strip->setSelected(false);
    }
    for (auto& strip : pinnedStrips) {
        strip->setSelected(false);
    }

    // Select the clicked channel
    if (isMaster) {
        selectedChannelIndex = -1;
        selectedIsMaster = true;
        SelectionManager::getInstance().selectTrack(MASTER_TRACK_ID);
    } else {
        if (index >= 0 && index < static_cast<int>(channelStrips.size())) {
            channelStrips[index]->setSelected(true);
            // Notify SelectionManager of selection (which syncs with TrackManager)
            SelectionManager::getInstance().selectTrack(channelStrips[index]->getTrackId());
        }
        selectedChannelIndex = index;
        selectedIsMaster = false;
    }

    // Notify listener
    if (onChannelSelected) {
        onChannelSelected(selectedChannelIndex, selectedIsMaster);
    }
}

void MixerView::trackSelectionChanged(TrackId /*trackId*/) {
    syncSelectionVisuals();
}

void MixerView::selectionTypeChanged(SelectionType /*newType*/) {
    syncSelectionVisuals();
}

void MixerView::multiTrackSelectionChanged(const std::unordered_set<TrackId>& /*trackIds*/) {
    syncSelectionVisuals();
}

void MixerView::syncSelectionVisuals() {
    // Drive every strip's highlight from SelectionManager. This is one path
    // for both single- and multi-track selection: each strip lights up iff
    // its track is in the current selection set. Master is master-track-id.
    auto& sel = SelectionManager::getInstance();
    const TrackId primary = sel.getSelectedTrack();
    for (auto& strip : channelStrips) {
        strip->setSelected(sel.isTrackSelected(strip->getTrackId()));
    }
    for (auto& strip : pinnedStrips) {
        strip->setSelected(sel.isTrackSelected(strip->getTrackId()));
    }
    if (masterStrip)
        masterStrip->setSelected(sel.isTrackSelected(MASTER_TRACK_ID));

    selectedIsMaster = (primary == MASTER_TRACK_ID);
    selectedChannelIndex = -1;
    for (size_t i = 0; i < channelStrips.size(); ++i) {
        if (channelStrips[i]->getTrackId() == primary) {
            selectedChannelIndex = static_cast<int>(i);
            break;
        }
    }
    if (onChannelSelected)
        onChannelSelected(selectedChannelIndex, selectedIsMaster);
}

// ============================================================================
// DragAndDropTarget implementation (plugin drops from browser)
// ============================================================================

bool MixerView::isInterestedInDragSource(const SourceDetails& details) {
    if (auto* obj = details.description.getDynamicObject()) {
        return obj->getProperty("type").toString() == "plugin";
    }
    return false;
}

juce::Component* MixerView::stripUnder(juce::Point<int> position) const {
    const auto find = [&](const juce::Viewport& viewport, const auto& strips) -> juce::Component* {
        std::vector<int> widths;
        for (const auto& strip : strips)
            widths.push_back(strip->getWidth());
        const int column =
            pinned_section::columnAt(widths, 0, viewport.getWidth(), viewport.getViewPositionX(),
                                     viewport.getLocalPoint(this, position).getX());
        return column < 0 ? nullptr : &*strips[static_cast<size_t>(column)];
    };

    if (auto* strip = find(*channelViewport, orderedStrips_))
        return strip;
    return find(*pinnedViewport_, pinnedStrips);
}

void MixerView::itemDragEnter(const SourceDetails& details) {
    showPluginDropOverlay_ = true;
    dropTargetStrip_ = stripUnder(details.localPosition);
    repaint();
}

void MixerView::itemDragMove(const SourceDetails& details) {
    auto* strip = stripUnder(details.localPosition);
    if (strip == dropTargetStrip_.getComponent())
        return;
    dropTargetStrip_ = strip;
    repaint();
}

void MixerView::itemDragExit(const SourceDetails& /*details*/) {
    showPluginDropOverlay_ = false;
    dropTargetStrip_ = nullptr;
    repaint();
}

void MixerView::itemDropped(const SourceDetails& details) {
    showPluginDropOverlay_ = false;
    auto* targetStrip = stripUnder(details.localPosition);
    dropTargetStrip_ = nullptr;
    repaint();

    auto* obj = details.description.getDynamicObject();
    if (!obj)
        return;

    auto device = TrackManager::deviceInfoFromPluginObject(*obj);

    if (targetStrip != nullptr) {
        // Drop on existing strip — add plugin to that track's chain
        if (auto* cs = dynamic_cast<ChannelStrip*>(targetStrip)) {
            TrackId trackId = cs->getTrackId();
            if (!daw::ui::warnIfDeviceRefused(ChainNodePath::trackLevel(trackId), device))
                TrackManager::getInstance().addDeviceToTrack(trackId, device);
        }
    } else {
        // Drop on empty area — create new track with plugin
        TrackType trackType = TrackType::Media;
        juce::String pluginName = obj->getProperty("name").toString();
        auto cmd = std::make_unique<CreateTrackWithDeviceCommand>(pluginName, trackType, device);
        UndoManager::getInstance().executeCommand(std::move(cmd));
    }
}

}  // namespace magda
