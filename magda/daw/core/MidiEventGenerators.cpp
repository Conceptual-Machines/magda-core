// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "MidiEventGenerators.hpp"

namespace magda {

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
    std::vector<GeneratedMidiEvent> events;
    if (!clip.isMidi())
        return events;
    for (const auto& [id, generator] : generators_) {
        if (!generator)
            continue;
        auto more = generator(clip);
        events.insert(events.end(), more.begin(), more.end());
    }
    return events;
}

}  // namespace magda
