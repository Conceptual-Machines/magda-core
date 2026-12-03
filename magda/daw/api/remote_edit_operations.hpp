// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <functional>

#include "remote_api.hpp"

namespace magda::remote {

/// What the operation registry lends the edit stream's registrations (#3511).
struct EditOperationRegistrar {
    std::function<void(const char*, const char*, OperationAccess, OperationHandler, juce::var,
                       juce::var)>
        add;
    std::function<juce::var(const char*)> parseSchema;
    std::function<juce::var(const juce::var&)> arraySchema;
};

/// history.edits, history.applyStep and the operations only their steps use.
void addEditStreamOperations(const EditOperationRegistrar& registrar);

}  // namespace magda::remote
