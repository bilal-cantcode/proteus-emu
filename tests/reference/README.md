# Reference audio

Hardware (or Proteus VX) renders used to verify that we sound like the machine.
Gitignored — these are recordings of copyrighted ROM content and never enter the repository.

Expected layout:
```
reference/audio/<rom>/<preset-id>-<name>/
    c3-vel100.wav      single note, default settings
    sweep-cutoff.wav   filter sweep, morph at 0 / 50 / 100
    arp-<id>.wav       pattern at 120bpm
```
Rendered at 44.1k/24-bit, recorded dry with no FX, same note, same velocity, same length.
Until this folder exists, nobody can honestly claim this sounds like a Proteus.
