// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "remote_midi_expression.hpp"

namespace magda::remote {

MidiExpressionLaneDto midiExpressionLaneFromJson(const juce::var& lane, const char* valueKey) {
    const auto* points = lane.getArray();
    if (points == nullptr)
        return std::nullopt;
    std::vector<MidiExpressionPointDto> result;
    result.reserve(static_cast<std::size_t>(points->size()));
    for (const auto& point : *points)
        result.push_back(
            {static_cast<double>(point["beat"]), static_cast<double>(point[valueKey]),
             point.hasProperty("tension") ? static_cast<double>(point["tension"]) : 0.0});
    return result;
}

void writeExpressionLane(juce::DynamicObject& note, const char* key, const char* valueKey,
                         const MidiExpressionLaneDto& lane) {
    if (!lane || lane->empty())
        return;
    juce::Array<juce::var> points;
    for (const auto& point : *lane) {
        auto* object = new juce::DynamicObject();
        object->setProperty("beat", point.beat);
        object->setProperty(valueKey, point.value);
        object->setProperty("tension", point.tension);
        points.add(object);
    }
    note.setProperty(key, points);
}

}  // namespace magda::remote
