# Programs — design

The design is built and lives in [docs/contracts/PROGRAMS.md](../../docs/contracts/PROGRAMS.md), with the bytes in
[WIRE_SCHEMA § Programs](../../docs/contracts/WIRE_SCHEMA.md#programs-records-24-and-25): those are the rules, and
where a decision here and they differ, they are right. This folder keeps why ([DECISIONS.md](DECISIONS.md), PG001–PG047),
what is left ([CURRENT_STATE.md](CURRENT_STATE.md), [PHASES.md](PHASES.md): switching on, per network) and the
review history below. Accepted (Hongwei, 2026-12-13); built in pg1–pg6.

## Settled in review

Hongwei, 2026-12-13:

1. `held` is native only; other tokens later, at a rule epoch
   ([PG008](DECISIONS.md#pg008--program-accounts-pay-rent-on-what-they-dont-hold)).
2. Built-in programs take `[2¹⁶, 2²⁰)` ([PG003](DECISIONS.md#pg003--program-ids-share-the-account-id-space)).
3. Program storage pays the same size fee as any attachment, with no separate coefficient (PG008).
4. Storage writes are ranges, and a call doesn't move the account's full record
   ([PG015](DECISIONS.md#pg015--storage-is-written-in-ranges-a-call-doesnt-move-the-full-record)); a large
   distribution is sharded by subtree
   ([PG016](DECISIONS.md#pg016--a-large-distribution-is-sharded-by-subtree-when-it-is-made)); claims come from an
   account holding the key or carry the key
   ([PG017](DECISIONS.md#pg017--a-claimable-leaf-binds-a-key-claims-from-an-account-or-with-the-key)).

Amended, Hongwei, 2026-12-13, from a first user's formats:

5. A statement's period comes from the commitments' `lastSequence`, never the challenger
   ([PG018](DECISIONS.md#pg018--a-statements-period-comes-from-the-commitments)).
6. The ledger fixes the leaf kinds and keeps them apart by a prefix
   ([PG019](DECISIONS.md#pg019--the-ledger-defines-the-leaf-kinds-and-keeps-them-apart)).
7. A statement can name a leaf, and a `holds` challenge holds its signer to it
   ([PG020](DECISIONS.md#pg020--a-statement-can-name-a-leaf-and-be-held-to-it)).
8. Cover is pledged by the accounts that give it
   ([PG021](DECISIONS.md#pg021--cover-is-pledged-by-the-accounts-that-give-it); superseded 2026-12-21 by
   [PG048](DECISIONS.md#pg048--cover-by-pledges-is-dropped): a series' cover is its vault).

Settled while building the slot (pg1), 2026-12-13; items 9–11 accepted by Hongwei the same day:

9. The leader fills a call's `outcome` and `effects`; the signer signs the call without them
   ([PG022](DECISIONS.md#pg022--the-leader-fills-a-calls-outcome-and-effects)).
10. A pledge is recorded on both sides, so an id taken anew inherits none
    ([PG021](DECISIONS.md#pg021--cover-is-pledged-by-the-accounts-that-give-it), amended; dropped with it by PG048).
11. A call can pay native tokens into the account it calls
    ([PG023](DECISIONS.md#pg023--a-call-can-pay-into-the-account-it-calls)).

Amended, Hongwei, 2026-12-13: time to react before a slash.

12. A series may commit late within its `grace`, for a fee by the time late that the call brings; past it the missed
    commitment is a fault, provable once that limit is final
    ([PG024](DECISIONS.md#pg024--a-series-may-commit-late-within-a-grace-for-a-fee)).
13. A series ends with a final commitment, and its bond is released only after it
    ([PG025](DECISIONS.md#pg025--a-series-ends-with-a-final-commitment-a-bond-is-released-after-it)).
14. A challenge's answer window is 72 hours whatever the period, with no late answer, and a challenge carries the
    commitments it is judged by
    ([PG026](DECISIONS.md#pg026--a-challenge-has-one-window-and-carries-its-commitments)).
