// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

/// @file The output schemas of the diagnostic reads, engine.health and meters.read.

namespace magda::remote {

inline constexpr const char* kEngineHealthOutputSchema = R"json({
    "type":"object","properties":{
        "engine":{"type":"string"},
        "observedAtMs":{"type":"number","minimum":0},
        "sinceMs":{"type":["number","null"],"minimum":0},
        "projectBound":{"type":["boolean","null"]},
        "audioDeviceOpen":{"type":["boolean","null"]},
        "xrunCount":{"type":["integer","null"],"minimum":0},
        "dropoutCount":{"type":["integer","null"],"minimum":0},
        "callbackLoad":{"type":["number","null"],"minimum":0},
        "renderAheadMisses":{"type":["integer","null"],"minimum":0},
        "renderAheadDiscards":{"type":["integer","null"],"minimum":0},
        "pluginBlocksSkipped":{"type":["integer","null"],"minimum":0},
        "problemCoverage":{"type":"string","enum":["audioIoObservations","unavailable"]},
        "problems":{"type":"array","maxItems":32,"items":{
            "type":"object","properties":{
                "code":{"type":"string","enum":["audio_xrun","xrun_counter_reset",
                                                "audio_device_unavailable"]},
                "atMs":{"type":"number","minimum":0},
                "count":{"type":"integer","minimum":1},
                "likelyCause":{"type":"string",
                               "enum":["overran","writerWait","outsideRender"]},
                "sinceStart":{"type":["integer","null"],"minimum":0},
                "sinceJump":{"type":["integer","null"],"minimum":0},
                "sincePublish":{"type":["integer","null"],"minimum":0},
                "callbacks":{"type":"array","maxItems":8,"items":{
                    "type":"object","properties":{
                        "atMs":{"type":"number","minimum":0},
                        "renderMs":{"type":"number","minimum":0},
                        "lengthMs":{"type":"number","minimum":0},
                        "sincePreviousMs":{"type":"number","minimum":0},
                        "writerWaitMs":{"type":"number","minimum":0},
                        "blocks":{"type":"integer","minimum":0},
                        "wholeBlocks":{"type":"integer","minimum":0},
                        "missedBlocks":{"type":"integer","minimum":0},
                        "started":{"type":"boolean"},
                        "jumped":{"type":"boolean"},
                        "published":{"type":"boolean"}
                    },"required":["atMs","renderMs","lengthMs","sincePreviousMs",
                                  "writerWaitMs","blocks","wholeBlocks",
                                  "missedBlocks","started","jumped","published"],
                    "additionalProperties":false
                }}
            },"required":["code","atMs","count"],"additionalProperties":false
        }},
        "discardedProblemCount":{"type":"integer","minimum":0}
    },
    "required":["engine","observedAtMs","sinceMs","projectBound",
                "audioDeviceOpen","xrunCount","dropoutCount","callbackLoad",
                "renderAheadMisses","renderAheadDiscards","pluginBlocksSkipped",
                "problemCoverage","problems","discardedProblemCount"],
    "additionalProperties":false
})json";

inline constexpr const char* kMetersReadOutputSchema = R"json({
    "type":"object","properties":{
        "observedAtMs":{"type":"number","minimum":0},
        "tracks":{"type":"array","maxItems":128,"items":{
            "type":"object","properties":{
                "trackId":{"type":"integer","minimum":0},
                "available":{"type":"boolean"},
                "peakL":{"type":["number","null"],"minimum":0},
                "peakR":{"type":["number","null"],"minimum":0},
                "clipped":{"type":["boolean","null"]},
                "momentaryLufs":{"type":["number","null"]},
                "shortTermLufs":{"type":["number","null"]},
                "correlation":{"type":["number","null"],"minimum":-1,"maximum":1}
            },"required":["trackId","available","peakL","peakR","clipped",
                          "momentaryLufs","shortTermLufs","correlation"],
            "additionalProperties":false
        }},
        "truncatedTrackCount":{"type":"integer","minimum":0},
        "master":{"type":"object","properties":{
            "available":{"type":"boolean"},
            "peakL":{"type":["number","null"],"minimum":0},
            "peakR":{"type":["number","null"],"minimum":0},
            "clipped":{"type":["boolean","null"]},
            "momentaryLufs":{"type":["number","null"]},
            "shortTermLufs":{"type":["number","null"]},
            "correlation":{"type":["number","null"],"minimum":-1,"maximum":1}
        },"required":["available","peakL","peakR","clipped",
                      "momentaryLufs","shortTermLufs","correlation"],
        "additionalProperties":false}
    },"required":["observedAtMs","tracks","truncatedTrackCount","master"],
    "additionalProperties":false
})json";

}  // namespace magda::remote
