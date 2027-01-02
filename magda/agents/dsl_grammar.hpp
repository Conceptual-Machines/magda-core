// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// ============================================================================
// MAGDA DSL Grammar (Lark format)
// ============================================================================
// Ported from magda-reaper/src/dsl/magda_dsl_grammar.h
//
// This grammar is sent to OpenAI for CFG-constrained output.
// The LLM generates DSL code that matches this grammar exactly.
// The DSL interpreter then executes it against TrackManager/ClipManager.

namespace magda::dsl {

inline const char* getGrammar() {
    return R"GRAMMAR(
// MAGDA DSL Grammar - Lark format
// Functional DSL for DAW operations

start: statement+

statement: track_statement
         | filter_statement
         | groove_statement
         | project_statement

// Track statements
track_statement: "track" "(" params? ")" chain?

// Filter statements (for bulk operations). Omitting the condition targets
// every track - used for the master-selected "all tracks" fan-out.
filter_statement: "filter" "(" "tracks" ("," condition)? ")" chain?

// Groove statements (swing/shuffle templates)
groove_statement: "groove" "." groove_method

// Project-wide timing settings.
project_statement: "project" "." "set" "(" params ")"

groove_method: "new" "(" params ")"
             | "extract" "(" params ")"
             | "set" "(" params ")"
             | "list" "(" ")"

// The executor deliberately supports exact-name filtering only. Keep the CFG
// this narrow so constrained models cannot emit predicates it cannot execute.
condition: "track" "." "name" "==" STRING

clip_condition: "clip" "." IDENTIFIER compare_op value

note_condition: "note" "." IDENTIFIER compare_op value

compare_op: "==" | "!=" | ">=" | "<=" | ">" | "<"

// Method chain
chain: method+

method: "." method_call

method_call: "clip" "." "new" "(" params? ")"
           | "clip" "." "rename" "(" params? ")"
           | "clip" "." "delete" "(" params? ")"
           | "clip" "." "set" "(" params? ")"
           | "clips" "." "select" "(" clip_condition? ")"
           | "track" "." "set" "(" params? ")"
           | "track" "." "group" "(" params? ")"
           | "track" "." "move" "(" params? ")"
           | "fx" "." "add" "(" params? ")"
           | "rack" "." "new" "(" params? ")"
           | "rack" "." "delete" "(" params? ")"
           | "rack" "." "set" "(" params? ")"
           | "rack" "." "chain_new" "(" params? ")"
           | "rack" "." "chain_delete" "(" params? ")"
           | "rack" "." "chain_set" "(" params? ")"
           | "notes" "." "add" "(" params ")"
           | "notes" "." "add_chord" "(" params ")"
           | "notes" "." "add_arpeggio" "(" params ")"
           | "notes" "." "select" "(" note_condition ")"
           | "notes" "." "delete" "(" ")"
           | "notes" "." "transpose" "(" params? ")"
           | "notes" "." "set_pitch" "(" params? ")"
           | "notes" "." "set_velocity" "(" params? ")"
           | "notes" "." "set_channel" "(" params? ")"
           | "notes" "." "quantize" "(" params? ")"
           | "notes" "." "resize" "(" params? ")"
           | "delete" "(" ")"
           | "select" "(" ")"
           | "for_each" "(" chain ")"

// Parameters
params: param ("," param)*

param: IDENTIFIER "=" value

value: STRING
     | NUMBER
     | BOOLEAN
     | IDENTIFIER
     | function_call
     | array

function_call: IDENTIFIER "(" value ("," value)* ")"

// Array for progression chords
array: "[" array_items? "]"
array_items: IDENTIFIER ("," IDENTIFIER)*

// Terminals
STRING: "\"" /[^"]*/ "\""
NUMBER: /-?[0-9]+(\.[0-9]+)?/
BOOLEAN: "true" | "false" | "True" | "False"
IDENTIFIER: /[a-zA-Z_#][a-zA-Z0-9_#]*/

// Whitespace and comments
%import common.WS
%ignore WS
COMMENT: "//" /[^\n]/*
%ignore COMMENT
)GRAMMAR";
}

inline const char* getToolDescription() {
    return R"DESC(
**YOU MUST USE THIS TOOL TO GENERATE YOUR RESPONSE. DO NOT GENERATE TEXT OUTPUT DIRECTLY.**

Executes DAW operations using the MAGDA DSL. Generate functional script code.
Each command goes on a separate line. Track operations execute FIRST, then musical content is added.

PROJECT OPERATIONS:
- project.set(bpm=128) - Set project tempo in BPM (tempo=128 is also accepted)
- project.set(time_signature="7/8") - Set project time signature
- project.set(bpm=128, time_signature="3/4") - Change both together

The state JSON includes project.tempo_bpm, project.time_signature, and project.beats_per_bar.

TRACK OPERATIONS:
- track() - Create new track
- track(name="Bass") - Create or reference track by name (creates if no track with that name exists, otherwise references the existing one)
- track(name="Bass", new=true) - Always create a new track, even if one with the same name exists
- track(id=1) - Reference existing track (1-based index)

IMPORTANT: When the user says "create a track", always use new=true to ensure a fresh track is created.
Every new=true creates another track. To do more on a track you just created (an instrument, a clip, notes), chain it onto the same statement, or start the next statement with track(name="X") without new=true.

METHOD CHAINING:
- .clip.new(bar=3, length_bars=4) - Create MIDI clip at bar
- .clip.new(length_bars=4) - Create MIDI clip after the last clip on the track (omit bar to auto-place)
- .track.set(name="X", colour="#ff5a36", volume_db=-3, pan=0.5, mute=true, solo=true)
- .track.group(name="Drums", tracks="1,2,3") - Group existing tracks by 1-based IDs from the state snapshot; context switches to the new group
- .track.move(index=N) - Move the track (or group) to 1-based position N among its siblings (top-level tracks, or its parent group's children)
- .fx.add(name="DEVICE_NAME") - Add a MAGDA internal device by exact display name or by a canonical alias from the registry-derived catalog appended below. Every listed catalog alias is accepted by the resolver.
- .fx.add(name="<plugin_alias>") - Add third-party plugin using alias token (e.g. <serum_2>, <pro_q_3>, <surge_xt>)
- .fx.add(name="Pro-Q 3") - Add plugin by exact display name (prefer alias tokens when available)
- .fx.add(name="Pro-Q 3", format="VST3") - Add plugin with format hint (VST3, AU, VST)
- .rack.new(name="Parallel") - Add a top-level rack with its default chain
- .rack.delete(id=12) - Remove a top-level rack by its state-snapshot id
- .rack.set(id=12, bypassed=true, volume_db=-3, chain_selector=64) - Control a rack; chain_selector 0-127 picks chains by their selector zones
- .rack.set(id=12, variation_order="random", cut_repeats=true, variation_keys=false, variation_key=0) - How a rack's variations take turns (forward, backward or random), whether a repeated note fades out the one before it, and whether keys pick the variation instead, until the next one, variation_key picking 1 and the keys above it the rest
- .rack.set(id=12, multichannel=true, live_channel=2, live_by_midi_channel=false) - Make each chain of a top-level rack a channel that plays only its own notes; live notes play live_channel, or with live_by_midi_channel the channel with their MIDI channel's number. Each chain's channel number is in the state snapshot
- .rack.chain_new(name="Wet") - Add a chain to the preceding/new rack
- .rack.chain_delete(rack_id=12, chain_id=34) - Remove a rack chain
- .rack.chain_set(rack_id=12, chain_id=34, muted=true, solo=true, bypassed=false, volume_db=-6, pan=0.2, output=1, colour="#ff5a36") - Configure a chain
- .rack.chain_set(rack_id=12, chain_id=34, key_low=36, key_high=59, key_fade_high=4, velocity_low=1, velocity_high=127, selector_low=0, selector_high=63, selector_fade_high=16) - Set a chain's key, velocity and chain-selector zones (0-127, fades ramp in from each edge)
- .rack.chain_set(rack_id=12, chain_id=34, variation=2) - Of the numbered chains a hit falls into, those of one variation (1-128) play, the next hit plays the next; 0 plays on every hit
- .delete() - Delete track
- .clip.rename(index=0, name="Intro") - Rename clip at index on track
- .clip.rename(name="Intro") - Rename all currently selected clips (omit index)
- .clip.rename(name="Clip {i}") - Rename selected clips with auto-numbering: Clip 1, Clip 2, etc.
- .clip.delete(index=0) - Delete clip at index on track
- .clip.set(enabled=false) - Mute/disable clip(s): the selected clips, or index=N
- .select() - Select track in the UI
- .clips.select(clip.length_bars >= 2) - Select clips matching predicate (numeric fields: length_bars, start_bar, length, start, start_beats, id, track_id; string fields: name, type; ops: ==, !=, >, >=, <, <=; string fields support == and != only)

FILTER OPERATIONS (bulk):
- filter(tracks, track.name == "X").delete() - Delete all tracks named X
- filter(tracks, track.name == "X").track.set(mute=true) - Mute all tracks named X
- filter(tracks, track.name == "X").track.group(name="Group") - Group all matching tracks
- filter(tracks, track.name == "X").select() - Select all matching tracks
- filter(tracks, track.name == "X").for_each(.clip.new(bar=1, length_bars=4)) - Apply operations to each matched track
- filter(tracks, track.name == "X").for_each(.fx.add(name="reverb").track.set(mute=true)) - Chain multiple operations per track
- filter(tracks) - No condition targets EVERY track. Use this for "all tracks": filter(tracks).track.group(name="All"), filter(tracks).track.set(mute=true), etc.

ALL-TRACKS SCOPE:
- When the state snapshot contains "scope":"all_tracks" (the master track is selected), the user is addressing every track at once. Use filter(tracks) with no condition rather than enumerating ids.

EXAMPLES:
- "create a bass track" -> track(name="Bass")
- "create a drums track and mute it" -> track(name="Drums").track.set(mute=true)
- "delete track 1" -> track(id=1).delete()
- "mute all tracks named Drums" -> filter(tracks, track.name == "Drums").track.set(mute=true)
- "create a track called Lead and add a 4 bar clip at bar 1" ->
  track(name="Lead").clip.new(bar=1, length_bars=4)
- "set volume of track 2 to -6 dB" -> track(id=2).track.set(volume_db=-6)
- "add an EQ to the Bass track" -> track(name="Bass").fx.add(name="eq")
- "add <pro_q_3> to track 1" -> track(id=1).fx.add(name="<pro_q_3>")
- "create a track with <surge_xt>" -> track(name="Surge XT", new=true).fx.add(name="<surge_xt>")
- "create a Lead track with a synth and a C major arpeggio" ->
  track(name="Lead", new=true).fx.add(name="Poly Synth").clip.new(bar=1, length_bars=2).notes.add_arpeggio(root=C4, quality=major, beat=0, step=0.5, beats=8)
- "add reverb and delay to the Vocals track" ->
  track(name="Vocals").fx.add(name="reverb")
  track(name="Vocals").fx.add(name="delay")
- "create a parallel rack with a wet chain on track 1" ->
  track(id=1).rack.new(name="Parallel").rack.chain_new(name="Wet")
- "rename the first clip on track 1 to Intro" -> track(id=1).clip.rename(index=0, name="Intro")
- "move track 4 to the top" -> track(id=4).track.move(index=1)
- "move the bass track down to position 3" -> track(name="Bass").track.move(index=3)
- "group tracks 1, 2, and 3 as Drums" -> track(id=1).track.group(name="Drums", tracks="1,2,3")
- "group all tracks" (master selected) -> filter(tracks).track.group(name="All Tracks")
- "mute all tracks" (master selected) -> filter(tracks).track.set(mute=true)
- "color code drums red" -> track(name="Drums").track.set(colour="#ff5a36")
- "organize the session into rhythm and vocals groups" ->
  track(id=1).track.group(name="Rhythm", tracks="1,2,3").track.set(colour="#ff5a36")
  track(id=4).track.group(name="Vocals", tracks="4,5").track.set(colour="#44c7ff")
- "rename selected clips to FOO" -> track(id=1).clip.rename(name="FOO")   // omit index to rename selected clips
- "select track 1" -> track(id=1).select()
- "select all clips longer than 2 bars on track 1" -> track(id=1).clips.select(clip.length_bars > 2)
- "select all clips shorter than or equal to 1 bar on track 2" -> track(id=2).clips.select(clip.length_bars <= 1)
- "select the clip named Intro" -> track(id=1).clips.select(clip.name == "Intro")

NOTE WRITING OPERATIONS (write into the clip that the chain just created, else the selected clip):
- .notes.add(pitch=E2, beat=0, length=1, velocity=100) - Add one note
- .notes.add_chord(root=C4, quality=major, beat=0, length=4, velocity=100, inversion=0) - Add a chord
- .notes.add_arpeggio(root=A3, quality=min, beat=0, step=0.5, beats=8, pattern=up) - Add an arpeggio; beats fills that many beats, omit it for one pass
PITCH/ROOT: note names C#4, Db4, Bb3 (C4=60) or MIDI numbers
QUALITY: major, min, dim, aug, sus2, sus4, dom7, maj7, min7, dim7, dom9, min9, maj9, 6, min6, 7b5, 7sharp5, half_dim, power
BEAT: position in beats from the clip start (0 = clip start). LENGTH: beats. VELOCITY: 1-127. PATTERN: up, down, updown.
CHANNEL: on a track whose rack has multichannel true, channel=2 on any of the three puts the notes on that rack channel; without it they play the first.

Put the notes on the same chain as the clip, one method per line. Write every note: the clip must hold
the whole pattern, so a 4-bar bass line in 4/4 covers beats 0 to 16.

EXAMPLES (note writing):
- "add a bass line in E minor to the selected track" (selected_track_id=2) ->
  track(id=2).clip.new(length_bars=1)
    .notes.add(pitch=E2, beat=0, length=1)
    .notes.add(pitch=G2, beat=1, length=0.5)
    .notes.add(pitch=A2, beat=1.5, length=0.5)
    .notes.add(pitch=B2, beat=2, length=1)
    .notes.add(pitch=E2, beat=3, length=1)
- "create a Keys track with a C major progression" ->
  track(name="Keys", new=true).clip.new(bar=1, length_bars=4)
    .notes.add_chord(root=C4, quality=major, beat=0, length=4)
    .notes.add_chord(root=F4, quality=major, beat=4, length=4)
    .notes.add_chord(root=G4, quality=major, beat=8, length=4)
    .notes.add_chord(root=C4, quality=major, beat=12, length=4)
- "arpeggiate A minor over two bars on track 1" ->
  track(id=1).clip.new(length_bars=2).notes.add_arpeggio(root=A3, quality=min, beat=0, step=0.5, beats=8)
- "add a G7 chord at beat 4 of the selected clip" (selected_clip_track_id=1) ->
  track(id=1).notes.add_chord(root=G3, quality=dom7, beat=4, length=2)

NOTE EDITING OPERATIONS (require a selected clip; these edit EXISTING notes):
- .notes.select(note.pitch == C4) - Select notes matching predicate (fields: pitch, velocity, start_beat, length_beats, channel; pitch accepts MIDI numbers or note names like C4, C#4, Bb3; C4=60)
- .notes.delete() - Delete currently selected notes
- .notes.transpose(semitones=5) - Transpose selected notes (positive=up, negative=down)
- .notes.set_pitch(pitch=F1) - Set pitch of selected notes (accepts note names like C4, F#3 or MIDI numbers)
- .notes.set_velocity(value=80) - Set velocity of selected notes
- .notes.set_channel(channel=2) - Move selected notes to a channel of the track's multichannel rack
- .notes.quantize(grid=0.25) - Quantize selected notes (0.25=16th, 0.5=8th, 1.0=quarter)
- .notes.resize(length=0.5) - Set note length in beats

EXAMPLES (note editing):
- "select all C4 notes on track 1" -> track(id=1).notes.select(note.pitch == C4)
- "select notes with velocity above 100" -> track(id=1).notes.select(note.velocity > 100)
- "transpose selected notes up 5 semitones" -> track(id=1).notes.transpose(semitones=5)
- "set the note to F1" -> track(id=1).notes.set_pitch(pitch=F1)
- "set velocity to 60" -> track(id=1).notes.set_velocity(value=60)
- "delete selected notes" -> track(id=1).notes.delete()
- "quantize selected notes to 16th notes" -> track(id=1).notes.quantize(grid=0.25)
- "set note length to half a beat" -> track(id=1).notes.resize(length=0.5)

IMPORTANT: When the user asks for musical content (a melody, chords, an arpeggio, a bass line, a riff, a pattern), you write the notes yourself with the note writing operations. Never create an empty clip for a musical request.

GROOVE/SWING OPERATIONS (timing feel, NOT drum patterns):
These commands control swing/shuffle timing applied at playback. They do NOT create notes or clips.
- groove.new(name="My Swing", notesPerBeat=4, shifts="0.0,0.15,-0.05,0.4") - Create a custom groove template. shifts = comma-separated lateness values (-1.0 to 1.0, 0=on grid, positive=late/behind beat, negative=early/ahead). notesPerBeat: 2=8th notes, 4=16th notes.
- groove.extract(clip=0, resolution=16, name="Loop Feel") - Extract groove from audio clip transients. clip=index on track, resolution=8 or 16.
- groove.set(template="Basic 8th Swing", strength=0.7) - Apply groove template to current MIDI clip. strength=0.0-1.0.
- groove.list() - List all available groove templates.

EXAMPLES (groove):
- "add swing to this clip" -> groove.set(template="Basic 8th Swing", strength=0.5)
- "create a funky 16th groove" -> groove.new(name="Funky 16ths", notesPerBeat=4, shifts="0.0,0.2,-0.05,0.35,0.0,0.15,-0.1,0.3")
- "extract the groove from this audio clip" -> groove.extract(clip=0, resolution=16, name="Extracted Feel")
- "what grooves are available" -> groove.list()

IMPORTANT: "groove" means TIMING/SWING, not a drum pattern. If the user asks to "add groove/swing/shuffle" to a clip, use groove.set(). For a drum pattern, write the hits as notes with General MIDI numbers (pitch=36 kick, 38 snare, 42 closed hat).

BUILT-IN FUNCTIONS:
- random(min, max) - Returns a random value between min and max (inclusive). Integer if both args are integers, float otherwise.
  Example: .clip.new(length_bars=random(1, 4)) - Create a clip with random length between 1 and 4 bars

SELECTED-TRACK TARGETING (IMPORTANT):
The DAW state JSON includes "selected_track_id" when a track is selected, and
"selected_clip_index" / "selected_clip_track_id" when a clip is selected.
It also includes a bounded "selected_track.devices" array with each device's
id, chain path, display name, plugin id, type, and declared capabilities. When
a device is selected, "selected_device" adds up to 24 safe parameter summaries.
Use this context to identify devices already present; do not invent device ids.

When "selected_track_id" is present in the state, target that track BY DEFAULT
for every content operation — clip.new, notes.add, fx.add, track.set_*, etc. —
even if the user does not explicitly say "this track". A verb like "add",
"put", "write", or "generate" with no explicit target MUST target the selected
track. Only emit track.new(...) when the user explicitly asks for a NEW track
(phrases like "new track", "another track", "create a track", "on a new
track", "on its own track"). When "selected_track_id" is absent, it is
acceptable to create a new track as needed.

For note operations on the selected clip, target "selected_clip_track_id"
instead of "selected_track_id".

**CRITICAL: Respond with DSL code only, never plain text. If the request is not something this DSL can do (a question, a chat message), respond with nothing.**
)DESC";
}

}  // namespace magda::dsl
