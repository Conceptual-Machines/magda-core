// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <memory>
#include <span>
#include <vector>

#include "core/TypeIds.hpp"
#include "plugins/DevicePluginHandle.hpp"

namespace magda::daw::audio {

class MagdaDevice;

enum class PatchStatus { NotCompiled, Compiled, Failed };

/** @brief How to compile the source a device's state holds, ahead of building the device. */
struct DevicePatchHooks {
    /// What a device with no saved source runs.
    juce::String (*defaultSource)() = nullptr;
    /// Whether a device can be built from the source without compiling. Never waits.
    PatchStatus (*status)(const juce::String& source) = nullptr;
    /// Compiles the source unless it already is, on any thread. A source that failed is tried
    /// again only with @p retryFailed.
    bool (*compile)(const juce::String& source, bool retryFailed, juce::String& error) = nullptr;
};

enum class InternalPluginCreateMode {
    Unsupported,
    SavedStateOrFresh,
    FreshValueTree,
    LevelMeterValueTree,
};

struct InternalPluginSpec {
    const char* pluginId = nullptr;
    const char* displayName = nullptr;
    const char* browserCategory = nullptr;
    const char* description = nullptr;
    InternalPluginCreateMode createMode = InternalPluginCreateMode::Unsupported;
    bool canCreateDetached = true;
    bool canCreateOnTrack = true;
    const char* const* loadAliases = nullptr;
    int loadAliasCount = 0;
    bool showInBrowser = false;         // listed in the plugin browser (single source of truth)
    bool isInstrument = false;          // browser hint: synth/sampler vs effect
    const char* const* tags = nullptr;  // extensible behavioural classifications
    int tagCount = 0;
    int defaultModulationParamIndex = -1;
    // The device's own dry/wet slot, which the slot's side-strip mix knob drives.
    int mixParamIndex = -1;
    // The saved state decides which parameters the device has (a runtime Faust patch), so an
    // instance built from one state cannot stand in for another.
    bool stateDefinesParameters = false;
    // Set for a device that compiles its patch when it is built.
    const DevicePatchHooks* patch = nullptr;
    std::unique_ptr<MagdaDevice> (*createDevice)(const DevicePluginCreationContext&) = nullptr;
};

struct InternalParameterAliasSpec {
    const char* pluginKey = nullptr;
    const char* alias = nullptr;
    int paramIndex = -1;
    const char* paramName = nullptr;
};

/**
 * Runtime-owned catalog of native device specifications.
 *
 * Device packs populate this catalog through `registerPlugin`; the registry
 * itself deliberately knows nothing about concrete device classes.  This is
 * the seam used by an out-of-tree device pack as well as MAGDA's base pack.
 */
class InternalPluginRegistry {
  public:
    /// Adds a device spec. Duplicate canonical ids and aliases are rejected.
    bool registerPlugin(InternalPluginSpec spec);
    bool registerParameterAlias(InternalParameterAliasSpec alias);

    std::span<const InternalPluginSpec* const> getAll() const;
    std::span<const InternalParameterAliasSpec> getParameterAliases() const;
    const InternalPluginSpec* find(const juce::String& pluginId) const;
    const InternalPluginSpec* findForLoadType(const juce::String& type) const;

  private:
    std::vector<std::unique_ptr<InternalPluginSpec>> specs_;
    std::vector<const InternalPluginSpec*> pointers_;
    std::vector<InternalParameterAliasSpec> parameterAliases_;
};

/// Implemented by a device pack to contribute its concrete device specs.
using DevicePackRegistration = void (*)(InternalPluginRegistry&);

/// Process-wide registry, populated once by the linked device packs.
InternalPluginRegistry& getInternalPluginRegistry();

/// Registers a pack before the catalog is first queried. Returns false once
/// initialization has begun or when the same hook is already registered.
bool registerDevicePack(DevicePackRegistration registerDevices);

std::span<const InternalPluginSpec* const> getAllInternalPluginSpecs();
std::span<const InternalParameterAliasSpec> getAllInternalParameterAliases();

const InternalPluginSpec* findInternalPluginSpec(const juce::String& pluginId);
const InternalPluginSpec* findInternalPluginSpecForLoadType(const juce::String& type);

/**
 * @brief Rewrite a plugin state tree that came in under a load alias so it
 *        carries the registered canonical id instead.
 *
 * Resolving an alias is only half of a device rename. The plugin keeps this
 * tree, and its plugin type is read straight back out of `type`
 * — which is where `DeviceInfo::pluginId` comes from. Left alone, every
 * downstream comparison against the canonical id (inline UI selection, slot
 * traits, the agent catalogue) would silently miss for projects saved under an
 * older spelling. This is also the migration: the alias leaves the project the
 * next time it is saved.
 *
 * Returns true when the tree was rewritten. No-op for a tree that already
 * names its canonical id, or whose type resolves to no registered device.
 */
bool adoptCanonicalPluginType(const juce::ValueTree& state);

/// Behavioural tags are pack-defined string identifiers (for example,
/// "analysis" or "midi-generator"). They deliberately avoid recreating a
/// closed core enum as the device catalog grows.
bool internalPluginHasTag(const InternalPluginSpec& spec, const char* tag);
bool internalPluginHasTag(const juce::String& pluginId, const char* tag);
const InternalPluginSpec* findInternalPluginSpecWithTag(const char* tag);
bool isInternalAnalysisPlugin(const juce::String& pluginId);
int internalPostFxAnalysisOrder(const juce::String& pluginId);

/// Whether the device corrects what the master plays, so it stands only in the master's post-FX.
bool isMasterOutputDevice(const juce::String& pluginId);

std::unique_ptr<MagdaDevice> createRegisteredDevice(const DevicePluginCreationContext& context);

}  // namespace magda::daw::audio
