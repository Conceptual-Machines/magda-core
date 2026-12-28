# Keys

Keys is a modeled electric piano. It calculates the sound while you play. It contains no samples.

The device has two models. **Tine** is a struck metal rod with a bell-like sound. **Reed** is a struck metal strip with a more nasal sound and a shorter ring.

The device plays up to 32 notes at the same time. Notes held by the pedal count toward that limit.

## Faceplate

The **Tine** and **Reed** buttons at the top of the faceplate select the model.

The keyboard shows 88 keys. A key lights up while you hold the note, and fades as the note rings. Click a key to play it, or drag across the keys to play each one.

Click **PEDAL** to hold the sustain pedal, and click it again to lift it.

The tabs group the controls:

| Tab | Controls |
|-----|----------|
| **Strike** | **Hammer**, **Bell**, **Velocity** |
| **Pickup** | **Bark**, **Voicing**, **Variation** |
| **Ring** | **Decay**, **Release** |
| **Tune** | **Tune**, **Output** |

**Output** changes the sound immediately. The other controls apply to the next note you play.

## Velocity

A harder touch makes a note louder and brighter. It also increases the growl that **Bark** sets.

**Velocity** sets how the device responds to a light touch. Higher values make light notes louder.

## Sustain pedal

A sustain pedal (CC 64) holds the notes you release until you lift it. The pedal is down at values of 64 or more, and up below 64. There are no partial pedal positions.

## Parameters

| Parameter | Range | Default | Description |
|-----------|-------|---------|-------------|
| **Model** | Tine, Reed | Tine | The type of electric piano |
| **Hammer** | 0 to 100% | 50% | Hammer hardness. Higher values make the notes brighter |
| **Bell** | 0 to 100% | 50% | Level of the high, bell-like tones above the note |
| **Velocity** | 0 to 100% | 50% | Response to a light touch. Higher values make light notes louder |
| **Bark** | 0 to 100% | 40% | Amount of growl from the pickup. The pickup is the part that turns the movement of the tine or reed into sound |
| **Voicing** | 0 to 100% | 50% | Position of the tine in front of the pickup. Low values sound hollow and bell-like, and higher values sound full. **Tine** only |
| **Variation** | 0 to 100% | 30% | Amount of difference between the keys in tuning, voicing and decay |
| **Decay** | 0.5 to 20 s | 6 s | Ring time of a held note. Higher notes ring for less time |
| **Release** | 20 to 1000 ms | 120 ms | Ring time after you release the key |
| **Tune** | -50 to +50 ct | 0 ct | Tuning of all the notes, in cents. 100 cents is one semitone |
| **Output** | -24 to +12 dB | -6 dB | Output level |
