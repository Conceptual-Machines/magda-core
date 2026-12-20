// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "remote_api.hpp"

// A chain's zones and note delay, to and from the Remote API's JSON.
namespace magda::remote {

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
    object->setProperty("roundRobin", zones.roundRobin);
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

}  // namespace magda::remote
