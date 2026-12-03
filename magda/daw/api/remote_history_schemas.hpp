// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

namespace magda::remote {

/// The edit stream's schemas (#3511); an operation is a batch.apply step.
inline constexpr const char* kEditStepSchema = R"json({
    "type":"object","properties":{
        "revision":{"type":"integer","minimum":0},
        "kind":{"type":"string","enum":["do","undo","redo"]},
        "name":{"type":"string"},
        "author":{"type":["string","null"]},
        "mine":{"type":"boolean"},
        "reproducible":{"type":"boolean"},
        "operations":{"type":"array","items":{"type":"object",
            "properties":{"method":{"type":"string"},"params":{"type":"object"}},
            "required":["method","params"],"additionalProperties":false}},
        "inverse":{"type":"array","items":{"type":"object",
            "properties":{"method":{"type":"string"},"params":{"type":"object"}},
            "required":["method","params"],"additionalProperties":false}},
        "amends":{"type":["integer","null"],"minimum":0},
        "moves":{"type":["integer","null"],"minimum":0},
        "open":{"type":"boolean"}
    },
    "required":["revision","kind","name","author","mine","reproducible","operations","inverse",
                "amends","moves","open"],
    "additionalProperties":false
})json";

inline constexpr const char* kHistoryEditsInputSchema = R"json({
    "type":"object","properties":{"sinceRevision":{"type":"integer","minimum":0}},
    "additionalProperties":false
})json";

inline constexpr const char* kHistoryApplyStepInputSchema = R"json({
    "type":"object","properties":{
        "name":{"type":"string","minLength":1,"maxLength":120},
        "operations":{"type":"array","minItems":1,"maxItems":1024,"items":{"type":"object",
            "properties":{"method":{"type":"string","minLength":1,"maxLength":64},
                          "params":{"type":"object"}},
            "required":["method","params"],"additionalProperties":false}}
    },
    "required":["name","operations"],"additionalProperties":false
})json";

inline constexpr const char* kHistoryApplyStepOutputSchema = R"json({
    "type":"object",
    "properties":{
        "revision":{"type":"integer","minimum":0},
        "results":{"type":"array","items":{"type":"object"}}
    },
    "required":["revision","results"],"additionalProperties":false
})json";

/// Clip states as a project file writes them (#3522).
inline constexpr const char* kClipsApplyStatesInputSchema = R"json({
    "type":"object","properties":{
        "states":{"type":"array","maxItems":4096,"items":{"type":"object"}},
        "remove":{"type":"array","maxItems":4096,"items":{"type":"integer","minimum":0}}
    },
    "required":["states","remove"],"additionalProperties":false
})json";

inline constexpr const char* kClipsApplyStatesOutputSchema = R"json({
    "type":"object","properties":{
        "clipIds":{"type":"array","items":{"type":"integer","minimum":0}},
        "removed":{"type":"array","items":{"type":"integer","minimum":0}}
    },
    "required":["clipIds","removed"],"additionalProperties":false
})json";

/// A clip's MIDI events as a take writes them, with ids and nextEventId (#3523).
inline constexpr const char* kClipsSetMidiEventsInputSchema = R"json({
    "type":"object","properties":{
        "clipId":{"type":"integer","minimum":0},
        "events":{"type":"object","properties":{
            "notes":{"type":"array","maxItems":16384,"items":{"type":"object"}},
            "cc":{"type":"array","maxItems":16384,"items":{"type":"object"}},
            "pitchBend":{"type":"array","maxItems":16384,"items":{"type":"object"}},
            "channelPressure":{"type":"array","maxItems":16384,"items":{"type":"object"}},
            "polyAftertouch":{"type":"array","maxItems":16384,"items":{"type":"object"}},
            "programChanges":{"type":"array","maxItems":16384,"items":{"type":"object"}},
            "nextEventId":{"type":"integer","minimum":1}
        },"required":["nextEventId"]}
    },
    "required":["clipId","events"],"additionalProperties":false
})json";

inline constexpr const char* kClipsSetMidiEventsOutputSchema = R"json({
    "type":"object","properties":{"clipId":{"type":"integer","minimum":0}},
    "required":["clipId"],"additionalProperties":false
})json";

}  // namespace magda::remote
