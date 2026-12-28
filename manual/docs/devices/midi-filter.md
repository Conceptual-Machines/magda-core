# MIDI Filter

MIDI Filter is a MIDI device that passes or blocks MIDI messages. Use it to play an instrument from one part of the keyboard, to select one MIDI channel, or to remove a type of message. It also shows the messages that it receives.

Put MIDI Filter before an instrument on the track's device chain. A new MIDI Filter passes all messages.

## Monitor

The **Monitor** list shows the messages that arrive at the device, with the newest message first. Blocked messages are gray.

| Column | Contents |
|--------|----------|
| **Type** | Type of message, such as Note on, CC or Pitch bend |
| **Ch** | MIDI channel |
| **Data** | Note name, controller number or program number |
| **Value** | Velocity, controller value or other value |

The pause button stops the list. The list does not show messages that arrive during the pause. The filter continues to work. The clear button empties the list.

## Note, velocity and channel

These controls set the notes and the channel that pass:

| Parameter | Range | Default | Description |
|-----------|-------|---------|-------------|
| **Note Lo** | C-2 to G8 | C-2 | Lowest note that passes |
| **Note Hi** | C-2 to G8 | G8 | Highest note that passes |
| **Vel Lo** | 1 to 127 | 1 | Lowest velocity that passes |
| **Vel Hi** | 1 to 127 | 127 | Highest velocity that passes |
| **Channel** | All, 1 to 16 | All | The MIDI channel that passes |

If you change a control while you hold notes, MIDI Filter checks the held notes again. A note that no longer passes stops. A note that passes now starts.

## Message types

Each switch passes or blocks one type of message. All the switches are on by default.

| Switch | Messages |
|--------|----------|
| **Notes** | Notes |
| **CC** | Controllers, such as the modulation wheel and the sustain pedal |
| **Bend** | Pitch bend |
| **Pressure** | Channel pressure and the aftertouch of each key |
| **Program** | Program changes |
| **Other** | All other messages, such as SysEx and MIDI clock |

**Channel** does not apply to the **Other** messages, because they have no channel.
