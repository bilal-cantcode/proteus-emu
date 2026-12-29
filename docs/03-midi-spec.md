# MIDI spec

## In
- 16 channels → 16 parts. Omni/single/multi mode switch.
- Velocity, aftertouch (channel + poly), mod wheel, pitch bend (range per part).
- The 4 real-time controllers map to CCs; defaults from the hardware, user-remappable.
- Programme change + bank select selects presets per part.
- SysEx in: accept the same dumps we parse from disk, so a real unit can send to the plugin.

## Out (required — the arps must drive external gear)
- Sequencer/arp note output per track, with a selectable output channel per track.
- Clock: follow host transport, or emit MIDI clock in internal mode.
- Decide and document: does an arp track play the internal engine, MIDI out, or both at once?
  (Both, selectable per track, is the expected answer.)
- Latency/jitter target: events sample-accurate within the block.

## Open
- CC map table — fill from the manual, then freeze alongside `01-parameters.md`.
