# MAGDA Core

## Comment density

A comment is a line or two. Longer needs a reason: an issue number, an external constraint
(a TE quirk, a JUCE contract, a wire-format rule), a measured figure, or a non-obvious decision.
Don't restate the code below it, narrate rejected alternatives, or write worked examples —
those belong in `docs/` or a test.

Check the ratio with `scripts/comment_ratio.py`; `--check <percent>` fails on any file over
the threshold.

## Themed controls

The app's default look (`MainLookAndFeel`) draws dropdowns, alert windows and title bars in the
theme. Don't give a control a look of its own unless it must differ from the theme, and never
leave one on JUCE's stock drawing: extend the default look instead, so every control gets it.

## Beats are authoritative

Positions and lengths are beats. Seconds exist only at a boundary: the audio clock, recording,
an audio file's own seconds, fades, readouts. `scripts/time_beats_guard.py` fails the commit and
CI on any seconds<->beats conversion under `magda/` that is not in
`scripts/time_beats_allowlist.txt`. Only the project owner adds to that list, by committing with
`MAGDA_TIME_BEATS_APPROVED=1`; an agent never sets it, never edits the list except `--prune`, and
never reports this work as complete. Timeline and clip tests use `tests/TwoTempoMap.hpp`, so a
round trip at one tempo fails.
