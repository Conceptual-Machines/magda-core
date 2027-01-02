# AI Assistant

MAGDA includes an AI chat. Ask it anything about MAGDA, your project or music production, or tell it what to change. It answers questions in plain text, and shows you each edit before it is made. The same console runs [DSL](../reference/dsl.md) code directly with the `/dsl` command.

<div class="magda-ui mq mq-chat" markdown="span">
<span class="mq-chead"><span class="mq-mark">MAGDA</span>[<span class="mq-model">Cloud anthropic &middot; claude-sonnet-4-6 :general-chevron_down:</span>](#setup)[:general-delete::general-copy:](#overview){ .mq-push }</span>
<span class="mq-conv">
[YOU &rarr; <em>Bass</em>](#selection-context){ .mq-you }
<span class="mq-bubble">Why is my bass muddy?</span>
<span class="mq-who">MAGDA</span>
<span class="mq-reply">The bass and the kick share the range below 100 Hz. I could cut the bass a little there with an EQ, or duck it from the kick with a sidechain. I would start with the EQ. Shall I set it up?</span>
</span>
[<span class="mq-prompt"></span>](#asking-and-editing)
<span class="mq-ctrl">[<span class="mq-target">on <b>Bass</b> :general-chevron_down:</span>](#selection-context)<span class="mq-hint"><kbd>&#8679;&#8629;</kbd>newline</span>[<span class="mq-hint"><kbd>@</kbd>plugin</span>](#plugin-and-parameter-aliases)[<span class="mq-hint"><kbd>/</kbd>command</span>](#slash-commands)[:general-mic:](#voice)<span class="mq-send">:general-enter:</span></span>
<span class="mq-ptabs"><span>:panels-icon-inspector-boldm:</span>[<span class="on">:panels-icon-console-boldm:</span>](#overview)</span>
</div>

## Overview

The AI Assistant is the **AI Chat** tab of the right panel. From top to bottom it has:

- **Header** — the MAGDA mark, a **model chip**, and the **Clear chat** and **Copy chat to clipboard** buttons. The chip names the current AI setup and model, with a dot that turns green while a model is ready; click it to open [Settings > AI](../interface/ai-settings.md). With the embedded local model, a button beside the chip loads or unloads it.
- **Conversation** — your messages appear as bubbles labelled `YOU → <target>`, with MAGDA's replies under a **MAGDA** label. Copy takes the whole conversation; Clear empties it and starts a new one. A preview card that is still waiting is discarded.
- **Prompt box** — where you type. ++enter++ sends, ++shift+enter++ adds a line.
- **Controls row** — under the prompt: the **target chip** (see [Selection Context](#selection-context)), key hints for ++shift+enter++, `@` and `/`, the [microphone](#voice), and the send button. The send button lights once there is something to send, and turns into a stop button while a request runs: click it to cancel.

## Asking and Editing

The assistant decides from your message what you want:

- **A question** gets an answer and changes nothing: "what is a macro?", "which tracks have a compressor?", "why is my bass muddy?". When the answer suggests a change, the assistant describes it and offers to make it.
- **A request** gets an edit: "add a bass track with a four-bar line", "make this clip an octave higher", "turn the drums down 3 dB". It works from any view.
- **Something that can be done in several ways** gets options. Ask "how do I set up a sidechain?" and it lists the ways that work in your project, recommends one, and offers to set it up. Name the way you want and it skips the list: "sidechain the bass from the kick with the Compressor".

The assistant reads the project as it needs to: tracks, clips, notes, devices, the mixer and the latest [mix analysis](../mixer-view.md#mix-analysis). While it works, the console shows each thing it reads.

The conversation continues when you switch views. It is not saved with the project.

### Preview Card

Edits are not made straight away. One card under the reply lists everything the request would change:

- **+** is something added, **−** something removed, and **~** a value that changes, with the value now and the new one.
- New or rewritten MIDI shows a small picture of its notes.
- A change with no value to compare is described in words, marked **•**.

**Apply** makes all the changes as one undo step, so a single undo takes them all back. **Discard** leaves the project and its undo history as they were. You can also answer instead: "make it 5 dB" replaces the card with a new one.

The card follows the project. If you change a level while it waits, the card shows the new current value. If something it needs is gone, it says that it no longer applies and **Apply** is off.

Playback, selecting and switching views happen at once, without a card. To have edits made without asking, switch on **Apply edits without asking** in [Settings > AI](../interface/ai-settings.md#chat). Edits that a stopped request left unfinished still wait on a card.

Changes proposed by an app connected through the [Remote API](../interface/connections.md) show on the same card, with the app's name.

### Voice

Speak instead of typing. MAGDA writes what you said into the prompt box, where you can read and change it. Nothing is sent until you press ++enter++.

- **Hold ++f4++** while you speak, and release it when you are done. The console opens if it was closed. Change the key in **Settings > Shortcuts**.
- Or click the **microphone** beside the send button, speak, and click it again or press ++enter++. ++esc++ drops the recording.

A recording is at most 30 seconds. It works while the project plays or records, makes no clip and changes nothing in the project. It is not saved.

The first time, the console offers to download the speech model (about 180 MB). The model runs on your computer, so your voice stays there; only the text goes to the chat's model, when you send it. It understands English. Without a graphics card that MAGDA can use, writing down a sentence takes a few seconds.

The microphone must be on an input that is open in **Settings > Audio & MIDI**. MAGDA listens on the first open one. To pick another, click **Choose input** while it listens, or right-click the microphone. The level beside **Listening on** moves when it hears you.

The track names and the plug-ins in your project help it with names. Music from your speakers is fine while it is clearly quieter than your voice at the microphone. When it is as loud, use headphones or turn it down while you speak.

### Selection Context

The target chip under the prompt shows what your next request is aimed at: a coloured square, the word *on*, and the target, such as `on Bass`, `on Bass > Verse` or `on Bass > Poly Synth`. The square takes the target track's colour. The square and the label do different jobs.

**The square** controls whether your current selection is sent at all. When it is on, the assistant is told what is selected, so "this clip" and "this track" mean the selected ones. Click it to turn it off, and requests are sent without it; the chip dims while it is off.

**The label** opens a picker for attaching MIDI clips explicitly. It reads *Add MIDI context* when nothing is selected or attached. Once clips are attached it summarises them instead of the selection (`Bass > Verse`, `Bass · all MIDI`, `6 MIDI · 3 tracks`).

### MIDI Context

Attaching MIDI sends the actual notes to the model, so it can answer about what you have written rather than guessing. Useful for "harmonise this", "write a counter-melody to these two parts", or "make the bass follow the chords in the piano clip".

Click the target chip's label to open the picker:

- **Use selection** — attach the selected MIDI clips, or every MIDI clip on the selected tracks.
- **Clear** — detach everything.
- The list below shows each track with its MIDI clips indented underneath. Tick a clip to attach it, or a track to attach all of its clips. A track shows a dash instead of a checkmark when only some of its clips are attached.

Attaching context turns the selection context back on. Audio clips cannot be attached — only MIDI. Clips deleted after being attached drop out of the set on their own.

!!! note "Bounded on purpose"
    However much you tick, MAGDA sends at most 16 clips, 128 notes per clip, and 256 notes in total, plus up to 32 chord annotations per clip. Selecting an entire project therefore cannot exhaust the model's context window — but it does mean a very large selection is sent in part rather than in full. Attach the clips that matter.

### Setup

The chat needs a model that can call tools: a cloud provider, or a local server such as Ollama. While there is none, the console shows one line with links to add a key, use a local server, or turn the console off. Choose the model in **Settings > AI**; see [AI](../interface/ai-settings.md#chat).

With a local server:

- Pick a model that supports **tools**. The console says so when a model can't call them.
- Raise the server's context length to 16,000 tokens or more. Ollama's default can be as low as 4,096, which cuts off part of each request. Set `OLLAMA_CONTEXT_LENGTH` before starting Ollama.

With the **Embedded** model or **Fast Inference** and no Chat model, the console takes [commands only](#commands-only).

### Usage Tips

- Be specific: "add a reverb to Track 2" says more than "make it sound spacey"
- The assistant can handle multi-step requests: "Create 4 MIDI tracks and name them Kick, Snare, HiHat, Bass"
- Use it for repetitive tasks: "Set all tracks to -6 dB"
- Prefix a message with `/dsl` to execute DSL directly from the AI chat without making an AI call

## Drums and Mixing

When the selected track's [Drum Grid](../devices/drum-grid.md) has rows with a [role](drum-grid-editor.md#row-labels-and-roles), the assistant is told which note plays the kick, the snare, the hats and so on. Ask for "four on the floor with offbeat open hats" or "busier hats in the second bar" and the notes land on the right pads. The target chip reads `Drummer · <track name>`.

Run an analysis from the mixer's [Analyze button](../mixer-view.md#mix-analysis) and the assistant grounds its mix advice in the measured loudness, peaks, stereo width and frequency collisions. A **mix analysis ready** chip appears beside the send button in the mixer once results exist. Then ask things like "what is fighting with the bass?" or "is the master loud enough for streaming?".

## Commands Only

With the **Embedded** model or **Fast Inference** and no Chat model, the console turns each message into [DSL](../reference/dsl.md) and runs it at once, without a preview card. It doesn't answer questions.

The view decides what handles the command. The arrangement takes tracks, clips, devices, composition and timing. The mixer and master views give mix feedback. The session view has no commands of its own, so use [`/agent`](#agent-override-routing) there. What you have selected narrows this to notes, automation, a device or a drum track. Each view keeps its own conversation.

## Running DSL Directly

The `/dsl` command runs [MAGDA DSL](../reference/dsl.md) code against the project with no AI call and no network access. Type `/dsl` followed by the code and press ++enter++:

```
/dsl track(name="Bass", new=true).clip.new(bar=1, length_bars=4)
```

Press ++shift+enter++ to put a longer script on several lines. The reply lists what each statement did, or **OK** when there is nothing to report; a failing statement is reported as an error. Type `/dsl` on its own, or `/dsl --help`, for a cheat sheet of common commands, and `/dsl --examples` for ready-made lines.

## DSL Quick Reference

A few common commands to get started. For the full language reference, see **[DSL Reference](../reference/dsl.md)**.

```
track(name="Bass", new=true).clip.new(bar=1, length_bars=4)
  .notes.add_chord(root=C4, quality=major, beat=0, length=4)
  .notes.add(pitch=E2, beat=0, length=1, velocity=100)
track(name="Bass").fx.add(name="compressor")
track(name="Bass").track.set(volume_db=-6)
groove.set(template="Basic 8th Swing", strength=0.5)
```

## Slash Commands

Prefix your message with a slash command to run a tool directly or constrain the AI to a specific domain:

| Command | Description |
|---------|-------------|
| `/groove <request>` | Create, extract or apply grooves (see [below](#groove-grooves)) |
| `/theme <description>` | Generate a UI colour theme from a natural-language description and apply it live |
| `/controller <description>` | Generate a hardware [controller profile](../interface/controllers.md) from a description of the surface |
| `/agent <surface> <request>` | Limit one request to the tools of one area |
| `/dsl <code>` | Execute [DSL](../reference/dsl.md) directly, with no AI call |

Typing `/` shows an autocomplete popup with available commands. Run a command with `--help`, or on its own, for its in-app cheat sheet, and with `--examples` for example prompts.

### `/agent` — Override Routing

The assistant can normally use every tool, starting with those for the view you are in. `/agent` limits a single message to one area, so nothing else can change:

```
/agent drummer busier hats in bar 2
/agent mixer tame the low mids on the bass
```

Available surfaces: `arrangement`, `piano-roll`, `session`, `mixer`, `automation`, `device`, `master`, `drummer`.

### `/groove` — Grooves

`/groove` keeps the AI to groove operations: creating a groove, extracting one from an audio clip, applying one, or listing them. It never writes notes or clips, and runs at once, without a preview card.

```
/groove make a shuffled 16th-note groove with subtle delay on the off-beats
/groove extract the timing feel from the selected clip into a new groove
```

Grooves play as [time bends](../time-bend.md#grooves). Applying one loads its curve into the selected MIDI clip's time bend, and the strength you ask for becomes the bend's **AMOUNT**. Grooves you create appear under **Custom** in the **GROOVE** menu.

### `/theme` - AI Theme Generator

Type `/theme <description>` to design a MAGDA colour theme from words - for example `warm sunset, dark`, `cold arctic blue`, `retro amber terminal`, or `cyberpunk neon on black`. The assistant produces a full palette, saves it as an editable JSON file in `Documents/MAGDA/Themes`, selects it, and applies it live.

Generated themes also carry a complete `syntaxColours` section, so the code editor and the AI console match the rest of the palette. Any syntax role the assistant does not design is derived from the palette it just produced.

The theme stays selected afterwards. Edit its `.json` on disk to tweak it - changes re-apply instantly - or switch themes at any time under **Settings > Appearance**. See [Settings - Theme](../interface/preferences.md#theme) for the theme file format and the **Get template** and **Load theme** buttons.

Which model powers `/theme` is set by the **Theme** row of the [Advanced setup](../interface/ai-settings.md#advanced-setup) on **Settings > AI > Assistant**.

## Per-Device AI Panel

Sound design happens in the device chain. Every device with an AI agent behind it shows an **AI** icon in its header — click it to open a docked panel attached to that device.

The panel has three rows:

- **Output area** — streams the model's response token-by-token. On success the raw result is replaced by the preset's description, followed by a one-line apply status (`→ applied 14 params to Poly Synth`) and a yellow reminder that the result is a starting point to tweak by ear. The history persists across slot rebuilds (preset loads, plugin reloads, sidechain edits) — your last result stays put until you clear it.
- **Prompt input** — type a description and press ++enter++ to submit. Submitting cancels any in-flight generation on the same device.
- **Footer** — the active model on the left; on the right a stop button while a generation runs, and **Clear chat**, which clears the panel for that device only.

Generations are scoped to the device the panel is mounted on. The preset name the AI chose becomes the default name when you next save a preset from the device header — just click save and hit Enter.

On a [Faust](../devices/effects.md#faust-custom-dsp) device the panel writes DSP code, and a strip at its top shows whether the Faust checker is off, on or connected (see [Tools](../interface/ai-settings.md#tools)). With the checker on, code that passes it is loaded and marked *compilation verified*. With it off, the code is put in the device's editor for you to compile. The Faust panel keeps the conversation, so a follow-up request revises the last code; **Clear chat** starts it afresh.

### Which devices can be designed

| Device | What the agent writes |
|--------|-----------------------|
| **MAGDA sound generators** — [Poly Synth](../devices/poly-synth.md), [FM0](../devices/fm0.md), the [Drum Kit](../devices/drum-kit.md) voices (Kick, Snare, Hat, Tom, Clap), the [Physical Models](../devices/physical-models.md) (Marimba, Djembe, Bell), [Pianoforte](../devices/pianoforte.md), and the [Mutable Instruments ports](../devices/mutable.md) Materia and Halo | Any of the device's own parameters |
| **[Step Sequencer](../devices/step-sequencer.md)** and **[Poly Sequencer](../devices/poly-sequencer.md)** | A pattern rather than a preset |
| **[Faust](../devices/effects.md#faust-custom-dsp)** and **[Faust Instrument](../devices/faust-instrument.md)** | DSP code — the prompt reads *describe an effect or instrument...* |
| **Third-party plugins** | The parameters you nominate — see [below](#ai-sound-design-for-third-party-plugins) |

Beyond the sequencers, which keep purpose-written agents, sound design works by **parameter introspection**: the agent reads the device's parameters at runtime — names, units, real-world ranges, and discrete choices — and asks the model for values in those real units (Hz, ms, dB, semitones) rather than in normalised 0–1 terms. That is why it generalises across devices without per-device tuning.

The [Sampler](../devices/sampler.md), [Drum Grid](../devices/drum-grid.md), and effects devices have no sound-design agent.

To hide the AI icon on a sound generator or plugin you would rather drive by hand, right-click it in the [Plugin Browser](browsers.md#plugin-browser) and untick **AI Sound Designer**. The setting is per device and persists.

### AI sound design for third-party plugins

Third-party plugins can be designed too, but not automatically: a plugin exposing hundreds of opaque parameters gives the model nothing useful to work with. You choose what it is allowed to touch.

1. Right-click the plugin in the [Plugin Browser](browsers.md#plugin-browser) and choose **Configure AI Sound Designer...** (or **Configure Parameters...**, which opens the same dialog).
2. Tick the **AI Agent** column for each parameter the designer should be able to set. This column is separate from **Visible** — a parameter can be hidden in the chain and still be available to the AI, or the other way round.
3. Optionally click **AI Prompt...** to add standing instructions for this plugin — how its oscillator sections are laid out, which parameters interact, anything the parameter names alone do not convey. The button gains a checkmark once a prompt is saved, and the text is prepended to every design request for that plugin.
4. Set units and ranges for the nominated parameters, either by hand or with **Detect** / **AI Detect**. The better the ranges, the more usable the generated values. See [Plugin Parameters](../plugin-parameters.md).

The **AI** icon appears on the device slot once at least one parameter is ticked.

## Plugin and Parameter Aliases (`@`)

The AI chat understands **`@aliases`** as a shorthand for plugins. Type `@` in the chat input to open an autocomplete list of every MAGDA device and installed plugin by its alias, such as `@serum_2`. Type a `.` after a plugin alias to list that plugin's parameter aliases, such as `@eq.low_shelf_freq`. Use the arrow keys to move through the list, and ++enter++ or ++tab++ to insert the entry.

Aliases tie a request to one specific plugin without spelling out its full name:

```
add @serum_2 to the Lead track
```

An alias is passed on as the plugin's [alias token](../reference/dsl.md#effects), so the DSL resolves it to the same plugin. To change a plugin's alias, right-click it in the [Plugin Browser](browsers.md#plugin-browser) and choose **Edit Alias...**.
