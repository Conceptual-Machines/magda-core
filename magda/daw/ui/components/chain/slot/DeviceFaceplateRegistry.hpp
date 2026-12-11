// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <memory>
#include <string_view>
#include <vector>

#include "../custom_ui/RenderedDeviceQuery.hpp"
#include "core/DeviceInfo.hpp"
#include "core/ParameterInfo.hpp"

namespace magda::sdk {
class DeviceTelemetry;
}

namespace magda::daw::ui {

class LinkableTextSlider;

/**
 * @brief A device's own faceplate, built by a factory registered for its plugin id (#3535).
 *
 * It reads the parameters as DeviceInfo carries them and writes one back through
 * onParameterChanged, in the same value convention. What parameters cannot hold (a drawn
 * curve, a table) it keeps in the device's saved settings: updateFromSettings() hands it what
 * they hold, and onSettingsChanged writes some back, which saves them and gives them to the
 * running device. The sliders getLinkableSliders() returns take mod, macro, automation and
 * MIDI Learn links as a built-in faceplate's do. telemetry() reads what the device the engine
 * renders publishes, such as meters or a spectrum (#3611).
 */
class DeviceFaceplate : public juce::Component {
  public:
    std::function<void(int paramIndex, float value)> onParameterChanged;
    std::function<void(const juce::NamedValueSet& settings)> onSettingsChanged;
    /// The device rendering behind the slot, set before the first update. It is asked again on
    /// every read, so it follows a rebuilt device and the slot's path; message thread only.
    RenderedDeviceQuery renderedDevice;

    /**
     * @brief The rendering device's telemetry for @p key, or null when nothing renders or the
     * device publishes none under it.
     *
     * Message thread only. The pointer keeps the device alive: hold it for the read, not
     * between reads.
     */
    std::shared_ptr<magda::sdk::DeviceTelemetry> telemetry(std::string_view key) const;

    virtual void updateFromParameters(const std::vector<magda::ParameterInfo>& parameters) = 0;
    /// The root settings of the device's saved state; empty when it has none.
    virtual void updateFromSettings(const juce::NamedValueSet&) {}
    virtual int preferredWidth() const = 0;
    /// The height it is designed for when it gains from more room; 0 when it does not.
    virtual int preferredHeight() const {
        return 0;
    }
    virtual std::vector<LinkableTextSlider*> getLinkableSliders() {
        return {};
    }
    /// The panels the slot's sidebar shows or hides (#3201).
    virtual void setPanelsShown(const magda::DeviceInfo&) {}
    /// What expanding into the arrangement lends: a part of the faceplate, the rest staying
    /// in the slot, or null for the whole faceplate.
    virtual juce::Component* expandablePart() {
        return nullptr;
    }
    /// The part expandablePart() lent is back: the faceplate takes it in again.
    virtual void expandablePartReturned() {}
};

using DeviceFaceplateFactory =
    std::function<std::unique_ptr<DeviceFaceplate>(const magda::DeviceInfo& device)>;

/// Adds the faceplate for @p pluginId, matched without case. False for an empty factory or an
/// id that has one already. Safe from a static initialiser.
bool registerDeviceFaceplate(const juce::String& pluginId, DeviceFaceplateFactory factory);

/// Whether a faceplate is registered for @p pluginId.
bool hasDeviceFaceplate(const juce::String& pluginId);

/// The faceplate registered for the device's plugin id, or null when there is none.
std::unique_ptr<DeviceFaceplate> createDeviceFaceplate(const magda::DeviceInfo& device);

}  // namespace magda::daw::ui
