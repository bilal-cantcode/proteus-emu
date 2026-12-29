# Arp / pattern browser taxonomy

Problem: 4,200 arp patterns (≈3,000 after de-duplication across banks). The ROM carries **no**
metadata saying "this suits a pad". The browser must let the user pick a pattern independently
of a sound and know what it will work with.

## Approach: derive, then curate

Classification is computed from the step data (which we have — see `04-sysex-format.md`) and
stored in a shipped index. No hand-classification of 3,000 patterns.

Derived per pattern:

| Signal | From | Used for |
|---|---|---|
| Max simultaneous notes | step records | mono / poly / chordal |
| Pitch range (semitones) | min/max note | bass / mid / lead / wide |
| Note density (notes per bar) | steps ÷ length | sparse pad vs busy sequence |
| Pattern length | step count | 16 / 32 / odd |
| Gate length distribution | duration field | staccato vs legato/pad |
| Drum-note mapping hit rate | notes falling on GM/E-MU drum keys | drum vs pitched |
| Velocity variance | velocity field | groove vs flat |

Mapped to a two-level menu:

- **Drums** → Kick / Snare-Clap / Hats / Percussion / Full kit / Breaks
- **Bass** → Mono bass / Octave bass / Acid
- **Synth mono** → Lead / Pluck / Stab / Acid
- **Synth poly** → Chords / Arpeggio / Pad motion / Broken chord
- **Melodic** → Sparse / Busy / Wide-range

Plus a "best suited to" tag per pattern (mono bass / mono lead / poly pad / poly keys / drum kit)
so a pad pattern is visibly wrong for a mono bass, as asked.

## Build-time, not run-time

A script turns `banks/syx/**/arps/*.syx` into `resources/arp_index.json` (name, source bank,
slot, derived tags, a hash for de-duplication). The plugin ships the index, not the data.
Overrides live in a small hand-edited YAML merged on top, so a wrong auto-tag is one line to fix.

## Open
- Does the drum-note mapping differ per ROM? (Protean Drums vs XL-7 kits.)
- Does the user want to re-tag from inside the plugin and have it persist?
