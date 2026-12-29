# Parameter contract (FROZEN — changes need an ADR)

Every automatable value is an APVTS parameter with a **stable string ID**. IDs are the public
contract: once a user saves a project, changing an ID silently breaks their session. Renaming a
*label* is free; renaming an *ID* is a breaking change and needs an ADR plus a migration.

Single source of truth: `src/core/include/proteus/ParameterIds.h` (TODO engineer-core, Phase 1).
This document is generated from it — never edit by hand.

Naming: `part<N>_<section>_<control>`, lower snake case.
e.g. `part1_filter_cutoff`, `part1_filtenv_attack`, `global_master_volume`, `rt_knob_1`.

Grouping (hosts show these as pages, which is what makes generic-Pi hosts usable):
`Global`, `Part N`, `Part N / Layer M`, `Sequencer`, `FX`.

| Group | ID pattern | Range | Default | Notes |
|---|---|---|---|---|
| TODO Phase 1 | | | | fill before any UI work |

Rules:
- Ranges and skews are defined once, here, and used by both the UI and the engine.
- Anything the front-panel macros touch must exist as a parameter.
- Plugin state version is written into `getStateInformation`; bump it on any schema change.
