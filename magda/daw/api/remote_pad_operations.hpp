// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <functional>

#include "remote_api.hpp"

namespace magda::remote {

/// What the operation registry lends the Drum Grid pad registrations.
struct PadOperationRegistrar {
    std::function<void(const char*, const char*, OperationAccess, OperationHandler, juce::var,
                       juce::var)>
        add;
    /// Sets an input property of the operation added last, after its request limits.
    std::function<void(const char*, const juce::var&)> setInputProperty;
    std::function<juce::var(const char*)> inputSchema;
    std::function<juce::var(const juce::var&)> arraySchema;
    juce::var devicePathSchema;
    juce::var padSchema;
    juce::var okResult;
};

/// The pads.* operations.
void addPadOperations(const PadOperationRegistrar& registrar);

}  // namespace magda::remote
