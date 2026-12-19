// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "plugins/MidiFilterPlugin.hpp"

#include <string>
#include <vector>

namespace magda::daw::audio {

const char* MidiFilterPlugin::xmlTypeName = "midi_filter";

namespace {

sdk::ParameterDescriptor slotInfo(int index) {
    sdk::ParameterDescriptor info;
    info.index = index;

    const auto noteName = [](const char* id, const char* name, float def) {
        sdk::ParameterDescriptor note;
        std::vector<std::string> names;
        for (int n = 0; n < 128; ++n)
            names.push_back(juce::MidiMessage::getMidiNoteName(n, true, true, 3).toStdString());
        note.stableId = id;
        note.name = name;
        note.scale = ParameterScale::Discrete;
        note.maxValue = 127.0f;
        note.defaultValue = def;
        note.choices = sdk::choicesFromLabels(names);
        return note;
    };
    const auto velocity = [&info](const char* id, const char* name, float def) {
        info.stableId = id;
        info.name = name;
        info.minValue = 1.0f;
        info.maxValue = 127.0f;
        info.defaultValue = def;
        info.step = 1.0f;
    };
    const auto toggle = [&info](const char* id, const char* name) {
        info.stableId = id;
        info.name = name;
        info.scale = ParameterScale::Boolean;
        info.minValue = 0.0f;
        info.maxValue = 1.0f;
        info.defaultValue = 1.0f;
        info.choices = sdk::choicesFromLabels({"Off", "On"});
    };

    switch (index) {
        case MidiFilterPlugin::kNoteLow:
            info = noteName("notelow", "Note Lo", 0.0f);
            info.index = index;
            break;
        case MidiFilterPlugin::kNoteHigh:
            info = noteName("notehigh", "Note Hi", 127.0f);
            info.index = index;
            break;
        case MidiFilterPlugin::kVelocityLow:
            velocity("velocitylow", "Vel Lo", 1.0f);
            break;
        case MidiFilterPlugin::kVelocityHigh:
            velocity("velocityhigh", "Vel Hi", 127.0f);
            break;
        case MidiFilterPlugin::kChannel:
            info.stableId = "channel";
            info.name = "Channel";
            info.scale = ParameterScale::Discrete;
            info.maxValue = 16.0f;
            info.defaultValue = 0.0f;
            info.choices = sdk::choicesFromLabels({"All", "1", "2", "3", "4", "5", "6", "7", "8",
                                                   "9", "10", "11", "12", "13", "14", "15", "16"});
            break;
        case MidiFilterPlugin::kNotes:
            toggle("notes", "Notes");
            break;
        case MidiFilterPlugin::kControllers:
            toggle("controllers", "CC");
            break;
        case MidiFilterPlugin::kPitchBend:
            toggle("pitchbend", "Bend");
            break;
        case MidiFilterPlugin::kPressure:
            toggle("pressure", "Pressure");
            break;
        case MidiFilterPlugin::kProgram:
            toggle("program", "Program");
            break;
        case MidiFilterPlugin::kOther:
            toggle("other", "Other");
            break;
        default:
            break;
    }
    return info;
}

}  // namespace

MidiFilterPlugin::MidiFilterPlugin() {
    for (int index = 0; index < kNumParams; ++index) {
        const auto info = slotInfo(index);
        domains_[static_cast<size_t>(index)] = ParameterUtils::domainOf(info);
        values_[static_cast<size_t>(index)] =
            ParameterUtils::realToNormalized(info.defaultValue, ParameterUtils::domainOf(info));
    }
}

sdk::ParameterDescriptor MidiFilterPlugin::parameterDescriptor(int index) const {
    if (index < 0 || index >= kNumParams)
        return {};
    return slotInfo(index);
}

float MidiFilterPlugin::parameterValue(int index) const {
    if (index < 0 || index >= kNumParams)
        return 0.0f;
    return values_[static_cast<size_t>(index)];
}

void MidiFilterPlugin::setParameterValue(int index, float value) {
    if (index < 0 || index >= kNumParams)
        return;
    values_[static_cast<size_t>(index)] = juce::jlimit(0.0f, 1.0f, value);
}

int MidiFilterPlugin::displayIndex(int index) const {
    return juce::roundToInt(ParameterUtils::normalizedToReal(values_[static_cast<size_t>(index)],
                                                             domains_[static_cast<size_t>(index)]));
}

void MidiFilterPlugin::reset() {
    held_.clear();
    blocked_.reset();
}

void MidiFilterPlugin::monitor(const sdk::MidiEvent& event, bool passed) {
    const auto scope = monitorFifo_.write(1);
    if (scope.blockSize1 + scope.blockSize2 == 0)
        return;  // the monitor isn't being read; drop rather than wait
    auto& entry = monitorEntries_[static_cast<size_t>(scope.blockSize1 > 0 ? scope.startIndex1
                                                                           : scope.startIndex2)];
    entry.bytes = event.bytes;
    entry.numBytes = event.numBytes;
    entry.longSize = event.longSize;
    entry.passed = passed;
}

int MidiFilterPlugin::readMonitor(std::span<MonitorEntry> out) {
    const auto scope = monitorFifo_.read(static_cast<int>(out.size()));
    int count = 0;
    scope.forEach([this, &out, &count](int index) {
        out[static_cast<size_t>(count++)] = monitorEntries_[static_cast<size_t>(index)];
    });
    return count;
}

void MidiFilterPlugin::process(DeviceProcessContext& context) {
    if (context.midiIn == nullptr || context.midiOut == nullptr)
        return;
    const auto& in = *context.midiIn;
    auto& out = *context.midiOut;

    if (in.isAllNotesOff()) {
        held_.clear();
        blocked_.reset();
        out.setAllNotesOff(true);
    }

    midi_rules::FilterSettings filter{
        .noteLow = displayIndex(kNoteLow),
        .noteHigh = displayIndex(kNoteHigh),
        .velocityLow = displayIndex(kVelocityLow),
        .velocityHigh = displayIndex(kVelocityHigh),
        .channel = displayIndex(kChannel),
    };
    for (int kind = 0; kind < static_cast<int>(filter.kinds.size()); ++kind)
        filter.kinds[static_cast<size_t>(kind)] = displayIndex(kNotes + kind) != 0;

    for (int i = 0; i < in.size(); ++i) {
        const auto& event = in.event(i);
        const std::span<const std::uint8_t> bytes =
            event.numBytes > 0 ? std::span<const std::uint8_t>(event.bytes.data(), event.numBytes)
                               : std::span<const std::uint8_t>(event.longData, event.longSize);
        bool passes = false;
        if (event.numBytes >= 2 &&
            ((event.bytes[0] & 0xF0) == 0x80 ||
             ((event.bytes[0] & 0xF0) == 0x90 && (event.numBytes < 3 || event.bytes[2] == 0)))) {
            const int channel = event.bytes[0] & 0x0F;
            const int note = event.bytes[1];
            // A note-off follows its note-on; one whose note-on came before the device is judged
            // on its own, without velocity.
            const auto slot = static_cast<std::size_t>(channel * 128 + note);
            if (held_.isHeld(channel, note)) {
                passes = held_.noteOff(channel, note) >= 0;
            } else if (blocked_.test(slot)) {
                blocked_.reset(slot);
            } else {
                auto unjudged = filter;
                unjudged.velocityLow = 0;
                passes = midi_rules::filterPasses(bytes, unjudged);
            }
        } else {
            passes = midi_rules::filterPasses(bytes, filter);
            const bool noteOn = event.numBytes == 3 && (event.bytes[0] & 0xF0) == 0x90;
            if (noteOn) {
                const int channel = event.bytes[0] & 0x0F;
                blocked_.set(static_cast<std::size_t>(channel * 128 + event.bytes[1]), !passes);
                if (passes)
                    held_.noteOn(channel, event.bytes[1], event.bytes[1]);
            }
        }
        if (passes)
            out.addEvent(event);
        monitor(event, passes);
    }
}

}  // namespace magda::daw::audio
