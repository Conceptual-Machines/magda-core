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
    noteDisplay_.clear();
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
    noteDisplay_.beginBlock();
    if (context.midiIn == nullptr || context.midiOut == nullptr)
        return;
    const auto& in = *context.midiIn;
    auto& out = *context.midiOut;

    if (in.isAllNotesOff()) {
        held_.clear();
        noteDisplay_.clear();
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

    bool overflowed = false;
    const auto emit = [this, &out, &overflowed](const sdk::MidiEvent& event) {
        overflowed |= !out.addEvent(event);
        noteDisplay_.track(event);
    };

    // A change re-judges the notes already held, so it is heard at once, not on the next note.
    if (filter != appliedFilter_) {
        held_.forEachPressed(
            [&](int channel, int note, int sent, int velocity, std::uint32_t source) {
                const std::array<std::uint8_t, 3> pressed{static_cast<std::uint8_t>(0x90 | channel),
                                                          static_cast<std::uint8_t>(note),
                                                          static_cast<std::uint8_t>(velocity)};
                const bool passes = midi_rules::filterPasses(pressed, filter);
                if (sent >= 0 && !passes) {
                    if (const int ended = held_.silence(channel, note); ended >= 0)
                        emit(midi_rules::noteEvent(false, channel, ended, 0, source));
                } else if (sent < 0 && passes && held_.sound(channel, note, note)) {
                    emit(midi_rules::noteEvent(true, channel, note, velocity, source));
                }
            });
        appliedFilter_ = filter;
    }

    for (int i = 0; i < in.size(); ++i) {
        const auto& event = in.event(i);
        const std::span<const std::uint8_t> bytes =
            event.numBytes > 0 ? std::span<const std::uint8_t>(event.bytes.data(), event.numBytes)
                               : std::span<const std::uint8_t>(event.longData, event.longSize);
        const int type = event.numBytes >= 2 ? event.bytes[0] & 0xF0 : 0;
        const int channel = event.bytes[0] & 0x0F;
        const int note = event.bytes[1];
        const bool noteOn = type == 0x90 && event.numBytes > 2 && event.bytes[2] > 0;
        const bool noteOff = type == 0x80 || (type == 0x90 && !noteOn);

        bool passes = false;
        if (noteOff) {
            // A note-off follows its note-on; one whose note-on came before the device is judged
            // on its own, without velocity.
            if (held_.isPressed(channel, note)) {
                passes = held_.noteOff(channel, note) >= 0;
            } else {
                auto unjudged = filter;
                unjudged.velocityLow = 0;
                passes = midi_rules::filterPasses(bytes, unjudged);
            }
        } else if (noteOn) {
            if (held_.isPressed(channel, note)) {
                if (const int previous = held_.noteOff(channel, note); previous >= 0)
                    emit(midi_rules::noteEvent(false, channel, previous, 0, event.sourceId,
                                               event.sample));
            }
            held_.press(channel, note, event.bytes[2], event.sourceId);
            passes = midi_rules::filterPasses(bytes, filter);
            if (passes)
                held_.sound(channel, note, note);
        } else {
            passes = midi_rules::filterPasses(bytes, filter);
            // Only an All Notes Off that reaches the instrument ends the notes held here.
            if (passes && midi_rules::endsChannelNotes(bytes))
                held_.clearChannel(channel);
        }
        if (passes)
            emit(event);
        monitor(event, passes);
    }
    // A full output loses note-offs, so every note ends rather than hang.
    if (overflowed) {
        held_.clear();
        noteDisplay_.clear();
        out.setAllNotesOff(true);
    }
}

}  // namespace magda::daw::audio
