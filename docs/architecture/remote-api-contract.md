# MAGDA Remote API contract

The remote API is a transport-neutral contract above `MagdaApi`. WebSocket,
MCP, and future adapters consume `magda::remote::OperationRegistry`; they do
not define their own operation names or schemas and do not serialize MAGDA
core model objects.

The decision against a generic `batch.execute` surface is recorded in
[remote-api-batch-decision.md](remote-api-batch-decision.md).

Version 1.0 uses stable, domain-qualified operation names such as
`tracks.list`, `transport.seek`, and `session.launchClip`. Inputs are closed
JSON objects: unknown fields are rejected. Numeric values must be finite and
must satisfy the range in the operation's JSON Schema. Responses use one of:

```json
{ "ok": true, "apiVersion": "1.0", "result": {} }
```

```json
{
  "ok": false,
  "apiVersion": "1.0",
  "error": {
    "code": "validation_failed",
    "message": "Operation input validation failed",
    "issues": [
      { "path": "$.trackId", "code": "minimum", "message": "..." }
    ]
  }
}
```

`system.describe` exposes the version, operation catalogue, access mode,
required scope, and shared input/output schemas. A transport may add its own
correlation or framing metadata outside these envelopes, but it must not change
the contract payload.

Every operation declares one of five scopes — `read`, `edit`, `transport`,
`session`, `hardware-midi` — and a client that has not been granted it is
refused with `permission_denied` before its input is even validated. The default
for a client MAGDA has not seen is `read` alone. What that model does and does
not protect against is
[remote-api-permissions.md](remote-api-permissions.md); adding an operation
means adding it to the scope table there, and the registry refuses to start with
a write that has not been.

Two transports carry this today. WebSocket wraps it in JSON-RPC over a socket;
MCP projects operations into tools and read operations into `magda://` resources
— see [remote-api-mcp.md](remote-api-mcp.md). Both consume this registry, and
neither declares an operation or a schema of its own.

They are independent listeners: separate ports, separate bearer tokens, and a
separate switch each, so either can run without the other and either can be
restarted or re-credentialled while the other keeps serving. What they share is
everything above the socket — one `OperationRegistry`, one dispatcher, one
subscription hub, one client registry. Two dispatchers would be two revision
counters and two undo groupings over one project; two registries would be two
answers to "may this client edit".

(OSC is not one of these transports. It does not consume this registry, carries
no token, and has no place in the scope model — it is a control-surface protocol
that happens to arrive over a socket.)

Both also want to know who is calling, so the user can grant them different
things. A WebSocket client names itself in the upgrade's query string
(`ws://127.0.0.1:51734/rpc?client=my-tool`); an MCP client uses
`clientInfo.name`. Sending nothing is allowed and means anonymous, which is
read-only.

### Engine diagnostics

`engine.health` and `meters.read` are read-scoped, revision-neutral snapshots.
They require no subscription and never expose logs, device paths, or plugin
state. `observedAtMs` is a Unix millisecond timestamp for the read.

`engine.health` reports the running engine, whether a project is bound, whether
an audio interface is open, callback load, and xruns since the current project
was loaded. `callbackLoad` is JUCE's approximate 0–1 share of the callback
deadline. `renderAheadMisses` and `renderAheadDiscards` count, for the live
plan since it was published, callback blocks render-ahead could not hand over and
times the callback dropped what was rendered ahead to render a block itself; both
are `null` without render-ahead. `pluginBlocksSkipped` counts, since the project was loaded,
blocks a hosted plugin did not render because MAGDA held it: a preset load, a state restore, a bus
change, or edits run into it before a save. The callback still finished on time, so these are not
xruns. `sinceMs` marks
the project boundary. The bounded `problems` list
records observed xrun increments, counter resets, and unavailable audio devices;
`discardedProblemCount` reports older entries removed after 32.

An `audio_xrun` problem's `atMs` is when the audio thread saw the device's xrun count rise:
the callback after the one it blames. With it come up to 8 `callbacks` before it, oldest first,
each with its epoch-ms entry time, render time against its length, time since the previous
callback, time spent waiting on the render-ahead thread, and its blocks: rendered whole at the
callback or missed. `sinceStart`, `sinceJump` and `sincePublish` count callbacks back from the
newest to the last transport start, locate and plan publish, or are `null`. `likelyCause` is
`overran` when one of those callbacks ran past its length, `writerWait` when waiting on the
render-ahead thread is what took it past, and `outsideRender` when all finished in time: a
hint, since the device does not say which callback it blames. A rise the audio thread never saw,
such as one counted while no callback ran, is reported one read later, stamped with the read
that first saw it and without `callbacks`. A separate
dropout count is currently unavailable from either audio I/O backend and is
reported as `null`. `problemCoverage` says `audioIoObservations` because other
engine problems have no shared event source yet. Other unavailable metrics are
also `null`, never zero.

`meters.read` reports the latest published left and right peaks for up to 128
addressable tracks, plus the master. Entries with no published sample set
`available` to false and their levels to `null`; `truncatedTrackCount` reports
additional tracks omitted from the bounded payload. Remote subscriptions and
one-shot reads share the same latest-value snapshot, so neither consumes data
needed by the other. A sample older than one second is unavailable rather than
presented as a current level.

Each entry also carries `momentaryLufs`, `shortTermLufs` and `correlation` from
the track's measurement tap while the transport plays. They are `null` while the
transport is stopped, and for a track no tap measures. A client's first
`analysis.measurePass` measures every track and the master until it disconnects.
`meters.read` itself measures every track and the master, without the spectrum
capture, until a minute passes with no read; the first read after that gap gives
`null` loudness (#3627).

### Asynchronous jobs

Long-running project, render, capture, and plugin-heavy work shares one job
contract. A producing operation accepts work with an opaque `job_…` id and a
captured project revision, then moves it through `accepted`, `running`, and
exactly one of `completed`, `cancelled`, `failed`, or `unsupported`. Progress is
monotonic from 0 to 1. `stage` says what the job is doing now in a few words, for
display, and is empty until the producer reports one. A cancellation is terminal immediately: a worker that
finishes late cannot overwrite it with success or publish a complete artifact.

`jobs.list` and `jobs.get` are read-scoped. `jobs.cancel` is revision-neutral
control, not an undoable project edit; ownership is checked first and the caller
must still hold the scope captured by the producing operation. Job ids are
connection-owned, so another connection receives `not_found` rather than being
allowed to inspect or cancel the work. Active work is cancelled and all of its
records are forgotten when that owner disconnects. Completed records are kept
for at most ten minutes and the newest 128 terminal jobs.

Project-bound jobs default to `stable_until_completion`: the completion revision
must equal the acceptance revision before a project transition or final artifact
is published. A producer that prepares a complete immutable snapshot may
explicitly declare `check_at_start_only`. Project replacement cancels all
project-bound work. Job results are operation-defined safe objects capped at 64
KB; errors must be transport-safe and artifacts carry only opaque `artifact_…`
ids, kind, and media type—never a filesystem path or native engine object.

The `jobs` subscription topic is owner-specific and revision-neutral. Its
snapshot is `jobs.list`; updates send the owner's complete bounded list so a
shared subscription baseline can never leak another connection's work. MCP also
projects the same list as `magda://jobs`.

### Undo history

Every undo step records who made it: the user, or the remote client whose write
created it, named by its client name (its connection id when it has none). The
app's Undo menu shows a client's step as `<client>: <summary>`. Each step also
carries the revision at which it last committed, was undone, or was redone.

`history.list` returns `steps` (the undo stack, oldest first) and `undone` (the
redo stack, the next redo first), each limited to the steps that moved after
`sinceRevision` when it is given, plus `nextUndo` and `nextRedo` whatever their
revision. Each step has `name`, `author` (`null` for the user), `mine`, and
`revision`. An agent passes the revision of its last reply to see what the user
changed or undid since its turn.

`history.undo` and `history.redo` are edit-scoped and move the top step. They
fail with `conflict` when that step is not the caller's own, so an agent cannot
take back the user's edit by accident; `anyAuthor: true` overrides this. With
nothing to move they fail with `not_found`. Neither opens an undo step of its
own. Ownership compares client names, so two connections that report the same
name share their steps.

### Edit stream

`history.edits` lists each step made, undone or redone after `sinceRevision` as
operations another open copy of the same project can apply (#3511). A step has
`revision`, `kind` (`do`, `undo` or `redo`), `name`, `author`, `mine`,
`operations` and `inverse` (each a list of `{method, params}`, the shape
`batch.apply` takes), `amends`, `moves` and `open`. The operations hold absolute
values, so a copy in the same state reaches the same result. An undo lists the
step's inverse as its operations; `moves` is the revision the step had before.

A step also has `tracks`, the ids of the tracks it changes, and `projectWide`
(#3561). A clip, device, rack, chain, lane or automation point counts for the
track that holds it, and a clip move lists both tracks. A deleted track or
object still counts, because the ids are read when the step is made. Tempo,
time signature, the loop range, markers, scenes, the master, sends, routing,
sidechains and the track tree have no track, so they make the step
`projectWide: true`. An operation that names no track makes it project-wide
too. An undo or redo lists the same tracks as the step it moves.

A step whose commands do not all have an operation form has `reproducible:
false` and empty lists. Today the forms cover track creation and deletion,
the `tracks.update` fields, clip edits, MIDI event edits, device-chain and
mixer-routing edits, timeline clip edits, automation, markers, tempo and time
signature, the track tree, track switches, mixer strips and the master channel,
chords, warp markers, step patterns, impulse responses, Drum Grid pads, gain
staging, session scenes and clip launch settings, renders, bounces and
recordings, `devices.setParameter` and `project.setLoopRange`.

A clip edit comes as `clips.applyStates` (#3522). It takes `states`, clips as a
project file writes them, and `remove`, clip ids. Each state replaces its clip
or creates it with its id, and each removed clip is deleted. The states include
every clip the edit changed: the clip, the new clip a split makes, neighbours a
move trims or deletes, and the clip's link-group siblings. The call fails with
`validation_failed` and changes nothing when a state names a missing track, a
track that does not take the clip, an unpooled source, or a taken session
slot, or when one id is both set and removed.

Timeline clip edits come as `clips.applyStates` too (#3541): paste, join, split
at a beat, insert time, delete a time selection or range, make unique, the two
flattens and the take and comp edits. The states cover every clip on the tracks
the edit spans, every clip when it spans them all. Redo of these edits restores
the published states, so the clips a split or paste makes keep their ids.

Chord annotations, warp markers and session clip launch settings come as
`clips.applyStates` (#3542). A chord progression written to the chord track
comes as `tracks.restore` for a chord track it made, then `clips.applyStates`.
A step pattern or an impulse response comes as `devices.setAuthoredState`,
with `devicePath` and `state`, the device's whole state document. A Drum Grid
pad edit comes as `devices.setPads`, with `devicePath`, `pads` as a project
file writes a rack, or null, and `channels`, the volume, pan, mute and solo of
each pad channel by `trackId`. A pad fader comes as `pads.setFader`, with
`padIndex`, `target` (`volume` in dB or `pan`) and `value`. Gain staging comes
as one `devices.setOutputGain` per device it moved, with `gainDb`. A scene edit
comes as `session.setScenes`, with `scenes` (`id`, `name`, `colour`) and
`nextSceneId`, then `clips.applyStates` for the session clips it changed.

A render, bounce or recording comes as `sources.restore`, then the clip states,
or `tracks.restore` for a track a bounce made (#3543). `sources.restore` takes
`sources`: each file's `id`, absolute `filePath`, `durationSeconds`,
`sampleRate`, `detectedBpm`, `detectedKeyRoot` and `detectedKeyScale`. It pools
each file under its id, so the clips find it. The file is named by its path and
not sent: a copy that cannot reach the path gets the clip with its media
missing, as a project opened without its media folder does. An entry already
pooled the same way changes nothing; an id or a file pooled otherwise fails
with `conflict`. Undoing one of these edits keeps the file it made, and redo
restores the published states without rendering again.

A MIDI event edit comes as `clips.setMidiEvents` (#3523), one call per clip it
changed. It takes `clipId` and `events`: `notes`, `cc`, `pitchBend`,
`channelPressure`, `polyAftertouch` and `programChanges` as a project file
writes a take, each event with its `id`, and `nextEventId`. The events keep
their ids, so a later step that names an event by id finds it on the copy. An id
that is missing, repeated or not below `nextEventId` fails with
`validation_failed`. Undo keeps ids allocated: an inverse restores the events
but not a lower `nextEventId`.

Deletes undo through restore operations (#3524). `tracks.restore` is the
inverse of `tracks.delete`. It takes `trackId`, the track the delete named;
`tracks`, each deleted track as a project file writes it with `trackIndex`,
`siblingIndex` and its `clips`; and `routing`, the sends, inputs and sidechains
on surviving tracks that the delete cleared. A group comes back with its
children. `devices.restore` is the inverse of `devices.remove`. It takes the
device's `devicePath`, its `index` in its chain and the `device` as a project
file writes it, plugin state included. Both keep ids, and a taken id fails with
`conflict`. A track created from a preset is published as a `tracks.restore` of
the track it made.

Device-chain and mixer-routing edits keep ids and carry whole states (#3525).
`racks.restore` and `chains.restore` put back a rack or chain with its ids at
`index`, as a project file writes it; `chains.restore` also takes the rack's
`crossovers` when a band split changed them. Adding a device, rack or chain is
published as its restore, and the inverse is its remove. `chains.placeElement`
moves `elementPath` to `index` of any `chainPath`. `racks.wrap` moves
`elementPaths` into a new rack with the given `rackId` and `chainId`.
`devices.replaceWith` swaps the device at `devicePath` for `device`, which
must have the id `replacementPath` names, at `index`, with `referenceRemaps`
for the macros, mods and automation that pointed at the old device.
`devices.applyState` and `tracks.applyChainState` apply a preset as the state
it produced. `devices.setBypassState` and `racks.setState` set the bypass with
the delta solo it clears. `sends.setAll` sets a track's whole send list and
`routing.setStates` the inputs and outputs of each track it names. The others
set one value: `devices.setInsertState`, `sidechains.setConfig`,
`mods.setName`, `mods.setCurve` and `macros.setName`. Mod and macro values and
links set through the API are not undoable, so they make no step. Undo keeps a destination's aux
bus once a send has made it one.

An automation edit comes as `automation.applyStates` (#3526). It takes `lanes`,
each with `lane` and `clips` as a project file writes them and `index`, the
lane's place, and `remove`, lane ids. Each state replaces its lane or creates
it with its id, its points and its clips with their ids, and each removed lane
is deleted with its clips. Undo and redo of an automation edit restore the
same states, so the ids match the published ones. The call fails with
`validation_failed` when a lane is listed twice, a clip names another lane, or
a lane's `clipIds` differ from its `clips`; with `conflict` when another lane
automates the target or holds a clip id; and with `not_found` when a removed
lane is missing. A bake also publishes `mods.setLinksEnabled`, which takes
`links`, each with `ownerPath`, `modIndex` and `target`, and `enabled`.

A marker edit comes as `markers.setAll`, the whole marker list with each
marker's `id`, `name`, `beat` and `colourArgb`. A repeated id fails with
`validation_failed` and two markers at one beat with `conflict`.
`project.setTempo` and `project.setTimeSignature` are undo steps and publish
themselves. So does `project.setTimeSignatureChanges` (#3858), which takes
`changes`, every time signature change after bar 1 with its `bar`, `numerator`
and `denominator`, and replaces them all. `project.get` lists them as
`timeSignatureChanges`. Bars are numbered from 1, and a bar listed twice fails
with `validation_failed`. Creating an automation lane through
`automation.createLane` is an undo step too.

A track-tree edit comes as `tracks.setLayout` (#3540). It takes `tracks`, every
track in project order with its `parentId`, its `childIds` in order and its
`audioOutput`. A move, a group change or a reorder in a group sets the whole
layout. Grouping also restores the new group track with `tracks.restore` first,
and ungrouping deletes the group with `tracks.delete` after. Undo and redo
restore the same layout and tracks, so a group keeps its id. The call fails
with `validation_failed` when the layout misses or repeats a track, a parent is
not a group, a parent's `childIds` and its children's `parentId` disagree, or a
track is its own ancestor. Duplicating a track, creating a track with a device
and adding the chord track publish the `tracks.restore` of what they made.
`tracks.duplicate` duplicates `trackId` next to it and returns the new
`trackId`; `content: false` leaves out its clips and `devices: false` its
devices.

`tracks.setEnabled` switches a track on or off by `trackId` and `enabled`;
switching on a track that holds a device this build cannot load fails with
`conflict`. `tracks.setMixerStrip` sets a track's `channelWidth` or
`faderTopInset`, and `master.update` the master's `volume`, `pan` or `muted`.

A drag publishes once. A step that can take merges stays `open` until a
different step, an undo or redo, or a quarter second without a merge. The open
step comes back in `open`, not in `steps`. A merge into a step already
published comes as a new step whose `amends` names the one it replaces.

`history.applyStep` runs `operations` as one undo step named `name`, made by
the caller, and changes nothing if one fails: the error starts with
`operation N (method)`. `tracks.create` takes `trackId`, which must be free, so
a replayed track keeps its id; a taken id fails with `conflict`.
`afterTrackId` places the new track after another. The application keeps up to
1024 published steps.

### Held controls

A write to a control the user is holding fails with `conflict` and
`details.reason` of `userHolding`, so the agent can try again later (#3489).
That covers track volume and pan in `tracks.update`, a send's level in
`sends.update`, `devices.setParameter` and `devices.setParameters`,
`macros.setValue` and `project.setTempo`. Holding means a fader, knob or value
label is mid-drag. A refused patch applies none of its fields. Inside a batch it
fails the step, and the batch rolls back.

### Proposals

A proposal is a change an agent asks the user to approve (#3488).
`proposals.propose` takes a `name` and `steps` in `batch.apply`'s form, checks
them as `batch.apply` would, and changes nothing. One proposal waits at a time;
a second gets `conflict`. The user applies or declines it in the app. Applying
runs the steps through `batch.apply` under the proposer's identity and grant, as
one undo step with the proposal's name and the proposer as author. A failed
step undoes the others. Declining discards it, and so does replacing the project.

`proposals.get` returns `pending` (`id`, `name`, `author`, step count) and
`last`, the latest outcome: `applied`, `declined` or `failed` with its message.
`proposals.propose` needs `edit`; `proposals.get` is a read.

`batch.apply` also takes `devices.add`, `devices.setParameter` and
`devices.setParameters`. A step can name a device an earlier step added with
`{"$ref":"N.devicePath"}`; such a step is validated when it runs.

Each `devices.setParameter` and `devices.setParameters` write is now one undo
step, so `history.undo` takes back an agent's parameter change. A `sends.update`
that changes only `level` sets the level without rebuilding the graph.

### Current-project save

`project.get` reports `open`, `dirty`, `hasSaveTarget`, and the canonical
absolute `path` of a saved project (`null` for an untitled or closed project).
`project.save` is edit-scoped and writes only to that existing target. It never
opens a chooser; an untitled project fails with `conflict`, leaving Save As an
explicit `project.saveAs` request. Saving changes persistence state rather than
project content, so a successful save does not advance the Remote API revision
or create an undo command.

### Project files

`project.open` and `project.saveAs` take an absolute filesystem `path` plus
their explicit dirty/autosave/media/device or overwrite/copy policies. Neither
operation opens a chooser, warning, recovery sheet, or plugin dialog. Relative
paths are rejected before a `juce::File` is constructed. `..` components and
symbolic links are resolved before use and before checking whether a
destination exists.

Save As resolves MAGDA's wrapper-directory convention first: requesting
`/x/Foo.mgd` writes `/x/Foo/Foo.mgd`. Its completed job and subsequent
`project.get` report that actual canonical path. `overwritePolicy: fail` refuses
an existing resolved target; `replace` is the only policy that permits replacing
one.

Both operations return an asynchronous job. Cancellation is terminal even if
late I/O finishes, and a failed or cancelled open leaves the active project
untouched because parsing and policy inspection happen before commit. A
successful open commits once, clears project-scoped undo and pending work,
advances the revision once, and publishes fresh snapshots for all discrete
topics. Job results report project metadata, including the current project path,
and counts for allowed missing media or unavailable devices. They do not expose
media paths or plugin state.

### Audio outputs

`engine.renderRange` renders one explicit beat or time range to an absolute
filesystem `path`. The request closes over the output format,
sample rate, bit depth, dither, normalisation, effect inclusion, real-time mode,
tail, and overwrite policy. A time range is converted through the current
project tempo map before the job starts. `engine.masterCapture.start` uses the
same path and overwrite rules.

`engine.masterCapture.start`, `.stop`, and `.status` expose true master-output
capture. The native engine writes the stereo buffer produced by its audio-device
callback; engines without that callback path report the job as `unsupported`
instead of substituting an offline render. Status reveals an active job id only
to its owning connection.

Both forms use the shared asynchronous job contract. Output is staged and
published to the resolved destination only after successful completion. Missing
destination directories are created before the job is accepted. A cancelled or
failed operation, or a render whose project revision changed while it ran, has
no artifact and cannot replace the destination. A capture records the output
while the project is played and edited, so its revision is checked only at
start. An existing target is replaceable
only when the request says `replace`.

An offline render would end a take, so while the transport records,
`engine.renderRange`, `tracks.freeze`, `tracks.bounce`, `analysis.measure` and a
`clips.join` that renders are refused with `conflict` before a job starts (#3781).

`analysis.measure` renders an explicit beat or time `range` of the mix offline
and measures it, as a job (#3485). It is the mixing analysis the app runs from
the mixer. With `depth` `tracks` (the default) it renders the master and every
audio track, or the tracks in `trackIds`, each before the master's effects;
with `master` it renders the master only. Each track and the master carry
integrated and short-term LUFS, LRA (null under 3 s), sample and true peak
(true peak on the master and references only), PLR, PSR, correlation, width,
spectral centroid, flatness and rolloff, six tonal bands, and `bandsDb`: the
1/3-octave bands whose edges `bandEdgesHz` lists. The render runs at 22.05 kHz,
so only the bands under 11 kHz are measured; `fullBandwidth` renders at
44.1 kHz for all 30. Tracks also carry their `trackId` and effect chain.
`masking` names pairs of tracks by `trackIdA` and `trackIdB`, with the
frequency range and a severity from 0 to 1. `timeline` slices the master into
`segments` (16) by `startBeat` and `endBeat`. Up to four absolute
`references` paths are measured as master fingerprints at their own rate.
The render stops playback while it runs and starts it again when it ends, so the
operation is control-access and needs `edit`. It is refused while the transport
records, and while the app's own analysis, a render or a capture runs. A change
to the project during the job fails it, and a result over 60 KiB fails it with a
request to measure fewer tracks at once.

`analysis.measurePass` measures what the user just heard (#3487): the latest
pass the transport finished playing, read from the recent-audio buffer with no
render and no transport stop. A pass ends at a stop, a loop wrap or a locate,
so while a loop plays, the finished pass is the one before the current
iteration. The result has the shape of `analysis.measure`, at the buffer's own rate, plus `passId` (the pass's first frame) and `cursor`: the
buffer's frame count when the request ran, plus what render-ahead holds back.
To compare before and after a change, an agent makes the change, measures, and
later measures again with `after` set to that `cursor`; only a pass that began
after it counts, so it holds no audio rendered before the change. With no such
pass the request fails with `conflict` and the current `cursor` in
`error.details`. It needs only `read` and runs as a job.

The first request also starts measuring every track, post-fader, for each pass
from then on (#3502), until the client disconnects. Each track in `tracks` has
the loudness, peaks, dynamics and stereo figures of that pass, and `bandsDb`
averaged over it, and `masking` compares those bands. A track has no spectral
or tonal figures, and a pass played before the first request has no tracks.

`tracks.freeze` renders a track offline as a job, without the progress window
the track menu shows, and on completion the track plays the render in place of
its devices. An engine that cannot plan the freeze reports the job
`unsupported` with its reason. `tracks.unfreeze` is an immediate write. Unless
the unload preference is off, the freeze closes those devices, so a plugin an
unfreeze brings back loads after that write has returned.

`tracks.bounce` renders what a track plays between `startBeat` and `endBeat`,
clips or none (#3633), as a job, without the progress window the app shows.
`inPlace` renders the track's instrument without its effects and replaces the
track's clips in the range with the render; it is refused on a track with no
instrument or a frozen one. `newTrack` renders the track's output with its
effects, what reaches it from other tracks and the tracks keying its
sidechains, onto a new media track after it. The job's result is the new clip;
one undo takes the bounce back. A clip in the range that changes while it
renders fails the job with nothing changed. A track
with nothing to play in the range, the master, the chord track and a track
whose external insert needs the live capture pass are refused with `conflict`
before a job starts.

### Project lifecycle

`project.new` creates an untitled project; `project.close` closes the current
project. Both require the `edit` scope. A dirty project is refused with
`conflict` unless the request explicitly sets `discardUnsavedChanges: true`.
These operations never open a dialog or file picker. Closing an already closed
project succeeds without changing the revision. Creating a project while none
is open succeeds. Both return the same safe status as `project.get`; when closed,
`open` is false and `path` is `null`.

A successful transition clears project undo history and old idempotency entries,
cancels queued requests and project-bound jobs, advances the revision once,
and sends fresh snapshots for all subscribed discrete topics. Lifecycle
transitions are not undoable edits. A retry with the transition's request ID
replays its result until the next project boundary.

### Project loop range

`project.setLoopRange` takes `startBeat` and `endBeat`, with a non-negative
start and an end strictly after it. It changes the persisted project range and
the active engine range together without changing whether looping is enabled.
The operation is edit-scoped, undoable in one step, and revision-neutral when
the requested range already matches the project.

### Timeline markers

`markers.list` returns the project's markers in position order. Each marker has
an `id`, a `name`, a `beat` and a `colourArgb`. `markers.create`,
`markers.update` and `markers.delete` are edit-scoped, one undo step each, and
`batch.apply` accepts them (#3490). Two markers never share a beat: a create or
move onto a taken position fails with `conflict`. An update that changes nothing
is revision-neutral.

### Images of the session

`timeline.image` and `ui.screenshot` are reads that return images (#3699). Each
image is an object with `mimeType`, `width`, `height` and base64 `data`. Over MCP
the image goes out as `image` content as well, so the model sees it, and the
text copy and `structuredContent` carry the same object with `data` replaced by
a note.

`timeline.image` draws the arrangement from the model with the arrange view's own
clip painters, so the picture does not depend on scroll, zoom or window size. It
takes `startBeat` and `endBeat` (default: the whole song plus a bar), `width` and
`trackHeight`, and returns a PNG with the range as `start` and `end` positions
(`beat`, `bar`, `beatInBar`), `trackRows`, `clipCount`, and
`clipsWithoutWaveform`: audio clips whose peaks had not loaded yet, which the
next call shows.

`ui.screenshot` captures MAGDA's main window as a JPEG, or with `windows: "all"`
every MAGDA window, plugin editors included, at most 8, each at most `maxWidth`
wide. `uncapturedWindowNames` lists the windows it could not capture, such as
minimised ones. Off Windows, native plugin editors are not captured.

Both fail with `conflict` when MAGDA's window is not open.

`clips.waveformImage` and `clips.spectrogramImage` draw one arrangement audio
clip as a PNG, for looking at a take while editing it (#3750). The range is the
beats the clip plays, narrowed by an optional `startBeat` and `endBeat`, across
`width` (1200) by `height` (300) pixels under a bar ruler. The result gives
`start` and `end` as `timeline.image` does. `pending` is true when the drawing
ran before all of the data had loaded; a later call shows it. A clip whose
audio file is missing or cannot be read fails with `internal_error`.

- `clips.waveformImage` uses the arrange view's `paintClipWaveform`, so warp,
  loops, ARA raw clips and clip gain look as they do in the arrangement.
- `clips.spectrogramImage` draws the audio editor's spectrogram cache: time by
  log frequency from 30 Hz to 20 kHz (or half the file's rate), with lines at
  100 Hz, 1 kHz and 10 kHz, levels 90 dB down from the file's loudest cell. It
  is drawn in narrow slices, each mapped through the clip's own beats, so warp
  and tempo changes stay in place. Looped and reversed clips are refused.

Like the other images, both fail with `conflict` when MAGDA's window is not
open.

### Device telemetry

`devices.readTelemetry` takes a `devicePath` and returns what the device
measures while it plays (#3491): `readings` is a list of `name`, `value` and
`unit`, and `rendering` is false when nothing renders at the path, for example
before the engine builds the device. The values are the latest block's, with no
held peak, so the call is cheap enough to poll during playback. The Compressor
reports `inputPeak`, `keyPeak`, `outputPeak` and `gainReduction`, the Limiter
`inputPeak`, `outputPeak` and `gainReduction`, and the Clipper `inputPeak`, all
in dB. Other devices return an empty list.

### Device preset discovery

`devicePresets.list` takes the same `devicePath` used by the other device
operations and returns `id`, display `name`, folder-derived `category`, and
`source` (`magda` or `plugin`). It combines MAGDA device-state presets with
scanned VST3/AU presets. IDs are opaque and stable; filesystem paths and preset
state never cross the facade.

`devices.applyPreset` consumes one of those IDs for the addressed device. It
keeps the device identity, slot, bypass state, and unrelated graph intact, and
returns the updated safe device graph plus the structured reference-impact
plan. Parameter references move only when a stable identity proves the remap;
references that cannot be preserved make the request fail before its one
undoable commit, with the rejected plan in `error.details.referenceImpact`.
Reapplying identical state is revision-neutral.

`devicePresets.save` writes the addressed device's current state as a MAGDA
preset: `name` is the preset, `category` the slash-separated folders it goes
under. It returns the new entry as `devicePresets.list` would. A preset already
at that name and category, the user's or a factory one, is replaced only with
`overwrite: true`; otherwise the call fails with `Conflict`. Saving writes a
file and leaves the project alone, so it is a control call and does not move the
revision.

Factory presets ship with MAGDA in a read-only folder laid out like the user's
presets folder. They list and apply like the user's own; a user preset at the
same name and category takes the factory one's place.

`devices.catalog` lists a plug-in scanned in several formats in the format of
the Prefer format setting. With a `format` filter it lists that format, whatever
the setting. `devices.add`, `devices.replace` and `pads.setDevice` accept the
catalogue id of every scanned format, including the formats the setting leaves
out of the unfiltered list.

`devices.replace` takes an existing `devicePath`, a `catalogId` from
`devices.catalog`, and an optional opaque `presetId`. It stages the replacement
and preset while the current device is still live, then exchanges them in the same
chain slot as one undoable edit. The response contains the replacement's new
path, the safe device graph, and a complete reference-impact plan. Parameter
targets are remapped only when the device identity is compatible and matching
non-empty parameter stable IDs prove the target; owned links and sidechains are
reported as dropped, while unproven automation, macro, modulator, binding, and
routing targets reject the operation before commit. Filesystem paths, raw
loader identifiers, and plugin state never cross the API.

### Saved track-chain presets

Saved track-chain presets are exposed through the shared operation registry, so
the same contract is available over WebSocket and MCP:

- `trackPresets.list` is a read operation. It returns only the preset's opaque,
  stable `id`, display `name`, and optional folder-derived `category`; it never
  exposes a path or serialized plugin state.
- `tracks.createFromPreset` is an edit operation. Its sole input is `presetId`.
  It creates one media track, restores the preset's settings and complete device
  graph, and returns the new `trackId` plus the normal safe `deviceGraph`
  projection.
- `tracks.applyPreset` is an edit operation over an existing `trackId`. It
  consumes only an opaque ID returned by `trackPresets.list`, replaces the
  preset-owned main/post-FX chain plus track macros and modulators, and preserves
  the addressed track's identity, clips, hierarchy, mixer/input/routing state,
  sends, and rail-managed analysis devices. The result contains the same
  `trackId`, the updated safe `deviceGraph`, and a structured `referenceImpact`.

Track-preset application prepares and re-keys the complete replacement graph
before one undoable commit. Existing references owned by the removed chain are
reported as dropped. External references are remapped only when a unique plugin
identity and, for parameters, a stable parameter identity prove the target;
ambiguous or unproven targets reject the entire operation. A rejection is
revision-neutral and returns its plan at `error.details.referenceImpact`.

Creation and application are each one undoable mutation. Like every remote
write, both support the transport's `expectedRevision` and `requestId` metadata;
neither value is part of the operation payload. Preset IDs are addresses only:
clients cannot supply a filesystem path or native state blob.

### Reference-impact preflight

Operations that replace a device or a track's device chain must build a complete
reference-impact plan before they mutate the project. The shared inventory
covers automation lanes, macro links, modulator links, resolved controller or
alias bindings, device and rack sidechains, sends, track-to-track inputs, and
multi-output child links. A caller selects the references whose source or
target lies in the replaced graph and assigns each class one explicit policy:
`reject`, `preserve`, `remap`, or `drop`.

A remap is valid only when the old and new targets carry the same non-empty
stable identity. In particular, equal numeric parameter indices are not
evidence of compatibility. Missing mappings, missing identities, and identity
mismatches become rejected plan entries, and a plan with any rejection cannot
commit. Planning is pure over a snapshot; loading or validation failure cannot
change project state.

The result contract reports `preservedReferences`, `remappedReferences`,
`droppedReferences`, and `rejectedReferences`. Every entry carries a reference
kind, safe structured source and target addresses, and a reason code; remaps
also carry `newTarget`. Addresses can contain public track/node/lane/macro/mod
IDs, opaque binding IDs, routing roles, and public parameter stable IDs. They
cannot represent pointers, filesystem paths, raw plugin identifiers, or plugin
state. All four collections and every nested address are closed schemas.

### Track display and input state

`tracks.update` accepts `colourArgb`, `recordArmed`, and `inputMonitor` in
addition to its mixer and naming fields. Input monitoring uses the stable
`off`, `in`, and `auto` values and does not expose a physical device identifier.
The same value is projected by `tracks.get` and `tracks.list`.

A track reports its fader as `volume` (linear gain, 0 to 2) and as `volumeDb`
(up to +6.02 dB, null when silent). `tracks.update` takes either one, not both;
a null `volumeDb` silences the track (#3493).

`role` says what the track holds, as one id from a fixed list (`kick`, `hi-hat`,
`electric-bass`, `lead-vocal`, ...; the schema enumerates them); `none` clears it. Other
values are refused. It is saved with the project, a project role this build does
not know loads as `none`, and the mix measurement reports it for each track in
place of audio/MIDI (#3504).

A multi-field patch is one undo action. Restating the current values is a
revision-neutral no-op. Record-arm and input-monitor changes are rejected for
track types that do not accept external input, before any other field in the
patch is applied.

### Track routing

Track audio and MIDI I/O use three shared-registry operations:

- `routing.endpoints.list` returns the currently selectable endpoints and any
  selected-but-unavailable endpoint. Each entry has an opaque or logical `id`,
  display `name`, `media`, `direction`, `kind`, availability, channel count,
  and an optional public track ID. Physical backend identifiers never cross the
  facade. The four contextual None choices are explicit IDs such as
  `none:audio:input`; `track:N`, `master`, `default`, and `all` remain logical
  IDs.
- `routing.get` projects the four endpoint IDs and the two MIDI channels
  (`midiInputChannel`, `midiOutputChannel`: 1-16, or 0 for any in and as is
  out) for one track together with the existing `recordArmed` and
  `inputMonitor` state. Those two fields are
  informative: their write path remains `tracks.update`, so routing does not
  create parallel arm or monitor controls.
- `routing.set` is an `edit`-scoped patch over any combination of the four
  route fields and the two MIDI channels. It accepts only available IDs from
  discovery in the matching media and direction. A `track:N` MIDI output is
  the sending track's own route: any number of tracks may name one
  destination, which keeps its own inputs (#2209).

The complete requested graph is preflighted before mutation. Unsupported track
or engine combinations, unavailable endpoints, mutually exclusive audio/MIDI
inputs, and mixed audio/MIDI feedback cycles fail without changing the model or
revision. A route that must replace another connection reports that connection
in `droppedConnections`. A successful compound edit, including cascades to
another track, commits as one undo action and advances the revision once; a
no-op advances neither. Both transports use their normal `expectedRevision`
and `requestId` metadata for the operation.

### Track sends

Track sends use four shared-registry operations:

- `sends.list` returns a track's sends. Each send has a stable opaque `id`, the
  public `sourceTrackId`, a logical `destinationEndpointId`, normalized `level`,
  `enabled`, and a `position` of `pre_fader` or `post_fader`.
- `sends.create`, `sends.update`, and `sends.remove` are `edit`-scoped
  mutations. Destinations are accepted only as currently available audio-input
  track endpoint IDs such as `track:N`; backend identifiers and raw bus indices
  never cross the facade.

Every mutation preflights track and engine compatibility, destination
availability, duplicate sends, the per-track send limit, and feedback cycles
before changing the model. A successful mutation is one undo action and one
revision. Restating the current send is a revision-neutral no-op, and rejected
requests leave both model and revision unchanged. Stable send identity survives
undo, redo, and project round trips.

Replacing a destination and removing a send report affected connections in the
closed `invalidatedConnections` collection. Durable references to a send level
are remapped when its destination changes; removal is rejected while such a
reference remains. Both transports use their normal `expectedRevision` and
`requestId` metadata for all three mutations.
### Device and rack sidechains

`sidechains.list` enumerates devices and racks (optionally for one track), while
`sidechains.get` inspects one owner by canonical `ownerPath`. Each result carries
current state beside capabilities derived from that live owner: supported
audio/MIDI types, declared audio width, tap points, trim/listen support, and
channel mappings. Sources use logical `track:N` IDs; plugin bus identifiers and
backend routing IDs never cross the facade.

`sidechains.set` is an edit-scoped patch. A string `sourceEndpointId` sets a
logical source and `null` clears the complete configuration. Type, pre-FX or
post-fader tap, -60..+24 dB trim, enabled/listen state, and a supported channel
mapping may be updated together. Devices advertise their declared audio port
and MIDI capability. Racks accept audio or MIDI for their own triggers but do
not advertise device-key tap, trim, listen, or channel-map controls. Both
engines currently expose only `automatic` channel mapping; a future mapping
must be advertised before it can be requested.

The complete patch is validated before mutation: owner and source must resolve,
media must be compatible, and the proposed edge must not close a cycle through
track inputs, outputs, sends, hierarchy, multi-output links, or another active
sidechain. A disabled sidechain retains its configured source. Removing that
source track clears it; replacing or removing its owning device/rack removes it
with the owner. Source changes and clears return the structured reference-impact
plan from the shared reference inventory.

One successful patch is one undo action and advances the revision once. A
failure changes nothing, and an identical patch is revision-neutral. WebSocket
and MCP share the handler, closed schemas, `expectedRevision`, and `requestId`
behaviour.

### Singleton chord track

The chord track is project-wide singleton state rather than a repeatable track
kind. `chordTrack.get` returns `{ track, chords }`: `track` is the normal safe
track projection or `null` when absent, and `chords` is chronological. Each
chord exposes its owning `clipId`, clip-relative `clipBeat`, absolute
`startBeat`, `lengthBeats`, and display `name`. Internal chord-group IDs that
link annotations to generated voicing notes never cross the API boundary.

`chordTrack.ensure` is an edit-scoped, undoable creation operation. It returns
the existing snapshot without changing the revision when the singleton already
exists. Generic `tracks.create` rejects the `chord` type with a conflict so a
caller cannot create a second chord track or bypass the singleton contract.

`chordTrack.detect` reads an explicit clip-relative beat range using a bounded
scan window. It is revision-neutral and returns structured root/quality data,
confidence, and closed warning codes rather than internal chord-group IDs.
`chordTrack.extract` applies that detection to the singleton track at an
explicit arrangement beat. Its `populatedPolicy` is `fail`, `replace`, or
non-overlapping `merge`; a successful extraction is one undo action and returns
both the new clip ID and the resulting chord-track snapshot.

`chordTrack.sendToTrack` addresses one chord-track clip and bakes its source
voicing into a plain MIDI clip on a regular track. The caller must select an
occupied-range policy (`fail` or `replace`) and an instrument policy
(`preserve_target` or `require_existing`). Chord annotations and internal group
links do not follow the baked notes. Detection, extraction, and send use the
same registry schemas and handlers over WebSocket and MCP.

### Nested racks and chains

`devices.list` gives every rack and rack chain a canonical `nodePath`, using the
same safe path shape as devices. The full route is required because racks can
nest arbitrarily; an immediate `rackId`/`chainId` pair is not an address once a
rack contains another rack.

`racks.create`, `racks.remove`, and `racks.update` accept those paths at any
depth. Top-level `racks.create`/`remove` inputs remain supported for existing
clients. `chains.create`, `chains.remove`, and `chains.update` address the rack
or chain directly. Rack updates cover bypass and output volume; chain updates
cover name, output, mute, solo, bypass, volume, and pan.

Each successful mutation is one undo step. Creating a rack or chain preserves
its allocated identity through undo/redo, removing one restores its complete
subtree, and a property patch that restates current values is revision-neutral.

### Clip placement and duplication

`clips.createMidi` requires a discriminated `placement`; `clips.move` and
`clips.duplicate` use the same shape as `destination`. Arrangement placement
contains `view: "arrangement"`, `trackId`, and `startBeat`. Session placement
contains `view: "session"`, `trackId`, durable `sceneId`, and an explicit
`occupiedPolicy` of `fail`, `swap`, or `replace`. The old top-level `view` and
unplaced session clips are rejected. The destination view must match an
existing source clip's current view; moving between arrangement and session is
a separate conversion, not an implicit side effect of placement.

`clips.loadSample` takes the same `placement` and an absolute `samplePath`, and
does what dropping the file on the track does: an audio clip as long as the
file, laid over the tempo map from its start beat. A path that is not readable
audio is refused before anything is created.

`clips.updateAudio` patches an audio clip: `playback` (`free` plays the file as
tape, `beat` follows the project tempo), `looping`, `sourceBpm` (refused unless the clip
ends up in beat playback), `stretch` (`off`, `signalsmith`, `soundtouch`,
`soundtouch_hq`), `reversed`, each fade's seconds and curve, `volumeDb` (the
clip handle, clamped to -100..0 dB), `gainDb` (the inspector, clamped to
0..24 dB), `autoCrossfade`, and `gainEnvelope`. The patch is validated whole before anything changes, runs as one
undo step, and a patch that restates current values, after clamping, does not
advance the revision.

Only beat playback loops (#3060). `looping: true` on a free clip puts it in beat
playback first, as the LOOP button does: a file with no tempo takes the one it
is heard at, reported as `tempoFrom: "project"`. Leaving beat playback ends the
loop, `playback: "free"` with `looping: true` is refused, and a session clip,
which always loops, refuses either way out.

Every clip reports `audio`, null for MIDI: `playback`, `looping`, `tempo` (the
tempo the file is interpreted at, 0 when it has none), `tempoFrom` (`none`,
`fileMetadata`, `analysis`, `user`, `project`), `speedRatio`, `volumeDb`,
`gainDb`, the fades under the names `clips.updateAudio` takes, and its file
(#3338). `source` is the file's absolute `path`, `sampleRate`, and
`lengthSeconds` (0 when it cannot be read), or null when the clip has no file.
`sourceStartSeconds` and `sourceLengthSeconds` are the stretch of that file the
clip plays: from the second its first beat plays to the second its last does,
cut at the file's end, or the loop region when it loops. A reversed clip plays
the same stretch backwards. `autoCrossfade` says whether the clip fades its edge
across an overlap with its neighbour instead of cutting. `gainEnvelope` is the
clip's gain envelope (#3064): points of `sourceSeconds` (a position in the
file, so the envelope moves with the audio), `gainDb` (-60, which is silence,
to +6 dB), and `curve` (`linear`, `bezier`, `step`, `hard_corner`). A write
replaces the whole envelope, clamps each level into that range and sorts the
points, and an empty list clears it. Restating the current points keeps the
curve handles drawn in the editor, which the API does not carry.

`clips.setCrossfade` takes two audio clips that touch or overlap on one
arrangement track, in either order, and a `startBeat` and `endBeat`: the
overlap the crossfade should cover. It moves the left clip's end and the right
clip's start there, as dragging the crossfade does, clamped so neither clip
swallows the other or runs out of file, and turns on both clips' crossfade and
play-through. Equal beats butt the clips and remove the crossfade. It returns
both clips in timeline order. Clips that do not meet are refused before
anything changes, and restating the current overlap does not advance the
revision. A crossfade is read from the two clips' `startBeat` and
`lengthBeats`.

`clips.split` cuts an arrangement clip at one or more `beats`, each strictly
inside it, and returns the pieces in timeline order, the original clip first.
`clips.join` takes two or more arrangement clips on one track, of one type, each
starting where the one before ends, in any order, and returns the joined clip,
which keeps the first clip's id. Both run as one undo step and refuse before
anything changes (#3345). An audio join lengthens the first clip when every
clip carries on the one before in the same file: the same file read on, at the
same level, playback and gain envelope, with no fade at the seam. The joined
clip ends with the last clip's fade-out. Any other audio join renders the clips
into one new file, as Render Time Selection does: the clips only, without track
or master effects, each part's level, fades and envelope baked in. That join
returns a job, as `tracks.freeze` does, whose result is the joined clip playing
the new file; one undo puts the originals back. It is refused while another
clip plays under the span, and a clip changed during the render fails the job
with nothing joined. Glue and Join Clips in the app render the same way, behind
a progress window.

`clips.analyzeSpeech` finds the phrases, breaths and silences of an arrangement
audio clip, or of the part between an optional `startBeat` and `endBeat`
(#3444). It is read-scoped and returns a job whose result lists each region
as a `startBeat` and `endBeat` on the timeline, so phrase boundaries feed
`clips.split` directly. The analysis reads the source audio each event plays,
through the clip's trim, warp and beat mode; looped and reversed clips are
refused. Each phrase carries its `loudness` in LUFS: K-weighted (BS.1770),
measured over its voiced frames only, on the source before clip volume and
gain. With `targetLoudness`, each phrase also carries `gainToTargetDb`. A
breath is an unvoiced, noisy sound between `breathMinSeconds` (0.15) and
`breathMaxSeconds` (0.6) long, at least 8 dB under the voice. Sounds closer
than `minSilenceSeconds` (0.3) join into one phrase unless a breath parts
them, and each phrase keeps `paddingSeconds` (0.02) around it. Silences are
every gap between phrases and breaths. The level that counts as sound is
derived from the take's floor and voice, or given as `thresholdDb`; the
result reports the level it used. A clip changed during the analysis fails
the job, and a result over 60 KiB fails it with a request to analyse the clip
in parts. With `transcribe`, each phrase also carries its words as `text`,
from the local speech model, with the track's name biasing its vocabulary (#3445, #3446). When the model cannot run, for example
because it is not downloaded, the regions still come back, and the result
carries the reason as `transcriptionError`. With `mode` `activity` (#3494),
the job finds where any instrument plays: every sound above the level is a
region, voiced or not, listed as `regions` in place of `phrases`, with no
breaths. A region's `loudness` is measured over its frames above the level.
The derived level sits halfway in dB between the take's floor and its loudest
frames, and at least 6 dB under them, so a part that plays throughout is one
region. `transcribe` is refused in this mode.

`clips.analyzePhase` finds the time offset and polarity of an arrangement
audio clip against a `referenceClipId` that records the same source, such as
kick in and out, snare top and bottom, or a bass DI and its amp (#3495). It is
read-scoped and returns a job. The range is where both clips play, narrowed by
an optional `startBeat` and `endBeat`, and at most its first 30 s are
analysed; the result reports the range it used. Each clip must play the range
from one event, and both at the same speed; looped and reversed clips are
refused. The job cross-correlates the two sources over lags up to
`maxOffsetMs` (20). `offsetSamples`, `offsetMs` and `offsetBeats` are positive
when the clip plays later than the reference, so moving the clip by
`-offsetBeats` lines it up. `inverted` is true when the clip's polarity is
flipped, which the Utility device's polarity switches undo. `correlation` is
the normalised correlation at the offset, from -1 to 1. `confidence` is 1
minus the next-highest correlation peak over the one found: a steady tone,
which matches itself every period, reads near 0, and so does a peak at the
`maxOffsetMs` limit. A clip silent in the range fails the job.

`clips.analyzeHealth` reports, for 1 to 16 arrangement audio clips, what the
recording holds that the mix cannot fix (#3496). It is read-scoped and returns
a job. Each clip reads the source audio its events play, before clip volume and
gain; looped and reversed clips are refused. Per clip the result gives
`peakDb`, `dcOffsetDb` (the largest channel mean), `noiseFloorDb` and the
`sampleRates` of its files, then `findings`:

- `clipping`: runs of three or more samples within 0.1% of full scale, with
  `clippedSamples`, `regionCount` and up to 32 `regions` in timeline beats.
  Runs under 50 ms apart are one region.
- `dcOffset`: a DC offset above -60 dBFS, as `valueDb`.
- `noise`: a noise floor above -60 dBFS, as `valueDb`. The floor is the level
  of the quietest tenth of 50 ms frames, leaving out digital silence. It is
  null when the take has no gaps at least 20 dB under its loud parts, since
  the quiet parts of the playing are then not a floor.
- `sampleRate`: a file whose `fileRate` differs from the `engineRate` the
  audio device runs at. The result's `engineSampleRate` is null with no
  device open, and then no clip gets this finding.

A clip changed during the analysis fails the job.

`clips.analyzeTransients` and `clips.analyzePitch` say where a take's hits and
notes fall, for editing it to the grid or tuning it (#3750). Both are
read-scoped, return a job, and read one arrangement audio clip over the beats
it plays, narrowed by an optional `startBeat` and `endBeat`; looped and
reversed clips are refused. Positions are timeline beats through the clip's
own mapping, with `bar` and `beatInBar` as `timeline.image` gives them.
`limit` (200; at most 500 hits or 350 notes) caps the entries listed. The
counts and summaries cover all of them, and `truncated` says when some were
left out, by the limit or to keep the report under the 60 KB result cap. A clip
changed during the analysis fails the job.

- `clips.analyzeTransients` runs the transient detector warp markers use, over
  the whole file at the clip's transient sensitivity unless `sensitivity` is
  given, so it finds the hits the warp markers would. Each onset gives its
  `gridBeat`, the nearest line of a `gridBeats` grid (0.25) counted from the
  bar line, and `offsetTicks`, how far it lands after (positive) or before
  that line in the transport's 480 ticks to a signature beat. `timing` gives
  the `meanOffsetTicks`, the `spreadTicks` (their standard deviation), the
  `percentWithinTolerance` of `toleranceTicks` (20), and the eight onsets
  `mostOff` the grid.
- `clips.analyzePitch` tracks a monophonic line (YIN, 5 ms frames) and joins
  the frames into notes: a jump of more than 70 cents, or 20 ms unpitched,
  starts the next note, and notes under 80 ms are dropped. `instrument`
  (`auto`, `voice`, `bass`, `guitar`) sets the search range. Each note gives
  its `lengthBeats`, `note` name, `midi`, `hz`, `cents` from the nearest
  equal-tempered note at `referenceHz` (440), the `spreadCents` inside it
  (vibrato and drift) and its `clarity`. `tuning` gives the `meanCents`, the
  `medianAbsCents`, the share of notes within 10 and 25 cents, and the eight
  `mostOutOfTune`, weighted so a short blip counts less than a held note.
  A range that plays more than five minutes of audio is refused.

`clips.resize` takes `lengthBeats` and an `edge` of `start` or `end`. All three
operations are edit-scoped and commit as one undo action. A move that restates
the current destination and a resize that restates the current length are
successful no-ops and do not advance the revision. For an occupied session
destination, `fail` leaves both slots unchanged, `replace` deletes the occupant,
and `swap` exchanges the two placed clips. `swap` is only meaningful for move;
create and duplicate reject it. Clearing a slot is therefore the same model
operation as deleting its clip or relocating it. Undo/redo restores the full
source/destination plan and preserves allocated clip IDs.

### Automation lane writes

`automation.setPoints` replaces the complete point set on an absolute lane as
one undoable mutation. Input points contain beat position, a value, and curve
type. The value is either a normalized `value` or a `realValue` in the lane
target's units (#3348); a `realValue` outside the target's range is refused, as
is a point with both or neither. Lanes report the target's `unit`, `minValue`,
`maxValue`, and `scale`, and every point on a lane or automation clip reports
its `realValue` beside `value`. `automation.addPoint` and
`automation.updateClip` take points the same way; point IDs are allocated by MAGDA and returned only in the lane
projection. Repeating the same curve is a revision-neutral no-op. Clip-based
lanes reject this operation because their points belong to automation clips.

`automation.deleteLane` removes the lane and any automation clips it owns as
one undoable mutation. Both operations require the `edit` scope and participate
in the normal `expectedRevision` and `requestId` handling.

Clip-based lanes expose their contents through `automation.listClips` and
`automation.getClip`. The safe projection contains IDs, display metadata,
timeline bounds, looping state, and normalized points; it contains no engine or
plugin state.

`automation.createClip`, `automation.deleteClip`, `automation.moveClip`,
`automation.resizeClip`, and `automation.duplicateClip` each commit one undoable
timeline mutation. `automation.updateClip` atomically updates any combination
of name, colour, looping, loop length, and the complete local point set. Point
IDs are allocated by MAGDA. No-op moves, resizes, and updates are
revision-neutral, and points outside the clip's local beat range are rejected
before mutation.

### MIDI event CRUD

MIDI clips expose one stable per-clip ID space across notes, keyswitch notes,
control changes, pitch bend, channel pressure, and polyphonic aftertouch.
Keyswitches use the `note` event shape with `"keyswitch": true`; they remain
ordinary notes on the MIDI wire while retaining their authored role.
A note with `"muted": true` stays in the clip but is not played or exported.
Absent on create, a note is unmuted; absent on update, it keeps its mute.

`rackChannel` names the chain of the track's multichannel rack that plays the
note, by the chain's `channel` in `devices.list`. 0, a number no chain has, and
absent on create mean the first chain; absent on update, the note keeps its
channel. A track without a multichannel rack plays every note and keeps the
numbers. `racks.update` with `"multichannel": true` turns a rack at the top of
a track into one; a track has at most one.

A `note` event may carry the note's MPE lanes: `pitchExpression` as
`{beat, semitones, tension}` points, and `timbreExpression` and
`pressureExpression` as `{beat, value, tension}` points. `beat` is relative to
the note's start and must lie in 0..`lengthBeats`, `semitones` is -48..+48,
`value` is 0..1 (the 7-bit wire value over 127), and `tension` is -3..+3. Points
are sorted by beat on write. Reads include a lane only when it has points. An
update that omits a lane keeps the note's points; an empty array clears them.

- `clips.listMidiEvents` reads the complete typed event list.
- `clips.addMidiEvents` atomically appends one or more events and assigns IDs.
- `clips.updateMidiEvents` atomically replaces the events named by `id`. An event
  may change type while retaining its ID.
- `clips.deleteMidiEvents` atomically removes the supplied `eventIds`.
- `clips.replaceMidiEvents` atomically replaces the complete list and assigns
  fresh IDs. Deleted IDs are never recycled.

Every mutator validates its whole request before changing the clip and commits
as one undo action. Passing a one-element `events` array is the singular create
or update form; the contract does not duplicate those operations with separate
singular names. Optimistic concurrency and idempotency use the same transport
`expectedRevision` and `requestId` metadata as every other write.

### Session snapshot and scene indexing

Session scenes are durable project records. Each carries a stable integer `id`,
name, colour, and an ordered `sceneIndex`. `sceneIndex` is zero-based everywhere
the model, engine, WebSocket API, and MCP API address a slot. `displayIndex` in
the scene projection is the corresponding one-based label for user-facing
clients; it is never accepted as an address.

`session.get` is a complete deterministic snapshot with three arrays:

- `scenes`, in project order, including empty scenes;
- `tracks`, in project track order, with the active Session clip (or null) and
  the track's `arrangement`/`session` playback mode;
- `slots`, ordered by scene and then track, including empty slots. Every slot
  carries its stable `sceneId`, zero-based `sceneIndex`, nullable `clipId`,
  launch state, and record-arm/recording state. Occupied slots also expose
  `launchSettings`: `launchMode`, `launchQuantize`, `followAction`,
  `followActionDelayBeats`, and `followActionLoopCount`; empty slots report it
  as null.

Native projects preserve the scene records and their next-ID watermark.
DAWproject import/export maps them to ordered `<Scene>` elements and retains
name and colour. A legacy Session clip with no valid row is assigned to the
first empty slot on its track during load; a duplicate legacy slot is resolved
the same way, so the loaded grid is never ambiguous.

Scene structure is edited only by the `edit`-scoped lifecycle operations:

- `session.createScene` inserts a fresh stable ID at an optional zero-based
  `index` and accepts initial name and colour metadata;
- `session.updateScene` changes name and/or colour as one metadata edit;
- `session.moveScene` reorders one stable `sceneId` to `toIndex`;
- `session.duplicateScene` inserts a metadata copy after its source and requires
  `copyClips` to state whether occupied source slots are copied;
- `session.deleteScene` requires `populatedPolicy`: `fail`, `deleteClips`, or
  `moveClips`. Moving also requires a distinct `destinationSceneId` whose
  corresponding track slots are all empty.

Every operation returns the complete updated `session.get` projection. The
complete slot plan is checked before mutation, scene order and all affected
clip indices publish as one structural change, and each successful request is
one undo step and one revision. Stable scene IDs survive moves and undo/redo;
the final scene cannot be deleted. Metadata restatements and moves to the
current index are revision-neutral no-ops.

`session.updateClipSettings` applies any non-empty subset of an occupied
Session clip's launch settings as one validated edit, one undo step, and one
revision. Launch mode is `trigger` or `toggle`; quantize accepts `none`,
`8_bars`, `4_bars`, `2_bars`, `1_bar`, `1/2`, `1/4`, `1/8`, or `1/16`; and
follow action accepts `none`, `next`, `previous`, `random`, `stop`, or `again`.
Unknown enum values, negative delays, and loop counts below one are rejected
before the model is touched. A restatement is a revision-neutral no-op.

`session.returnToArrangement` hands either one `trackId`, or every track when
`trackId` is absent, from Session playback back to the arrangement. It is live
engine control under the `session` scope: it creates no undo history and does
not advance the project revision. Playback-mode handoffs and launch-setting
edits both publish a fresh `session` snapshot; settings edits also publish the
updated clip on the `clips` topic.

### Session recording

`session.recordingCapabilities` reports slot recording, launched-performance
capture, cancellation support, and whether stopping one slot necessarily stops
the backend's shared recording transport. The occupied-slot policy is closed to
`fail`: recording never silently replaces existing material. Native supports
slot cancellation.

Slots are addressed by stable `trackId` plus `sceneId`.
`session.armSlotRecording` queues or unqueues an empty slot without changing the
project revision. `session.beginSlotRecording` starts the transport-integrated
take and returns an owner-scoped `session.slotRecording` job. The Session
snapshot's `recordArmed` and `recording` fields distinguish queued and active
states, while the terminal job result returns the created `clipId` (or null when
the take produced no material). `session.stopSlotRecording` accepts that opaque
job ID and commits the resulting clip as one structural revision. Supported
cancellation uses the common `jobs.cancel` operation and discards the take.

`session.beginPerformanceCapture` similarly returns a
`session.performanceCapture` job and records launched Session runs into the
Arrangement while the transport records. `session.stopPerformanceCapture`
commits all resulting Arrangement clips together and completes the job with
their IDs. Neither engine currently advertises cancellation for performance
capture. Arm, begin, playback, and recording-state transitions are live control
and revision-neutral; only materialized clips advance the project revision.
Session subscribers receive the runtime transitions, and clip creation
invalidates both `clips` and `session`.

## View, metronome and focused device

`view.get` answers which view the main window shows: `session`, `arrange`, `mix`,
or `master` where an extension provides one. `view.set` switches between the
first three. It is edit-scoped, adds no undo step and does not advance the
revision. It fails with `conflict` while the current view is one the user has to
leave in MAGDA first. The `view` topic follows it.

`transport.get` and the `transport` topic carry `metronomeEnabled`, and
`transport.setMetronomeEnabled` sets it.

The `focused` topic carries `focused.get`: the focused device or rack and its
macros. Focusing another device on the same track changes nothing in
`selection.get`, so this topic is the only one that reports it.

## Subscriptions

Thirteen topics partition what a client can watch: `project`, `tracks`, `clips`,
`devices`, `selection`, `transport`, `session`, `automation`, owner-specific
`jobs`, `focused`, `view`, and the two continuous ones, `meters` and `playhead`.

`subscriptions.subscribe`, `.unsubscribe`, `.list`, and `.resync` are declared in
the registry like any other operation and marked `transportScoped: true`. They
are executed by the transport adapter rather than by the dispatcher, because
what a connection watches is state only that connection has. Dispatching one
through a transport that cannot push fails with `invalid_request` rather than
`unknown_operation` — the operation is real, and only the route is wrong.

A pushed change is one envelope, independent of the transport that carries it:

```json
{ "topic": "clips", "type": "delta", "revision": 57, "payload": {} }
```

`type` is one of:

- `snapshot` — complete state for the topic, in the same shape as the topic's
  read operation (`tracks` is `tracks.list`, `project` is `project.get`, and so
  on). Delivered in the reply to `subscribe` and `resync`, so a client is never
  subscribed without knowing what it is watching, and pushed as an event when a
  client has fallen behind.
- `delta` — what changed since the previous event on that topic. For `tracks`,
  `clips`, `automation`, and `session` the payload is
  `{"added": [], "updated": [], "removed": []}`, where `removed` carries
  identities only — an id, or `{trackId, sceneIndex}` for a session slot. Apply
  `added` and `updated` as upserts keyed by id: a client may legitimately be sent
  a change it already has, and doing so must be harmless. For `project`,
  `transport`, `selection`, `devices`, `jobs`, `focused` and `view` the payload is
  the topic's full state, because there is nothing useful to diff (and a job baseline belongs to
  one connection rather than the shared project).
- A change to the `session` scene or track envelope (scene metadata/order,
  active clip, or playback mode) is sent as a fresh `session.get` snapshot.
  Slot-only occupancy, launch, and recording changes retain the keyed delta
  form.
- `sample` — a point reading of `meters` or `playhead`. Latest value wins,
  intermediate readings are discarded, and a dropped sample is never resent.

`revision` orders the stream and is the same counter `expected_revision` uses.
Continuous motion — a parameter following an LFO, a drag preview — publishes
events without advancing it, so equal revisions on consecutive events are
expected and mean "nothing was committed".

`subscribe` always delivers snapshots, including on a reconnect, and
`subscriptions.resync` forces the same thing at any time. There is no "resume
from revision N": `revision` counts committed mutations, while events are also
published for motion that commits nothing, so a client that disconnected and
missed one of those has a revision indistinguishable from a client that saw it.
A cursor that cannot tell those apart cannot be used to skip state.

A client that knows it already has state — because it is about to resync itself,
or only cares about what happens from now on — passes `"snapshot": false`. That
is the client asserting it, which is the difference: being wrong about it is then
its own choice rather than the server's guess.

Opening a different project invalidates every discrete topic at once, so a
client watching only `tracks` hears about the swap rather than continuing to
show the outgoing project's contents.

Delivery is bounded rather than buffered. A client that stops reading has its
events dropped and is marked for resync; the snapshot it is owed is retried on
its own until it is taken, so a client that fell behind is not left stale by the
project happening to go quiet. One that never resumes is disconnected.
Subscribing to `meters` or `playhead` costs nothing until asked for: nothing
samples them otherwise.

## Deliberately excluded data

Two separate mechanisms keep data out of the remote API, and they answer
different questions. Scopes decide *who may ask*; the exclusions below decide
*what exists to be asked for* — they hold for every client, at every scope, and
there is no permission that reveals them.

DTO fields are allow-listed. In particular, the remote API does not expose:

- project, MIDI-source, plugin, render, or cache file paths. The exception is
  an audio clip's own file, which `clips.get` and `clips.list` report so a
  client can read what the clip plays (#3338);
- physical audio/MIDI device identifiers (routing discovery exposes opaque
  hashes plus logical `track:N`, `master`, `default`, `all`, and contextual
  `none:*` tokens instead);
- native plugin state, preset blobs, plugin filesystem identifiers, or raw
  plugin identity strings;
- pointers, engine objects, manager objects, or host/plugin instances;
- raw device parameter internals, wrapper parameters, kit internals, or
  transient loading objects. Device-owned mods and macros are projected through
  explicit read DTOs; plugin state and engine instances remain private;
- transient AI conversations, AI output, prompts, or model state;
- UI layout and expansion state, zoom/scroll state, active panels, parameter
  pages, editor grids, playhead caches, waveform/transient caches, and
  rail-managed mixer analysis devices;
- opaque project aliases/bindings or persistence timestamps.

Tracks, clips, and devices are projected into compact value DTOs. Nested device
racks are represented as flat `devices`, `racks`, and `chains` arrays joined by
stable IDs. This preserves structure without exposing recursive core objects.

Adding a field is an API change: update the DTO, encoder/decoder, output schema,
projection, exclusion review, and round-trip tests together.
