// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "compiled/DevicePresentationRegistry.hpp"

#include <deque>
#include <mutex>
#include <string>
#include <vector>

namespace magda::daw::ui {

namespace {

const CompiledPresentationSpec* findIn(std::span<const CompiledPresentationSpec* const> specs,
                                       const juce::String& pluginId) {
    for (const auto* spec : specs)
        if (pluginId.equalsIgnoreCase(spec->pluginId))
            return spec;
    return nullptr;
}

/** @brief An extension's spec, holding its own copy of the plugin id the spec points at. */
struct RegisteredPresentation {
    std::string pluginId;
    CompiledPresentationSpec spec;
};

struct Registry {
    std::mutex mutex;
    std::deque<RegisteredPresentation> registered;  // a deque keeps the specs' addresses
    std::vector<const CompiledPresentationSpec*> registeredSpecs;
};

// Built on first use, so an extension's static initialiser can register before main().
Registry& registry() {
    static Registry instance;
    return instance;
}

}  // namespace

bool registerDevicePresentation(const CompiledPresentationSpec& spec) {
    if (spec.pluginId == nullptr || *spec.pluginId == '\0')
        return false;
    auto& r = registry();
    const std::scoped_lock lock(r.mutex);
    if (findIn(r.registeredSpecs, spec.pluginId) != nullptr)
        return false;
    auto& entry = r.registered.emplace_back(RegisteredPresentation{spec.pluginId, spec});
    entry.spec.pluginId = entry.pluginId.c_str();
    r.registeredSpecs.push_back(&entry.spec);
    return true;
}

const CompiledPresentationSpec* findPresentationIn(
    std::span<const CompiledPresentationSpec* const> builtIns, const juce::String& pluginId) {
    if (const auto* builtIn = findIn(builtIns, pluginId))
        return builtIn;
    auto& r = registry();
    const std::scoped_lock lock(r.mutex);
    return findIn(r.registeredSpecs, pluginId);
}

std::vector<const CompiledPresentationSpec*> allPresentationsWith(
    std::span<const CompiledPresentationSpec* const> builtIns) {
    std::vector<const CompiledPresentationSpec*> all(builtIns.begin(), builtIns.end());
    auto& r = registry();
    const std::scoped_lock lock(r.mutex);
    for (const auto* spec : r.registeredSpecs)
        if (findIn(builtIns, spec->pluginId) == nullptr)
            all.push_back(spec);
    return all;
}

}  // namespace magda::daw::ui
