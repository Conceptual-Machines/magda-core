// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>

#include "remote_api.hpp"

/// @file A `note` event's MPE lanes on the wire (#3465): schemas, reader and writer.

namespace magda::remote {

inline constexpr const char* kPitchExpressionLaneSchema = R"json({
    "type":"array","maxItems":4096,
    "items":{
        "type":"object",
        "properties":{
            "beat":{"type":"number","minimum":0},
            "semitones":{"type":"number","minimum":-48,"maximum":48},
            "tension":{"type":"number","minimum":-3,"maximum":3}
        },
        "required":["beat","semitones"],"additionalProperties":false
    }
})json";

inline constexpr const char* kValueExpressionLaneSchema = R"json({
    "type":"array","maxItems":4096,
    "items":{
        "type":"object",
        "properties":{
            "beat":{"type":"number","minimum":0},
            "value":{"type":"number","minimum":0,"maximum":1},
            "tension":{"type":"number","minimum":-3,"maximum":3}
        },
        "required":["beat","value"],"additionalProperties":false
    }
})json";

/** A validated MPE lane array, or nullopt when the field is absent. */
MidiExpressionLaneDto midiExpressionLaneFromJson(const juce::var& lane, const char* valueKey);

/** Sets `key` on the note to the lane's points; an empty or absent lane sets nothing. */
void writeExpressionLane(juce::DynamicObject& note, const char* key, const char* valueKey,
                         const MidiExpressionLaneDto& lane);

}  // namespace magda::remote
