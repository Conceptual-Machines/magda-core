// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "SessionView.hpp"

#include <juce_audio_formats/juce_audio_formats.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <iterator>
#include <magda/sdk/lockfree/MeteringBuffer.hpp>
#include <set>
#include <span>
#include <tuple>
#include <unordered_map>

#include "../../audio/TrackMeters.hpp"
#include "../../engine/AudioEngine.hpp"
#include "../components/common/ChordAuditionControl.hpp"
#include "../components/common/DraggableValueLabel.hpp"
#include "../components/common/InternalFileDrag.hpp"
#include "../components/common/MidiActivityLed.hpp"
#include "../components/common/MonitorControl.hpp"
#include "../components/common/ResizeSeam.hpp"
#include "../components/common/SvgButton.hpp"
#include "../components/common/TextSlider.hpp"
#include "../components/mixer/LevelMeter.hpp"
#include "../components/mixer/LevelMeterScale.hpp"
#include "../components/mixer/RoutingSelector.hpp"
#include "../components/mixer/RoutingSyncHelper.hpp"
#include "../components/mixer/SendRowControls.hpp"
#include "../components/navigation/MainViewScrollContainer.hpp"
#include "../components/tracks/TrackControlsPolicy.hpp"
#include "../panels/state/PanelController.hpp"
#include "../state/TimelineController.hpp"
#include "../themes/ActiveTheme.hpp"
#include "../themes/FontManager.hpp"
#include "../themes/SmallButtonLookAndFeel.hpp"
#include "../utils/RecordToggle.hpp"
#include "../utils/SelectionPolicy.hpp"
#include "ClipSlotButton.hpp"
#include "PinnedSectionDivider.hpp"
#include "PinnedSectionPolicy.hpp"
#include "TrackWidthPresetButtons.hpp"
#include "core/ClipCommands.hpp"
#include "core/ClipPropertyCommands.hpp"
#include "core/Config.hpp"
#include "core/MixerStripOrder.hpp"
#include "core/PasteTargetResolver.hpp"
#include "core/SelectionManager.hpp"
#include "core/SessionLaunchService.hpp"
#include "core/SessionViewState.hpp"
#include "core/StringTable.hpp"
#include "core/TechnicalText.hpp"
#include "core/TempoUtils.hpp"
#include "core/TrackCommands.hpp"
#include "core/TrackPropertyCommands.hpp"
#include "core/TrackShade.hpp"
#include "core/UndoManager.hpp"
#include "core/ViewModeController.hpp"
#include "ui/components/chain/PluginDrop.hpp"
#include "ui/utils/AudioFileTypes.hpp"

namespace magda {

// dB conversion helpers for faders
namespace {
constexpr float MIN_DB = level_meter_scale::minDb;
constexpr float MAX_DB = level_meter_scale::maxDb;

juce::String formatTrackIds(const std::vector<TrackId>& trackIds) {
    juce::String text("[");
    for (size_t i = 0; i < trackIds.size(); ++i) {
        if (i > 0)
            text << ",";
        text << trackIds[i];
    }
    text << "]";
    return text;
}

juce::String formatSessionClips() {
    auto clips = ClipManager::getInstance().getSessionClips();
    const auto gridPosition = [](const ClipInfo& clip) {
        return std::tuple{clip.trackId, clip.sceneIndex, clip.id};
    };
    std::ranges::sort(clips, {}, gridPosition);

    juce::String text("[");
    for (size_t i = 0; i < clips.size(); ++i) {
        const auto& clip = clips[i];
        if (i > 0)
            text << ",";
        text << "{id=" << clip.id << ",track=" << clip.trackId << ",scene=" << clip.sceneIndex
             << ",name=\"" << clip.name << "\"}";
    }
    text << "]";
    return text;
}

/** @brief Whether an id names a clip that lives in the session grid. */
bool isSessionClip(ClipId clipId) {
    const auto* clip = ClipManager::getInstance().getClip(clipId);
    return clip != nullptr && clip->view == ClipView::Session;
}

/** @brief The current clip selection, narrowed to the session grid. */
std::vector<ClipId> selectedSessionClipIds() {
    const auto& selected = SelectionManager::getInstance().getSelectedClips();
    std::vector<ClipId> sessionClipIds;
    sessionClipIds.reserve(selected.size());
    std::ranges::copy_if(selected, std::back_inserter(sessionClipIds), isSessionClip);
    return sessionClipIds;
}

float gainToDb(float gain) {
    return level_meter_scale::gainToDb(gain);
}

float dbToGain(float db) {
    if (db <= MIN_DB)
        return 0.0f;
    return std::pow(10.0f, db / 20.0f);
}

float dbToMeterPos(float db) {
    return level_meter_scale::dbToMeterPos(db);
}

float meterPosToDb(float pos) {
    return level_meter_scale::meterPosToDb(pos);
}

// Multi-track edit fan-out: when a strip is part of a multi-selection, every
// selected track receives the same edit. Otherwise only the clicked track is
// touched.
/** @brief The track itself, or a group's descendant tracks that hold clips. */
std::vector<TrackId> leafTrackIds(TrackId trackId) {
    std::vector<TrackId> leaves;
    std::function<void(TrackId)> collect = [&](TrackId id) {
        const auto* track = TrackManager::getInstance().getTrack(id);
        if (track == nullptr)
            return;
        if (!track->isGroup()) {
            leaves.push_back(id);
            return;
        }
        for (auto childId : track->childIds)
            collect(childId);
    };
    collect(trackId);
    return leaves;
}

/** @brief A rounded v1 control card behind each track column of a strip row. */
void paintColumnCards(juce::Graphics& g, int height, const std::vector<juce::Range<int>>& columns) {
    for (const auto& column : columns) {
        const auto card = juce::Rectangle<int>(column.getStart(), 0, column.getLength(), height)
                              .toFloat()
                              .reduced(0.5f);
        g.setColour(ActiveTheme::getColour(ActiveTheme::SESSION_CONTROL));
        g.fillRoundedRectangle(card, 6.0f);
        g.setColour(ActiveTheme::getColour(ActiveTheme::SESSION_CONTROL_BORDER));
        g.drawRoundedRectangle(card, 6.0f, 1.0f);
    }
}

std::vector<TrackId> getMultiEditTargets(TrackId clickedId) {
    auto& sel = SelectionManager::getInstance();
    if (sel.isTrackSelected(clickedId) && sel.getSelectedTrackCount() > 1) {
        const auto& set = sel.getSelectedTracks();
        return {set.begin(), set.end()};
    }
    return {clickedId};
}
}  // namespace

namespace {
constexpr const char* kRowsMenuHelp = "Right-click to choose which mixer rows to show.";
}  // namespace

class SessionView::SessionToggleRail : public juce::Component {
  public:
    SessionToggleRail() {
        auto& cfg = Config::getInstance();

        setupButton(sendsButton_, "SessionShowSends", BinaryData::iconsendsboldm_svg,
                    BinaryData::iconsendsboldm_svgSize, "Show or hide the sends.",
                    cfg.getSessionShowSends(),
                    [](bool v) { Config::getInstance().setSessionShowSends(v); });

        setupButton(routingButton_, "SessionShowRouting", BinaryData::inputoutput_svg,
                    BinaryData::inputoutput_svgSize, "Show or hide the inputs and outputs.",
                    cfg.getSessionShowRouting(),
                    [](bool v) { Config::getInstance().setSessionShowRouting(v); });

        setupButton(monitorButton_, "SessionShowMonitor", BinaryData::recordmonitor_svg,
                    BinaryData::recordmonitor_svgSize,
                    "Show or hide the record and monitor buttons.", cfg.getSessionShowMonitor(),
                    [](bool v) { Config::getInstance().setSessionShowMonitor(v); });
    }

    void paint(juce::Graphics& g) override {
        auto bounds = getLocalBounds();
        g.setColour(ActiveTheme::getColour(ActiveTheme::BORDER));
        g.fillRect(bounds.getRight() - 1, bounds.getY(), 1, bounds.getHeight());
    }

    void resized() override {
        constexpr int BTN_SIZE = 28;
        constexpr int BTN_SPACING = 6;
        constexpr int EDGE_PADDING = 8;

        auto bounds = getLocalBounds();
        const int x = (bounds.getWidth() - BTN_SIZE) / 2;

        int yTop = EDGE_PADDING;
        if (sendsButton_) {
            sendsButton_->setBounds(x, yTop, BTN_SIZE, BTN_SIZE);
            yTop += BTN_SIZE + BTN_SPACING;
        }

        int yBottom = bounds.getHeight() - EDGE_PADDING - BTN_SIZE;
        if (monitorButton_) {
            monitorButton_->setBounds(x, yBottom, BTN_SIZE, BTN_SIZE);
            yBottom -= BTN_SIZE + BTN_SPACING;
        }
        if (routingButton_)
            routingButton_->setBounds(x, yBottom, BTN_SIZE, BTN_SIZE);
    }

    void refreshFromConfig() {
        auto& cfg = Config::getInstance();
        applyToggleState(sendsButton_.get(), cfg.getSessionShowSends());
        applyToggleState(routingButton_.get(), cfg.getSessionShowRouting());
        applyToggleState(monitorButton_.get(), cfg.getSessionShowMonitor());
    }

    static constexpr int RAIL_WIDTH = 36;
    std::function<void()> onToggleChanged;

  private:
    std::unique_ptr<SvgButton> sendsButton_;
    std::unique_ptr<SvgButton> routingButton_;
    std::unique_ptr<SvgButton> monitorButton_;

    void setupButton(std::unique_ptr<SvgButton>& btn, const juce::String& name, const char* svgData,
                     size_t svgSize, const juce::String& tooltip, bool initialState,
                     std::function<void(bool)> setter) {
        btn = std::make_unique<SvgButton>(name, svgData, svgSize);
        btn->setIconPadding(7.0f);  // a 14px glyph, the size of the arrangement corner's
        btn->setOriginalColor(juce::Colour(0xFFB3B3B3));
        btn->setHoverColor(ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY));
        btn->setPressedColor(ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY));
        btn->setBorderColor(ActiveTheme::getColour(ActiveTheme::BORDER));
        btn->setBorderThickness(1.0f);
        btn->setNormalColor(ActiveTheme::TEXT_SECONDARY);
        btn->setTintedChip(ActiveTheme::ACCENT_PRIMARY);
        btn->setTooltip(tooltip);
        btn->setWantsKeyboardFocus(false);
        applyToggleState(btn.get(), initialState);

        btn->onClick = [this, raw = btn.get(), setter = std::move(setter)]() {
            const bool newState = !raw->isActive();
            setter(newState);
            applyToggleState(raw, newState);
            Config::getInstance().save();
            if (onToggleChanged)
                onToggleChanged();
        };

        addAndMakeVisible(*btn);
    }

    static void applyToggleState(SvgButton* btn, bool on) {
        if (btn == nullptr)
            return;
        btn->setActive(on);
        btn->repaint();
    }

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(SessionToggleRail)
};

// Custom grid content that draws track separators and empty cells
class SessionView::GridContent : public juce::Component, public juce::SettableTooltipClient {
  public:
    GridContent(int /*clipHeight*/, int separatorWidth, int /*clipMargin*/, int numScenes)
        : separatorWidth_(separatorWidth), numScenes_(numScenes) {
        setInterceptsMouseClicks(true, true);
        setTooltip("Right-click to add or remove a scene.");
    }

    void mouseDown(const juce::MouseEvent& e) override {
        if (e.mods.isPopupMenu() && onContextMenu)
            onContextMenu();
    }

    std::function<void()> onContextMenu;

    void setNumTracks(int numTracks) {
        numTracks_ = numTracks;
        repaint();
    }

    void setNumScenes(int numScenes) {
        numScenes_ = numScenes;
        repaint();
    }

    void setTrackWidths(const std::vector<int>& widths) {
        trackWidths_ = widths;
        repaint();
    }

    void paint(juce::Graphics& g) override {
        g.fillAll(ActiveTheme::getColour(ActiveTheme::BACKGROUND));
    }

  private:
    int numTracks_ = 0;
    std::vector<int> trackWidths_;
    int separatorWidth_;
    int numScenes_;
};

// Custom viewport that draws track separators in the background area
class SessionView::GridViewport : public WheelForwardingViewport,
                                  public juce::SettableTooltipClient {
  public:
    GridViewport() {
        setInterceptsMouseClicks(true, true);
        setTooltip("Right-click to add or remove a scene.");
    }

    void mouseDown(const juce::MouseEvent& e) override {
        if (e.mods.isPopupMenu() && onContextMenu)
            onContextMenu();
        else
            juce::Viewport::mouseDown(e);
    }

    std::function<void()> onContextMenu;

    void setTrackLayout(int numTracks, const std::vector<int>& trackWidths, int separatorWidth) {
        numTracks_ = numTracks;
        trackWidths_ = trackWidths;
        separatorWidth_ = separatorWidth;
        repaint();
    }

    void paint(juce::Graphics& g) override {
        g.fillAll(ActiveTheme::getColour(ActiveTheme::BACKGROUND));
    }

  private:
    int numTracks_ = 0;
    std::vector<int> trackWidths_;
    int separatorWidth_ = 3;
};

// Container for track headers with clipping
class SessionView::HeaderContainer : public juce::Component {
  public:
    HeaderContainer() {
        setInterceptsMouseClicks(false, true);
    }

    void setTrackLayout(int numTracks, const std::vector<int>& trackWidths, int separatorWidth,
                        int scrollOffset) {
        numTracks_ = numTracks;
        trackWidths_ = trackWidths;
        separatorWidth_ = separatorWidth;
        scrollOffset_ = scrollOffset;
        repaint();
    }

    std::function<void(juce::Graphics&)> onPaintOverChildren;

    void paintOverChildren(juce::Graphics& g) override {
        if (onPaintOverChildren)
            onPaintOverChildren(g);
    }

  private:
    int numTracks_ = 0;
    std::vector<int> trackWidths_;
    int separatorWidth_ = 3;
    int scrollOffset_ = 0;
};

// Container for scene buttons with clipping. No background fill — the
// master/scene column blends into the parent so only the buttons read.
class SessionView::SceneContainer : public juce::Component {
  public:
    SceneContainer() {
        setInterceptsMouseClicks(false, true);
    }
};

// ResizeHandle for dragging to resize areas
class SessionView::ResizeHandle : public juce::Component, public juce::SettableTooltipClient {
  public:
    enum Direction { Horizontal, Vertical };

    ResizeHandle(Direction dir) : direction(dir) {
        setMouseCursor(direction == Horizontal ? juce::MouseCursor::LeftRightResizeCursor
                                               : juce::MouseCursor::UpDownResizeCursor);
        setRepaintsOnMouseActivity(true);
    }

    void paint(juce::Graphics& g) override {
        daw::ui::paintResizeSeam(g, *this, direction == Horizontal);
    }

    void mouseDown(const juce::MouseEvent& event) override {
        if (event.mods.isPopupMenu()) {
            if (onContextMenu)
                onContextMenu();
            return;
        }
        if (onResizeStart) {
            onResizeStart();
        }
    }

    void mouseDrag(const juce::MouseEvent& event) override {
        auto delta = direction == Horizontal ? event.getDistanceFromDragStartX()
                                             : event.getDistanceFromDragStartY();

        if (onResize) {
            onResize(delta);
        }
    }

    std::function<void()> onResizeStart;
    std::function<void(int)> onResize;
    std::function<void()> onContextMenu;

  private:
    Direction direction;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ResizeHandle)
};

// Container for track faders at the bottom
class SessionView::FaderContainer : public juce::Component {
  public:
    FaderContainer() {
        setInterceptsMouseClicks(false, true);
    }

    void setTrackLayout(int numTracks, const std::vector<int>& trackWidths, int separatorWidth,
                        int scrollOffset) {
        numTracks_ = numTracks;
        trackWidths_ = trackWidths;
        separatorWidth_ = separatorWidth;
        scrollOffset_ = scrollOffset;
        repaint();
    }

  private:
    int numTracks_ = 0;
    std::vector<int> trackWidths_;
    int separatorWidth_ = 3;
    int scrollOffset_ = 0;
};

/** @brief Holds a row's pinned columns, clipped, over the scrolling ones (#3228, #3778). */
class SessionView::PinnedBackdrop : public juce::Component {
  public:
    PinnedBackdrop() {
        columns_.setInterceptsMouseClicks(false, true);
        addAndMakeVisible(columns_);
    }

    std::function<bool(const juce::MouseEvent&, juce::MouseWheelDetails&)> onWheel;

    juce::Component& columns() {
        return columns_;
    }

    void setVisibleWidth(int width) {
        columns_.setBounds(PINNED_SPACER_WIDTH, 0, width, getHeight());
    }

    void setColumnCards(std::vector<juce::Range<int>> cards) {
        columns_.cards = std::move(cards);
        columns_.repaint();
    }

    void paint(juce::Graphics& g) override {
        g.fillAll(ActiveTheme::getColour(ActiveTheme::BACKGROUND));
    }

    void mouseWheelMove(const juce::MouseEvent& event,
                        const juce::MouseWheelDetails& wheel) override {
        auto remaining = wheel;
        if (!onWheel || !onWheel(event, remaining))
            juce::Component::mouseWheelMove(event, remaining);
    }

  private:
    struct Columns : juce::Component {
        void paint(juce::Graphics& g) override {
            paintColumnCards(g, getHeight(), cards);
        }
        std::vector<juce::Range<int>> cards;
    };
    Columns columns_;
};

// Container for the stop row's track buttons
class SessionView::StopRowContainer : public juce::Component {
  public:
    StopRowContainer() {
        setInterceptsMouseClicks(false, true);
    }
};

// SCENES caption over the scenes column
class SessionView::ScenesLabel : public juce::Component {
  public:
    void paint(juce::Graphics& g) override {
        const auto bounds = getLocalBounds().toFloat().reduced(0.5f);
        g.setColour(ActiveTheme::getColour(ActiveTheme::SESSION_SCENE));
        g.fillRoundedRectangle(bounds, session_paint::kCornerRadius);
        g.setColour(ActiveTheme::getColour(ActiveTheme::SESSION_SCENE_BORDER));
        g.drawRoundedRectangle(bounds, session_paint::kCornerRadius, 1.0f);
        g.setColour(ActiveTheme::getColour(ActiveTheme::SESSION_LABEL));
        g.setFont(session_paint::labelFont(9.5f));
        g.drawText("SCENES", getLocalBounds().withTrimmedLeft(12), juce::Justification::centredLeft,
                   false);
    }
};

// Container for I/O routing row (between stop buttons and fader row)
class SessionView::IOContainer : public juce::Component, public juce::SettableTooltipClient {
  public:
    IOContainer() {
        setInterceptsMouseClicks(true, true);
        setTooltip(kRowsMenuHelp);
    }

    void mouseDown(const juce::MouseEvent& e) override {
        if (e.mods.isPopupMenu() && onContextMenu)
            onContextMenu();
    }

    std::function<void()> onContextMenu;

    void setColumnCards(std::vector<juce::Range<int>> cards) {
        cards_ = std::move(cards);
        repaint();
    }

    void paint(juce::Graphics& g) override {
        paintColumnCards(g, getHeight(), cards_);
    }

  private:
    std::vector<juce::Range<int>> cards_;
};

// Container for send section (between stop buttons and IO row)
class SessionView::SendSectionContainer : public juce::Component,
                                          public juce::SettableTooltipClient {
  public:
    SendSectionContainer() {
        setInterceptsMouseClicks(true, true);
        setTooltip(kRowsMenuHelp);
    }

    void mouseDown(const juce::MouseEvent& e) override {
        if (e.mods.isPopupMenu() && onContextMenu)
            onContextMenu();
    }

    std::function<void()> onContextMenu;

    void setColumnCards(std::vector<juce::Range<int>> cards) {
        cards_ = std::move(cards);
        repaint();
    }

    void paint(juce::Graphics& g) override {
        paintColumnCards(g, getHeight(), cards_);
    }

  private:
    std::vector<juce::Range<int>> cards_;
};

// Per-track send strip (shows send rows inside a viewport)
class SessionView::MiniSendStrip : public juce::Component, public juce::SettableTooltipClient {
  public:
    MiniSendStrip(TrackId trackId) : trackId_(trackId) {
        setInterceptsMouseClicks(true, true);
        setTooltip("Right-click to add a send.");
    }

    void mouseDown(const juce::MouseEvent& e) override {
        if (e.mods.isPopupMenu()) {
            showSendContextMenu();
        }
    }

    void paint(juce::Graphics& /*g*/) override {}

    void resized() override {
        layoutSlots();
    }

    void updateFromTrack() {
        const auto* track = TrackManager::getInstance().getTrack(trackId_);
        if (!track)
            return;

        bool countChanged = slots_.size() != track->sends.size();
        if (countChanged) {
            rebuildSlots(track->sends);
        } else {
            for (size_t i = 0; i < slots_.size(); ++i) {
                auto& slot = slots_[i];
                const auto& send = track->sends[i];
                if (slot.levelLabel && !slot.levelLabel->isDragging())
                    setSendLevelLabelValue(*slot.levelLabel, send.level);
                if (slot.nameLabel && send.destTrackId != INVALID_TRACK_ID) {
                    if (auto* destTrack = TrackManager::getInstance().getTrack(send.destTrackId))
                        slot.nameLabel->setText(destTrack->name, juce::dontSendNotification);
                }
            }
        }
    }

    TrackId getTrackId() const {
        return trackId_;
    }

  private:
    static constexpr int SEND_SLOT_HEIGHT = 18;

    struct SendSlot {
        int busIndex;
        std::unique_ptr<juce::Label> nameLabel;
        std::unique_ptr<DraggableValueLabel> levelLabel;
        std::unique_ptr<juce::TextButton> removeButton;
    };

    TrackId trackId_;
    std::vector<SendSlot> slots_;

    void rebuildSlots(const std::vector<SendInfo>& sends) {
        for (auto& slot : slots_) {
            removeChildComponent(slot.nameLabel.get());
            removeChildComponent(slot.levelLabel.get());
            removeChildComponent(slot.removeButton.get());
        }
        slots_.clear();

        for (const auto& send : sends) {
            SendSlot slot;
            slot.busIndex = send.busIndex;

            // Dest name label
            slot.nameLabel = std::make_unique<juce::Label>();
            juce::String destName = "Bus " + juce::String(send.busIndex);
            if (send.destTrackId != INVALID_TRACK_ID) {
                if (auto* destTrack = TrackManager::getInstance().getTrack(send.destTrackId))
                    destName = destTrack->name;
            }
            slot.nameLabel->setText(destName, juce::dontSendNotification);
            slot.nameLabel->setFont(FontManager::getInstance().getUIFont(11.0f));
            slot.nameLabel->setColour(juce::Label::textColourId,
                                      ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY));
            slot.nameLabel->setJustificationType(juce::Justification::centredLeft);
            slot.nameLabel->setTooltip(tr("tracks.send_target.tooltip"));
            addAndMakeVisible(*slot.nameLabel);

            slot.levelLabel = makeSendLevelLabel(trackId_, send.busIndex, send.level);
            addAndMakeVisible(*slot.levelLabel);

            slot.removeButton = makeSendRemoveButton(trackId_, send.busIndex);
            addAndMakeVisible(*slot.removeButton);

            slots_.push_back(std::move(slot));
        }

        layoutSlots();
    }

    void layoutSlots() {
        int w = getWidth();
        int y = 0;
        for (auto& slot : slots_) {
            auto row = juce::Rectangle<int>(0, y, w, SEND_SLOT_HEIGHT);
            slot.nameLabel->setBounds(row.removeFromLeft(row.getWidth() * 40 / 100));
            auto removeArea = row.removeFromRight(16);
            slot.removeButton->setBounds(removeArea);
            slot.levelLabel->setBounds(row);
            y += SEND_SLOT_HEIGHT + 1;
        }
        int totalH = juce::jmax(1, y);
        if (getHeight() != totalH)
            setSize(getWidth(), totalH);
    }

    void showSendContextMenu() {
        juce::PopupMenu menu;

        // Add Send submenu
        juce::PopupMenu sendSubMenu;
        const auto& tracks = TrackManager::getInstance().getTracks();
        std::set<TrackId> existingSendDests;
        if (auto* thisTrack = TrackManager::getInstance().getTrack(trackId_)) {
            for (const auto& send : thisTrack->sends)
                existingSendDests.insert(send.destTrackId);
        }
        for (const auto& t : tracks) {
            if (t.id != trackId_ && t.type != TrackType::Master && t.carriesSignal() &&
                existingSendDests.find(t.id) == existingSendDests.end()) {
                sendSubMenu.addItem(1000 + t.id, t.name);
            }
        }
        if (sendSubMenu.getNumItems() == 0) {
            sendSubMenu.addItem(-1, "(No tracks available)", false);
        }
        menu.addSubMenu("Add Send", sendSubMenu);

        auto safeThis = juce::Component::SafePointer<MiniSendStrip>(this);
        menu.showMenuAsync(juce::PopupMenu::Options(), [safeThis](int result) {
            if (safeThis && result >= 1000) {
                UndoManager::getInstance().executeCommand(std::make_unique<AddSendCommand>(
                    safeThis->trackId_, static_cast<TrackId>(result - 1000)));
            }
        });
    }

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MiniSendStrip)
};

// Mini I/O routing strip per track (2x2 grid: AudioIn/Out, MidiIn/Out)
class SessionView::MiniIOStrip : public juce::Component {
  public:
    MiniIOStrip(TrackId trackId, AudioEngine* audioEngine)
        : trackId_(trackId), audioEngine_(audioEngine) {
        audioInSelector_ = std::make_unique<RoutingSelector>(RoutingSelector::Type::AudioIn);
        audioOutSelector_ = std::make_unique<RoutingSelector>(RoutingSelector::Type::AudioOut);
        midiInSelector_ = std::make_unique<RoutingSelector>(RoutingSelector::Type::MidiIn);
        midiOutSelector_ = std::make_unique<RoutingSelector>(RoutingSelector::Type::MidiOut);
        // The arrangement's I/O field look.
        for (auto* selector : {audioInSelector_.get(), audioOutSelector_.get(),
                               midiInSelector_.get(), midiOutSelector_.get()})
            selector->setFieldStyle(true);

        addAndMakeVisible(*audioInSelector_);
        addAndMakeVisible(*audioOutSelector_);
        addAndMakeVisible(*midiInSelector_);
        addAndMakeVisible(*midiOutSelector_);

        populateOptions();
        setupRoutingCallbacks();
    }

    void resized() override {
        auto bounds = getLocalBounds();
        constexpr int kGap = 4;
        const int halfH = (bounds.getHeight() - kGap) / 2;
        const int halfW = (bounds.getWidth() - kGap) / 2;
        const int right = halfW + kGap;
        const int lower = halfH + kGap;

        audioInSelector_->setBounds(0, 0, halfW, halfH);
        audioOutSelector_->setBounds(right, 0, bounds.getWidth() - right, halfH);
        midiInSelector_->setBounds(0, lower, halfW, bounds.getHeight() - lower);
        midiOutSelector_->setBounds(right, lower, bounds.getWidth() - right,
                                    bounds.getHeight() - lower);
    }

    void updateFromTrack() {
        const auto* track = TrackManager::getInstance().getTrack(trackId_);
        if (!track)
            return;

        const auto* hardware = audioEngine_ ? audioEngine_->getAudioIO() : nullptr;

        RoutingSyncHelper::syncSelectorsFromTrack(
            *track, audioInSelector_.get(), midiInSelector_.get(), audioOutSelector_.get(),
            midiOutSelector_.get(), hardware, trackId_, outputTrackMapping_,
            midiOutputTrackMapping_, &inputTrackMapping_, &inputChannelMapping_,
            &midiInputTrackMapping_, &outputChannelMapping_);
    }

    TrackId getTrackId() const {
        return trackId_;
    }

  private:
    TrackId trackId_;
    AudioEngine* audioEngine_;
    std::unique_ptr<RoutingSelector> audioInSelector_;
    std::unique_ptr<RoutingSelector> audioOutSelector_;
    std::unique_ptr<RoutingSelector> midiInSelector_;
    std::unique_ptr<RoutingSelector> midiOutSelector_;
    std::map<int, TrackId> inputTrackMapping_;
    std::map<int, juce::String> inputChannelMapping_;
    std::map<int, TrackId> midiInputTrackMapping_;
    std::map<int, TrackId> outputTrackMapping_;
    std::map<int, TrackId> midiOutputTrackMapping_;
    std::map<int, juce::String> outputChannelMapping_;

    void populateOptions() {
        if (!audioEngine_)
            return;

        const auto* hardware = audioEngine_->getAudioIO();

        audioInSelector_->meterInputsFrom(audioEngine_->getAudioIO());
        RoutingSyncHelper::populateAudioInputOptions(
            audioInSelector_.get(), RoutingSyncHelper::openDirection(hardware, true), trackId_,
            &inputTrackMapping_, &inputChannelMapping_);
        RoutingSyncHelper::populateAudioOutputOptions(
            audioOutSelector_.get(), trackId_, RoutingSyncHelper::openDirection(hardware, false),
            outputTrackMapping_, &outputChannelMapping_);
        RoutingSyncHelper::populateMidiInputOptions(midiInSelector_.get(), trackId_,
                                                    &midiInputTrackMapping_);
        RoutingSyncHelper::populateMidiOutputOptions(midiOutSelector_.get(),
                                                     midiOutputTrackMapping_, trackId_);

        // Sync current track state into selectors
        updateFromTrack();
    }

    void setupRoutingCallbacks() {
        audioInSelector_->onEnabledChanged = [this](bool enabled) {
            if (enabled) {
                midiInSelector_->setEnabled(false);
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

        audioInSelector_->onSelectionChanged = [this](int selectedId) {
            if (selectedId == 1) {
                TrackManager::getInstance().setTrackAudioInput(trackId_, "");
            } else if (selectedId >= 200) {
                auto it = inputTrackMapping_.find(selectedId);
                if (it != inputTrackMapping_.end())
                    TrackManager::getInstance().setTrackAudioInput(
                        trackId_, "track:" + juce::String(it->second));
            } else if (selectedId >= 10) {
                const auto it = inputChannelMapping_.find(selectedId);
                TrackManager::getInstance().setTrackAudioInput(
                    trackId_,
                    it != inputChannelMapping_.end() ? it->second : juce::String("default"));
            }
        };

        midiInSelector_->onEnabledChanged = [this](bool enabled) {
            if (enabled) {
                audioInSelector_->setEnabled(false);
                TrackManager::getInstance().setTrackAudioInput(trackId_, "");
                int selectedId = midiInSelector_->getSelectedId();
                if (selectedId == 1) {
                    TrackManager::getInstance().setTrackMidiInput(trackId_, "all");
                } else if (selectedId >= 200) {
                    // Preserve existing track input instead of forcing "all"
                    auto it = midiInputTrackMapping_.find(selectedId);
                    if (it != midiInputTrackMapping_.end())
                        TrackManager::getInstance().setTrackMidiInput(
                            trackId_, "track:" + juce::String(it->second));
                    else
                        TrackManager::getInstance().setTrackMidiInput(trackId_, "all");
                } else if (selectedId >= 10) {
                    auto midiInputs = MidiBridge::getInstance().getAvailableMidiInputs();
                    int deviceIndex = selectedId - 10;
                    if (deviceIndex >= 0 && deviceIndex < static_cast<int>(midiInputs.size()))
                        TrackManager::getInstance().setTrackMidiInput(trackId_,
                                                                      midiInputs[deviceIndex].id);
                    else
                        TrackManager::getInstance().setTrackMidiInput(trackId_, "all");
                } else {
                    TrackManager::getInstance().setTrackMidiInput(trackId_, "all");
                }
            } else {
                TrackManager::getInstance().setTrackMidiInput(trackId_, "");
            }
        };

        midiInSelector_->onSelectionChanged = [this](int selectedId) {
            if (selectedId == 2) {
                TrackManager::getInstance().setTrackMidiInput(trackId_, "");
            } else if (selectedId == 1) {
                TrackManager::getInstance().setTrackMidiInput(trackId_, "all");
            } else if (selectedId >= 200) {
                // Track-as-input (internal MIDI routing)
                auto it = midiInputTrackMapping_.find(selectedId);
                if (it != midiInputTrackMapping_.end())
                    TrackManager::getInstance().setTrackMidiInput(
                        trackId_, "track:" + juce::String(it->second));
            } else if (selectedId >= 10) {
                auto midiInputs = MidiBridge::getInstance().getAvailableMidiInputs();
                int deviceIndex = selectedId - 10;
                if (deviceIndex >= 0 && deviceIndex < static_cast<int>(midiInputs.size()))
                    TrackManager::getInstance().setTrackMidiInput(trackId_,
                                                                  midiInputs[deviceIndex].id);
            }
        };

        audioOutSelector_->onEnabledChanged = [this](bool enabled) {
            if (enabled)
                TrackManager::getInstance().setTrackAudioOutput(trackId_, "master");
            else
                TrackManager::getInstance().setTrackAudioOutput(trackId_, "");
        };

        audioOutSelector_->onSelectionChanged = [this](int selectedId) {
            if (selectedId == 1) {
                TrackManager::getInstance().setTrackAudioOutput(trackId_, "master");
            } else if (selectedId == 2) {
                TrackManager::getInstance().setTrackAudioOutput(trackId_, "");
            } else if (selectedId >= 200) {
                auto it = outputTrackMapping_.find(selectedId);
                if (it != outputTrackMapping_.end())
                    TrackManager::getInstance().setTrackAudioOutput(
                        trackId_, "track:" + juce::String(it->second));
            } else if (selectedId >= 10) {
                // Copy the string — the map can be repopulated during
                // setTrackAudioOutput (change notification re-syncs selectors)
                auto it = outputChannelMapping_.find(selectedId);
                juce::String dest =
                    it != outputChannelMapping_.end() ? it->second : juce::String("master");
                TrackManager::getInstance().setTrackAudioOutput(trackId_, dest);
            }
        };

        midiOutSelector_->onEnabledChanged = [this](bool enabled) {
            if (!enabled)
                TrackManager::getInstance().setTrackMidiOutput(trackId_, "");
        };

        midiOutSelector_->onSelectionChanged = [this](int selectedId) {
            if (selectedId == 1) {
                TrackManager::getInstance().setTrackMidiOutput(trackId_, "");
            } else if (selectedId >= 200) {
                // "MIDI To track" — internal routing, mirror of the dest's MIDI input
                auto it = midiOutputTrackMapping_.find(selectedId);
                if (it != midiOutputTrackMapping_.end())
                    TrackManager::getInstance().routeMidiOutputToTrack(trackId_, it->second);
            } else if (selectedId >= 10) {
                auto midiOutputs = MidiBridge::getAvailableMidiOutputs();
                int deviceIndex = selectedId - 10;
                if (deviceIndex >= 0 && deviceIndex < static_cast<int>(midiOutputs.size()))
                    TrackManager::getInstance().setTrackMidiOutput(trackId_,
                                                                   midiOutputs[deviceIndex].id);
            }
        };
    }

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MiniIOStrip)
};

namespace {

/** @brief The v1 strip's gain bar: a dB value over a level fill. */
std::unique_ptr<DraggableValueLabel> makeGainLabel() {
    auto label = std::make_unique<DraggableValueLabel>(DraggableValueLabel::Format::Decibels);
    label->setRange(MIN_DB, MAX_DB, 0.0);
    label->setFillProportionMapper(level_meter_scale::dbFillProportion);
    label->setFillColour(ActiveTheme::SESSION_GAIN_FILL);
    label->setDrawBackground(false);
    label->setDrawBorder(false);
    label->setFont(FontManager::getInstance().getMonoFont(12.0f));
    return label;
}

/** @brief A strip toggle: an unlit chip, tinted in @p tint while engaged, as every view's
 *  mute, solo, arm, monitor and power are. */
void styleStripToggle(SvgButton& button, ColourRole tint) {
    button.setBorderColor(ActiveTheme::SESSION_CONTROL_BORDER);
    button.setNormalBackgroundColor(ActiveTheme::SESSION_CONTROL);
    button.setTintedChip(tint);
    for (auto source : {juce::Colour(0xFFB3B3B3), juce::Colour(0xFF1E1E1E)})
        button.setStateColourReplacement(source, ActiveTheme::ICON_NEUTRAL, tint);
    button.setNormalColor(ActiveTheme::ICON_NEUTRAL);
    button.setCornerRadius(6.0f);
}

/** @brief Pads a toggle so its glyph lands at this size; an SVG draws tight to its ink. */
void fitStripIcon(SvgButton& button, float glyphWidth, float glyphHeight) {
    const auto padding = juce::jmin(static_cast<float>(button.getWidth()) - glyphWidth,
                                    static_cast<float>(button.getHeight()) - glyphHeight) *
                         0.5f;
    button.setIconPadding(juce::jmax(2.0f, padding));
}

/** @brief The rounded card a strip control sits on. */
void paintControlCard(juce::Graphics& g, juce::Rectangle<int> area) {
    const auto card = area.toFloat().reduced(0.5f);
    g.setColour(ActiveTheme::getColour(ActiveTheme::SESSION_CONTROL));
    g.fillRoundedRectangle(card, 6.0f);
    g.setColour(ActiveTheme::getColour(ActiveTheme::SESSION_CONTROL_BORDER));
    g.drawRoundedRectangle(card, 6.0f, 1.0f);
}

constexpr int kStripPadding = 4;
constexpr int kStripRow = 22;
constexpr int kStripMeter = 8;
constexpr int kStripGap = 4;

}  // namespace

/// A strip's output meter, left to right. Clicks go through to the strip.
std::unique_ptr<LevelMeter> makeStripMeter(juce::Component& strip) {
    auto meter = std::make_unique<LevelMeter>();
    meter->setOrientation(LevelMeter::Orientation::Horizontal);
    meter->setInterceptsMouseClicks(false, false);
    strip.addAndMakeVisible(*meter);
    return meter;
}

// Track mixer strip under the stop row: the meter, gain and pan, then speaker, arm and monitor.
class SessionView::MiniChannelStrip : public juce::Component, public juce::SettableTooltipClient {
  public:
    MiniChannelStrip(TrackId trackId, const TrackInfo& track) : trackId_(trackId) {
        trackColour_ = track.colour;
        policy_ = TrackControlsPolicy::forTrack(track);
        setTooltip(kRowsMenuHelp);

        gainLabel_ = makeGainLabel();
        gainLabel_->setTooltip(tr("tracks.volume.tooltip"));
        gainLabel_->setValue(gainToDb(track.volume), juce::dontSendNotification);
        gainLabel_->onDragStart = [this]() { captureMultiTrackBase(); };
        gainLabel_->onValueChange = [this]() { applyGain(); };
        gainLabel_->onDragEnd = [this](double) { multiTrackBaseVolumes_.clear(); };
        {
            AutomationTarget volTarget;
            volTarget.kind = ControlTarget::Kind::TrackVolume;
            volTarget.devicePath = magda::ChainNodePath::trackLevel(trackId_);
            gainLabel_->setAutomationTarget(volTarget);
        }
        addAndMakeVisible(*gainLabel_);

        panLabel_ = std::make_unique<DraggableValueLabel>(DraggableValueLabel::Format::Pan);
        panLabel_->setRange(-1.0, 1.0, 0.0);
        panLabel_->setTooltip(tr("tracks.pan.tooltip"));
        panLabel_->setShowFillIndicator(false);
        panLabel_->setDrawBackground(false);
        panLabel_->setDrawBorder(false);
        panLabel_->setFont(FontManager::getInstance().getUIFontMedium(12.0f));
        panLabel_->setValue(track.pan, juce::dontSendNotification);
        panLabel_->onDragStart = [this]() { captureMultiTrackBase(); };
        panLabel_->onValueChange = [this]() { applyPan(); };
        panLabel_->onDragEnd = [this](double) { multiTrackBasePans_.clear(); };
        {
            AutomationTarget panTarget;
            panTarget.kind = ControlTarget::Kind::TrackPan;
            panTarget.devicePath = magda::ChainNodePath::trackLevel(trackId_);
            panLabel_->setAutomationTarget(panTarget);
        }
        addAndMakeVisible(*panLabel_);

        // Unlit while the track is audible; a crossed speaker (or M under the Letters
        // preference) in the mute colour while muted.
        speakerButton_ = std::make_unique<SvgButton>(
            "Speaker", BinaryData::master_on_svg, BinaryData::master_on_svgSize,
            BinaryData::master_off_svg, BinaryData::master_off_svgSize);
        styleStripToggle(*speakerButton_, ActiveTheme::STATUS_WARNING);
        speakerButton_->setLetterGlyph("M");
        speakerButton_->setClickingTogglesState(true);
        speakerButton_->setToggleState(track.muted, juce::dontSendNotification);
        speakerButton_->setTooltip(tr("tracks.mute.tooltip"));
        speakerButton_->onClick = [this]() {
            const bool muted = speakerButton_->getToggleState();
            for (auto tid : getMultiEditTargets(trackId_))
                UndoManager::getInstance().executeCommand(
                    std::make_unique<SetTrackMuteCommand>(tid, muted));
        };
        addAndMakeVisible(*speakerButton_);

        soloButton_ =
            std::make_unique<SvgButton>("Solo", BinaryData::solo_svg, BinaryData::solo_svgSize);
        styleStripToggle(*soloButton_, ActiveTheme::DEVICE_AMBER);
        soloButton_->setLetterGlyph("S");
        soloButton_->setClickingTogglesState(true);
        soloButton_->setToggleState(track.soloed, juce::dontSendNotification);
        soloButton_->setTooltip(tr("tracks.solo.tooltip"));
        soloButton_->onClick = [this]() {
            const bool soloed = soloButton_->getToggleState();
            for (auto tid : getMultiEditTargets(trackId_))
                UndoManager::getInstance().executeCommand(
                    std::make_unique<SetTrackSoloCommand>(tid, soloed));
        };
        addAndMakeVisible(*soloButton_);

        recordButton_ = std::make_unique<SvgButton>("record", BinaryData::track_record_svg,
                                                    BinaryData::track_record_svgSize);
        styleStripToggle(*recordButton_, ActiveTheme::DEVICE_RED);
        recordButton_->setTooltip(tr("tracks.record.tooltip"));
        recordButton_->setClickingTogglesState(true);
        recordButton_->setToggleState(track.recordArmed, juce::dontSendNotification);
        recordButton_->onClick = [this]() {
            const bool armed = recordButton_->getToggleState();
            for (auto tid : getMultiEditTargets(trackId_))
                TrackManager::getInstance().setTrackRecordArmed(tid, armed);
        };
        addAndMakeVisible(*recordButton_);

        monitorButton_ = std::make_unique<MonitorControl>();
        styleStripToggle(*monitorButton_, ActiveTheme::ACCENT_POSITIVE);
        monitorButton_->getTrackId = [this]() { return trackId_; };
        monitorButton_->getTargets = [this]() { return getMultiEditTargets(trackId_); };
        addAndMakeVisible(*monitorButton_);

        if (policy_.muteStyle == TrackControlsPolicy::MuteStyle::ChordAudition) {
            chordAudition_ = std::make_unique<ChordAuditionControl>();
            chordAudition_->getTrackId = [this]() { return trackId_; };
            chordAudition_->refresh();
            addAndMakeVisible(*chordAudition_);
            speakerButton_->setVisible(false);
        }
        panLabel_->setVisible(policy_.pan);
        soloButton_->setVisible(policy_.solo);

        // The monitor keeps its own right-click menu.
        const std::array<juce::Component*, 5> menuSources{gainLabel_.get(), panLabel_.get(),
                                                          speakerButton_.get(), soloButton_.get(),
                                                          recordButton_.get()};
        for (auto* child : menuSources)
            child->addMouseListener(this, false);
    }

    void mouseDown(const juce::MouseEvent& e) override {
        if (e.mods.isPopupMenu() && onContextMenu)
            onContextMenu();
    }

    std::function<void()> onContextMenu;

    void paint(juce::Graphics& g) override {
        auto body = getLocalBounds().toFloat();
        const auto foot =
            body.removeFromBottom(static_cast<float>(GRID_PADDING)).reduced(0.0f, 1.0f);
        const auto bounds = body.reduced(0.5f);
        // A selected track lifts its strip as the arrangement lifts a selected track's body;
        // Full bar adds the light swatch rim.
        const bool selected = SelectionManager::getInstance().isTrackSelected(trackId_);
        const bool coloured = trackColour_ != juce::Colour(0xFF444444);
        g.setColour(ActiveTheme::getColour(selected ? ActiveTheme::DEVICE_ICON_HOVER_BG
                                                    : ActiveTheme::SESSION_STOP_ROW));
        g.fillRoundedRectangle(bounds, 6.0f);
        g.setColour(selected && fullBar() && coloured
                        ? deriveShadedTrackSwatch(trackColour_, shade_).brighter(0.6f)
                        : ActiveTheme::getColour(ActiveTheme::SESSION_CONTROL_BORDER));
        g.drawRoundedRectangle(bounds, 6.0f, 1.0f);

        // Track colour as the header shows it: a top inset for Full bar, a left spine otherwise.
        if (trackColour_ != juce::Colour(0xFF444444)) {
            juce::Graphics::ScopedSaveState state(g);
            juce::Path outline;
            outline.addRoundedRectangle(bounds, 6.0f);
            g.reduceClipRegion(outline);
            g.setColour(deriveShadedTrackSwatch(trackColour_, shade_));
            g.fillRect(fullBar() ? bounds.withHeight(2.0f) : bounds.withWidth(5.0f));
        }

        if (coloured) {
            g.setColour(deriveShadedTrackSwatch(trackColour_, shade_));
            g.fillRoundedRectangle(foot, 3.0f);
        }

        paintControlCard(g, gainLabel_->getBounds());
        if (policy_.pan)
            paintControlCard(g, panLabel_->getBounds());
    }

    /** @brief How much darker to draw its colour. See core/TrackShade.hpp. */
    void setShade(float shade) {
        if (shade_ != shade) {
            shade_ = shade;
            repaint();
        }
    }

    juce::Colour getTrackColour() const {
        return trackColour_;
    }

    void setShowRecordMonitor(bool show) {
        recordButton_->setVisible(show && policy_.record);
        monitorButton_->setVisible(show && policy_.monitor);
        resized();
    }

    void resized() override {
        static_assert(MIXER_STRIP_HEIGHT ==
                      2 * kStripPadding + kStripMeter + 2 * kStripRow + 2 * kStripGap);
        static_assert(RECORD_MONITOR_ROW_HEIGHT == kStripRow + kStripGap);
        auto bounds = getLocalBounds().withTrimmedBottom(GRID_PADDING).reduced(kStripPadding);
        if (!fullBar())
            bounds.removeFromLeft(5);

        meter_->setBounds(bounds.removeFromTop(kStripMeter));
        bounds.removeFromTop(kStripGap);
        const auto gainRow = bounds.removeFromTop(kStripRow);
        if (policy_.pan)
            layoutPair(gainRow, *gainLabel_, *panLabel_);
        else
            gainLabel_->setBounds(gainRow);

        bounds.removeFromTop(kStripGap);
        const auto buttonRow = bounds.removeFromTop(kStripRow);
        if (chordAudition_ != nullptr) {
            chordAudition_->setBounds(buttonRow);
        } else {
            layoutPair(buttonRow, *speakerButton_, *soloButton_);
            fitStripIcon(*speakerButton_, 14.0f, 10.0f);
            fitStripIcon(*soloButton_, 10.0f, 10.0f);
        }
        if (recordButton_->isVisible()) {
            bounds.removeFromTop(kStripGap);
            layoutPair(bounds.removeFromTop(kStripRow), *recordButton_, *monitorButton_);
            fitStripIcon(*recordButton_, 10.0f, 10.0f);
            fitStripIcon(*monitorButton_, 16.0f, 5.5f);
        }
    }

    void setMeterLevels(const MeterData& levels) {
        meter_->setLevels(levels);
    }

    void updateFromTrack(const TrackInfo& track) {
        gainLabel_->setValue(gainToDb(track.volume), juce::dontSendNotification);
        panLabel_->setValue(track.pan, juce::dontSendNotification);
        speakerButton_->setToggleState(track.muted, juce::dontSendNotification);
        soloButton_->setToggleState(track.soloed, juce::dontSendNotification);
        recordButton_->setToggleState(track.recordArmed, juce::dontSendNotification);
        monitorButton_->refresh();
        if (chordAudition_ != nullptr)
            chordAudition_->refresh();
        trackColour_ = track.colour;
        resized();
        repaint();
    }

    TrackId getTrackId() const {
        return trackId_;
    }

  private:
    static bool fullBar() {
        return Config::getInstance().getTrackColourStyle() == "full";
    }

    static void layoutPair(juce::Rectangle<int> row, juce::Component& left,
                           juce::Component& right) {
        left.setBounds(row.removeFromLeft((row.getWidth() - kStripGap) / 2));
        row.removeFromLeft(kStripGap);
        right.setBounds(row);
    }

    void captureMultiTrackBase() {
        auto& sel = SelectionManager::getInstance();
        if (!sel.isTrackSelected(trackId_) || sel.getSelectedTrackCount() < 2)
            return;
        auto& tm = TrackManager::getInstance();
        for (auto tid : sel.getSelectedTracks()) {
            if (const auto* t = tm.getTrack(tid)) {
                multiTrackBaseVolumes_[tid] = t->volume;
                multiTrackBasePans_[tid] = t->pan;
            }
        }
        multiTrackDragStartDb_ = gainLabel_->getValue();
        multiTrackDragStartPan_ = panLabel_->getValue();
    }

    // A strip in a multi-selection moves every selected track by the same delta.
    void applyGain() {
        const auto db = static_cast<float>(gainLabel_->getValue());
        if (multiTrackBaseVolumes_.empty()) {
            UndoManager::getInstance().executeCommand(
                std::make_unique<SetTrackVolumeCommand>(trackId_, dbToGain(db)));
            return;
        }
        const double deltaDb = db - multiTrackDragStartDb_;
        for (const auto& [tid, baseVolume] : multiTrackBaseVolumes_) {
            const float newDb =
                juce::jlimit(MIN_DB, MAX_DB, static_cast<float>(gainToDb(baseVolume) + deltaDb));
            UndoManager::getInstance().executeCommand(
                std::make_unique<SetTrackVolumeCommand>(tid, dbToGain(newDb)));
        }
    }

    void applyPan() {
        const double pan = panLabel_->getValue();
        if (multiTrackBasePans_.empty()) {
            UndoManager::getInstance().executeCommand(
                std::make_unique<SetTrackPanCommand>(trackId_, static_cast<float>(pan)));
            return;
        }
        const double delta = pan - multiTrackDragStartPan_;
        for (const auto& [tid, basePan] : multiTrackBasePans_) {
            const float newPan = juce::jlimit(-1.0f, 1.0f, static_cast<float>(basePan + delta));
            UndoManager::getInstance().executeCommand(
                std::make_unique<SetTrackPanCommand>(tid, newPan));
        }
    }

    TrackId trackId_;
    juce::Colour trackColour_;
    std::unique_ptr<LevelMeter> meter_ = makeStripMeter(*this);
    std::unique_ptr<DraggableValueLabel> gainLabel_;
    std::unique_ptr<DraggableValueLabel> panLabel_;
    std::unique_ptr<SvgButton> speakerButton_;
    std::unique_ptr<SvgButton> soloButton_;
    std::unique_ptr<SvgButton> recordButton_;
    std::unique_ptr<MonitorControl> monitorButton_;
    std::unique_ptr<ChordAuditionControl> chordAudition_;
    TrackControlsPolicy policy_;
    float shade_ = 0.0f;

    std::unordered_map<TrackId, float> multiTrackBaseVolumes_;
    std::unordered_map<TrackId, float> multiTrackBasePans_;
    double multiTrackDragStartDb_ = 0.0;
    double multiTrackDragStartPan_ = 0.0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MiniChannelStrip)
};

// Master gain in the scenes column, level with the track strips.
class SessionView::MiniMasterStrip : public juce::Component, public juce::SettableTooltipClient {
  public:
    MiniMasterStrip() {
        setTooltip("Click to select the master. Right-click to choose which mixer rows to show.");
        gainLabel_ = makeGainLabel();
        gainLabel_->setTooltip(tr("tracks.master_volume.tooltip"));
        gainLabel_->setValue(gainToDb(TrackManager::getInstance().getMasterChannel().volume),
                             juce::dontSendNotification);
        gainLabel_->onValueChange = [this]() {
            UndoManager::getInstance().executeCommand(std::make_unique<SetMasterVolumeCommand>(
                dbToGain(static_cast<float>(gainLabel_->getValue()))));
        };
        addAndMakeVisible(*gainLabel_);
        gainLabel_->addMouseListener(this, false);
    }

    void mouseDown(const juce::MouseEvent& e) override {
        if (e.mods.isPopupMenu() && onContextMenu)
            onContextMenu();
        else if (e.eventComponent == this)
            SelectionManager::getInstance().selectTrack(MASTER_TRACK_ID);
    }

    std::function<void()> onContextMenu;

    void paint(juce::Graphics& g) override {
        const auto bounds = getLocalBounds().toFloat().reduced(0.5f);
        g.setColour(ActiveTheme::getColour(ActiveTheme::SESSION_STOP_ROW));
        g.fillRoundedRectangle(bounds, 6.0f);
        g.setColour(ActiveTheme::getColour(ActiveTheme::SESSION_CONTROL_BORDER));
        g.drawRoundedRectangle(bounds, 6.0f, 1.0f);

        g.setColour(ActiveTheme::getColour(ActiveTheme::SESSION_LABEL));
        g.setFont(session_paint::labelFont(9.5f));
        g.drawText(magda::technicalText(magda::TechnicalTextToken::Master).toUpperCase(),
                   getLocalBounds().reduced(kStripPadding + 4, kStripPadding).withHeight(14),
                   juce::Justification::centredLeft, false);
        paintControlCard(g, gainLabel_->getBounds());
    }

    void resized() override {
        auto bounds = getLocalBounds().reduced(kStripPadding);
        gainLabel_->setBounds(bounds.removeFromBottom(kStripRow));
        bounds.removeFromBottom(kStripGap);
        meter_->setBounds(bounds.removeFromBottom(kStripMeter));
    }

    void setMeterLevels(const MeterData& levels) {
        meter_->setLevels(levels);
    }

    void updateVolume(float volume) {
        gainLabel_->setValue(gainToDb(volume), juce::dontSendNotification);
    }

  private:
    std::unique_ptr<LevelMeter> meter_ = makeStripMeter(*this);
    std::unique_ptr<DraggableValueLabel> gainLabel_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MiniMasterStrip)
};

SessionView::SessionView() {
    MidiBridge::getInstance().addMidiDeviceListListener(this);
    numScenes_ = std::max(
        1, static_cast<int>(ProjectManager::getInstance().getCurrentProjectInfo().scenes.size()));

    syncMixerVisibilityFromConfig();

    toggleRail_ = std::make_unique<SessionToggleRail>();
    toggleRail_->onToggleChanged = [this]() {
        syncMixerVisibilityFromConfig();
        resized();
    };
    addAndMakeVisible(*toggleRail_);

    widthPresets_ = std::make_unique<TrackWidthPresetButtons>();
    widthPresets_->onWidthChosen = [this](int width) {
        setAllColumnWidths(width);
        resized();
    };
    toggleRail_->addAndMakeVisible(*widthPresets_);

    // Create header container for clipping
    headerContainer = std::make_unique<HeaderContainer>();
    headerContainer->onPaintOverChildren = [this](juce::Graphics& g) {
        paintHeaderDragFeedback(g);
    };
    addAndMakeVisible(*headerContainer);

    // Create scene container for clipping
    sceneContainer = std::make_unique<SceneContainer>();
    addAndMakeVisible(*sceneContainer);

    // Create viewport for scrollable grid with custom grid content
    gridContent = std::make_unique<GridContent>(CLIP_SLOT_HEIGHT, TRACK_SEPARATOR_WIDTH,
                                                CLIP_SLOT_MARGIN, numScenes_);
    gridContent->onContextMenu = [this]() {
        juce::PopupMenu menu;
        menu.addItem(1, "Add Scene");
        menu.addItem(2, "Remove Scene");
        auto safeThis = juce::Component::SafePointer<SessionView>(this);
        menu.showMenuAsync(juce::PopupMenu::Options(), [safeThis](int result) {
            if (!safeThis)
                return;
            if (result == 1)
                safeThis->addScene();
            else if (result == 2)
                safeThis->removeScene();
        });
    };
    gridViewport = std::make_unique<GridViewport>();
    gridViewport->onContextMenu = [this]() {
        juce::PopupMenu menu;
        menu.addItem(1, "Add Scene");
        menu.addItem(2, "Remove Scene");
        auto safeThis = juce::Component::SafePointer<SessionView>(this);
        menu.showMenuAsync(juce::PopupMenu::Options(), [safeThis](int result) {
            if (!safeThis)
                return;
            if (result == 1)
                safeThis->addScene();
            else if (result == 2)
                safeThis->removeScene();
        });
    };
    gridViewport->setViewedComponent(gridContent.get(), false);
    // The viewport remains the source of truth for both axes, but its native bars stay hidden.
    // The shared MAGDA scrollbars below/beside the Session content mirror these ranges, while
    // these flags preserve trackpad and wheel scrolling over the clip matrix.
    gridViewport->setScrollBarsShown(false, false, true, true);
    addAndMakeVisible(*gridViewport);

    scrollContainer_ = std::make_unique<MainViewScrollContainer>(
        ZoomScrollBar::InteractionMode::ScrollOnly, ZoomScrollBar::InteractionMode::ScrollOnly);
    scrollContainer_->setAutoHideEnabled(Config::getInstance().getMainViewScrollbarsAutoHide());
    scrollContainer_->bindViewport(
        *gridViewport, true, true, [this](MainViewScrollContainer::Axis axis, double rangeStart) {
            viewportScrolled(axis == MainViewScrollContainer::Axis::Horizontal, rangeStart);
        });
    addAndMakeVisible(*scrollContainer_);

    // Create I/O routing container (between grid and faders, hidden by default)
    ioContainer_ = std::make_unique<IOContainer>();
    ioContainer_->onContextMenu = [this]() { showMixerContextMenu(); };
    addChildComponent(*ioContainer_);

    // Create send section container (between stop buttons and IO row, hidden by default)
    sendSectionContainer_ = std::make_unique<SendSectionContainer>();
    sendSectionContainer_->onContextMenu = [this]() { showMixerContextMenu(); };
    addChildComponent(*sendSectionContainer_);

    // Create send resize handle (top edge of send section)
    sendResizeHandle_ = std::make_unique<ResizeHandle>(ResizeHandle::Vertical);
    sendResizeHandle_->setTooltip(
        "Drag to change the height of the sends. Right-click to choose which mixer rows to show.");
    sendResizeHandle_->onResizeStart = [this]() { dragStartSendHeight_ = sendSectionHeight_; };
    sendResizeHandle_->onResize = [this](int delta) {
        sendSectionHeight_ = juce::jlimit(MIN_SEND_SECTION_HEIGHT, MAX_SEND_SECTION_HEIGHT,
                                          dragStartSendHeight_ - delta);
        resized();
    };
    sendResizeHandle_->onContextMenu = [this]() { showMixerContextMenu(); };
    addChildComponent(*sendResizeHandle_);

    // Create fader container at the bottom
    faderContainer = std::make_unique<FaderContainer>();
    addAndMakeVisible(*faderContainer);

    stopRowContainer_ = std::make_unique<StopRowContainer>();
    for (auto& backdrop : pinnedBackdrops_) {
        backdrop = std::make_unique<PinnedBackdrop>();
        backdrop->onWheel = [this](const juce::MouseEvent& event, juce::MouseWheelDetails& wheel) {
            return scrollPinnedColumns(event, wheel);
        };
    }
    headerContainer->addChildComponent(*pinnedBackdrops_[HeaderRow]);
    gridContent->addChildComponent(*pinnedBackdrops_[GridRow]);
    stopRowContainer_->addChildComponent(*pinnedBackdrops_[StopRow]);
    sendSectionContainer_->addChildComponent(*pinnedBackdrops_[SendRow]);
    ioContainer_->addChildComponent(*pinnedBackdrops_[IORow]);
    faderContainer->addChildComponent(*pinnedBackdrops_[FaderRow]);
    addAndMakeVisible(*stopRowContainer_);

    pinnedScroll_ = std::make_unique<MainViewScrollContainer>();
    pinnedScroll_->setRangeChangedCallback(
        MainViewScrollContainer::Axis::Horizontal, [this](double start, double) {
            setPinnedScrollOffset(juce::roundToInt(start * getPinnedColumnsWidth()));
        });
    pinnedScroll_->setWheelCallback(
        MainViewScrollContainer::Axis::Horizontal,
        [this](const juce::MouseEvent& event, const juce::MouseWheelDetails& wheel) {
            auto remaining = wheel;
            scrollPinnedColumns(event, remaining);
        });
    addAndMakeVisible(*pinnedScroll_);

    pinnedDivider_ = std::make_unique<PinnedSectionDivider>();
    pinnedDivider_->currentWidth = [this] { return pinnedVisibleWidth_; };
    pinnedDivider_->relayout = [this] { resized(); };
    addChildComponent(*pinnedDivider_);

    stopAllButton_ = std::make_unique<SessionStopButton>("STOP ALL");
    stopAllButton_->onClick = []() { ClipManager::getInstance().stopAllClips(); };
    addAndMakeVisible(*stopAllButton_);

    setupSceneButtons();

    sceneColumnAddCell_ = std::make_unique<AddSceneCell>();
    sceneColumnAddCell_->onClick = [this]() { addScene(); };
    sceneContainer->addAndMakeVisible(*sceneColumnAddCell_);

    scenesLabel_ = std::make_unique<ScenesLabel>();
    addAndMakeVisible(*scenesLabel_);

    // Create master strip in the fader row (scene column area)
    masterStrip_ = std::make_unique<MiniMasterStrip>();
    masterStrip_->onContextMenu = [this]() { showMixerContextMenu(); };
    addAndMakeVisible(*masterStrip_);

    // Create drag ghost label for file drag preview (added to grid content)
    dragGhostLabel_ = std::make_unique<juce::Label>();
    dragGhostLabel_->setFont(FontManager::getInstance().getUIFontBold(11.0f));
    dragGhostLabel_->setJustificationType(juce::Justification::centred);
    dragGhostLabel_->setColour(juce::Label::backgroundColourId,
                               ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY).withAlpha(0.6f));
    dragGhostLabel_->setColour(juce::Label::textColourId, ActiveTheme::getTextColour());
    dragGhostLabel_->setColour(juce::Label::outlineColourId,
                               ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY));
    dragGhostLabel_->setVisible(false);
    gridContent->addAndMakeVisible(*dragGhostLabel_);

    // Register as TrackManager listener
    TrackManager::getInstance().addListener(this);

    // Register as ClipManager listener
    ClipManager::getInstance().addListener(this);

    ProjectManager::getInstance().addListener(this);

    // Register as SelectionManager listener so multi-selected headers light up
    SelectionManager::getInstance().addListener(this);

    Config::getInstance().addListener(this);

    // Build tracks from TrackManager
    rebuildTracks();
}

SessionView::~SessionView() {
    MidiBridge::getInstance().removeMidiDeviceListListener(this);
    if (audioEngine_) {
        if (auto* hardware = audioEngine_->getAudioIO())
            hardware->removeListener(this);
    }
    stopTimer();
    TrackManager::getInstance().removeListener(this);
    ClipManager::getInstance().removeListener(this);
    ProjectManager::getInstance().removeListener(this);
    SelectionManager::getInstance().removeListener(this);
    Config::getInstance().removeListener(this);
}

void SessionView::tracksChanged() {
    DBG("SessionView::tracksChanged oldVisibleTracks=" << formatTrackIds(visibleTrackIds_)
                                                       << " sessionClips=" << formatSessionClips());
    rebuildTracks();
}

void SessionView::projectOpened(const ProjectInfo& info) {
    syncScenesFromProject(info);
}

void SessionView::projectPropertiesChanged() {
    syncScenesFromProject(ProjectManager::getInstance().getCurrentProjectInfo());
}

void SessionView::trackPropertyChanged(int trackId) {
    // Find the track in our visible list
    const auto* track = TrackManager::getInstance().getTrack(trackId);
    if (!track)
        return;

    for (auto& [column, view] : separatorViews_) {
        if (view->getTrackId() == trackId)
            view->repaint();
    }
    if (foldedChordStrip_ != nullptr && foldedChordStrip_->getTrackId() == trackId)
        foldedChordStrip_->repaint();

    const int index = trackIndexOf(trackId);

    // A new colour can change which neighbours match.
    if (index >= 0 && index < static_cast<int>(trackMiniStrips_.size()) &&
        trackMiniStrips_[static_cast<size_t>(index)]->getTrackColour() != track->colour)
        updateTrackShades();

    if (index >= 0 && index < static_cast<int>(trackHeaders.size())) {
        // Update header text with collapse indicator for groups
        juce::String headerText = track->name;
        if (track->isGroup()) {
            bool collapsed = track->isCollapsedIn(currentViewMode_);
            headerText = (collapsed ? juce::String(juce::CharPointer_UTF8("\xe2\x96\xb6 "))
                                    : juce::String(juce::CharPointer_UTF8("\xe2\x96\xbc "))) +
                         track->name;
        }
        trackHeaders[index]->setButtonText(headerText);
        static_cast<TrackHeaderButton*>(trackHeaders[index].get())->setTrackColour(track->colour);

        // Sync strip state (volume, mute, solo, colour)
        if (index < static_cast<int>(trackMiniStrips_.size())) {
            trackMiniStrips_[index]->updateFromTrack(*track);
        }

        // Sync IO strip routing state
        if (index < static_cast<int>(trackIOStrips_.size())) {
            trackIOStrips_[index]->updateFromTrack();
        }

        // Sync send strip state
        if (index < static_cast<int>(trackSendStrips_.size())) {
            trackSendStrips_[index]->updateFromTrack();
        }

        // Refresh clip slots for this track so the empty-slot record/stop glyph
        // tracks the track's record-arm state.
        if (index < static_cast<int>(clipSlots.size())) {
            int numSlots = static_cast<int>(clipSlots[index].size());
            for (int sceneIndex = 0; sceneIndex < numSlots; ++sceneIndex) {
                updateClipSlotAppearance(index, sceneIndex);
            }
        }
    }
}

void SessionView::trackDevicesChanged(TrackId trackId) {
    // Sends are notified via trackDevicesChanged — forward to trackPropertyChanged
    trackPropertyChanged(trackId);
}

void SessionView::masterChannelChanged() {
    // Update master strip from master channel state
    if (masterStrip_) {
        const auto& master = TrackManager::getInstance().getMasterChannel();
        masterStrip_->updateVolume(master.volume);
    }
}

bool SessionView::isPinnedColumn(int trackIndex) const {
    return trackIndex >= firstPinnedIndex_ &&
           trackIndex < static_cast<int>(trackColumnWidths_.size());
}

int SessionView::getTrackX(int trackIndex) const {
    const bool pinned = isPinnedColumn(trackIndex);
    int x = pinned ? getPinnedAreaX() - pinnedScrollOffset_ : 0;
    for (int i = pinned ? firstPinnedIndex_ : 0;
         i < trackIndex && i < static_cast<int>(trackColumnWidths_.size()); ++i) {
        x += trackColumnWidths_[i] + TRACK_SEPARATOR_WIDTH;
    }
    return x;
}

int SessionView::getScrollingTracksWidth() const {
    int total = 0;
    for (int i = 0; i < firstPinnedIndex_ && i < static_cast<int>(trackColumnWidths_.size()); ++i)
        total += trackColumnWidths_[i] + TRACK_SEPARATOR_WIDTH;
    return total;
}

int SessionView::getPinnedColumnsWidth() const {
    int total = 0;
    for (int i = firstPinnedIndex_; i < static_cast<int>(trackColumnWidths_.size()); ++i)
        total += trackColumnWidths_[i] + TRACK_SEPARATOR_WIDTH;
    return total;
}

int SessionView::getPinnedAreaX() const {
    return trackHeaderScrollOffset + scrollingAreaWidth_ + PINNED_SPACER_WIDTH;
}

juce::Range<int> SessionView::visibleSectionRange(bool pinned) const {
    return pinned ? juce::Range<int>::withStartAndLength(scrollingAreaWidth_ + PINNED_SPACER_WIDTH,
                                                         pinnedVisibleWidth_)
                  : juce::Range<int>(0, scrollingAreaWidth_);
}

int SessionView::getTrackIndexAtX(int x) const {
    // What is under the pinned section is hidden, so the pinned columns answer first.
    if (isPinnedColumn(firstPinnedIndex_) && x - trackHeaderScrollOffset >= scrollingAreaWidth_) {
        const auto widths = std::span<const int>(trackColumnWidths_)
                                .subspan(static_cast<size_t>(firstPinnedIndex_));
        const int column =
            pinned_section::columnAt(widths, TRACK_SEPARATOR_WIDTH, pinnedVisibleWidth_,
                                     pinnedScrollOffset_, x - getPinnedAreaX());
        return column < 0 ? -1 : firstPinnedIndex_ + column;
    }

    int cumX = 0;
    for (int i = 0; i < firstPinnedIndex_ && i < static_cast<int>(trackColumnWidths_.size()); ++i) {
        cumX += trackColumnWidths_[i] + TRACK_SEPARATOR_WIDTH;
        if (x < cumX)
            return i;
    }
    return -1;
}

int SessionView::headerDragSectionEnd() const {
    return isPinnedColumn(headerDragIndex_) ? static_cast<int>(visibleTrackIds_.size())
                                            : firstPinnedIndex_;
}

bool SessionView::isSeparatorColumn(int column) const {
    const auto* track =
        TrackManager::getInstance().getTrack(visibleTrackIds_[static_cast<size_t>(column)]);
    return track != nullptr && track->isSeparator();
}

bool SessionView::isFoldedChordColumn(int column) const {
    const auto* track =
        TrackManager::getInstance().getTrack(visibleTrackIds_[static_cast<size_t>(column)]);
    return track != nullptr && track->type == TrackType::Chord &&
           track->isCollapsedIn(currentViewMode_);
}

bool SessionView::isStripOnlyColumn(int column) const {
    return isSeparatorColumn(column) || isFoldedChordColumn(column);
}

void SessionView::setAllColumnWidths(int width) {
    for (size_t i = 0; i < trackColumnWidths_.size() && i < visibleTrackIds_.size(); ++i) {
        if (!isStripOnlyColumn(static_cast<int>(i)))
            trackColumnWidths_[i] = width;
    }
}

void SessionView::rebuildTracks() {
    DBG("SessionView::rebuildTracks begin oldVisibleTracks="
        << formatTrackIds(visibleTrackIds_) << " gridChildren="
        << gridContent->getNumChildComponents() << " sessionClips=" << formatSessionClips());

    // Widths follow the track, not the column: a deleted separator's width must
    // not pass to whichever track takes its place.
    std::unordered_map<TrackId, int> oldWidths;
    for (size_t i = 0; i < visibleTrackIds_.size() && i < trackColumnWidths_.size(); ++i)
        oldWidths[visibleTrackIds_[i]] = trackColumnWidths_[i];

    // Clear existing track headers, clip slots, strips, IO strips, and send strips
    separatorViews_.clear();
    foldedChordStrip_.reset();
    foldedChordColumn_ = -1;
    trackHeaders.clear();
    clipSlots.clear();
    trackMiniStrips_.clear();
    trackIOStrips_.clear();
    trackSendViewports_.clear();
    trackSendStrips_.clear();
    trackResizeHandles_.clear();
    trackStopButtons_.clear();
    addSceneCells_.clear();
    visibleTrackIds_.clear();

    auto& trackManager = TrackManager::getInstance();

    // Build hierarchical list of visible track IDs (respecting collapse state)
    std::function<void(TrackId)> addTrackRecursive = [&](TrackId trackId) {
        const auto* track = trackManager.getTrack(trackId);
        if (!track || !track->isVisibleIn(currentViewMode_))
            return;

        if (traitsOf(track->type).sitsBesideMaster)
            return;  // Added below, in the pinned section.

        visibleTrackIds_.push_back(trackId);

        // Add children if group is not collapsed
        if (track->isGroup() && !track->isCollapsedIn(currentViewMode_)) {
            for (auto childId : track->childIds) {
                addTrackRecursive(childId);
            }
        }
    };

    // Start with visible top-level tracks
    auto topLevelTracks = trackManager.getVisibleTopLevelTracks(currentViewMode_);
    for (auto trackId : topLevelTracks) {
        addTrackRecursive(trackId);
    }

    firstPinnedIndex_ = static_cast<int>(visibleTrackIds_.size());
    for (const auto trackId : pinnedStripOrder(trackManager.getTracks(), currentViewMode_))
        visibleTrackIds_.push_back(trackId);

    int numTracks = static_cast<int>(visibleTrackIds_.size());
    DBG("SessionView::rebuildTracks visibleTracks=" << formatTrackIds(visibleTrackIds_)
                                                    << " sessionClips=" << formatSessionClips());

    // Initialize per-track widths (preserve existing widths where possible)
    trackColumnWidths_.assign(static_cast<size_t>(numTracks), DEFAULT_CLIP_SLOT_WIDTH);
    for (int i = 0; i < numTracks; ++i) {
        const auto trackId = visibleTrackIds_[static_cast<size_t>(i)];
        const auto old = oldWidths.find(trackId);
        const auto* track = trackManager.getTrack(trackId);
        auto& width = trackColumnWidths_[static_cast<size_t>(i)];
        if (track != nullptr && track->type == TrackType::Chord) {
            // Folding keeps the width to come back to.
            if (old != oldWidths.end() && old->second != FoldedChordStrip::WIDTH)
                chordUnfoldedWidth_ = old->second;
            width = isFoldedChordColumn(i) ? FoldedChordStrip::WIDTH : chordUnfoldedWidth_;
        } else if (old != oldWidths.end()) {
            width = old->second;
        } else if (isSeparatorColumn(i)) {
            width = TrackSeparatorView::WIDTH;
        }
    }

    // Create per-track resize handles
    trackResizeHandles_.clear();
    for (int i = 0; i < numTracks; ++i) {
        auto handle = std::make_unique<ResizeHandle>(ResizeHandle::Horizontal);
        int trackIdx = i;
        handle->setTooltip(isSeparatorColumn(i) ? "Drag to change the width of the separator."
                                                : "Drag to change the width of the track. Alt-drag "
                                                  "gives all tracks the same width.");
        handle->onResizeStart = [this, trackIdx]() {
            dragStartTrackWidth_ = trackColumnWidths_[trackIdx];
        };
        // Alt sets every column to the dragged width, as Alt does on the mixer's channels.
        handle->onResize = [this, trackIdx](int delta) {
            if (isSeparatorColumn(trackIdx)) {
                trackColumnWidths_[trackIdx] =
                    juce::jlimit(TrackSeparatorView::WIDTH, TrackSeparatorView::MAX_WIDTH,
                                 dragStartTrackWidth_ + delta);
                resized();
                return;
            }

            const int width =
                juce::jlimit(MIN_TRACK_WIDTH, MAX_TRACK_WIDTH, dragStartTrackWidth_ + delta);
            if (juce::ModifierKeys::getCurrentModifiers().isAltDown())
                setAllColumnWidths(width);
            else
                trackColumnWidths_[trackIdx] = width;
            resized();
        };
        headerContainer->addAndMakeVisible(*handle);
        handle->setVisible(!isFoldedChordColumn(i));
        trackResizeHandles_.push_back(std::move(handle));
    }

    // Update grid content track count
    gridContent->setNumTracks(numTracks);

    // Create track headers for visible tracks only
    for (int i = 0; i < numTracks; ++i) {
        const auto* track = trackManager.getTrack(visibleTrackIds_[i]);
        if (!track)
            continue;

        auto header = std::make_unique<TrackHeaderButton>();

        // Show collapse indicator for groups
        juce::String headerText = track->name;
        if (track->isGroup()) {
            bool collapsed = track->isCollapsedIn(currentViewMode_);
            headerText = (collapsed ? juce::String(juce::CharPointer_UTF8("\xe2\x96\xb6 "))   // ▶
                                    : juce::String(juce::CharPointer_UTF8("\xe2\x96\xbc ")))  // ▼
                         + track->name;
        }
        header->setTrackColour(track->colour);
        header->setButtonText(headerText);
        header->setTooltip(
            track->isGroup()
                ? "Click to select the group, and to show or hide its tracks. Drag to move it. "
                  "Right-click for its menu."
                : "Click to select the track. Drag to move it. Right-click for its menu.");

        // Click handler - select track and toggle collapse for groups.
        // Modifier-aware: Cmd toggles in/out of the multi-selection,
        // Shift range-selects from the anchor. Modifiers are captured in
        // onHeaderMouseDown because juce::TextButton::onClick doesn't
        // surface them on its own.
        TrackId trackId = track->id;
        header->onClick = [this, trackId]() {
            auto& sel = SelectionManager::getInstance();
            if (lastHeaderClickCmd_) {
                sel.toggleTrackSelection(trackId);
                return;
            }
            if (lastHeaderClickShift_) {
                TrackId anchor = sel.getAnchorTrack();
                const auto& tracks = TrackManager::getInstance().getTracks();
                int anchorIdx = -1, clickedIdx = -1;
                for (size_t k = 0; k < tracks.size(); ++k) {
                    if (tracks[k].id == anchor)
                        anchorIdx = static_cast<int>(k);
                    if (tracks[k].id == trackId)
                        clickedIdx = static_cast<int>(k);
                }
                if (anchorIdx >= 0 && clickedIdx >= 0) {
                    int lo = std::min(anchorIdx, clickedIdx);
                    int hi = std::max(anchorIdx, clickedIdx);
                    std::unordered_set<TrackId> rangeIds;
                    for (int k = lo; k <= hi; ++k)
                        rangeIds.insert(tracks[k].id);
                    sel.selectTracks(rangeIds);
                    return;
                }
                // Fall through to single select if we can't form a range
            }
            selectTrack(trackId);

            // Additionally toggle collapse for groups
            const auto* t = TrackManager::getInstance().getTrack(trackId);
            if (t && t->isGroup()) {
                bool collapsed = t->isCollapsedIn(currentViewMode_);
                TrackManager::getInstance().setTrackCollapsed(trackId, !collapsed);
            }
        };

        header->onDeleteTrack = [trackId]() { deleteTracksFromMenu(trackId); };
        header->canGroupSelectedTracks = [trackId]() {
            auto& sel = SelectionManager::getInstance();
            return sel.getSelectedTrackCount() >= 2 && sel.isTrackSelected(trackId);
        };
        header->onGroupSelectedTracks = []() {
            auto& sel = SelectionManager::getInstance();
            std::vector<TrackId> selectedTracks(sel.getSelectedTracks().begin(),
                                                sel.getSelectedTracks().end());
            auto cmd = std::make_unique<GroupTracksCommand>(selectedTracks, "Group");
            auto* cmdPtr = cmd.get();
            UndoManager::getInstance().executeCommand(std::move(cmd));
            TrackId groupId = cmdPtr->getCreatedGroupId();
            if (groupId != INVALID_TRACK_ID)
                sel.selectTrack(groupId);
        };
        header->canUngroupTracks = [trackId]() {
            const auto* track = TrackManager::getInstance().getTrack(trackId);
            return track != nullptr && track->isGroup() && !track->childIds.empty();
        };
        header->onUngroupTracks = [trackId]() {
            auto cmd = std::make_unique<UngroupTrackCommand>(trackId);
            auto childIds = cmd->getChildren();
            UndoManager::getInstance().executeCommand(std::move(cmd));
            if (!childIds.empty()) {
                std::unordered_set<TrackId> selectedChildren(childIds.begin(), childIds.end());
                SelectionManager::getInstance().selectTracks(selectedChildren);
            }
        };

        int headerIdx = i;
        header->onHeaderMouseDown = [this, headerIdx](const juce::MouseEvent& e) {
            // Capture modifier state for the upcoming onClick (TextButton
            // doesn't pass modifiers through to its click callback).
            lastHeaderClickCmd_ = e.mods.isCommandDown();
            lastHeaderClickShift_ = e.mods.isShiftDown();
            headerDragIndex_ = headerIdx;
            headerDragStartX_ = getTrackX(headerIdx) + trackColumnWidths_[headerIdx] / 2;
        };
        header->onHeaderMouseDrag = [this](const juce::MouseEvent& e) {
            if (headerDragIndex_ < 0)
                return;
            auto localE = e.getEventRelativeTo(headerContainer.get());
            int dx = std::abs(localE.x - (headerDragStartX_ - trackHeaderScrollOffset));
            if (!headerIsDragging_ && dx > HEADER_DRAG_THRESHOLD)
                headerIsDragging_ = true;
            if (headerIsDragging_) {
                calculateHeaderDropTarget(localE.x + trackHeaderScrollOffset);
                headerContainer->repaint();
            }
        };
        header->onHeaderMouseUp = [this](const juce::MouseEvent&) {
            if (headerIsDragging_)
                executeHeaderDrop();
            resetHeaderDragState();
        };

        headerContainer->addAndMakeVisible(*header);
        if (track->isSeparator()) {
            header->setVisible(false);
            auto view = std::make_unique<TrackSeparatorView>(trackId);
            view->onPress = header->onHeaderMouseDown;
            view->onDrag = header->onHeaderMouseDrag;
            view->onRelease = header->onHeaderMouseUp;
            addAndMakeVisible(*view);
            separatorViews_.emplace_back(i, std::move(view));
        }
        if (isFoldedChordColumn(i)) {
            header->setVisible(false);
            foldedChordStrip_ = std::make_unique<FoldedChordStrip>(trackId);
            foldedChordColumn_ = i;
            addAndMakeVisible(*foldedChordStrip_);
        } else if (track->type == TrackType::Chord) {
            header->showFoldChevron([trackId] { setChordTrackFolded(trackId, true); });
        }
        trackHeaders.push_back(std::move(header));
    }

    // Create clip slots for each visible track
    for (int track = 0; track < numTracks; ++track) {
        std::vector<std::unique_ptr<juce::TextButton>> trackSlots;
        TrackId slotTrackId = visibleTrackIds_[track];
        const auto* slotTrack = trackManager.getTrack(slotTrackId);
        bool isGroup = slotTrack && slotTrack->isGroup();
        // A group has no clips of its own but launches its children's.
        bool isClosed = slotTrack && !isGroup && !slotTrack->acceptsAnyUserClip();
        const bool isStripOnly = isStripOnlyColumn(track);

        for (int scene = 0; !isStripOnly && scene < numScenes_; ++scene) {
            auto slot = std::make_unique<ClipSlotButton>();

            slot->setButtonText("");
            slot->isGroupSlot = isGroup;
            slot->isClosedSlot = isClosed;
            slot->setColour(juce::TextButton::buttonColourId,
                            ActiveTheme::getColour(ActiveTheme::SURFACE));
            slot->setColour(juce::TextButton::textColourOffId,
                            ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY));

            wireClipSlotCallbacks(*slot, track, scene);

            gridContent->addAndMakeVisible(*slot);
            trackSlots.push_back(std::move(slot));
        }

        clipSlots.push_back(std::move(trackSlots));

        auto addCell = std::make_unique<AddSceneCell>();
        addCell->onClick = [this]() { addScene(); };
        gridContent->addAndMakeVisible(*addCell);
        addCell->setVisible(!isStripOnly);
        addSceneCells_.push_back(std::move(addCell));

        auto stopButton = std::make_unique<SessionStopButton>();
        stopButton->onClick = [this, slotTrackId]() {
            if (audioEngine_ != nullptr)
                for (auto leafId : leafTrackIds(slotTrackId))
                    audioEngine_->stopSessionTrack(leafId);
        };
        stopRowContainer_->addChildComponent(*stopButton);
        stopButton->setVisible(!isClosed && !isStripOnly);
        trackStopButtons_.push_back(std::move(stopButton));
    }

    // Create the mixer strips
    for (int i = 0; i < numTracks; ++i) {
        TrackId trackId = visibleTrackIds_[i];
        const auto* track = trackManager.getTrack(trackId);
        if (!track)
            continue;

        auto strip = std::make_unique<MiniChannelStrip>(trackId, *track);
        strip->onContextMenu = [this]() { showMixerContextMenu(); };
        strip->setShowRecordMonitor(recordMonitorVisible_);
        faderContainer->addAndMakeVisible(*strip);
        strip->setVisible(!isStripOnlyColumn(i));
        trackMiniStrips_.push_back(std::move(strip));
    }

    // Create mini I/O routing strips per track
    for (int i = 0; i < numTracks; ++i) {
        TrackId trackId = visibleTrackIds_[i];
        auto ioStrip = std::make_unique<MiniIOStrip>(trackId, audioEngine_);
        ioContainer_->addAndMakeVisible(*ioStrip);
        ioStrip->setVisible(columnHasRoutingRows(i));
        trackIOStrips_.push_back(std::move(ioStrip));
    }

    // Create mini send strips per track (each in a viewport for scrolling)
    for (int i = 0; i < numTracks; ++i) {
        TrackId trackId = visibleTrackIds_[i];
        auto strip = std::make_unique<MiniSendStrip>(trackId);
        auto viewport = std::make_unique<juce::Viewport>();
        viewport->setViewedComponent(strip.get(), false);
        viewport->setScrollBarsShown(true, false);
        sendSectionContainer_->addAndMakeVisible(*viewport);
        viewport->setVisible(columnHasRoutingRows(i));
        strip->updateFromTrack();
        trackSendViewports_.push_back(std::move(viewport));
        trackSendStrips_.push_back(std::move(strip));
    }

    movePinnedColumnsIntoBackdrops();
    resized();
    updateTrackShades();
    updateHeaderSelectionVisuals();

    // Populate all clip slots with their current clip data
    updateAllClipSlots();
    namesAtBuild_.take();

    DBG("SessionView::rebuildTracks end visibleTracks="
        << formatTrackIds(visibleTrackIds_) << " gridChildren="
        << gridContent->getNumChildComponents() << " sessionClips=" << formatSessionClips());
}

int SessionView::lastColumnOfGroup(int column) const {
    auto& tm = TrackManager::getInstance();
    const auto groupId = visibleTrackIds_[static_cast<size_t>(column)];
    const auto isInside = [&](int candidate) {
        const auto* track = tm.getTrack(visibleTrackIds_[static_cast<size_t>(candidate)]);
        while (track != nullptr && track->hasParent()) {
            if (track->parentId == groupId)
                return true;
            track = tm.getTrack(track->parentId);
        }
        return false;
    };

    const int count = juce::jmin(firstPinnedIndex_, static_cast<int>(trackColumnWidths_.size()));
    int last = column;
    while (last + 1 < count && isInside(last + 1))
        ++last;
    return last;
}

void SessionView::paintSelectedGroupRims(juce::Graphics& g) {
    juce::Graphics::ScopedSaveState state(g);
    const int left = headerContainer->getX();
    g.reduceClipRegion(left, 0, scrollingAreaWidth_, getHeight());

    auto& selection = SelectionManager::getInstance();
    const int top = headerContainer->getY() - GROUP_STRIP_HEIGHT - 1;
    const int bottom = faderContainer->getBottom() - GRID_PADDING;
    const int count = juce::jmin(firstPinnedIndex_, static_cast<int>(trackColumnWidths_.size()));
    for (int i = 0; i < count; ++i) {
        const auto trackId = visibleTrackIds_[static_cast<size_t>(i)];
        const auto* group = TrackManager::getInstance().getTrack(trackId);
        if (group == nullptr || !group->isGroup() || !selection.isTrackSelected(trackId) ||
            group->colour == juce::Colour(0xFF444444))
            continue;

        const int last = lastColumnOfGroup(i);
        const int startX = left + getTrackX(i) - trackHeaderScrollOffset;
        const int endX = left + getTrackX(last) + trackColumnWidths_[static_cast<size_t>(last)] -
                         trackHeaderScrollOffset;
        g.setColour(
            deriveShadedTrackSwatch(group->colour, shadeOf(trackShades_, trackId)).brighter(0.6f));
        g.drawRect(juce::Rectangle<int>(startX, top, endX - startX, bottom - top).expanded(2, 0),
                   1);
    }
}

void SessionView::paintGroupStrips(juce::Graphics& g) {
    juce::Graphics::ScopedSaveState state(g);
    const int left = headerContainer->getX();
    const int top = headerContainer->getY();
    g.reduceClipRegion(left, 0, scrollingAreaWidth_, top);

    auto& tm = TrackManager::getInstance();
    const int count = juce::jmin(firstPinnedIndex_, static_cast<int>(trackColumnWidths_.size()));
    for (int i = 0; i < count; ++i) {
        const auto* group = tm.getTrack(visibleTrackIds_[static_cast<size_t>(i)]);
        if (group == nullptr || !group->isGroup())
            continue;

        const int last = lastColumnOfGroup(i);
        if (last == i)
            continue;

        const int startX = left + getTrackX(i + 1) - trackHeaderScrollOffset;
        const int endX = left + getTrackX(last) + trackColumnWidths_[static_cast<size_t>(last)] -
                         trackHeaderScrollOffset;
        if (group->colour != juce::Colour(0xFF444444))
            g.setGradientFill(groupWrapperGradient(
                deriveShadedTrackSwatch(group->colour, shadeOf(trackShades_, group->id)),
                {static_cast<float>(startX), 0.0f}, {static_cast<float>(endX), 0.0f}));
        else
            g.setColour(ActiveTheme::getColour(ActiveTheme::BORDER));
        g.fillRect(startX, top - GROUP_STRIP_HEIGHT - 1, endX - startX, GROUP_STRIP_HEIGHT);
    }
}

void SessionView::updateTrackShades() {
    auto order = visibleTrackIds_;
    if (isPinnedColumn(firstPinnedIndex_))
        order.insert(order.begin() + firstPinnedIndex_, INVALID_TRACK_ID);
    trackShades_ = trackShades(order);

    for (size_t i = 0; i < trackHeaders.size() && i < visibleTrackIds_.size(); ++i)
        static_cast<TrackHeaderButton*>(trackHeaders[i].get())
            ->setShade(shadeOf(trackShades_, visibleTrackIds_[i]));
    for (auto& strip : trackMiniStrips_)
        strip->setShade(shadeOf(trackShades_, strip->getTrackId()));

    repaintGroupStrips();
}

void SessionView::repaintGroupStrips() {
    repaint(headerContainer->getX(), 0, headerContainer->getWidth(), headerContainer->getY());
}

void SessionView::paint(juce::Graphics& g) {
    g.fillAll(ActiveTheme::getColour(ActiveTheme::BACKGROUND));
    paintGroupStrips(g);

    if (!masterSendCard_.isEmpty())
        paintControlCard(g, masterSendCard_);

    // The master's foot, level with the channel strips'.
    if (masterStrip_) {
        const auto strip = masterStrip_->getBounds().toFloat();
        g.setColour(ActiveTheme::getColour(ActiveTheme::SESSION_CONTROL_BORDER));
        g.drawRoundedRectangle(strip.withY(strip.getBottom())
                                   .withHeight(static_cast<float>(GRID_PADDING))
                                   .reduced(0.5f, 1.5f),
                               3.0f, 1.0f);
    }
}

void SessionView::paintOverChildren(juce::Graphics& g) {
    paintSelectedGroupRims(g);

    // Plugin drag overlay
    if (showPluginDropOverlay_) {
        if (pluginDropTrackIndex_ >= 0 &&
            pluginDropTrackIndex_ < static_cast<int>(visibleTrackIds_.size())) {
            // Highlight the specific track column
            auto vpBounds = gridViewport->getBounds();
            int trackX =
                vpBounds.getX() + getTrackX(pluginDropTrackIndex_) - trackHeaderScrollOffset;
            int trackW = (pluginDropTrackIndex_ < static_cast<int>(trackColumnWidths_.size()))
                             ? trackColumnWidths_[pluginDropTrackIndex_]
                             : DEFAULT_CLIP_SLOT_WIDTH;
            const auto section = visibleSectionRange(isPinnedColumn(pluginDropTrackIndex_));
            const auto colBounds =
                juce::Rectangle<int>(trackX, 0, trackW, vpBounds.getBottom())
                    .getIntersection({vpBounds.getX() + section.getStart(), 0, section.getLength(),
                                      vpBounds.getBottom()});
            g.setColour(ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY).withAlpha(0.2f));
            g.fillRect(colBounds);
            g.setColour(ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY).withAlpha(0.5f));
            g.drawRect(colBounds, 2);
        } else {
            // Past last track — show "new track" indicator
            auto vpBounds = gridViewport->getBounds();
            int lastTrackEnd =
                vpBounds.getX() + getScrollingTracksWidth() - trackHeaderScrollOffset;
            int indicatorW = DEFAULT_CLIP_SLOT_WIDTH;
            auto indicatorBounds =
                juce::Rectangle<int>(lastTrackEnd, 0, indicatorW, vpBounds.getBottom());
            g.setColour(ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY).withAlpha(0.12f));
            g.fillRect(indicatorBounds);
            g.setColour(ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY).withAlpha(0.35f));
            g.drawRect(indicatorBounds, 2);

            // Draw "+" icon
            auto centre = indicatorBounds.getCentre().toFloat();
            g.setColour(ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY).withAlpha(0.6f));
            g.drawLine(centre.getX() - 8, centre.getY(), centre.getX() + 8, centre.getY(), 2.0f);
            g.drawLine(centre.getX(), centre.getY() - 8, centre.getX(), centre.getY() + 8, 2.0f);
        }
    }

    // File drag "new track" overlay (when dragging audio files past last track)
    if (dragHoverTrackIndex_ == -1 && dragHoverSceneIndex_ >= 0) {
        auto vpBounds = gridViewport->getBounds();
        int lastTrackEnd = vpBounds.getX() + getScrollingTracksWidth() - trackHeaderScrollOffset;
        int indicatorW = DEFAULT_CLIP_SLOT_WIDTH;
        auto indicatorBounds =
            juce::Rectangle<int>(lastTrackEnd, 0, indicatorW, vpBounds.getBottom());
        g.setColour(ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY).withAlpha(0.12f));
        g.fillRect(indicatorBounds);
        g.setColour(ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY).withAlpha(0.35f));
        g.drawRect(indicatorBounds, 2);

        // Draw "+" icon
        auto centre = indicatorBounds.getCentre().toFloat();
        g.setColour(ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY).withAlpha(0.6f));
        g.drawLine(centre.getX() - 8, centre.getY(), centre.getX() + 8, centre.getY(), 2.0f);
        g.drawLine(centre.getX(), centre.getY() - 8, centre.getX(), centre.getY() + 8, 2.0f);
    }

    paintControllerSceneWindowHighlight(g);
}

void SessionView::updateControllerSceneWindowHighlight() {
    auto window = SessionViewState::getInstance().getControllerSceneWindow();
    if (window.revision == controllerSceneWindowRevision_)
        return;

    controllerSceneWindowRevision_ = window.revision;
    controllerSceneOffset_ = window.sceneOffset;
    controllerSceneCount_ = window.sceneCount;
    repaint();
}

void SessionView::paintControllerSceneWindowHighlight(juce::Graphics& g) {
    if (controllerSceneOffset_ < 0 || controllerSceneCount_ <= 0 || gridViewport == nullptr ||
        sceneContainer == nullptr)
        return;

    const int sceneRowHeight = CLIP_SLOT_HEIGHT + CLIP_SLOT_MARGIN;
    const int y = gridViewport->getY() + controllerSceneOffset_ * sceneRowHeight -
                  gridViewport->getViewPositionY();
    const int h = controllerSceneCount_ * sceneRowHeight - CLIP_SLOT_MARGIN;
    if (h <= 0)
        return;

    auto clipArea = gridViewport->getBounds().withRight(sceneContainer->getRight());
    if (y >= clipArea.getBottom() || y + h <= clipArea.getY())
        return;

    auto highlight = juce::Rectangle<int>(gridViewport->getX(), y,
                                          sceneContainer->getRight() - gridViewport->getX(), h)
                         .expanded(3)
                         .getIntersection(clipArea.reduced(1));
    if (highlight.isEmpty())
        return;

    auto accent = ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY);
    g.setColour(accent.withAlpha(0.82f));
    g.drawRoundedRectangle(highlight.toFloat(), 7.0f, 3.0f);
}

void SessionView::resized() {
    auto bounds = getLocalBounds();
    scrollContainer_->setBounds(getLocalBounds());
    scrollContainer_->setAutoHideEnabled(Config::getInstance().getMainViewScrollbarsAutoHide());

    if (toggleRail_) {
        toggleRail_->setBounds(bounds.removeFromLeft(SessionToggleRail::RAIL_WIDTH));
        widthPresets_->setBounds(
            TrackWidthPresetButtons::boundsInRail(toggleRail_->getLocalBounds()));
    }
    bounds.reduce(GRID_PADDING, GRID_PADDING);

    // Takes the scenes column and its gap off the right of a row.
    const auto takeSceneColumn = [](juce::Rectangle<int>& row) {
        return row.removeFromRight(SCENE_BUTTON_WIDTH + TRACK_SEPARATOR_WIDTH)
            .withTrimmedLeft(TRACK_SEPARATOR_WIDTH);
    };

    const int sceneRowHeight = CLIP_SLOT_HEIGHT + CLIP_SLOT_MARGIN;
    const int gridHeight = numScenes_ * sceneRowHeight + ADD_SCENE_BUTTON_HEIGHT;
    const int verticalBarWidth = ZoomScrollBar::DEFAULT_THICKNESS;
    const int mixerStripHeight =
        MIXER_STRIP_HEIGHT + (recordMonitorVisible_ ? RECORD_MONITOR_ROW_HEIGHT : 0);
    const int fixedRowsHeight = TRACK_HEADER_HEIGHT + ROW_GAP + ROW_GAP + STOP_ROW_HEIGHT +
                                ROW_GAP + mixerStripHeight +
                                (ioRowVisible_ ? IO_ROW_HEIGHT + ROW_GAP : 0) +
                                (sendRowVisible_ ? sendSectionHeight_ + 4 + ROW_GAP : 0);
    const bool needsVerticalScrollBar =
        gridHeight > juce::jmax(0, bounds.getHeight() - fixedRowsHeight);
    const int trackAreaWidth =
        juce::jmax(0, bounds.getWidth() - SCENE_BUTTON_WIDTH - TRACK_SEPARATOR_WIDTH);
    const int gridViewWidth =
        juce::jmax(0, trackAreaWidth - (needsVerticalScrollBar ? verticalBarWidth : 0));

    laidOutAuxWidth_ = Config::getInstance().getAuxSectionWidth();
    const bool hasPinned = isPinnedColumn(firstPinnedIndex_);
    const int pinnedColumnsWidth = getPinnedColumnsWidth();
    const int sharedWidth = gridViewWidth - PINNED_SPACER_WIDTH;
    const auto pinnedLimits = pinned_section::sizeLimits(
        pinnedColumnsWidth, sharedWidth, DEFAULT_CLIP_SLOT_WIDTH, DEFAULT_CLIP_SLOT_WIDTH);
    pinnedVisibleWidth_ =
        pinned_section::visibleSize(pinnedLimits, sharedWidth / 4, laidOutAuxWidth_);
    pinnedScrollOffset_ =
        pinned_section::clampScroll(pinnedScrollOffset_, pinnedColumnsWidth, pinnedVisibleWidth_);
    const int pinnedWidth = hasPinned ? pinnedVisibleWidth_ + PINNED_SPACER_WIDTH : 0;
    scrollingAreaWidth_ = juce::jmax(0, gridViewWidth - pinnedWidth);
    const int gridWidth = getScrollingTracksWidth() + pinnedWidth;
    const bool needsHorizontalScrollBar = gridWidth > gridViewWidth;

    // Bottom up: mixer strips, I/O, sends, stop row.
    auto mixerRow = bounds.removeFromBottom(mixerStripHeight);
    if (masterStrip_)
        masterStrip_->setBounds(takeSceneColumn(mixerRow));
    // The strips reach into the bottom gutter, where each draws the foot the bar overlays.
    faderContainer->setBounds(mixerRow.withHeight(mixerRow.getHeight() + GRID_PADDING));

    const auto scrollBarRow = mixerRow.withY(mixerRow.getBottom()).withHeight(GRID_PADDING);
    scrollContainer_->setAxisLayout(MainViewScrollContainer::Axis::Horizontal,
                                    scrollBarRow.withWidth(scrollingAreaWidth_),
                                    needsHorizontalScrollBar);
    const auto pinnedRange = visibleSectionRange(true);
    pinnedScroll_->setBounds(getLocalBounds());
    pinnedScroll_->setAutoHideEnabled(Config::getInstance().getMainViewScrollbarsAutoHide());
    pinnedScroll_->setAxisLayout(MainViewScrollContainer::Axis::Horizontal,
                                 scrollBarRow.withX(scrollBarRow.getX() + pinnedRange.getStart())
                                     .withWidth(pinnedRange.getLength()),
                                 hasPinned && pinnedColumnsWidth > pinnedVisibleWidth_);

    ioContainer_->setVisible(ioRowVisible_);
    if (ioRowVisible_) {
        auto ioRow = bounds.removeFromBottom(IO_ROW_HEIGHT);
        takeSceneColumn(ioRow);
        ioContainer_->setBounds(ioRow);
        bounds.removeFromBottom(ROW_GAP);
    }

    sendSectionContainer_->setVisible(sendRowVisible_);
    sendResizeHandle_->setVisible(sendRowVisible_);
    juce::Rectangle<int> masterSendCard;
    if (sendRowVisible_) {
        auto sendRow = bounds.removeFromBottom(sendSectionHeight_);
        masterSendCard = takeSceneColumn(sendRow);
        sendSectionContainer_->setBounds(sendRow);
        sendResizeHandle_->setBounds(bounds.removeFromBottom(4));
        bounds.removeFromBottom(ROW_GAP);
    }

    if (masterSendCard != masterSendCard_) {
        masterSendCard_ = masterSendCard;
        repaint();
    }

    auto stopRow = bounds.removeFromBottom(STOP_ROW_HEIGHT);
    stopAllButton_->setBounds(takeSceneColumn(stopRow));
    stopRowContainer_->setBounds(stopRow);
    bounds.removeFromBottom(ROW_GAP);

    auto topRow = bounds.removeFromTop(TRACK_HEADER_HEIGHT);
    scenesLabel_->setBounds(takeSceneColumn(topRow));
    headerContainer->setBounds(topRow);
    bounds.removeFromTop(ROW_GAP);

    sceneContainer->setBounds(takeSceneColumn(bounds));
    if (needsVerticalScrollBar) {
        scrollContainer_->setAxisLayout(MainViewScrollContainer::Axis::Vertical,
                                        bounds.removeFromRight(verticalBarWidth), true);
    } else {
        scrollContainer_->setAxisLayout(MainViewScrollContainer::Axis::Vertical, {}, false);
    }

    // Pinned columns sit at the viewport's right edge however few tracks there are,
    // so the content has to reach that far.
    gridViewport->setBounds(bounds);
    gridContent->setSize(juce::jmax(gridWidth, bounds.getWidth()), gridHeight);
    gridContent->setTrackWidths(trackColumnWidths_);
    trackHeaderScrollOffset = gridViewport->getViewPositionX();

    scrollContainer_->syncFromViewport();
    scrollContainer_->toFront(false);
    pinnedScroll_->toFront(false);

    pinnedDivider_->setVisible(hasPinned && pinnedLimits.min < pinnedLimits.max);
    pinnedDivider_->setBounds(headerContainer->getX() + scrollingAreaWidth_,
                              headerContainer->getY(), PINNED_SPACER_WIDTH,
                              mixerRow.getBottom() - headerContainer->getY());
    pinnedDivider_->toFront(false);

    for (int track = 0; track < static_cast<int>(clipSlots.size()); ++track)
        layoutColumnSlots(track);

    layoutTrackColumns();
    layoutSceneColumn();
}

void SessionView::layoutColumnSlots(int track) {
    const int sceneRowHeight = CLIP_SLOT_HEIGHT + CLIP_SLOT_MARGIN;
    const int trackX = getTrackX(track) - (isPinnedColumn(track) ? getPinnedAreaX() : 0);
    const int w = trackColumnWidths_[static_cast<size_t>(track)];
    for (int scene = 0; scene < static_cast<int>(clipSlots[track].size()); ++scene)
        clipSlots[track][scene]->setBounds(trackX, scene * sceneRowHeight, w, CLIP_SLOT_HEIGHT);
    if (track < static_cast<int>(addSceneCells_.size()))
        addSceneCells_[static_cast<size_t>(track)]->setBounds(trackX, numScenes_ * sceneRowHeight,
                                                              w, ADD_SCENE_BUTTON_HEIGHT);
}

bool SessionView::columnHasRoutingRows(int column) const {
    const auto* track =
        TrackManager::getInstance().getTrack(visibleTrackIds_[static_cast<size_t>(column)]);
    if (track == nullptr)
        return false;
    const auto policy = TrackControlsPolicy::forTrack(*track);
    return policy.anyRouting() || policy.sends;
}

std::vector<juce::Range<int>> SessionView::columnCards(int firstIndex, int endIndex,
                                                       int originX) const {
    std::vector<juce::Range<int>> cards;
    for (int i = firstIndex; i < endIndex && i < static_cast<int>(visibleTrackIds_.size()); ++i) {
        if (!columnHasRoutingRows(i))
            continue;
        const int x = getTrackX(i) - originX;
        cards.emplace_back(x, x + trackColumnWidths_[static_cast<size_t>(i)]);
    }
    return cards;
}

void SessionView::layoutPinnedSection() {
    const int numTracks = static_cast<int>(trackHeaders.size());
    const bool hasPinned = firstPinnedIndex_ < numTracks;
    const int scrolledEdge = trackHeaderScrollOffset + scrollingAreaWidth_;

    const auto place = [&](PinnedRow row, const juce::Component& container, int x) {
        auto& backdrop = *pinnedBackdrops_[static_cast<size_t>(row)];
        backdrop.setVisible(hasPinned);
        if (hasPinned)
            backdrop.setBounds(x, 0, juce::jmax(0, container.getWidth() - x),
                               container.getHeight());
        backdrop.setVisibleWidth(pinnedVisibleWidth_);
    };
    place(HeaderRow, *headerContainer, scrollingAreaWidth_);
    place(GridRow, *gridContent, scrolledEdge);
    place(StopRow, *stopRowContainer_, scrollingAreaWidth_);
    place(SendRow, *sendSectionContainer_, scrollingAreaWidth_);
    place(IORow, *ioContainer_, scrollingAreaWidth_);
    place(FaderRow, *faderContainer, scrollingAreaWidth_);

    if (!hasPinned)
        return;

    const auto cards = columnCards(firstPinnedIndex_, numTracks, getPinnedAreaX());
    pinnedBackdrops_[SendRow]->setColumnCards(cards);
    pinnedBackdrops_[IORow]->setColumnCards(cards);

    for (int track = firstPinnedIndex_; track < static_cast<int>(clipSlots.size()); ++track)
        layoutColumnSlots(track);

    if (const double total = getPinnedColumnsWidth(); total > 0.0)
        pinnedScroll_->setVisibleRange(MainViewScrollContainer::Axis::Horizontal,
                                       pinnedScrollOffset_ / total,
                                       (pinnedScrollOffset_ + pinnedVisibleWidth_) / total);
}

void SessionView::setPinnedScrollOffset(int offset) {
    offset = pinned_section::clampScroll(offset, getPinnedColumnsWidth(), pinnedVisibleWidth_);
    if (offset == pinnedScrollOffset_)
        return;
    pinnedScrollOffset_ = offset;
    layoutTrackColumns();
    pinnedScroll_->reveal(MainViewScrollContainer::Axis::Horizontal);
}

bool SessionView::scrollPinnedColumns(const juce::MouseEvent& event,
                                      juce::MouseWheelDetails& wheel) {
    if (getPinnedColumnsWidth() <= pinnedVisibleWidth_ || event.mods.isAltDown() ||
        event.mods.isCtrlDown() || event.mods.isCommandDown())
        return false;

    const bool sideways = std::abs(wheel.deltaX) > std::abs(wheel.deltaY);
    if (!sideways && !event.mods.isShiftDown() && gridViewport->canScrollVertically()) {
        wheel.deltaX = 0.0f;  // Or the tracks would drift under the pointer.
        return false;
    }

    // juce::Viewport's own wheel distance: 14 steps of 16 px.
    const float distance = (sideways ? wheel.deltaX : wheel.deltaY) * 14.0f * 16.0f;
    if (distance != 0.0f)
        setPinnedScrollOffset(pinnedScrollOffset_ -
                              juce::roundToInt(distance < 0.0f ? std::min(distance, -1.0f)
                                                               : std::max(distance, 1.0f)));
    return true;
}

void SessionView::movePinnedColumnsIntoBackdrops() {
    for (auto& backdrop : pinnedBackdrops_)
        backdrop->toFront(false);

    const auto move = [this](PinnedRow row, auto& columns, size_t column) {
        if (column < columns.size())
            pinnedBackdrops_[row]->columns().addChildComponent(*columns[column]);
    };
    for (size_t i = static_cast<size_t>(firstPinnedIndex_); i < visibleTrackIds_.size(); ++i) {
        move(HeaderRow, trackHeaders, i);
        move(HeaderRow, trackResizeHandles_, i);
        move(GridRow, addSceneCells_, i);
        move(StopRow, trackStopButtons_, i);
        move(FaderRow, trackMiniStrips_, i);
        move(IORow, trackIOStrips_, i);
        move(SendRow, trackSendViewports_, i);
        for (auto& slot : clipSlots[i])
            pinnedBackdrops_[GridRow]->columns().addChildComponent(*slot);
    }
}

void SessionView::layoutTrackColumns() {
    const int numTracks = static_cast<int>(trackHeaders.size());
    const int scroll = trackHeaderScrollOffset;
    const int stripHeight = faderContainer->getHeight();

    for (int i = 0; i < numTracks; ++i) {
        const int x = getTrackX(i) - (isPinnedColumn(i) ? getPinnedAreaX() : scroll);
        const int w = trackColumnWidths_[static_cast<size_t>(i)];
        trackHeaders[static_cast<size_t>(i)]->setBounds(x, 0, w, TRACK_HEADER_HEIGHT);
        if (i < static_cast<int>(trackResizeHandles_.size()))
            trackResizeHandles_[static_cast<size_t>(i)]->setBounds(x + w, 0, TRACK_SEPARATOR_WIDTH,
                                                                   TRACK_HEADER_HEIGHT);
        if (i < static_cast<int>(trackStopButtons_.size()))
            trackStopButtons_[static_cast<size_t>(i)]->setBounds(x, 0, w, STOP_ROW_HEIGHT);
        if (i < static_cast<int>(trackMiniStrips_.size()))
            trackMiniStrips_[static_cast<size_t>(i)]->setBounds(x, 0, w, stripHeight);
        if (i < static_cast<int>(trackIOStrips_.size()))
            trackIOStrips_[static_cast<size_t>(i)]->setBounds(x + 1, 1, w - 2, IO_ROW_HEIGHT - 2);
        if (i < static_cast<int>(trackSendViewports_.size())) {
            trackSendViewports_[static_cast<size_t>(i)]->setBounds(x + 1, 1, w - 2,
                                                                   sendSectionHeight_ - 2);
            if (i < static_cast<int>(trackSendStrips_.size()))
                trackSendStrips_[static_cast<size_t>(i)]->setSize(
                    w - 2, trackSendStrips_[static_cast<size_t>(i)]->getHeight());
        }
    }

    // Separators and the folded chord track run the height of the rows, so they
    // are this view's children.
    const auto placeFullHeight = [&](juce::Component& strip, int column) {
        const int top = headerContainer->getY();
        const int bottom = faderContainer->getBottom() - GRID_PADDING;
        const int x = getTrackX(column) - scroll;
        const int w = trackColumnWidths_[static_cast<size_t>(column)];
        strip.setBounds(headerContainer->getX() + x, top, w, bottom - top);
        strip.setVisible(x >= 0 && x + w <= scrollingAreaWidth_);
    };
    for (auto& [column, view] : separatorViews_)
        placeFullHeight(*view, column);
    if (foldedChordStrip_ != nullptr)
        placeFullHeight(*foldedChordStrip_, foldedChordColumn_);

    headerContainer->setTrackLayout(numTracks, trackColumnWidths_, TRACK_SEPARATOR_WIDTH, scroll);
    faderContainer->setTrackLayout(numTracks, trackColumnWidths_, TRACK_SEPARATOR_WIDTH, scroll);
    const auto cards = columnCards(0, firstPinnedIndex_, scroll);
    ioContainer_->setColumnCards(cards);
    sendSectionContainer_->setColumnCards(cards);
    gridViewport->setTrackLayout(numTracks, trackColumnWidths_, TRACK_SEPARATOR_WIDTH);

    layoutPinnedSection();
}

void SessionView::layoutSceneColumn() {
    const int sceneRowHeight = CLIP_SLOT_HEIGHT + CLIP_SLOT_MARGIN;
    for (int i = 0; i < static_cast<int>(sceneButtons.size()); ++i)
        sceneButtons[static_cast<size_t>(i)]->setBounds(
            0, i * sceneRowHeight - sceneButtonScrollOffset, SCENE_BUTTON_WIDTH, CLIP_SLOT_HEIGHT);
    if (sceneColumnAddCell_)
        sceneColumnAddCell_->setBounds(0, numScenes_ * sceneRowHeight - sceneButtonScrollOffset,
                                       SCENE_BUTTON_WIDTH, ADD_SCENE_BUTTON_HEIGHT);
}

void SessionView::viewportScrolled(bool horizontal, double rangeStart) {
    if (horizontal) {
        trackHeaderScrollOffset = gridViewport->getViewPositionX();
        layoutTrackColumns();
        repaint();  // Group strips and selected rims move with the columns.
    } else {
        sceneButtonScrollOffset = static_cast<int>(rangeStart);
        layoutSceneColumn();
        sceneContainer->repaint();
        repaint();
    }
}

void SessionView::setupSceneButtons() {
    sceneButtons.clear();

    const auto& scenes = ProjectManager::getInstance().getCurrentProjectInfo().scenes;

    for (int i = 0; i < numScenes_; ++i) {
        auto btn = std::make_unique<SceneButton>();
        btn->sceneNumber = i + 1;
        btn->isSelected = i == selectedScene_;
        btn->setButtonText(i < static_cast<int>(scenes.size())
                               ? scenes[static_cast<std::size_t>(i)].name
                               : "Scene " + juce::String(i + 1));
        btn->onLaunch = [this, i]() { onSceneLaunched(i); };
        btn->onSelect = [this, i]() { selectScene(i); };
        sceneContainer->addAndMakeVisible(*btn);
        sceneButtons.push_back(std::move(btn));
    }

    syncMixerVisibilityFromConfig();
}

void SessionView::syncScenesFromProject(const ProjectInfo& info) {
    const auto newCount = std::max(1, static_cast<int>(info.scenes.size()));
    if (newCount == numScenes_ && sceneButtons.size() == info.scenes.size()) {
        for (std::size_t index = 0; index < sceneButtons.size(); ++index)
            sceneButtons[index]->setButtonText(info.scenes[index].name);
        return;
    }

    numScenes_ = newCount;
    if (selectedScene_ >= numScenes_)
        selectedScene_ = -1;
    if (gridContent != nullptr)
        gridContent->setNumScenes(numScenes_);
    if (sceneContainer != nullptr)
        setupSceneButtons();
    if (gridContent != nullptr)
        rebuildTracks();
}

void SessionView::applyThemeColours() {
    const auto primary = ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY);

    for (auto& button : sceneButtons)
        button->repaint();

    if (dragGhostLabel_) {
        dragGhostLabel_->setColour(
            juce::Label::backgroundColourId,
            ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY).withAlpha(0.6f));
        dragGhostLabel_->setColour(juce::Label::textColourId, primary);
        dragGhostLabel_->setColour(juce::Label::outlineColourId,
                                   ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY));
    }

    updateHeaderSelectionVisuals();
    updateAllClipSlots();
}

void SessionView::lookAndFeelChanged() {
    applyThemeColours();
    repaint();
}

void SessionView::syncMixerVisibilityFromConfig() {
    auto& cfg = Config::getInstance();
    ioRowVisible_ = cfg.getSessionShowRouting();
    sendRowVisible_ = cfg.getSessionShowSends();
    recordMonitorVisible_ = cfg.getSessionShowMonitor();

    for (auto& strip : trackMiniStrips_)
        strip->setShowRecordMonitor(recordMonitorVisible_);
}

void SessionView::addScene() {
    ProjectManager::getInstance().appendSessionScene();

    // Scroll to show the newly added scene
    int sceneRowHeight = CLIP_SLOT_HEIGHT + CLIP_SLOT_MARGIN;
    int newSceneBottom = numScenes_ * sceneRowHeight + ADD_SCENE_BUTTON_HEIGHT;
    int viewportHeight = gridViewport->getViewHeight();
    if (newSceneBottom > viewportHeight) {
        gridViewport->setViewPosition(gridViewport->getViewPositionX(),
                                      newSceneBottom - viewportHeight);
    }
}

void SessionView::removeScene() {
    if (numScenes_ <= 1)
        return;

    int lastScene = numScenes_ - 1;

    // Check if any clips exist in the last scene
    auto& clipManager = ClipManager::getInstance();
    bool hasClips = false;
    for (const auto& track : TrackManager::getInstance().getTracks()) {
        ClipId clipId = clipManager.getClipInSlot(track.id, lastScene);
        if (clipId != INVALID_CLIP_ID) {
            hasClips = true;
            break;
        }
    }

    if (hasClips) {
        // Show confirmation dialog before deleting a scene with clips
        auto options = juce::MessageBoxOptions()
                           .withIconType(juce::MessageBoxIconType::WarningIcon)
                           .withTitle("Delete Scene")
                           .withMessage("Scene " + juce::String(lastScene + 1) +
                                        " contains clips. Are you sure you want to delete it?")
                           .withButton("Delete", 1)
                           .withButton("Cancel", 0);

        auto safeThis = juce::Component::SafePointer<SessionView>(this);
        juce::AlertWindow::showAsync(options, [safeThis](int result) {
            if (safeThis && result == 1) {
                safeThis->removeSceneAsync(safeThis->numScenes_ - 1);
            }
        });
    } else {
        removeSceneAsync(lastScene);
    }
}

void SessionView::removeSceneAsync(int sceneIndex) {
    // Re-validate: the scene must still be the last one and within bounds
    if (sceneIndex != numScenes_ - 1 || numScenes_ <= 1)
        return;

    // Stop and delete any clips in this scene
    auto& clipManager = ClipManager::getInstance();
    for (const auto& track : TrackManager::getInstance().getTracks()) {
        ClipId clipId = clipManager.getClipInSlot(track.id, sceneIndex);
        if (clipId != INVALID_CLIP_ID) {
            clipManager.stopClip(clipId);
            clipManager.deleteClip(clipId);
        }
    }

    ProjectManager::getInstance().removeLastSessionScene();
}

void SessionView::wireClipSlotCallbacks(ClipSlotButton& slot, int trackIndex, int sceneIndex) {
    if (slot.isClosedSlot) {
        slot.onAddScene = [this]() { addScene(); };
        slot.onRemoveScene = [this]() { removeScene(); };
        return;
    }

    if (slot.isGroupSlot) {
        // Group slots: play button triggers/stops all descendant clips in this scene
        slot.onPlayButtonClick = [this, trackIndex, sceneIndex]() {
            TrackId groupId = visibleTrackIds_[trackIndex];
            triggerGroupScene(groupId, sceneIndex);
        };
        slot.onAddScene = [this]() { addScene(); };
        slot.onRemoveScene = [this]() { removeScene(); };
        return;
    }

    slot.onSingleClick = [this, trackIndex, sceneIndex](const juce::MouseEvent& event) {
        onClipSlotClicked(trackIndex, sceneIndex, event.mods);
    };
    slot.onPlayButtonClick = [this, trackIndex, sceneIndex]() {
        onPlayButtonClicked(trackIndex, sceneIndex);
    };
    slot.onEmptySlotStopClick = [this, trackIndex]() {
        if (trackIndex < 0 || trackIndex >= static_cast<int>(visibleTrackIds_.size()))
            return;
        if (audioEngine_)
            audioEngine_->stopSessionTrack(visibleTrackIds_[trackIndex]);
    };
    slot.onEmptySlotRecordClick = [this, trackIndex, sceneIndex]() {
        if (trackIndex < 0 || trackIndex >= static_cast<int>(visibleTrackIds_.size()))
            return;
        if (!audioEngine_)
            return;

        const TrackId trackId = visibleTrackIds_[trackIndex];
        audioEngine_->armSessionSlotRecording(trackId, sceneIndex);
        updateClipSlotAppearance(trackIndex, sceneIndex);

        if (!audioEngine_->isSessionSlotRecordArmed(trackId, sceneIndex)) {
            if (timelineController_ && timelineController_->getState().playhead.isRecording &&
                !audioEngine_->isRecording())
                timelineController_->dispatch(StartRecordEvent{});
            return;
        }

        if (timelineController_) {
            const auto& state = timelineController_->getState();
            if (state.playhead.isRecording) {
                audioEngine_->beginArmedSessionSlotRecordings();
                if (!audioEngine_->isPlaying()) {
                    audioEngine_->locate(state.playhead.playbackPosition);
                    audioEngine_->play();
                }
            } else {
                toggleRecord(*timelineController_, audioEngine_);
            }
        } else {
            audioEngine_->beginArmedSessionSlotRecordings();
        }

        updateClipSlotAppearance(trackIndex, sceneIndex);
    };
    slot.onDoubleClick = [this, trackIndex, sceneIndex]() {
        openClipEditor(trackIndex, sceneIndex);
    };
    slot.onCreateMidiClip = [this, trackIndex, sceneIndex]() {
        onCreateMidiClipClicked(trackIndex, sceneIndex);
    };
    slot.onDeleteClip = [this, trackIndex, sceneIndex]() {
        TrackId tId = visibleTrackIds_[trackIndex];
        ClipId cId = ClipManager::getInstance().getClipInSlot(tId, sceneIndex);
        if (cId != INVALID_CLIP_ID) {
            auto& selection = SelectionManager::getInstance();
            if (selection.isClipSelected(cId) && selection.getSelectedClipCount() > 1) {
                deleteSelectedSessionClips();
            } else {
                UndoManager::getInstance().executeCommand(std::make_unique<DeleteClipCommand>(cId));
                selection.clearSelection();
            }
        }
    };
    slot.onCopyClip = [this, trackIndex, sceneIndex]() {
        TrackId tId = visibleTrackIds_[trackIndex];
        ClipId cId = ClipManager::getInstance().getClipInSlot(tId, sceneIndex);
        if (cId != INVALID_CLIP_ID) {
            ClipManager::getInstance().copyToClipboard({cId});
        }
    };
    slot.onCutClip = [this, trackIndex, sceneIndex]() {
        TrackId tId = visibleTrackIds_[trackIndex];
        ClipId cId = ClipManager::getInstance().getClipInSlot(tId, sceneIndex);
        if (cId != INVALID_CLIP_ID) {
            ClipManager::getInstance().copyToClipboard({cId});
            UndoManager::getInstance().executeCommand(std::make_unique<DeleteClipCommand>(cId));
        }
    };
    slot.onPasteClip = [this, trackIndex, sceneIndex]() {
        if (!ClipManager::getInstance().hasClipsInClipboard())
            return;
        const TrackId tId = visibleTrackIds_[trackIndex];
        const auto target = resolvePasteTarget(ViewModeController::getInstance().getViewMode(),
                                               PasteTrackMode::PinToResolvedTrack,
                                               PasteInvocation::fromContextTrack(tId));
        if (!target.ok)
            return;
        auto cmd = std::make_unique<PasteClipCommand>(BeatPosition{0.0}, target.trackId,
                                                      ClipView::Session, sceneIndex);
        UndoManager::getInstance().executeCommand(std::move(cmd));
    };
    slot.onDuplicateClip = [this, trackIndex, sceneIndex]() {
        TrackId tId = visibleTrackIds_[trackIndex];
        ClipId cId = ClipManager::getInstance().getClipInSlot(tId, sceneIndex);
        if (cId != INVALID_CLIP_ID) {
            auto& selection = SelectionManager::getInstance();
            if (selection.isClipSelected(cId) && selection.getSelectedClipCount() > 1)
                duplicateSelectedSessionClips();
            else
                duplicateSessionClipToNextEmptyScene(cId);
        }
    };
    slot.onAddScene = [this]() { addScene(); };
    slot.onRemoveScene = [this]() { removeScene(); };
}

ClipId SessionView::duplicateSessionClipToNextEmptyScene(ClipId clipId) {
    auto& clipManager = ClipManager::getInstance();
    const auto* clip = clipManager.getClip(clipId);
    if (!clip || clip->view != ClipView::Session || clip->sceneIndex < 0)
        return INVALID_CLIP_ID;

    int targetScene = clip->sceneIndex + 1;
    while (targetScene < numScenes_ &&
           clipManager.getClipInSlot(clip->trackId, targetScene) != INVALID_CLIP_ID) {
        ++targetScene;
    }
    while (targetScene >= numScenes_)
        addScene();

    auto cmd = DuplicateClipCommand::forSessionSlot(clipId, INVALID_TRACK_ID, targetScene);
    auto* cmdPtr = cmd.get();
    UndoManager::getInstance().executeCommand(std::move(cmd));
    return cmdPtr->getDuplicatedClipId();
}

bool SessionView::duplicateSelectedSessionClips() {
    auto sessionClipIds = selectedSessionClipIds();
    if (sessionClipIds.empty())
        return false;

    auto& clipManager = ClipManager::getInstance();
    const auto sceneThenTrack = [&clipManager](ClipId clipId) {
        const auto* clip = clipManager.getClip(clipId);
        return std::tuple{clip ? clip->sceneIndex : 0, clip ? clip->trackId : INVALID_TRACK_ID};
    };
    std::ranges::sort(sessionClipIds, {}, sceneThenTrack);

    if (sessionClipIds.size() > 1)
        UndoManager::getInstance().beginCompoundOperation("Duplicate Session Clips");

    std::vector<ClipId> duplicatedClipIds;
    for (ClipId clipId : sessionClipIds) {
        ClipId duplicateId = duplicateSessionClipToNextEmptyScene(clipId);
        if (duplicateId != INVALID_CLIP_ID)
            duplicatedClipIds.push_back(duplicateId);
    }

    if (sessionClipIds.size() > 1)
        UndoManager::getInstance().endCompoundOperation();

    if (!duplicatedClipIds.empty()) {
        std::unordered_set<ClipId> newSelection(duplicatedClipIds.begin(), duplicatedClipIds.end());
        SelectionManager::getInstance().selectClips(newSelection);
    }
    return !duplicatedClipIds.empty();
}

bool SessionView::deleteSelectedSessionClips() {
    const auto sessionClipIds = selectedSessionClipIds();
    if (sessionClipIds.empty())
        return false;

    if (sessionClipIds.size() > 1)
        UndoManager::getInstance().beginCompoundOperation("Delete Session Clips");

    for (ClipId clipId : sessionClipIds) {
        auto cmd = std::make_unique<DeleteClipCommand>(clipId);
        UndoManager::getInstance().executeCommand(std::move(cmd));
    }

    if (sessionClipIds.size() > 1)
        UndoManager::getInstance().endCompoundOperation();

    SelectionManager::getInstance().clearSelection();
    return true;
}

void SessionView::onClipSlotClicked(int trackIndex, int sceneIndex, juce::ModifierKeys mods) {
    if (trackIndex < 0 || trackIndex >= static_cast<int>(visibleTrackIds_.size())) {
        return;
    }

    TrackId trackId = visibleTrackIds_[trackIndex];
    ClipId clipId = ClipManager::getInstance().getClipInSlot(trackId, sceneIndex);

    if (clipId != INVALID_CLIP_ID) {
        // Select the clip (update inspector) - no playback change
        if (magda::isToggleSelectClick(mods))
            SelectionManager::getInstance().toggleClipSelection(clipId);
        else if (magda::isRangeSelectClick(mods))
            rangeSelectSlots(trackIndex, sceneIndex, clipId);
        else
            SelectionManager::getInstance().selectClip(clipId);
    } else {
        // Empty slot - select the track
        selectTrack(trackId);
    }
}

void SessionView::rangeSelectSlots(int trackIndex, int sceneIndex, ClipId clickedClipId) {
    auto& sel = SelectionManager::getInstance();
    auto& clipManager = ClipManager::getInstance();

    // Anchor = last single-clicked clip; the range is the rectangle of slots
    // between the anchor's (track, scene) cell and the clicked cell
    const auto* anchorClip = clipManager.getClip(sel.getAnchorClip());
    const int anchorTrackIndex = (anchorClip != nullptr && anchorClip->sceneIndex >= 0)
                                     ? trackIndexOf(anchorClip->trackId)
                                     : -1;

    if (anchorTrackIndex < 0) {
        sel.selectClip(clickedClipId);
        return;
    }

    const int loTrack = std::min(anchorTrackIndex, trackIndex);
    const int hiTrack = std::max(anchorTrackIndex, trackIndex);
    const int loScene = std::min(anchorClip->sceneIndex, sceneIndex);
    const int hiScene = std::max(anchorClip->sceneIndex, sceneIndex);

    std::unordered_set<ClipId> clipsInRange;
    for (int t = loTrack; t <= hiTrack; ++t) {
        for (int s = loScene; s <= hiScene; ++s) {
            ClipId id = clipManager.getClipInSlot(visibleTrackIds_[static_cast<size_t>(t)], s);
            if (id != INVALID_CLIP_ID)
                clipsInRange.insert(id);
        }
    }

    if (!clipsInRange.empty())
        sel.selectClips(clipsInRange);
}

void SessionView::onPlayButtonClicked(int trackIndex, int sceneIndex) {
    if (trackIndex < 0 || trackIndex >= static_cast<int>(visibleTrackIds_.size())) {
        return;
    }

    TrackId trackId = visibleTrackIds_[trackIndex];
    ClipId clipId = ClipManager::getInstance().getClipInSlot(trackId, sceneIndex);

    if (clipId != INVALID_CLIP_ID) {
        // Filled-slot strip is "trigger this clip". Re-clicking a playing
        // clip re-triggers (or, for Toggle-mode clips, the scheduler still
        // honours toggle — that's a per-clip setting, not a UI default).
        // Stopping is the empty-slot affordance now. Selected when it sounds,
        // in clipPlaybackStateChanged, not here.
        pendingEditorClip_ = clipId;
        ClipManager::getInstance().triggerClip(clipId);
    }
}

void SessionView::onSceneLaunched(int sceneIndex) {
    SessionLaunchService::launchScene(visibleTrackIds_, sceneIndex);
}

void SessionView::triggerGroupScene(TrackId groupId, int sceneIndex) {
    // Collect all descendant track IDs recursively
    std::vector<TrackId> descendants;
    std::function<void(TrackId)> collectDescendants = [&](TrackId tid) {
        const auto* t = TrackManager::getInstance().getTrack(tid);
        if (!t)
            return;
        if (t->isGroup()) {
            for (auto childId : t->childIds)
                collectDescendants(childId);
        } else {
            descendants.push_back(tid);
        }
    };
    collectDescendants(groupId);

    // Check if any descendant clip in this scene is playing — if so, stop all; else trigger all
    auto& cm = ClipManager::getInstance();
    const auto isSoundingInThisScene = [&](TrackId tid) {
        const ClipId cid = cm.getClipInSlot(tid, sceneIndex);
        if (cid == INVALID_CLIP_ID || audioEngine_ == nullptr)
            return false;
        const auto state = audioEngine_->getSessionClipPlayState(cid);
        return state == SessionClipPlayState::Playing || state == SessionClipPlayState::Queued;
    };
    const bool anyPlaying = std::ranges::any_of(descendants, isSoundingInThisScene);

    for (auto tid : descendants) {
        ClipId cid = cm.getClipInSlot(tid, sceneIndex);
        if (anyPlaying) {
            // Stop mode: stop all clips in this scene
            if (cid != INVALID_CLIP_ID)
                cm.stopClip(cid);
        } else {
            if (cid != INVALID_CLIP_ID) {
                cm.triggerClip(cid);
            } else if (audioEngine_) {
                // Empty slot: schedule a quantized stop for this track
                audioEngine_->stopSessionTrack(tid);
            }
        }
    }
}

void SessionView::openClipEditor(int trackIndex, int sceneIndex) {
    if (trackIndex < 0 || trackIndex >= static_cast<int>(visibleTrackIds_.size())) {
        return;
    }

    TrackId trackId = visibleTrackIds_[trackIndex];
    ClipId clipId = ClipManager::getInstance().getClipInSlot(trackId, sceneIndex);

    if (clipId == INVALID_CLIP_ID) {
        // Empty slot — create a new MIDI clip
        onCreateMidiClipClicked(trackIndex, sceneIndex);
        return;
    }

    const auto* clip = ClipManager::getInstance().getClip(clipId);
    if (clip) {
        // Select the clip so the bottom panel picks it up
        ClipManager::getInstance().setSelectedClip(clipId);

        auto& panelController = daw::ui::PanelController::getInstance();

        // Expand bottom panel if collapsed
        bool isCollapsed = panelController.getPanelState(daw::ui::PanelLocation::Bottom).collapsed;
        if (isCollapsed) {
            panelController.setCollapsed(daw::ui::PanelLocation::Bottom, false);
        }

        // For audio clips, explicitly switch to waveform editor.
        // For MIDI clips, BottomPanel's clipSelectionChanged handles the
        // PianoRoll vs DrumGrid choice, respecting the user's preference.
        if (clip->isAudio()) {
            panelController.setActiveTabByType(daw::ui::PanelLocation::Bottom,
                                               daw::ui::PanelContentType::WaveformEditor);
        }
    }
}

void SessionView::onCreateMidiClipClicked(int trackIndex, int sceneIndex) {
    if (trackIndex < 0 || trackIndex >= static_cast<int>(visibleTrackIds_.size()))
        return;
    if (sceneIndex < 0 || sceneIndex >= numScenes_)
        return;

    TrackId trackId = visibleTrackIds_[trackIndex];

    // Don't create if slot already has a clip
    if (ClipManager::getInstance().getClipInSlot(trackId, sceneIndex) != INVALID_CLIP_ID)
        return;

    // Create clip through command system for proper undo support
    auto cmd = std::make_unique<CreateClipCommand>(ClipType::MIDI, trackId, BeatPosition{0.0},
                                                   BeatDuration{4.0}, "", ClipView::Session,
                                                   ClipOverlapPolicy::PreserveExisting, sceneIndex);

    // Get raw pointer before moving to UndoManager
    auto* cmdPtr = cmd.get();
    UndoManager::getInstance().executeCommand(std::move(cmd));

    if (cmdPtr->getCreatedClipId() != INVALID_CLIP_ID)
        updateClipSlotAppearance(trackIndex, sceneIndex);
}

void SessionView::selectScene(int sceneIndex) {
    // The scene takes the selection: clips and tracks let go of it first.
    SelectionManager::getInstance().clearSelection();
    selectedScene_ = sceneIndex;
    for (int i = 0; i < static_cast<int>(sceneButtons.size()); ++i) {
        auto* button = static_cast<SceneButton*>(sceneButtons[static_cast<size_t>(i)].get());
        button->isSelected = i == selectedScene_;
        button->repaint();
    }
    updateAllClipSlots();
}

void SessionView::clearSceneSelection() {
    if (selectedScene_ < 0)
        return;
    selectedScene_ = -1;
    for (auto& button : sceneButtons) {
        static_cast<SceneButton*>(button.get())->isSelected = false;
        button->repaint();
    }
    updateAllClipSlots();
}

void SessionView::configChanged() {
    // The Mixer drags the same width.
    if (Config::getInstance().getAuxSectionWidth() != laidOutAuxWidth_)
        resized();
    updateHeaderSelectionVisuals();
    for (auto& strip : trackMiniStrips_) {
        strip->resized();
        strip->repaint();
    }
}

void SessionView::trackSelectionChanged(TrackId trackId) {
    juce::ignoreUnused(trackId);
    updateHeaderSelectionVisuals();
}

void SessionView::selectionTypeChanged(SelectionType newType) {
    if (newType == SelectionType::Track || newType == SelectionType::MultiTrack ||
        newType == SelectionType::Clip || newType == SelectionType::MultiClip)
        clearSceneSelection();
    updateHeaderSelectionVisuals();
}

void SessionView::multiTrackSelectionChanged(const std::unordered_set<TrackId>& /*trackIds*/) {
    updateHeaderSelectionVisuals();
}

// =============================================================================
// Track Header Drag-and-Drop (reorder / drop into group)
// =============================================================================

void SessionView::calculateHeaderDropTarget(int mouseX) {
    headerDropType_ = HeaderDropType::None;
    headerDropIndex_ = -1;
    int numTracks = static_cast<int>(visibleTrackIds_.size());

    // The chord track is first whatever the track list says, and a column stays
    // in the section its type puts it in (#3228).
    if (headerDragIndex_ < 0 || headerDragIndex_ >= numTracks)
        return;
    const auto* dragged = TrackManager::getInstance().getTrack(visibleTrackIds_[headerDragIndex_]);
    if (dragged != nullptr && dragged->type == TrackType::Chord)
        return;
    const bool draggingPinned = isPinnedColumn(headerDragIndex_);
    // Columns scrolled out of the pinned area are no target.
    if (draggingPinned) {
        if (mouseX < getPinnedAreaX())
            return;
        mouseX = juce::jmin(mouseX, getPinnedAreaX() + pinnedVisibleWidth_ - 1);
    }

    for (int i = 0; i < numTracks; ++i) {
        if (i == headerDragIndex_ || isPinnedColumn(i) != draggingPinned)
            continue;
        int x = getTrackX(i);
        int w = trackColumnWidths_[i];
        if (mouseX >= x && mouseX < x + w + TRACK_SEPARATOR_WIDTH) {
            int quarter = w / 4;
            if (mouseX < x + quarter) {
                const auto* target =
                    TrackManager::getInstance().getTrack(visibleTrackIds_[static_cast<size_t>(i)]);
                headerDropType_ = HeaderDropType::BetweenTracks;
                headerDropIndex_ =
                    target != nullptr && target->type == TrackType::Chord ? i + 1 : i;
            } else if (mouseX > x + w - quarter) {
                headerDropType_ = HeaderDropType::BetweenTracks;
                headerDropIndex_ = i + 1;
            } else if (canDropIntoGroup(headerDragIndex_, i)) {
                headerDropType_ = HeaderDropType::OntoGroup;
                headerDropIndex_ = i;
            }
            return;
        }
    }
    const int sectionEnd = headerDragSectionEnd();
    const int sectionRight = draggingPinned || sectionEnd == 0
                                 ? getTrackX(numTracks - 1) + trackColumnWidths_.back()
                                 : getScrollingTracksWidth();
    if (mouseX > sectionRight) {
        headerDropType_ = HeaderDropType::BetweenTracks;
        headerDropIndex_ = sectionEnd;
    }
}

bool SessionView::canDropIntoGroup(int draggedIndex, int targetIndex) const {
    if (draggedIndex < 0 || targetIndex < 0 ||
        draggedIndex >= static_cast<int>(visibleTrackIds_.size()) ||
        targetIndex >= static_cast<int>(visibleTrackIds_.size()))
        return false;
    if (draggedIndex == targetIndex)
        return false;
    auto& tm = TrackManager::getInstance();
    const auto* target = tm.getTrack(visibleTrackIds_[targetIndex]);
    if (!target || !target->isGroup())
        return false;
    const auto* dragged = tm.getTrack(visibleTrackIds_[draggedIndex]);
    if (dragged && !dragged->canJoinGroup())
        return false;
    if (dragged && dragged->isGroup()) {
        auto desc = tm.getAllDescendants(dragged->id);
        if (std::ranges::contains(desc, target->id))
            return false;
    }
    return true;
}

void SessionView::executeHeaderDrop() {
    if (headerDragIndex_ < 0 || headerDropType_ == HeaderDropType::None)
        return;
    auto& tm = TrackManager::getInstance();
    TrackId draggedId = visibleTrackIds_[headerDragIndex_];
    if (headerDropType_ == HeaderDropType::OntoGroup && headerDropIndex_ >= 0) {
        TrackId groupId = visibleTrackIds_[headerDropIndex_];
        tm.addTrackToGroup(draggedId, groupId);
    } else if (headerDropType_ == HeaderDropType::BetweenTracks && headerDropIndex_ >= 0) {
        const int sectionEnd = headerDragSectionEnd();
        const bool atSectionEnd = headerDropIndex_ >= sectionEnd;
        TrackId targetParent = INVALID_TRACK_ID;
        if (!atSectionEnd) {
            const auto* t = tm.getTrack(visibleTrackIds_[headerDropIndex_]);
            if (t)
                targetParent = t->parentId;
        } else if (sectionEnd > 0) {
            const auto* t = tm.getTrack(visibleTrackIds_[sectionEnd - 1]);
            if (t)
                targetParent = t->parentId;
        }
        const auto* dragged = tm.getTrack(draggedId);
        if (dragged && dragged->canJoinGroup() && dragged->parentId != targetParent) {
            tm.removeTrackFromGroup(draggedId);
            if (targetParent != INVALID_TRACK_ID)
                tm.addTrackToGroup(draggedId, targetParent);
        }
        int targetIdx = !atSectionEnd ? tm.getTrackIndex(visibleTrackIds_[headerDropIndex_])
                                      : tm.getNumTracks();
        int currentIdx = tm.getTrackIndex(draggedId);
        if (currentIdx < targetIdx)
            targetIdx--;
        tm.moveTrack(draggedId, targetIdx);
    }
}

void SessionView::resetHeaderDragState() {
    headerIsDragging_ = false;
    headerDragIndex_ = -1;
    headerDropType_ = HeaderDropType::None;
    headerDropIndex_ = -1;
    headerContainer->repaint();
}

void SessionView::paintHeaderDragFeedback(juce::Graphics& g) {
    if (!headerIsDragging_ || headerDragIndex_ < 0)
        return;
    // The drop line reaches 2 px past its column.
    const auto section = visibleSectionRange(isPinnedColumn(headerDragIndex_)).expanded(2);
    juce::Graphics::ScopedSaveState state(g);
    g.reduceClipRegion(section.getStart(), 0, section.getLength(), headerContainer->getHeight());

    // Highlight dragged header
    int dx = getTrackX(headerDragIndex_) - trackHeaderScrollOffset;
    int dw = trackColumnWidths_[headerDragIndex_];
    g.setColour(ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY).withAlpha(0.3f));
    g.fillRect(dx, 0, dw, headerContainer->getHeight());

    if (headerDropType_ == HeaderDropType::BetweenTracks && headerDropIndex_ >= 0) {
        int lineX = 0;
        const int sectionEnd = headerDragSectionEnd();
        if (headerDropIndex_ >= sectionEnd && sectionEnd > 0)
            lineX = getTrackX(sectionEnd - 1) + trackColumnWidths_[sectionEnd - 1] -
                    trackHeaderScrollOffset;
        else
            lineX = getTrackX(headerDropIndex_) - trackHeaderScrollOffset;
        g.setColour(ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY));
        g.fillRect(lineX - 2, 0, 4, headerContainer->getHeight());
    } else if (headerDropType_ == HeaderDropType::OntoGroup && headerDropIndex_ >= 0) {
        int gx = getTrackX(headerDropIndex_) - trackHeaderScrollOffset;
        int gw = trackColumnWidths_[headerDropIndex_];
        g.setColour(ActiveTheme::getColour(ActiveTheme::ACCENT_ATTENTION));
        g.drawRect(gx, 0, gw, headerContainer->getHeight(), 3);
        g.setColour(ActiveTheme::getColour(ActiveTheme::ACCENT_ATTENTION).withAlpha(0.15f));
        g.fillRect(gx, 0, gw, headerContainer->getHeight());
    }
}

void SessionView::selectTrack(TrackId trackId) {
    SelectionManager::getInstance().selectTrack(trackId);
}

void SessionView::updateHeaderSelectionVisuals() {
    // Reflect the full SelectionManager state — including multi-selection —
    // so every selected header lights up, not just the primary one.
    auto& sel = SelectionManager::getInstance();
    const bool fullBar = Config::getInstance().getTrackColourStyle() == "full";

    for (size_t i = 0; i < visibleTrackIds_.size() && i < trackHeaders.size(); ++i) {
        auto* header = static_cast<TrackHeaderButton*>(trackHeaders[i].get());
        if (const auto* track = TrackManager::getInstance().getTrack(visibleTrackIds_[i]))
            header->setTrackColour(track->colour);
        header->setFullBar(fullBar);
        header->setSelected(sel.isTrackSelected(visibleTrackIds_[i]));
    }

    repaint();
}

void SessionView::showMixerContextMenu() {
    juce::PopupMenu menu;
    menu.addItem(1, "Show I/O", true, ioRowVisible_);
    menu.addItem(2, "Show Sends", true, sendRowVisible_);
    menu.addItem(3, "Show Record/Monitor", true, recordMonitorVisible_);

    auto safeThis = juce::Component::SafePointer<SessionView>(this);
    menu.showMenuAsync(juce::PopupMenu::Options(), [safeThis](int result) {
        if (!safeThis)
            return;
        auto& cfg = Config::getInstance();
        if (result == 1) {
            cfg.setSessionShowRouting(!cfg.getSessionShowRouting());
        } else if (result == 2) {
            cfg.setSessionShowSends(!cfg.getSessionShowSends());
        } else if (result == 3) {
            cfg.setSessionShowMonitor(!cfg.getSessionShowMonitor());
        } else {
            return;
        }
        cfg.save();
        safeThis->syncMixerVisibilityFromConfig();
        if (safeThis->toggleRail_)
            safeThis->toggleRail_->refreshFromConfig();
        safeThis->resized();
    });
}

// ============================================================================
// ClipManagerListener
// ============================================================================

void SessionView::clipsChanged() {
    DBG("SessionView::clipsChanged visibleTracks=" << formatTrackIds(visibleTrackIds_)
                                                   << " sessionClips=" << formatSessionClips());

    // Clear any stale drag overlay state — structural changes (add/remove clip)
    // can interrupt drag operations without proper exit callbacks.
    showPluginDropOverlay_ = false;
    pluginDropTrackIndex_ = -1;
    clearDragHighlight();

    updateAllClipSlots();
}

void SessionView::clipPropertyChanged(ClipId clipId) {
    // Find clip and update its slot
    const auto* clip = ClipManager::getInstance().getClip(clipId);
    if (!clip || clip->sceneIndex < 0)
        return;

    const int trackIndex = trackIndexOf(clip->trackId);

    if (trackIndex >= 0) {
        updateClipSlotAppearance(trackIndex, clip->sceneIndex);
    }

    // Also update parent group slot
    const auto* track = TrackManager::getInstance().getTrack(clip->trackId);
    if (track && track->hasParent()) {
        if (const int parentIndex = trackIndexOf(track->parentId); parentIndex >= 0)
            updateClipSlotAppearance(parentIndex, clip->sceneIndex);
    }

    updateSceneButtonIcon(clip->sceneIndex);
}

void SessionView::clipSelectionChanged(ClipId /*clipId*/) {
    // Refresh all slots to update selection highlight
    updateAllClipSlots();
}

void SessionView::multiClipSelectionChanged(const std::unordered_set<ClipId>& /*clipIds*/) {
    // Refresh all slots to update multi-selection highlight
    updateAllClipSlots();
}

void SessionView::clipPlaybackStateChanged(ClipId clipId) {
    // Update slot appearance when playback state changes
    const auto* clip = ClipManager::getInstance().getClip(clipId);
    if (!clip || clip->sceneIndex < 0) {
        DBG("SessionView::clipPlaybackStateChanged: clip " << clipId << " not found or no scene");
        return;
    }

    auto playState = audioEngine_ ? audioEngine_->getSessionClipPlayState(clipId)
                                  : SessionClipPlayState::Stopped;

    if (clipId == pendingEditorClip_ && playState != SessionClipPlayState::Queued) {
        pendingEditorClip_ = INVALID_CLIP_ID;
        if (playState == SessionClipPlayState::Playing)
            SelectionManager::getInstance().selectClip(clipId);
    }
    DBG("SessionView::clipPlaybackStateChanged: clip "
        << clipId << " playState=" << (int)playState
        << " sessionPlayheadBeats=" << clip->sessionPlayheadBeats);

    const int trackIndex = trackIndexOf(clip->trackId);

    if (trackIndex >= 0) {
        updateClipSlotAppearance(trackIndex, clip->sceneIndex);
    }

    // Also update parent group slot if this track has a parent
    const auto* track = TrackManager::getInstance().getTrack(clip->trackId);
    if (track && track->hasParent()) {
        if (const int parentIndex = trackIndexOf(track->parentId); parentIndex >= 0)
            updateClipSlotAppearance(parentIndex, clip->sceneIndex);
    }

    updateSceneButtonIcon(clip->sceneIndex);
}

void SessionView::updateClipSlotAppearance(int trackIndex, int sceneIndex) {
    if (trackIndex < 0 || trackIndex >= static_cast<int>(clipSlots.size()))
        return;
    if (trackIndex >= static_cast<int>(visibleTrackIds_.size()))
        return;
    if (sceneIndex < 0 || sceneIndex >= static_cast<int>(clipSlots[trackIndex].size()))
        return;

    auto* slot = static_cast<ClipSlotButton*>(clipSlots[trackIndex][sceneIndex].get());
    if (!slot)
        return;

    TrackId trackId = visibleTrackIds_[trackIndex];

    // Always set slot identity for drag-and-drop
    slot->trackId = trackId;
    slot->sceneIndex = sceneIndex;
    slot->transportIsPlaying = audioEngine_ != nullptr && audioEngine_->isPlaying();
    slot->rowSelected = sceneIndex == selectedScene_;
    slot->isDropTarget = false;

    if (slot->isClosedSlot) {
        slot->repaint();
        return;
    }

    slot->stopIsQueued =
        audioEngine_ != nullptr && audioEngine_->isSessionTrackStopPending(trackId);

    // Mirror record-arm state so empty slots can render the record glyph.
    if (const auto* trackInfo = TrackManager::getInstance().getTrack(trackId))
        slot->trackIsRecordArmed = trackInfo->recordArmed;
    else
        slot->trackIsRecordArmed = false;

    // Group slot: check if any descendant has a clip in this scene
    if (slot->isGroupSlot) {
        bool anyClips = false;
        bool anyPlaying = false;

        std::function<void(TrackId)> checkDescendants = [&](TrackId tid) {
            const auto* t = TrackManager::getInstance().getTrack(tid);
            if (!t)
                return;
            if (t->isGroup()) {
                for (auto childId : t->childIds)
                    checkDescendants(childId);
            } else {
                ClipId cid = ClipManager::getInstance().getClipInSlot(tid, sceneIndex);
                if (cid != INVALID_CLIP_ID) {
                    anyClips = true;
                    if (audioEngine_) {
                        auto state = audioEngine_->getSessionClipPlayState(cid);
                        if (state == SessionClipPlayState::Playing ||
                            state == SessionClipPlayState::Queued)
                            anyPlaying = true;
                    }
                }
            }
        };
        checkDescendants(trackId);

        slot->hasChildClips = anyClips;
        slot->childClipIsPlaying = anyPlaying;
        slot->clipHasLaunchIntent = false;
        slot->hasClip = false;
        slot->slotRecordArmed = false;
        slot->slotIsRecording = false;
        slot->setButtonText("");
        slot->setColour(juce::TextButton::buttonColourId,
                        ActiveTheme::getColour(ActiveTheme::SURFACE));
        slot->repaint();
        return;
    }

    ClipId clipId = ClipManager::getInstance().getClipInSlot(trackId, sceneIndex);

    if (clipId != INVALID_CLIP_ID) {
        const auto* clip = ClipManager::getInstance().getClip(clipId);
        if (clip) {
            DBG("SessionView::slotOccupied trackIndex="
                << trackIndex << " trackId=" << trackId << " scene=" << sceneIndex << " clipId="
                << clipId << " clipTrackId=" << clip->trackId << " clipScene=" << clip->sceneIndex
                << " visibleTracks=" << formatTrackIds(visibleTrackIds_));

            // Query play state from the scheduler (single source of truth)
            auto playState = audioEngine_ ? audioEngine_->getSessionClipPlayState(clipId)
                                          : SessionClipPlayState::Stopped;

            // Update slot state for custom painting
            slot->hasClip = true;
            slot->clipId = clipId;
            slot->clipIsPlaying = (playState == SessionClipPlayState::Playing);
            slot->clipIsQueued = (playState == SessionClipPlayState::Queued);
            if (const auto* track = TrackManager::getInstance().getTrack(trackId))
                slot->clipHasLaunchIntent = track->activeSessionClipId == clipId;
            else
                slot->clipHasLaunchIntent = false;
            slot->slotRecordArmed = false;
            slot->slotIsRecording = false;
            slot->isSelected = SelectionManager::getInstance().isClipSelected(clipId);
            // The cycle the launcher wraps the playhead at (#1259), not the placement.
            {
                double sessionBPM =
                    timelineController_ ? timelineController_->getState().tempo.bpm : 120.0;
                slot->cycleBeats = clip->sessionCycleBeats(sessionBPM);
            }
            {
                auto posIt = clipPlayheadBeats_.find(clipId);
                slot->sessionPlayheadBeats =
                    (slot->clipIsPlaying && posIt != clipPlayheadBeats_.end()) ? posIt->second
                                                                               : -1.0;
            }

            slot->setButtonText(clip->name);
            slot->clipColour = clip->colour;
        }
    } else {
        // Empty slot
        if (slot->hasClip || slot->clipId != INVALID_CLIP_ID) {
            DBG("SessionView::slotCleared trackIndex="
                << trackIndex << " trackId=" << trackId << " scene=" << sceneIndex << " oldClipId="
                << slot->clipId << " visibleTracks=" << formatTrackIds(visibleTrackIds_));
        }

        slot->hasClip = false;
        slot->clipId = INVALID_CLIP_ID;
        slot->clipIsPlaying = false;
        slot->clipIsQueued = false;
        slot->clipHasLaunchIntent = false;
        slot->slotRecordArmed =
            audioEngine_ != nullptr && audioEngine_->isSessionSlotRecordArmed(trackId, sceneIndex);
        slot->slotIsRecording =
            audioEngine_ != nullptr && audioEngine_->isSessionSlotRecording(trackId, sceneIndex);
        slot->isSelected = false;
        slot->cycleBeats = 0.0;
        slot->sessionPlayheadBeats = -1.0;
        slot->setButtonText("");
        slot->setColour(juce::TextButton::buttonColourId,
                        ActiveTheme::getColour(ActiveTheme::SURFACE));
        slot->setColour(juce::TextButton::textColourOffId,
                        ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY));
    }

    slot->repaint();
}

void SessionView::updateAllClipSlots() {
    int numTracks = static_cast<int>(visibleTrackIds_.size());
    for (int trackIndex = 0; trackIndex < numTracks; ++trackIndex) {
        int numSlots = static_cast<int>(clipSlots[trackIndex].size());
        for (int sceneIndex = 0; sceneIndex < numSlots; ++sceneIndex) {
            updateClipSlotAppearance(trackIndex, sceneIndex);
        }
    }
    updateAllSceneButtonIcons();
}

void SessionView::updateSceneButtonIcon(int sceneIndex) {
    if (sceneIndex < 0 || sceneIndex >= static_cast<int>(sceneButtons.size()))
        return;

    bool anyClips = false;
    bool anyPlaying = false;
    auto& cm = ClipManager::getInstance();
    for (TrackId tid : visibleTrackIds_) {
        ClipId cid = cm.getClipInSlot(tid, sceneIndex);
        if (cid == INVALID_CLIP_ID)
            continue;
        anyClips = true;
        if (audioEngine_) {
            auto state = audioEngine_->getSessionClipPlayState(cid);
            if (state == SessionClipPlayState::Playing || state == SessionClipPlayState::Queued) {
                anyPlaying = true;
                break;
            }
        }
    }

    if (auto* sb = dynamic_cast<SceneButton*>(sceneButtons[sceneIndex].get())) {
        if (sb->hasAnyClip != anyClips || sb->hasAnyPlaying != anyPlaying) {
            sb->hasAnyClip = anyClips;
            sb->hasAnyPlaying = anyPlaying;
            sb->repaint();
        }
    }
}

void SessionView::updateAllSceneButtonIcons() {
    for (int i = 0; i < static_cast<int>(sceneButtons.size()); ++i)
        updateSceneButtonIcon(i);
}

// ============================================================================
// Session Playhead
// ============================================================================

void SessionView::setSessionPlayheadPositions(const std::unordered_map<ClipId, double>& positions) {
    clipPlayheadBeats_ = positions;

    // Update playhead positions and reset slots that stopped playing
    for (auto& trackSlots : clipSlots) {
        for (auto& slotBtn : trackSlots) {
            auto* slot = dynamic_cast<ClipSlotButton*>(slotBtn.get());
            if (!slot || !slot->hasClip)
                continue;

            double prev = slot->sessionPlayheadBeats;
            if (slot->clipIsPlaying) {
                auto it = positions.find(slot->clipId);
                slot->sessionPlayheadBeats = (it != positions.end()) ? it->second : -1.0;
            } else {
                slot->sessionPlayheadBeats = -1.0;
            }

            if (slot->sessionPlayheadBeats != prev)
                slot->repaint();
        }
    }
}

// ============================================================================
// Audio Engine & Metering
// ============================================================================

void SessionView::setAudioEngine(AudioEngine* engine) {
    // Unregister from old engine
    if (audioEngine_) {
        if (auto* hardware = audioEngine_->getAudioIO())
            hardware->removeListener(this);
    }
    audioEngine_ = engine;
    if (audioEngine_) {
        if (auto* hardware = audioEngine_->getAudioIO())
            hardware->addListener(this);
        startTimerHz(30);  // 30Hz meter refresh
    } else {
        stopTimer();
    }
}

void SessionView::visibilityChanged() {
    if (isVisible() && namesAtBuild_.isStale())
        rebuildTracks();
}

void SessionView::hardwareChannelsChanged() {
    tracksChanged();
}

void SessionView::midiDeviceListChanged() {
    auto safeThis = juce::Component::SafePointer<SessionView>(this);
    juce::MessageManager::callAsync([safeThis]() {
        if (auto* self = safeThis.getComponent())
            self->tracksChanged();
    });
}

void SessionView::timerCallback() {
    updateControllerSceneWindowHighlight();

    if (!audioEngine_)
        return;

    updateHeaderMidiActivity();

    auto& meters = audioEngine_->meters();
    for (auto& strip : trackMiniStrips_) {
        MeterData data;
        if (drainPeak(meters.session, strip->getTrackId(), data))
            strip->setMeterLevels(data);
    }
    if (MasterLevels master; masterStrip_ && meters.master.read(masterCursor_, master))
        masterStrip_->setMeterLevels(master.levels);

    // Update blink state for queued clips — blink on the beat
    {
        bool newBlinkOn = false;
        bool transportPlaying = false;
        if (audioEngine_->isPlaying()) {
            transportPlaying = true;
            // The audio thread's transport keeps the blink on the beat being played.
            const double atPos = audioEngine_->getAudioThreadTransportSeconds();
            const double pos = (atPos >= 0.0) ? atPos : audioEngine_->getCurrentPosition();
            const auto* tempoMap = audioEngine_->tempoMap();
            const double posBeats = tempoMap != nullptr ? tempoMap->timeToBeat(pos) : 0.0;
            const double beatPhase = posBeats - std::floor(posBeats);
            newBlinkOn = (beatPhase < 0.5);
        }

        bool anyTrackStopPending = false;
        for (size_t trackIdx = 0; trackIdx < clipSlots.size(); ++trackIdx) {
            // Re-poll stop-pending state per track. The scheduler doesn't
            // notify when the orphan sweep retires the handle, so empty
            // slots need to drop the blink on their own. Same per-tick cost
            // as clipIsQueued repaint.
            const bool stopPending =
                trackIdx < visibleTrackIds_.size() &&
                audioEngine_->isSessionTrackStopPending(visibleTrackIds_[trackIdx]);
            if (stopPending)
                anyTrackStopPending = true;
            bool trackLive = false;
            for (auto& slotBtn : clipSlots[trackIdx]) {
                auto* slot = dynamic_cast<ClipSlotButton*>(slotBtn.get());
                if (!slot)
                    continue;
                trackLive = trackLive || slot->clipIsPlaying || slot->clipIsQueued ||
                            slot->childClipIsPlaying;
                const bool blinks = slot->clipIsQueued || slot->slotRecordArmed;
                if (slot->transportIsPlaying != transportPlaying ||
                    slot->stopIsQueued != stopPending || (blinks && slot->blinkOn != newBlinkOn)) {
                    slot->transportIsPlaying = transportPlaying;
                    slot->stopIsQueued = stopPending;
                    slot->blinkOn = newBlinkOn;
                    slot->repaint();
                }
            }

            if (trackIdx < trackStopButtons_.size()) {
                auto& stopButton = *trackStopButtons_[trackIdx];
                if (stopButton.live != trackLive || stopButton.stopIsQueued != stopPending ||
                    (stopPending && stopButton.blinkOn != newBlinkOn)) {
                    stopButton.live = trackLive;
                    stopButton.stopIsQueued = stopPending;
                    stopButton.blinkOn = newBlinkOn;
                    stopButton.repaint();
                }
            }
        }

        // Scene buttons (master column): the stop-mode button (empty row)
        // blinks while any track has a quantized stop pending — clicking it
        // queues stops across the whole row, so the same affordance the user
        // just hit should mirror the wait.
        for (auto& sceneBtn : sceneButtons) {
            auto* sb = dynamic_cast<SceneButton*>(sceneBtn.get());
            if (!sb || sb->hasAnyClip)
                continue;
            if (sb->stopIsQueued != anyTrackStopPending) {
                sb->stopIsQueued = anyTrackStopPending;
                sb->blinkOn = newBlinkOn;
                sb->repaint();
            } else if (anyTrackStopPending) {
                sb->blinkOn = newBlinkOn;
                sb->repaint();
            }
        }

        // STOP ALL reaches tracks the grid may not show, so it asks every track (#3126).
        if (stopAllButton_ != nullptr) {
            const bool anyStopPending = std::ranges::any_of(
                TrackManager::getInstance().getTracks(), [this](const TrackInfo& track) {
                    return audioEngine_->isSessionTrackStopPending(track.id);
                });
            if (stopAllButton_->stopIsQueued != anyStopPending ||
                (anyStopPending && stopAllButton_->blinkOn != newBlinkOn)) {
                stopAllButton_->stopIsQueued = anyStopPending;
                stopAllButton_->blinkOn = newBlinkOn;
                stopAllButton_->repaint();
            }
        }
    }
}

void SessionView::updateHeaderMidiActivity() {
    constexpr int kHoldFrames = 4;  // ~130ms at 30fps, as in the arrangement headers
    constexpr float kDecay = 0.7f;
    auto& meters = audioEngine_->meters();
    const bool playing = audioEngine_->isPlaying();
    for (size_t i = 0; i < trackHeaders.size() && i < visibleTrackIds_.size(); ++i) {
        const auto trackId = visibleTrackIds_[i];
        auto& activity = headerMidiActivity_[trackId];
        const auto counter = meters.midiActivity.getActivityCounter(trackId);
        if (counter != activity.lastCounter) {
            activity.lastCounter = counter;
            const auto* track = TrackManager::getInstance().getTrack(trackId);
            if (track != nullptr && daw::ui::showsLiveMidiActivity(*track, playing)) {
                activity.level = 1.0f;
                activity.holdFrames = kHoldFrames;
            }
        }
        if (activity.holdFrames > 0)
            --activity.holdFrames;
        else
            activity.level *= kDecay;
        static_cast<TrackHeaderButton*>(trackHeaders[i].get())->setMidiActivity(activity.level);
    }
}

// ============================================================================
// File Drag & Drop
// ============================================================================

int SessionView::trackIndexOf(TrackId trackId) const {
    const auto it = std::ranges::find(visibleTrackIds_, trackId);
    return it == visibleTrackIds_.end()
               ? -1
               : static_cast<int>(std::ranges::distance(visibleTrackIds_.begin(), it));
}

bool SessionView::isInterestedInFileDrag(const juce::StringArray& files) {
    return std::ranges::any_of(files, isAudioFile);
}

void SessionView::fileDragEnter(const juce::StringArray& files, int x, int y) {
    updateDragHighlight(x, y);

    // Show ghost preview if hovering over valid slot or new-track area
    if (dragHoverSceneIndex_ >= 0) {
        updateDragGhost(files, dragHoverTrackIndex_, dragHoverSceneIndex_);
    }
}

void SessionView::fileDragMove(const juce::StringArray& files, int x, int y) {
    int oldTrackIndex = dragHoverTrackIndex_;
    int oldSceneIndex = dragHoverSceneIndex_;

    updateDragHighlight(x, y);

    // Update ghost if slot changed
    if (dragHoverTrackIndex_ != oldTrackIndex || dragHoverSceneIndex_ != oldSceneIndex) {
        if (dragHoverSceneIndex_ >= 0) {
            updateDragGhost(files, dragHoverTrackIndex_, dragHoverSceneIndex_);
        } else {
            clearDragGhost();
        }
    }
}

void SessionView::fileDragExit(const juce::StringArray& /*files*/) {
    clearDragHighlight();
    clearDragGhost();
}

void SessionView::filesDropped(const juce::StringArray& files, int x, int y) {
    clearDragHighlight();
    clearDragGhost();

    auto gridLocalPoint = gridViewport->getLocalPoint(this, juce::Point<int>(x, y));
    gridLocalPoint +=
        juce::Point<int>(gridViewport->getViewPositionX(), gridViewport->getViewPositionY());

    int sceneRowHeight = CLIP_SLOT_HEIGHT + CLIP_SLOT_MARGIN;
    int trackIndex = getTrackIndexAtX(gridLocalPoint.getX());
    int sceneIndex = gridLocalPoint.getY() / sceneRowHeight;

    if (sceneIndex < 0 || sceneIndex >= numScenes_)
        return;

    juce::StringArray audioFiles;
    for (const auto& f : files) {
        if (isAudioFile(f))
            audioFiles.add(f);
    }
    if (audioFiles.isEmpty())
        return;

    TrackId hoveredTrackId = INVALID_TRACK_ID;
    if (trackIndex >= 0 && trackIndex < static_cast<int>(visibleTrackIds_.size()))
        hoveredTrackId = visibleTrackIds_[trackIndex];

    if (const auto* hoveredTrack = TrackManager::getInstance().getTrack(hoveredTrackId);
        hoveredTrack != nullptr && !hoveredTrack->acceptsUserClip(ClipType::Audio)) {
        juce::AlertWindow::showMessageBoxAsync(juce::AlertWindow::WarningIcon, "Drop Failed",
                                               "Audio clips cannot be placed on this track.");
        return;
    }

    // Drop target decides: empty area → one new track per sample, existing
    // track → stack clips down the scene slots of that track.
    const bool expand = (hoveredTrackId == INVALID_TRACK_ID);

    auto& clipManager = ClipManager::getInstance();

    juce::AudioFormatManager formatManager;
    formatManager.registerBasicFormats();

    double bpm = 120.0;
    if (timelineController_)
        bpm = timelineController_->getState().tempo.bpm;

    auto createClipOnTrack = [&](TrackId trackId, int sceneSlot, const juce::String& filePath) {
        juce::File audioFile(filePath);
        double fileDuration = 4.0;
        {
            std::unique_ptr<juce::AudioFormatReader> reader(
                formatManager.createReaderFor(audioFile));
            if (reader)
                fileDuration = static_cast<double>(reader->lengthInSamples) / reader->sampleRate;
        }

        ClipId newClipId = clipManager.createAudioClipBeats(trackId, 0.0, fileDuration * bpm / 60.0,
                                                            filePath, ClipView::Session);
        if (newClipId != INVALID_CLIP_ID) {
            UndoManager::getInstance().executeCommand(std::make_unique<SetClipNameCommand>(
                newClipId, audioFile.getFileNameWithoutExtension()));
            // Creation already loops a session clip over the whole source;
            // enabling loop again would freeze the span into a chosen range.
            clipManager.setClipSceneIndex(newClipId, sceneSlot);
        }
    };

    auto nextEmptySlot = [&](TrackId trackId, int startSlot) {
        while (startSlot < numScenes_ &&
               clipManager.getClipInSlot(trackId, startSlot) != INVALID_CLIP_ID) {
            ++startSlot;
        }
        return startSlot;
    };

    if (expand) {
        // Empty-area drop: one new track per sample, inserted in order.
        TrackId insertAfter = INVALID_TRACK_ID;

        for (const auto& filePath : audioFiles) {
            juce::String trackName = juce::File(filePath).getFileNameWithoutExtension();
            auto cmd =
                std::make_unique<CreateTrackCommand>(TrackType::Media, trackName, insertAfter);
            auto* cmdPtr = cmd.get();
            UndoManager::getInstance().executeCommand(std::move(cmd));
            TrackId trackId = cmdPtr->getCreatedTrackId();
            if (trackId == INVALID_TRACK_ID)
                break;

            int slot = nextEmptySlot(trackId, sceneIndex);
            if (slot < numScenes_)
                createClipOnTrack(trackId, slot, filePath);

            insertAfter = trackId;
        }
    } else {
        // Append mode: stack all clips down the scenes of the hovered track.
        int slot = sceneIndex;
        for (const auto& filePath : audioFiles) {
            slot = nextEmptySlot(hoveredTrackId, slot);
            if (slot >= numScenes_)
                break;

            createClipOnTrack(hoveredTrackId, slot, filePath);
            ++slot;
        }
    }
}

void SessionView::updateDragHighlight(int x, int y) {
    // Convert to grid coordinates
    auto gridLocalPoint = gridViewport->getLocalPoint(this, juce::Point<int>(x, y));
    gridLocalPoint +=
        juce::Point<int>(gridViewport->getViewPositionX(), gridViewport->getViewPositionY());

    int sceneRowHeight = CLIP_SLOT_HEIGHT + CLIP_SLOT_MARGIN;

    int trackIndex = getTrackIndexAtX(gridLocalPoint.getX());
    int sceneIndex = gridLocalPoint.getY() / sceneRowHeight;

    // Validate scene index
    if (sceneIndex < 0 || sceneIndex >= numScenes_) {
        sceneIndex = -1;
    }

    // trackIndex == -1 is valid: means "past last track" (create new track zone)
    // Only clamp to -1 if truly out of bounds on the left
    if (trackIndex >= static_cast<int>(visibleTrackIds_.size())) {
        trackIndex = -1;
    }

    // Update highlight if slot changed
    if (trackIndex != dragHoverTrackIndex_ || sceneIndex != dragHoverSceneIndex_) {
        // Clear old highlight on previous slot
        if (dragHoverTrackIndex_ >= 0 && dragHoverSceneIndex_ >= 0) {
            updateClipSlotAppearance(dragHoverTrackIndex_, dragHoverSceneIndex_);
        }

        // Set new highlight
        dragHoverTrackIndex_ = trackIndex;
        dragHoverSceneIndex_ = sceneIndex;

        if (dragHoverTrackIndex_ >= 0 && dragHoverSceneIndex_ >= 0 &&
            dragHoverTrackIndex_ < static_cast<int>(clipSlots.size()) &&
            dragHoverSceneIndex_ < static_cast<int>(clipSlots[dragHoverTrackIndex_].size())) {
            auto* slot = static_cast<ClipSlotButton*>(
                clipSlots[dragHoverTrackIndex_][dragHoverSceneIndex_].get());
            if (slot != nullptr && !slot->isGroupSlot && !slot->isClosedSlot) {
                slot->isDropTarget = true;
                slot->repaint();
            }
        }

        // Repaint to update the "new track" overlay when hovering past last track
        if (dragHoverTrackIndex_ == -1)
            repaint();
    }
}

void SessionView::clearDragHighlight() {
    if (dragHoverTrackIndex_ >= 0 && dragHoverSceneIndex_ >= 0) {
        updateClipSlotAppearance(dragHoverTrackIndex_, dragHoverSceneIndex_);
    }
    dragHoverTrackIndex_ = -1;
    dragHoverSceneIndex_ = -1;

    // Always repaint — the "new track" overlay may have been painted in a
    // previous frame even if the current drag state doesn't show it (the mouse
    // can move from past-last-track to on-a-track between paint frames).
    repaint();
    if (gridViewport)
        gridViewport->repaint();
}

void SessionView::updateDragGhost(const juce::StringArray& files, int trackIndex, int sceneIndex) {
    if (files.isEmpty() || sceneIndex < 0) {
        clearDragGhost();
        return;
    }

    if (trackIndex >= 0 && trackIndex < static_cast<int>(visibleTrackIds_.size())) {
        const auto* track = TrackManager::getInstance().getTrack(visibleTrackIds_[trackIndex]);
        if (track != nullptr && !track->acceptsUserClip(ClipType::Audio)) {
            clearDragGhost();
            return;
        }
    }

    // Get first audio file from the list
    juce::String firstAudioFile;
    for (const auto& file : files) {
        if (isAudioFile(file)) {
            firstAudioFile = file;
            break;
        }
    }

    if (firstAudioFile.isEmpty()) {
        clearDragGhost();
        return;
    }

    // Extract filename without extension
    juce::File audioFile(firstAudioFile);
    juce::String filename = audioFile.getFileNameWithoutExtension();

    // Add count indicator if multiple files
    int audioFileCount = 0;
    for (const auto& file : files) {
        if (isAudioFile(file))
            audioFileCount++;
    }

    if (audioFileCount > 1) {
        filename += juce::String(" (+") + juce::String(audioFileCount - 1) + ")";
    }

    // Position ghost at the target slot (in grid coordinates)
    int sceneRowHeight = CLIP_SLOT_HEIGHT + CLIP_SLOT_MARGIN;

    int ghostX = 0, ghostW = 0;
    if (trackIndex >= 0) {
        ghostX = getTrackX(trackIndex);
        ghostW = (trackIndex < static_cast<int>(trackColumnWidths_.size()))
                     ? trackColumnWidths_[trackIndex]
                     : DEFAULT_CLIP_SLOT_WIDTH;
    } else {
        // Past last track — position ghost in "new track" column
        ghostX = getScrollingTracksWidth();
        ghostW = DEFAULT_CLIP_SLOT_WIDTH;
    }
    int ghostY = sceneIndex * sceneRowHeight;

    // Update ghost label
    dragGhostLabel_->setText(filename, juce::dontSendNotification);
    dragGhostLabel_->setBounds(ghostX, ghostY, ghostW, CLIP_SLOT_HEIGHT);
    dragGhostLabel_->setVisible(true);
    dragGhostLabel_->toFront(false);
}

void SessionView::clearDragGhost() {
    if (dragGhostLabel_) {
        dragGhostLabel_->setVisible(false);
    }
}

// ============================================================================
// DragAndDropTarget implementation (internal JUCE drags: plugins, clip slots)
// ============================================================================

// See SessionView.hpp for why this bridge exists.
bool SessionView::acceptsInternalFilesDrag(const SourceDetails& details) {
    return magda::dnd::acceptsFilesDrag(*this, details);
}

bool SessionView::handleInternalFilesDragEnter(const SourceDetails& details) {
    return magda::dnd::forwardFilesDragEnter(*this, details);
}

bool SessionView::handleInternalFilesDragMove(const SourceDetails& details) {
    return magda::dnd::forwardFilesDragMove(*this, details);
}

bool SessionView::handleInternalFilesDragExit(const SourceDetails& details) {
    return magda::dnd::forwardFilesDragExit(*this, details);
}

bool SessionView::handleInternalFilesDrop(const SourceDetails& details) {
    return magda::dnd::forwardFilesDrop(*this, details);
}

bool SessionView::isInterestedInDragSource(const SourceDetails& details) {
    if (auto* obj = details.description.getDynamicObject()) {
        auto type = obj->getProperty("type").toString();
        if (type == "plugin" || type == "sessionClip")
            return true;
    }
    return acceptsInternalFilesDrag(details);
}

void SessionView::itemDragEnter(const SourceDetails& details) {
    if (handleInternalFilesDragEnter(details))
        return;

    auto* obj = details.description.getDynamicObject();
    if (!obj)
        return;

    auto type = obj->getProperty("type").toString();
    if (type == "plugin") {
        showPluginDropOverlay_ = true;
        // Determine which track column is being hovered
        auto gridLocalPoint = gridViewport->getLocalPoint(this, details.localPosition);
        int hitX = gridLocalPoint.getX() + gridViewport->getViewPositionX();
        pluginDropTrackIndex_ = getTrackIndexAtX(hitX);
        repaint();
    } else if (type == "sessionClip") {
        // Highlight target slot
        updateDragHighlight(details.localPosition.getX(), details.localPosition.getY());
    }
}

void SessionView::itemDragMove(const SourceDetails& details) {
    if (handleInternalFilesDragMove(details))
        return;

    auto* obj = details.description.getDynamicObject();
    if (!obj)
        return;

    auto type = obj->getProperty("type").toString();
    if (type == "plugin") {
        auto gridLocalPoint = gridViewport->getLocalPoint(this, details.localPosition);
        int hitX = gridLocalPoint.getX() + gridViewport->getViewPositionX();
        int oldIndex = pluginDropTrackIndex_;
        pluginDropTrackIndex_ = getTrackIndexAtX(hitX);
        if (pluginDropTrackIndex_ != oldIndex)
            repaint();
    } else if (type == "sessionClip") {
        updateDragHighlight(details.localPosition.getX(), details.localPosition.getY());
    }
}

void SessionView::itemDragExit(const SourceDetails& details) {
    if (handleInternalFilesDragExit(details))
        return;

    showPluginDropOverlay_ = false;
    pluginDropTrackIndex_ = -1;
    clearDragHighlight();
    repaint();
}

void SessionView::itemDropped(const SourceDetails& details) {
    if (handleInternalFilesDrop(details))
        return;

    showPluginDropOverlay_ = false;
    pluginDropTrackIndex_ = -1;
    clearDragHighlight();
    repaint();

    auto* obj = details.description.getDynamicObject();
    if (!obj)
        return;

    auto type = obj->getProperty("type").toString();

    if (type == "plugin") {
        auto device = TrackManager::deviceInfoFromPluginObject(*obj);

        // Determine target track from drop position
        auto gridLocalPoint = gridViewport->getLocalPoint(this, details.localPosition);
        int hitX = gridLocalPoint.getX() + gridViewport->getViewPositionX();
        int trackIndex = getTrackIndexAtX(hitX);

        if (trackIndex >= 0 && trackIndex < static_cast<int>(visibleTrackIds_.size())) {
            // Drop on existing track — add plugin to chain
            TrackId trackId = visibleTrackIds_[trackIndex];
            if (!daw::ui::warnIfDeviceRefused(ChainNodePath::trackLevel(trackId), device))
                TrackManager::getInstance().addDeviceToTrack(trackId, device);
        } else {
            // Drop past last track — create new track with plugin
            TrackType trackType = TrackType::Media;
            juce::String pluginName = obj->getProperty("name").toString();
            auto cmd =
                std::make_unique<CreateTrackWithDeviceCommand>(pluginName, trackType, device);
            UndoManager::getInstance().executeCommand(std::move(cmd));
        }
    } else if (type == "sessionClip") {
        // Clip slot drag — handle in Phase 3
        ClipId clipId = static_cast<ClipId>(static_cast<int>(obj->getProperty("clipId")));
        TrackId sourceTrackId = static_cast<TrackId>(static_cast<int>(obj->getProperty("trackId")));
        int sourceSceneIndex = static_cast<int>(obj->getProperty("sceneIndex"));

        // Calculate target from drop coordinates
        auto gridLocalPoint = gridViewport->getLocalPoint(this, details.localPosition);
        gridLocalPoint +=
            juce::Point<int>(gridViewport->getViewPositionX(), gridViewport->getViewPositionY());

        int sceneRowHeight = CLIP_SLOT_HEIGHT + CLIP_SLOT_MARGIN;
        int targetTrackIndex = getTrackIndexAtX(gridLocalPoint.getX());
        int targetSceneIndex = gridLocalPoint.getY() / sceneRowHeight;

        // Validate
        if (targetTrackIndex < 0 || targetTrackIndex >= static_cast<int>(visibleTrackIds_.size()))
            return;
        if (targetSceneIndex < 0 || targetSceneIndex >= numScenes_)
            return;

        TrackId targetTrackId = visibleTrackIds_[targetTrackIndex];

        // Skip if dropping on same slot
        if (targetTrackId == sourceTrackId && targetSceneIndex == sourceSceneIndex)
            return;

        // Check if target slot is occupied
        auto& clipManager = ClipManager::getInstance();
        if (clipManager.getClipInSlot(targetTrackId, targetSceneIndex) != INVALID_CLIP_ID)
            return;  // Target occupied, reject

        bool isAltHeld = juce::ModifierKeys::getCurrentModifiers().isAltDown();
        if (isAltHeld) {
            // Alt+drag = duplicate clip to target slot
            auto cmd =
                DuplicateClipCommand::forSessionSlot(clipId, targetTrackId, targetSceneIndex);
            UndoManager::getInstance().executeCommand(std::move(cmd));
        } else {
            // Regular drag = move clip to target slot
            auto cmd =
                std::make_unique<MoveSessionClipCommand>(clipId, targetTrackId, targetSceneIndex);
            UndoManager::getInstance().executeCommand(std::move(cmd));
        }
    }
}

}  // namespace magda
