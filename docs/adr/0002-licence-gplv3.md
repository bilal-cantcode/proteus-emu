# ADR 0002 — The project is licensed GPLv3

Status: accepted (2026-12-29)

## Context

JUCE 8 is dual-licensed: **AGPLv3**, or a paid commercial licence per developer per year. (Corrected
2027-01-01: this said GPLv3, which was JUCE 7.) GPLv3 section 13 allows our GPLv3 code to be combined with
AGPLv3 code, so the licence of this repository stands; a built plugin is then also under AGPLv3's
terms for the JUCE part. Selling a closed version needs the commercial JUCE licence.
The choice decides what this project can ever become, and it was deliberately left open while the
engine was built so it would not be made by accident.

## Decision

**GPLv3.** The repository ships the full text in `LICENSE`, fetched verbatim from gnu.org.

## Consequences

Good:
- No JUCE licence cost, now or later.
- GPL-licensed code becomes available to us. That matters concretely: Surge XT is GPLv3, so its
  voice architecture and modulation matrix are legitimate reference, and code may be reused if we
  keep its headers and record it.
- An open-source emulator is a better fit for a project built on community reverse engineering
  than a closed one would be.

Costs, accepted:
- **This can never be sold as closed source.** Any distributed binary carries the obligation to
  offer corresponding source. Relicensing later needs every contributor's agreement, which in
  practice means it does not happen.
- Permissively licensed code (BSD/MIT, e.g. sfizz) can still be used, but once combined here the
  combined work is GPLv3.

## Rules this creates

1. If code is **taken** rather than learned from, keep its licence headers intact and record it in
   a `NOTICE` file with the source and its licence. No quiet absorption — a GPL project with
   unattributed third-party code is the one way to make this licence a liability instead of an
   asset.
2. Reading a GPL project for its design and writing our own is not derivation and needs no notice.
   Copying its code is, and does.
3. This remains a clean-room emulator. The licence changes what *source* we may reuse; it changes
   nothing about E-MU's data, which is never redistributed here in any form.
