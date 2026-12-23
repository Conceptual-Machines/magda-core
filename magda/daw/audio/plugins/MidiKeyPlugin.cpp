// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "plugins/MidiKeyPlugin.hpp"

#include <string>
#include <vector>

#include "music/Scales.hpp"

namespace magda::daw::audio {

const char* MidiKeyPlugin::xmlTypeName = "midi_key";

namespace {

sdk::ParameterDescriptor slotInfo(int index) {
    sdk::ParameterDescriptor info;
    info.index = index;

    const auto discrete = [&info](const char* id, const char* name, float def,
                                  const std::vector<std::string>& choices) {
        info.stableId = id;
        info.name = name;
        info.scale = ParameterScale::Discrete;
        info.minValue = 0.0f;
        info.maxValue = static_cast<float>(choices.size() - 1);
        info.defaultValue = def;
        info.choices = sdk::choicesFromLabels(choices);
    };
    const auto whole = [&info](const char* id, const char* name, float range) {
        info.stableId = id;
        info.name = name;
        info.minValue = -range;
        info.maxValue = range;
        info.defaultValue = 0.0f;
        info.step = 1.0f;
    };

    switch (index) {
        case MidiKeyPlugin::kRoot:
            discrete("root", "Root", 0.0f,
                     {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"});
            break;
        case MidiKeyPlugin::kScale: {
            std::vector<std::string> names;
            for (const auto& scale : music::scaleIntervals)
                names.push_back(scale.name);
            discrete("scale", "Scale", 0.0f, names);
            break;
        }
        case MidiKeyPlugin::kOutOfScale:
            discrete("outofscale", "Out of Scale", 0.0f, {"Off", "Nearest", "Up", "Down", "Drop"});
            break;
        case MidiKeyPlugin::kSteps:
            whole("steps", "Steps", 14.0f);
            break;
        case MidiKeyPlugin::kSemitones:
            whole("semitones", "Semitones", 24.0f);
            break;
        case MidiKeyPlugin::kOctaves:
            whole("octaves", "Octaves", 4.0f);
            break;
        default:
            break;
    }
    return info;
}

}  // namespace

MidiKeyPlugin::MidiKeyPlugin() {
    for (int index = 0; index < kNumParams; ++index) {
        const auto info = slotInfo(index);
        domains_[static_cast<size_t>(index)] = ParameterUtils::domainOf(info);
        values_[static_cast<size_t>(index)] =
            ParameterUtils::realToNormalized(info.defaultValue, ParameterUtils::domainOf(info));
    }
}

sdk::ParameterDescriptor MidiKeyPlugin::parameterDescriptor(int index) const {
    if (index < 0 || index >= kNumParams)
        return {};
    return slotInfo(index);
}

float MidiKeyPlugin::parameterValue(int index) const {
    if (index < 0 || index >= kNumParams)
        return 0.0f;
    return values_[static_cast<size_t>(index)];
}

void MidiKeyPlugin::setParameterValue(int index, float value) {
    if (index < 0 || index >= kNumParams)
        return;
    values_[static_cast<size_t>(index)] = juce::jlimit(0.0f, 1.0f, value);
}

int MidiKeyPlugin::displayIndex(int index) const {
    return juce::roundToInt(ParameterUtils::normalizedToReal(values_[static_cast<size_t>(index)],
                                                             domains_[static_cast<size_t>(index)]));
}

void MidiKeyPlugin::reset() {
    held_.clear();
    noteDisplay_.clear();
    sounding_.store(0, std::memory_order_relaxed);
}

void MidiKeyPlugin::process(DeviceProcessContext& context) {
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
    bool overflowed = false;
    const auto emit = [this, &out, &overflowed](const sdk::MidiEvent& event) {
        overflowed |= !out.addEvent(event);
        noteDisplay_.track(event);
    };

    const auto& scales = music::scaleIntervals;
    const int scaleIndex =
        juce::jlimit(0, static_cast<int>(scales.size()) - 1, displayIndex(kScale));
    const auto& scale = scales[static_cast<size_t>(scaleIndex)].notes;
    const midi_rules::KeySettings key{
        .root = displayIndex(kRoot),
        .outOfScale = static_cast<midi_rules::OutOfScale>(displayIndex(kOutOfScale)),
        .steps = displayIndex(kSteps),
        .semitones = displayIndex(kSemitones),
        .octaves = displayIndex(kOctaves),
    };

    // A change moves the notes already held, so it is heard at once, not on the next note.
    if (key != appliedKey_ || scaleIndex != appliedScale_) {
        held_.forEachPressed(
            [&](int channel, int note, int sent, int velocity, std::uint32_t source) {
                const int target = midi_rules::keyNote(note, key, scale);
                if (target == sent)
                    return;
                if (const int ended = held_.silence(channel, note); ended >= 0)
                    emit(midi_rules::noteEvent(false, channel, ended, 0, source));
                if (target >= 0 && held_.sound(channel, note, target))
                    emit(midi_rules::noteEvent(true, channel, target, velocity, source));
            });
        appliedKey_ = key;
        appliedScale_ = scaleIndex;
    }

    for (int i = 0; i < in.size(); ++i) {
        auto event = in.event(i);
        if (event.numBytes < 2) {
            emit(event);
            continue;
        }
        const int type = event.bytes[0] & 0xF0;
        const int channel = event.bytes[0] & 0x0F;
        const int note = event.bytes[1];
        const bool noteOn = type == 0x90 && event.numBytes > 2 && event.bytes[2] > 0;
        const bool noteOff = type == 0x80 || (type == 0x90 && !noteOn);

        if (noteOn) {
            // A repeated note-on ends the note it started before.
            if (held_.isPressed(channel, note)) {
                if (const int previous = held_.noteOff(channel, note); previous >= 0)
                    emit(midi_rules::noteEvent(false, channel, previous, 0, event.sourceId,
                                               event.sample));
            }
            held_.press(channel, note, event.bytes[2], event.sourceId);
            const int sent = midi_rules::keyNote(note, key, scale);
            // A note another input note already sounds isn't started twice.
            if (sent < 0 || !held_.sound(channel, note, sent))
                continue;
            event.bytes[1] = static_cast<std::uint8_t>(sent);
            emit(event);
        } else if (noteOff) {
            // A note-off with no note-on here started before the device did: key it as it stands.
            const int sent = held_.isPressed(channel, note) ? held_.noteOff(channel, note)
                                                            : midi_rules::keyNote(note, key, scale);
            if (sent < 0)
                continue;
            event.bytes[1] = static_cast<std::uint8_t>(sent);
            emit(event);
        } else if (type == 0xA0) {
            const int sent = held_.sentNote(channel, note);
            if (sent < 0)
                continue;
            event.bytes[1] = static_cast<std::uint8_t>(sent);
            emit(event);
        } else {
            if (midi_rules::endsChannelNotes({event.bytes.data(), event.numBytes}))
                held_.clearChannel(channel);
            emit(event);
        }
    }
    // A full output loses note-offs, so every note ends rather than hang.
    if (overflowed) {
        held_.clear();
        noteDisplay_.clear();
        out.setAllNotesOff(true);
    }
    sounding_.store(held_.soundingPitchClasses(), std::memory_order_relaxed);
}

}  // namespace magda::daw::audio
