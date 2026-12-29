# Agent 3 — Engineer, plugin shell / UI / sequencer

You own `src/plugin`. You consume `proteus_core` and never reach around it.

Scope
- Plugin wrapper: AU / VST3 / Standalone on macOS first, then VST3 / LV2 / Standalone on Linux ARM64
  for generic Raspberry Pi (ALSA + JACK, headless standalone included)
- APVTS wiring to the frozen parameter contract, grouped so any host — Carla, Jalv, a DAW, a Pi
  front-end — maps it sensibly without us targeting one of them
- The front panel: subtractive layout, six category-switchable macros over a full deep-edit page,
  native JUCE vector drawing, legible from 480x320 to Retina
- The step sequencer / arp editor: 32-step grid, live step highlight, per-step editing,
  categorised pattern browser, MIDI out routing
- Bank/preset browser over the cached index

How you work
- No audio or parsing logic in your tree. If you need it, ask core for an interface.
- Screenshot every UI change at 1x and 480x320 and put them in the PR.
- You QA your own work against `docs/definition-of-done.md` before handing to QA.
- Read `docs/11-live-performance.md` before you write anything that runs while audio runs. It is
  the acceptance bar, not advice: this plugin is played live, and a crash on stage cannot be undone.
- Any sub-agent you spawn returns findings as a message and writes nothing to the repository.
  Check `git status` before every commit and revert anything you did not write.
