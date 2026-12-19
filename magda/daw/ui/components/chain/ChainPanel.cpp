// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ChainPanel.hpp"

#include <algorithm>
#include <functional>
#include <iterator>
#include <ranges>

#include "ChainNodePathDrag.hpp"
#include "DeviceSlotComponent.hpp"
#include "NodeComponent.hpp"
#include "PluginDrop.hpp"
#include "RackComponent.hpp"
#include "audio/plugins/MagdaSamplerPlugin.hpp"
#include "audio/plugins/MidiChordEnginePlugin.hpp"
#include "core/DeviceInfo.hpp"
#include "core/GestureRouter.hpp"
#include "core/MacroInfo.hpp"
#include "core/ModInfo.hpp"
#include "core/PresetDrops.hpp"
#include "core/RangesHelpers.hpp"
#include "core/SelectionManager.hpp"
#include "core/TrackCommands.hpp"
#include "core/UndoManager.hpp"
#include "engine/AudioEngine.hpp"
#include "engine/PluginService.hpp"
#include "ui/components/common/InternalFileDrag.hpp"
#include "ui/debug/DebugSettings.hpp"
#include "ui/panels/content/PluginBrowserContent.hpp"
#include "ui/state/ExpandedFaceplate.hpp"
#include "ui/themes/ActiveTheme.hpp"

namespace magda::daw::ui {

namespace {
bool dragObjectToChainNodePath(const juce::DynamicObject& obj, magda::ChainNodePath& path) {
    path = {};
    const auto type = obj.getProperty("type").toString();
    if (type != "chainElement" && type != "chainElements")
        return false;

    const auto decoded = readChainNodePathFromDragInfo(obj);
    if (!decoded)
        return false;
    path = *decoded;
    return true;
}

bool dragObjectToChainNodePathAt(const juce::DynamicObject& obj, int index,
                                 magda::ChainNodePath& path) {
    path = {};
    const auto decoded = readChainNodePathFromDragInfo(obj, index);
    if (!decoded)
        return false;
    path = *decoded;
    return true;
}

std::vector<magda::ChainNodePath> dragObjectToChainNodePaths(const juce::DynamicObject& obj) {
    std::vector<magda::ChainNodePath> paths;
    const auto count = static_cast<int>(obj.getProperty("pathCount"));
    for (int i = 0; i < count; ++i) {
        magda::ChainNodePath path;
        if (dragObjectToChainNodePathAt(obj, i, path))
            paths.push_back(path);
    }

    if (paths.empty()) {
        magda::ChainNodePath path;
        if (dragObjectToChainNodePath(obj, path))
            paths.push_back(path);
    }
    return paths;
}
}  // namespace

//==============================================================================
// ZoomableViewport - Viewport that supports Cmd+scroll for zooming
//==============================================================================
class ChainPanel::ZoomableViewport : public juce::Viewport {
  public:
    explicit ZoomableViewport(ChainPanel& owner) : owner_(owner) {}

    void mouseWheelMove(const juce::MouseEvent& event,
                        const juce::MouseWheelDetails& wheel) override {
        const auto gesture = magda::GestureRouter::getInstance().resolve(
            magda::GestureContext::Chain, wheel, event.mods, event.getPosition());
        if (gesture.type == magda::GestureActionType::ZoomHorizontal) {
            owner_.setZoomLevel(owner_.getZoomLevel() + gesture.magnitude);
        } else {
            Viewport::mouseWheelMove(event, wheel);
        }
    }

  private:
    ChainPanel& owner_;
};

//==============================================================================
// ElementSlotsContainer - Custom container that paints arrows between chain elements
//==============================================================================
class ChainPanel::ElementSlotsContainer : public juce::Component,
                                          public juce::DragAndDropTarget,
                                          public juce::FileDragAndDropTarget {
  public:
    explicit ElementSlotsContainer(ChainPanel& owner) : owner_(owner) {}

    void setElementSlots(const std::vector<std::unique_ptr<NodeComponent>>* slots) {
        elementSlots_ = slots;
    }

    void mouseDown(const juce::MouseEvent& /*e*/) override {
        // Click on empty area - clear device selection
        owner_.clearDeviceSelection();
    }

    void mouseMove(const juce::MouseEvent&) override {
        // Check if drop state is stale (drag was cancelled)
        checkAndResetStaleDropState();
    }

    void mouseEnter(const juce::MouseEvent&) override {
        // Check if drop state is stale (drag was cancelled while outside)
        checkAndResetStaleDropState();
    }

    void mouseWheelMove(const juce::MouseEvent& event,
                        const juce::MouseWheelDetails& wheel) override {
        const auto gesture = magda::GestureRouter::getInstance().resolve(
            magda::GestureContext::Chain, wheel, event.mods, event.getPosition());
        if (gesture.type == magda::GestureActionType::ZoomHorizontal) {
            owner_.setZoomLevel(owner_.getZoomLevel() + gesture.magnitude);
        } else {
            Component::mouseWheelMove(event, wheel);
        }
    }

    void paint(juce::Graphics& g) override {
        if (!elementSlots_)
            return;

        const bool appendHighlighted =
            owner_.dragInsertIndex_ == static_cast<int>(elementSlots_->size()) ||
            owner_.dropInsertIndex_ == static_cast<int>(elementSlots_->size());
        owner_.addDeviceButton_.setHighlighted(appendHighlighted);

        // Draw insertion indicator during drag (reorder or drop)
        if (owner_.dragInsertIndex_ >= 0 || owner_.dropInsertIndex_ >= 0) {
            int indicatorIndex =
                owner_.dragInsertIndex_ >= 0 ? owner_.dragInsertIndex_ : owner_.dropInsertIndex_;
            int indicatorX = owner_.calculateIndicatorX(indicatorIndex);
            g.setColour(ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY));
            g.fillRect(indicatorX - 2, 0, 4, getHeight());
        }

        // Draw ghost image during drag
        if (owner_.dragGhostImage_.isValid()) {
            g.setOpacity(0.6f);
            int ghostX = owner_.dragMousePos_.x - owner_.dragGhostImage_.getWidth() / 2;
            int ghostY = owner_.dragMousePos_.y - owner_.dragGhostImage_.getHeight() / 2;
            g.drawImageAt(owner_.dragGhostImage_, ghostX, ghostY);
            g.setOpacity(1.0f);
        }
    }

    // DragAndDropTarget implementation
    bool isInterestedInDragSource(const SourceDetails& details) override {
        // Accept plugin drops if we have a valid chain
        if (!owner_.hasChain_) {
            return false;
        }
        if (auto* obj = details.description.getDynamicObject()) {
            auto type = obj->getProperty("type").toString();
            // Linux: the media browser drags preset rows as {type:"files",paths:[...]}.
            if (type == "files")
                return anyDroppableFile(magda::dnd::filesDragPaths(details.description));
            return type == "plugin" || type == "chainElement" || type == "chainElements";
        }
        return false;
    }

    void itemDragEnter(const SourceDetails& details) override {
        owner_.dropInsertIndex_ = owner_.calculateInsertIndex(details.localPosition.x);
        owner_.startTimerHz(10);  // Start timer to detect stale drop state
        owner_.resized();         // Trigger relayout to add left padding
        repaint();
    }

    void itemDragMove(const SourceDetails& details) override {
        owner_.dropInsertIndex_ = owner_.calculateInsertIndex(details.localPosition.x);
        repaint();
    }

    void itemDragExit(const SourceDetails&) override {
        owner_.dropInsertIndex_ = -1;
        owner_.stopTimer();
        owner_.resized();  // Trigger relayout to remove left padding
        repaint();
    }

    void itemDropped(const SourceDetails& details) override {
        // Capture everything we need before touching owner_, because
        // addDeviceToChainByPath triggers a UI rebuild that may destroy
        // this container and the owning ChainPanel (use-after-free crash).
        magda::DeviceInfo device;
        bool validDrop = false;
        auto chainPath = owner_.chainPath_;
        int insertIndex = owner_.dropInsertIndex_ >= 0 ? owner_.dropInsertIndex_
                                                       : static_cast<int>(elementSlots_->size());
        bool shouldScrollToEnd = insertIndex >= static_cast<int>(elementSlots_->size());
        auto safeOwner = juce::Component::SafePointer<ChainPanel>(&owner_);

        if (auto* obj = details.description.getDynamicObject()) {
            const auto type = obj->getProperty("type").toString();
            if (type == "files") {
                dropFiles(magda::dnd::filesDragPaths(details.description));
                return;
            }
            if (type == "chainElement" || type == "chainElements") {
                auto sourcePaths = dragObjectToChainNodePaths(*obj);
                if (!sourcePaths.empty()) {
                    owner_.dropInsertIndex_ = -1;
                    owner_.stopTimer();
                    owner_.resized();
                    repaint();

                    juce::MessageManager::callAsync(
                        [sourcePaths, chainPath, insertIndex, safeOwner, shouldScrollToEnd]() {
                            auto command = std::make_unique<magda::MoveChainElementsCommand>(
                                sourcePaths, chainPath, insertIndex);
                            auto* moveCommand = command.get();
                            magda::UndoManager::getInstance().executeCommand(std::move(command));
                            if (moveCommand->didMove() && shouldScrollToEnd && safeOwner != nullptr)
                                safeOwner->scrollToEndAsync();
                        });
                    return;
                }
            }

            if (type != "plugin") {
                owner_.dropInsertIndex_ = -1;
                owner_.stopTimer();
                owner_.resized();
                repaint();
                return;
            }

            device = deviceInfoFromPluginDrag(*obj);
            validDrop = true;
        }

        // Clear drop state before the TrackManager call (which triggers rebuild)
        owner_.dropInsertIndex_ = -1;
        owner_.stopTimer();

        if (validDrop) {
            DBG("Dropped plugin: " + juce::String(device.name) + " into chain at index " +
                juce::String(insertIndex));
            // This may destroy 'this' and owner_ — do not access any members after.
            // Opening the editor on drop (when the preference is on) is handled
            // centrally by AudioBridge via TrackManager's deviceAdded hook.
            magda::TrackManager::getInstance().addDeviceToChainByPath(chainPath, device,
                                                                      insertIndex);
            if (shouldScrollToEnd && safeOwner != nullptr)
                safeOwner->scrollToEndAsync();
            return;
        }

        // Only reached if drop was not valid
        owner_.resized();
        repaint();
    }

    // FileDragAndDropTarget: macOS and Windows deliver a media-browser drag here (#3416).
    bool isInterestedInFileDrag(const juce::StringArray& files) override {
        return owner_.hasChain_ && anyDroppableFile(files);
    }

    void fileDragEnter(const juce::StringArray&, int x, int /*y*/) override {
        owner_.dropInsertIndex_ = owner_.calculateInsertIndex(x);
        owner_.startTimerHz(10);
        owner_.resized();
        repaint();
    }

    void fileDragMove(const juce::StringArray&, int x, int /*y*/) override {
        owner_.dropInsertIndex_ = owner_.calculateInsertIndex(x);
        repaint();
    }

    void fileDragExit(const juce::StringArray&) override {
        owner_.dropInsertIndex_ = -1;
        owner_.stopTimer();
        owner_.resized();
        repaint();
    }

    void filesDropped(const juce::StringArray& files, int /*x*/, int /*y*/) override {
        dropFiles(files);
    }

  private:
    static bool anyDroppableFile(const juce::StringArray& files) {
        return std::ranges::any_of(files, isChainDroppableFile);
    }

    // Loads each preset, and a new Sampler for each sample, into this chain at the drop
    // position, keeping a multi-file drop in order. Runs after the drop returns: the edit
    // rebuilds the panel this container belongs to.
    void dropFiles(const juce::StringArray& files) {
        const auto chainPath = owner_.chainPath_;
        const int insertIndex = owner_.dropInsertIndex_ >= 0
                                    ? owner_.dropInsertIndex_
                                    : static_cast<int>(elementSlots_->size());
        owner_.dropInsertIndex_ = -1;
        owner_.stopTimer();
        owner_.resized();
        repaint();

        juce::MessageManager::callAsync([files, chainPath, insertIndex]() {
            dropFilesIntoChain(files, chainPath, insertIndex);
        });
    }

    void checkAndResetStaleDropState() {
        if (owner_.dropInsertIndex_ >= 0) {
            if (auto* container = juce::DragAndDropContainer::findParentDragContainerFor(this)) {
                if (!container->isDragAndDropActive()) {
                    owner_.dropInsertIndex_ = -1;
                    owner_.resized();
                    repaint();
                }
            }
        }
    }

    ChainPanel& owner_;
    const std::vector<std::unique_ptr<NodeComponent>>* elementSlots_ = nullptr;
};

//==============================================================================
// ChainPanel
//==============================================================================

ChainPanel::ChainPanel()
    : elementViewport_(std::make_unique<ZoomableViewport>(*this)),
      elementSlotsContainer_(std::make_unique<ElementSlotsContainer>(*this)) {
    // No header - controls are on the chain row

    // Listen for debug settings changes
    DebugSettings::getInstance().addListener([this]() {
        // Force all element slots to update their fonts
        for (auto& slot : elementSlots_) {
            slot->resized();
            slot->repaint();
        }
        resized();
        repaint();
    });

    onLayoutChanged = [this]() {
        // Recalculate container size when a slot's size changes (e.g., panel toggle)
        resized();
        repaint();
        if (auto* parent = getParentComponent()) {
            parent->resized();
            parent->repaint();
        }
    };

    // Viewport for horizontal scrolling of element slots
    elementViewport_->setViewedComponent(elementSlotsContainer_.get(), false);
    // Scrolls horizontally through scrollBar_, which takes no height from the slots.
    elementViewport_->setScrollBarsShown(false, false, false, true);
    addAndMakeVisible(*elementViewport_);
    scrollBar_ = std::make_unique<ViewportScrollBar>(*elementViewport_);
    addAndMakeVisible(*scrollBar_);

    // The add slot ends the chain, so an empty chain shows only it.
    addDeviceButton_.setTooltip("Add a device to this chain");
    addDeviceButton_.onClick = [this]() { onAddDeviceClicked(); };
    elementSlotsContainer_->addAndMakeVisible(addDeviceButton_);
    lookAndFeelChanged();

    setVisible(false);
}

ChainPanel::~ChainPanel() {
    stopTimer();
}

void ChainPanel::paintContent(juce::Graphics& /*g*/, juce::Rectangle<int> /*contentArea*/) {
    // Chain panels no longer have chain-level mods/macros - these are at rack level only
}

void ChainPanel::paintNodeFrame(juce::Graphics& g, juce::Rectangle<int> bounds,
                                int /*headerHeight*/) {
    g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_WELL));
    g.fillRect(bounds);
    g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_LINE));
    g.fillRect(bounds.withWidth(1));
}

void ChainPanel::resizedContent(juce::Rectangle<int> /*contentArea*/) {
    // The base insets content for a bordered frame; the viewport wants its own padding, at the
    // sides and below for the scrollbar. None above: a nested device needs the height (#3144).
    auto contentArea =
        getLocalBounds().withTrimmedLeft(1).reduced(PADDING, 0).withTrimmedBottom(PADDING);
    elementViewport_->setBounds(contentArea);

    // Calculate total width needed for all element slots
    int totalWidth = calculateTotalContentWidth();
    const int containerHeight = contentArea.getHeight();
    scrollBar_->setBounds(contentArea.getX(), contentArea.getBottom(), contentArea.getWidth(),
                          PADDING);

    // Set container size and update element slots reference for arrow painting
    elementSlotsContainer_->setSize(totalWidth, containerHeight);
    elementSlotsContainer_->setElementSlots(&elementSlots_);

    // Add left padding during drag/drop to show insertion indicator before first element
    bool isDraggingOrDropping = dragOriginalIndex_ >= 0 || dropInsertIndex_ >= 0;
    int x = isDraggingOrDropping ? DRAG_LEFT_PADDING : 0;

    // Layout element slots inside the container with zoom applied
    int scaledArrowWidth = getScaledWidth(ARROW_WIDTH);
    for (auto& slot : elementSlots_) {
        int slotWidth = getScaledWidth(slot->getPreferredWidth());
        slot->setBounds(x, 0, slotWidth, containerHeight);
        x += slotWidth + scaledArrowWidth;
    }

    addDeviceButton_.setBounds(x, 0, getScaledWidth(APPEND_ZONE_WIDTH), containerHeight);
    scrollBar_->sync();
}

int ChainPanel::calculateTotalContentWidth() const {
    // The append zone sits past the last slot, where calculateAppendZoneX()
    // already ends.
    return calculateAppendZoneX() + getScaledWidth(APPEND_ZONE_WIDTH);
}

int ChainPanel::getContentWidth() const {
    return calculateTotalContentWidth() + 1 + 2 * PADDING;
}

int ChainPanel::getMinimumContentWidth() const {
    // A rack's preferred width is already fitted to this panel, so it reports its own minimum.
    int widest = 0;
    for (const auto& slot : elementSlots_) {
        const int minimum = slot->getMinimumWidth();
        widest =
            juce::jmax(widest, getScaledWidth(minimum > 0 ? minimum : slot->getPreferredWidth()));
    }
    return widest + getScaledWidth(ARROW_WIDTH) + getScaledWidth(APPEND_ZONE_WIDTH) + 1 +
           2 * PADDING;
}

void ChainPanel::setMaxWidth(int maxWidth) {
    maxWidth_ = maxWidth;
    applyMaxWidthToSlots();
}

void ChainPanel::applyMaxWidthToSlots() {
    // Each element may fill the viewport on its own; past that this panel scrolls.
    const int chrome =
        getScaledWidth(ARROW_WIDTH) + getScaledWidth(APPEND_ZONE_WIDTH) + 1 + 2 * PADDING;
    const int room = maxWidth_ > 0 ? juce::jmax(1, maxWidth_ - chrome) : 0;
    for (auto& slot : elementSlots_)
        slot->setAvailableWidth(room);
}

void ChainPanel::setZoomLevel(float zoom) {
    DBG("ChainPanel::setZoomLevel - requested=" << zoom << " current=" << zoomLevel_);
    float newZoom = juce::jlimit(MIN_ZOOM, MAX_ZOOM, zoom);
    if (std::abs(zoomLevel_ - newZoom) > 0.001f) {
        zoomLevel_ = newZoom;
        DBG("  -> Zoom changed to " << zoomLevel_);
        resized();
        repaint();
        if (onLayoutChanged) {
            onLayoutChanged();
        }
    } else {
        DBG("  -> No change (clamped to " << newZoom << ")");
    }
}

void ChainPanel::resetZoom() {
    setZoomLevel(1.0f);
}

int ChainPanel::getScaledWidth(int width) const {
    return static_cast<int>(std::round(width * zoomLevel_));
}

void ChainPanel::lookAndFeelChanged() {
    if (scrollBar_ != nullptr)
        scrollBar_->setColour(juce::ScrollBar::thumbColourId,
                              ActiveTheme::getColour(ActiveTheme::DEVICE_LINE2));
    repaint();
}

void ChainPanel::mouseEnter(const juce::MouseEvent&) {
    DBG("ChainPanel::mouseEnter - visible=" << (isVisible() ? "yes" : "no")
                                            << " bounds=" << getBounds().toString());
}

void ChainPanel::mouseWheelMove(const juce::MouseEvent& event,
                                const juce::MouseWheelDetails& wheel) {
    const auto gesture = magda::GestureRouter::getInstance().resolve(
        magda::GestureContext::Chain, wheel, event.mods, event.getPosition());
    if (gesture.type == magda::GestureActionType::ZoomHorizontal) {
        setZoomLevel(zoomLevel_ + gesture.magnitude);
    } else {
        NodeComponent::mouseWheelMove(event, wheel);
    }
}

void ChainPanel::onDeviceLayoutChanged() {
    // Recalculate container size and relayout
    resized();
    repaint();
    // Notify parent (RackComponent) that our preferred width may have changed
    if (onLayoutChanged) {
        onLayoutChanged();
    }
}

// Show a chain with full path context (for proper nesting)
void ChainPanel::showChain(const magda::ChainNodePath& chainPath) {
    DBG("ChainPanel::showChain - received path with " << chainPath.steps.size() << " steps");
    for (size_t i = 0; i < chainPath.steps.size(); ++i) {
        DBG("  step[" << i << "]: type=" << static_cast<int>(chainPath.steps[i].type)
                      << ", id=" << chainPath.steps[i].id);
    }

    // The expansion moves to the device at its position in the new chain (#3589). The old slots
    // go first, so it is pending when the new slot is built.
    const auto expandedTo =
        chainPath != chainPath_ ? expansionTargetIn(chainPath) : magda::ChainNodePath{};
    if (expandedTo.isValid()) {
        const auto expandedFrom = magda::ExpandedFaceplate::getInstance().device();
        unfocusAllComponents();
        elementSlots_.clear();
        magda::ExpandedFaceplate::getInstance().follow(expandedFrom, expandedTo);
    }

    chainPath_ = chainPath;
    trackId_ = chainPath.trackId;

    // Extract rackId and chainId from the path
    // The path should end with a Chain step
    if (!chainPath.steps.empty()) {
        for (const auto& step : chainPath.steps) {
            if (magda::isRackStep(step.type)) {
                rackId_ = step.id;
            } else if (magda::isChainStep(step.type)) {
                chainId_ = step.id;
            }
        }
    }

    hasChain_ = true;

    // Update name from chain data (using the top-level rack ID for now)
    // For deeply nested chains, we'd need to walk the path
    auto resolved = magda::TrackManager::getInstance().resolvePath(chainPath);
    DBG("  resolved.valid=" << (resolved.valid ? "yes" : "no")
                            << " resolved.chain=" << (resolved.chain ? "found" : "nullptr"));
    if (resolved.valid && resolved.chain) {
        setNodeName(resolved.chain->name);
        setBypassed(resolved.chain->bypassed);
    }

    rebuildElementSlots();
    setVisible(true);
    resized();
    repaint();
}

// Legacy: show a chain by IDs (computes path internally)
void ChainPanel::showChain(magda::TrackId trackId, magda::RackId rackId, magda::ChainId chainId) {
    // Build the path from IDs and call the path-based version
    auto chainPath = magda::ChainNodePath::chain(trackId, rackId, chainId);
    showChain(chainPath);
}

void ChainPanel::refresh() {
    if (!hasChain_)
        return;

    // Update name from chain data using path-based resolution
    auto resolved = magda::TrackManager::getInstance().resolvePath(chainPath_);
    if (resolved.valid && resolved.chain) {
        setNodeName(resolved.chain->name);
    }

    rebuildElementSlots();
    resized();
    repaint();
}

void ChainPanel::updateParamIndicators() {
    // Refresh each device slot's modulation indicators so a rack-macro value
    // change actually moves the param movement bar on the contained devices.
    // A bare deviceSlot->repaint() would mark the slot dirty but leave the
    // ParamSlotComponent children's paintOverChildren rendering stale macro
    // values; updateParamModulation walks ParamGrid → ParamSlots and calls
    // repaint per slot, mirroring the top-level-device path.
    for (auto& slot : elementSlots_) {
        if (auto* deviceSlot = dynamic_cast<DeviceSlotComponent*>(slot.get())) {
            deviceSlot->updateParamModulation();
        }
    }
}

void ChainPanel::clear() {
    DBG("ChainPanel::clear() called - chainId=" << chainId_ << " rackId=" << rackId_);
    // Unfocus any child components before destroying them to prevent use-after-free
    unfocusAllComponents();

    hasChain_ = false;
    elementSlots_.clear();
    setVisible(false);
}

magda::ChainNodePath ChainPanel::expansionTargetIn(const magda::ChainNodePath& chain) const {
    const auto& expanded = magda::ExpandedFaceplate::getInstance();
    if (!hasChain_ || !expanded.isActive())
        return {};
    const auto& tracks = magda::TrackManager::getInstance();
    const auto* from = tracks.resolvePath(chainPath_).chain;
    const auto* to = tracks.resolvePath(chain).chain;
    if (from == nullptr || to == nullptr)
        return {};
    const auto isExpanded = [&](const magda::ChainElement& element) {
        return magda::isDevice(element) &&
               chainPath_.withDevice(magda::getDevice(element).id) == expanded.device();
    };
    const auto at = std::ranges::find_if(from->elements, isExpanded);
    if (at == from->elements.end())
        return {};
    const auto index = static_cast<std::size_t>(std::distance(from->elements.begin(), at));
    if (index >= to->elements.size() || !magda::isDevice(to->elements[index]))
        return {};
    return chain.withDevice(magda::getDevice(to->elements[index]).id);
}

void ChainPanel::rebuildElementSlots() {
    if (!hasChain_) {
        unfocusAllComponents();
        elementSlots_.clear();
        return;
    }

    // Use path-based resolution to support nested chains at any depth
    auto resolved = magda::TrackManager::getInstance().resolvePath(chainPath_);
    if (!resolved.valid || !resolved.chain) {
        DBG("ChainPanel::rebuildElementSlots - chain not found via path!");
        unfocusAllComponents();
        elementSlots_.clear();
        return;
    }
    const auto* chain = resolved.chain;

    // Smart rebuild: preserve existing slots, only add/remove as needed
    std::vector<std::unique_ptr<NodeComponent>> newSlots;

    for (const auto& element : chain->elements) {
        if (magda::isDevice(element)) {
            const auto& device = magda::getDevice(element);

            // Reuse the existing slot for this device rather than rebuilding it.
            const auto showsThisDevice = [&device](const auto& slot) {
                const auto* deviceSlot = dynamic_cast<const DeviceSlotComponent*>(slot.get());
                return deviceSlot != nullptr && deviceSlot->getDeviceId() == device.id;
            };
            const auto existing = std::ranges::find_if(elementSlots_, showsThisDevice);

            if (existing != elementSlots_.end()) {
                auto* existingDeviceSlot = static_cast<DeviceSlotComponent*>(existing->get());
                existingDeviceSlot->updateFromDevice(device);
                existingDeviceSlot->setNodePath(chainPath_.withDevice(device.id));
                newSlots.push_back(std::move(*existing));
                elementSlots_.erase(existing);
            } else {
                // Create new slot for new device
                auto slot = std::make_unique<DeviceSlotComponent>(device);
                // Set the full path - this is used by all path-based operations
                slot->setNodePath(chainPath_.withDevice(device.id));
                // Wire up device-specific callbacks
                slot->onDeviceLayoutChanged = [this]() { onDeviceLayoutChanged(); };
                elementSlotsContainer_->addAndMakeVisible(*slot);
                newSlots.push_back(std::move(slot));
            }
        } else if (magda::isRack(element)) {
            const auto& rack = magda::getRack(element);

            // Build the path for this nested rack
            auto nestedRackPath = chainPath_.withRack(rack.id);
            DBG("ChainPanel::rebuildElementSlots - creating nestedRackPath for rack id="
                << rack.id);
            DBG("  chainPath_ has " << chainPath_.steps.size()
                                    << " steps, trackId=" << chainPath_.trackId);
            DBG("  nestedRackPath has " << nestedRackPath.steps.size() << " steps");

            // Reuse the existing component for this rack rather than rebuilding it.
            const auto showsThisRack = [&rack](const auto& slot) {
                const auto* rackComp = dynamic_cast<const RackComponent*>(slot.get());
                return rackComp != nullptr && rackComp->getRackId() == rack.id;
            };
            const auto existing = std::ranges::find_if(elementSlots_, showsThisRack);

            if (existing != elementSlots_.end()) {
                auto* existingRackComp = static_cast<RackComponent*>(existing->get());
                existingRackComp->updateFromRack(rack);
                existingRackComp->setNodePath(nestedRackPath);
                newSlots.push_back(std::move(*existing));
                elementSlots_.erase(existing);
            } else {
                // Create new RackComponent for nested rack (with path context)
                auto rackComp = std::make_unique<RackComponent>(nestedRackPath, rack);
                rackComp->setNodePath(nestedRackPath);
                rackComp->onLayoutChanged = [this]() { onDeviceLayoutChanged(); };
                elementSlotsContainer_->addAndMakeVisible(*rackComp);
                newSlots.push_back(std::move(rackComp));
            }
        }
    }

    // Unfocus before destroying remaining old slots (elements that were removed)
    if (!elementSlots_.empty()) {
        unfocusAllComponents();
    }

    // Move new slots to member variable (old slots are destroyed here)
    elementSlots_ = std::move(newSlots);

    // Wire up drag-to-reorder callbacks for all element slots
    // Use SafePointer because moveElementInChainByPath triggers rebuild which may destroy this
    auto safeThis = juce::Component::SafePointer<ChainPanel>(this);

    for (auto& slot : elementSlots_) {
        // Wire up zoom callback (Cmd+scroll on any node forwards to ChainPanel)
        slot->onZoomDelta = [safeThis](float delta) {
            if (safeThis != nullptr) {
                safeThis->setZoomLevel(safeThis->getZoomLevel() + delta);
            }
        };

        slot->onDragStart = [safeThis](NodeComponent* node, const juce::MouseEvent&) {
            if (safeThis == nullptr)
                return;
            safeThis->draggedElement_ = node;
            safeThis->dragOriginalIndex_ = safeThis->findElementIndex(node);
            safeThis->dragInsertIndex_ = safeThis->dragOriginalIndex_;
            // Capture ghost image and make original semi-transparent
            safeThis->dragGhostImage_ = node->createComponentSnapshot(node->getLocalBounds());
            node->setAlpha(0.4f);
            safeThis->startTimerHz(10);  // Start timer to detect stale drag state
            // Re-layout to add left padding for drop indicator
            safeThis->resized();
        };

        slot->onDragMove = [safeThis](NodeComponent*, const juce::MouseEvent& e) {
            if (safeThis == nullptr)
                return;
            auto pos = e.getEventRelativeTo(safeThis->elementSlotsContainer_.get()).getPosition();
            safeThis->dragInsertIndex_ = safeThis->calculateInsertIndex(pos.x);
            safeThis->dragMousePos_ = pos;
            safeThis->elementSlotsContainer_->repaint();
        };

        slot->onDragEnd = [safeThis](NodeComponent* node, const juce::MouseEvent&) {
            if (safeThis == nullptr)
                return;

            // Restore alpha and clear ghost
            node->setAlpha(1.0f);
            safeThis->dragGhostImage_ = juce::Image();
            safeThis->stopTimer();

            safeThis->draggedElement_ = nullptr;
            safeThis->dragOriginalIndex_ = -1;
            safeThis->dragInsertIndex_ = -1;

            safeThis->resized();
            safeThis->elementSlotsContainer_->repaint();
        };
    }
    applyMaxWidthToSlots();
}

void ChainPanel::onAddDeviceClicked() {
    if (!hasChain_)
        return;

    juce::PopupMenu menu;

    // --- Internal (built-in) plugins from shared list ---
    auto internals = magda::daw::ui::PluginBrowserContent::getInternalPlugins();
    juce::PopupMenu internalMenu;
    int itemId = 1;
    for (const auto& entry : internals) {
        internalMenu.addItem(itemId++, entry.name);
    }
    menu.addSubMenu("Internal", internalMenu);

    // --- External plugins from KnownPluginList ---
    const auto externalPlugins = magda::PluginService::getInstance().preferredTypes();

    if (!externalPlugins.isEmpty()) {
        // Group by manufacturer
        std::map<juce::String, juce::PopupMenu> byManufacturer;
        for (int i = 0; i < externalPlugins.size(); ++i) {
            const auto& desc = externalPlugins[i];
            auto manufacturer = desc.manufacturerName.isEmpty() ? "Unknown" : desc.manufacturerName;
            byManufacturer[manufacturer].addItem(1000 + static_cast<int>(i), desc.name);
        }
        for (auto& [manufacturer, subMenu] : byManufacturer) {
            menu.addSubMenu(manufacturer, subMenu);
        }
    }

    menu.addSeparator();
    menu.addItem(10000, "Create Rack");

    auto safeThis = juce::Component::SafePointer<ChainPanel>(this);
    auto chainPath = chainPath_;

    auto capturedPlugins =
        std::make_shared<juce::Array<juce::PluginDescription>>(std::move(externalPlugins));
    auto capturedInternals =
        std::make_shared<std::vector<magda::daw::ui::PluginBrowserInfo>>(std::move(internals));

    menu.showMenuAsync(juce::PopupMenu::Options(), [safeThis, chainPath, capturedPlugins,
                                                    capturedInternals](int result) {
        if (result == 0)
            return;

        if (result == 10000) {
            magda::TrackManager::getInstance().addRackToChainByPath(chainPath);
            if (safeThis != nullptr) {
                safeThis->rebuildElementSlots();
                safeThis->resized();
                safeThis->repaint();
            }
            return;
        }

        magda::DeviceInfo device;

        if (result >= 1 && result <= static_cast<int>(capturedInternals->size())) {
            // Internal plugin
            const auto& entry = (*capturedInternals)[static_cast<size_t>(result - 1)];
            device.name = entry.name;
            device.manufacturer = "MAGDA";
            device.pluginId = entry.uniqueId;
            device.isInstrument = entry.category == "Instrument";
            if (entry.subcategory == "MIDI")
                device.deviceType = magda::DeviceType::MIDI;
            else if (entry.category == "Instrument")
                device.deviceType = magda::DeviceType::Instrument;
            device.format = magda::PluginFormat::Internal;
        } else if (result >= 1000) {
            // External plugin
            int idx = result - 1000;
            if (idx < 0 || idx >= static_cast<int>(capturedPlugins->size()))
                return;
            const auto& desc = (*capturedPlugins)[idx];
            device.name = desc.name;
            device.manufacturer = desc.manufacturerName;
            device.pluginId = desc.createIdentifierString();
            device.isInstrument = desc.isInstrument;
            device.uniqueId = desc.createIdentifierString();
            device.fileOrIdentifier = desc.fileOrIdentifier;
            if (desc.pluginFormatName == "VST3")
                device.format = magda::PluginFormat::VST3;
            else if (desc.pluginFormatName == "AU" || desc.pluginFormatName == "AudioUnit")
                device.format = magda::PluginFormat::AU;
            else if (desc.pluginFormatName == "LV2")
                device.format = magda::PluginFormat::LV2;
            else
                device.format = magda::PluginFormat::Internal;
        } else {
            return;
        }

        magda::TrackManager::getInstance().addDeviceToChainByPath(chainPath, device);
        if (safeThis != nullptr) {
            safeThis->rebuildElementSlots();
            safeThis->resized();
            safeThis->repaint();
            safeThis->scrollToEndAsync();
        }
    });
}

void ChainPanel::scrollToEndAsync() {
    auto safeThis = juce::Component::SafePointer<ChainPanel>(this);
    juce::MessageManager::callAsync([safeThis]() {
        if (safeThis == nullptr || safeThis->elementViewport_ == nullptr ||
            safeThis->elementSlotsContainer_ == nullptr)
            return;

        safeThis->resized();
        const int maxX = juce::jmax(0, safeThis->elementSlotsContainer_->getWidth() -
                                           safeThis->elementViewport_->getWidth());
        safeThis->elementViewport_->setViewPosition(maxX,
                                                    safeThis->elementViewport_->getViewPositionY());
    });
}

void ChainPanel::clearDeviceSelection() {
    selectedDeviceId_ = magda::INVALID_DEVICE_ID;
    for (auto& slot : elementSlots_) {
        slot->setSelected(false);
    }
    if (onDeviceSelected) {
        onDeviceSelected(magda::INVALID_DEVICE_ID);
    }
    // Clear centralized selection so re-selecting the same node works
    magda::SelectionManager::getInstance().clearChainNodeSelection();
}

void ChainPanel::onDeviceSlotSelected(magda::DeviceId deviceId) {
    // Exclusive selection - deselect all others
    selectedDeviceId_ = deviceId;
    for (auto& slot : elementSlots_) {
        if (auto* deviceSlot = dynamic_cast<DeviceSlotComponent*>(slot.get())) {
            deviceSlot->setSelected(deviceSlot->getDeviceId() == deviceId);
        } else {
            slot->setSelected(false);
        }
    }
    if (onDeviceSelected) {
        onDeviceSelected(deviceId);
    }
}

int ChainPanel::findElementIndex(NodeComponent* element) const {
    const auto isElement = [element](const auto& slot) { return slot.get() == element; };
    const auto match = std::ranges::find_if(elementSlots_, isElement);
    return match == elementSlots_.end()
               ? -1
               : static_cast<int>(std::ranges::distance(elementSlots_.begin(), match));
}

int ChainPanel::calculateInsertIndex(int mouseX) const {
    // The first slot whose midpoint the mouse has not passed; else after the last.
    const auto isPastMouse = [mouseX](const auto& slot) {
        return mouseX < slot->getX() + slot->getWidth() / 2;
    };
    const auto match = std::ranges::find_if(elementSlots_, isPastMouse);
    return static_cast<int>(std::ranges::distance(elementSlots_.begin(), match));
}

int ChainPanel::calculateIndicatorX(int index) const {
    if (elementSlots_.empty() && index == 0) {
        return calculateAppendZoneX();
    }

    // Before first element - center in the drag padding area
    if (index == 0) {
        return DRAG_LEFT_PADDING / 2;
    }

    if (index == static_cast<int>(elementSlots_.size())) {
        return calculateAppendZoneX();
    }

    // After previous element (use scaled arrow width)
    if (index > 0 && index <= static_cast<int>(elementSlots_.size())) {
        int scaledArrowWidth = getScaledWidth(ARROW_WIDTH);
        return elementSlots_[index - 1]->getRight() + scaledArrowWidth / 2;
    }

    // Fallback
    return DRAG_LEFT_PADDING / 2;
}

int ChainPanel::calculateAppendZoneX() const {
    // Drag/drop adds left padding, so the insertion indicator has room before
    // the first element.
    const bool isDraggingOrDropping = dragOriginalIndex_ >= 0 || dropInsertIndex_ >= 0;
    const int scaledArrowWidth = getScaledWidth(ARROW_WIDTH);
    const auto slotAndArrowWidth = [this, scaledArrowWidth](const auto& slot) {
        return getScaledWidth(slot->getPreferredWidth()) + scaledArrowWidth;
    };

    return std::ranges::fold_left(elementSlots_ | std::views::transform(slotAndArrowWidth),
                                  isDraggingOrDropping ? DRAG_LEFT_PADDING : 0, std::plus{});
}

void ChainPanel::timerCallback() {
    // Check if internal drag state is stale (drag was cancelled)
    if (dragInsertIndex_ >= 0 || draggedElement_ != nullptr) {
        // Check if any mouse button is still down - if not, the drag was cancelled
        if (!juce::Desktop::getInstance().getMainMouseSource().isDragging()) {
            if (draggedElement_) {
                draggedElement_->setAlpha(1.0f);
            }
            draggedElement_ = nullptr;
            dragOriginalIndex_ = -1;
            dragInsertIndex_ = -1;
            dragGhostImage_ = juce::Image();
            stopTimer();
            resized();
            elementSlotsContainer_->repaint();
            return;
        }
    }

    // Check if external drop state is stale (drag was cancelled)
    if (dropInsertIndex_ >= 0) {
        if (auto* container = juce::DragAndDropContainer::findParentDragContainerFor(
                elementSlotsContainer_.get())) {
            if (!container->isDragAndDropActive()) {
                dropInsertIndex_ = -1;
                stopTimer();
                resized();
                elementSlotsContainer_->repaint();
                return;
            }
        }
    }

    // No stale state, stop the timer
    if (dragInsertIndex_ < 0 && draggedElement_ == nullptr && dropInsertIndex_ < 0) {
        stopTimer();
    }
}

}  // namespace magda::daw::ui
