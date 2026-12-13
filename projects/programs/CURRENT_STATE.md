# Current state — programs

**As of:** 2026-12-13

| Capability | Status | Notes |
|------------|--------|-------|
| Design (pg0) | Accepted (Hongwei, 2026-12-13) | [DESIGN.md](DESIGN.md); PG001–PG021: program accounts and two transactions, host functions, chained calls, nothing running by itself, effects in the record (storage written in ranges), rent on what isn't held, two shared formats, four generic programs (series, bond, challenge, distribution; large distributions sharded by subtree, claims from an account holding the key or with the key; statement periods from `lastSequence`, the ledger's leaf kinds, statements that name a leaf and `holds` challenges, pledged cover). Replaces LS004's seven types ([ledger-services](../ledger-services/DECISIONS.md#ls004--bonds-and-slashing-for-services)). Open questions settled in review on 2026-12-13 ([DESIGN § 13](DESIGN.md#13-settled-in-review)) |
| The slot (pg1) | Built, no program on | The program account, types 24 and 25, the host functions behind `program::Host`, chained calls, effects (the leader fills them, Full recomputes, warm-up applies), pledges, rent above `held`, `onEnd`. Formats bumped (a new network: account 6, genesis meta 16, block 11, snapshot 5). Tested with a program that exists only in tests; `Registry::builtIn()` is empty and no network's config switches a program on. Settled while building and accepted (Hongwei, 2026-12-13): [PG022](DECISIONS.md#pg022--the-leader-fills-a-calls-outcome-and-effects), [PG023](DECISIONS.md#pg023--a-call-can-pay-into-the-account-it-calls), the two-sided pledge ([PG021](DECISIONS.md#pg021--cover-is-pledged-by-the-accounts-that-give-it)) |
| Everything else | Not started | Next: pg2, the shared formats and the series; order in [PHASES.md](PHASES.md) |
