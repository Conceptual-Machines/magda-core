// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "plugins/compiled/MagdaTransientCompiledPlugin.hpp"

#include "plugins/compiled/CompiledPluginRegistry.hpp"

namespace magda::daw::audio::compiled {

constexpr AliasSpec kAliases[] = {
    {"attack", 0, "Attack"}, {"sustain", 1, "Sustain"}, {"speed", 2, "Speed"},
    {"output", 3, "Output"}, {"mix", 4, "Mix"},         {"clip_guard", 5, "Clip Guard"},
};

const CompiledPluginSpec& getMagdaTransientSpec() {
    static const CompiledPluginSpec kSpec{
        .pluginId = MagdaTransientCompiledPlugin::xmlTypeName,
        .displayName = "Transient",
        .browserCategory = "Dynamics",
        .description =
            "Transient shaper: boosts or cuts the attack and the sustain of each hit, the same "
            "for quiet and loud hits. Speed sets how long the attack lasts; "
            "Clip Guard softly limits the peaks a boost adds.",
        .createDevice = [](const DevicePluginCreationContext&) -> std::unique_ptr<MagdaDevice> {
            return std::make_unique<MagdaTransientCompiledPlugin>();
        },
        .aliases = kAliases,
        .aliasCount = static_cast<int>(sizeof(kAliases) / sizeof(kAliases[0])),
        .expandableFaceplate = true,
    };
    return kSpec;
}

}  // namespace magda::daw::audio::compiled
