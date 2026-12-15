# MIDI clip model

How a MIDI clip plays, and what every edit may change. Each rule has an id; the random-clip
test (`tests/clips/test_midi_fold_invariants.cpp`) checks each one.

Audio clips are out of scope.

## The four parts

A MIDI clip is four independent parts. An edit changes only the parts its rule names.

| Part | What it is | Ruler |
|---|---|---|
| Notes | Each note's position and length in the clip's content | Content |
| Start | The content position the clip begins playing from | Content |
| Loop | On or off, and a region (loop start, loop length) | Content |
| Placement | Where the clip sits and how long it is | Timeline |

Example: a clip with 4 bars of notes at timeline bar 9, start at content bar 1. Moving the clip
to bar 17 changes its placement only. Dragging its left edge one bar right changes placement
and start: the clip begins at bar 10 with content bar 2, and every note stays on its timeline
bar.

- **N1** A note starts at content beat 0 or later and is at least the shortest note long.
  Nothing else limits it: not the clip's start, length or loop.
- **N2** Only note edits move notes, except flatten and join, which rewrite them (F1, J1).

## Playback

- **P1** Loop off: the clip plays its content from the start, for the clip's length.
- **P2** Loop on: the clip plays from the start. At the loop end it goes back to the loop
  start, and repeats the region until the clip ends.
- **P3** A start before the loop start plays once, into the loop. Clip start at content bar 1
  with a loop of bars 2 to 5 plays 1, 2, 3, 4, 2, 3, 4, ...
- **P4** While the loop is on, the start is never at or after the loop end:
  - An edit that would move the start there moves the loop region later, keeping its length,
    so the region begins at the start.
  - An edit that would move the loop end to or before the start moves the start to the new
    loop start.

## Loop on and off

- **L1** Loop on keeps the loop region as it was set. A clip with no loop region yet (never
  looped, never set) gets one that covers what the clip shows: from the start, for the clip's
  length.
- **L2** Loop off keeps the start. The clip stops repeating and plays straight on (P1).
- **L3** Loop off then on, or on then off, changes nothing.

## Clip edges

- **E1** Moving the left edge changes placement and start, so every note stays on its
  timeline position. The new start is the content heard at the new left edge (P1 to P3). A
  left edge moved earlier reads content before the old start: an earlier pass of the loop
  when the start is inside the loop, so trimming in and back out restores the clip; content
  before the start otherwise.
- **E2** Moving the right edge changes the clip's length only.
- **E3** Moving the clip changes its position only.

## Loop region

- **R1** Moving or resizing the loop region changes nothing else, except as P4 requires.

## Split, copy, paste

- **S1** Split at a point gives two clips that play exactly what the clip played. Both keep
  all the notes. The left clip keeps the start; the right clip starts at the content heard at
  the split point. Both keep the loop.
- **C1** Copy, paste and duplicate make an exact copy of all four parts.
- **C2** Copying a time range makes a clip that plays what the range played: all the notes,
  the loop, and a start at the content heard at the range start.

## Flatten and join

- **F1** Flatten writes what the clip plays as plain notes from content beat 0, start 0, loop
  off. Notes the clip did not play are dropped.
- **J1** Join takes two adjacent clips and flattens both (F1) into one: the right clip's notes
  go in at its offset from the left clip. Loop off.

## Beat 1

- **B1** Beat 1 is the content position the clip's bars count from: in the editor's clip view
  (ruler, grid lines, snapping) and in the inspector's loop fields. Set 1 Here moves it and
  changes nothing else, so the clip plays the same. Not yet set, the editor counts from where
  it shows the clip starting, and the inspector from content beat 0.
- **B2** Copies and split pieces keep beat 1 (C1, S1). Flatten moves it with the start (F1).

## What the user sees

- **V1** The arrangement draws exactly what plays (P1 to P3), and its loop lines are where
  playback goes back to the loop start.
- **V2** The piano roll and drum grid show every note at its content position, and mark the
  start, the loop region and the clip's end. Moving or resizing the clip never limits where
  notes can go.

## Session clips

- **Q1** A Session clip follows the same rules, with the loop on by default.

## Code

- One module, `magda/daw/core/MidiClipFold.hpp`, answers every question about where content
  plays: what plays at a timeline position, where the loop goes back, where a note sounds,
  and where an editor draws it. Nothing else does this arithmetic.
- The clip's start and loop are private. Code reads them through that module and changes them
  only through the edit functions, one per rule above.
- The random-clip test checks every rule, and checks that playback, the arrangement drawing
  and the piano roll agree on every note and every loop line.
