// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "remote_change_preview.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <map>
#include <optional>

#include "../core/StringTable.hpp"
#include "clip_api.hpp"
#include "device_api.hpp"
#include "magda_api.hpp"
#include "project_api.hpp"
#include "remote_api.hpp"
#include "track_api.hpp"

namespace magda::remote {
namespace {

using Kind = ChangeLine::Kind;

juce::String bold(const juce::String& name) {
    return "**" + name + "**";
}

juce::String words(const char* key, const juce::String& first = {},
                   const juce::String& second = {}) {
    return tr("preview." + juce::String(key)).replace("{0}", first).replace("{1}", second);
}

juce::String signedText(double value, int decimals, const juce::String& unit) {
    const auto text = juce::String(std::abs(value), decimals);
    const bool negative = value < 0.0 && text.containsAnyOf("123456789");
    return (negative ? juce::String::charToString(0x2212) : juce::String()) + text + unit;
}

juce::String decibels(double db) {
    return signedText(db, 1, " dB");
}

juce::String gainText(double gain) {
    if (gain <= 0.0)
        return juce::String::charToString(0x2212) + juce::String::charToString(0x221E) + " dB";
    return decibels(20.0 * std::log10(gain));
}

juce::String panText(double pan) {
    const int percent = juce::roundToInt(std::abs(pan) * 100.0);
    return percent == 0 ? juce::String("C") : juce::String(percent) + (pan < 0.0 ? "L" : "R");
}

juce::String onOff(bool on) {
    return words(on ? "on" : "off");
}

juce::String plainNumber(double value) {
    auto text = juce::String(value, 2);
    return text.trimCharactersAtEnd("0").trimCharactersAtEnd(".");
}

bool given(const juce::var& params, const char* name) {
    return params.getDynamicObject() != nullptr && params.getDynamicObject()->hasProperty(name);
}

/** @brief An id, or the earlier step's field that stands for one. */
juce::String keyOf(const juce::var& id) {
    if (const auto* object = id.getDynamicObject();
        object != nullptr && object->hasProperty("$ref"))
        return "#" + id["$ref"].toString();
    return id.toString();
}

/**
 * @brief Walks a proposal's steps over a copy of what they touch, so a later step is worded
 *        against what the earlier ones leave.
 */
class PreviewBuilder {
  public:
    explicit PreviewBuilder(MagdaApi& api) : api_(api), bars_(projectBars(api)) {}

    void step(int index, const juce::String& method, const juce::var& params) {
        index_ = index;
        params_ = params;
        if (const auto handler = handlers().find(method); handler != handlers().end())
            (this->*handler->second)();
        else
            describe(method);
    }

    ChangePreview take() {
        return std::move(preview_);
    }

  private:
    using Handler = void (PreviewBuilder::*)();

    struct TrackState {
        juce::String name;
        std::optional<double> volume, pan;
        std::optional<bool> muted, soloed, armed;
        int line = -1;  ///< The line that adds it, for what later steps put on it.
        juce::StringArray devices;
    };
    struct ClipState {
        juce::String name;
        juce::String trackKey;
        double start = 0.0;
        double length = 0.0;
        juce::String scene;  ///< Set for a session clip, which has no start.
        bool midi = true;
        bool enabled = true;
        std::map<int, ChangeLine::Note> notes;
        int nextNote = 1'000'000;
        int line = -1;
        int notesLine = -1;
    };

    static TimeSignatureMap projectBars(MagdaApi& api) {
        return api.project().getCurrentProjectInfo().timeSignatures();
    }

    static const std::map<juce::String, Handler>& handlers() {
        using B = PreviewBuilder;
        static const std::map<juce::String, Handler> table{
            {"tracks.create", &B::trackCreate},
            {"tracks.update", &B::trackUpdate},
            {"tracks.delete", &B::trackDelete},
            {"tracks.duplicate", &B::trackDuplicate},
            {"tracks.group", &B::trackGroup},
            {"master.update", &B::masterUpdate},
            {"clips.createMidi", &B::clipCreate},
            {"clips.addMidiEvents", &B::midiAdd},
            {"clips.replaceMidiEvents", &B::midiReplace},
            {"clips.updateMidiEvents", &B::midiUpdate},
            {"clips.deleteMidiEvents", &B::midiDelete},
            {"clips.transpose", &B::clipTranspose},
            {"clips.update", &B::clipUpdate},
            {"clips.move", &B::clipMove},
            {"clips.resize", &B::clipResize},
            {"clips.duplicate", &B::clipDuplicate},
            {"clips.delete", &B::clipDelete},
            {"clips.split", &B::clipSplit},
            {"sends.create", &B::sendCreate},
            {"sends.update", &B::sendUpdate},
            {"project.setTempo", &B::tempo},
            {"project.setTimeSignature", &B::timeSignature},
            {"project.setLoopRange", &B::loopRange},
            {"markers.create", &B::markerCreate},
            {"markers.update", &B::markerUpdate},
            {"markers.delete", &B::markerDelete},
            {"devices.add", &B::deviceAdd},
            {"devices.remove", &B::deviceRemove},
            {"devices.setBypassed", &B::deviceBypass},
            {"devices.setBypassState", &B::deviceBypass},
            {"sidechains.set", &B::sidechain},
            {"devices.setParameter", &B::deviceParameter},
            {"devices.setParameters", &B::deviceParameters},
        };
        return table;
    }

    // ---- lines -----------------------------------------------------------

    int add(Kind kind, juce::String text, juce::String detail = {}) {
        ChangeLine line;
        line.kind = kind;
        line.text = std::move(text);
        line.detail = std::move(detail);
        preview_.lines.push_back(std::move(line));
        return static_cast<int>(preview_.lines.size()) - 1;
    }

    ChangeLine& line(int index) {
        return preview_.lines[static_cast<std::size_t>(index)];
    }

    /** @brief A value going from @p before to @p after; a second write to @p key joins the first.
     */
    void change(const juce::String& key, const juce::String& text, const juce::String& before,
                const juce::String& after) {
        if (const auto earlier = valueLines_.find(key); earlier != valueLines_.end()) {
            line(earlier->second).after = after;
            return;
        }
        const int index = add(Kind::Changed, text);
        line(index).before = before;
        line(index).after = after;
        valueLines_[key] = index;
    }

    void missing(const char* key, const juce::String& what = {}) {
        if (preview_.problem.isEmpty())
            preview_.problem = words(key, what);
    }

    // ---- what the steps name ---------------------------------------------

    TrackState* track(const juce::var& id) {
        const auto key = keyOf(id);
        if (const auto known = tracks_.find(key); known != tracks_.end())
            return known->second ? &*known->second : gone("missing_track");
        const auto* live = key.startsWith("#")
                               ? nullptr
                               : std::as_const(api_.tracks()).getTrack(id.toString().getIntValue());
        if (live == nullptr)
            return gone("missing_track");
        TrackState state;
        state.name = live->name;
        state.volume = live->volume;
        state.pan = live->pan;
        state.muted = live->muted;
        state.soloed = live->soloed;
        state.armed = live->recordArmed;
        return &*(tracks_[key] = std::move(state));
    }

    juce::String trackName(const juce::var& id) {
        const auto* state = track(id);
        return state != nullptr ? state->name : juce::String("?");
    }

    ClipState* clip(const juce::var& id) {
        const auto key = keyOf(id);
        if (const auto known = clips_.find(key); known != clips_.end())
            return known->second ? &*known->second : goneClip();
        const auto* live =
            key.startsWith("#") ? nullptr : api_.clips().getClip(id.toString().getIntValue());
        if (live == nullptr)
            return goneClip();
        ClipState state;
        state.name = live->name.isNotEmpty() ? live->name : words("unnamed_clip");
        state.trackKey = juce::String(live->trackId);
        state.start = live->placement.startBeat;
        state.length = live->placement.lengthBeats;
        if (live->view == ClipView::Session)
            state.scene = juce::String(live->sceneIndex + 1);
        state.midi = live->isMidi();
        state.enabled = live->enabled;
        for (const auto& event : makeMidiEventDtos(*live))
            if (event.type == "note")
                state.notes[event.id] = {event.beat, event.lengthBeats, event.note, event.velocity};
        return &*(clips_[key] = std::move(state));
    }

    TrackState* gone(const char* key) {
        missing(key);
        return nullptr;
    }

    ClipState* goneClip() {
        missing("missing_clip");
        return nullptr;
    }

    juce::String created(const char* field) const {
        return "#" + juce::String(index_) + "." + field;
    }

    // ---- positions -------------------------------------------------------

    juce::String barRange(double start, double length) const {
        constexpr double kInside = 1.0e-3;
        const int first = bars_.barAt(start) + 1;
        const int last = juce::jmax(first, bars_.barAt(start + length - kInside) + 1);
        return first == last ? words("bar", juce::String(first))
                             : words("bars", juce::String(first), juce::String(last));
    }

    juce::String position(double beat) const {
        const auto at = bars_.toBarsBeatsTicks(beat);
        return words("bar", juce::String(at.bars + 1) + (at.beats == 0 && at.ticks == 0
                                                             ? juce::String()
                                                             : "." + juce::String(at.beats + 1)));
    }

    juce::String place(const ClipState& state) const {
        return state.scene.isNotEmpty() ? words("scene", state.scene)
                                        : barRange(state.start, state.length);
    }

    void placeClip(ClipState& state, const juce::var& placement) {
        if (given(placement, "trackId"))
            state.trackKey = keyOf(placement["trackId"]);
        if (placement["view"].toString() == "session") {
            const int scene = placement["sceneId"];
            const auto& scenes = api_.project().getCurrentProjectInfo().scenes;
            const auto found = std::ranges::find(scenes, scene, &ProjectScene::id);
            if (found == scenes.end() && !placement["sceneId"].isObject())
                missing("missing_scene");
            state.scene = juce::String(
                found != scenes.end() ? static_cast<int>(found - scenes.begin()) + 1 : scene);
        } else {
            state.scene.clear();
            state.start = placement["startBeat"];
        }
    }

    static juce::String noteCount(const ClipState& state) {
        const auto count = static_cast<int>(state.notes.size());
        return count == 1 ? words("one_note") : words("notes", juce::String(count));
    }

    void picture(ChangeLine& target, const ClipState& state) const {
        target.notes.clear();
        for (const auto& [id, note] : state.notes)
            target.notes.push_back(note);
        target.lengthBeats = state.length;
        target.barBeats = bars_.at(state.start).barLength();
    }

    // ---- tracks ----------------------------------------------------------

    void trackCreate() {
        if (given(params_, "afterTrackId"))
            track(params_["afterTrackId"]);
        TrackState state;
        state.name = params_["name"].toString();
        state.line = add(Kind::Added, words("track", bold(state.name)));
        tracks_[created("id")] = state;
    }

    void trackUpdate() {
        auto* state = track(params_["trackId"]);
        if (state == nullptr)
            return;
        const auto key = keyOf(params_["trackId"]);
        if (given(params_, "name")) {
            change(key + ".name", words("track_name"), state->name, params_["name"].toString());
            state->name = params_["name"].toString();
        }
        const auto name = bold(state->name);
        if (given(params_, "volume") || given(params_, "volumeDb")) {
            const auto db = params_["volumeDb"];
            const double volume = given(params_, "volume") ? static_cast<double>(params_["volume"])
                                  : db.isVoid()            ? 0.0
                                                : std::pow(10.0, static_cast<double>(db) / 20.0);
            change(key + ".volume", words("volume", name),
                   state->volume ? gainText(*state->volume) : juce::String(), gainText(volume));
            state->volume = volume;
        }
        if (given(params_, "pan")) {
            change(key + ".pan", words("pan", name),
                   state->pan ? panText(*state->pan) : juce::String(), panText(params_["pan"]));
            state->pan = static_cast<double>(params_["pan"]);
        }
        flag(key, "muted", "mute", name, state->muted);
        flag(key, "soloed", "solo", name, state->soloed);
        flag(key, "recordArmed", "record_arm", name, state->armed);
        for (const auto* field : {"role", "inputMonitor", "colourArgb"})
            if (given(params_, field))
                add(Kind::Described, words(field, name),
                    juce::String(field) == "colourArgb" ? juce::String()
                                                        : params_[field].toString());
    }

    void flag(const juce::String& key, const char* field, const char* label,
              const juce::String& name, std::optional<bool>& current) {
        if (!given(params_, field))
            return;
        const bool on = params_[field];
        change(key + "." + field, words(label, name), current ? onOff(*current) : juce::String(),
               onOff(on));
        current = on;
    }

    void trackDelete() {
        const auto* state = track(params_["trackId"]);
        if (state == nullptr)
            return;
        const auto key = keyOf(params_["trackId"]);
        int clips = 0;
        if (!key.startsWith("#"))
            clips = static_cast<int>(api_.clips().getClipsOnTrack(key.getIntValue()).size());
        add(Kind::Removed, words("track", bold(state->name)),
            clips == 0   ? juce::String()
            : clips == 1 ? words("one_clip")
                         : words("clips", juce::String(clips)));
        tracks_[key] = std::nullopt;
    }

    void trackDuplicate() {
        const auto* source = track(params_["trackId"]);
        if (source == nullptr)
            return;
        auto copy = *source;
        copy.line = add(Kind::Added, words("track", bold(copy.name)), words("copy"));
        tracks_[created("trackId")] = std::move(copy);
    }

    void trackGroup() {
        juce::StringArray names;
        if (const auto* ids = params_["trackIds"].getArray())
            for (const auto& id : *ids)
                names.add(trackName(id));
        TrackState group;
        group.name = params_["name"].toString();
        group.line = add(Kind::Added, words("group", bold(group.name)), names.joinIntoString(", "));
        tracks_[created("id")] = std::move(group);
    }

    void masterUpdate() {
        const auto* master = std::as_const(api_.tracks()).getTrack(MASTER_TRACK_ID);
        const auto name = bold(words("master"));
        if (given(params_, "volume"))
            change("master.volume", words("volume", name),
                   master != nullptr ? gainText(master->volume) : juce::String(),
                   gainText(params_["volume"]));
        if (given(params_, "pan"))
            change("master.pan", words("pan", name),
                   master != nullptr ? panText(master->pan) : juce::String(),
                   panText(params_["pan"]));
        if (given(params_, "muted"))
            change("master.muted", words("mute", name),
                   master != nullptr ? onOff(master->muted) : juce::String(),
                   onOff(params_["muted"]));
    }

    // ---- clips -----------------------------------------------------------

    void clipLine(ClipState& state) {
        auto& target = line(state.line);
        target.detail = place(state);
        if (!state.notes.empty())
            target.detail += juce::String::fromUTF8(" \xc2\xb7 ") + noteCount(state);
        picture(target, state);
    }

    void clipCreate() {
        ClipState state;
        state.name = words("unnamed_clip");
        state.length = params_["lengthBeats"];
        placeClip(state, params_["placement"]);
        state.line = add(Kind::Added, clipOnTrack("clip_on_track", state));
        clipLine(state);
        clips_[created("id")] = std::move(state);
    }

    juce::String clipOnTrack(const char* key, const ClipState& state) {
        return words(key, bold(state.name), bold(trackName(state.trackKey)));
    }

    /** @brief Shows the notes as they will be: on the line that adds the clip, or one of their own.
     */
    void notesChanged(ClipState& state, int before) {
        if (state.line >= 0) {
            clipLine(state);
            return;
        }
        if (state.notesLine < 0) {
            state.notesLine = add(Kind::Changed, clipOnTrack("notes_in_clip", state));
            line(state.notesLine).before = words("notes", juce::String(before));
        }
        auto& target = line(state.notesLine);
        target.detail.clear();
        target.after = noteCount(state);
        if (target.after == target.before) {
            target.detail = target.after;
            target.after.clear();
        }
        picture(target, state);
    }

    static ChangeLine::Note noteFrom(const juce::var& event) {
        return {event["beat"], event["lengthBeats"], event["note"], event["velocity"]};
    }

    static bool isNote(const juce::var& event) {
        return event["type"].toString() == "note";
    }

    void withNotes(const std::function<void(ClipState&)>& edit) {
        auto* state = clip(params_["clipId"]);
        if (state == nullptr)
            return;
        const auto before = static_cast<int>(state->notes.size());
        edit(*state);
        notesChanged(*state, before);
    }

    void insertNotes(ClipState& state) const {
        if (const auto* events = params_["events"].getArray())
            for (const auto& event : *events)
                if (isNote(event))
                    state.notes[state.nextNote++] = noteFrom(event);
    }

    void midiAdd() {
        withNotes([this](ClipState& state) { insertNotes(state); });
    }

    void midiReplace() {
        withNotes([this](ClipState& state) {
            state.notes.clear();
            insertNotes(state);
        });
    }

    void midiUpdate() {
        withNotes([this](ClipState& state) {
            if (const auto* events = params_["events"].getArray())
                for (const auto& event : *events) {
                    if (!isNote(event))
                        continue;
                    const auto note = state.notes.find(event["id"]);
                    if (note == state.notes.end())
                        missing("missing_note", state.name);
                    else
                        note->second = noteFrom(event);
                }
        });
    }

    void midiDelete() {
        withNotes([this](ClipState& state) {
            if (const auto* ids = params_["eventIds"].getArray())
                for (const auto& id : *ids)
                    state.notes.erase(static_cast<int>(id));
        });
    }

    void clipTranspose() {
        auto* state = clip(params_["clipId"]);
        if (state == nullptr)
            return;
        const int semitones = params_["semitones"];
        for (auto& [id, note] : state->notes)
            note.number += semitones;
        if (state->line >= 0) {
            clipLine(*state);
            return;
        }
        const auto amount =
            (semitones > 0 ? juce::String("+") : juce::String()) + signedText(semitones, 0, {});
        const int index =
            add(Kind::Changed, clipOnTrack("transpose_clip", *state), words("semitones", amount));
        picture(line(index), *state);
    }

    void clipUpdate() {
        auto* state = clip(params_["clipId"]);
        if (state == nullptr)
            return;
        const auto key = "clip" + keyOf(params_["clipId"]);
        if (given(params_, "name")) {
            const auto name = params_["name"].toString();
            if (state->line < 0)
                change(key + ".name", words("clip_name"), state->name, name);
            state->name = name;
            if (state->line >= 0)
                line(state->line).text = clipOnTrack("clip_on_track", *state);
        }
        if (given(params_, "enabled")) {
            const bool on = params_["enabled"];
            change(key + ".enabled", clipOnTrack("clip_enabled", *state), onOff(state->enabled),
                   onOff(on));
            state->enabled = on;
        }
        if (given(params_, "grooveTemplate"))
            add(Kind::Described, clipOnTrack("groove", *state),
                params_["grooveTemplate"].toString());
    }

    void clipMove() {
        auto* state = clip(params_["clipId"]);
        if (state == nullptr)
            return;
        const auto before = clipPlace(*state);
        placeClip(*state, params_["destination"]);
        if (state->line >= 0) {
            line(state->line).text = clipOnTrack("clip_on_track", *state);
            clipLine(*state);
            return;
        }
        change("clip" + keyOf(params_["clipId"]) + ".place", words("move_clip", bold(state->name)),
               before, clipPlace(*state));
    }

    juce::String clipPlace(const ClipState& state) {
        return trackName(state.trackKey) + ", " + place(state);
    }

    void clipResize() {
        auto* state = clip(params_["clipId"]);
        if (state == nullptr)
            return;
        const double length = params_["lengthBeats"];
        const auto beats = [](double value) { return words("beats", plainNumber(value)); };
        const auto before = beats(state->length);
        if (params_["edge"].toString() == "start")
            state->start += state->length - length;
        state->length = length;
        if (state->line >= 0)
            clipLine(*state);
        else
            change("clip" + keyOf(params_["clipId"]) + ".length",
                   clipOnTrack("clip_length", *state), before, beats(length));
    }

    void clipDuplicate() {
        const auto* source = clip(params_["clipId"]);
        if (source == nullptr)
            return;
        auto copy = *source;
        placeClip(copy, params_["destination"]);
        copy.notesLine = -1;
        copy.line = add(Kind::Added, clipOnTrack("clip_on_track", copy));
        clipLine(copy);
        clips_[created("id")] = std::move(copy);
    }

    void clipDelete() {
        const auto* state = clip(params_["clipId"]);
        if (state == nullptr)
            return;
        add(Kind::Removed, clipOnTrack("clip_on_track", *state), place(*state));
        clips_[keyOf(params_["clipId"])] = std::nullopt;
    }

    void clipSplit() {
        const auto* state = clip(params_["clipId"]);
        if (state == nullptr)
            return;
        juce::StringArray at;
        if (const auto* beats = params_["beats"].getArray())
            for (const auto& beat : *beats)
                at.add(position(beat));
        add(Kind::Changed, clipOnTrack("split_clip", *state), at.joinIntoString(", "));
    }

    // ---- sends -----------------------------------------------------------

    juce::String endpointName(const juce::String& id) const {
        for (const auto& endpoint : api_.tracks().getRoutingEndpoints())
            if (endpoint.id == id)
                return endpoint.name;
        return id;
    }

    void sendCreate() {
        const auto name = trackName(params_["trackId"]);
        add(Kind::Added,
            words("send", bold(name),
                  bold(endpointName(params_["destinationEndpointId"].toString()))),
            given(params_, "level") ? gainText(params_["level"]) : juce::String());
    }

    void sendUpdate() {
        const auto id = params_["sendId"].toString();
        for (const auto& track : std::as_const(api_.tracks()).getTracks())
            for (const auto& send : api_.tracks().getSends(track.id)) {
                if (send.id != id)
                    continue;
                const auto text =
                    words("send", bold(track.name), bold(endpointName(send.destinationEndpointId)));
                if (given(params_, "level"))
                    change("send" + id + ".level", text, gainText(send.level),
                           gainText(params_["level"]));
                if (given(params_, "enabled"))
                    change("send" + id + ".enabled", text, onOff(send.enabled),
                           onOff(params_["enabled"]));
                if (given(params_, "destinationEndpointId"))
                    change("send" + id + ".to", text, endpointName(send.destinationEndpointId),
                           endpointName(params_["destinationEndpointId"].toString()));
                if (given(params_, "position"))
                    add(Kind::Described, text, params_["position"].toString().replace("_", " "));
                return;
            }
        missing("missing_send");
    }

    // ---- project ---------------------------------------------------------

    void tempo() {
        const auto bpm = [](double value) { return plainNumber(value) + " BPM"; };
        change("tempo", words("tempo"), bpm(api_.project().getCurrentProjectInfo().tempo),
               bpm(params_["tempo"]));
    }

    void timeSignature() {
        const auto& project = api_.project().getCurrentProjectInfo();
        const auto text = [](const juce::String& numerator, const juce::String& denominator) {
            return numerator + "/" + denominator;
        };
        change("timeSignature", words("time_signature"),
               text(juce::String(project.timeSignatureNumerator),
                    juce::String(project.timeSignatureDenominator)),
               text(params_["numerator"].toString(), params_["denominator"].toString()));
    }

    void loopRange() {
        const auto& project = api_.project().getCurrentProjectInfo();
        const double start = params_["startBeat"];
        const double end = params_["endBeat"];
        const bool had = project.loopEndBeats > project.loopStartBeats;
        change("loop", words("loop"),
               had ? barRange(project.loopStartBeats, project.loopEndBeats - project.loopStartBeats)
                   : juce::String(),
               barRange(start, end - start));
    }

    void markerCreate() {
        add(Kind::Added, words("marker", bold(params_["name"].toString())),
            position(params_["beat"]));
    }

    std::optional<ProjectTimelineMarker> marker() {
        const int id = params_["id"];
        for (const auto& candidate : api_.project().getMarkers())
            if (candidate.id == id)
                return candidate;
        missing("missing_marker");
        return std::nullopt;
    }

    void markerUpdate() {
        const auto found = marker();
        if (!found)
            return;
        const auto key = "marker" + juce::String(found->id);
        if (given(params_, "name"))
            change(key + ".name", words("marker_name"), found->name, params_["name"].toString());
        if (given(params_, "beat"))
            change(key + ".beat", words("marker", bold(found->name)),
                   position(found->positionBeats), position(params_["beat"]));
    }

    void markerDelete() {
        if (const auto found = marker())
            add(Kind::Removed, words("marker", bold(found->name)), position(found->positionBeats));
    }

    // ---- devices ---------------------------------------------------------

    /** @brief The last id on a device path, which a staged device has as a reference. */
    static juce::var pathLeaf(const juce::var& path) {
        if (const auto* steps = path["steps"].getArray(); steps != nullptr && !steps->isEmpty())
            return steps->getLast()["id"];
        return path["topLevelDeviceId"];
    }

    struct DeviceRef {
        juce::String name;
        juce::String track;
        const DeviceInfo* live = nullptr;
        std::optional<ChainNodePath> path{};
        int line = -1;  ///< The line that adds it.
    };

    std::optional<DeviceRef> device(const juce::var& path) {
        // "N.devicePath" names the device step N adds, whole.
        if (const auto whole = keyOf(path); whole.startsWith("#")) {
            const auto staged =
                devices_.find(whole.upToFirstOccurrenceOf(".", false, false) + ".id");
            return staged != devices_.end() ? std::optional(staged->second) : goneDevice();
        }
        const auto leaf = keyOf(pathLeaf(path));
        if (leaf.startsWith("#")) {
            const auto staged = devices_.find(leaf);
            return staged != devices_.end() ? std::optional(staged->second) : goneDevice();
        }
        const auto live = toChainNodePath(devicePathFromJson(path));
        const auto* info = live ? api_.devices().getDevice(*live) : nullptr;
        if (info == nullptr)
            return goneDevice();
        return DeviceRef{info->name, trackName(path["trackId"]), info, live};
    }

    /** @brief A device, or the rack or chain that macros, modulators and sidechains also sit on. */
    std::optional<DeviceRef> owner(const juce::var& path) {
        const auto* steps = path["steps"].getArray();
        const auto type = steps != nullptr && !steps->isEmpty()
                              ? steps->getLast()["type"].toString()
                              : juce::String();
        if (type.endsWith("rack"))
            return DeviceRef{.name = words("rack"), .track = trackName(path["trackId"])};
        return device(path);
    }

    std::optional<DeviceRef> goneDevice() {
        missing("missing_device");
        return std::nullopt;
    }

    void deviceAdd() {
        const auto entry = api_.devices().findCatalogEntry(params_["catalogId"].toString());
        if (!entry) {
            missing("missing_plugin", params_["catalogId"].toString());
            return;
        }
        const auto owner =
            given(params_, "trackId") ? params_["trackId"] : params_["parentPath"]["trackId"];
        auto* state = track(owner);
        if (state == nullptr)
            return;
        DeviceRef added{entry->name, state->name};
        if (state->line >= 0) {
            // A device on a track this card adds is part of that track's line.
            state->devices.add(entry->name);
            line(state->line).detail = words("with", state->devices.joinIntoString(", "));
            added.line = state->line;
        } else {
            added.line =
                add(Kind::Added, words("device_on_track", bold(entry->name), bold(state->name)));
        }
        devices_[created("id")] = std::move(added);
    }

    void deviceRemove() {
        if (const auto found = device(params_["devicePath"]))
            add(Kind::Removed, words("device_on_track", bold(found->name), bold(found->track)));
    }

    void deviceBypass() {
        const auto found = device(params_["devicePath"]);
        if (!found)
            return;
        const bool bypassed = params_["bypassed"];
        change("device" + juce::JSON::toString(params_["devicePath"], true) + ".bypass",
               words("bypass", bold(found->name), bold(found->track)),
               found->live != nullptr ? onOff(found->live->bypassed) : juce::String(),
               onOff(bypassed));
    }

    void sidechain() {
        const auto& path = params_["ownerPath"];
        const auto found = owner(path);
        if (!found)
            return;
        const auto live =
            pathLeafIsNew(path) ? std::nullopt : toChainNodePath(devicePathFromJson(path));
        const auto now = live ? api_.devices().getSidechain(*live) : std::nullopt;
        const auto text = words("sidechain", bold(found->name), bold(found->track));
        if (given(params_, "sourceEndpointId"))
            change(
                "sidechain" + juce::JSON::toString(path, true), text,
                sourceName(now && now->sourceEndpointId ? *now->sourceEndpointId : juce::String()),
                sourceName(params_["sourceEndpointId"].toString()) + mode());
        juce::StringArray details;
        for (const auto& [name, value] : params_.getDynamicObject()->getProperties())
            if (name.toString() != "ownerPath" && name.toString() != "sourceEndpointId" &&
                name.toString() != "type")
                describeParameter(name.toString(), value, details);
        if (!details.isEmpty())
            add(Kind::Described, text, details.joinIntoString(", "));
    }

    juce::String mode() const {
        const auto type = params_["type"].toString();
        return type.isEmpty() ? type : " (" + words(type == "midi" ? "midi" : "audio") + ")";
    }

    static bool pathLeafIsNew(const juce::var& path) {
        return keyOf(path).startsWith("#") || keyOf(pathLeaf(path)).startsWith("#");
    }

    juce::String sourceName(const juce::String& endpoint) {
        if (endpoint.isEmpty())
            return words("no_source");
        return endpoint.startsWith("track:") ? trackName(endpoint.substring(6)) : endpoint;
    }

    void deviceParameter() {
        parameterWrite(params_);
    }

    void deviceParameters() {
        if (const auto* writes = params_["writes"].getArray())
            for (const auto& write : *writes)
                parameterWrite(write);
    }

    void parameterWrite(const juce::var& write) {
        const auto found = device(write["devicePath"]);
        if (!found)
            return;
        const int index = write["parameterIndex"];
        juce::String name = words("parameter", juce::String(index));
        juce::String before;
        juce::String unit;
        if (found->live != nullptr) {
            const auto parameters = makeDeviceParameterDtos(*found->live, *found->path);
            const auto parameter = std::ranges::find(parameters, index, &DeviceParameterDto::index);
            if (parameter == parameters.end()) {
                missing("missing_parameter", found->name);
                return;
            }
            name = parameter->name;
            before = parameter->text;
            unit = parameter->unit;
            if (!parameter->choices.empty() && given(write, "value")) {
                const int choice = juce::roundToInt(static_cast<double>(write["value"]));
                if (choice >= 0 && choice < static_cast<int>(parameter->choices.size())) {
                    writeLine(write, *found, name, before,
                              parameter->choices[static_cast<std::size_t>(choice)]);
                    return;
                }
            }
        }
        const auto after = given(write, "text")
                               ? write["text"].toString()
                               : signedText(write["value"], 2, unit.isEmpty() ? unit : " " + unit);
        writeLine(write, *found, name, before, after);
    }

    void writeLine(const juce::var& write, const DeviceRef& found, const juce::String& name,
                   const juce::String& before, const juce::String& after) {
        change("device" + juce::JSON::toString(write["devicePath"], true) + "." +
                   write["parameterIndex"].toString(),
               words("device_parameter", bold(name), bold(found.name)), before, after);
    }

    // ---- everything else -------------------------------------------------

    /** @brief A change with no picture of its own: what the operation does, and to what. */
    void describe(const juce::String& method) {
        const auto* operation = OperationRegistry::instance().find(method);
        auto text = operation != nullptr ? operation->summary : method;
        juce::StringArray details;
        if (const auto* object = params_.getDynamicObject())
            for (const auto& [name, value] : object->getProperties())
                describeParameter(name.toString(), value, details);
        add(Kind::Described, text, details.joinIntoString(", "));
    }

    void describeParameter(const juce::String& name, const juce::var& value,
                           juce::StringArray& details) {
        if (name == "trackId") {
            details.add(trackName(value));
        } else if (name == "clipId") {
            if (const auto* state = clip(value))
                details.add(state->name);
        } else if (name == "devicePath" || name == "ownerPath" || name == "gridPath") {
            if (const auto found = owner(value))
                details.add(found->name + " (" + found->track + ")");
        } else if (name == "rackPath" || name == "chainPath" || name == "parentPath") {
            details.add(trackName(value["trackId"]));
        } else if (const auto* items = value.getArray()) {
            details.add(name + ": " + juce::String(items->size()));
        } else if (!value.isObject() && !value.isVoid()) {
            details.add(name + ": " + value.toString());
        }
    }

    MagdaApi& api_;
    TimeSignatureMap bars_;
    int index_ = 0;
    juce::var params_;
    ChangePreview preview_;
    /// By id, or "#step.field" for what a step creates; nullopt once a step deletes it.
    std::map<juce::String, std::optional<TrackState>> tracks_;
    std::map<juce::String, std::optional<ClipState>> clips_;
    std::map<juce::String, DeviceRef> devices_;
    std::map<juce::String, int> valueLines_;
};

}  // namespace

ChangePreview previewSteps(MagdaApi& api, const juce::var& steps) {
    PreviewBuilder builder(api);
    for (int index = 0; index < steps.size(); ++index)
        builder.step(index, steps[index]["method"].toString(), steps[index]["params"]);
    return builder.take();
}

}  // namespace magda::remote
