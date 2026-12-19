// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <vector>

#include "focused_api.hpp"
#include "groove_api.hpp"
#include "magda_api.hpp"
#include "midi_api.hpp"
#include "remote_handlers.hpp"

namespace magda::remote::handlers {

namespace {

bool readBool(const juce::var& input, const char* key, bool fallback) {
    return input[key].isVoid() ? fallback : static_cast<bool>(input[key]);
}

juce::var acceptedResult() {
    auto* object = new juce::DynamicObject();
    object->setProperty("accepted", true);
    return object;
}

juce::var toJsonArray(const std::vector<juce::var>& items) {
    juce::Array<juce::var> array;
    for (const auto& item : items)
        array.add(item);
    return array;
}

}  // namespace

// ===========================================================================
// Grooves (#2297)
// ===========================================================================

HandlerResult groovesList(MagdaApi& api, const juce::var&, const RequestContext&) {
    std::vector<juce::var> items;
    for (const auto& name : api.grooves().getTemplateNames())
        items.emplace_back(name);
    return HandlerResult::ok(toJsonArray(items));
}

HandlerResult groovesUpsert(MagdaApi& api, const juce::var& input, const RequestContext&) {
    std::vector<float> lateness;
    for (const auto& item : *input["latenessProportions"].getArray())
        lateness.push_back(static_cast<float>(static_cast<double>(item)));

    if (!api.grooves().upsertTemplate(input["name"].toString(),
                                      static_cast<int>(input["notesPerBeat"]),
                                      readBool(input, "parameterized", true), lateness))
        return HandlerResult::fail(ErrorCode::Conflict, "groove template was rejected");
    return HandlerResult::ok(acceptedResult());
}

// ===========================================================================
// Focused device macros (#2297)
// ===========================================================================

namespace {

constexpr int FOCUSED_MACRO_COUNT = 16;

juce::var focusedResult(MagdaApi& api) {
    auto& focused = api.focused();
    auto* result = new juce::DynamicObject();
    const bool hasFocus = focused.hasFocus();
    result->setProperty("hasFocus", hasFocus);
    result->setProperty("name", focused.getFocusedName());
    juce::Array<juce::var> macros;
    if (hasFocus) {
        for (int i = 0; i < FOCUSED_MACRO_COUNT; ++i) {
            auto* macro = new juce::DynamicObject();
            macro->setProperty("index", i);
            macro->setProperty("name", focused.getMacroName(i));
            macro->setProperty("value", focused.getMacroValue(i));
            macros.add(macro);
        }
    }
    result->setProperty("macros", macros);
    return result;
}

}  // namespace

HandlerResult focusedGet(MagdaApi& api, const juce::var&, const RequestContext&) {
    return HandlerResult::ok(focusedResult(api));
}

HandlerResult focusedSetMacro(MagdaApi& api, const juce::var& input, const RequestContext&) {
    // setMacroValue is a silent no-op without focus; refusing is the honest
    // answer over a wire where the caller cannot see the panel.
    if (!api.focused().hasFocus())
        return HandlerResult::fail(ErrorCode::Conflict, "no device or rack is focused");
    api.focused().setMacroValue(static_cast<int>(input["index"]),
                                static_cast<float>(static_cast<double>(input["value"])));
    return HandlerResult::ok(focusedResult(api));
}

HandlerResult focusedCycleDevice(MagdaApi& api, const juce::var& input, const RequestContext&) {
    api.focused().cycleDevice(static_cast<int>(input["direction"]));
    return HandlerResult::ok(focusedResult(api));
}

// ===========================================================================
// Hardware MIDI out (#2297) — the first operations behind `hardware-midi`
// ===========================================================================

namespace {

std::vector<juce::uint8> readByteArray(const juce::var& value) {
    std::vector<juce::uint8> bytes;
    for (const auto& item : *value.getArray())
        bytes.push_back(static_cast<juce::uint8>(static_cast<int>(item)));
    return bytes;
}

}  // namespace

HandlerResult midiListOutputPorts(MagdaApi& api, const juce::var&, const RequestContext&) {
    std::vector<juce::var> items;
    for (const auto& name : api.midi().getOutputPortNames())
        items.emplace_back(name);
    return HandlerResult::ok(toJsonArray(items));
}

HandlerResult midiSend(MagdaApi& api, const juce::var& input, const RequestContext&) {
    const auto bytes = readByteArray(input["bytes"]);
    // A channel message only: the schema caps the length at 3 and the status
    // byte range excludes SysEx framing, but the length still has to match what
    // the status byte promises — juce::MidiMessage asserts on malformed data
    // rather than rejecting it.
    const int expected = juce::MidiMessage::getMessageLengthFromFirstByte(bytes.front());
    if (static_cast<int>(bytes.size()) != expected)
        return HandlerResult::fail(ErrorCode::ValidationFailed,
                                   "status byte " + juce::String(bytes.front()) + " expects " +
                                       juce::String(expected) + " bytes, got " +
                                       juce::String(static_cast<int>(bytes.size())));

    const juce::MidiMessage message(bytes.data(), static_cast<int>(bytes.size()));
    if (!api.midi().sendMidi(input["port"].toString(), message))
        return HandlerResult::fail(ErrorCode::NotFound, "MIDI output '" + input["port"].toString() +
                                                            "' cannot be opened");
    // Delivered to hardware, but no project state changed: `unchanged` keeps
    // the revision still, the undo stack clean, and change feeds quiet.
    return HandlerResult::unchanged(acceptedResult());
}

HandlerResult midiSendSysEx(MagdaApi& api, const juce::var& input, const RequestContext&) {
    const auto bytes = readByteArray(input["bytes"]);
    if (!api.midi().sendSysEx(input["port"].toString(), bytes.data(), bytes.size()))
        return HandlerResult::fail(ErrorCode::NotFound, "MIDI output '" + input["port"].toString() +
                                                            "' cannot be opened");
    return HandlerResult::unchanged(acceptedResult());
}

}  // namespace magda::remote::handlers
