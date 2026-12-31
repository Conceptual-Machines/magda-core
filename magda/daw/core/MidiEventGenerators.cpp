// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "MidiEventGenerators.hpp"

#include <algorithm>

#include "ClipArticulations.hpp"

namespace magda {

namespace {

/// @p own with @p added merged in by beat; at one beat @p added goes first, as playback sends it.
template <typename Event, typename Beat>
void mergeFirst(std::vector<Event>& own, std::vector<Event> added, Beat beat) {
    if (added.empty())
        return;
    added.insert(added.end(), own.begin(), own.end());
    std::ranges::stable_sort(added, {}, beat);
    own = std::move(added);
}

}  // namespace

MidiEventGenerators& MidiEventGenerators::getInstance() {
    static MidiEventGenerators instance;
    return instance;
}

void MidiEventGenerators::add(const juce::String& id, Generator generator) {
    generators_[id] = std::move(generator);
    sendChangeMessage();
}

void MidiEventGenerators::remove(const juce::String& id) {
    if (generators_.erase(id) > 0)
        sendChangeMessage();
}

void MidiEventGenerators::changed() {
    sendChangeMessage();
}

std::vector<GeneratedMidiEvent> MidiEventGenerators::generate(const ClipInfo& clip) const {
    if (!clip.isMidi())
        return {};
    auto events = articulations::playbackEvents(clip);
    for (const auto& [id, generator] : generators_) {
        if (!generator)
            continue;
        auto more = generator(clip);
        events.insert(events.end(), more.begin(), more.end());
    }
    return events;
}

void MidiEventGenerators::bakeInto(ClipInfo& clip) const {
    std::vector<MidiNote> notes;
    std::vector<MidiCCData> cc;
    std::vector<MidiPitchBendData> pitchBend;
    std::vector<MidiProgramChangeData> programs;
    std::vector<MidiChannelPressureData> pressure;
    std::vector<MidiPolyAftertouchData> aftertouch;
    for (const auto& event : generate(clip)) {
        switch (event.status & 0xf0) {
            case 0x90:
                if (event.lengthBeats > 0.0 && event.data2 > 0)
                    notes.push_back({.noteNumber = event.data1,
                                     .velocity = event.data2,
                                     .startBeat = event.beat,
                                     .lengthBeats = event.lengthBeats});
                break;
            case 0xb0:
                cc.push_back(
                    {.controller = event.data1, .value = event.data2, .beatPosition = event.beat});
                break;
            case 0xe0:
                pitchBend.push_back(
                    {.value = event.data1 | (event.data2 << 7), .beatPosition = event.beat});
                break;
            case 0xc0:
                programs.push_back({.program = event.data1, .beatPosition = event.beat});
                break;
            case 0xd0:
                pressure.push_back({.value = event.data1, .beatPosition = event.beat});
                break;
            case 0xa0:
                aftertouch.push_back(
                    {.noteNumber = event.data1, .value = event.data2, .beatPosition = event.beat});
                break;
            default:
                break;  // a note-off, which the note-on's length places, or a state select
        }
    }
    mergeFirst(clip.midiNotes, std::move(notes), &MidiNote::startBeat);
    mergeFirst(clip.midiCCData, std::move(cc), &MidiCCData::beatPosition);
    mergeFirst(clip.midiPitchBendData, std::move(pitchBend), &MidiPitchBendData::beatPosition);
    mergeFirst(clip.midiProgramChangeData, std::move(programs),
               &MidiProgramChangeData::beatPosition);
    mergeFirst(clip.midiChannelPressureData, std::move(pressure),
               &MidiChannelPressureData::beatPosition);
    mergeFirst(clip.midiPolyAftertouchData, std::move(aftertouch),
               &MidiPolyAftertouchData::beatPosition);
    clip.ensureMidiEventIds();
}

}  // namespace magda
