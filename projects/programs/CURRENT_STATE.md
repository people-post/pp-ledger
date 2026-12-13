# Current state — programs

**As of:** 2026-12-13

| Capability | Status | Notes |
|------------|--------|-------|
| Design (pg0) | Accepted (Hongwei, 2026-12-13) | [DESIGN.md](DESIGN.md); PG001–PG021: program accounts and two transactions, host functions, chained calls, nothing running by itself, effects in the record (storage written in ranges), rent on what isn't held, two shared formats, four generic programs (series, bond, challenge, distribution; large distributions sharded by subtree, claims from an account holding the key or with the key; statement periods from `lastSequence`, the ledger's leaf kinds, statements that name a leaf and `holds` challenges, pledged cover). Replaces LS004's seven types ([ledger-services](../ledger-services/DECISIONS.md#ls004--bonds-and-slashing-for-services)). Open questions settled in review on 2026-12-13 ([DESIGN § 13](DESIGN.md#13-settled-in-review)) |
| Everything else | Not started | Next: pg1, the slot; order in [PHASES.md](PHASES.md) |
