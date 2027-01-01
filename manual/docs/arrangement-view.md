# Arrangement View

The Arrangement View is a traditional DAW timeline for composing, recording, and editing. Switch to it by clicking the **Arrangement** button in the footer bar.

<div class="magda-ui mv mv-arr" markdown="span">
[:toolbar-zoom_out_map::toolbar-fit_width::toolbar-fit_loop::toolbar-location::toolbar-clock::midi_editor-v1-me-pointer::material-plus:<span class="mv-io">:general-input-output:</span>](#toolbar){ .mv-corner title="Toolbar" }
[<span class="mv-bar mv-strong" style="--x:5.1%">13</span><span class="mv-bar" style="--x:16.47%">14</span><span class="mv-bar" style="--x:27.84%">15</span><span class="mv-bar" style="--x:39.21%">16</span><span class="mv-bar mv-strong" style="--x:50.58%">17</span><span class="mv-bar" style="--x:61.95%">18</span><span class="mv-bar" style="--x:73.32%">19</span><span class="mv-bar" style="--x:84.69%">20</span><span class="mv-bar mv-strong" style="--x:96.06%">21</span><span class="mv-loopbar"></span><span class="mv-phead"></span>](#timeline-ruler){ .mv-ruler title="Timeline ruler" }
[:toolbar-track_height_compact::toolbar-track_height_medium::toolbar-track_height_large:](#toolbar){ .mv-side title="Track heights" }
<span class="mv-heads">
<span class="mv-th mv-drums">[:general-chevron_right:Drums<span class="mv-dot"></span>](tracks.md){ .mv-name }[<span class="mv-field mv-vol">-1.4</span><span class="mv-field">C</span>:general-master_on::general-solo::general-track_record::general-monitor_off::automation-automation:](tracks.md#track-controls){ .mv-ctrls }<span class="mv-vmeter" style="--m:78%"></span></span>
<span class="mv-th mv-bass">[Bass<span class="mv-dot"></span>](tracks.md){ .mv-name }[<span class="mv-field mv-vol">-2.5</span><span class="mv-field">C</span>:general-master_on::general-solo::general-track_record::general-monitor_off::automation-automation:](tracks.md#track-controls){ .mv-ctrls }<span class="mv-vmeter" style="--m:62%"></span></span>
<span class="mv-th mv-keys">[Keys<span class="mv-dot"></span>](tracks.md){ .mv-name }[<span class="mv-field mv-vol">-4.4</span><span class="mv-field">L20</span>:general-master_on::general-solo::general-track_record::general-monitor_off::automation-automation:](tracks.md#track-controls){ .mv-ctrls }<span class="mv-vmeter" style="--m:40%"></span></span>
<span class="mv-th mv-pluck">[Pluck<span class="mv-dot"></span>](tracks.md){ .mv-name }[<span class="mv-field mv-vol">-5.2</span><span class="mv-field">R35</span>:general-master_on::general-solo::general-track_record::general-monitor_off::automation-automation:](tracks.md#track-controls){ .mv-ctrls }<span class="mv-vmeter" style="--m:18%"></span></span>
<span class="mv-th mv-pad">[Pad<span class="mv-dot"></span>](tracks.md){ .mv-name }[<span class="mv-field mv-vol">-6.0</span><span class="mv-field">L10</span>:general-master_on::general-solo::general-track_record::general-monitor_off::automation-automation:](tracks.md#track-controls){ .mv-ctrls }<span class="mv-vmeter" style="--m:25%"></span></span>
<span class="mv-th mv-arp">[Arp<span class="mv-dot"></span>](tracks.md){ .mv-name }[<span class="mv-field mv-vol">-6.0</span><span class="mv-field">R25</span>:general-master_on::general-solo::general-track_record::general-monitor_off::automation-automation:](tracks.md#track-controls){ .mv-ctrls }<span class="mv-vmeter" style="--m:30%"></span></span>
</span>
<span class="mv-lanes">
[<span class="mv-clip mv-cont mv-p-drums" style="--w:5.1%"></span><span class="mv-clip mv-p-drums" style="--w:91%"><b>Chorus</b></span>](#working-with-clips){ .mv-lane .mv-drums }
[<span class="mv-clip mv-cont mv-p-bass" style="--w:5.1%"></span><span class="mv-clip mv-p-bass" style="--w:91%"><b>Chorus</b></span>](#working-with-clips){ .mv-lane .mv-bass }
[<span class="mv-clip mv-cont mv-p-keys" style="--w:5.1%"></span><span class="mv-clip mv-p-keys" style="--w:91%"><b>Chorus</b></span>](#working-with-clips){ .mv-lane .mv-keys }
[<span class="mv-clip mv-cont mv-p-pluck" style="--w:5.1%"></span><span class="mv-clip mv-p-pluck" style="--w:91%"><b>Chorus</b></span>](#working-with-clips){ .mv-lane .mv-pluck }
[<span class="mv-clip mv-cont mv-p-pad" style="--w:5.1%"></span><span class="mv-clip mv-p-pad" style="--w:91%"><b>Chorus</b></span><span class="mv-clip mv-p-pad" style="--w:3.9%"><b>Break</b></span>](#working-with-clips){ .mv-lane .mv-pad }
[<span class="mv-clip mv-cont mv-p-arp" style="--w:5.1%"></span><span class="mv-clip mv-p-arp" style="--w:91%"><b>Chorus</b></span><span class="mv-clip mv-p-arp" style="--w:3.9%"><b>Break</b></span>](#working-with-clips){ .mv-lane .mv-arp }
[](#playhead){ .mv-playhead title="Playhead" }
</span>
<span class="mv-side"></span>
[<span>Reverb</span>:general-master_on::general-solo:<span class="mv-field mv-vol" style="--v:60%">-3.1</span><span class="mv-field">C</span><span class="mv-vmeter" style="--m:55%"></span>](#layout){ .mv-auxhead }<span class="mv-auxlane"></span><span class="mv-side"></span>
[<span>Delay</span>:general-master_on::general-solo:<span class="mv-field mv-vol" style="--v:60%">-3.1</span><span class="mv-field">C</span><span class="mv-vmeter" style="--m:50%"></span>](#layout){ .mv-auxhead }<span class="mv-auxlane"></span><span class="mv-side"></span>
[<span class="mv-field mv-vol" style="--v:72%">0.0</span><span class="mv-btn">:general-master_on:</span><span class="mv-hmeter" style="--m:62%"></span><span class="mv-btn">:automation-automation:</span>](#master-track){ .mv-masterhead title="Master track" }
[<span class="mv-ticks"><span>1</span><span>33</span><span>65</span><span>97</span><span>129</span><span>161</span><span>193</span><span>225</span><span>257</span><span>289</span><span>321</span><span>353</span><span>385</span><span>417</span><span>449</span><span>481</span><span>513</span></span><span class="mv-mini"></span><span class="mv-marks"></span><span class="mv-view"></span>](#song-navigator){ .mv-nav title="Song navigator" }
[:toolbar-track_height_compact::toolbar-track_height_medium::toolbar-track_height_large:](#master-track){ .mv-side title="Master heights" }
</div>

## Layout

- **Toolbar** (top left) — The corner above the track headers (see [Toolbar](#toolbar)).
- **Track headers** (left) — Track name, color, mute/solo controls. Resizable width.
- **Track content** (center) — Clips displayed on the timeline. Scrollable horizontally and vertically. The [chord track](chord-track.md), when there is one, is always the top row. Below the last track there is always an empty lane, so you can scroll down and drop a file there to make a new track.
- **Timeline ruler** (top) — Shows bars, beats, and time markers.
- **Playhead** — Vertical line showing the current playback position, always on top.
- **Aux tracks** — Auxiliary/bus tracks in a fixed section above the master.
- **Master track** (bottom) — The master output in its own row (see [Master Track](#master-track)).

## Toolbar

The corner above the track headers holds one row of buttons, in this order:

- **Zoom to fit timeline**, **Zoom to selection** and **Zoom to loop region** — on a narrow header these drop out, Zoom to loop region first
- **Show / hide marker lane** (see [Markers](#markers))
- **Show / hide seconds ruler** (see [Timeline Ruler](#timeline-ruler))
- **Edit tool** — shows the current tool; click it to pick another (see [Edit Tools](#edit-tools))
- **Add track**
- **Toggle I/O routing** — at the outer edge, over the I/O column it shows

The three track-height buttons sit above the vertical scrollbar, beside the ruler, drawn as three small dots (compact), two dots (medium) and one large dot (large). Each sets every track to that height. Right-click any of them to edit the three heights.

### Edit Tools

Press ++t++ to open the edit tools at the mouse, or click the tool button in the corner. Pick one with a click or its key, which you can change in [Settings > Shortcuts](interface/preferences.md#shortcuts):

| Tool | Key | What it does |
|---|---|---|
| **Pointer** | 1 | Select, move and resize clips |
| **Pencil** | 2 | Draw a MIDI clip on an empty lane |
| **Slice** | 3 | Split a clip where you click |
| **Glue** | 4 | Join a clip to the next one on its track |
| **Erase** | 5 | Click or sweep over clips to delete them |
| **Move** | 6 | Drag anywhere on a clip to move it. The edges still trim |
| **Range** | 7 | Drag anywhere, over clips too, to select a time range |

With the Pointer, drag the top half of a clip to move it, and the bottom half to select a time range.

## Master Track

The master row at the bottom holds a mute button, the **Automation** button (see [Master Automation](automation.md#master-automation)), the master volume and a peak meter, with the [song navigator](#song-navigator) beside them.

Three buttons beside the row set its height:

- **Compact master** — the peak meter only
- **Medium master** — the mute button, Automation button, volume and meter
- **Large master** — the same, with a taller song navigator

In compact, only the compact button shows; click it to go back to medium. The button at the bottom of the track headers, in the scrollbar row, hides or shows the master track.

## Working with Clips

- **Move** — Click and drag a clip along the timeline or between tracks
- **Resize** — Drag the edges of a clip to trim it
- **Select** — Click a clip to select it; ++cmd++-click (++ctrl++-click on Windows/Linux) to toggle clips in the selection; ++ctrl+a++ (++cmd+a++) to select all
- **Delete** — Select a clip and press ++delete++ or ++backspace++
- **Erase** — ++shift+ctrl++-click a clip to delete it directly without selecting first
- **Duplicate** — ++ctrl+d++ (++cmd+d++) to duplicate selected clips

Drag audio files from the [Media Explorer](panels/browsers.md) directly onto a track to import them as clips.

While recording, the growing clip previews in real time: MIDI notes appear in the lane as you play them, and audio shows its waveform as it is captured, so you can see the take taking shape before it is committed.

### Multi-Sample Drag and Drop

You can drag several samples out of the [Media Explorer](panels/browsers.md) at once — ++shift++-click to extend the selection, ++cmd++-click (++ctrl++-click on Windows/Linux) to toggle individual files, then drag any item in the selection.

- **Drop on empty area** — one new track is created per sample. While dragging, ghost track-header previews appear in the correct palette colours each new track will take.
- **Drop on an existing track** — the samples are appended as sequential clips on that track, in selection order.

Ghost clips shown under the cursor during the drag reflect each sample's actual audio duration, so you can align the drop with the grid before releasing.

## Expanded Faceplates

Some devices can lend their faceplate, or part of it, to the Arrangement View when they need more room: the [Step Sequencer](devices/step-sequencer.md) and [Poly Sequencer](devices/poly-sequencer.md), the [Arpeggiator](devices/arpeggiator.md)'s [time bend](time-bend.md), and the Sampler. Click the device's expand button (tooltip *Expand into the arrangement* on the sequencers and the Arpeggiator) and the faceplate fills the Arrangement View, toolbar and ruler included. The device slot shows a note in its place.

Click the collapse button (tooltip *Put the faceplate back in its device slot (Esc)*) or press ++escape++ to put it back. Only one faceplate is out at a time: expanding another puts the first one back.

## Markers

Markers are named flags on the timeline that label sections of the song — *Intro*, *Chorus*, *Drop*. Toggle the marker lane with **Show marker lane** in the corner toolbar; it sits as a strip above the timeline ruler.

- **Add** — right-click the marker lane and choose **Add Marker**. The marker lands at the playhead.
- **Rename** — double-click a marker, or right-click it and choose **Rename...**
- **Reposition** — right-click → **Edit Position...** to set an exact bar/beat.
- **Colour** — right-click → **Colour** to pick from the palette.
- **Delete** — right-click → **Delete Marker**.

When a marker scrolls off the left edge, its name stays pinned at the edge of the lane so you always know which section you are in.

## Song Navigator

The song navigator is a minimap in the master content strip showing the whole arrangement at a glance: a compressed overview of the track clips, the timeline markers as vertical lines, the playhead, and a viewport rectangle marking the part of the song currently visible in the main view.

<div class="magda-ui mv mv-arr mv-navonly" markdown="span">
[<span class="mv-field mv-vol" style="--v:72%">0.0</span><span class="mv-btn">:general-master_on:</span><span class="mv-hmeter" style="--m:62%"></span><span class="mv-btn">:automation-automation:</span>](#master-track){ .mv-masterhead title="Master track" }
<span class="mv-nav" title="Song navigator"><span class="mv-ticks"><span style="--x:0%">1</span><span style="--x:10%">5</span><span style="--x:20%">9</span><span style="--x:30%">13</span><span style="--x:40%">17</span><span style="--x:50%">21</span><span style="--x:60%">25</span><span style="--x:70%">29</span><span style="--x:80%">33</span><span style="--x:90%">37</span></span><span class="mv-rows"><span class="mv-drums" style="--s:10%;--e:90%"></span><span class="mv-bass" style="--s:10%;--e:90%"></span><span class="mv-keys" style="--s:0%;--e:90%"></span><span class="mv-pluck" style="--s:10%;--e:70%"></span><span class="mv-pad" style="--s:0%;--e:100%"></span><span class="mv-arp" style="--s:30%;--e:100%"></span><span class="mv-lead" style="--s:30%;--e:90%"></span></span><span class="mv-markers"><span style="--x:10%"></span><span style="--x:30%"></span><span style="--x:50%"></span><span style="--x:70%"></span><span style="--x:90%"></span></span><span class="mv-ph"></span><span class="mv-view"></span></span>
[:toolbar-track_height_compact::toolbar-track_height_medium::toolbar-track_height_large:](#master-track){ .mv-side title="Master heights" }
</div>

- **Click** anywhere in the minimap to jump the view there.
- **Drag the viewport rectangle** to pan the arrangement.
- **Drag its left or right edge** to zoom the main view in or out.

## Timeline Navigation

### Scrolling

- **Horizontal scroll** — Move along the timeline (mouse wheel or scroll gesture)
- **Vertical scroll** — Navigate between tracks
- **Follow playhead** — When enabled, the view scrolls automatically during playback to keep the playhead on screen. Turn it on in **Settings > General**, under **Transport** (*Follow playhead during playback*).

### Timeline Ruler

The ruler above the tracks shows bars and beats, with the loop region and playhead in their own rows below. Toggle **Show seconds ruler** in the corner toolbar to add a second row that reads the same positions in seconds — useful when lining up to picture or a fixed running time. The seconds row is display-only; it sits above the bars row and disappears again when toggled off, letting the bars row fill the height.

### Zooming

- **Horizontal zoom** — ++ctrl+plus++ / ++ctrl+minus++ (++cmd+plus++ / ++cmd+minus++ on macOS) or use the zoom scrollbar
- **Vertical zoom** — Change track height using the track-height buttons (compact, medium, large)

### Toolbar Zoom Actions

- **Zoom to fit timeline** — Fit all content in the visible area
- **Zoom to selection** — Zoom into the current time selection
- **Zoom to loop region** — Zoom to the loop region

### Selection

- **Time selection** - Drag in the ruler's bottom row to select a time range across all tracks. The range shows there as a blue strip, and in the tracks as a spotlight: everything outside the range dims while clip colours stay true, and the range edges read as near-white. Drag the endpoint handles to adjust the range.
- **Loop region** - Set from the selection with ++l++. It is drawn in the ruler's loop row as a thin green line across the top of the loop with a wedge hanging from each end, the same in the arrangement ruler and in the clip-editor rulers; it turns grey while looping is off. Drag a wedge to move that end of the loop, or drag the line to move the whole loop.

### Playhead

The playhead shows the current playback position. Click on the timeline ruler to reposition it. Click **Home** in the transport to return to the start. The play and edit cursors are drawn a consistent near-white across every editor.

!!! note "Edit Cursor"
    The **edit cursor** is a white blinking line separate from the playhead. Place it with ++alt+"click"++ on the timeline ruler or inside a clip. It marks the position for operations like **Split** (++cmd+e++). Press ++escape++ to hide it. The MIDI editor has its own independent edit cursor — placing one in the piano roll or drum grid does not affect the arrangement cursor.

## Editing Modes

MAGDA supports two editing modes depending on context:

### Clip-Based Editing

When no time selection is active, editing operations apply to **selected clips**:

- **Split** (++cmd+e++) — Splits selected clips at the edit cursor position
- **Render** (++cmd+b++) — Renders selected clips to audio in place
- **Cut / Copy / Paste / Duplicate / Delete** — Operate on the selected clips
- **Nudge** (++shift++ + arrow keys) — Moves selected clips one grid step along the timeline, or to the neighbouring track. See [Editing Clips](clips.md#editing-clips).

### Time Selection Editing

When a time selection is active (drag on the timeline ruler), operations apply to the **time range**:

- **Split / Trim** (++cmd+e++) — Splits clips at the selection boundaries and isolates the selected region. If clips extend beyond the selection, they are trimmed.
- **Render Time Selection** (++cmd+shift+b++) — Consolidates everything within the time selection to a single audio clip per track
- **Cut / Copy / Paste** — Operate on the content within the time range

!!! note
    When a time selection exists, Split/Trim affects all clips that overlap the selection — not just selected clips. Clear the time selection to return to clip-based editing.

## Range Editing

Range edits work on a span of time and ripple everything after it, rather than editing clips in place. They act on the current time selection or the loop range.

| Operation | What it does |
|-----------|--------------|
| **Insert Time** | Opens a gap at the selection and pushes later clips to the right, splitting any that straddle the insert point. |
| **Duplicate Time Range** | Copies the selected span and ripple-inserts the copy directly after it. |
| **Duplicate Loop Range** | Same as above for the loop span. **Settings > General** has *Duplicate Loop Range grows the loop (off: advances it)*, which chooses whether the loop grows to cover the copy or advances past it. |
| **Split All Tracks at Cursor** | Splits every track at the edit cursor. |

A **Range Editing** submenu, in the **Edit** menu and in the right-click menus on clips and on empty arrangement space, offers **Copy**, **Cut**, **Delete**, and **Paste (Ripple)** for both the time selection and the loop range.

Range operations ripple the global tempo, time-signature, and pitch-bend curves along with the clips, so tempo and key changes travel with the music instead of staying pinned to the timeline. Beat-anchored clips keep their bar and beat position under the shifted tempo map. Markers ripple along with the clips on global operations.

## Editing

### Cut, Copy, Paste

| Action | Shortcut |
|--------|----------|
| Cut | ++ctrl+x++ / ++cmd+x++ |
| Copy | ++ctrl+c++ / ++cmd+c++ |
| Paste | ++ctrl+v++ / ++cmd+v++ |

### Split and Join

- **Split** — Position the edit cursor and press ++ctrl+e++ (++cmd+e++) to split the clip at that point. If a time selection is active, clips are trimmed to the selection.
- **Join** — Select adjacent clips and press ++ctrl+j++ (++cmd+j++) to merge them.

### Duplicate

- **Duplicate clips** — ++ctrl+d++ (++cmd+d++) duplicates selected clips
- **Duplicate track** — ++ctrl+d++ with a track selected duplicates the track and its content
- **Duplicate track (empty)** — ++ctrl+shift+d++ (++cmd+shift+d++) duplicates the track structure without content
- **Duplicate track (content only)** — ++ctrl+alt+d++ (++cmd+alt+d++) duplicates the track's clips onto a new track with an empty FX chain

### Render

- **Render clip to audio** — Select a clip and press ++ctrl+b++ (++cmd+b++) to bounce it to an audio file
- **Render time selection** — Press ++ctrl+shift+b++ (++cmd+shift+b++) to render the selected time range

### Undo / Redo

| Action | Shortcut |
|--------|----------|
| Undo | ++ctrl+z++ / ++cmd+z++ |
| Redo | ++ctrl+shift+z++ / ++cmd+shift+z++ |

## Project Settings

Open **File → Project Settings** to set options that belong to the project itself rather than the application. It has two tabs.

### General

| Setting | Options |
|--------|---------|
| **Total Length** | Song length in bars (16–4096, in steps of 16) |
| **Sample Rate** | 44100, 48000, 88200, 96000, 192000 Hz |
| **Render Bit Depth** | 16-bit, 24-bit, 32-bit float |
| **Bounce Bit Depth** | 16-bit, 24-bit, 32-bit float |

These are stored per project, so different songs can carry different lengths and render formats. The values a *new* project starts with are set in [Settings > Defaults](interface/preferences.md#defaults). **Apply** commits your changes; **Cancel** closes the dialog, discarding anything you have not applied.

### Metadata

The **Metadata** tab holds the song's title and credits: Title, Artist, Album, Original artist, Composer, Songwriter, Producer, Arranger, Year, Genre, Copyright, Website and Comment. All of them are free text and all of them are optional. The credits that describe *you* rather than the song — Artist, Composer, Songwriter, Producer, Arranger, Genre, Copyright, Website — are filled in for a new project from [Settings > Defaults](interface/preferences.md#defaults), so you only type them once.

Title is left empty by default and shows the project's name in grey. That name is what gets used, so there is nothing to fill in unless the song is called something other than the file — a song called *Blue* can live in `blue_v7.mgd`. Type a title only when you want one that differs from the name; leave it alone and renaming the project keeps carrying through.

These are the fields the DAWproject format defines, so they survive a round trip through **File → Export DAWproject...** and back, and credits written in another DAW come through on import.
