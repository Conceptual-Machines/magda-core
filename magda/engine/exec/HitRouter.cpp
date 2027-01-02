// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "exec/HitRouter.hpp"

#include <algorithm>
#include <cmath>

#include "core/NoteTagMessage.hpp"

namespace magda::engine {

namespace {

constexpr int kAllSoundOff = 120;

constexpr std::uint64_t bitOf(int port) {
    return std::uint64_t{1} << port;
}

/// The chains that take turns, by bit.
std::uint64_t numbered(const HitRouter::Chains& chains) {
    std::uint64_t mask = 0;
    for (std::size_t port = 0; port < chains.routes.size(); ++port)
        if (chains.routes[port].variation > 0)
            mask |= bitOf(static_cast<int>(port));
    return mask;
}

}  // namespace

void HitRouter::prepare(double sampleRate) {
    sampleRate_ = sampleRate;
    fadeSamples_ = std::max(1, static_cast<int>(std::lround(kFadeSeconds * sampleRate)));
    restart();
    count_ = 0;
    stamps_.fill(0);
    forgetNotes();
}

void HitRouter::forgetNotes() {
    stopAt_.fill(kNone);
    struckOn_.fill(0);
    routed_.fill(0);
    ringing_.fill(0);
    live_.fill(0);
    tag_.reset();
    keys_.releaseAll();
}

void HitRouter::process(const Chains& chains, const juce::MidiBuffer& in, juce::MidiBuffer& hits,
                        std::span<juce::MidiBuffer* const> outs, int numSamples) {
    follow(chains.routes);
    variations_ = 0;
    for (const auto& route : chains.routes)
        variations_ = std::max(variations_, route.variation);
    keys_.setFirst(chains.rules.firstKey);

    for (const auto metadata : in) {
        const auto at = metadata.samplePosition;
        stopFaded(outs, at);

        // A system exclusive passes as bytes: making a message of it allocates.
        if (metadata.numBytes > 3) {
            if (const auto tag = NoteTagMessage::parse(metadata.data, metadata.numBytes);
                tag && chains.rules.multichannel) {
                tag_ = tag;
                continue;
            }
            if (const auto select = StateSelectMessage::parse(metadata.data, metadata.numBytes);
                select && select->device == StateSelectMessage::rackTarget(chains.rack)) {
                selected_ = select->state + 1;
                continue;
            }
            for (auto* out : outs)
                out->addEvent(metadata.data, metadata.numBytes, at);
            continue;
        }

        const auto message = metadata.getMessage();
        // The keys that pick a variation sound in no chain.
        if (message.isNoteOn() && keys_.press(message.getNoteNumber(), variations_)) {
            selected_ = 0;
            continue;
        }
        if (message.isNoteOff() && keys_.release(message.getNoteNumber()))
            continue;
        if (message.isAllNotesOff() || message.isAllSoundOff())
            keys_.releaseAll();

        if (message.isNoteOn()) {
            strike(chains, message, at, hits, outs);
            continue;
        }

        // A note this table does not know goes everywhere: a stray note-off ends nothing.
        auto targets = ~std::uint64_t{0};
        if (message.isNoteOff() || message.isAftertouch())
            if (const auto held = release(chains, message); held != 0)
                targets = held;
        for (std::size_t port = 0; port < outs.size(); ++port)
            if ((targets & bitOf(static_cast<int>(port))) != 0)
                outs[port]->addEvent(message, at);
    }

    stopFaded(outs, numSamples - 1);
    for (auto& stop : stopAt_)
        if (stop != kNone)
            stop -= numSamples;
}

int HitRouter::takeTag(const juce::MidiMessage& message) {
    const bool named = tag_ && tag_->isFor(message.getChannel(), message.getNoteNumber());
    const int channel = named ? tag_->value : -1;
    tag_.reset();
    return channel;
}

std::uint64_t HitRouter::channelFor(const Chains& chains, const juce::MidiMessage& message) {
    const int named = takeTag(message);
    const int channel = named >= 0               ? named
                        : chains.liveChannel > 0 ? chains.liveChannel
                                                 : message.getChannel();
    std::uint64_t chain = count_ > 0 ? 1 : 0;
    for (std::size_t port = 0; port < count_; ++port)
        if (chains.routes[port].channel == channel)
            chain = bitOf(static_cast<int>(port));
    if (named < 0)
        live_[slotOf(message.getChannel(), message.getNoteNumber())] |= chain;
    return chain;
}

std::uint64_t HitRouter::release(const Chains& chains, const juce::MidiMessage& message) {
    const auto slot = slotOf(message.getChannel(), message.getNoteNumber());
    auto held = routed_[slot];
    if (!message.isNoteOff())
        return held;

    if (chains.rules.multichannel) {
        if (const int named = takeTag(message); named >= 0) {
            for (std::size_t port = 0; port < count_; ++port)
                if (chains.routes[port].channel != named)
                    held &= ~bitOf(static_cast<int>(port));
        } else if ((held & live_[slot]) != 0) {
            held &= live_[slot];
            live_[slot] = 0;
        }
    }
    routed_[slot] &= ~held;
    return held;
}

void HitRouter::strike(const Chains& chains, const juce::MidiMessage& message, int at,
                       juce::MidiBuffer& hits, std::span<juce::MidiBuffer* const> outs) {
    const int note = message.getNoteNumber();
    const int velocity = message.getVelocity();
    const auto playing = chains.rules.multichannel
                             ? channelFor(chains, message) & pick(chains, note, velocity)
                             : pick(chains, note, velocity);
    if (playing == 0)
        return;

    const auto slot = slotOf(message.getChannel(), note);
    if (chains.rules.cutRepeats)
        cut(ringing_[slot] & ~playing & numbered(chains), at, hits);

    for (std::size_t port = 0; port < count_; ++port) {
        if ((playing & bitOf(static_cast<int>(port))) == 0)
            continue;
        // Struck again inside its own fade: what was fading stops here, ahead of the new note.
        if (stopAt_[port] != kNone) {
            stopAt_[port] = at;
            stopFaded(outs, at);
        }
        if (chains.rules.cutRepeats && chains.routes[port].variation > 0)
            hits.addEvent(juce::MidiMessage::noteOn(1, static_cast<int>(port),
                                                    static_cast<juce::uint8>(velocity)),
                          at);
        const auto scaled = std::lround(velocity * chains.zones[port].gainFor(note, velocity));
        outs[port]->addEvent(
            juce::MidiMessage::noteOn(message.getChannel(), note,
                                      static_cast<juce::uint8>(std::clamp(scaled, 1L, 127L))),
            at);
        struckOn_[port] |= static_cast<std::uint16_t>(1 << (message.getChannel() - 1));
    }
    routed_[slot] |= playing;
    ringing_[slot] |= playing;
}

std::uint64_t HitRouter::pick(const Chains& chains, int note, int velocity) {
    std::uint64_t taking = 0;
    int lowest = 0;
    picker_.begin();
    for (std::size_t port = 0; port < count_; ++port) {
        if (chains.zones[port].gainFor(note, velocity) <= 0.0f)
            continue;
        const auto bit = bitOf(static_cast<int>(port));
        const int variation = chains.routes[port].variation;
        if (variation == 0) {
            taking |= bit;
        } else if ((chains.playable & bit) != 0) {
            picker_.offer(variation, stamps_[port]);
            lowest = lowest == 0 ? variation : std::min(lowest, variation);
            taking |= bit;
        }
    }

    const int picked = pickedVariation();
    const int turn = picked > 0 ? takePicked(picked, lowest) : picker_.pick(chains.rules.order);
    for (std::size_t port = 0; port < count_; ++port) {
        const int variation = chains.routes[port].variation;
        const auto bit = bitOf(static_cast<int>(port));
        if (variation == 0 || (taking & bit) == 0)
            continue;
        if (variation == turn)
            stamps_[port] = picker_.stamp();
        else
            taking &= ~bit;
    }
    return taking;
}

int HitRouter::takePicked(int picked, int lowest) {
    if (picker_.take(picked))
        return picked;
    picker_.take(lowest);
    return lowest;
}

void HitRouter::cut(std::uint64_t cut, int at, juce::MidiBuffer& hits) {
    if (cut == 0)
        return;
    for (std::size_t port = 0; port < count_; ++port)
        if ((cut & bitOf(static_cast<int>(port))) != 0) {
            stopAt_[port] = at + fadeSamples_;
            hits.addEvent(juce::MidiMessage::noteOn(1, static_cast<int>(port) + kHitCutOffset,
                                                    juce::uint8{127}),
                          at);
        }
    // Every note of a fading chain goes with it.
    for (auto& ringing : ringing_)
        ringing &= ~cut;
}

void HitRouter::stopFaded(std::span<juce::MidiBuffer* const> outs, int upTo) {
    for (std::size_t port = 0; port < count_; ++port) {
        if (stopAt_[port] == kNone || stopAt_[port] > upTo)
            continue;
        for (int channel = 1; channel <= 16; ++channel)
            if ((struckOn_[port] >> (channel - 1) & 1) != 0)
                outs[port]->addEvent(juce::MidiMessage::controllerEvent(channel, kAllSoundOff, 0),
                                     std::max(0, stopAt_[port]));
        struckOn_[port] = 0;
        stopAt_[port] = kNone;
    }
}

void HitRouter::follow(std::span<const HitRoute> routes) {
    if (routes.size() == count_ &&
        std::ranges::equal(routes, std::span(ids_).first(count_), {}, &HitRoute::chain))
        return;

    const auto oldIds = ids_;
    const auto oldStamps = stamps_;
    const auto oldStops = stopAt_;
    const auto oldStruckOn = struckOn_;
    const auto oldCount = count_;

    std::array<int, kMaxZoneRoutes> movedTo{};
    movedTo.fill(kNone);
    stamps_.fill(0);
    stopAt_.fill(kNone);
    struckOn_.fill(0);
    count_ = std::min(routes.size(), kMaxZoneRoutes);
    for (std::size_t port = 0; port < count_; ++port) {
        ids_[port] = routes[port].chain;
        for (std::size_t old = 0; old < oldCount; ++old) {
            if (oldIds[old] != ids_[port])
                continue;
            movedTo[old] = static_cast<int>(port);
            stamps_[port] = oldStamps[old];
            stopAt_[port] = oldStops[old];
            struckOn_[port] = oldStruckOn[old];
        }
    }

    for (auto* notes : {&routed_, &ringing_, &live_})
        for (auto& mask : *notes) {
            std::uint64_t moved = 0;
            for (std::size_t old = 0; mask != 0 && old < oldCount; ++old)
                if ((mask & bitOf(static_cast<int>(old))) != 0 && movedTo[old] != kNone)
                    moved |= bitOf(movedTo[old]);
            mask = moved;
        }
}

}  // namespace magda::engine
