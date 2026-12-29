// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "osc/OscAddress.hpp"

namespace magda::osc {

namespace {

/// The deepest address in the namespace is `/magda/track/{n}/clip/{s}/launch`.
constexpr int kMaxSegments = 6;

/**
 * @brief One '/'-delimited component, pointing into the caller's address.
 *
 * A view rather than a copy: parsing runs on the receive thread for every
 * datagram, and splitting into `juce::String`s would allocate once per
 * component per message — a per-packet cost paid to look at a handful of bytes.
 */
struct Segment {
    const char* data = nullptr;
    int length = 0;

    bool equals(const char* literal) const {
        int i = 0;
        for (; i < length; ++i)
            if (literal[i] == '\0' || literal[i] != data[i])
                return false;
        return literal[i] == '\0';
    }
};

/**
 * @brief Split an address into its components without allocating.
 *
 * @return the number of components, -1 when the address is not well formed
 *         (OSC addresses begin with '/'), or a count above `kMaxSegments` when
 *         it is deeper than anything in the namespace.
 *
 * Bytes are compared raw. A multi-byte UTF-8 sequence matches no literal here
 * and parses as no digit, which is the answer we want for it anyway.
 */
int splitAddress(juce::StringRef address, Segment* out) {
    const char* cursor = address.text.getAddress();
    if (cursor == nullptr || *cursor != '/')
        return -1;
    ++cursor;

    int count = 0;
    const char* segmentStart = cursor;
    for (;; ++cursor) {
        if (*cursor != '/' && *cursor != '\0')
            continue;
        if (count == kMaxSegments)
            return kMaxSegments + 1;
        out[count].data = segmentStart;
        out[count].length = static_cast<int>(cursor - segmentStart);
        ++count;
        if (*cursor == '\0')
            return count;
        segmentStart = cursor + 1;
    }
}

/**
 * @brief Parse a strictly decimal 1-based index, or 0 if it is not one.
 *
 * Deliberately not `String::getIntValue`, which answers 0 for "abc", 3 for
 * "3x" and 3 for "3.7" — every one of which would turn a malformed or
 * pattern-bearing address into a plausible-looking command. Leading zeros are
 * rejected too, so one address means one thing: "/magda/track/03/volume" is not
 * a second spelling of track 3.
 */
int parseIndex(const Segment& token, int maxValue) {
    if (token.length <= 0 || token.length > 3)
        return 0;
    if (token.data[0] == '0')  // covers "0" itself and any leading-zero spelling
        return 0;

    int value = 0;
    for (int i = 0; i < token.length; ++i) {
        const char c = token.data[i];
        if (c < '0' || c > '9')
            return 0;
        value = (value * 10) + (c - '0');
    }
    return value <= maxValue ? value : 0;
}

OscCommand unindexed(OscCommandKind kind) {
    return OscCommand{kind, 0, 0};
}

}  // namespace

// ============================================================================
// Argument conventions
// ============================================================================

OscArgKind argKindFor(OscCommandKind kind) {
    switch (kind) {
        case OscCommandKind::TransportPlay:
        case OscCommandKind::TransportStop:
        case OscCommandKind::SessionStop:
        case OscCommandKind::SceneLaunch:
        case OscCommandKind::TrackClipStop:
        case OscCommandKind::ClipLaunch:
            return OscArgKind::Trigger;
        case OscCommandKind::TransportRecord:
        case OscCommandKind::TransportLoop:
        case OscCommandKind::TrackMute:
        case OscCommandKind::TrackSolo:
        case OscCommandKind::TrackArm:
            return OscArgKind::Toggle;
        case OscCommandKind::TransportTempo:
            return OscArgKind::Bpm;
        case OscCommandKind::TransportPosition:
            return OscArgKind::Beats;
        case OscCommandKind::TransportSeekBeats:
        case OscCommandKind::TransportSeekBars:
            return OscArgKind::Delta;
        case OscCommandKind::MasterVolume:
        case OscCommandKind::MasterPan:
        case OscCommandKind::FocusedMacro:
        case OscCommandKind::TrackVolume:
        case OscCommandKind::TrackPan:
        case OscCommandKind::TrackSend:
            return OscArgKind::Normalized;
        case OscCommandKind::ClipState:
        case OscCommandKind::MasterMeter:
        case OscCommandKind::TrackMeter:
            return OscArgKind::Readout;
        case OscCommandKind::FocusedName:
        case OscCommandKind::FocusedMacroName:
        case OscCommandKind::SceneName:
        case OscCommandKind::TrackName:
        case OscCommandKind::ClipName:
            return OscArgKind::Text;
    }
    return OscArgKind::Normalized;
}

bool isOscFeedbackAddress(OscCommandKind kind) {
    switch (kind) {
        case OscCommandKind::TransportSeekBeats:
        case OscCommandKind::TransportSeekBars:
        case OscCommandKind::SessionStop:
        case OscCommandKind::SceneLaunch:
        case OscCommandKind::TrackClipStop:
        case OscCommandKind::ClipLaunch:
            return false;
        default:
            return true;
    }
}

// ============================================================================
// Parsing
// ============================================================================

std::optional<OscCommand> parseOscAddress(juce::StringRef address) {
    Segment parts[kMaxSegments];
    const int count = splitAddress(address, parts);
    if (count < 2 || count > kMaxSegments)
        return std::nullopt;
    if (!parts[0].equals("magda"))
        return std::nullopt;

    const auto& section = parts[1];

    if (section.equals("transport")) {
        // The one transport address with a component of its own: bars are a
        // different unit rather than a different command, so they hang off
        // seek instead of taking a leaf name that has to be read as one word.
        if (count == 4) {
            if (parts[2].equals("seek") && parts[3].equals("bars"))
                return unindexed(OscCommandKind::TransportSeekBars);
            return std::nullopt;
        }

        if (count != 3)
            return std::nullopt;
        const auto& leaf = parts[2];
        if (leaf.equals("play"))
            return unindexed(OscCommandKind::TransportPlay);
        if (leaf.equals("stop"))
            return unindexed(OscCommandKind::TransportStop);
        if (leaf.equals("record"))
            return unindexed(OscCommandKind::TransportRecord);
        if (leaf.equals("loop"))
            return unindexed(OscCommandKind::TransportLoop);
        if (leaf.equals("tempo"))
            return unindexed(OscCommandKind::TransportTempo);
        if (leaf.equals("position"))
            return unindexed(OscCommandKind::TransportPosition);
        if (leaf.equals("seek"))
            return unindexed(OscCommandKind::TransportSeekBeats);
        return std::nullopt;
    }

    if (section.equals("master")) {
        if (count != 3)
            return std::nullopt;
        if (parts[2].equals("volume"))
            return unindexed(OscCommandKind::MasterVolume);
        if (parts[2].equals("pan"))
            return unindexed(OscCommandKind::MasterPan);
        if (parts[2].equals("meter"))
            return unindexed(OscCommandKind::MasterMeter);
        return std::nullopt;
    }

    if (section.equals("focused")) {
        if (count == 3 && parts[2].equals("name"))
            return unindexed(OscCommandKind::FocusedName);
        if (count < 4 || !parts[2].equals("macro"))
            return std::nullopt;
        const int macro = parseIndex(parts[3], kMaxMacroNumber);
        if (macro == 0)
            return std::nullopt;
        if (count == 4)
            return OscCommand{OscCommandKind::FocusedMacro, macro, 0};
        if (count == 5 && parts[4].equals("name"))
            return OscCommand{OscCommandKind::FocusedMacroName, macro, 0};
        return std::nullopt;
    }

    if (section.equals("session")) {
        if (count == 3 && parts[2].equals("stop"))
            return unindexed(OscCommandKind::SessionStop);
        if (count != 5 || !parts[2].equals("scene"))
            return std::nullopt;
        const int scene = parseIndex(parts[3], kMaxSceneNumber);
        if (scene == 0)
            return std::nullopt;
        if (parts[4].equals("launch"))
            return OscCommand{OscCommandKind::SceneLaunch, scene, 0};
        if (parts[4].equals("name"))
            return OscCommand{OscCommandKind::SceneName, scene, 0};
        return std::nullopt;
    }

    if (section.equals("track")) {
        if (count < 4)
            return std::nullopt;
        const int track = parseIndex(parts[2], kMaxTrackNumber);
        if (track == 0)
            return std::nullopt;

        const auto& leaf = parts[3];
        if (count == 4) {
            if (leaf.equals("volume"))
                return OscCommand{OscCommandKind::TrackVolume, track, 0};
            if (leaf.equals("pan"))
                return OscCommand{OscCommandKind::TrackPan, track, 0};
            if (leaf.equals("mute"))
                return OscCommand{OscCommandKind::TrackMute, track, 0};
            if (leaf.equals("solo"))
                return OscCommand{OscCommandKind::TrackSolo, track, 0};
            if (leaf.equals("arm"))
                return OscCommand{OscCommandKind::TrackArm, track, 0};
            if (leaf.equals("name"))
                return OscCommand{OscCommandKind::TrackName, track, 0};
            if (leaf.equals("meter"))
                return OscCommand{OscCommandKind::TrackMeter, track, 0};
            return std::nullopt;
        }

        if (leaf.equals("clip")) {
            if (count == 5 && parts[4].equals("stop"))
                return OscCommand{OscCommandKind::TrackClipStop, track, 0};
            const int scene = count == 6 ? parseIndex(parts[4], kMaxSceneNumber) : 0;
            if (scene == 0)
                return std::nullopt;
            if (parts[5].equals("launch"))
                return OscCommand{OscCommandKind::ClipLaunch, track, scene};
            if (parts[5].equals("state"))
                return OscCommand{OscCommandKind::ClipState, track, scene};
            if (parts[5].equals("name"))
                return OscCommand{OscCommandKind::ClipName, track, scene};
            return std::nullopt;
        }

        if (count == 5 && leaf.equals("send")) {
            const int send = parseIndex(parts[4], kMaxSendNumber);
            return send > 0 ? std::optional(OscCommand{OscCommandKind::TrackSend, track, send})
                            : std::nullopt;
        }
        return std::nullopt;
    }

    return std::nullopt;
}

// ============================================================================
// Formatting
// ============================================================================

namespace {

juce::String trackAddress(const OscCommand& command, const char* leaf) {
    return "/magda/track/" + juce::String(command.index) + leaf;
}

juce::String clipAddress(const OscCommand& command, const char* leaf) {
    return trackAddress(command, "/clip/") + juce::String(command.subIndex) + leaf;
}

juce::String sceneAddress(const OscCommand& command, const char* leaf) {
    return "/magda/session/scene/" + juce::String(command.index) + leaf;
}

}  // namespace

juce::String formatOscAddress(const OscCommand& command) {
    switch (command.kind) {
        case OscCommandKind::TransportPlay:
            return "/magda/transport/play";
        case OscCommandKind::TransportStop:
            return "/magda/transport/stop";
        case OscCommandKind::TransportRecord:
            return "/magda/transport/record";
        case OscCommandKind::TransportLoop:
            return "/magda/transport/loop";
        case OscCommandKind::TransportTempo:
            return "/magda/transport/tempo";
        case OscCommandKind::TransportPosition:
            return "/magda/transport/position";
        case OscCommandKind::TransportSeekBeats:
            return "/magda/transport/seek";
        case OscCommandKind::TransportSeekBars:
            return "/magda/transport/seek/bars";
        case OscCommandKind::MasterVolume:
            return "/magda/master/volume";
        case OscCommandKind::MasterPan:
            return "/magda/master/pan";
        case OscCommandKind::FocusedMacro:
            return "/magda/focused/macro/" + juce::String(command.index);
        case OscCommandKind::TrackVolume:
            return "/magda/track/" + juce::String(command.index) + "/volume";
        case OscCommandKind::TrackPan:
            return "/magda/track/" + juce::String(command.index) + "/pan";
        case OscCommandKind::TrackMute:
            return "/magda/track/" + juce::String(command.index) + "/mute";
        case OscCommandKind::TrackSolo:
            return "/magda/track/" + juce::String(command.index) + "/solo";
        case OscCommandKind::TrackSend:
            return "/magda/track/" + juce::String(command.index) + "/send/" +
                   juce::String(command.subIndex);
        case OscCommandKind::SessionStop:
            return "/magda/session/stop";
        case OscCommandKind::FocusedName:
            return "/magda/focused/name";
        case OscCommandKind::FocusedMacroName:
            return "/magda/focused/macro/" + juce::String(command.index) + "/name";
        case OscCommandKind::SceneLaunch:
            return sceneAddress(command, "/launch");
        case OscCommandKind::SceneName:
            return sceneAddress(command, "/name");
        case OscCommandKind::TrackArm:
            return trackAddress(command, "/arm");
        case OscCommandKind::TrackName:
            return trackAddress(command, "/name");
        case OscCommandKind::TrackClipStop:
            return trackAddress(command, "/clip/stop");
        case OscCommandKind::ClipLaunch:
            return clipAddress(command, "/launch");
        case OscCommandKind::ClipState:
            return clipAddress(command, "/state");
        case OscCommandKind::ClipName:
            return clipAddress(command, "/name");
        case OscCommandKind::MasterMeter:
            return "/magda/master/meter";
        case OscCommandKind::TrackMeter:
            return trackAddress(command, "/meter");
    }
    jassertfalse;  // every kind is covered above
    return {};
}

// ============================================================================
// Slot mapping
// ============================================================================

static_assert(static_cast<int>(OscCommandKind::MasterPan) + 1 == kOscUnindexedSlots,
              "The unindexed kinds must be the leading run of OscCommandKind for the "
              "identity mapping below to hold");

int oscSlotIndex(const OscCommand& command) {
    const int kindOrdinal = static_cast<int>(command.kind);
    if (kindOrdinal < kOscUnindexedSlots)
        return kindOrdinal;

    if (command.kind == OscCommandKind::FocusedMacro)
        return kOscUnindexedSlots + command.index - 1;

    const int trackBase = kOscTrackSlotBase + ((command.index - 1) * kOscPerTrackSlots);
    const int sceneBase = kOscSceneSlotBase + ((command.index - 1) * kOscPerSceneSlots);
    const int extraBase = kOscTrackExtraSlotBase + ((command.index - 1) * kOscPerTrackExtraSlots);
    const int clipBase =
        kOscClipSlotBase +
        ((((command.index - 1) * kMaxSceneNumber) + command.subIndex - 1) * kOscPerClipSlots);
    switch (command.kind) {
        case OscCommandKind::TrackVolume:
            return trackBase;
        case OscCommandKind::TrackPan:
            return trackBase + 1;
        case OscCommandKind::TrackMute:
            return trackBase + 2;
        case OscCommandKind::TrackSolo:
            return trackBase + 3;
        case OscCommandKind::TrackSend:
            return trackBase + 4 + command.subIndex - 1;
        case OscCommandKind::SessionStop:
            return kOscCoalescedSlotCount;
        case OscCommandKind::FocusedName:
            return kOscCoalescedSlotCount + 1;
        case OscCommandKind::FocusedMacroName:
            return kOscMacroNameSlotBase + command.index - 1;
        case OscCommandKind::SceneLaunch:
            return sceneBase;
        case OscCommandKind::SceneName:
            return sceneBase + 1;
        case OscCommandKind::TrackArm:
            return extraBase;
        case OscCommandKind::TrackName:
            return extraBase + 1;
        case OscCommandKind::TrackClipStop:
            return extraBase + 2;
        case OscCommandKind::ClipLaunch:
            return clipBase;
        case OscCommandKind::ClipState:
            return clipBase + 1;
        case OscCommandKind::ClipName:
            return clipBase + 2;
        case OscCommandKind::MasterMeter:
            return kOscMeterSlotBase;
        case OscCommandKind::TrackMeter:
            return kOscMeterSlotBase + command.index;
        default:
            break;
    }
    jassertfalse;  // every kind is covered above
    return 0;
}

namespace {

/// The slots past the coalesced ones, block by block in the order the header lays them out.
OscCommand feedbackCommandForSlot(int slot) {
    if (slot == kOscCoalescedSlotCount)
        return unindexed(OscCommandKind::SessionStop);
    if (slot < kOscMacroNameSlotBase)
        return unindexed(OscCommandKind::FocusedName);
    if (slot < kOscSceneSlotBase)
        return {OscCommandKind::FocusedMacroName, slot - kOscMacroNameSlotBase + 1, 0};

    if (slot < kOscTrackExtraSlotBase) {
        const int offset = slot - kOscSceneSlotBase;
        const auto kind = offset % kOscPerSceneSlots == 0 ? OscCommandKind::SceneLaunch
                                                          : OscCommandKind::SceneName;
        return {kind, (offset / kOscPerSceneSlots) + 1, 0};
    }

    if (slot < kOscClipSlotBase) {
        constexpr OscCommandKind kinds[kOscPerTrackExtraSlots] = {
            OscCommandKind::TrackArm, OscCommandKind::TrackName, OscCommandKind::TrackClipStop};
        const int offset = slot - kOscTrackExtraSlotBase;
        return {kinds[offset % kOscPerTrackExtraSlots], (offset / kOscPerTrackExtraSlots) + 1, 0};
    }

    if (slot < kOscMeterSlotBase) {
        constexpr OscCommandKind kinds[kOscPerClipSlots] = {
            OscCommandKind::ClipLaunch, OscCommandKind::ClipState, OscCommandKind::ClipName};
        const int offset = slot - kOscClipSlotBase;
        const int cell = offset / kOscPerClipSlots;
        return {kinds[offset % kOscPerClipSlots], (cell / kMaxSceneNumber) + 1,
                (cell % kMaxSceneNumber) + 1};
    }

    if (slot == kOscMeterSlotBase)
        return unindexed(OscCommandKind::MasterMeter);
    return {OscCommandKind::TrackMeter, slot - kOscMeterSlotBase, 0};
}

}  // namespace

OscCommand oscCommandForSlot(int slot) {
    jassert(slot >= 0 && slot < kOscSlotCount);

    if (slot >= kOscCoalescedSlotCount)
        return feedbackCommandForSlot(slot);

    if (slot < kOscUnindexedSlots)
        return unindexed(static_cast<OscCommandKind>(slot));

    if (slot < kOscTrackSlotBase)
        return OscCommand{OscCommandKind::FocusedMacro, slot - kOscUnindexedSlots + 1, 0};

    const int trackOffset = slot - kOscTrackSlotBase;
    const int track = (trackOffset / kOscPerTrackSlots) + 1;
    switch (const int withinTrack = trackOffset % kOscPerTrackSlots) {
        case 0:
            return OscCommand{OscCommandKind::TrackVolume, track, 0};
        case 1:
            return OscCommand{OscCommandKind::TrackPan, track, 0};
        case 2:
            return OscCommand{OscCommandKind::TrackMute, track, 0};
        case 3:
            return OscCommand{OscCommandKind::TrackSolo, track, 0};
        default:
            return OscCommand{OscCommandKind::TrackSend, track, withinTrack - 4 + 1};
    }
}

}  // namespace magda::osc
