# Programs — phases

Ordering only; status lives in [CURRENT_STATE.md](CURRENT_STATE.md). Design: [DESIGN.md](DESIGN.md).

- [ ] **pg0** Design: program accounts, two transactions, host functions, effects, rent, the shared formats, the four
  programs (this folder)
- [ ] **pg1** The slot: the program account in the attachment, `T_PROGRAM_CREATE`, `T_PROGRAM_CALL` with `outcome` and
  `effects`, host functions, chained calls, Full recompute and warm-up apply, renewal above `held` and `onEnd`; no
  program switched on; unit tests with a test-only program
- [ ] **pg2** The shared formats (statement, leaf, plain and sum trees) and the series, with its cover check
- [ ] **pg3** Bond, challenge and distribution: the three faults, slash (shards by subtree), release, claim (from an
  account holding the key, or with the key)
- [ ] **pg4** Operation files and pp-client: create, call, the proofs and claims; L1 smoke (commit, miss, challenge
  unanswered, slash, claims)
- [ ] **pg5** Docs: WIRE_SCHEMA sections, this project closed into `docs/contracts/`
