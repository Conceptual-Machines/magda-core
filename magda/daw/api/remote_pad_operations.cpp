// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "remote_pad_operations.hpp"

#include "remote_handlers.hpp"

namespace magda::remote {

void addPadOperations(const PadOperationRegistrar& registrar) {
    const auto& arraySchema = registrar.arraySchema;
    const auto& padSchema = registrar.padSchema;
    const auto& okResult = registrar.okResult;
    const auto addPadOperation = [&](const char* name, const char* summary, OperationAccess access,
                                     OperationHandler handler, const char* inputJson,
                                     juce::var output) {
        registrar.add(name, summary, access, handler, registrar.inputSchema(inputJson), output);
        registrar.setInputProperty("gridPath", registrar.devicePathSchema);
    };
    addPadOperation("pads.list", "List all 64 slots of a Drum Grid", OperationAccess::Read,
                    &handlers::padsList, R"json({
        "type":"object","properties":{"gridPath":{}},
        "required":["gridPath"],"additionalProperties":false
    })json",
                    arraySchema(padSchema));
    addPadOperation("pads.create", "Create an empty pad chain", OperationAccess::Write,
                    &handlers::padsCreate, R"json({
        "type":"object","properties":{"gridPath":{},"padIndex":{"type":"integer","minimum":0,"maximum":83}},
        "required":["gridPath","padIndex"],"additionalProperties":false
    })json",
                    padSchema);
    addPadOperation("pads.setDevice", "Replace a pad voice with a catalogue device",
                    OperationAccess::Write, &handlers::padsSetDevice, R"json({
        "type":"object","properties":{"gridPath":{},"padIndex":{"type":"integer","minimum":0,"maximum":83},
        "catalogId":{"type":"string","minLength":1}},
        "required":["gridPath","padIndex","catalogId"],"additionalProperties":false
    })json",
                    padSchema);
    addPadOperation("pads.setSample",
                    "Replace a pad voice with a sampler using a host-local audio file",
                    OperationAccess::Write, &handlers::padsSetSample, R"json({
        "type":"object","properties":{"gridPath":{},"padIndex":{"type":"integer","minimum":0,"maximum":83},
        "samplePath":{"type":"string","minLength":1}},
        "required":["gridPath","padIndex","samplePath"],"additionalProperties":false
    })json",
                    padSchema);
    addPadOperation("pads.clear", "Clear one pad", OperationAccess::Write, &handlers::padsClear,
                    R"json({
        "type":"object","properties":{"gridPath":{},"padIndex":{"type":"integer","minimum":0,"maximum":83}},
        "required":["gridPath","padIndex"],"additionalProperties":false
    })json",
                    okResult);
    addPadOperation("pads.swap", "Swap two single-note pads", OperationAccess::Write,
                    &handlers::padsSwap, R"json({
        "type":"object","properties":{"gridPath":{},"padA":{"type":"integer","minimum":0,"maximum":83},
        "padB":{"type":"integer","minimum":0,"maximum":83}},
        "required":["gridPath","padA","padB"],"additionalProperties":false
    })json",
                    okResult);
    addPadOperation("pads.update", "Edit pad notes, level, pan, and switches",
                    OperationAccess::Write, &handlers::padsUpdate, R"json({
        "type":"object","properties":{"gridPath":{},"padIndex":{"type":"integer","minimum":0,"maximum":83},
        "lowNote":{"type":"integer","minimum":24,"maximum":87},
        "highNote":{"type":"integer","minimum":24,"maximum":87},
        "rootNote":{"type":"integer","minimum":0,"maximum":127},
        "levelDb":{"type":"number","minimum":-60,"maximum":6},
        "pan":{"type":"number","minimum":-1,"maximum":1},
        "muted":{"type":"boolean"},"solo":{"type":"boolean"},
        "bypassed":{"type":"boolean"}},
        "required":["gridPath","padIndex"],"additionalProperties":false
    })json",
                    padSchema);
}

}  // namespace magda::remote
