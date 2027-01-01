// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <memory>
#include <span>

#include "core/TypeIds.hpp"
#include "plugins/DevicePluginHandle.hpp"

namespace magda::daw::audio {
class MagdaDevice;
}

namespace magda::daw::audio::compiled {

struct AliasSpec {
    const char* alias;
    int paramIndex;
    const char* paramName;  // Used as paramNameAtSetTime for drift recovery.
};

/**
 * @brief Identity + factory of a single compiled-Faust plugin.
 *
 * The audio-side spec is data-only: no UI types, no juce::Component
 * references. Each compiled plugin exposes its spec via a named
 * accessor (e.g. `getMagdaDelaySpec()`); the host-owned aggregator
 * explicitly lists those accessors. Static self-registration was
 * deliberately avoided — explicit aggregation makes the link order
 * deterministic and trivial to unit-test.
 */
struct CompiledPluginSpec {
    const char* pluginId;         // matches `xmlTypeName`
    const char* displayName;      // user-facing name in browser / chain
    const char* browserCategory;  // "Modulation" / "Delay" / ...
    const char* description;      // tooltip / catalog blurb
    std::unique_ptr<MagdaDevice> (*createDevice)(const DevicePluginCreationContext&) = nullptr;
    const char* aliasKey = nullptr;  // defaults to pluginId when null
    const AliasSpec* aliases = nullptr;
    int aliasCount = 0;
    // Other names this device answers to: the engine type names and display
    // names of the stock Tracktion effects it replaced. MAGDA's model is
    // rewritten onto the canonical id at project load (see
    // core/LegacyDeviceAliases.hpp); these catch what is not part of that model
    // — an FX chain nested inside a Drum Grid pad, or an agent instruction
    // still worded the way the retired device was named.
    const char* const* loadAliases = nullptr;
    int loadAliasCount = 0;
    bool isInstrument = false;         // synth/MIDI instrument vs effect (browser + placement)
    bool expandableFaceplate = false;  // the slot offers to lend its faceplate to the arrangement
};

/// All compiled-plugin specs known to the current host, in stable iteration order.
std::span<const CompiledPluginSpec* const> getAllCompiledPluginSpecs();

/// Returns null if `pluginId` doesn't match any compiled plugin id or load alias.
const CompiledPluginSpec* findCompiledPluginSpec(const juce::String& pluginId);

}  // namespace magda::daw::audio::compiled
