// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ArticulationSet.hpp"

#include <juce_audio_basics/juce_audio_basics.h>

#include <algorithm>
#include <array>
#include <utility>

namespace magda {

namespace {

constexpr int kFormatVersion = 1;
constexpr int kMiddleCOctave = 3;

constexpr std::array<std::pair<ArticulationSwitch, const char*>, 3> kKinds{{
    {ArticulationSwitch::KeySwitch, "key"},
    {ArticulationSwitch::Controller, "cc"},
    {ArticulationSwitch::Program, "program"},
}};

}  // namespace

const Articulation* ArticulationSet::find(const juce::String& wanted) const {
    const auto it = std::ranges::find(articulations, wanted, &Articulation::name);
    return it != articulations.end() ? &*it : nullptr;
}

juce::var ArticulationSet::toVar() const {
    juce::Array<juce::var> list;
    for (const auto& articulation : articulations) {
        auto* item = new juce::DynamicObject();
        item->setProperty("name", articulation.name);
        item->setProperty("kind", std::ranges::find(kKinds, articulation.kind,
                                                    &decltype(kKinds)::value_type::first)
                                      ->second);
        item->setProperty("number", articulation.number);
        if (articulation.kind != ArticulationSwitch::Program)
            item->setProperty("value", articulation.value);
        list.add(juce::var(item));
    }
    auto* object = new juce::DynamicObject();
    object->setProperty("name", name);
    object->setProperty("articulations", list);
    return juce::var(object);
}

std::optional<ArticulationSet> ArticulationSet::fromVar(const juce::var& json) {
    const auto* list = json["articulations"].getArray();
    if (list == nullptr)
        return std::nullopt;

    ArticulationSet set;
    set.name = json["name"].toString();
    for (const auto& item : *list) {
        Articulation articulation;
        articulation.name = item["name"].toString().trim();
        const auto kindId = item["kind"].toString();
        const auto kind =
            std::ranges::find_if(kKinds, [&](const auto& entry) { return kindId == entry.second; });
        if (articulation.name.isEmpty() || kind == kKinds.end())
            continue;
        articulation.kind = kind->first;
        articulation.number = juce::jlimit(0, 127, static_cast<int>(item["number"]));
        if (item.hasProperty("value"))
            articulation.value = juce::jlimit(0, 127, static_cast<int>(item["value"]));
        set.articulations.push_back(std::move(articulation));
    }
    return set;
}

bool ArticulationSet::save(const juce::File& file) const {
    auto json = toVar();
    json.getDynamicObject()->setProperty("magdaArticulations", kFormatVersion);
    return file.getParentDirectory().createDirectory().wasOk() &&
           file.replaceWithText(juce::JSON::toString(json));
}

std::optional<ArticulationSet> ArticulationSet::load(const juce::File& file) {
    const auto json = juce::JSON::parse(file.loadFileAsString());
    if (!json.hasProperty("magdaArticulations"))
        return std::nullopt;
    auto set = fromVar(json);
    if (set && set->name.isEmpty())
        set->name = file.getFileNameWithoutExtension();
    return set;
}

juce::String articulationSwitchLabel(const Articulation& articulation) {
    switch (articulation.kind) {
        case ArticulationSwitch::KeySwitch:
            return juce::MidiMessage::getMidiNoteName(juce::jlimit(0, 127, articulation.number),
                                                      true, true, kMiddleCOctave);
        case ArticulationSwitch::Controller:
            return "CC " + juce::String(articulation.number) + " = " +
                   juce::String(articulation.value);
        case ArticulationSwitch::Program:
            break;
    }
    return "PC " + juce::String(articulation.number);
}

std::optional<int> parseKeyName(const juce::String& text) {
    const auto trimmed = text.trim();
    if (trimmed.isEmpty())
        return std::nullopt;

    int key = 0;
    if (trimmed.containsOnly("0123456789")) {
        key = trimmed.getIntValue();
    } else {
        constexpr std::array<int, 7> semitones{9, 11, 0, 2, 4, 5, 7};  // A to G
        const auto letter = juce::CharacterFunctions::toUpperCase(trimmed[0]);
        if (letter < 'A' || letter > 'G')
            return std::nullopt;
        key = semitones[static_cast<std::size_t>(letter - 'A')];
        auto rest = trimmed.substring(1);
        if (rest.startsWithChar('#') || rest.startsWithChar('b')) {
            key += rest.startsWithChar('#') ? 1 : -1;
            rest = rest.substring(1);
        }
        const auto digits = rest.startsWithChar('-') ? rest.substring(1) : rest;
        if (digits.isEmpty() || !digits.containsOnly("0123456789"))
            return std::nullopt;
        key += (rest.getIntValue() + 5 - kMiddleCOctave) * 12;
    }
    return key >= 0 && key <= 127 ? std::optional<int>(key) : std::nullopt;
}

}  // namespace magda
