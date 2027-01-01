// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "remote_api.hpp"

// Racks and chains as the Remote API's JSON, with a chain's zones and note delay both ways.
namespace magda::remote {

namespace {

juce::var nullableId(const std::optional<int>& id) {
    return id ? juce::var(*id) : juce::var();
}

juce::Array<juce::var> idArray(const std::vector<int>& ids) {
    juce::Array<juce::var> result;
    for (const auto id : ids)
        result.add(id);
    return result;
}

}  // namespace

juce::var toJson(const ChainZones& zones) {
    auto* object = new juce::DynamicObject();
    object->setProperty("keyLow", zones.keyLow);
    object->setProperty("keyHigh", zones.keyHigh);
    object->setProperty("keyFadeLow", zones.keyFadeLow);
    object->setProperty("keyFadeHigh", zones.keyFadeHigh);
    object->setProperty("velocityLow", zones.velocityLow);
    object->setProperty("velocityHigh", zones.velocityHigh);
    object->setProperty("velocityFadeLow", zones.velocityFadeLow);
    object->setProperty("velocityFadeHigh", zones.velocityFadeHigh);
    object->setProperty("selectorLow", zones.selectorLow);
    object->setProperty("selectorHigh", zones.selectorHigh);
    object->setProperty("selectorFadeLow", zones.selectorFadeLow);
    object->setProperty("selectorFadeHigh", zones.selectorFadeHigh);
    return object;
}

ChainZones zonesFromJson(const juce::var& json, ChainZones zones) {
    const auto read = [&json](const char* name, int& field) {
        if (json.hasProperty(name))
            field = static_cast<int>(json[name]);
    };
    read("keyLow", zones.keyLow);
    read("keyHigh", zones.keyHigh);
    read("keyFadeLow", zones.keyFadeLow);
    read("keyFadeHigh", zones.keyFadeHigh);
    read("velocityLow", zones.velocityLow);
    read("velocityHigh", zones.velocityHigh);
    read("velocityFadeLow", zones.velocityFadeLow);
    read("velocityFadeHigh", zones.velocityFadeHigh);
    read("selectorLow", zones.selectorLow);
    read("selectorHigh", zones.selectorHigh);
    read("selectorFadeLow", zones.selectorFadeLow);
    read("selectorFadeHigh", zones.selectorFadeHigh);
    if (json.hasProperty("roundRobin"))
        zones.roundRobin = static_cast<bool>(json["roundRobin"]);
    return zones;
}

juce::var toJson(const ChainNoteDelay& delay) {
    auto* object = new juce::DynamicObject();
    object->setProperty("mode", delay.mode == ChainNoteDelay::Mode::Synced ? "synced" : "time");
    object->setProperty("ms", delay.ms);
    object->setProperty("noteValue", delay.noteValue);
    return object;
}

ChainNoteDelay noteDelayFromJson(const juce::var& json, ChainNoteDelay delay) {
    if (json.hasProperty("mode"))
        delay.mode = json["mode"].toString() == "synced" ? ChainNoteDelay::Mode::Synced
                                                         : ChainNoteDelay::Mode::Time;
    if (json.hasProperty("ms"))
        delay.ms = ChainNoteDelay::clampMs(static_cast<double>(json["ms"]));
    if (json.hasProperty("noteValue"))
        delay.noteValue = ChainNoteDelay::clampedNoteValue(static_cast<int>(json["noteValue"]));
    return delay;
}

juce::var toJson(const ChainDto& dto) {
    auto* object = new juce::DynamicObject();
    object->setProperty("id", dto.id);
    object->setProperty("rackId", dto.rackId);
    object->setProperty("nodePath", toJson(dto.nodePath));
    object->setProperty("name", dto.name);
    object->setProperty("outputIndex", dto.outputIndex);
    object->setProperty("muted", dto.muted);
    object->setProperty("solo", dto.solo);
    object->setProperty("bypassed", dto.bypassed);
    object->setProperty("volumeDb", dto.volumeDb);
    object->setProperty("pan", dto.pan);
    object->setProperty("zones", toJson(dto.zones));
    object->setProperty("noteDelay", toJson(dto.noteDelay));
    object->setProperty("variation", dto.variation);
    object->setProperty("channel", dto.channel);
    object->setProperty("colourArgb", static_cast<juce::int64>(dto.colourArgb));
    object->setProperty("deviceIds", idArray(dto.deviceIds));
    object->setProperty("nestedRackIds", idArray(dto.nestedRackIds));
    return object;
}

juce::var toJson(const RackDto& dto) {
    auto* object = new juce::DynamicObject();
    object->setProperty("id", dto.id);
    object->setProperty("trackId", dto.trackId);
    object->setProperty("parentRackId", nullableId(dto.parentRackId));
    object->setProperty("parentChainId", nullableId(dto.parentChainId));
    object->setProperty("nodePath", toJson(dto.nodePath));
    object->setProperty("name", dto.name);
    object->setProperty("bypassed", dto.bypassed);
    object->setProperty("volumeDb", dto.volumeDb);
    object->setProperty("pan", dto.pan);
    object->setProperty("chainSelector", dto.chainSelector);
    object->setProperty("variationOrder", dto.variationOrder);
    object->setProperty("cutRepeats", dto.cutRepeats);
    object->setProperty("variationKeys", dto.variationKeys);
    object->setProperty("variationKey", dto.variationKey);
    object->setProperty("multichannel", dto.multichannel);
    object->setProperty("liveChannel", dto.liveChannel);
    object->setProperty("liveByMidiChannel", dto.liveByMidiChannel);
    object->setProperty("chainIds", idArray(dto.chainIds));
    return object;
}

}  // namespace magda::remote
