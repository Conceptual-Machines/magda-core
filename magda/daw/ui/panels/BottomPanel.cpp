// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "BottomPanel.hpp"

#include "../components/common/DraggableValueLabel.hpp"
#include "../components/common/EditToolbar.hpp"
#include "../components/common/GridDivisionMenu.hpp"
#include "../components/common/ResizeSeam.hpp"
#include "../components/common/SvgButton.hpp"
#include "../components/pianoroll/MidiEditTool.hpp"
#include "../components/pianoroll/MidiEditorKey.hpp"
#include "../state/TimelineController.hpp"
#include "../state/TimelineEvents.hpp"
#include "../themes/ActiveTheme.hpp"
#include "../themes/FontManager.hpp"
#include "../themes/SmallButtonLookAndFeel.hpp"
#include "AudioEngine.hpp"
#include "BinaryData.h"
#include "TransportTextWidths.hpp"
#include "audio/AraTracks.hpp"
#include "audio/plugins/MidiChordEnginePlugin.hpp"
#include "content/AudioClipPropertiesContent.hpp"
#include "content/AutomationClipEditorContent.hpp"
#include "content/ChordClipContent.hpp"
#include "content/ChordPanelContent.hpp"
#include "content/DrumGridClipContent.hpp"
#include "content/MidiEditorContent.hpp"
#include "content/PianoRollContent.hpp"
#include "content/PostFxPanelContent.hpp"
#include "content/TrackChainContent.hpp"
#include "content/WaveformEditorContent.hpp"
#include "core/ChainWalk.hpp"
#include "core/ClipPropertyCommands.hpp"
#include "core/MidiNoteCommands.hpp"
#include "core/PluginPreferences.hpp"
#include "core/SelectionManager.hpp"
#include "core/TrackCommands.hpp"
#include "core/UndoManager.hpp"
#include "music/NotationSettings.hpp"
#include "state/PanelController.hpp"
#include "ui/components/common/ClipTimeBendView.hpp"
#include "ui/components/common/ToggleChips.hpp"

namespace magda {

namespace {

// MouseListener wrapper that fires a callback on right-click only. Used to
// extend SvgButton-based tab buttons with a context menu — their onClick is
// left-click only.
class RightClickForwarder : public juce::MouseListener {
  public:
    std::function<void(juce::Point<int>)> onRightClick;
    void mouseDown(const juce::MouseEvent& e) override {
        if (e.mods.isPopupMenu() && onRightClick)
            onRightClick(e.getScreenPosition());
    }
};

// True if the track's model-level primary instrument has its preferred clip
// editor set to Drum Grid.
bool trackPrefersDrumGrid(TrackId trackId) {
    const auto* instrument = TrackManager::getInstance().getPrimaryInstrument(trackId);
    if (instrument == nullptr)
        return false;
    return magda::PluginPreferences::getInstance().prefersDrumGrid(
        magda::PluginPreferences::identifierForDevice(*instrument));
}
/** @brief The Chord Engine rendering on @p trackId, or null. */
std::shared_ptr<daw::audio::MagdaDevice> chordEngineOn(TrackId trackId) {
    auto& trackManager = TrackManager::getInstance();
    auto* audioEngine = trackManager.getAudioEngine();
    const auto* track = trackManager.getTrack(trackId);
    if (audioEngine == nullptr || track == nullptr)
        return {};

    std::shared_ptr<daw::audio::MagdaDevice> found;
    chain_walk::forEachDevice(track->chain.fxChainElements, ChainNodePath::trackLevel(trackId),
                              chain_walk::Pads::Skip,
                              [&](const DeviceInfo& device, const ChainNodePath& path) {
                                  if (!device.pluginId.equalsIgnoreCase("midichordengine"))
                                      return true;
                                  found = audioEngine->renderedDevice(path);
                                  return found == nullptr;
                              });
    return found;
}

using edit_toolbar::styleButton;
constexpr int kV1ToolbarHeight = edit_toolbar::kHeight;
constexpr int kV1Button = edit_toolbar::kButton;
// Loop and power glyphs are dense, so they sit smaller in their chips than outline icons.
constexpr float kChipIconPadding = 8.5f;

}  // namespace

// Resize handle between waveform editor and properties panel
class BottomPanel::PropsResizeHandle : public juce::Component {
  public:
    PropsResizeHandle() {
        setMouseCursor(juce::MouseCursor::LeftRightResizeCursor);
        setRepaintsOnMouseActivity(true);
    }

    void paint(juce::Graphics& g) override {
        daw::ui::paintResizeSeam(g, *this, true);
    }

    void mouseDown(const juce::MouseEvent& event) override {
        startDragX_ = event.x;
    }

    void mouseDrag(const juce::MouseEvent& event) override {
        if (onResize)
            onResize(event.x - startDragX_);
    }

    void mouseDoubleClick(const juce::MouseEvent&) override {
        if (onDoubleClick)
            onDoubleClick();
    }

    std::function<void(int)> onResize;
    std::function<void()> onDoubleClick;

  private:
    int startDragX_ = 0;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PropsResizeHandle)
};

// Centralised header bar — always at the top of BottomPanel when content wants it.
// Content types populate it via populateHeader(). Double-click fires resize callback.
class BottomPanel::HeaderBar : public juce::Component {
  public:
    HeaderBar() = default;
    static constexpr int HEIGHT = 28;
    std::function<void()> onDoubleClick;

    // v1 toolbar decoration, set by the layout: recessed groups and vertical dividers.
    bool v1 = false;
    edit_toolbar::Decor decor;

    void paint(juce::Graphics& g) override {
        g.setColour(v1 ? ActiveTheme::getColour(ActiveTheme::MIDI_TOOLBAR)
                       : ActiveTheme::getPanelBackgroundColour());
        g.fillAll();
        if (v1)
            decor.paint(g, getHeight());
        // Bottom border
        g.setColour(ActiveTheme::getBorderColour());
        g.fillRect(0, getHeight() - 1, getWidth(), 1);
    }

    void mouseDoubleClick(const juce::MouseEvent&) override {
        if (onDoubleClick)
            onDoubleClick();
    }

  private:
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(HeaderBar)
};

// The song key as a chip: a square swatch, the root and the quality; violet while lit.
class BottomPanel::KeyChip : public juce::Component, public juce::SettableTooltipClient {
  public:
    std::function<void()> onClick;

    void paint(juce::Graphics& g) override {
        const auto key = MidiEditorKeyState::songKey();
        const bool lit = key.valid() && MidiEditorKeyState::getInstance().isLit();
        const auto violet = ActiveTheme::getColour(ActiveTheme::MIDI_KEY_ON);
        auto bounds = getLocalBounds().toFloat().reduced(0.5f);

        g.setColour(lit ? violet.withAlpha(0.2f)
                        : ActiveTheme::getColour(ActiveTheme::MIDI_TOOL_ACTIVE)
                              .withAlpha(isMouseOver() ? 1.0f : 0.0f));
        g.fillRoundedRectangle(bounds, 6.0f);
        g.setColour(lit ? violet : ActiveTheme::getColour(ActiveTheme::MIDI_TOOL_ACTIVE_BORDER));
        g.drawRoundedRectangle(bounds, 6.0f, 1.0f);

        auto content = getLocalBounds().reduced(9, 0);
        auto swatch = content.removeFromLeft(8).withSizeKeepingCentre(8, 8).toFloat();
        g.setColour(lit ? violet.brighter(0.6f) : ActiveTheme::getColour(ActiveTheme::TEXT_DIM));
        g.fillRoundedRectangle(swatch, 1.5f);
        content.removeFromLeft(6);

        auto& fonts = FontManager::getInstance();
        if (!key.valid()) {
            g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_DIM));
            g.setFont(fonts.getUIFont(12.0f));
            g.drawText("No key", content, juce::Justification::centredLeft);
            return;
        }
        const auto root = music::NotationSettings::getInstance().formatRoot(
            daw::ui::transport::kKeyRootNames[static_cast<size_t>(key.root)]);
        const auto rootFont = fonts.getUIFontBold(13.0f);
        g.setFont(rootFont);
        g.setColour(lit ? ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY)
                        : ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
        const int rootWidth = juce::GlyphArrangement::getStringWidthInt(rootFont, root);
        g.drawText(root, content.removeFromLeft(rootWidth + 4), juce::Justification::centredLeft);
        g.setFont(fonts.getUIFont(12.0f));
        g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
        g.drawText(key.quality == 1 ? "min" : "maj", content, juce::Justification::centredLeft);
    }

    void mouseEnter(const juce::MouseEvent&) override {
        repaint();
    }
    void mouseExit(const juce::MouseEvent&) override {
        repaint();
    }
    void mouseUp(const juce::MouseEvent& e) override {
        if (onClick && getLocalBounds().contains(e.getPosition()))
            onClick();
    }
};

// The edited clip's name in mono beside a swatch of its colour, in a recessed well.
class BottomPanel::ClipNameChip : public juce::Component {
  public:
    explicit ClipNameChip(BottomPanel& owner) : owner_(owner) {
        setInterceptsMouseClicks(false, false);
    }

    int getPreferredWidth() const {
        const auto* clip = editedClip();
        const int textWidth =
            clip ? juce::GlyphArrangement::getStringWidthInt(font(), clip->name) : 0;
        return kPadding * 2 + kSwatch + kSwatchGap + textWidth;
    }

    void paint(juce::Graphics& g) override {
        const auto* clip = editedClip();
        if (clip == nullptr)
            return;
        edit_toolbar::paintWell(g, getLocalBounds());

        auto content = getLocalBounds().reduced(kPadding, 0);
        auto swatch = content.removeFromLeft(kSwatch).withSizeKeepingCentre(kSwatch, kSwatch);
        g.setColour(clip->colour);
        g.fillRoundedRectangle(swatch.toFloat(), 1.5f);
        content.removeFromLeft(kSwatchGap);

        g.setFont(font());
        g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY));
        g.drawText(clip->name, content, juce::Justification::centredLeft, true);
    }

  private:
    static constexpr int kPadding = 12;
    static constexpr int kSwatch = 8;
    static constexpr int kSwatchGap = 8;

    static juce::Font font() {
        return FontManager::getInstance().getMonoFont(12.0f);
    }

    const ClipInfo* editedClip() const {
        const auto id = owner_.getActiveEditingClipId();
        return id != INVALID_CLIP_ID ? ClipManager::getInstance().getClip(id) : nullptr;
    }

    BottomPanel& owner_;
};

daw::ui::PanelContentType BottomPanel::getActiveContentType() const {
    if (auto* content = getActiveContent())
        return content->getContentType();
    return daw::ui::PanelContentType::Empty;
}

BottomPanel::BottomPanel() : TabbedPanel(daw::ui::PanelLocation::Bottom) {
    setName("Bottom Panel");

    // Create centralised header bar
    headerBar_ = std::make_unique<HeaderBar>();
    headerBar_->onDoubleClick = [this]() {
        if (onHeaderDoubleClick)
            onHeaderDoubleClick();
    };
    addChildComponent(headerBar_.get());

    // Create editor tab icon buttons (hidden by default)
    pianoRollTab_ = std::make_unique<SvgButton>("PianoRollTab", BinaryData::mepianoroll_svg,
                                                BinaryData::mepianoroll_svgSize);
    pianoRollTab_->setTooltip("Piano Roll");
    styleButton(*pianoRollTab_);
    pianoRollTab_->onClick = [this]() {
        if (!updatingTabs_)
            onEditorTabChanged(0);
    };
    headerBar_->addChildComponent(pianoRollTab_.get());

    drumGridTab_ = std::make_unique<SvgButton>("DrumGridTab", BinaryData::medrumgrid_svg,
                                               BinaryData::medrumgrid_svgSize);
    drumGridTab_->setTooltip("Drum Grid");
    styleButton(*drumGridTab_);
    drumGridTab_->onClick = [this]() {
        if (!updatingTabs_)
            onEditorTabChanged(1);
    };
    {
        auto forwarder = std::make_unique<RightClickForwarder>();
        forwarder->onRightClick = [this](juce::Point<int> screenPos) {
            showDrumGridTabContextMenu(screenPos);
        };
        drumGridTab_->addMouseListener(forwarder.get(), false);
        drumGridTabRightClick_ = std::move(forwarder);
    }
    headerBar_->addChildComponent(drumGridTab_.get());

    // Multi-track overlay selector (ghost notes, #1281) — applies to piano
    // roll and drum grid; opens the sticky multi-select track menu.
    overlayTracksButton_ = std::make_unique<SvgButton>(
        "OverlayTracks", BinaryData::melayerclips_svg, BinaryData::melayerclips_svgSize);
    overlayTracksButton_->setTooltip("Layer clips from other tracks (ghost notes)");
    styleButton(*overlayTracksButton_);
    overlayTracksButton_->onClick = [this]() {
        if (auto* editor = dynamic_cast<daw::ui::MidiEditorContent*>(getActiveContent())) {
            editor->showOverlayTracksMenu(overlayTracksButton_.get(),
                                          [this]() { updateOverlayTracksButtonState(); });
        }
    };
    headerBar_->addChildComponent(overlayTracksButton_.get());

    // Fullscreen toggle (issue #1282) — applies to piano roll and drum grid.
    fullscreenToggle_ = std::make_unique<SvgButton>("EditorFullscreen", BinaryData::memaximise_svg,
                                                    BinaryData::memaximise_svgSize);
    fullscreenToggle_->setTooltip("Maximise the editor");
    styleButton(*fullscreenToggle_);
    fullscreenToggle_->onClick = [this]() {
        if (onFullscreenToggleRequested)
            onFullscreenToggleRequested();
    };
    headerBar_->addChildComponent(fullscreenToggle_.get());

    // The panel's own, so it shows with the header hidden or the panel collapsed.
    hideButton_ = std::make_unique<SvgButton>("HideBottomPanel", BinaryData::bottom_close_svg,
                                              BinaryData::bottom_close_svgSize);
    hideButton_->setOriginalColor(juce::Colour(0xFFB3B3B3));
    hideButton_->setNormalColor(ActiveTheme::DEVICE_ICON);
    hideButton_->setHoverColor(ActiveTheme::DEVICE_ICON_HOVER);
    hideButton_->onClick = [this] { setCollapsed(!isCollapsed()); };
    addAndMakeVisible(*hideButton_);

    toolButtons_ = std::make_unique<EditToolButtons>(
        EditToolState::midiEditor(), std::array<const char*, 5>{
                                         "Pointer",
                                         "Pencil: draw notes",
                                         "Slice: cut a note where you click",
                                         "Glue: join a note to the next one of its pitch",
                                         "Erase: click or sweep over notes",
                                     });
    headerBar_->addChildComponent(toolButtons_.get());

    envelopeToolButtons_ = std::make_unique<EditToolButtons>(
        EditToolState::audioEditor(),
        std::vector<std::pair<EditTool, const char*>>{
            {EditTool::Line, "Line: drag a straight ramp"},
            {EditTool::Pencil, "Pen: draw the envelope freehand"},
            {EditTool::Flat, "Flat: click a grid cell to hold it at one level"}});
    headerBar_->addChildComponent(envelopeToolButtons_.get());

    sampleToolButtons_ = std::make_unique<EditToolButtons>(
        EditToolState::sampleEditor(),
        std::vector<std::pair<EditTool, const char*>>{
            {EditTool::Pointer, "Pointer: move and remove warp markers and labels"},
            {EditTool::Label, "Label: click to place a label, drag to label a region"},
            {EditTool::Marker, "Marker: click to place a warp marker (needs WARP)"}});
    headerBar_->addChildComponent(sampleToolButtons_.get());

    keyChip_ = std::make_unique<KeyChip>();
    keyChip_->setTooltip("Song key: scale highlight and fold-to-key while lit");
    keyChip_->onClick = [this]() { showKeyChipMenu(); };
    headerBar_->addChildComponent(keyChip_.get());

    clipNameChip_ = std::make_unique<ClipNameChip>(*this);
    headerBar_->addChildComponent(clipNameChip_.get());
    MidiEditorKeyState::getInstance().addChangeListener(this);
    ProjectManager::getInstance().addListener(this);

    // Create audio clip properties side panel (hidden by default)
    audioPropsPanel_ = std::make_unique<daw::ui::AudioClipPropertiesContent>();
    addChildComponent(audioPropsPanel_.get());

    // Resize handle between waveform and properties panel
    propsResizer_ = std::make_unique<PropsResizeHandle>();
    propsResizer_->onResize = [this](int delta) {
        int newWidth = propsPanelWidth_ - delta;
        if (newWidth >= PROPS_COLLAPSE_THRESHOLD)
            propsPanelWidth_ = juce::jlimit(PROPS_MIN_WIDTH, PROPS_MAX_WIDTH, newWidth);
        setPropsPanelCollapsed(newWidth < PROPS_COLLAPSE_THRESHOLD);
    };
    propsResizer_->onDoubleClick = [this]() { setPropsPanelCollapsed(!propsPanelCollapsed_); };
    addChildComponent(propsResizer_.get());

    // Chord panel created lazily in ensureChordPanelCreated() —
    // creating it here during construction triggers AppKit notification
    // crashes because JUCE geometry observers fire before the window is ready.

    // Create header controls
    setupHeaderControls();

    // All header members the overrides below depend on now exist, so this is
    // the earliest safe point to activate content — updateContentBasedOnSelection()
    // relies on getActiveContent() already being valid (#2391).
    completeConstruction();

    // Register as listener for selection changes
    ClipManager::getInstance().addListener(this);
    TrackManager::getInstance().addListener(this);
    SelectionManager::getInstance().addListener(this);
    PluginPreferences::getInstance().addListener(this);

    // Register as TimelineStateListener for grid sync
    // Note: TimelineController may not exist yet at construction time.
    // Registration is retried lazily in updateContentBasedOnSelection().
    if (auto* controller = TimelineController::getCurrent()) {
        timelineListenerGuard_.reset(controller);
    }

    // Sync initial grid state from timeline
    syncGridStateFromTimeline();

    // Set initial content based on current selection
    updateContentBasedOnSelection();
}

BottomPanel::~BottomPanel() {
    // Clear LookAndFeel references before destruction
    if (timeModeButton_)
        timeModeButton_->setLookAndFeel(nullptr);
    if (autoGridButton_)
        autoGridButton_->setLookAndFeel(nullptr);
    if (snapButton_)
        snapButton_->setLookAndFeel(nullptr);

    ClipManager::getInstance().removeListener(this);
    TrackManager::getInstance().removeListener(this);
    SelectionManager::getInstance().removeListener(this);
    SelectionManager::getInstance().setClipInEditor(INVALID_CLIP_ID);
    PluginPreferences::getInstance().removeListener(this);
    ProjectManager::getInstance().removeListener(this);
    MidiEditorKeyState::getInstance().removeChangeListener(this);
    // TimelineController listener removed automatically by timelineListenerGuard_

    // Explicitly destroy before base class teardown to avoid repaint during partial destruction
    headerBar_.reset();
    pianoRollTab_.reset();
    drumGridTab_.reset();
    overlayTracksButton_.reset();
    fullscreenToggle_.reset();
    hideButton_.reset();
    toolButtons_.reset();
    envelopeToolButtons_.reset();
    sampleToolButtons_.reset();
    keyChip_.reset();
    propsResizer_.reset();
    audioPropsPanel_.reset();
    timeBendResizer_.reset();
    timeBendPanel_.reset();
    chordResizer_.reset();
    chordPanel_.reset();
    postFxResizer_.reset();
    postFxPanel_.reset();
}

void BottomPanel::setupHeaderControls() {
    auto& smallLF = daw::ui::SmallButtonLookAndFeel::getInstance();

    // ABS/REL toggle
    timeModeButton_ = std::make_unique<juce::TextButton>("ABS");
    timeModeButton_->setTooltip("Toggle between Absolute and Relative time display");
    timeModeButton_->setClickingTogglesState(true);
    timeModeButton_->setToggleState(relativeTimeMode_, juce::dontSendNotification);
    timeModeButton_->setConnectedEdges(
        juce::Button::ConnectedOnLeft | juce::Button::ConnectedOnRight |
        juce::Button::ConnectedOnTop | juce::Button::ConnectedOnBottom);
    timeModeButton_->setWantsKeyboardFocus(false);
    timeModeButton_->setLookAndFeel(&smallLF);
    timeModeButton_->onClick = [this]() {
        relativeTimeMode_ = timeModeButton_->getToggleState();
        timeModeButton_->setButtonText(relativeTimeMode_ ? "REL" : "ABS");
        DBG("BottomPanel::timeModeButtonClick requestedRelative="
            << static_cast<int>(relativeTimeMode_)
            << " activeContent=" << static_cast<int>(getActiveContentType()));
        applyTimeModeToContent();
    };
    headerBar_->addChildComponent(timeModeButton_.get());

    // Grid numerator
    gridNumeratorLabel_ =
        std::make_unique<DraggableValueLabel>(DraggableValueLabel::Format::Integer);
    gridNumeratorLabel_->setRange(1.0, 128.0, 1.0);
    gridNumeratorLabel_->setValue(static_cast<double>(gridNumerator_), juce::dontSendNotification);
    gridNumeratorLabel_->setShowFillIndicator(false);
    gridNumeratorLabel_->setFontSize(12.0f);
    gridNumeratorLabel_->setDoubleClickResetsValue(true);
    gridNumeratorLabel_->setDrawBorder(false);
    gridNumeratorLabel_->setEnabled(!isAutoGrid_);
    gridNumeratorLabel_->setAlpha(isAutoGrid_ ? 0.6f : 1.0f);
    gridNumeratorLabel_->onValueChange = [this]() {
        gridNumerator_ = static_cast<int>(std::round(gridNumeratorLabel_->getValue()));
        updateGridDivisionFace();
        if (!isAutoGrid_)
            sendGridToActiveEditor();
    };
    gridNumeratorLabel_->setTooltip(
        "Grid division: the number of parts. Drag up or down, or Alt-click to type.");
    headerBar_->addChildComponent(gridNumeratorLabel_.get());

    // Slash separator
    gridSlashLabel_ = std::make_unique<juce::Label>();
    gridSlashLabel_->setText("/", juce::dontSendNotification);
    gridSlashLabel_->setFont(FontManager::getInstance().getUIFont(12.0f));
    gridSlashLabel_->setColour(juce::Label::backgroundColourId, juce::Colours::transparentBlack);
    gridSlashLabel_->setJustificationType(juce::Justification::centred);
    gridSlashLabel_->setAlpha(isAutoGrid_ ? 0.6f : 1.0f);
    headerBar_->addChildComponent(gridSlashLabel_.get());

    // Grid denominator
    gridDenominatorLabel_ =
        std::make_unique<DraggableValueLabel>(DraggableValueLabel::Format::Integer);
    gridDenominatorLabel_->setRange(2.0, 32.0, 4.0);
    gridDenominatorLabel_->setValue(static_cast<double>(gridDenominator_),
                                    juce::dontSendNotification);
    gridDenominatorLabel_->setShowFillIndicator(false);
    gridDenominatorLabel_->setFontSize(12.0f);
    gridDenominatorLabel_->setDoubleClickResetsValue(true);
    gridDenominatorLabel_->setDrawBorder(false);
    gridDenominatorLabel_->setEnabled(!isAutoGrid_);
    gridDenominatorLabel_->setAlpha(isAutoGrid_ ? 0.6f : 1.0f);
    gridDenominatorLabel_->onValueChange = [this]() {
        // Constrain to nearest allowed value (multiples of 2 and 3)
        static constexpr int allowed[] = {2, 3, 4, 6, 8, 12, 16, 24, 32};
        static constexpr int numAllowed = 9;
        int raw = static_cast<int>(std::round(gridDenominatorLabel_->getValue()));
        int best = allowed[0];
        int bestDist = std::abs(raw - best);
        for (int i = 1; i < numAllowed; ++i) {
            int dist = std::abs(raw - allowed[i]);
            if (dist < bestDist) {
                bestDist = dist;
                best = allowed[i];
            }
        }
        gridDenominator_ = best;
        gridDenominatorLabel_->setValue(static_cast<double>(gridDenominator_),
                                        juce::dontSendNotification);
        updateGridDivisionFace();
        if (!isAutoGrid_)
            sendGridToActiveEditor();
    };
    gridDenominatorLabel_->setTooltip(
        "Grid division: the size of a part. Drag up or down, or Alt-click to type.");
    headerBar_->addChildComponent(gridDenominatorLabel_.get());

    // A musical-notation view over the stored numerator/denominator pair.
    // The numeric controls stay as the custom editor's implementation detail;
    // this is the only collapsed face in the header.
    gridDivisionButton_ = std::make_unique<daw::ui::GridDivisionButton>();
    gridDivisionButton_->setHorizontal(true);
    gridDivisionButton_->setTooltip("Grid division");
    gridDivisionButton_->onClick = [this]() {
        daw::ui::showGridDivisionMenu(*gridDivisionButton_, gridNumerator_, gridDenominator_,
                                      [this](int numerator, int denominator) {
                                          setGridDivisionFromPicker(numerator, denominator);
                                      });
    };
    headerBar_->addChildComponent(gridDivisionButton_.get());
    updateGridDivisionFace();

    // AUTO toggle
    autoGridButton_ = std::make_unique<juce::TextButton>("AUTO");
    autoGridButton_->setConnectedEdges(
        juce::Button::ConnectedOnLeft | juce::Button::ConnectedOnRight |
        juce::Button::ConnectedOnTop | juce::Button::ConnectedOnBottom);
    autoGridButton_->setWantsKeyboardFocus(false);
    autoGridButton_->setClickingTogglesState(true);
    autoGridButton_->setToggleState(isAutoGrid_, juce::dontSendNotification);
    autoGridButton_->setLookAndFeel(&smallLF);
    autoGridButton_->onClick = [this]() {
        isAutoGrid_ = autoGridButton_->getToggleState();
        gridNumeratorLabel_->setEnabled(!isAutoGrid_);
        gridDenominatorLabel_->setEnabled(!isAutoGrid_);
        gridNumeratorLabel_->setAlpha(isAutoGrid_ ? 0.6f : 1.0f);
        gridDenominatorLabel_->setAlpha(isAutoGrid_ ? 0.6f : 1.0f);
        gridSlashLabel_->setAlpha(isAutoGrid_ ? 0.6f : 1.0f);
        updateGridDivisionFace();
        sendGridToActiveEditor();
    };
    autoGridButton_->setTooltip("Auto: the grid division follows the zoom.");
    headerBar_->addChildComponent(autoGridButton_.get());

    // SNAP toggle
    snapButton_ = std::make_unique<juce::TextButton>("SNAP");
    snapButton_->setConnectedEdges(juce::Button::ConnectedOnLeft | juce::Button::ConnectedOnRight |
                                   juce::Button::ConnectedOnTop | juce::Button::ConnectedOnBottom);
    snapButton_->setWantsKeyboardFocus(false);
    snapButton_->setClickingTogglesState(true);
    snapButton_->setToggleState(isSnapEnabled_, juce::dontSendNotification);
    snapButton_->setLookAndFeel(&smallLF);
    snapButton_->onClick = [this]() {
        isSnapEnabled_ = snapButton_->getToggleState();
        auto* content = getActiveContent();
        auto* midiEditor = dynamic_cast<daw::ui::MidiEditorContent*>(content);
        if (midiEditor && midiEditor->getEditingClipId() != INVALID_CLIP_ID) {
            midiEditor->setSnapEnabledFromUI(isSnapEnabled_);
        } else if (auto* waveEditor = dynamic_cast<daw::ui::WaveformEditorContent*>(content)) {
            waveEditor->setSnapEnabledFromUI(isSnapEnabled_);
        } else if (auto* controller = TimelineController::getCurrent()) {
            controller->dispatch(SetSnapEnabledEvent{isSnapEnabled_});
        }
    };
    snapButton_->setTooltip("Snap edits to the grid.");
    headerBar_->addChildComponent(snapButton_.get());

    // Loop toggle (dual icon: off/on). Toggles the clip's source loop, the same
    // clip->loopEnabled the editors render (mirrors the Clip Inspector toggle).
    // Same transport loop glyph as the clip headers.
    loopButton_ =
        std::make_unique<SvgButton>("Loop", BinaryData::meloop_svg, BinaryData::meloop_svgSize);
    loopButton_->setTooltip("Loop clip");
    styleButton(*loopButton_);
    daw::ui::applyLoopChip(*loopButton_, juce::Colour(0xFFB3B3B3));
    loopButton_->setIconPadding(kChipIconPadding);
    loopButton_->onClick = [this]() {
        // Automation clip editor: loop lives on the automation clip (same
        // toggle as the inspector's).
        if (auto* autoEditor =
                dynamic_cast<daw::ui::AutomationClipEditorContent*>(getActiveContent())) {
            auto& mgr = AutomationManager::getInstance();
            if (const auto* clip = mgr.getClip(autoEditor->getEditingClipId())) {
                loopButton_->setActive(!clip->looping);
                mgr.setClipLooping(clip->id, !clip->looping);
            }
            return;
        }

        const auto clipId = getActiveEditingClipId();
        if (clipId == INVALID_CLIP_ID)
            return;
        const auto* clip = ClipManager::getInstance().getClip(clipId);
        if (clip == nullptr || araPluginForClip(clipId).has_value())
            return;

        const bool newState = !loopButton_->isActive();
        loopButton_->setActive(newState);

        double bpm = 120.0;
        if (auto* controller = TimelineController::getCurrent())
            bpm = controller->getState().tempo.bpm;

        UndoManager::getInstance().executeCommand(std::make_unique<SetClipPropertyCommand>(
            clipId, "Set Clip Loop", [newState, bpm](auto& manager, ClipId id) {
                manager.setClipLoopEnabled(id, newState, bpm);
            }));
    };
    headerBar_->addChildComponent(loopButton_.get());

    gainEnvelopeButton_ = std::make_unique<SvgButton>("GainEnvelope", BinaryData::envelope_svg,
                                                      BinaryData::envelope_svgSize);
    gainEnvelopeButton_->setTooltip("Show or hide the gain envelope");
    styleButton(*gainEnvelopeButton_);
    gainEnvelopeButton_->setOriginalColor(juce::Colour(0xFFB3B3B3));
    gainEnvelopeButton_->setTintedChip(ActiveTheme::ACCENT_PRIMARY);
    gainEnvelopeButton_->setIconPadding(kChipIconPadding);
    gainEnvelopeButton_->onClick = [this]() {
        auto& cm = ClipManager::getInstance();
        const auto clipId = getActiveEditingClipId();
        if (const auto* clip = cm.getClip(clipId);
            clip && clip->isAudio() && !araPluginForClip(clipId))
            cm.setGainEnvelopeShown(clipId, !clip->gainEnvelopeShown);
    };
    headerBar_->addChildComponent(gainEnvelopeButton_.get());

    // Clip enable/disable toggle (#1736), in the device power style: a green chip while on.
    // Mirrors the Clip Inspector toggle; disabled clips do not play.
    clipEnabledButton_ = std::make_unique<SvgButton>("ClipEnabled", BinaryData::power_svg,
                                                     BinaryData::power_svgSize);
    clipEnabledButton_->setTooltip("Enable/disable clip");
    daw::ui::applyPowerChip(*clipEnabledButton_, static_cast<float>(kV1Button));
    clipEnabledButton_->setIconPadding(kChipIconPadding);
    clipEnabledButton_->onClick = [this]() {
        const auto clipId = getActiveEditingClipId();
        if (clipId == INVALID_CLIP_ID)
            return;
        const auto* clip = ClipManager::getInstance().getClip(clipId);
        if (clip == nullptr)
            return;

        const bool newState = !clip->enabled;
        clipEnabledButton_->setActive(newState);
        UndoManager::getInstance().executeCommand(std::make_unique<SetClipPropertyCommand>(
            clipId, newState ? "Enable Clip" : "Disable Clip",
            [newState](auto& manager, ClipId id) { manager.setClipEnabled(id, newState); }));
    };
    headerBar_->addChildComponent(clipEnabledButton_.get());

    // Time bend button: one geometry, with pressed colour supplied in code.
    bendButton_ = std::make_unique<SvgButton>("TimeBend", BinaryData::metimebend_svg,
                                              BinaryData::metimebend_svgSize);
    bendButton_->setTooltip("Show the clip's time bend");
    styleButton(*bendButton_);
    bendButton_->onClick = [this]() {
        timeBendOpen_ = !timeBendOpen_;
        updateContentBasedOnSelection();
    };
    headerBar_->addChildComponent(bendButton_.get());

    chordWheelButton_ = std::make_unique<SvgButton>("ChordWheel", BinaryData::mechordwheel_svg,
                                                    BinaryData::mechordwheel_svgSize);
    chordWheelButton_->setTooltip("Chord wheel: pick the next chord from the circle of fifths");
    styleButton(*chordWheelButton_);
    chordWheelButton_->setTintedChip(ActiveTheme::MIDI_KEY_ON);  // lit like the chord toggle
    chordWheelButton_->onClick = [this]() {
        if (auto* chords = dynamic_cast<daw::ui::ChordClipContent*>(getActiveContent()))
            chords->setChordWheelOpen(!chords->isChordWheelOpen());
    };
    headerBar_->addChildComponent(chordWheelButton_.get());

    refreshHeaderControlColours();
    hideMidiHeaderControls();
}

void BottomPanel::refreshHeaderControlColours() {
    // These are timing/quantize controls, so they follow the primary accent
    // (like the loop toggle beside them), not the modulation accent.
    const auto surface = ActiveTheme::getColour(ActiveTheme::SURFACE).darker(0.2f);
    const auto accentOn = ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY).darker(0.3f);
    const auto textOff = ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY);
    const auto accent = ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY);

    // AUTO and SNAP engage in the v1 violet; REL keeps the primary accent.
    const auto quantiseOn = ActiveTheme::getColour(ActiveTheme::MIDI_KEY_ON);
    for (auto* button : {timeModeButton_.get(), autoGridButton_.get(), snapButton_.get()}) {
        if (button == nullptr)
            continue;
        button->setColour(juce::TextButton::buttonColourId, surface);
        button->setColour(juce::TextButton::buttonOnColourId,
                          button == timeModeButton_.get() ? accentOn : quantiseOn);
        button->setColour(juce::TextButton::textColourOffId, textOff);
        button->setColour(juce::TextButton::textColourOnId, juce::Colours::white);
    }
    if (gridNumeratorLabel_ != nullptr)
        gridNumeratorLabel_->setTextColour(accent);
    if (gridDenominatorLabel_ != nullptr)
        gridDenominatorLabel_->setTextColour(accent);
    if (gridSlashLabel_ != nullptr)
        gridSlashLabel_->setColour(juce::Label::textColourId, textOff);
}

void BottomPanel::lookAndFeelChanged() {
    refreshHeaderControlColours();
}

void BottomPanel::setCollapsed(bool collapsed) {
    daw::ui::PanelController::getInstance().setCollapsed(daw::ui::PanelLocation::Bottom, collapsed);
}

void BottomPanel::paintOverChildren(juce::Graphics& g) {
    // Disabled-clip dim over the editor content (#1736), mirroring the
    // arrangement clip overlay. The header bar stays undimmed so the power
    // switch and grid controls read normally.
    const auto clipId = getActiveEditingClipId();
    const auto* clip =
        (clipId != INVALID_CLIP_ID) ? ClipManager::getInstance().getClip(clipId) : nullptr;
    if (clip && !clip->enabled) {
        if (auto* content = getActiveContent(); content != nullptr && content->isVisible()) {
            g.setColour(juce::Colours::black.withAlpha(0.4f));
            g.fillRect(getLocalArea(content, content->getLocalBounds()));
        }
    }
}

void BottomPanel::paint(juce::Graphics& g) {
    TabbedPanel::paint(g);

    // Draw tint overlay for plugin drag-and-drop
    if (showPluginDropOverlay_) {
        g.setColour(juce::Colours::white.withAlpha(0.08f));
        g.fillRect(getLocalBounds());
    }

    const bool hasHeader = shouldShowHeaderFor(getActiveContent());

    // Time Bend lights while the clip in the editor has one in force.
    if (hasHeader && showEditorTabs_) {
        const auto* clip =
            ClipManager::getInstance().getClip(ClipManager::getInstance().getSelectedClip());
        const bool bent = clip != nullptr && clip->isMidi() && clip->timeBend.isActive();
        bendButton_->setAlpha(bent || showTimeBendPanel_ ? 1.0f : 0.6f);
        bendButton_->setActive(showTimeBendPanel_);
    }

    // Vertical border on the left of the collapsed side panel strip
    auto drawCollapsedBorder = [&](bool show, bool collapsed) {
        if (show && collapsed) {
            g.setColour(ActiveTheme::getBorderColour());
            int stripX = getWidth() - 28;
            int top = hasHeader ? headerHeight() : 0;
            g.fillRect(stripX, top, 1, getHeight() - top);
        }
    };
    drawCollapsedBorder(showChordPanel_, chordPanelCollapsed_);
}

void BottomPanel::resized() {
    syncHeaderVisibility(getActiveContent());
    queueClipInEditor();

    // Hide everything when collapsed
    if (isCollapsed()) {
        placeHideButton(getLocalBounds().removeFromRight(kHideButtonSize + 16));
        audioPropsPanel_->setVisible(false);
        propsResizer_->setVisible(false);
        if (chordPanel_)
            chordPanel_->setVisible(false);
        if (chordResizer_)
            chordResizer_->setVisible(false);
        if (chordCollapseButton_)
            chordCollapseButton_->setVisible(false);
        if (postFxPanel_)
            postFxPanel_->setVisible(false);
        if (postFxResizer_)
            postFxResizer_->setVisible(false);
        if (timeBendPanel_) {
            timeBendPanel_->setVisible(false);
            timeBendResizer_->setVisible(false);
        }
        TabbedPanel::resized();
        return;
    }

    const bool hasHeader = shouldShowHeaderFor(getActiveContent());
    if (!hasHeader)
        placeHideButton(
            {getWidth() - kHideButtonSize - 16, 0, kHideButtonSize + 16, kHideButtonSize + 8});

    // Position header bar at the top
    if (hasHeader) {
        headerBar_->setBounds(getLocalBounds().removeFromTop(headerHeight()));
        headerBar_->toFront(false);

        // Layout MIDI/audio grid controls in the header (if present)
        auto* content = getActiveContent();
        bool hasMidiControls =
            content &&
            (content->getContentType() == daw::ui::PanelContentType::PianoRoll ||
             content->getContentType() == daw::ui::PanelContentType::DrumGridClipView ||
             content->getContentType() == daw::ui::PanelContentType::ChordClipView ||
             content->getContentType() == daw::ui::PanelContentType::WaveformEditor ||
             content->getContentType() == daw::ui::PanelContentType::AutomationClipEditor);
        headerBar_->v1 = usesV1Toolbar();
        headerBar_->decor.clear();

        // The hide button keeps the header's far right; the rest lays out beside it.
        auto headerBounds = headerBar_->getLocalBounds();
        placeHideButton(headerBounds.removeFromRight(kHideButtonSize + 16));

        if (hasMidiControls && headerBar_->v1 && showPropsPanel_)
            layoutV1AudioToolbar(headerBounds);
        else if (hasMidiControls && headerBar_->v1)
            layoutV1Toolbar(headerBounds);
        else if (hasMidiControls)
            layoutMidiHeaderControls(headerBounds);

        // Let content type layout its own header controls
        if (content)
            content->layoutHeader(headerBounds);

        // Collapse can occur while shared header controls are parented into a
        // hidden HeaderBar. Restore the expected per-content visibility when
        // the header becomes visible again.
        applyTimeModeToContent();
    }

    // TabbedPanel::resized() uses getContentBounds() which accounts for the header and side panels
    TabbedPanel::resized();

    // Position resize handle and properties side panel
    if (showPropsPanel_ && !propsPanelCollapsed_) {
        auto fullContent = getLocalBounds();
        if (hasHeader)
            fullContent.removeFromTop(headerHeight());

        int resizerX = fullContent.getRight() - propsPanelWidth_ - RESIZE_HANDLE_SIZE;
        propsResizer_->setBounds(resizerX, fullContent.getY(), RESIZE_HANDLE_SIZE,
                                 fullContent.getHeight());
        propsResizer_->setVisible(true);

        audioPropsPanel_->setBounds(fullContent.removeFromRight(propsPanelWidth_));
        audioPropsPanel_->setVisible(true);
    } else {
        audioPropsPanel_->setVisible(false);
        propsResizer_->setVisible(false);
    }

    // Position chord analysis side panel (same pattern as props panel)
    if (chordPanel_) {
        if (showChordPanel_ && !chordPanelCollapsed_) {
            auto fullContent = getLocalBounds();
            if (hasHeader)
                fullContent.removeFromTop(headerHeight());

            int resizerX = fullContent.getRight() - chordPanelWidth_ - RESIZE_HANDLE_SIZE;
            chordResizer_->setBounds(resizerX, fullContent.getY(), RESIZE_HANDLE_SIZE,
                                     fullContent.getHeight());
            chordResizer_->setVisible(true);

            auto chordArea = fullContent.removeFromRight(chordPanelWidth_);
            chordPanel_->setBounds(chordArea);
            chordPanel_->setVisible(true);

            constexpr int collapseBtnSize = 20;
            constexpr int collapsePad = 4;
            chordCollapseButton_->setBounds(chordArea.getX() + collapsePad,
                                            chordArea.getBottom() - collapseBtnSize - collapsePad,
                                            collapseBtnSize, collapseBtnSize);
            chordCollapseButton_->setVisible(true);
            chordCollapseButton_->toFront(false);
        } else if (showChordPanel_ && chordPanelCollapsed_) {
            chordPanel_->setVisible(false);
            chordResizer_->setVisible(false);

            constexpr int collapseBtnSize = 20;
            constexpr int stripWidth = 28;
            auto fullContent = getLocalBounds();
            if (hasHeader)
                fullContent.removeFromTop(headerHeight());
            chordCollapseButton_->setBounds(fullContent.getRight() - stripWidth + 4,
                                            fullContent.getBottom() - collapseBtnSize - 4,
                                            collapseBtnSize, collapseBtnSize);
            chordCollapseButton_->setVisible(true);
        } else {
            chordPanel_->setVisible(false);
            chordResizer_->setVisible(false);
            chordCollapseButton_->setVisible(false);
        }
    }

    // Position the post-FX side panel. Shown/hidden by the TrackChain header
    // toggle (no collapse strip); the resizer handles its width when shown.
    if (postFxPanel_) {
        if (showPostFxPanel_) {
            auto fullContent = getLocalBounds();
            if (hasHeader)
                fullContent.removeFromTop(headerHeight());

            const int postFxWidth = effectivePostFxWidth();
            int resizerX = fullContent.getRight() - postFxWidth - RESIZE_HANDLE_SIZE;
            postFxResizer_->setBounds(resizerX, fullContent.getY(), RESIZE_HANDLE_SIZE,
                                      fullContent.getHeight());
            postFxResizer_->setVisible(true);

            auto postFxArea = fullContent.removeFromRight(postFxWidth);
            postFxPanel_->setBounds(postFxArea);
            postFxPanel_->setVisible(true);
        } else {
            postFxPanel_->setVisible(false);
            postFxResizer_->setVisible(false);
        }
    }

    // The time bend panel sits inside the other right-hand panels.
    if (timeBendPanel_) {
        if (showTimeBendPanel_) {
            auto fullContent = getLocalBounds();
            if (hasHeader)
                fullContent.removeFromTop(headerHeight());
            if (showChordPanel_)
                fullContent.removeFromRight(
                    chordPanelCollapsed_ ? 28 : chordPanelWidth_ + RESIZE_HANDLE_SIZE);

            const int width =
                juce::jlimit(TIMEBEND_MIN_WIDTH, TIMEBEND_MAX_WIDTH, timeBendPanelWidth_);
            timeBendResizer_->setBounds(fullContent.getRight() - width - RESIZE_HANDLE_SIZE,
                                        fullContent.getY(), RESIZE_HANDLE_SIZE,
                                        fullContent.getHeight());
            timeBendResizer_->setVisible(true);
            timeBendPanel_->setBounds(fullContent.removeFromRight(width).reduced(6));
            timeBendPanel_->setVisible(true);
        } else {
            timeBendPanel_->setVisible(false);
            timeBendResizer_->setVisible(false);
        }
    }
}

void BottomPanel::clipsChanged() {
    updateContentBasedOnSelection();
    queueClipInEditor();
}

void BottomPanel::clipSelectionChanged(ClipId /*clipId*/) {
    updateContentBasedOnSelection();
    syncGridControlsFromContent();
    queueClipInEditor();
}

void BottomPanel::selectionTypeChanged(SelectionType /*newType*/) {
    updateContentBasedOnSelection();
    queueClipInEditor();
}

void BottomPanel::multiClipSelectionChanged(const std::unordered_set<ClipId>& /*clipIds*/) {
    updateContentBasedOnSelection();
}

void BottomPanel::clipPropertyChanged(ClipId clipId) {
    // Re-evaluate header state when clip properties change (e.g. loop toggled
    // on/off, or session-vs-arrangement view switch).
    if (getActiveEditingClipId() == clipId) {
        applyTimeModeToContent();
        syncLoopButtonState();
        syncClipEnabledButtonState();
        repaint();  // disabled-clip dim overlay (paintOverChildren)
    }
}

void BottomPanel::tracksChanged() {
    updateContentBasedOnSelection();
}

void BottomPanel::trackSelectionChanged(TrackId /*trackId*/) {
    updateContentBasedOnSelection();
}

void BottomPanel::drumGridPreferenceChanged(const juce::String& pluginIdentifier) {
    auto& clipManager = ClipManager::getInstance();
    const auto selectedClip = clipManager.getSelectedClip();
    const auto* clip =
        (selectedClip != INVALID_CLIP_ID) ? clipManager.getClip(selectedClip) : nullptr;
    if (clip == nullptr || !clip->isMidi())
        return;

    const auto* instrument = TrackManager::getInstance().getPrimaryInstrument(clip->trackId);
    if (instrument == nullptr ||
        PluginPreferences::identifierForDevice(*instrument) != pluginIdentifier) {
        return;
    }

    lastEditorClipId_ = INVALID_CLIP_ID;
    updateContentBasedOnSelection();
}

void BottomPanel::timelineStateChanged(const TimelineState& state, ChangeFlags changes) {
    if (hasFlag(changes, ChangeFlags::Display)) {
        // A clip editor's grid is its clip's; only the other views follow the arrangement.
        auto* content = getActiveContent();
        auto* midiEditor = dynamic_cast<daw::ui::MidiEditorContent*>(content);
        if (midiEditor && midiEditor->getEditingClipId() != INVALID_CLIP_ID) {
            return;
        }
        auto* waveEditor = dynamic_cast<daw::ui::WaveformEditorContent*>(content);
        if (waveEditor && waveEditor->getEditingClipId() != INVALID_CLIP_ID)
            return;

        const auto& gq = state.display.gridQuantize;
        // Sync grid controls from timeline state (e.g. changed from TransportPanel)
        isAutoGrid_ = gq.autoGrid;
        gridNumerator_ = gq.numerator;
        gridDenominator_ = gq.denominator;
        isSnapEnabled_ =
            waveEditor != nullptr ? waveEditor->isSnapEnabled() : state.display.snapEnabled;

        autoGridButton_->setToggleState(isAutoGrid_, juce::dontSendNotification);
        // Don't overwrite labels while the user is actively dragging them
        // (our own dispatch triggers this callback synchronously)
        if (!gridNumeratorLabel_->isDragging())
            gridNumeratorLabel_->setValue(static_cast<double>(gridNumerator_),
                                          juce::dontSendNotification);
        if (!gridDenominatorLabel_->isDragging())
            gridDenominatorLabel_->setValue(static_cast<double>(gridDenominator_),
                                            juce::dontSendNotification);
        snapButton_->setToggleState(isSnapEnabled_, juce::dontSendNotification);

        gridNumeratorLabel_->setEnabled(!isAutoGrid_);
        gridDenominatorLabel_->setEnabled(!isAutoGrid_);
        gridNumeratorLabel_->setAlpha(isAutoGrid_ ? 0.6f : 1.0f);
        gridDenominatorLabel_->setAlpha(isAutoGrid_ ? 0.6f : 1.0f);
        gridSlashLabel_->setAlpha(isAutoGrid_ ? 0.6f : 1.0f);
    }
}

void BottomPanel::ensureChordPanelCreated() {
    if (chordPanel_)
        return;

    chordPanel_ = std::make_unique<daw::ui::ChordPanelContent>();
    chordPanel_->setInEditorSidebar(true);
    addChildComponent(chordPanel_.get());

    chordCollapseButton_ = std::make_unique<SvgButton>("ChordCollapse", BinaryData::right_close_svg,
                                                       BinaryData::right_close_svgSize);
    chordCollapseButton_->setOriginalColor(juce::Colour(0xFFB3B3B3));
    chordCollapseButton_->setNormalColor(ActiveTheme::DEVICE_ICON);
    chordCollapseButton_->setHoverColor(ActiveTheme::DEVICE_ICON_HOVER);
    chordCollapseButton_->setTooltip("Toggle chord panel");
    chordCollapseButton_->onClick = [this]() {
        chordPanelCollapsed_ = !chordPanelCollapsed_;
        chordCollapseButton_->updateSvgData(chordPanelCollapsed_ ? BinaryData::right_open_svg
                                                                 : BinaryData::right_close_svg,
                                            chordPanelCollapsed_ ? BinaryData::right_open_svgSize
                                                                 : BinaryData::right_close_svgSize);
        resized();
    };
    addChildComponent(chordCollapseButton_.get());

    chordResizer_ = std::make_unique<PropsResizeHandle>();
    chordResizer_->onResize = [this](int delta) {
        int newWidth = chordPanelWidth_ - delta;
        if (newWidth < PROPS_COLLAPSE_THRESHOLD) {
            chordPanelCollapsed_ = true;
        } else {
            chordPanelCollapsed_ = false;
            chordPanelWidth_ = juce::jlimit(CHORD_MIN_WIDTH, CHORD_MAX_WIDTH, newWidth);
        }
        resized();
    };
    chordResizer_->onDoubleClick = [this]() {
        chordPanelCollapsed_ = !chordPanelCollapsed_;
        resized();
    };
    addChildComponent(chordResizer_.get());
}

void BottomPanel::updateTimeBendPanel(bool inMidiEditor, ClipId selectedClip) {
    const auto* clip = ClipManager::getInstance().getClip(selectedClip);
    showTimeBendPanel_ = timeBendOpen_ && inMidiEditor && clip != nullptr && clip->isMidi();
    if (!showTimeBendPanel_) {
        if (timeBendPanel_)
            timeBendPanel_->setVisible(false);
        resized();
        repaint();
        return;
    }

    if (!timeBendPanel_) {
        timeBendPanel_ = std::make_unique<daw::ui::ClipTimeBendView>();
        addChildComponent(timeBendPanel_.get());
        timeBendResizer_ = std::make_unique<PropsResizeHandle>();
        timeBendResizer_->onResize = [this](int delta) {
            timeBendPanelWidth_ =
                juce::jlimit(TIMEBEND_MIN_WIDTH, TIMEBEND_MAX_WIDTH, timeBendPanelWidth_ - delta);
            resized();
        };
        addChildComponent(timeBendResizer_.get());
    }
    if (timeBendPanel_->clips() != std::vector<ClipId>{selectedClip})
        timeBendPanel_->setClips({selectedClip});
    resized();
    repaint();
}

void BottomPanel::ensurePostFxPanelCreated() {
    if (postFxPanel_)
        return;

    postFxPanel_ = std::make_unique<daw::ui::PostFxPanelContent>();
    addChildComponent(postFxPanel_.get());

    // No collapse button/strip: the TrackChain header toggle shows/hides the
    // panel. The resizer only adjusts width while it is shown.
    postFxResizer_ = std::make_unique<PropsResizeHandle>();
    postFxResizer_->onResize = [this](int delta) {
        const int maxW = getWidth() * 7 / 10;                 // max width (70%)
        const int minW = juce::jmin(POSTFX_MIN_WIDTH, maxW);  // min width
        postFxPanelWidth_ = juce::jlimit(minW, maxW, effectivePostFxWidth() - delta);
        resized();
    };
    postFxResizer_->onDoubleClick = [this]() { setPostFxOpen(false); };
    addChildComponent(postFxResizer_.get());
}

int BottomPanel::effectivePostFxWidth() const {
    // Resizable in [POSTFX_MIN_WIDTH, 70% of the panel]; -1 = not yet sized, so
    // open at ~35% of the panel.
    const int maxW = getWidth() * 7 / 10;
    const int minW = juce::jmin(POSTFX_MIN_WIDTH, maxW);
    if (postFxPanelWidth_ < 0)
        return juce::jlimit(minW, maxW, getWidth() * 35 / 100);
    return juce::jlimit(minW, maxW, postFxPanelWidth_);
}

void BottomPanel::updatePostFxPanel(bool onTrackChain, TrackId selectedTrack,
                                    bool allowAutoReveal) {
    // Auto-reveal so a track's existing post-fx devices are never hidden behind
    // a closed panel (only on selection, not when the user explicitly toggles).
    if (allowAutoReveal && onTrackChain && selectedTrack != INVALID_TRACK_ID &&
        !TrackManager::getInstance().getPostFxChainElements(selectedTrack).empty()) {
        postFxOpen_ = true;
    }

    showPostFxPanel_ = onTrackChain && postFxOpen_;
    if (showPostFxPanel_) {
        ensurePostFxPanelCreated();
        postFxPanel_->setTrack(selectedTrack);
    } else if (postFxPanel_) {
        postFxPanel_->setTrack(INVALID_TRACK_ID);
    }
}

void BottomPanel::syncPostFxToggleButton() {
    if (auto* tc = dynamic_cast<daw::ui::TrackChainContent*>(getActiveContent())) {
        tc->onPostFxPanelToggled = [this](bool open) { setPostFxOpen(open); };
        tc->setPostFxPanelOpen(showPostFxPanel_);
    }
}

void BottomPanel::setPostFxOpen(bool open) {
    postFxOpen_ = open;
    updatePostFxPanel(getActiveContentType() == daw::ui::PanelContentType::TrackChain,
                      TrackManager::getInstance().getSelectedTrack(), /*allowAutoReveal=*/false);
    resized();
    syncPostFxToggleButton();
}

void BottomPanel::updateContentBasedOnSelection() {
    // Lazy registration: BottomPanel may be constructed before TimelineController
    if (!timelineListenerGuard_.get()) {
        if (auto* controller = TimelineController::getCurrent()) {
            timelineListenerGuard_.reset(controller);
            syncGridStateFromTimeline();
        }
    }

    auto& clipManager = ClipManager::getInstance();
    auto& trackManager = TrackManager::getInstance();

    ClipId selectedClip = clipManager.getSelectedClip();
    TrackId selectedTrack = trackManager.getSelectedTrack();

    // A separator has no chain to show.
    if (const auto* track = trackManager.getTrack(selectedTrack);
        track != nullptr && track->isSeparator())
        selectedTrack = INVALID_TRACK_ID;

    // Multi-clip selection bypasses ClipManager's single selection. An
    // all-audio multi-selection opens the waveform editor in multi mode: a
    // placeholder instead of one clip's waveform, plus the properties panel
    // with its multi-capable controls (fades / AUTO-XFADE, #1499).
    std::unordered_set<ClipId> multiAudioClips;
    {
        auto& sel = SelectionManager::getInstance();
        if (selectedClip == INVALID_CLIP_ID && sel.getSelectedClipCount() > 1) {
            bool allAudio = true;
            for (auto cid : sel.getSelectedClips()) {
                const auto* c = clipManager.getClip(cid);
                if (!c || !c->isAudio()) {
                    allAudio = false;
                    break;
                }
            }
            if (allAudio)
                multiAudioClips = sel.getSelectedClips();
        }
    }

    daw::ui::PanelContentType targetContent = daw::ui::PanelContentType::Empty;
    bool needsTabs = false;

    if (!multiAudioClips.empty()) {
        targetContent = daw::ui::PanelContentType::WaveformEditor;
    } else if (selectedClip != INVALID_CLIP_ID) {
        const auto* clip = clipManager.getClip(selectedClip);
        if (!clip) {
            // Clip data temporarily unavailable (e.g. during track rebuild).
            // Preserve current editor state to avoid transient tab flicker.
            return;
        }
        if (clip) {
            if (clip->isMidi()) {
                const auto* clipTrack = magda::TrackManager::getInstance().getTrack(clip->trackId);
                if (clipTrack != nullptr && clipTrack->type == magda::TrackType::Chord) {
                    // Chord-track clips edit in the dedicated chord editor; no
                    // Piano-Roll / Drum-Grid tab choice applies.
                    targetContent = daw::ui::PanelContentType::ChordClipView;
                } else {
                    needsTabs = true;

                    // Auto-default to Drum Grid for DrumGrid tracks (on first selection)
                    if (selectedClip != lastEditorClipId_) {
                        lastEditorClipId_ = selectedClip;
                        if (trackPrefersDrumGrid(clip->trackId))
                            lastEditorTabChoice_ = 1;  // Drum Grid
                        else
                            lastEditorTabChoice_ = 0;  // Piano Roll
                    }

                    targetContent = (lastEditorTabChoice_ == 1)
                                        ? daw::ui::PanelContentType::DrumGridClipView
                                        : daw::ui::PanelContentType::PianoRoll;
                }
            } else if (clip->isAudio()) {
                targetContent = daw::ui::PanelContentType::WaveformEditor;
            }
        }
    } else if (SelectionManager::getInstance().getSelectionType() ==
                   SelectionType::AutomationClip &&
               SelectionManager::getInstance().getAutomationClipSelection().isValid()) {
        targetContent = daw::ui::PanelContentType::AutomationClipEditor;
    } else if (SelectionManager::getInstance().getSelectionType() ==
                   SelectionType::AutomationPoint &&
               SelectionManager::getInstance().getAutomationPointSelection().clipId !=
                   INVALID_AUTOMATION_CLIP_ID) {
        // Selecting a point INSIDE an automation clip keeps the clip editor
        // open (like note selection keeps the piano roll).
        targetContent = daw::ui::PanelContentType::AutomationClipEditor;
    } else if (selectedTrack != INVALID_TRACK_ID) {
        targetContent = daw::ui::PanelContentType::TrackChain;
    }

    // Update tab icons and controls visibility
    showEditorTabs_ = needsTabs;
    showChordEditor_ = targetContent == daw::ui::PanelContentType::ChordClipView;
    showPropsPanel_ = (targetContent == daw::ui::PanelContentType::WaveformEditor);

    // Show chord panel when piano roll is active and track has a chord engine
    {
        TrackId midiTrackId = INVALID_TRACK_ID;
        if ((targetContent == daw::ui::PanelContentType::PianoRoll ||
             targetContent == daw::ui::PanelContentType::ChordClipView) &&
            selectedClip != INVALID_CLIP_ID) {
            const auto* clip = clipManager.getClip(selectedClip);
            if (clip)
                midiTrackId = clip->trackId;
        }
        auto device = midiTrackId != INVALID_TRACK_ID ? chordEngineOn(midiTrackId) : nullptr;
        auto* ce = dynamic_cast<daw::audio::MidiChordEnginePlugin*>(device.get());

        showChordPanel_ = (ce != nullptr);
        if (ce) {
            ensureChordPanelCreated();
            chordPanel_->setChordEngine(ce, midiTrackId);
        } else if (chordPanel_) {
            chordPanel_->setChordEngine(nullptr);
        }
        // Held while the panel reads the raw pointer, so a rebuild cannot free it (#2585).
        chordEngineDevice_ = std::move(device);
    }

    // Post-FX panel: shown only when its TrackChain header toggle is open (or
    // auto-revealed because the selected track already has post-fx devices).
    // The toggle button itself is wired after the content switch below.
    updatePostFxPanel(targetContent == daw::ui::PanelContentType::TrackChain, selectedTrack,
                      /*allowAutoReveal=*/true);
    updateTimeBendPanel(targetContent == daw::ui::PanelContentType::PianoRoll ||
                            targetContent == daw::ui::PanelContentType::DrumGridClipView,
                        selectedClip);

    // Update MIDI tab icon active states
    if (showEditorTabs_) {
        updatingTabs_ = true;
        pianoRollTab_->setActive(lastEditorTabChoice_ == 0);
        drumGridTab_->setActive(lastEditorTabChoice_ == 1);
        updatingTabs_ = false;
    }

    // Activate/deactivate audio clip properties side panel
    if (showPropsPanel_) {
        audioPropsPanel_->onActivated();
    } else {
        audioPropsPanel_->onDeactivated();
    }

    // Switch to the appropriate content via PanelController
    daw::ui::PanelController::getInstance().setActiveTabByType(daw::ui::PanelLocation::Bottom,
                                                               targetContent);

    // The TrackChain content (and its post-fx toggle button) is now active.
    syncPostFxToggleButton();

    // Lay out AFTER the content switch so the now-active content's header
    // controls are positioned (otherwise they keep a stale layout from the
    // previous content until the next click/resize).
    resized();

    // Apply time mode to new content and sync grid controls.
    // Run regardless of showEditorTabs_ — that flag only tracks MIDI tabs, but the ABS/REL
    // toggle visibility/enabled state needs to react to audio (WaveformEditor) clips too.
    applyTimeModeToContent();
    syncGridControlsFromContent();

    // Connect auto-grid display callback so num/den labels update during zoom
    auto* content = getActiveContent();
    auto autoGridDisplayChanged = [this](int numerator, int denominator) {
        gridNumerator_ = numerator;
        gridDenominator_ = denominator;
        if (!gridNumeratorLabel_->isDragging())
            gridNumeratorLabel_->setValue(static_cast<double>(numerator),
                                          juce::dontSendNotification);
        if (!gridDenominatorLabel_->isDragging())
            gridDenominatorLabel_->setValue(static_cast<double>(denominator),
                                            juce::dontSendNotification);
        updateGridDivisionFace();
    };
    if (auto* midiEditor = dynamic_cast<daw::ui::MidiEditorContent*>(content)) {
        midiEditor->onAutoGridDisplayChanged = autoGridDisplayChanged;
    } else if (auto* autoEditor = dynamic_cast<daw::ui::AutomationClipEditorContent*>(content)) {
        // The automation editor owns its snap controls; only the shared loop
        // toggle needs resyncing on clip changes.
        autoEditor->onClipStateChanged = [this]() { syncLoopButtonState(); };
    }

    // Push multi-selection state into the waveform editor and the properties
    // panel (empty set = single-clip mode, restoring normal behaviour).
    if (auto* waveEditor = dynamic_cast<daw::ui::WaveformEditorContent*>(content))
        waveEditor->setMultiClipSelection(multiAudioClips);
    audioPropsPanel_->setMultiSelection(multiAudioClips);
}

void BottomPanel::setPianoRollFullscreenActive(bool active) {
    pianoRollFullscreenActive_ = active;
    if (fullscreenToggle_)
        fullscreenToggle_->setActive(active);
}

void BottomPanel::onContentWillSwitch(daw::ui::PanelContent* outgoing,
                                      daw::ui::PanelContent* incoming) {
    queueClipInEditor();
    // Depopulate outgoing content's header controls
    if (outgoing)
        outgoing->depopulateHeader(*headerBar_);
    // Remove BottomPanel's own MIDI controls from header
    removeMidiControlsFromHeader();

    // Populate incoming content's header controls
    if (incoming)
        incoming->populateHeader(*headerBar_);

    // Add MIDI controls if incoming is a MIDI editor
    const bool isMidiEditor =
        incoming && (incoming->getContentType() == daw::ui::PanelContentType::PianoRoll ||
                     incoming->getContentType() == daw::ui::PanelContentType::DrumGridClipView ||
                     incoming->getContentType() == daw::ui::PanelContentType::ChordClipView);
    const bool isWaveformEditor =
        incoming && incoming->getContentType() == daw::ui::PanelContentType::WaveformEditor;
    const bool isAutomationEditor =
        incoming && incoming->getContentType() == daw::ui::PanelContentType::AutomationClipEditor;
    if (auto* waveEditor = dynamic_cast<daw::ui::WaveformEditorContent*>(incoming)) {
        waveEditor->onTogglePropertiesPanel = [this]() {
            setPropsPanelCollapsed(!propsPanelCollapsed_);
        };
        waveEditor->setPropertiesPanelOpen(!propsPanelCollapsed_);
    }
    if (isMidiEditor || isWaveformEditor)
        addMidiControlsToHeader();  // Grid controls are shared between MIDI and audio
    else if (isAutomationEditor)
        addGridControlsToHeader();  // Grid controls only — loop lives in the inspector
    if (auto* chords = dynamic_cast<daw::ui::ChordClipContent*>(outgoing)) {
        chords->setChordWheelOpen(false);
        chords->onChordSelectionChanged = nullptr;
        if (chordPanel_)
            chordPanel_->setFifthsSource(std::nullopt);
    }
    if (auto* chords = dynamic_cast<daw::ui::ChordClipContent*>(incoming)) {
        chords->onChordWheelOpenChanged = [this](bool open) { chordWheelButton_->setActive(open); };
        chordWheelButton_->setActive(chords->isChordWheelOpen());
        chordWheelButton_->setVisible(true);
        // The chord panel beside the editor draws its fifths from the selected block.
        chords->onChordSelectionChanged = [this, chords] {
            if (chordPanel_)
                chordPanel_->setFifthsSource(chords->selectedChordSource());
        };
        chords->onChordSelectionChanged();
    }
    if (isWaveformEditor) {
        gainEnvelopeButton_->setVisible(true);
        syncGainEnvelopeButtonState();
    }

    // Fullscreen toggle: enabled for any clip editor (piano roll, drum grid,
    // waveform). Hidden for track chain and empty content (issue #1282).
    if (fullscreenToggle_) {
        if (isMidiEditor || isWaveformEditor) {
            fullscreenToggle_->setVisible(true);
            // Sync icon to the cached fullscreen state.
            setPianoRollFullscreenActive(pianoRollFullscreenActive_);
        } else {
            fullscreenToggle_->setVisible(false);
        }
    }

    // Active content has not been swapped yet, so mirror the incoming state here.
    syncHeaderVisibility(incoming);
}

bool BottomPanel::shouldShowHeaderFor(daw::ui::PanelContent* content) const {
    return !isCollapsed() && content != nullptr && content->wantsHeader();
}

void BottomPanel::syncHeaderVisibility(daw::ui::PanelContent* content) {
    headerBar_->setVisible(shouldShowHeaderFor(content));
}

void BottomPanel::addMidiControlsToHeader() {
    // The legacy numeric labels retain the backing state for the picker but
    // never appear in the header; GridDivisionButton is the sole face.
    gridNumeratorLabel_->setVisible(false);
    gridSlashLabel_->setVisible(false);
    gridDenominatorLabel_->setVisible(false);
    gridDivisionButton_->setVisible(true);
    autoGridButton_->setVisible(true);
    snapButton_->setVisible(true);
    loopButton_->setVisible(true);
    syncLoopButtonState();
    clipEnabledButton_->setVisible(true);
    syncClipEnabledButtonState();
    pianoRollTab_->setVisible(showEditorTabs_);
    drumGridTab_->setVisible(showEditorTabs_);
    bendButton_->setVisible(showEditorTabs_);
    clipNameChip_->setVisible(!showEditorTabs_);
    toolButtons_->setVisible(showEditorTabs_);
    keyChip_->setVisible(showEditorTabs_);
    overlayTracksButton_->setVisible(showEditorTabs_);
    updateOverlayTracksButtonState();
}

void BottomPanel::addGridControlsToHeader() {
    // Automation clip editor: only the shared loop toggle — the snap
    // controls are content-owned (populateHeader).
    loopButton_->setVisible(true);
    syncLoopButtonState();
}

void BottomPanel::removeMidiControlsFromHeader() {
    hideMidiHeaderControls();
}

void BottomPanel::hideMidiHeaderControls() {
    timeModeButton_->setVisible(false);
    gridNumeratorLabel_->setVisible(false);
    gridSlashLabel_->setVisible(false);
    gridDenominatorLabel_->setVisible(false);
    if (gridDivisionButton_)
        gridDivisionButton_->setVisible(false);
    autoGridButton_->setVisible(false);
    snapButton_->setVisible(false);
    if (loopButton_)
        loopButton_->setVisible(false);
    if (clipEnabledButton_)
        clipEnabledButton_->setVisible(false);
    if (gainEnvelopeButton_)
        gainEnvelopeButton_->setVisible(false);
    pianoRollTab_->setVisible(false);
    drumGridTab_->setVisible(false);
    bendButton_->setVisible(false);
    if (chordWheelButton_)
        chordWheelButton_->setVisible(false);
    if (toolButtons_)
        toolButtons_->setVisible(false);
    if (envelopeToolButtons_)
        envelopeToolButtons_->setVisible(false);
    if (sampleToolButtons_)
        sampleToolButtons_->setVisible(false);
    if (keyChip_)
        keyChip_->setVisible(false);
    if (overlayTracksButton_)
        overlayTracksButton_->setVisible(false);
    if (clipNameChip_)
        clipNameChip_->setVisible(false);
    if (fullscreenToggle_)
        fullscreenToggle_->setVisible(false);
}

void BottomPanel::updateOverlayTracksButtonState() {
    if (!overlayTracksButton_)
        return;
    auto* editor = dynamic_cast<daw::ui::MidiEditorContent*>(getActiveContent());
    overlayTracksButton_->setActive(editor != nullptr && editor->hasOverlayTracks());
}

void BottomPanel::queueClipInEditor() {
    if (clipInEditorQueued_)
        return;
    clipInEditorQueued_ = true;
    juce::MessageManager::callAsync([safe = juce::Component::SafePointer<BottomPanel>(this)] {
        if (safe == nullptr)
            return;
        safe->clipInEditorQueued_ = false;
        const auto open = !safe->isCollapsed() && safe->isShowing();
        SelectionManager::getInstance().setClipInEditor(open ? safe->getActiveEditingClipId()
                                                             : INVALID_CLIP_ID);
    });
}

ClipId BottomPanel::getActiveEditingClipId() const {
    auto* content = getActiveContent();
    if (auto* midiEditor = dynamic_cast<daw::ui::MidiEditorContent*>(content))
        return midiEditor->getEditingClipId();
    if (auto* waveEditor = dynamic_cast<daw::ui::WaveformEditorContent*>(content))
        return waveEditor->getEditingClipId();
    return INVALID_CLIP_ID;
}

void BottomPanel::syncLoopButtonState() {
    if (clipNameChip_)
        clipNameChip_->repaint();
    syncGainEnvelopeButtonState();
    if (!loopButton_)
        return;
    if (auto* autoEditor =
            dynamic_cast<daw::ui::AutomationClipEditorContent*>(getActiveContent())) {
        const auto* clip = AutomationManager::getInstance().getClip(autoEditor->getEditingClipId());
        loopButton_->setActive(clip != nullptr && clip->looping);
        loopButton_->setEnabled(true);
        return;
    }
    const auto clipId = getActiveEditingClipId();
    const auto* clip =
        (clipId != INVALID_CLIP_ID) ? ClipManager::getInstance().getClip(clipId) : nullptr;
    loopButton_->setActive(clip != nullptr && clip->loopEnabled);
    // An ARA plugin plays the clip once, raw (#1579).
    loopButton_->setEnabled(clip == nullptr || !araPluginForClip(clip->id).has_value());
}

void BottomPanel::syncGainEnvelopeButtonState() {
    if (!gainEnvelopeButton_)
        return;
    const auto* clip = ClipManager::getInstance().getClip(getActiveEditingClipId());
    const auto ara = clip != nullptr && araPluginForClip(clip->id).has_value();
    const auto shown = clip != nullptr && clip->isAudio() && clip->gainEnvelopeShown && !ara;
    gainEnvelopeButton_->setActive(shown);
    gainEnvelopeButton_->setEnabled(!ara);

    // One toolbox at a time: the envelope's while it is shown, the sample view's otherwise.
    const auto audioEditor = gainEnvelopeButton_->isVisible();
    const auto envelopeTools = audioEditor && shown;
    const auto sampleTools = audioEditor && !shown;
    if (!envelopeToolButtons_ || !sampleToolButtons_)
        return;

    sampleToolButtons_->setToolEnabled(EditTool::Marker, clip != nullptr && clip->isAudio() &&
                                                             audioEventRef(*clip).warpEnabled);
    if (envelopeToolButtons_->isVisible() != envelopeTools ||
        sampleToolButtons_->isVisible() != sampleTools) {
        envelopeToolButtons_->setVisible(envelopeTools);
        sampleToolButtons_->setVisible(sampleTools);
        resized();
    }
}

EditToolButtons* BottomPanel::shownAudioTools() const {
    for (auto* tools : {envelopeToolButtons_.get(), sampleToolButtons_.get()})
        if (tools != nullptr && tools->isShowing())
            return tools;
    return nullptr;
}

bool BottomPanel::keyPressed(const juce::KeyPress& key) {
    auto* tools = shownAudioTools();
    return tools != nullptr && tools->handleKeyPressed(key);
}

bool BottomPanel::keyStateChanged(bool /*isKeyDown*/) {
    // Both, so a key held while the toolbox switches still reverts.
    for (auto* tools : {envelopeToolButtons_.get(), sampleToolButtons_.get()})
        if (tools != nullptr)
            tools->handleKeyStateChanged();
    return false;
}

void BottomPanel::syncClipEnabledButtonState() {
    if (!clipEnabledButton_)
        return;
    const auto clipId = getActiveEditingClipId();
    const auto* clip =
        (clipId != INVALID_CLIP_ID) ? ClipManager::getInstance().getClip(clipId) : nullptr;
    clipEnabledButton_->setActive(clip != nullptr && clip->enabled);
}

void BottomPanel::layoutMidiHeaderControls(juce::Rectangle<int> headerBounds) {
    auto controlsArea = headerBounds;
    controlsArea.removeFromRight(8);

    // Fullscreen toggle pinned to the far right (issue #1282). Only sized
    // here; visibility is managed in onContentWillSwitch so we don't show
    // it for waveform editor or track chain.
    if (fullscreenToggle_ && fullscreenToggle_->isVisible()) {
        const int btn = controlsArea.getHeight() - 8;
        const int btnX = controlsArea.getRight() - btn;
        const int btnY = controlsArea.getY() + (controlsArea.getHeight() - btn) / 2;
        fullscreenToggle_->setBounds(btnX, btnY, btn, btn);
        controlsArea.removeFromRight(btn + 6);
    }
    controlsArea.removeFromRight(22);

    int x = controlsArea.getRight();
    int y = controlsArea.getY();
    int h = controlsArea.getHeight();
    int vPad = 4;

    // Clip enable/disable power toggle — far right of the control strip,
    // mirroring the track chain header's chain-bypass power.
    if (clipEnabledButton_ && clipEnabledButton_->isVisible()) {
        const int sz = h - 8;
        x -= sz;
        clipEnabledButton_->setBounds(x, y + (h - sz) / 2, sz, sz);
        x -= 8;
    }

    x -= 36;
    snapButton_->setBounds(x, y + vPad, 36, h - vPad * 2);
    x -= 4;
    x -= 36;
    autoGridButton_->setBounds(x, y + vPad, 36, h - vPad * 2);
    x -= 4;
    x -= 64;
    gridDivisionButton_->setBounds(x, y + vPad, 64, h - vPad * 2);
    // ABS/REL toggle: only shown for MIDI editors, so only reserve its slot when
    // visible (otherwise the audio editor would show a gap left of num/den).
    if (timeModeButton_->isVisible()) {
        x -= 4;
        x -= 36;
        timeModeButton_->setBounds(x, y + vPad, 36, h - vPad * 2);
    }

    // Loop toggle sits on the far left of the header, centred in the sidebar
    // column (in every clip editor).
    if (loopButton_ && loopButton_->isVisible()) {
        // Same size as in the v1 toolbar, so the glyph matches the MIDI and audio editors.
        const int sz = edit_toolbar::kButton;
        loopButton_->setBounds(headerBounds.getX() + (SIDEBAR_WIDTH - sz) / 2, y + (h - sz) / 2, sz,
                               sz);
    }
}

void BottomPanel::placeHideButton(juce::Rectangle<int> slot) {
    const bool collapsed = isCollapsed();
    if (collapsed != hideButtonShowsOpen_) {
        hideButtonShowsOpen_ = collapsed;
        hideButton_->updateSvgData(
            collapsed ? BinaryData::bottom_open_svg : BinaryData::bottom_close_svg,
            collapsed ? BinaryData::bottom_open_svgSize : BinaryData::bottom_close_svgSize);
    }
    hideButton_->setTooltip(collapsed ? "Show the bottom panel" : "Hide the bottom panel");
    hideButton_->setBounds(slot.withSizeKeepingCentre(kHideButtonSize, kHideButtonSize));
    hideButton_->setVisible(true);
    hideButton_->toFront(false);
}

bool BottomPanel::usesV1Toolbar() const {
    return showEditorTabs_ || showPropsPanel_ || showChordEditor_;
}

int BottomPanel::headerHeight() const {
    if (const auto* content = getActiveContent();
        content != nullptr && content->preferredHeaderHeight() > 0)
        return content->preferredHeaderHeight();
    return usesV1Toolbar() ? kV1ToolbarHeight : HeaderBar::HEIGHT;
}

void BottomPanel::layoutV1Toolbar(juce::Rectangle<int> headerBounds) {
    using edit_toolbar::Row;
    constexpr int textHeight = 22;
    auto& decor = headerBar_->decor;

    // The chord editor has no note tools or editor tabs, only the grid and clip controls.
    if (showEditorTabs_) {
        Row(decor, headerBounds, headerBounds.getX() + 8, Row::From::Left)
            .openWell()
            .button(*pianoRollTab_)
            .button(*drumGridTab_)
            .closeWell()
            .divider()
            .button(*overlayTracksButton_);

        Row::centred(decor, headerBounds, [&](Row& row) {
            row.item(*toolButtons_, EditToolButtons::kWidth, EditToolButtons::kHeight)
                .divider()
                .button(*bendButton_)
                .divider()
                .item(*keyChip_, 80, kV1Button);
        });
    } else if (chordWheelButton_->isVisible()) {
        Row::centred(decor, headerBounds, [&](Row& row) { row.button(*chordWheelButton_); });
    }

    Row right(decor, headerBounds, headerBounds.getRight() - 8, Row::From::Right);
    if (fullscreenToggle_->isVisible())
        right.button(*fullscreenToggle_).divider();
    right.button(*clipEnabledButton_);
    if (timeModeButton_->isVisible())
        right.space(8).item(*timeModeButton_, 34, textHeight);
    right.divider()
        .openWell()
        .item(*snapButton_, 44, textHeight)
        .item(*autoGridButton_, 44, textHeight)
        .item(*gridDivisionButton_, 52, textHeight)
        .closeWell()
        .divider()
        .button(*loopButton_);
    if (gainEnvelopeButton_->isVisible())
        right.divider().button(*gainEnvelopeButton_);
}

void BottomPanel::layoutV1AudioToolbar(juce::Rectangle<int> headerBounds) {
    using edit_toolbar::Row;
    constexpr int textHeight = 22;
    auto& decor = headerBar_->decor;

    const int nameWidth =
        juce::jmin(clipNameChip_->getPreferredWidth(), headerBounds.getWidth() / 3);
    Row(decor, headerBounds, headerBounds.getX() + 8, Row::From::Left)
        .item(*clipNameChip_, nameWidth, kV1Button);

    for (auto* tools : {envelopeToolButtons_.get(), sampleToolButtons_.get()})
        if (tools->isVisible())
            Row::centred(decor, headerBounds, [&](Row& row) {
                row.item(*tools, EditToolButtons::widthFor(tools->getNumTools()),
                         EditToolButtons::kHeight);
            });

    Row right(decor, headerBounds, headerBounds.getRight() - 8, Row::From::Right);
    if (fullscreenToggle_->isVisible())
        right.button(*fullscreenToggle_).divider();
    right.button(*clipEnabledButton_)
        .divider()
        .openWell()
        .item(*snapButton_, 44, textHeight)
        .item(*autoGridButton_, 44, textHeight)
        .item(*gridDivisionButton_, 52, textHeight)
        .closeWell()
        .divider()
        .button(*loopButton_);
    if (gainEnvelopeButton_->isVisible())
        right.divider().button(*gainEnvelopeButton_);
}

void BottomPanel::setPropsPanelCollapsed(bool collapsed) {
    propsPanelCollapsed_ = collapsed;
    if (auto* waveEditor = dynamic_cast<daw::ui::WaveformEditorContent*>(getActiveContent()))
        waveEditor->setPropertiesPanelOpen(!collapsed);
    resized();
}

void BottomPanel::refreshKeyDisplay() {
    if (keyChip_)
        keyChip_->repaint();
    if (auto* editor = dynamic_cast<daw::ui::MidiEditorContent*>(getActiveContent()))
        editor->songKeyChanged();
}

void BottomPanel::changeListenerCallback(juce::ChangeBroadcaster* source) {
    if (source == &MidiEditorKeyState::getInstance())
        refreshKeyDisplay();
}

void BottomPanel::projectOpened(const ProjectInfo&) {
    refreshKeyDisplay();
}

void BottomPanel::projectClosed() {
    refreshKeyDisplay();
}

void BottomPanel::projectPropertiesChanged() {
    refreshKeyDisplay();
}

void BottomPanel::showKeyChipMenu() {
    const auto key = MidiEditorKeyState::songKey();
    constexpr int kLitId = 1;
    constexpr int kNoKeyId = 2;
    constexpr int kRootIdBase = 100;
    constexpr int kQualityIdBase = 200;

    juce::PopupMenu menu;
    menu.addItem(kLitId, "Highlight scale and fold to key", key.valid(),
                 MidiEditorKeyState::getInstance().isLit());
    menu.addSeparator();
    menu.addItem(kNoKeyId, "No Key", true, !key.valid());
    for (int i = 0; i < static_cast<int>(daw::ui::transport::kKeyRootNames.size()); ++i)
        menu.addItem(kRootIdBase + i,
                     music::NotationSettings::getInstance().formatRoot(
                         daw::ui::transport::kKeyRootNames[static_cast<size_t>(i)]),
                     true, key.root == i);
    menu.addSeparator();
    menu.addItem(kQualityIdBase, "Major", key.valid(), key.valid() && key.quality == 0);
    menu.addItem(kQualityIdBase + 1, "Minor", key.valid(), key.valid() && key.quality == 1);

    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(keyChip_.get()),
                       [key](int result) {
                           auto& projects = ProjectManager::getInstance();
                           auto& keyState = MidiEditorKeyState::getInstance();
                           if (result == kLitId)
                               keyState.setLit(!keyState.isLit());
                           else if (result == kNoKeyId)
                               projects.setKey(-1, key.quality);
                           else if (result >= kQualityIdBase)
                               projects.setKey(key.root, result - kQualityIdBase);
                           else if (result >= kRootIdBase)
                               projects.setKey(result - kRootIdBase, key.quality);
                       });
}

juce::Rectangle<int> BottomPanel::getTabBarBounds() {
    // No tab bar for bottom panel - content is auto-switched based on selection
    return {};
}

juce::Rectangle<int> BottomPanel::getContentBounds() {
    auto bounds = getLocalBounds();
    // Reserve header space
    if (shouldShowHeaderFor(getActiveContent())) {
        bounds.removeFromTop(headerHeight());
    }
    // Reserve space for properties side panel + resize handle when expanded,
    // or a small strip for the collapse button when collapsed
    if (showPropsPanel_ && !propsPanelCollapsed_) {
        bounds.removeFromRight(propsPanelWidth_ + RESIZE_HANDLE_SIZE);
    }
    // Reserve space for chord analysis side panel
    if (showChordPanel_ && !chordPanelCollapsed_) {
        bounds.removeFromRight(chordPanelWidth_ + RESIZE_HANDLE_SIZE);
    } else if (showChordPanel_ && chordPanelCollapsed_) {
        bounds.removeFromRight(28);
    }
    // Reserve space for the post-FX side panel when it is shown
    if (showPostFxPanel_) {
        bounds.removeFromRight(effectivePostFxWidth() + RESIZE_HANDLE_SIZE);
    }
    if (showTimeBendPanel_) {
        bounds.removeFromRight(
            juce::jlimit(TIMEBEND_MIN_WIDTH, TIMEBEND_MAX_WIDTH, timeBendPanelWidth_) +
            RESIZE_HANDLE_SIZE);
    }
    return bounds;
}

void BottomPanel::showDrumGridTabContextMenu(juce::Point<int> screenPos) {
    auto& clipManager = ClipManager::getInstance();
    auto selectedClip = clipManager.getSelectedClip();
    const auto* clip =
        (selectedClip != INVALID_CLIP_ID) ? clipManager.getClip(selectedClip) : nullptr;

    juce::PopupMenu menu;
    const auto* instrument = (clip != nullptr)
                                 ? TrackManager::getInstance().getPrimaryInstrument(clip->trackId)
                                 : nullptr;

    if (instrument == nullptr) {
        menu.addItem(0, "No instrument plugin on this track", false, false);
    } else {
        auto& prefs = magda::PluginPreferences::getInstance();
        const auto identifier = magda::PluginPreferences::identifierForDevice(*instrument);
        const bool prefersGrid = prefs.prefersDrumGrid(identifier);
        menu.addItem(1, "Use Drum Grid by default for " + instrument->name, true, prefersGrid);
    }

    const juce::String identifier = (instrument != nullptr)
                                        ? magda::PluginPreferences::identifierForDevice(*instrument)
                                        : juce::String();
    auto rect = juce::Rectangle<int>(screenPos.x, screenPos.y, 1, 1);
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetScreenArea(rect),
                       [identifier](int result) {
                           if (result != 1 || identifier.isEmpty())
                               return;
                           auto& prefs = magda::PluginPreferences::getInstance();
                           prefs.setPrefersDrumGrid(identifier, !prefs.prefersDrumGrid(identifier));
                       });
}

void BottomPanel::onEditorTabChanged(int tabIndex) {
    if (updatingTabs_)
        return;

    lastEditorTabChoice_ = tabIndex;

    // Update icon active states
    pianoRollTab_->setActive(tabIndex == 0);
    drumGridTab_->setActive(tabIndex == 1);

    auto targetType = (tabIndex == 1) ? daw::ui::PanelContentType::DrumGridClipView
                                      : daw::ui::PanelContentType::PianoRoll;
    daw::ui::PanelController::getInstance().setActiveTabByType(daw::ui::PanelLocation::Bottom,
                                                               targetType);

    // Apply time mode to the newly active content and sync grid controls
    applyTimeModeToContent();
    syncGridControlsFromContent();
}

void BottomPanel::applyTimeModeToContent() {
    auto* content = getActiveContent();
    if (!content) {
        timeModeButton_->setVisible(false);
        return;
    }

    // ABS/REL toggle policy:
    //   - Waveform editor is always source-relative and does not expose the toggle.
    //   - Session-view clips never expose the toggle (session is always relative — there is no
    //     arrangement timeline to be absolute against). The button is hidden, not just disabled.
    //   - Looped arrangement clips force relative mode but keep the button visible-but-disabled
    //     so the user can see the constraint.
    //   - Other arrangement clips: button visible and enabled.
    ClipId activeClipId = INVALID_CLIP_ID;
    const bool isWaveformEditor = dynamic_cast<daw::ui::WaveformEditorContent*>(content) != nullptr;
    const bool isMidiEditor = dynamic_cast<daw::ui::MidiEditorContent*>(content) != nullptr;
    if (!isMidiEditor && !isWaveformEditor) {
        timeModeButton_->setVisible(false);
        return;
    }

    if (auto* midiEditor = dynamic_cast<daw::ui::MidiEditorContent*>(content))
        activeClipId = midiEditor->getEditingClipId();
    else if (auto* waveEditor = dynamic_cast<daw::ui::WaveformEditorContent*>(content))
        activeClipId = waveEditor->getEditingClipId();

    const ClipInfo* clip = (activeClipId != INVALID_CLIP_ID)
                               ? ClipManager::getInstance().getClip(activeClipId)
                               : nullptr;
    const bool isSession = clip && clip->view == ClipView::Session;
    const bool forceRelative = isWaveformEditor || (clip && (isSession || clip->loopEnabled));
    const bool targetRelative = forceRelative ? true : relativeTimeMode_;

    if (forceRelative)
        relativeTimeMode_ = true;

    if (auto* pianoRoll = dynamic_cast<daw::ui::PianoRollContent*>(content)) {
        pianoRoll->setRelativeTimeMode(targetRelative);
    } else if (auto* drumGrid = dynamic_cast<daw::ui::DrumGridClipContent*>(content)) {
        drumGrid->setRelativeTimeMode(targetRelative);
    } else if (auto* waveEditor = dynamic_cast<daw::ui::WaveformEditorContent*>(content)) {
        waveEditor->setRelativeTimeMode(targetRelative);
    }

    timeModeButton_->setButtonText(relativeTimeMode_ ? "REL" : "ABS");
    timeModeButton_->setToggleState(relativeTimeMode_, juce::dontSendNotification);

    timeModeButton_->setVisible(shouldShowHeaderFor(content) && !isWaveformEditor && !isSession);
    timeModeButton_->setEnabled(!forceRelative);
    timeModeButton_->setAlpha(forceRelative ? 0.4f : 1.0f);
}

void BottomPanel::syncGridControlsFromContent() {
    auto* content = getActiveContent();
    auto* midiEditor = dynamic_cast<daw::ui::MidiEditorContent*>(content);
    if (midiEditor && midiEditor->getEditingClipId() != INVALID_CLIP_ID) {
        // Read grid state from the clip
        const auto* clip = ClipManager::getInstance().getClip(midiEditor->getEditingClipId());
        if (clip) {
            isAutoGrid_ = clip->gridAutoGrid;
            gridNumerator_ = clip->gridNumerator;
            gridDenominator_ = clip->gridDenominator;
            if (isAutoGrid_) {
                // The clip stores the manual division; Auto uses the editor's
                // current zoom-dependent resolution.
                gridNumerator_ = 1;
                gridDenominator_ = std::max(
                    1, static_cast<int>(std::round(4.0 / midiEditor->getGridResolutionBeats())));
            }
            isSnapEnabled_ = clip->gridSnapEnabled;
        }
    } else if (auto* waveEditor = dynamic_cast<daw::ui::WaveformEditorContent*>(content)) {
        if (const auto* clip = ClipManager::getInstance().getClip(waveEditor->getEditingClipId())) {
            isAutoGrid_ = clip->gridAutoGrid;
            gridNumerator_ = clip->gridNumerator;
            gridDenominator_ = clip->gridDenominator;
            if (isAutoGrid_ && waveEditor->getGridResolutionBeats() > 0.0) {
                gridNumerator_ = 1;
                gridDenominator_ = std::max(
                    1, static_cast<int>(std::round(4.0 / waveEditor->getGridResolutionBeats())));
            }
            isSnapEnabled_ = clip->gridSnapEnabled;
        }
    } else {
        // Read from arrangement (timeline state)
        syncGridStateFromTimeline();
    }

    // Update UI controls
    autoGridButton_->setToggleState(isAutoGrid_, juce::dontSendNotification);
    if (!gridNumeratorLabel_->isDragging())
        gridNumeratorLabel_->setValue(static_cast<double>(gridNumerator_),
                                      juce::dontSendNotification);
    if (!gridDenominatorLabel_->isDragging())
        gridDenominatorLabel_->setValue(static_cast<double>(gridDenominator_),
                                        juce::dontSendNotification);
    snapButton_->setToggleState(isSnapEnabled_, juce::dontSendNotification);

    gridNumeratorLabel_->setEnabled(!isAutoGrid_);
    gridDenominatorLabel_->setEnabled(!isAutoGrid_);
    gridNumeratorLabel_->setAlpha(isAutoGrid_ ? 0.6f : 1.0f);
    gridDenominatorLabel_->setAlpha(isAutoGrid_ ? 0.6f : 1.0f);
    gridSlashLabel_->setAlpha(isAutoGrid_ ? 0.6f : 1.0f);
    updateGridDivisionFace();
}

void BottomPanel::updateGridDivisionFace() {
    if (!gridDivisionButton_)
        return;
    gridDivisionButton_->setDivision(gridNumerator_, gridDenominator_);
    gridDivisionButton_->setEnabled(!isAutoGrid_);
    gridDivisionButton_->setAlpha(isAutoGrid_ ? 0.8f : 1.0f);
}

void BottomPanel::setGridDivisionFromPicker(int numerator, int denominator) {
    const auto [num, den] = magda::grid::normaliseFraction(numerator, denominator);
    gridNumerator_ = num;
    gridDenominator_ = den;
    gridNumeratorLabel_->setValue(num, juce::dontSendNotification);
    gridDenominatorLabel_->setValue(den, juce::dontSendNotification);
    updateGridDivisionFace();
    sendGridToActiveEditor();
}

void BottomPanel::sendGridToActiveEditor() {
    auto* content = getActiveContent();
    if (auto* midiEditor = dynamic_cast<daw::ui::MidiEditorContent*>(content);
        midiEditor && midiEditor->getEditingClipId() != INVALID_CLIP_ID) {
        midiEditor->setGridSettingsFromUI(isAutoGrid_, gridNumerator_, gridDenominator_);
    } else if (auto* waveEditor = dynamic_cast<daw::ui::WaveformEditorContent*>(content)) {
        waveEditor->setGridSettingsFromUI(isAutoGrid_, gridNumerator_, gridDenominator_);
    } else if (auto* controller = TimelineController::getCurrent()) {
        controller->dispatch(SetGridQuantizeEvent{isAutoGrid_, gridNumerator_, gridDenominator_});
    }
}

void BottomPanel::syncGridStateFromTimeline() {
    if (auto* controller = TimelineController::getCurrent()) {
        const auto& state = controller->getState();
        const auto& gq = state.display.gridQuantize;
        isAutoGrid_ = gq.autoGrid;
        gridNumerator_ = gq.numerator;
        gridDenominator_ = gq.denominator;
        isSnapEnabled_ = state.display.snapEnabled;
    }
}

// =============================================================================
// Plugin Drag-and-Drop Implementation (DragAndDropTarget)
// =============================================================================

bool BottomPanel::isInterestedInDragSource(const SourceDetails& details) {
    if (auto* obj = details.description.getDynamicObject()) {
        return obj->getProperty("type").toString() == "plugin";
    }
    return false;
}

void BottomPanel::itemDragEnter(const SourceDetails& /*details*/) {
    showPluginDropOverlay_ = true;
    repaint();
}

void BottomPanel::itemDragExit(const SourceDetails& /*details*/) {
    showPluginDropOverlay_ = false;
    repaint();
}

void BottomPanel::itemDropped(const SourceDetails& details) {
    showPluginDropOverlay_ = false;
    repaint();

    if (auto* obj = details.description.getDynamicObject()) {
        auto device = TrackManager::deviceInfoFromPluginObject(*obj);
        TrackType trackType = TrackType::Media;
        juce::String pluginName = obj->getProperty("name").toString();
        auto cmd = std::make_unique<CreateTrackWithDeviceCommand>(pluginName, trackType, device);
        UndoManager::getInstance().executeCommand(std::move(cmd));
        // trackSelectionChanged listener will trigger updateContentBasedOnSelection()
        // which shows TrackChainContent with the new plugin
    }
}

}  // namespace magda
