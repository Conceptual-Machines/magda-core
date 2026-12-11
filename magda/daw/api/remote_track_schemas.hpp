// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

/// @file The track object schema; its role enum is filled from TrackRole at startup.

namespace magda::remote {

inline constexpr const char* kTrackSchema = R"json({
        "type":"object",
        "properties":{
            "id":{"anyOf":[{"type":"integer","const":-2},
                           {"type":"integer","minimum":0}]},
            "type":{"type":"string","enum":["audio","group","aux","master","multi_out","chord","pad","separator"]},
            "name":{"type":"string"},
            "colourArgb":{"type":"integer","minimum":0,"maximum":4294967295},
            "role":{"type":"string"},
            "parentId":{"type":["integer","null"]},
            "childIds":{"type":"array","items":{"type":"integer","minimum":0}},
            "volume":{"type":"number","minimum":0},
            "volumeDb":{"type":["number","null"],"maximum":6.0206},
            "pan":{"type":"number","minimum":-1,"maximum":1},
            "muted":{"type":"boolean"},
            "soloed":{"type":"boolean"},
            "recordArmed":{"type":"boolean"},
            "inputMonitor":{"type":"string","enum":["off","in","auto"]},
            "frozen":{"type":"boolean"},
            "audioInputDevice":{"type":"string"},
            "midiInputDevice":{"type":"string"},
            "audioOutputDevice":{"type":"string"},
            "midiOutputDevice":{"type":"string"}
        },
        "required":["id","type","name","colourArgb","role","parentId","childIds","volume","volumeDb","pan",
                    "muted","soloed","recordArmed","inputMonitor","frozen","audioInputDevice",
                    "midiInputDevice","audioOutputDevice","midiOutputDevice"],
        "additionalProperties":false
    })json";

}  // namespace magda::remote
