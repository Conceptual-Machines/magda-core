# Key

Key is a MIDI device that keeps notes in a scale and transposes them. Put it before an instrument on the track's device chain. In the Plugin Browser, its name is **Key**.

A new Key device does not change the notes. To keep notes in the scale, set **Out of Scale** to a value other than **Off**.

## How it works

Key changes each note in this sequence:

1. **Out of Scale** sets what happens to a note that is not in the scale.
2. **Steps** moves the note up or down by steps of the scale.
3. **Semitones** and **Octaves** transpose the note.

**Semitones** can move a note out of the scale, because it comes after **Out of Scale**.

If the result is outside the MIDI note range, the note does not play. If you change a control while you hold notes, the held notes move immediately. All other MIDI messages, such as controllers and pitch bend, pass through.

## Faceplate

The keyboard shows one octave, from C to B:

- The keys of the scale are blue.
- A dot marks the root.
- The notes that the device is playing are green.

## Parameters

Two labels on the device are shorter than the parameter names: **Out** is **Out of Scale**, and **Semis** is **Semitones**.

| Parameter | Range | Default | Description |
|-----------|-------|---------|-------------|
| **Root** | C to B | C | First note of the scale |
| **Scale** | See below | Ionian | The scale |
| **Out of Scale** | Off, Nearest, Up, Down, Drop | Off | What happens to a note that is not in the scale |
| **Steps** | -14 to +14 | 0 | Transposition in steps of the scale |
| **Semitones** | -24 to +24 | 0 | Transposition in semitones |
| **Octaves** | -4 to +4 | 0 | Transposition in octaves |

### Out of Scale

| Value | A note that is not in the scale |
|-------|---------------------------------|
| **Off** | Keeps its pitch |
| **Nearest** | Moves to the nearest note of the scale. If two notes are equally near, it moves down |
| **Up** | Moves up to the next note of the scale |
| **Down** | Moves down to the next note of the scale |
| **Drop** | Does not play |

### Scales

Ionian (major), Dorian, Phrygian, Lydian, Mixolydian, Aeolian (natural minor), Locrian, Major Pentatonic, Minor Pentatonic, Egyptian, Whole Tone, Blues Hexatonic, Hirajoshi, In-Sen, Pelog, Hungarian Gypsy and Persian.
