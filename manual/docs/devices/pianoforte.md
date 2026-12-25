# Pianoforte

Pianoforte is a modeled grand piano. It calculates the strings, hammers, dampers and soundboard while you play. It contains no samples.

The device plays up to 24 notes at the same time. Notes held by the pedal count toward that limit.

## Sustain pedal

A sustain pedal (CC 64) controls **Sustain** directly. The device uses the higher of the pedal position and the **Sustain** value. Partial pedal positions give partial damping.

While the pedal is down, the strings you do not play also resonate. **Sympathetic** sets the level of that resonance.

## Parameters

| Parameter | Range | Default | Description |
|-----------|-------|---------|-------------|
| **Sustain** | 0 to 1 | 0 | Lifts the dampers, as the pedal does |
| **Hammer** | 0 to 1 | 0.5 | Hammer hardness |
| **Brightness** | 0 to 1 | 0.5 | Level of the upper partials |
| **Dynamics** | 0 to 1 | 0.5 | Velocity response |
| **Key Noise** | 0 to 1 | 0.28 | Level of the felt and key sounds |
| **Unison** | 0 to 1 | 0.45 | Detuning between the strings of one note |
| **Stiffness** | 0.45 to 1.75 | 1 | String stiffness. Higher values make the partials less harmonic |
| **Stretch** | 0 to 1 | 0.65 | Amount of stretch tuning |
| **Decay** | 0.65 to 1.55 | 1 | Ring time of the strings |
| **Damper** | 0 to 1 | 0.48 | Time the dampers take to stop a string |
| **Duplex** | 0 to 1 | 0.24 | Level of the short, undamped string segments |
| **Soundboard** | 0 to 1 | 0.4 | Level of the soundboard |
| **Width** | 0 to 1 | 0.62 | Stereo width of the keyboard |
| **Octave** | -2 to +2 | 0 | Octave shift. Notes shifted outside the piano's range do not sound |
| **Sympathetic** | 0 to 1 | 0.45 | Level of the resonance from the other strings |
| **Gain** | -36 to 0 dB | -18 | Output level |

## Credits

Pianoforte was created by [viceverser](https://github.com/viceverser).

The voicing is derived from measurements of the [Salamander Grand Piano](https://github.com/sfzinstruments/SalamanderGrandPiano) recordings by Alexander Holm, licensed under [CC BY 3.0](https://creativecommons.org/licenses/by/3.0/). The measurements were interpolated and modified.
