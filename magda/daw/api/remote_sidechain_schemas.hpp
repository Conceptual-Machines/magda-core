// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

/// @file The output schema of a sidechain slot; ownerPath is filled in with the device path schema.

namespace magda::remote {

inline constexpr const char* kSidechainViewSchema = R"json({
    "type":"object",
    "properties":{
        "ownerPath":{},
        "ownerType":{"type":"string","enum":["device","rack"]},
        "supportedTypes":{"type":"array","items":{"type":"string","enum":["audio","midi"]}},
        "audioChannels":{"type":"integer","minimum":0},
        "supportedTapPoints":{"type":"array","items":{"type":"string","enum":["preFx","postFx","postFader"]}},
        "supportsGain":{"type":"boolean"},
        "gainDbMin":{"type":"number"},
        "gainDbMax":{"type":"number"},
        "supportsListen":{"type":"boolean"},
        "supportsKeyFilter":{"type":"boolean"},
        "supportsNoteRange":{"type":"boolean"},
        "supportedChannelMappings":{"type":"array","items":{"type":"string","enum":["automatic"]}},
        "sourceEndpointId":{"type":["string","null"]},
        "type":{"type":"string","enum":["none","audio","midi"]},
        "tapPoint":{"type":"string","enum":["preFx","postFx","postFader"]},
        "gainDb":{"type":"number"},
        "enabled":{"type":"boolean"},
        "listen":{"type":"boolean"},
        "highPassEnabled":{"type":"boolean"},
        "highPassHz":{"type":"number"},
        "lowPassEnabled":{"type":"boolean"},
        "lowPassHz":{"type":"number"},
        "noteLow":{"type":"integer","minimum":0,"maximum":127},
        "noteHigh":{"type":"integer","minimum":0,"maximum":127},
        "channelMapping":{"type":"string","enum":["automatic"]}
    },
    "required":["ownerPath","ownerType","supportedTypes","audioChannels",
                "supportedTapPoints","supportsGain","gainDbMin","gainDbMax",
                "supportsListen","supportsKeyFilter","supportsNoteRange",
                "supportedChannelMappings","sourceEndpointId","type",
                "tapPoint","gainDb","enabled","listen","highPassEnabled","highPassHz",
                "lowPassEnabled","lowPassHz","noteLow","noteHigh","channelMapping"],
    "additionalProperties":false
})json";

}  // namespace magda::remote
