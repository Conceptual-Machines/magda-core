// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "core/DeviceInfo.hpp"
#include "params/ParamLinkResolver.hpp"

namespace magda::daw::audio {
class MagdaDevice;
}

namespace magda::daw::ui {

class DeviceParamLayout;

/**
 * @brief Adapter over a compiled-Faust device's inline curve view.
 *
 * Each compiled plugin that wants a custom curve view (LFO trace,
 * transfer curve, beat grid …) implements this interface so the slot
 * component never has to switch on concrete view types.
 */
class CompiledDevicePanel {
  public:
    virtual ~CompiledDevicePanel() = default;
    virtual juce::Component& component() = 0;
    virtual void updateFromDevice(const magda::DeviceInfo&) = 0;
    virtual void updateFromDevice(const magda::DeviceInfo& device, const ParamLinkContext*) {
        updateFromDevice(device);
    }
    /// The device rendering behind this slot, whichever engine holds it (#2585).
    /// The panel keeps the handle: its views poll the DSP on a timer, and the
    /// instance must not be freed under them by a plan rebuild.
    virtual void bindDevice(std::shared_ptr<magda::daw::audio::MagdaDevice> device) = 0;
    virtual void setOnParameterChanged(std::function<void(int slotIndex, float displayValue)>) = 0;
    virtual void setOnLinkRequested(std::function<void(int slotIndex, float amount)>) {}
    virtual void setOnLinkAmountChanged(std::function<void(int slotIndex, float amount)>) {}
    /// Host wiring: invoked when the panel wants the automation lane for one of
    /// its slots shown (e.g. a right-click "Show Automation Lane" on a control).
    virtual void setOnShowAutomationLane(std::function<void(int slotIndex)>) {}
    virtual int preferredHeight() const = 0;

    /// True when the panel wants the host slot to hide its param grid and
    /// give the panel the entire body area. Default false; the 8-band EQ
    /// flips this to expose a "collapse knobs" toggle so the curve can take
    /// the whole slot.
    virtual bool wantsFullBody() const {
        return false;
    }

    /// For a device whose faceplate turns its knobs' pages: called with the page to show.
    virtual void setOnPageRequested(std::function<void(int page)>) {}

    /// Called by the host slot wiring once. The panel invokes the callback
    /// whenever its preferred layout changes (e.g. user toggles collapsed),
    /// which triggers a parent `resized()` pass to honour the new request.
    virtual void setOnLayoutChanged(std::function<void()>) {}

    /// Resolves the device's mods and macros afresh on each call. A panel reads
    /// them through this rather than keeping a context, whose pointers a chain
    /// rebuild frees.
    virtual void setLinkContextProvider(std::function<std::optional<ParamLinkContext>()>) {}

    /// Called with the MIDI a playable faceplate sends its own track (its keys, its pedal).
    virtual void setOnAudition(std::function<void(const juce::MidiMessage&)>) {}

    /// Called with the part of the panel an expand button asks to lend to the arrangement.
    virtual void setOnExpandRequested(std::function<void(juce::Component& part)>) {}
    /// The part the header's expand button lends, for a spec with expandsFromHeader.
    virtual juce::Component* expandablePart() {
        return nullptr;
    }
    /// The part out in the arrangement, or null.
    virtual juce::Component* lentPart() const {
        return nullptr;
    }
    /// A lent part is back.
    virtual void expandablePartReturned() {}

    /// Whether the panel's overlaid editor is open; a grid placing its own cells lays out by it.
    virtual bool overlayOpen() const {
        return true;
    }
};

/**
 * @brief Presentation contract for a compiled plugin, complementing the
 *        audio-side CompiledPluginSpec.
 *
 * Kept here (UI module) so the audio registry never grows dependencies
 * on juce::Component / curve-view factories.
 */
struct CompiledPresentationSpec {
    const char* pluginId;
    int layoutCellCount;
    int layoutCellsPerRow;
    /// nullptr = no custom curve view; the slot falls back to the param-grid only.
    std::unique_ptr<CompiledDevicePanel> (*createPanel)(juce::String pluginId);
    /// Minimum fraction of the device slot body that the curve panel must
    /// occupy, expressed as `numerator / denominator`. Defaults to 3/4 to
    /// keep the existing curve-dominant layout for plugins like Reverb /
    /// Multiband. Plugins with a deep param grid (e.g. the 8-band EQ) can
    /// drop the numerator so the grid claims more of the body.
    int visualMinFractionNumerator = 3;
    int visualMinFractionDenominator = 4;
    /// Set, the faceplate spans the device under its grid, taking the fraction above of
    /// the height, instead of standing beside the knobs.
    bool faceplateStacked = false;
    /// When > 0, overrides the default device slot width (in pixels).
    /// Lets plugins with denser surfaces (e.g. the 8-band EQ's column
    /// strips) opt out of the global `BASE_SLOT_WIDTH` and request a
    /// wider host slot so cells don't truncate their labels.
    int preferredSlotWidth = 0;
    /// When > 0, added to the slot width while the device's visualisation shows; the sidebar's
    /// visualisation toggle then appears for it (#3201).
    int vizSlotWidth = 0;
    /// The visualisation toggle's tooltip, naming what it shows (#3282).
    const char* vizTooltip = nullptr;
    /// When > 0, the part of preferredSlotWidth the controls take; the sidebar's parameters
    /// toggle then hides them and the visualisation takes the body (#3201).
    int controlsSlotWidth = 0;
    /// When > 0, the widths of the panels either side of an always-shown centre; the sidebar's
    /// panel and chain toggles hide them, as on the multiband rack (#3205).
    int leftPanelWidth = 0;
    int rightPanelWidth = 0;
    /// When true, the param grid fills cells top-to-bottom first
    /// (paramIndex N at grid position (row, col) → row = N % numRows,
    /// col = N / numRows). Default false = row-major, matching every
    /// existing compiled plugin. EQ flips this so each band becomes a
    /// vertical strip rather than half a row.
    bool columnMajorGrid = false;
    /// Optional device-specific enablement for a parameter slot. This changes
    /// interaction/presentation only; the parameter remains automatable.
    bool (*isParameterEnabled)(const magda::DeviceInfo& device, int slotIndex) = nullptr;
    /// The slots that remain as knobs, in order; -1 leaves a cell empty to group them.
    /// Empty keeps every slot in the grid.
    std::span<const int> knobSlots;
    /// Names the knobs show in place of their parameters', by slot; unlisted slots keep theirs.
    std::span<const std::pair<int, const char*>> knobLabels;
    /// Most knob columns beside the faceplate; 0 takes the default of two.
    int knobColumns = 0;
    /// Set, each row of knobColumns knobSlots is a tab of its own, named here in order (#3205).
    std::span<const char* const> knobPageNames;
    /// The faceplate's width beside the knobs; 0 takes the default.
    int faceplateWidth = 0;
    /// Discrete slots shown in a strip across the top of the faceplate.
    std::span<const int> faceplateSlots;
    /// Set, each control in that strip follows its parameter's name, for choices that don't say.
    bool captionsFaceplateSlots = false;
    /// Set, no strip: the discrete slots stay with the knobs, for a faceplate that is one panel.
    bool keepsSlotsInGrid = false;
    /// Set, the header's expand button lends the panel's expandablePart() to the arrangement.
    bool expandsFromHeader = false;
    /// Set, the faceplate sits under these band knobs, one row, each band's in its third, low
    /// to high; knobSlots stand in a column on the left.
    std::span<const int> bandSlots;
    /// The device's own dry/wet slot: the side strip's mix knob drives it, so the grid drops it.
    int mixSlot = -1;
    /// The device's own gain is its output gain: the side strip keeps the meter, drops its fader.
    bool ownsOutputGain = false;
    /// Set, the device lays its knobs out itself and its faceplate spans the whole body under
    /// them; the faceplate turns the knobs' pages.
    std::unique_ptr<DeviceParamLayout> (*createLayout)() = nullptr;
};

/**
 * @brief Adds the presentation of an extension's internal device, as a built-in device has one
 * (#3620).
 *
 * The registry keeps a copy of @p spec and of its plugin id; what its spans point at must live
 * for the app's lifetime. False for an empty id or one registered already. A built-in spec with
 * the same id wins. Safe from a static initialiser.
 */
bool registerDevicePresentation(const CompiledPresentationSpec& spec);

/// The built-in specs in stable order, then the registered ones a built-in does not shadow.
std::vector<const CompiledPresentationSpec*> getAllCompiledPresentations();

/// The spec for @p pluginId, matched without case, built-in first; null when there is none.
const CompiledPresentationSpec* findCompiledPresentation(const juce::String& pluginId);

}  // namespace magda::daw::ui
