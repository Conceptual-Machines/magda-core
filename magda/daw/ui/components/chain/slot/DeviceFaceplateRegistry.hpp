// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <memory>
#include <vector>

#include "core/DeviceInfo.hpp"
#include "core/ParameterInfo.hpp"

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
 * MIDI Learn links as a built-in faceplate's do.
 */
class DeviceFaceplate : public juce::Component {
  public:
    std::function<void(int paramIndex, float value)> onParameterChanged;
    std::function<void(const juce::NamedValueSet& settings)> onSettingsChanged;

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
