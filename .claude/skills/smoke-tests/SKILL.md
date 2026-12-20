---
name: smoke-tests
description: Build, add to, or change MAGDA's smoke projects in tests/smoke (#2781), the projects the install test opens, plays and checks on each OS. Use when adding a smoke project for a feature cluster, rebuilding the set after a format or device change, editing an expectation file, or wiring the smoke run.
---

# Smoke projects

`tests/smoke/<name>/<name>.mgd` plus `<name>.smoke.json` beside it, one feature cluster each.
The expectation format is documented in `tests/smoke/README.md`;
`tests/project/test_smoke_expectations.cpp` (tag `[smoke]`) validates every file. The run itself
is manual, per OS, against the installed build, never in CI.

## Running the set

```
python3 scripts/smoke.py                       # launches the installed MAGDA on the magda engine
python3 scripts/smoke.py --app <binary>        # a dev build
python3 scripts/smoke.py --attach sidechain    # the running MAGDA, left running
```

The client is `magda-smoke`; its first run asks the user once for edit, transport and session.
Results and audio land in `~/.magda-smoke/<machine>/<time>/`, compared with the last run of the
same engine. Capture and render never null (free-running oscillators), so they are compared on
energy envelopes: digital-silence runs, envelope drift, and the render's length against
`range.seconds`.

## Projects are built in code, never by hand

`scripts/build_smoke_projects.py` builds each project in a running MAGDA over its MCP endpoint and
saves it in place with `project.saveAs`. A project is a recipe function in `PROJECTS`; the
`.mgd` is its output and may be regenerated freely (unlike the legacy corpus).

```
make run-console                                   # in the background; wait for "Remote API listening"
python3 scripts/build_smoke_projects.py            # every project
python3 scripts/build_smoke_projects.py drum-grid  # just the named ones
python3 scripts/build_smoke_projects.py --discard sidechain   # after a failed run left a dirty project
```

MCP must be on with the edit scope granted to `claude-code` (both persist in MAGDA's config). The
script uses the repo's own client (`scripts/build_synthstack_session.py`), so it sees every
operation the running build has, even when this session's MCP tool list is stale.

The one exception is state only a plugin can set: `plugin-state` holds a Surge XT bass patch
chosen by hand in the plugin (Surge runs on all three platforms; Dexed has no Linux build). Its
`.mgd` is its own seed; the recipe opens it and rebuilds the clip, and the expectation's
`parameters` block checks the patch comes back.

`midi-thru` is seeded the same way: Stochas driving Surge XT on one track with no clip, its
pattern drawn by hand in Stochas (#1558). The track only sounds if the sequencer's MIDI
reaches the synth. Stochas varies each pass slightly, so it sets `"compare": false`.

## Adding a project

1. Add a recipe to `scripts/build_smoke_projects.py` and register it in `PROJECTS`.
2. Run it for that project only, then decode the saved `.mgd` (zlib JSON) and check the feature
   actually landed: the link, the slot, the sidechain source. A save that succeeded is not proof.
3. Write `<name>.smoke.json`: range in beats, tracks that must sound or stay silent, `requires`,
   `parameters` for restored plugin state,
   one `listen` line, and a `scenario` if nothing sounds until something is launched.
4. `make test-build`, then `./tests/magda_daw_tests "[smoke]"` from `cmake-build-debug`.

The core set uses only MAGDA's own devices and audio inside the project folder; anything naming a
plugin or hardware goes in `requires` and becomes the optional tier.

## API facts recipes rely on

- Look parameters up by name with `parameter_index`, never by a hard-coded index.
- The tempo lane is linear over 20..300 BPM: value = (bpm - 20) / 280.
- A new project already has scenes; read their ids from `session.get`. Session clips go in with
  `clips.createMidi` and a `session` placement naming `sceneId`.
- `pads.create` returns the pad's `midiNote`; write drum notes to that, not to GM numbers.
- Sidechain sources are routing endpoints such as `track:<id>`; `sidechains.set` takes the
  owning device's path.
- Devices inside a rack chain are added with `parentPath` = the chain's `nodePath` from
  `devices.list`.
- Audio goes in with `clips.loadSample`, then `clips.updateAudio` for playback, source BPM,
  stretch, reverse and fades. Copy the file into `<name>/<name>_Media/imported/` first (see
  `load_sample`): a source inside the project folder is saved relative, so the project moves.
  Test audio is generated, not sampled, and lives in `tests/smoke/assets/`.
- `tracks.freeze` is a job, and its render is too large to commit: the freeze project is saved
  unfrozen and freezes in its `setup`, then bypasses the frozen devices so only a real freeze
  sounds. Offline renders play a frozen track's live chain, hence `"compare": false` there.
- The smoke run opens a copy of each project under the run's history folder, never the repo's.
- `project.saveAs` is a job; poll `jobs.get` until it completes. Save As wraps the file in a folder
  named after it, and the job result reports the path actually written.

`external-instrument` sends to the run's own MIDI port, `MAGDA Smoke` (`requires.hardware:
["virtual-midi"]`), and its `midi` block checks what arrived: notes moved onto the insert's
channel, an automated CC knob's ramp, and a knob the scenario turns. The insert has no return, so
nothing sounds. `devices.setInsert` routes an insert and sets its knobs; `external_fx` and
`external_instrument` are its catalogue ids.

## Not buildable yet

An insert's audio round trip is left to the hands-on checklist: a loopback run is too fragile
for a smoke project.
