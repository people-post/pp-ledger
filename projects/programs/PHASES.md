# Programs — phases

Ordering only; status lives in [CURRENT_STATE.md](CURRENT_STATE.md). Design: [PROGRAMS.md](../../docs/contracts/PROGRAMS.md).

- [x] **pg0** Design: program accounts, two transactions, host functions, effects, rent, the shared formats, the four
  programs (this folder)
- [x] **pg1** The slot: the program account in the attachment, `T_PROGRAM_CREATE`, `T_PROGRAM_CALL` with `outcome` and
  `effects`, host functions, chained calls, Full recompute and warm-up apply, ranged writes within `capacity`, pledges
  (`pledgedTo`; dropped since, [PG048](DECISIONS.md#pg048--cover-by-pledges-is-dropped)), renewal above `held` and `onEnd`; no program switched on; unit tests with a test-only program
- [x] **pg2** The shared formats (statement, the leaf kinds, plain and sum trees) and the series, with `lastSequence`,
  its cover check (over pledges then; by a vault since PG048), late commitments within `grace` for the late fee, and the final commitment
- [x] **pg3** Bond, challenge (`included` and `holds`) and distribution: the three faults read at the finalized slot
  (from headers), the answer window and the commitments a challenge carries, slash (shards by subtree), release after
  the final commitment, claim (from an account holding the key, or with the key)
- [x] **pg4** Operation files and pp-client: a command for every operator task (create a series and commit, lock and
  release a bond, challenge and answer, fund a pot, claim either way), the proofs; L1 smoke (commit, challenge and
  answer, slash, claims; a miss, an unanswered challenge and a release wait for finality, so the chain tests cover
  them: [PG032](DECISIONS.md#pg032--the-l1-smoke-covers-what-fits-in-real-time)). An app's path beside them is the
  app's own
- [x] **pg5** Owners, holds and settlement, for every bond ([PG033](DECISIONS.md#pg033--no-leaf-is-lowered-without-its-owner),
  [PG034](DECISIONS.md#pg034--a-hold-leaf-has-two-owners),
  [PG036](DECISIONS.md#pg036--a-balance-is-held-to-in-every-later-period),
  [PG038](DECISIONS.md#pg038--a-slash-settles-on-a-commitment-its-owners-had-time-to-check),
  [PG039](DECISIONS.md#pg039--each-owned-leaf-lists-the-credits-of-its-period),
  [PG040](DECISIONS.md#pg040--a-debit-statement-names-the-authorization-it-applied),
  [PG041](DECISIONS.md#pg041--a-leafs-salt-comes-from-a-chain-state-only-its-owner-reveals)): `debited` and `lastAuth` in
  leaf statements and owned leaves and its equivocation, the owner's authorization and the credit purpose, each owned
  leaf's credit list with its sum rule and floor (in the owner's test and as faults), the `credited` challenge with the payee's consent and its delegation, `holds` answers that need them, the
  chain of states and salts and target periods, the hold leaf and its claim; the bond and challenge rebuilt for PG038:
  the bond's `checkWindow`, a slash that pays the prover's share at once and settles later (`settle`, the last good
  commitment from timely challenges), timely and late challenges, the share to an unanswered challenge's opener, the
  network's `proverShareMax` (no late set-aside, PG044); pp-client commands and the
  chain tests for all of it
- [x] **pg6** The vault ([PG035](DECISIONS.md#pg035--a-vault-holds-money-that-leaves-only-as-its-owners-ask),
  joined to the series and the bond as [PG047](DECISIONS.md#pg047--the-vault-joins-the-series-and-the-bond-as-built-and--96-is-amended) says):
  the series and bond naming the vault and made series, vault, bond; rent through the release; deposits (numbered,
  counted by each commitment, checked by `credited`), withdrawals and returns covered by a period, payouts gated by
  commitment, check window, standing and the bond's timely challenges counted by period, redirects; the series' cover
  by a vault; `drain` from `settle`, refunds and close; pp-client commands; a chain test of a deposit credited,
  withdrawn and paid; the L1 smoke gains a vault, a deposit and a return (a withdrawal waits for a commitment and a
  payment for a check window: the chain tests')
- [x] **pg7** Docs: the design checked against the code and promoted to
  [docs/contracts/PROGRAMS.md](../../docs/contracts/PROGRAMS.md), the bytes in WIRE_SCHEMA § Programs. Then cover
  by pledges dropped ([PG048](DECISIONS.md#pg048--cover-by-pledges-is-dropped)): a series' cover is its vault, and
  the wallet's `pledgedTo` and the config's `maxPledges` stay, reserved, until a rule epoch
- [ ] **pg8** Switching on, per network: a `lib-v*` release with the rules, the hosts running the network's nodes take
  it and release to them, then a `T_CONFIG` switches the first program on at an epoch. Until then, types 24 and 25
  are refused, so nodes on mixed versions never fork. **No program is switched on, on any network people use, before pg5
  and pg6 are built** (the L1 smoke's throwaway chain switches them on to test them): the four built in pg2–pg3 predate PG033–PG041 (a holder could prove its own equivocation right after a
  commitment and be settled over it; a prover's share could be the whole bond), so they are never switched on alone
