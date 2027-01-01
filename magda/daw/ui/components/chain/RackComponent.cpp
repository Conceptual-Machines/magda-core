// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "RackComponent.hpp"

#include <BinaryData.h>

#include <algorithm>
#include <array>
#include <functional>
#include <optional>
#include <ranges>

#include "ChainNodeDeletion.hpp"
#include "ChainNodePathDrag.hpp"
#include "ChainPanel.hpp"
#include "ChainRowComponent.hpp"
#include "PluginDrop.hpp"
#include "audio/DeviceMeters.hpp"
#include "core/ChainWalk.hpp"
#include "core/Config.hpp"
#include "core/PresetManager.hpp"
#include "core/RackChannels.hpp"
#include "core/RackVariations.hpp"
#include "core/RangesHelpers.hpp"
#include "core/TrackCommands.hpp"
#include "core/UndoManager.hpp"
#include "engine/AudioEngine.hpp"
#include "layout/NodeHeaderStyles.hpp"
#include "ui/components/common/InternalFileDrag.hpp"
#include "ui/components/common/MagdaAlertWindow.hpp"
#include "ui/components/common/PresetFileChooser.hpp"
#include "ui/themes/ActiveTheme.hpp"
#include "ui/themes/FontManager.hpp"

namespace magda::daw::ui {

/**
 * @brief The chain list, as a drop target: over a chain a drop joins the end of that chain, and
 *        over the empty space below the chains it makes a new chain holding it.
 *
 * It takes the mouse so a drop over empty space finds it, and hands every click on to the rack.
 */
class RackComponent::ChainListDropArea : public juce::Component,
                                         public juce::DragAndDropTarget,
                                         public juce::FileDragAndDropTarget {
  public:
    explicit ChainListDropArea(RackComponent& owner) : owner_(owner) {}

    void paintOverChildren(juce::Graphics& g) override {
        if (!hovering_)
            return;
        const auto* row = rowAt(hoverPoint_);
        if (row == nullptr && owner_.multiband_)
            return;
        const auto target = row != nullptr ? row->getBounds() : owner_.addChainButton_.getBounds();
        g.setColour(ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY));
        g.drawRoundedRectangle(target.toFloat().reduced(1.0f), 4.0f, 2.0f);
    }

    // Clicks belong to the rack: selecting it, its chain tabs, dragging it.
    void mouseDown(const juce::MouseEvent& e) override {
        owner_.mouseDown(e.getEventRelativeTo(&owner_));
    }
    void mouseDrag(const juce::MouseEvent& e) override {
        owner_.mouseDrag(e.getEventRelativeTo(&owner_));
    }
    void mouseUp(const juce::MouseEvent& e) override {
        owner_.mouseUp(e.getEventRelativeTo(&owner_));
    }
    void mouseMove(const juce::MouseEvent& e) override {
        owner_.mouseMove(e.getEventRelativeTo(&owner_));
    }
    void mouseDoubleClick(const juce::MouseEvent& e) override {
        owner_.mouseDoubleClick(e.getEventRelativeTo(&owner_));
    }
    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override {
        owner_.mouseWheelMove(e.getEventRelativeTo(&owner_), wheel);
    }

    bool isInterestedInDragSource(const SourceDetails& details) override {
        const auto* obj = details.description.getDynamicObject();
        if (obj == nullptr)
            return false;
        const auto type = obj->getProperty("type").toString();
        if (type == "files")
            return std::ranges::any_of(magda::dnd::filesDragPaths(details.description),
                                       isChainDroppableFile);
        if (type == "chainElement" || type == "chainElements")
            return std::ranges::none_of(readChainNodePathsFromDragInfo(*obj),
                                        [this](const auto& path) { return holdsThisRack(path); });
        return type == "plugin";
    }
    void itemDragEnter(const SourceDetails& details) override {
        hover(details.localPosition);
    }
    void itemDragMove(const SourceDetails& details) override {
        hover(details.localPosition);
    }
    void itemDragExit(const SourceDetails&) override {
        endHover();
    }
    void itemDropped(const SourceDetails& details) override {
        const auto* obj = details.description.getDynamicObject();
        if (obj == nullptr)
            return;
        const auto type = obj->getProperty("type").toString();
        Payload payload;
        if (type == "files") {
            payload.files = magda::dnd::filesDragPaths(details.description);
        } else if (type == "chainElement" || type == "chainElements") {
            payload.elements = readChainNodePathsFromDragInfo(*obj);
        } else if (type == "plugin") {
            payload.device = deviceInfoFromPluginDrag(*obj);
        } else {
            return;
        }
        drop(details.localPosition, std::move(payload));
    }

    bool isInterestedInFileDrag(const juce::StringArray& files) override {
        return std::ranges::any_of(files, isChainDroppableFile);
    }
    void fileDragEnter(const juce::StringArray&, int x, int y) override {
        hover({x, y});
    }
    void fileDragMove(const juce::StringArray&, int x, int y) override {
        hover({x, y});
    }
    void fileDragExit(const juce::StringArray&) override {
        endHover();
    }
    void filesDropped(const juce::StringArray& files, int x, int y) override {
        drop({x, y}, Payload{.files = files});
    }

  private:
    struct Payload {
        juce::StringArray files;
        std::vector<magda::ChainNodePath> elements;
        std::optional<magda::DeviceInfo> device;
    };

    const ChainRowComponent* rowAt(juce::Point<int> point) const {
        for (const auto& row : owner_.chainRows_)
            if (row->getBounds().contains(point))
                return row.get();
        return nullptr;
    }

    // A rack cannot be dropped into itself, nor into a rack inside it.
    bool holdsThisRack(const magda::ChainNodePath& source) const {
        const auto& rack = owner_.rackPath_;
        return source.trackId == rack.trackId && source.steps.size() <= rack.steps.size() &&
               std::equal(source.steps.begin(), source.steps.end(), rack.steps.begin());
    }

    void hover(juce::Point<int> point) {
        hovering_ = true;
        hoverPoint_ = point;
        repaint();
    }
    void endHover() {
        hovering_ = false;
        repaint();
    }

    // Runs after the drop returns: the edit rebuilds the rack this belongs to.
    void drop(juce::Point<int> point, Payload payload) {
        endHover();
        const auto* row = rowAt(point);
        if (row == nullptr && owner_.multiband_)
            return;
        const auto chainId = row != nullptr ? row->getChainId() : magda::INVALID_CHAIN_ID;
        juce::MessageManager::callAsync(
            [rackPath = owner_.rackPath_, chainId, payload = std::move(payload)]() {
                auto& undo = magda::UndoManager::getInstance();
                if (chainId != magda::INVALID_CHAIN_ID) {
                    fill(rackPath.withChain(chainId), payload);
                    return;
                }
                // One undo step, and no empty chain left behind when nothing went in.
                undo.beginCompoundOperation("Add Chain");
                auto add = std::make_unique<magda::AddChainByPathCommand>(rackPath, "");
                auto* added = add.get();
                if (!undo.executeCommand(std::move(add)) ||
                    !fill(rackPath.withChain(added->getCreatedChainId()), payload))
                    undo.rollbackCompoundOperation();
                undo.endCompoundOperation();
            });
    }

    // Everything the drop carries, at the end of the chain. False when nothing went in.
    static bool fill(const magda::ChainNodePath& chainPath, const Payload& payload) {
        auto& tm = magda::TrackManager::getInstance();
        const auto* chain = tm.getChainByPath(chainPath);
        if (chain == nullptr)
            return false;
        const auto end = static_cast<int>(chain->elements.size());
        auto& undo = magda::UndoManager::getInstance();
        if (payload.device.has_value())
            return !warnIfDeviceRefused(chainPath, *payload.device) &&
                   undo.executeCommand(std::make_unique<magda::AddDeviceByPathCommand>(
                       chainPath, *payload.device, end));
        if (!payload.elements.empty())
            return undo.executeCommand(std::make_unique<magda::MoveChainElementsCommand>(
                payload.elements, chainPath, end));
        return dropFilesIntoChain(payload.files, chainPath, end) > 0;
    }

    RackComponent& owner_;
    bool hovering_ = false;
    juce::Point<int> hoverPoint_;
};

// Constructor for top-level rack (in track)
RackComponent::RackComponent(magda::TrackId trackId, const magda::RackInfo& rack)
    : rackPath_(magda::ChainNodePath::rack(trackId, rack.id)), trackId_(trackId), rackId_(rack.id) {
    initializeCommon(rack);
}

// Constructor for nested rack (in chain) - with full path context
RackComponent::RackComponent(const magda::ChainNodePath& rackPath, const magda::RackInfo& rack)
    : rackPath_(rackPath), trackId_(rackPath.trackId), rackId_(rack.id) {
    initializeCommon(rack);
}

void RackComponent::initializeCommon(const magda::RackInfo& rack) {
    // Set up base class with path for selection
    setNodePath(rackPath_);
    setNodeName(rack.name);
    setBypassed(rack.bypassed);

    // Restore panel visibility from rack state
    modPanelVisible_ = rack.modPanelOpen;
    paramPanelVisible_ = rack.paramPanelOpen;

    onCollapsedChanged = [this](bool collapsed) {
        if (auto* rackInfo = magda::TrackManager::getInstance().getRackByPath(rackPath_))
            rackInfo->expanded = !collapsed;
        styleShellControls();
    };

    onBypassChanged = [this](bool bypassed) {
        magda::TrackManager::getInstance().setRackBypassedByPath(rackPath_, bypassed);
    };

    onModPanelToggled = [this](bool visible) {
        if (auto* rackInfo = magda::TrackManager::getInstance().getRackByPath(rackPath_)) {
            rackInfo->modPanelOpen = visible;
        }
        if (modButton_) {
            modButton_->setToggleState(visible, juce::dontSendNotification);
            modButton_->setActive(visible);
        }
        childLayoutChanged();
    };

    onParamPanelToggled = [this](bool visible) {
        if (auto* rackInfo = magda::TrackManager::getInstance().getRackByPath(rackPath_)) {
            rackInfo->paramPanelOpen = visible;
        }
        if (macroButton_) {
            macroButton_->setToggleState(visible, juce::dontSendNotification);
            macroButton_->setActive(visible);
        }
        childLayoutChanged();
    };

    // === HEADER EXTRA CONTROLS ===

    modButton_ = std::make_unique<magda::SvgButton>("Mod", BinaryData::iconmodsboldm_svg,
                                                    BinaryData::iconmodsboldm_svgSize);
    modButton_->setTooltip("Modulators");
    modButton_->setToggleState(modPanelVisible_, juce::dontSendNotification);
    modButton_->setActive(modPanelVisible_);
    modButton_->onClick = [this]() {
        modButton_->setActive(modButton_->getToggleState());
        setModPanelVisible(modButton_->getToggleState());
    };
    addAndMakeVisible(*modButton_);

    macroButton_ =
        std::make_unique<magda::SvgButton>("Macro", BinaryData::knob_svg, BinaryData::knob_svgSize);
    macroButton_->setTooltip("Macros");
    macroButton_->setToggleState(paramPanelVisible_, juce::dontSendNotification);
    macroButton_->setActive(paramPanelVisible_);
    macroButton_->onClick = [this]() {
        macroButton_->setActive(macroButton_->getToggleState());
        setParamPanelVisible(macroButton_->getToggleState());
    };
    addAndMakeVisible(*macroButton_);

    presetSelector_ =
        std::make_unique<PresetSelector>(getHeaderButtonSize().y, getHeaderButtonSize().x);
    presetSelector_->onOpenMenu = [this]() { showPresetMenu(); };
    presetSelector_->onSave = [this]() { showSaveRackPresetDialog(); };
    addAndMakeVisible(*presetSelector_);

    // Gain slider — vertical, overlaid on the level meter strip in the
    // content area. Same pattern (and LookAndFeel) as DeviceSlotComponent so
    // the visual reads consistently.
    addAndMakeVisible(levelMeter_);
    gainSlider_ = std::make_unique<node_header::GainSliderWithMeterTooltip>(
        juce::Slider::LinearVertical, juce::Slider::NoTextBox, levelMeter_);
    gainSlider_->setRange(-60.0, 6.0, 0.1);
    gainSlider_->setValue(rack.volume, juce::dontSendNotification);
    gainSlider_->setTooltip("Rack Gain (dB)");
    gainSlider_->setLookAndFeel(&node_header::FlatGainSliderLookAndFeel::getInstance());
    gainSlider_->setColour(juce::Slider::backgroundColourId, juce::Colours::transparentBlack);
    gainSlider_->setColour(juce::Slider::trackColourId, juce::Colours::transparentBlack);
    // Without this, a click anywhere on the strip jumps the thumb to the
    // cursor before the double-click handler runs, so resetting to 0 dB looks
    // like the thumb darts twice. Disabling it makes the first click a no-op
    // and the double-click goes straight to unity.
    gainSlider_->setSliderSnapsToMousePosition(false);
    gainSlider_->setDoubleClickReturnValue(true, 0.0);
    gainSlider_->onValueChange = [this]() {
        magda::TrackManager::getInstance().setRackVolume(
            rackPath_, static_cast<float>(gainSlider_->getValue()));
    };
    addAndMakeVisible(*gainSlider_);

    listToggle_ = std::make_unique<magda::SvgButton>("ChainList", BinaryData::iconpadpanelboldm_svg,
                                                     BinaryData::iconpadpanelboldm_svgSize);
    listToggle_->setTooltip("Show the chain list");
    listToggle_->onClick = [this]() { toggleListView(false); };
    addChildComponent(*listToggle_);
    chainToggle_ = std::make_unique<magda::SvgButton>("Chain", BinaryData::iconpadchainboldm_svg,
                                                      BinaryData::iconpadchainboldm_svgSize);
    chainToggle_->setTooltip("Show the selected chain");
    chainToggle_->onClick = [this]() { toggleChainView(); };
    addChildComponent(*chainToggle_);
    faceplateToggle_ = std::make_unique<magda::SvgButton>("Faceplate", BinaryData::mbfaceplate_svg,
                                                          BinaryData::mbfaceplate_svgSize);
    faceplateToggle_->setTooltip("Show the faceplate");
    faceplateToggle_->onClick = [this]() { toggleListView(true); };
    addChildComponent(*faceplateToggle_);
    multichannelToggle_ = std::make_unique<magda::SvgButton>("Multichannel", BinaryData::lanes_svg,
                                                             BinaryData::lanes_svgSize);
    multichannelToggle_->setTooltip(
        "Multichannel: each chain is a channel with its own notes in the piano roll");
    multichannelToggle_->onClick = [this]() { setMultichannel(!multichannel_); };
    addChildComponent(*multichannelToggle_);

    chainRowsContainer_ = std::make_unique<ChainListDropArea>(*this);
    addChainButton_.setTooltip("Add a chain to this rack");
    addChainButton_.onClick = [this]() { onAddChainClicked(); };
    chainRowsContainer_->addAndMakeVisible(addChainButton_);

    // Viewport for chain rows
    chainViewport_.setViewedComponent(chainRowsContainer_.get(), false);
    chainViewport_.setScrollBarsShown(true, false);  // Vertical only
    chainViewport_.setScrollBarThickness(6);
    // Allow clicks on empty areas to pass through to parent for selection
    chainViewport_.setInterceptsMouseClicks(false, true);
    addAndMakeVisible(chainViewport_);

    variationKeys_ = std::make_unique<RackVariationKeysRow>(rackPath_);
    variationRules_ = std::make_unique<RackVariationRulesRow>(rackPath_);
    variationBar_.onScroll = [this](int first) {
        for (auto& row : chainRows_) {
            row->variationCells().setFirst(first);
            row->repaint();
        }
        if (const auto* rack = magda::TrackManager::getInstance().getRackByPath(rackPath_);
            rack != nullptr && !chainRows_.empty())
            variationKeys_->update(*rack, chainRows_.front()->variationCells());
    };
    addChildComponent(*variationKeys_);
    addChildComponent(*variationRules_);
    addChildComponent(variationBar_);

    // Create chain panel (initially hidden)
    chainPanel_ = std::make_unique<ChainPanel>();
    chainPanel_->onClose = [this]() { hideChainPanel(); };
    chainPanel_->onDeviceSelected = [this](magda::DeviceId deviceId) {
        // Forward device selection to parent
        if (onDeviceSelected) {
            onDeviceSelected(deviceId);
        }
    };
    // IMPORTANT: Hook into ChainPanel's layout changes to propagate size changes upward.
    // When nested racks expand, this ensures the size request propagates all the way
    // up to TrackChainContent rather than just calling resized() on this RackComponent.
    chainPanel_->onLayoutChanged = [this]() { childLayoutChanged(); };
    addChildComponent(*chainPanel_);

    // Initialize mods/macros panels from base class
    initializeModsMacrosPanels();
    styleShellControls();

    selector_ = std::make_unique<ChainSelectorControl>(rackPath_);
    selector_->onModulatedValue = [this](std::optional<float> value) {
        for (auto& row : chainRows_)
            row->setModulatedSelector(value);
    };
    selector_->onValueChange = [this]() {
        magda::TrackManager::getInstance().setRackChainSelector(
            rackPath_, static_cast<float>(selector_->getValue()));
    };
    selector_->setTooltip("Chain select");
    addChildComponent(*selector_);

    // After every part the rack lays out exists: a view change lays the rack out.
    viewHost_ = std::make_unique<magda::RackViewHost>(rackPath_, [this] { syncExtensionViews(); });
    syncExtensionViews();

    // Build chain rows
    updateFromRack(rack);

    // Restore collapsed state AFTER all child components are created, because
    // setCollapsed triggers resized() → resizedCollapsed() which lays out
    // macroButton_ / modButton_. Calling it earlier (when those are still
    // null) crashes inside Component::setBounds with a null `this`. Same
    // pattern DeviceSlotComponent uses. The model field is the single source
    // of truth — TrackChainContent's save/restore-state map skips racks so a
    // freshly-loaded preset's `expanded` value isn't shadowed.
    setCollapsed(!rack.expanded);

    // Start meter polling timer (~30 FPS)
    startTimerHz(30);
}

RackComponent::~RackComponent() {
    stopTimer();
}

void RackComponent::timerCallback() {
    auto* audioEngine = magda::TrackManager::getInstance().getAudioEngine();
    if (!audioEngine)
        return;

    if (midiLed_.update(audioEngine->deviceMeters().rackMidiOut(rackId_), true))
        repaint(shellRows_.midiLed.expanded(4));

    // The engine's own meters (#2570).
    magda::DeviceMeters::Levels levels;
    if (audioEngine->deviceMeters().rackPeak(rackId_, levels))
        levelMeter_.setLevels(levels);

    if (variationKeys_->isVisible())
        variationKeys_->setPicked(audioEngine->deviceMeters().rackVariation(rackId_));
}

void RackComponent::syncExtensionViews() {
    if (viewHost_ == nullptr)
        return;
    const auto& views = viewHost_->views();
    // A show or hide keeps the toggles: rebuilding them would delete the one being clicked.
    const bool same =
        viewToggles_.size() == views.size() &&
        std::ranges::equal(viewToggles_, views, [](const auto& toggle, const auto& p) {
            return toggle->getName() == p.id;
        });
    // A registration made again under the same id brings new components.
    for (const auto& placed : views)
        if (placed.component->getParentComponent() != this)
            addChildComponent(*placed.component);
    if (same) {
        for (std::size_t i = 0; i < views.size(); ++i)
            viewToggles_[i]->setToggleState(views[i].shown, juce::dontSendNotification);
        if (!views.empty())
            childLayoutChanged();
        return;
    }
    viewToggles_.clear();
    for (const auto& placed : views) {
        const auto& icon = placed.view.iconSvg;
        auto toggle =
            icon.isNotEmpty()
                ? std::make_unique<magda::SvgButton>(placed.id, icon.toRawUTF8(),
                                                     icon.getNumBytesAsUTF8())
                : std::make_unique<magda::SvgButton>(placed.id, BinaryData::mbfaceplate_svg,
                                                     BinaryData::mbfaceplate_svgSize);
        toggle->setTooltip("Show " + placed.view.name);
        toggle->setToggleState(placed.shown, juce::dontSendNotification);
        toggle->onClick = [this, id = placed.id] {
            for (const auto& view : viewHost_->views())
                if (view.id == id)
                    viewHost_->setShown(id, !view.shown);
        };
        addChildComponent(*toggle);
        viewToggles_.push_back(std::move(toggle));
    }
    styleShellControls();
    childLayoutChanged();
}

void RackComponent::toggleListView(bool faceplate) {
    auto& shown = faceplate ? faceplateShown_ : bandsShown_;
    const auto& other = faceplate ? bandsShown_ : faceplateShown_;
    // A multiband rack always shows one of its bands and its faceplate.
    if (!(multiband_ && shown && !other))
        shown = !shown;
    listToggle_->setToggleState(bandsShown_, juce::dontSendNotification);
    faceplateToggle_->setToggleState(faceplateShown_, juce::dontSendNotification);
    if (auto* rack = magda::TrackManager::getInstance().getRackByPath(rackPath_)) {
        rack->faceplateShown = faceplateShown_;
        rack->bandsShown = bandsShown_;
    }
    childLayoutChanged();
}

void RackComponent::toggleChainView() {
    chainShown_ = !chainShown_;
    chainToggle_->setToggleState(chainShown_, juce::dontSendNotification);
    if (auto* rack = magda::TrackManager::getInstance().getRackByPath(rackPath_))
        rack->chainShown = chainShown_;
    if (chainShown_ && selectedChainId_ != magda::INVALID_CHAIN_ID)
        showChainPanel(selectedChainId_);
    childLayoutChanged();
}

void RackComponent::mouseDown(const juce::MouseEvent& e) {
    if (e.mods.isPopupMenu() && !collapsed_ && chainTabsArea_.contains(e.getPosition())) {
        showChainTabsMenu();
        return;
    }
    if (e.mods.isPopupMenu()) {
        showContextMenu();
        return;
    }
    if (!collapsed_ && chainTabsArea_.contains(e.getPosition())) {
        for (const auto view : shownChainViews())
            if (chainTabBounds(view).contains(e.getPosition()))
                setChainView(view);
        return;
    }
    // Let the base class handle selection - it will call selectChainNode in mouseUp
    NodeComponent::mouseDown(e);
}

namespace {

constexpr std::array<std::pair<RackComponent::ChainView, int>, 6> kChainTabBits{{
    {RackComponent::ChainView::Mix, magda::chain_tabs::Mix},
    {RackComponent::ChainView::Key, magda::chain_tabs::Key},
    {RackComponent::ChainView::Velocity, magda::chain_tabs::Velocity},
    {RackComponent::ChainView::Variation, magda::chain_tabs::Variation},
    {RackComponent::ChainView::Fade, magda::chain_tabs::Fade},
    {RackComponent::ChainView::Time, magda::chain_tabs::Time},
}};

const char* chainTabName(RackComponent::ChainView view) {
    using View = RackComponent::ChainView;
    return view == View::Mix         ? "MIX"
           : view == View::Key       ? "KEY"
           : view == View::Velocity  ? "VEL"
           : view == View::Variation ? "VAR"
           : view == View::Fade      ? "FADE"
                                     : "TIME";
}

/// MIX and FADE for every rack; the note tabs where a chain holds something that takes notes.
int defaultChainTabs(const magda::RackInfo& rack, const magda::ChainNodePath& rackPath) {
    using namespace magda::chain_tabs;
    for (const auto& chain : rack.chains)
        if (magda::chain_walk::findDevice(
                chain.elements, rackPath.withChain(chain.id), magda::chain_walk::Pads::Skip,
                [](const magda::DeviceInfo& device, const magda::ChainNodePath&) {
                    return device.consumesMidi();
                }) != nullptr)
            return All;
    return Mix | Fade;
}

}  // namespace

bool RackComponent::hasChainView(ChainView view) const {
    if (view == ChainView::Key)
        return !getNodePath().isPadOwned();
    return view != ChainView::Variation || !multichannel_;
}

std::vector<RackComponent::ChainView> RackComponent::shownChainViews() const {
    std::vector<ChainView> views;
    for (const auto& [view, bit] : kChainTabBits)
        if ((chainTabs_ & bit) != 0 && hasChainView(view))
            views.push_back(view);
    if (views.empty())
        views.push_back(ChainView::Mix);
    return views;
}

void RackComponent::syncChainTabs(const magda::RackInfo& rack) {
    chainTabs_ = rack.chainTabs >= 0 ? rack.chainTabs : defaultChainTabs(rack, rackPath_);
}

void RackComponent::showChainTabsMenu() {
    juce::PopupMenu menu;
    for (const auto& [view, bit] : kChainTabBits) {
        if (!hasChainView(view))
            continue;
        const auto views = shownChainViews();
        const bool shown = (chainTabs_ & bit) != 0;
        // The last ticked tab stays: the list always shows one.
        const bool last = shown && views.size() == 1;
        menu.addItem(juce::PopupMenu::Item(chainTabName(view))
                         .setID(bit)
                         .setTicked(shown)
                         .setEnabled(!last));
    }
    menu.showMenuAsync(
        juce::PopupMenu::Options(),
        [safe = juce::Component::SafePointer<RackComponent>(this)](int bit) {
            if (safe == nullptr || bit <= 0)
                return;
            safe->chainTabs_ ^= bit;
            if (auto* rack = magda::TrackManager::getInstance().getRackByPath(safe->rackPath_))
                rack->chainTabs = safe->chainTabs_;
            safe->resized();
            safe->repaint();
        });
}

juce::Rectangle<int> RackComponent::chainTabBounds(ChainView view) const {
    const auto views = shownChainViews();
    const int width = chainTabsArea_.getWidth() / static_cast<int>(views.size());
    const auto index = static_cast<int>(std::ranges::find(views, view) - views.begin());
    return chainTabsArea_.withWidth(width).translated(width * index, 0);
}

void RackComponent::setChainView(ChainView view) {
    if (view == chainView_)
        return;
    chainView_ = view;
    resized();
    repaint();
}

void RackComponent::mouseWheelMove(const juce::MouseEvent& e,
                                   const juce::MouseWheelDetails& wheel) {
    NodeComponent::mouseWheelMove(e, wheel);
}

void RackComponent::styleShellControls() {
    using node_header::DeviceIcon;
    const juce::Colour key(0xFFB3B3B3);
    // Collapsed, the strip stacks them at 16px.
    const float height = collapsed_ ? 16.0f : static_cast<float>(getHeaderButtonSize().y);
    node_header::applyDeviceIconStyle(*macroButton_, DeviceIcon::Toggle, key,
                                      ActiveTheme::ACCENT_MODULATION, height);
    node_header::applyDeviceIconStyle(*modButton_, DeviceIcon::Toggle, key,
                                      ActiveTheme::ACCENT_ATTENTION, height);
    for (auto* toggle :
         {listToggle_.get(), chainToggle_.get(), faceplateToggle_.get(), multichannelToggle_.get()})
        if (toggle != nullptr)
            node_header::applyDeviceIconStyle(*toggle, DeviceIcon::Toggle, key,
                                              ActiveTheme::DEVICE_BLUE,
                                              static_cast<float>(getHeaderButtonSize().y));
    for (auto& toggle : viewToggles_)
        node_header::applyDeviceIconStyle(*toggle, DeviceIcon::Toggle, key,
                                          ActiveTheme::DEVICE_BLUE,
                                          static_cast<float>(getHeaderButtonSize().y));
    auto& save = presetSelector_->getSaveButton();
    node_header::applyDeviceIconStyle(save, DeviceIcon::Action, key, ActiveTheme::PRESET_INDIGO,
                                      static_cast<float>(getHeaderButtonSize().y));
    save.setHoverColor(ActiveTheme::PRESET_INDIGO);
    save.setIconPadding(4.0f);  // the floppy sits well inside its viewBox, as on a device
    styleHeaderPower();
    for (auto* bar :
         {&chainViewport_.getVerticalScrollBar(), static_cast<juce::ScrollBar*>(&variationBar_)})
        bar->setColour(juce::ScrollBar::thumbColourId,
                       ActiveTheme::getColour(ActiveTheme::DEVICE_LINE2));

    auto& title = getNameLabel();
    title.setFont(FontManager::getInstance().getHeadingFont(13.5f));
    title.setColour(juce::Label::textColourId, ActiveTheme::getColour(ActiveTheme::DEVICE_TITLE));
}

void RackComponent::lookAndFeelChanged() {
    NodeComponent::lookAndFeelChanged();
    styleShellControls();
    repaint();
}

void RackComponent::showContextMenu() {
    juce::PopupMenu menu;
    menu.addItem(1, "Delete");
    if (canBeMultichannel_) {
        menu.addSeparator();
        menu.addItem("Multichannel", true, multichannel_,
                     [safe = juce::Component::SafePointer(this)] {
                         if (safe != nullptr)
                             safe->setMultichannel(!safe->multichannel_);
                     });
        const auto* rack = magda::TrackManager::getInstance().getRackByPath(rackPath_);
        const bool byMidiChannel = rack != nullptr && rack->liveByMidiChannel;
        menu.addItem("MIDI Channel Picks the Chain", multichannel_, byMidiChannel,
                     [path = rackPath_, byMidiChannel] {
                         magda::RackPropertyPatch patch;
                         patch.liveByMidiChannel = !byMidiChannel;
                         magda::UndoManager::getInstance().executeCommand(
                             std::make_unique<magda::SetRackPropertiesByPathCommand>(path, patch));
                     });
    }
    auto paths = chainNodesToDelete(rackPath_);
    menu.showMenuAsync(juce::PopupMenu::Options(), [paths](int result) {
        if (result == 1)
            deleteChainNodes(paths);
    });
}

int RackComponent::headerRight() const {
    // Content padding: NodeComponent insets the content 2px each side.
    if (collapsed_ || !chainShown_)
        return 0;
    const bool faceplate = multiband_ && faceplateShown_;
    return 2 + getLeftPanelsWidth() + SIDEBAR_WIDTH + (bandsShown_ ? CHAIN_LIST_WIDTH : 0) +
           (faceplate ? FACEPLATE_WIDTH : 0) + (viewHost_ ? viewHost_->shownWidth() : 0);
}

bool RackComponent::headerTooNarrow() const {
    const bool faceplate = multiband_ && faceplateShown_;
    return !collapsed_ && !bandsShown_ && !faceplate &&
           (viewHost_ == nullptr || viewHost_->shownWidth() == 0);
}

juce::Rectangle<int> RackComponent::getHeaderInnerArea(juce::Rectangle<int> header) const {
    if (const int right = headerRight(); right > 0)
        header.setRight(right);
    return header.reduced(10, 0);
}

void RackComponent::paintNodeFrame(juce::Graphics& g, juce::Rectangle<int> bounds,
                                   int headerHeight) {
    shellRows_.headerLeft = headerLeft_;
    device_shell::paintFrame(g, bounds, headerHeight, shellRows_, {}, midiLed_.isLit());
}

void RackComponent::resizedShellStrip(juce::Rectangle<int> strip) {
    shellRows_.sideStrip = strip;
    layoutSideStrip(strip.withTrimmedTop(getHeaderHeight()));
}

void RackComponent::paintContent(juce::Graphics& g, juce::Rectangle<int> /*contentArea*/) {
    if (collapsed_)
        return;

    auto& fonts = FontManager::getInstance();
    if (!chainTabsArea_.isEmpty()) {
        g.setFont(fonts.getMonoFont(10.0f).withExtraKerningFactor(0.08f));
        for (const auto view : shownChainViews()) {
            const auto* name = chainTabName(view);
            const auto area = chainTabBounds(view);
            const bool active = view == chainView_;
            g.setColour(ActiveTheme::getColour(active ? ActiveTheme::DEVICE_VALUE_TEXT
                                                      : ActiveTheme::DEVICE_DIM2));
            g.drawText(name, area, juce::Justification::centred, false);
            if (active) {
                g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_BLUE));
                g.fillRect(area.withTop(area.getBottom() - 2));
            }
        }
        g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_LINE));
        g.fillRect(chainTabsArea_.withTop(chainTabsArea_.getBottom() - 1));
    }

    g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_LINE));
    for (const auto& rule : {modulationRule_, viewRule_})
        if (!rule.isEmpty())
            g.fillRect(rule);

    if (!viewportArea_.isEmpty()) {
        g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_WELL));
        g.fillRect(viewportArea_);
        g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_LINE));
        g.fillRect(viewportArea_.withWidth(1));
    }
}

void RackComponent::resizedContent(juce::Rectangle<int> contentArea) {
    viewportArea_ = chainTabsArea_ = {};
    shellRows_.headerRight = headerRight();

    // When collapsed, hide content controls only (buttons handled by resizedCollapsed)
    // NOTE: Side panels (macro/mods) visibility is managed by base class
    if (collapsed_) {
        shellRows_.footer = shellRows_.midiLed = shellRows_.sidebar = shellRows_.sideStrip = {};
        for (auto* toggle : {listToggle_.get(), chainToggle_.get(), faceplateToggle_.get()})
            toggle->setVisible(false);
        for (auto& toggle : viewToggles_)
            toggle->setVisible(false);
        if (viewHost_)
            for (const auto& placed : viewHost_->views())
                placed.component->setVisible(false);
        viewRule_ = modulationRule_ = {};
        if (crossoverDisplay_)
            crossoverDisplay_->setVisible(false);
        if (selector_)
            selector_->setVisible(false);
        addChainButton_.setVisible(false);
        for (auto* control : std::initializer_list<juce::Component*>{
                 variationKeys_.get(), variationRules_.get(), &variationBar_})
            control->setVisible(false);
        chainViewport_.setVisible(false);
        chainViewport_.setBounds(0, 0, 0, 0);  // Clear stale bounds
        if (chainPanel_)
            chainPanel_->setVisible(false);
        if (gainSlider_)
            gainSlider_->setVisible(false);
        presetSelector_->setVisible(false);
        shellRows_.headerSeparatorPreset = {};
        // levelMeter_ is placed by resizedCollapsed
        return;
    }

    const bool bandsShown = bandsShown_;
    addChainButton_.setVisible(bandsShown);
    chainViewport_.setVisible(bandsShown);
    for (auto* control : std::initializer_list<juce::Component*>{
             variationKeys_.get(), variationRules_.get(), &variationBar_})
        control->setVisible(false);
    modButton_->setVisible(true);
    macroButton_->setVisible(true);
    levelMeter_.setVisible(true);

    layoutSidebar(shellRows_.sidebar);
    if (bandsShown)
        layoutChainList(contentArea.removeFromLeft(CHAIN_LIST_WIDTH));
    // A multiband rack's faceplate stands beside its bands, where a rack's chain list ends.
    faceplateArea_ = {};
    if (crossoverDisplay_)
        crossoverDisplay_->setVisible(multiband_ && faceplateShown_);
    if (multiband_ && faceplateShown_) {
        faceplateArea_ = contentArea.removeFromLeft(FACEPLATE_WIDTH)
                             .withTrimmedTop(8)
                             .withTrimmedLeft(bandsShown ? 0 : 12)
                             .withTrimmedRight(12)
                             .withTrimmedBottom(12);
        if (crossoverDisplay_) {
            crossoverDisplay_->setBounds(faceplateArea_);
            crossoverDisplay_->setVisible(true);
        }
    }

    // Extensions' views stand after the chain list and faceplate, inset as the faceplate is.
    if (viewHost_)
        for (const auto& placed : viewHost_->views()) {
            placed.component->setVisible(placed.shown);
            if (placed.shown)
                placed.component->setBounds(contentArea.removeFromLeft(placed.view.width)
                                                .withTrimmedTop(8)
                                                .withTrimmedRight(12)
                                                .withTrimmedBottom(12));
        }

    // The chain's devices take the rack's full height, their headers on the rack header's row,
    // from the chain list to the strip.
    if (chainShown_)
        viewportArea_ = juce::Rectangle<int>(contentArea.getX(), 1, contentArea.getWidth() + 2,
                                             getHeight() - 2);
    if (chainPanel_ && !chainShown_)
        chainPanel_->setVisible(false);
    if (chainPanel_ && chainPanel_->isVisible())
        chainPanel_->setBounds(viewportArea_);
}

void RackComponent::layoutChainList(juce::Rectangle<int> list) {
    auto area = list.withTrimmedTop(4).reduced(12, 0).withTrimmedBottom(12);
    if (!multiband_)
        chainTabsArea_ = area.removeFromTop(CHAIN_TABS_HEIGHT);
    if (const auto views = shownChainViews(); std::ranges::find(views, chainView_) == views.end())
        chainView_ = views.front();

    const auto rowView = static_cast<ChainRowComponent::View>(static_cast<int>(chainView_));
    for (auto& row : chainRows_)
        row->setView(rowView);
    const bool variations = !multiband_ && chainView_ == ChainView::Variation;
    if (variations)
        area = layoutVariationControls(area);
    else
        area.removeFromTop(ROW_GAP);
    chainViewport_.setBounds(area);

    const int totalHeight = stackedChainRowsHeight();
    const bool scrolls = totalHeight > area.getHeight();
    const int width = area.getWidth() - (scrolls ? chainViewport_.getScrollBarThickness() + 2 : 0);
    chainRowsContainer_->setSize(width, juce::jmax(totalHeight, area.getHeight()));
    int y = 0;
    if (multiband_) {
        // Bands read high to low; each divider is the crossover
        // between the bands either side of it.
        for (int band = static_cast<int>(chainRows_.size()) - 1; band >= 0; --band) {
            chainRows_[static_cast<std::size_t>(band)]->setBounds(
                0, y, width, ChainRowComponent::getPreferredHeight());
            y += ChainRowComponent::getPreferredHeight();
            if (band > 0 && band - 1 < static_cast<int>(crossoverDividers_.size())) {
                crossoverDividers_[static_cast<std::size_t>(band - 1)]->setBounds(
                    0, y, width, multiband::CrossoverDivider::kHeight);
                y += multiband::CrossoverDivider::kHeight;
            }
        }
        y += ROW_GAP;
    } else {
        for (auto& row : chainRows_) {
            row->setBounds(0, y, width, ChainRowComponent::getPreferredHeight());
            y += ChainRowComponent::getPreferredHeight() + ROW_GAP;
        }
    }
    addChainButton_.setBounds(0, y, width, ADD_CHAIN_HEIGHT);
    if (variations)
        fitVariationCells();
}

juce::Rectangle<int> RackComponent::layoutVariationControls(juce::Rectangle<int> area) {
    area.removeFromTop(2);
    variationKeys_->setBounds(area.removeFromTop(RackVariationKeysRow::kHeight));
    area.removeFromTop(2);
    variationRules_->setBounds(area.removeFromBottom(RackVariationRulesRow::kHeight));
    // At the width the rows have beside a scroll bar, the narrowest they get.
    const bool scrolls = !chainRows_.empty() && [&] {
        auto& row = *chainRows_.front();
        row.variationCells().setCount(variations_);
        row.setSize(area.getWidth() - chainViewport_.getScrollBarThickness() - 2,
                    ChainRowComponent::getPreferredHeight());
        return row.variationCells().visible() < row.variationCells().total();
    }();
    variationBar_.setVisible(scrolls);
    if (scrolls)
        variationBar_.setBounds(area.removeFromBottom(VariationCellBar::kHeight + 4)
                                    .withTrimmedTop(2)
                                    .withHeight(VariationCellBar::kHeight));
    variationKeys_->setVisible(true);
    variationRules_->setVisible(true);
    return area;
}

void RackComponent::fitVariationCells() {
    for (auto& row : chainRows_)
        row->variationCells().setCount(variations_);
    if (chainRows_.empty())
        return;
    const auto& cells = chainRows_.front()->variationCells();
    variationKeys_->setSize(chainRows_.front()->getWidth(), RackVariationKeysRow::kHeight);
    const auto numbers = cells.numbersArea();
    variationBar_.setBounds(variationBar_.getBounds()
                                .withX(chainViewport_.getX() + numbers.getX())
                                .withWidth(numbers.getWidth()));
    variationBar_.fit(cells);
}

// The 12px fader over the meter. Racks have no dry/wet (#2328) and no delta solo.
void RackComponent::layoutSideStrip(juce::Rectangle<int> strip) {
    auto area = strip.reduced(5, 6);
    const auto fader = area.withSizeKeepingCentre(12, area.getHeight());
    levelMeter_.setBounds(fader);
    if (gainSlider_) {
        gainSlider_->setBounds(fader);
        gainSlider_->setVisible(true);
        gainSlider_->toFront(false);
    }
}

void RackComponent::layoutSidebar(juce::Rectangle<int> bar) {
    auto area = bar.reduced(0, 6);
    if (headerTooNarrow())
        shellRows_.midiLed = area.removeFromBottom(12).withSizeKeepingCentre(7, 7);
    // A short rack with many views tightens its buttons rather than running past its foot.
    constexpr int kRuleHeight = 9, kSelectorHeight = 16;
    const auto views = static_cast<int>(viewToggles_.size());
    const int buttons = 4 + (multiband_ || canBeMultichannel_ ? 1 : 0) + views;
    const int rules = views > 0 ? 2 : 1;
    const int room = area.getHeight() - rules * kRuleHeight -
                     (selector_ != nullptr && !multiband_ ? kSelectorHeight : 0);
    const int pitch =
        juce::jmin(getHeaderButtonSize().y + getHeaderButtonGap(), juce::jmax(1, room / buttons));
    const auto size = getHeaderButtonSize().withY(juce::jmin(getHeaderButtonSize().y, pitch));
    const auto place = [&](juce::Component& toggle) {
        toggle.setBounds(
            area.removeFromTop(pitch).withHeight(size.y).withSizeKeepingCentre(size.x, size.y));
        toggle.setVisible(true);
    };
    const auto placeRule = [&] {
        return area.removeFromTop(kRuleHeight).withSizeKeepingCentre(bar.getWidth() - 12, 1);
    };
    modulationRule_ = viewRule_ = {};
    place(*macroButton_);
    place(*modButton_);
    modulationRule_ = placeRule();
    faceplateToggle_->setVisible(multiband_);
    for (auto* toggle : {listToggle_.get(), faceplateToggle_.get(), chainToggle_.get()})
        if (toggle != faceplateToggle_.get() || multiband_)
            place(*toggle);
    multichannelToggle_->setVisible(canBeMultichannel_);
    if (canBeMultichannel_)
        place(*multichannelToggle_);
    if (!viewToggles_.empty()) {
        viewRule_ = placeRule();
        for (auto& toggle : viewToggles_)
            place(*toggle);
    }
    // Bands are chosen by frequency, never by the selector.
    if (selector_) {
        selector_->setVisible(!multiband_);
        // Centred on the strip as painted: it fills 2px left of the bar, and ends in a 1px rule.
        const auto strip = bar.withLeft(bar.getX() - 2).withTrimmedRight(1);
        selector_->setBounds(strip.reduced(4, 0)
                                 .withY(area.getBottom() - kSelectorHeight)
                                 .withHeight(kSelectorHeight));
    }
}

void RackComponent::resizedHeaderExtra(juce::Rectangle<int>& headerArea) {
    shellRows_.headerSeparatorPreset = {};
    const bool roomForPreset = !headerTooNarrow();
    presetSelector_->setVisible(roomForPreset);
    if (!roomForPreset) {
        shellRows_.midiLed = {};  // the sidebar holds it
        headerArea = {};
        return;
    }
    // The preset box stands before the name between separators, as on a device (#3234).
    const int width = juce::jmin(presetSelector_->getPreferredWidth(), headerArea.getWidth() / 2);
    presetSelector_->setBounds(
        headerArea.removeFromLeft(width).withSizeKeepingCentre(width, getHeaderButtonSize().y));
    shellRows_.headerSeparatorPreset = headerArea.removeFromLeft(13).withSizeKeepingCentre(1, 14);
    // The MIDI LED sits before the header's own buttons, as on a device.
    shellRows_.midiLed = headerArea.removeFromRight(7).withSizeKeepingCentre(7, 7);
    headerArea.removeFromRight(getHeaderButtonGap());
}

juce::String RackComponent::getCollapsedName() const {
    auto name = getNodeName();
    // Strip "Instrument Wrapper: " prefix for cleaner collapsed display
    if (name.startsWith("Instrument Wrapper: "))
        return name.substring(20);
    return name;
}

void RackComponent::resizedCollapsed(juce::Rectangle<int>& area) {
    // Meter is positioned by base class via getCollapsedMeterWidth() -> collapsedMeterArea_
    levelMeter_.setBounds(collapsedMeterArea_);
    levelMeter_.setVisible(true);

    // Add macro and mod buttons vertically when collapsed
    int buttonSize = juce::jmin(16, area.getWidth() - 4);

    macroButton_->setBounds(
        area.removeFromTop(buttonSize).withSizeKeepingCentre(buttonSize, buttonSize));
    macroButton_->setVisible(true);
    area.removeFromTop(4);
    modButton_->setBounds(
        area.removeFromTop(buttonSize).withSizeKeepingCentre(buttonSize, buttonSize));
    modButton_->setVisible(true);
}

int RackComponent::stackedChainRowsHeight() const {
    const auto rows = static_cast<int>(chainRows_.size());
    if (multiband_)
        return rows * ChainRowComponent::getPreferredHeight() +
               juce::jmax(0, rows - 1) * multiband::CrossoverDivider::kHeight + ROW_GAP +
               ADD_CHAIN_HEIGHT;
    return rows * (ChainRowComponent::getPreferredHeight() + ROW_GAP) + ADD_CHAIN_HEIGHT;
}

int RackComponent::getPreferredHeight() const {
    // Content padding: NodeComponent insets the content 1px top and bottom.
    const int top = multiband_ ? 0 : CHAIN_TABS_HEIGHT;
    const int list = 4 + top + ROW_GAP + stackedChainRowsHeight();
    const int faceplate = 8 + FACEPLATE_MIN_HEIGHT;
    const int body = !multiband_       ? list
                     : !bandsShown_    ? faceplate
                     : faceplateShown_ ? juce::jmax(list, faceplate)
                                       : list;
    return HEADER_BAR_HEIGHT + body + 12 + 2;
}

int RackComponent::fixedWidth() const {
    // Content padding: NodeComponent insets the content 2px each side.
    const bool faceplate = multiband_ && faceplateShown_;
    return SIDEBAR_WIDTH + (bandsShown_ ? CHAIN_LIST_WIDTH : 0) +
           (faceplate ? FACEPLATE_WIDTH : 0) + (viewHost_ ? viewHost_->shownWidth() : 0) +
           SIDE_STRIP_WIDTH + 4 + getLeftPanelsWidth() + getRightPanelsWidth();
}

int RackComponent::getPreferredWidth() const {
    // When collapsed, return collapsed strip width + meter + any visible side panels
    if (collapsed_) {
        return getLeftPanelsWidth() + NodeComponent::COLLAPSED_WIDTH + METER_STRIP_WIDTH + 2 +
               getRightPanelsWidth();
    }

    // Fitted to the width left, scrolling through its devices, even a wide one, past it (#3141).
    // Unbounded, it is never narrower than the chain's widest device.
    if (!chainShown_)
        return fixedWidth();
    int viewportWidth = minimumViewportWidth();
    if (chainPanel_ && chainPanel_->isVisible())
        viewportWidth = juce::jmax(viewportWidth, chainPanel_->getContentWidth());
    if (availableWidth_ > 0)
        viewportWidth = juce::jlimit(MIN_VIEWPORT_WIDTH,
                                     juce::jmax(MIN_VIEWPORT_WIDTH, availableWidth_ - fixedWidth()),
                                     viewportWidth);
    return fixedWidth() + viewportWidth;
}

int RackComponent::minimumViewportWidth() const {
    return chainPanel_ && chainPanel_->isVisible()
               ? juce::jmax(MIN_VIEWPORT_WIDTH, chainPanel_->getMinimumContentWidth())
               : MIN_VIEWPORT_WIDTH;
}

int RackComponent::getMinimumWidth() const {
    return fixedWidth() + minimumViewportWidth();
}

void RackComponent::setAvailableWidth(int width) {
    availableWidth_ = width;

    // Pass remaining width to chain panel after accounting for base rack width
    // Not floored at minimumViewportWidth(): that is measured from the devices this caps.
    if (chainPanel_ && chainPanel_->isVisible())
        chainPanel_->setMaxWidth(juce::jmax(MIN_VIEWPORT_WIDTH, width - fixedWidth()));
}

void RackComponent::updateFromRack(const magda::RackInfo& rack) {
    setNodeName(rack.name);
    currentPresetName_ = rack.presetName;
    presetSelector_->setPresetName(rack.presetName);
    setBypassed(rack.bypassed);
    if (gainSlider_)
        gainSlider_->setValue(rack.volume, juce::dontSendNotification);
    if (selector_ && !selector_->getModulatedValue())
        selector_->setValue(rack.chainSelector, juce::dontSendNotification);
    rebuildChainRows();

    // Refresh both panels if either is visible.
    refreshPanels();

    // Also refresh the chain panel if it's showing a chain
    if (chainPanel_ && chainPanel_->isVisible() && selectedChainId_ != magda::INVALID_CHAIN_ID) {
        // Check if the selected chain still exists in this rack
        bool chainExists = false;
        for (const auto& chain : rack.chains) {
            if (chain.id == selectedChainId_) {
                chainExists = true;
                break;
            }
        }

        if (chainExists) {
            chainPanel_->refresh();
        } else {
            // Chain was deleted, hide the panel
            hideChainPanel();
        }
    }

    // Auto-expand: if no chain panel is showing and the rack has exactly one chain
    // with at least one device, show it automatically so the user sees the chain content.
    // Defer via MessageManager to avoid recursion during initialization (resized not yet valid).
    if (selectedChainId_ == magda::INVALID_CHAIN_ID && rack.chains.size() == 1) {
        if (!rack.chains[0].elements.empty()) {
            auto chainId = rack.chains[0].id;
            auto safeThis = juce::Component::SafePointer<RackComponent>(this);
            juce::MessageManager::callAsync([safeThis, chainId]() {
                if (safeThis != nullptr && safeThis->selectedChainId_ == magda::INVALID_CHAIN_ID)
                    safeThis->showChainPanel(chainId);
            });
        }
    }
}

void RackComponent::rebuildChainRows() {
    // Use path-based lookup to support nested racks at any depth
    const auto* rack = magda::TrackManager::getInstance().getRackByPath(rackPath_);
    if (!rack) {
        unfocusAllComponents();
        chainRows_.clear();
        resized();
        repaint();
        return;
    }

    // Smart rebuild: preserve existing rows, only add/remove as needed
    std::vector<std::unique_ptr<ChainRowComponent>> newRows;

    for (const auto& chain : rack->chains) {
        // Check if we already have a row for this chain
        std::unique_ptr<ChainRowComponent> existingRow;
        for (auto it = chainRows_.begin(); it != chainRows_.end(); ++it) {
            if ((*it)->getChainId() == chain.id) {
                // Found existing row - preserve it and update its data
                existingRow = std::move(*it);
                chainRows_.erase(it);
                existingRow->updateFromChain(chain);
                break;
            }
        }

        if (existingRow) {
            // Update the path in case hierarchy changed
            existingRow->setNodePath(rackPath_.withChain(chain.id));
            newRows.push_back(std::move(existingRow));
        } else {
            // Create new row for new chain
            auto row = std::make_unique<ChainRowComponent>(*this, trackId_, rackId_, chain);
            // Set the full nested path (includes parent rack/chain context)
            row->setNodePath(rackPath_.withChain(chain.id));
            if (selector_)
                row->setModulatedSelector(selector_->getModulatedValue());
            row->onScrollCells = [this](const auto& event, const auto& wheel) {
                return variationBar_.isVisible() && variationBar_.scrollBy(event, wheel);
            };
            // Wire up double-click to toggle expand/collapse
            row->onDoubleClick = [this](magda::ChainId chainId) {
                if (selectedChainId_ == chainId) {
                    // Already showing this chain - collapse it
                    hideChainPanel();
                } else {
                    // Show this chain
                    showChainPanel(chainId);
                }
            };
            chainRowsContainer_->addAndMakeVisible(*row);
            newRows.push_back(std::move(row));
        }
    }

    // Unfocus before destroying remaining old rows (chains that were removed)
    if (!chainRows_.empty()) {
        unfocusAllComponents();
    }

    // Move new rows to member variable (old rows are destroyed here)
    chainRows_ = std::move(newRows);
    for (size_t i = 0; i < chainRows_.size(); ++i)
        chainRows_[i]->setColourIndex(static_cast<int>(i));
    syncChainTabs(*rack);
    syncMultiband(*rack);
    syncMultichannel(*rack);
    const int before =
        std::exchange(variations_, VariationCells::countFor(magda::variationCountOf(*rack)));
    variationRules_->update(*rack);

    resized();
    // A variation just added may be past the last cell that shows.
    if (before > 0 && variations_ == before + 1)
        variationBar_.reveal(variations_ + 1);
    repaint();
}

void RackComponent::syncMultiband(const magda::RackInfo& rack) {
    multiband_ = rack.isMultiband();
    faceplateShown_ = rack.faceplateShown;
    bandsShown_ = rack.bandsShown || (multiband_ && !rack.faceplateShown);
    chainShown_ = rack.chainShown;
    listToggle_->setToggleState(bandsShown_, juce::dontSendNotification);
    chainToggle_->setToggleState(chainShown_, juce::dontSendNotification);
    faceplateToggle_->setToggleState(faceplateShown_, juce::dontSendNotification);
    if (!multiband_) {
        crossoverDisplay_.reset();
        crossoverDividers_.clear();
        return;
    }
    chainView_ = ChainView::Mix;
    if (crossoverDisplay_ == nullptr) {
        crossoverDisplay_ = std::make_unique<multiband::CrossoverDisplay>(rackPath_);
        addAndMakeVisible(*crossoverDisplay_);
    }
    crossoverDisplay_->repaint();
    const auto crossovers = rack.crossovers.size();
    while (crossoverDividers_.size() > crossovers)
        crossoverDividers_.pop_back();
    while (crossoverDividers_.size() < crossovers) {
        auto divider = std::make_unique<multiband::CrossoverDivider>(
            rackPath_, static_cast<int>(crossoverDividers_.size()));
        chainRowsContainer_->addAndMakeVisible(*divider);
        crossoverDividers_.push_back(std::move(divider));
    }
    for (auto& divider : crossoverDividers_)
        divider->repaint();
    const int bands = static_cast<int>(chainRows_.size());
    for (int band = 0; band < bands; ++band)
        chainRows_[static_cast<std::size_t>(band)]->setPlaceholderName(
            multiband::bandName(band, bands));
    addChainButton_.setButtonText("Split band");
    addChainButton_.setTooltip("Split the selected band at its centre");
    addChainButton_.setEnabled(bands <= magda::kMaxCrossovers);
}

// The selected band, or the top one when none is, splits at its centre.
void RackComponent::splitSelectedBand() {
    const auto* rack = magda::TrackManager::getInstance().getRackByPath(rackPath_);
    if (rack == nullptr || rack->chains.empty())
        return;
    auto band = static_cast<int>(rack->chains.size()) - 1;
    const auto selected = magda::SelectionManager::getInstance().getSelectedChainNode();
    for (std::size_t i = 0; i < rack->chains.size(); ++i)
        if (selected == rackPath_.withChain(rack->chains[i].id))
            band = static_cast<int>(i);
    if (!magda::canSplitBand(rack->crossovers, static_cast<std::size_t>(band)))
        return;
    magda::UndoManager::getInstance().executeCommand(
        std::make_unique<magda::SplitRackBandCommand>(rackPath_, band));
}

void RackComponent::childLayoutChanged() {
    resized();
    repaint();
    if (onLayoutChanged) {
        onLayoutChanged();
    }
}

void RackComponent::clearChainSelection() {
    for (auto& row : chainRows_) {
        row->setSelected(false);
    }
}

void RackComponent::clearDeviceSelection() {
    if (chainPanel_) {
        chainPanel_->clearDeviceSelection();
    }
}

void RackComponent::chainNodeSelectionChanged(const magda::ChainNodePath& path) {
    // First let base class handle visual selection state
    NodeComponent::chainNodeSelectionChanged(path);
    if (crossoverDisplay_)
        crossoverDisplay_->repaint();

    // Check if the selected path is one of our chains
    if (path.trackId != trackId_) {
        return;  // Not our track
    }

    // Check if the path is a chain within this rack
    if (path.steps.empty() || path.steps.size() != rackPath_.steps.size() + 1) {
        return;  // Not a direct child chain or invalid path
    }

    // Verify all parent steps match
    for (size_t i = 0; i < rackPath_.steps.size(); ++i) {
        if (i >= path.steps.size() || path.steps[i].type != rackPath_.steps[i].type ||
            path.steps[i].id != rackPath_.steps[i].id) {
            return;  // Not in this rack or invalid path
        }
    }

    // Verify the last step is a chain
    if (path.steps.back().type != magda::ChainStepType::Chain) {
        return;  // Not a chain
    }

    magda::ChainId chainId = path.steps.back().id;

    // Show chain panel within this rack
    showChainPanel(chainId);

    // Notify parent (for clearing selections in other racks)
    if (onChainSelected) {
        onChainSelected(trackId_, rackId_, chainId);
    }
}

void RackComponent::syncMultichannel(const magda::RackInfo& rack) {
    const auto* track = magda::TrackManager::getInstance().getTrack(trackId_);
    canBeMultichannel_ =
        !isNested() && track != nullptr && magda::canBeMultichannel(*track, rackId_);
    multichannel_ = rack.multichannel;
    multichannelToggle_->setToggleState(multichannel_, juce::dontSendNotification);
    addChainButton_.setEnabled(magda::hasRoomForChannel(rack));
}

void RackComponent::setMultichannel(bool on) {
    juce::MessageManager::callAsync([path = rackPath_, on] {
        magda::RackPropertyPatch patch;
        patch.multichannel = on;
        magda::UndoManager::getInstance().executeCommand(
            std::make_unique<magda::SetRackPropertiesByPathCommand>(path, patch));
    });
}

void RackComponent::onAddChainClicked() {
    if (multiband_) {
        splitSelectedBand();
        return;
    }
    auto newChainId = magda::TrackManager::getInstance().addChainToRack(rackPath_);

    // Auto-select the newly created chain
    if (newChainId != magda::INVALID_CHAIN_ID) {
        auto newChainPath = rackPath_.withChain(newChainId);
        magda::SelectionManager::getInstance().selectChainNode(newChainPath);
    }
}

void RackComponent::showChainPanel(magda::ChainId chainId) {
    selectedChainId_ = chainId;
    if (chainPanel_) {
        auto chainPath = rackPath_.withChain(chainId);
        chainPanel_->showChain(chainPath);
        childLayoutChanged();
    }
}

void RackComponent::hideChainPanel() {
    selectedChainId_ = magda::INVALID_CHAIN_ID;
    // Don't call clearChainSelection() - let SelectionManager control visual selection
    // This allows collapsing the chain panel while keeping the chain selected
    if (chainPanel_) {
        chainPanel_->clear();
        childLayoutChanged();
    }
}

bool RackComponent::isChainPanelVisible() const {
    return chainPanel_ && chainPanel_->isVisible();
}

// === Virtual data provider overrides ===

const magda::ModArray* RackComponent::getModsData() const {
    const auto* rack = magda::TrackManager::getInstance().getRackByPath(rackPath_);
    return rack ? &rack->mods : nullptr;
}

const magda::MacroArray* RackComponent::getMacrosData() const {
    const auto* rack = magda::TrackManager::getInstance().getRackByPath(rackPath_);
    return rack ? &rack->macros : nullptr;
}

std::vector<std::pair<magda::DeviceId, juce::String>> RackComponent::getAvailableDevices() const {
    // Emit a chain-header sentinel (deviceId == INVALID_DEVICE_ID) before each
    // chain's devices. Knob menus that build a chain-grouped picker (the
    // macro "Link to Parameter…" submenu) detect these to start a new
    // submenu; consumers that just iterate device IDs (unlink-name lookup,
    // mod knobs) skip sentinels naturally because their deviceId compare
    // can't match an invalid id.
    std::vector<std::pair<magda::DeviceId, juce::String>> availableDevices;
    const auto* rack = magda::TrackManager::getInstance().getRackByPath(rackPath_);
    if (rack) {
        for (const auto& chain : rack->chains) {
            availableDevices.emplace_back(magda::INVALID_DEVICE_ID, chain.displayName());
            for (const auto& element : chain.elements) {
                if (magda::isDevice(element)) {
                    const auto& device = magda::getDevice(element);
                    availableDevices.emplace_back(device.id, device.name);
                }
            }
        }
    }
    return availableDevices;
}

std::map<magda::DeviceId, std::vector<juce::String>> RackComponent::getDeviceParamNames() const {
    std::map<magda::DeviceId, std::vector<juce::String>> result;
    const auto* rack = magda::TrackManager::getInstance().getRackByPath(rackPath_);
    if (rack == nullptr)
        return result;
    // One level, the same devices getAvailableDevices() offers: a nested rack's
    // devices are picked from that rack's own component.
    for (const auto& chain : rack->chains) {
        for (const auto& element : chain.elements) {
            if (!magda::isDevice(element))
                continue;
            const auto& device = magda::getDevice(element);
            result[device.id] = device.paramNamesByIndex();
        }
    }
    return result;
}

// === Virtual callback overrides for mod/macro persistence ===

void RackComponent::onModTargetChangedInternal(int modIndex, magda::ControlTarget target) {
    magda::TrackManager::getInstance().setModTarget(rackPath_, modIndex, target);
}

void RackComponent::onModNameChangedInternal(int modIndex, const juce::String& name) {
    magda::UndoManager::getInstance().executeCommand(
        std::make_unique<magda::SetModNameCommand>(rackPath_, modIndex, name));
}

void RackComponent::onModTypeChangedInternal(int modIndex, magda::ModType type) {
    magda::TrackManager::getInstance().setModType(rackPath_, modIndex, type);
}

void RackComponent::onModWaveformChangedInternal(int modIndex, magda::LFOWaveform waveform) {
    magda::TrackManager::getInstance().setModWaveform(rackPath_, modIndex, waveform);
}

void RackComponent::onModRateChangedInternal(int modIndex, float rate) {
    magda::TrackManager::getInstance().setModRate(rackPath_, modIndex, rate);
}

void RackComponent::onModPhaseOffsetChangedInternal(int modIndex, float phaseOffset) {
    magda::TrackManager::getInstance().setModPhaseOffset(rackPath_, modIndex, phaseOffset);
}

void RackComponent::onModTempoSyncChangedInternal(int modIndex, bool tempoSync) {
    magda::TrackManager::getInstance().setModTempoSync(rackPath_, modIndex, tempoSync);
}

void RackComponent::onModSyncDivisionChangedInternal(int modIndex, magda::SyncDivision division) {
    magda::TrackManager::getInstance().setModSyncDivision(rackPath_, modIndex, division);
}

void RackComponent::onModTriggerModeChangedInternal(int modIndex, magda::LFOTriggerMode mode) {
    magda::TrackManager::getInstance().setModTriggerMode(rackPath_, modIndex, mode);
}

void RackComponent::onModAudioAttackChangedInternal(int modIndex, float ms) {
    magda::TrackManager::getInstance().setModAudioAttack(rackPath_, modIndex, ms);
}

void RackComponent::onModAudioReleaseChangedInternal(int modIndex, float ms) {
    magda::TrackManager::getInstance().setModAudioRelease(rackPath_, modIndex, ms);
}

void RackComponent::onModStartDelayChangedInternal(int modIndex,
                                                   const magda::ChainNoteDelay& delay) {
    magda::TrackManager::getInstance().setModStartDelay(rackPath_, modIndex, delay);
}

void RackComponent::onModVelocityDepthChangedInternal(int modIndex, float depth) {
    magda::TrackManager::getInstance().setModVelocityDepth(rackPath_, modIndex, depth);
}

void RackComponent::onModVelocityCurveChangedInternal(int modIndex, float curve) {
    magda::TrackManager::getInstance().setModVelocityCurve(rackPath_, modIndex, curve);
}

void RackComponent::onModEnvelopeChangedInternal(int modIndex, const magda::ModInfo& mod) {
    magda::TrackManager::getInstance().setModEnvelope(rackPath_, modIndex, mod);
}

void RackComponent::onModRandomChangedInternal(int modIndex, const magda::ModInfo& mod) {
    magda::TrackManager::getInstance().setModRandom(rackPath_, modIndex, mod);
}

void RackComponent::onModFollowerChangedInternal(int modIndex, const magda::ModInfo& mod) {
    magda::TrackManager::getInstance().setModFollower(rackPath_, modIndex, mod);
}

void RackComponent::onModCurveChangedInternal(int /*modIndex*/) {
    DBG("[HardCorner] RackComponent notifyModCurveChanged path=" << rackPath_.toString());
    // Curve points are already written directly to ModInfo by LFOCurveEditor.
    // Just notify the audio thread to pick up the new data.
    magda::TrackManager::getInstance().notifyModCurveChanged(rackPath_);
}

void RackComponent::onMacroValueChangedInternal(int macroIndex, float value) {
    magda::TrackManager::getInstance().setMacroValue(rackPath_, macroIndex, value);

    // Refresh chain panel to update parameter movement indicators
    if (chainPanel_ && chainPanel_->isVisible()) {
        chainPanel_->updateParamIndicators();
    }
}

void RackComponent::onMacroTargetChangedInternal(int macroIndex, magda::ControlTarget target) {
    magda::TrackManager::getInstance().setMacroTarget(rackPath_, macroIndex, target);
}

void RackComponent::onMacroNameChangedInternal(int macroIndex, const juce::String& name) {
    magda::UndoManager::getInstance().executeCommand(
        std::make_unique<magda::SetMacroNameCommand>(rackPath_, macroIndex, name));
}

void RackComponent::onModClickedInternal(int modIndex) {
    // Select this mod in the SelectionManager for inspector display
    magda::SelectionManager::getInstance().selectMod(rackPath_, modIndex);
}

void RackComponent::onMacroClickedInternal(int macroIndex) {
    // Select this macro in the SelectionManager for inspector display
    magda::SelectionManager::getInstance().selectMacro(rackPath_, macroIndex);
    DBG("Macro clicked: " << macroIndex << " on path: " << rackPath_.toString());
}

// === Virtual callbacks for page management ===

void RackComponent::onAddModRequestedInternal(int slotIndex, magda::ModType type,
                                              magda::LFOWaveform waveform,
                                              const juce::String& extensionType) {
    magda::TrackManager::getInstance().addMod(rackPath_, slotIndex, type, waveform, extensionType);
    // Refresh both panels so the macro-link menu picks up the new mod as a
    // possible target — the f4f556f regression was a missing macro refresh
    // here. refreshPanels() guards each by its own visibility flag.
    refreshPanels();
}

void RackComponent::onModRemoveRequestedInternal(int modIndex) {
    magda::TrackManager::getInstance().removeMod(rackPath_, modIndex);
    refreshPanels();
}

void RackComponent::onModEnableToggledInternal(int modIndex, bool enabled) {
    magda::TrackManager::getInstance().setModEnabled(rackPath_, modIndex, enabled);
}

void RackComponent::onModPageAddRequested(int /*itemsToAdd*/) {
    // Page management is now handled entirely in ModsPanelComponent UI
    // No need to modify data model - pages are just UI slots for adding mods
}

void RackComponent::onModPageRemoveRequested(int /*itemsToRemove*/) {
    // Page management is now handled entirely in ModsPanelComponent UI
    // No need to modify data model - pages are just UI slots for adding mods
}

void RackComponent::onMacroPageAddRequested(int /*itemsToAdd*/) {
    magda::TrackManager::getInstance().addMacroPage(rackPath_);
}

void RackComponent::onMacroPageRemoveRequested(int /*itemsToRemove*/) {
    magda::TrackManager::getInstance().removeMacroPage(rackPath_);
}

// === Panel width overrides ===

int RackComponent::getParamPanelWidth() const {
    return DEFAULT_PANEL_WIDTH;
}

int RackComponent::getModPanelWidth() const {
    // Width for 2 columns of mod knobs (2x4 grid)
    return DEFAULT_PANEL_WIDTH;
}

// =============================================================================
// MAGDA Rack Presets — UI wiring for PresetManager::save/loadRackPreset
// =============================================================================

namespace {
void showRackPresetErrorAsync(const juce::String& title, const juce::String& message) {
    juce::AlertWindow::showAsync(juce::MessageBoxOptions()
                                     .withIconType(juce::MessageBoxIconType::WarningIcon)
                                     .withTitle(title)
                                     .withMessage(message)
                                     .withButton("OK", 0),
                                 nullptr);
}

// Recursively walk the rack-presets directory and append items / submenus to
// `menu`. `outIndex` collects the relative path of every preset file in click
// order so the chosen menu id can be resolved back to a path. Mirrors the
// equivalent helper in DeviceSlotComponent.
void buildRackPresetSubmenu(juce::PopupMenu& menu, const juce::File& dir,
                            const juce::String& prefix, int idBase,
                            const juce::String& currentLoaded, juce::StringArray& outIndex) {
    if (!dir.isDirectory())
        return;
    auto subdirs = dir.findChildFiles(juce::File::findDirectories, false);
    auto files = dir.findChildFiles(juce::File::findFiles, false, "*.mps");
    subdirs.sort();
    files.sort();

    for (const auto& sub : subdirs) {
        juce::PopupMenu submenu;
        buildRackPresetSubmenu(submenu, sub, prefix + sub.getFileName() + "/", idBase,
                               currentLoaded, outIndex);
        menu.addSubMenu(sub.getFileName(), submenu);
    }
    for (const auto& f : files) {
        const auto displayName = f.getFileNameWithoutExtension();
        const auto relPath = prefix + displayName;
        outIndex.add(relPath);
        const bool ticked = (relPath == currentLoaded);
        menu.addItem(idBase + outIndex.size() - 1, displayName, /*isActive*/ true, ticked);
    }
}
}  // namespace

void RackComponent::showPresetMenu() {
    auto& pm = magda::PresetManager::getInstance();

    constexpr int kSaveOverwrite = 1;
    constexpr int kSaveAs = 2;
    constexpr int kRevealInFinder = 3;
    constexpr int kLoadFile = 4;
    constexpr int kPresetIdBase = 1000;

    juce::PopupMenu menu;

    juce::StringArray index;  // relative paths, indexed by chosen-id - kPresetIdBase
    buildRackPresetSubmenu(menu, pm.getRacksDirectory(), "", kPresetIdBase, currentPresetName_,
                           index);

    if (index.isEmpty())
        menu.addItem(kPresetIdBase, "(no presets yet)", /*isActive*/ false);

    menu.addSeparator();
    menu.addItem(kLoadFile, kLoadPresetFileItem);
    if (currentPresetName_.isNotEmpty())
        menu.addItem(kSaveOverwrite, "Save \"" + currentPresetName_ + "\"");
    menu.addItem(kSaveAs, "Save as MAGDA Rack Preset...");
    menu.addItem(kRevealInFinder, "Reveal in Finder");

    const auto indexCopy = index;
    presetSelector_->setMenuOpen(true);
    juce::Component::SafePointer<RackComponent> self(this);
    menu.showMenuAsync(
        juce::PopupMenu::Options().withTargetComponent(&presetSelector_->getBox()),
        [this, self, indexCopy](int chosen) {
            if (self == nullptr)
                return;
            presetSelector_->setMenuOpen(false);
            if (chosen == 0)
                return;
            if (chosen == kLoadFile) {
                chooseRackPresetFile();
            } else if (chosen == kSaveAs) {
                showSaveRackPresetDialog();
            } else if (chosen == kSaveOverwrite) {
                saveCurrentRackPreset();
            } else if (chosen == kRevealInFinder) {
                magda::PresetManager::getInstance().getRacksDirectory().revealToUser();
            } else if (chosen >= kPresetIdBase) {
                const int idx = chosen - kPresetIdBase;
                if (idx >= 0 && idx < indexCopy.size())
                    loadRackPresetByName(indexCopy[idx]);
            }
        });
}

void RackComponent::showSaveRackPresetDialog() {
    const auto* live = magda::TrackManager::getInstance().getRackByPath(rackPath_);
    const juce::String defaultName =
        currentPresetName_.isNotEmpty() ? currentPresetName_ : (live ? live->name : "Rack");

    auto* aw = new magda::MagdaAlertWindow(
        "Save MAGDA Rack Preset",
        R"(Enter a name for this rack preset (use "/" to nest, e.g. "Drums/808 Stack"):)",
        juce::MessageBoxIconType::NoIcon);
    aw->addTextEditor("name", defaultName, "Name:");
    aw->addButton("Save", 1, juce::KeyPress(juce::KeyPress::returnKey));
    aw->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));

    juce::Component::SafePointer<RackComponent> self(this);
    aw->enterModalState(
        true, juce::ModalCallbackFunction::create([aw, self](int result) {
            if (result != 1) {
                delete aw;
                return;
            }
            auto name = aw->getTextEditorContents("name").trim();
            delete aw;
            if (name.isEmpty() || self == nullptr)
                return;

            auto doSave = [name, self]() {
                if (self == nullptr)
                    return;
                const auto* fresh =
                    magda::TrackManager::getInstance().getRackByPath(self->rackPath_);
                if (fresh == nullptr) {
                    showRackPresetErrorAsync("Save Rack Preset Failed", "Rack no longer exists.");
                    return;
                }
                auto& mgr = magda::PresetManager::getInstance();
                if (!mgr.saveRackPreset(*fresh, name)) {
                    showRackPresetErrorAsync("Save Rack Preset Failed", mgr.getLastError());
                    return;
                }
                if (auto* live = magda::TrackManager::getInstance().getRackByPath(self->rackPath_))
                    live->presetName = name;
                self->currentPresetName_ = name;
                self->presetSelector_->setPresetName(name);
            };

            if (magda::PresetManager::getInstance().getRackPresets().contains(name)) {
                juce::AlertWindow::showAsync(
                    juce::MessageBoxOptions()
                        .withIconType(juce::MessageBoxIconType::QuestionIcon)
                        .withTitle("Overwrite Rack Preset?")
                        .withMessage("\"" + name + "\" already exists. Overwrite?")
                        .withButton("Overwrite", 1)
                        .withButton("Cancel", 0),
                    [doSave](int r) {
                        if (r == 1)
                            doSave();
                    });
            } else {
                doSave();
            }
        }));
}

void RackComponent::saveCurrentRackPreset() {
    if (currentPresetName_.isEmpty())
        return;
    const auto* live = magda::TrackManager::getInstance().getRackByPath(rackPath_);
    if (live == nullptr)
        return;
    auto& pm = magda::PresetManager::getInstance();
    if (!pm.saveRackPreset(*live, currentPresetName_))
        showRackPresetErrorAsync("Save Rack Preset Failed", pm.getLastError());
}

void RackComponent::loadRackPresetByName(const juce::String& presetName) {
    auto& pm = magda::PresetManager::getInstance();
    magda::RackInfo preset;
    if (!pm.loadRackPreset(presetName, preset)) {
        showRackPresetErrorAsync("Load Rack Preset Failed", pm.getLastError());
        return;
    }
    applyLoadedRackPreset(preset);
}

void RackComponent::chooseRackPresetFile() {
    choosePresetFile(
        "Load Rack Preset", magda::PresetManager::getInstance().getRacksDirectory(),
        [self = juce::Component::SafePointer<RackComponent>(this)](const juce::File& file) {
            if (self == nullptr)
                return;
            auto& pm = magda::PresetManager::getInstance();
            magda::RackInfo preset;
            if (!pm.loadRackPresetFile(file, preset)) {
                showRackPresetErrorAsync("Load Rack Preset Failed", pm.getLastError());
                return;
            }
            self->applyLoadedRackPreset(preset);
        });
}

void RackComponent::applyLoadedRackPreset(const magda::RackInfo& preset) {
    // The preset carries its name into the model, and the rebuild this triggers shows it.
    if (!magda::TrackManager::getInstance().applyRackPreset(rackPath_, preset))
        showRackPresetErrorAsync("Load Rack Preset Failed", "Failed to apply preset to live rack.");
}

}  // namespace magda::daw::ui
