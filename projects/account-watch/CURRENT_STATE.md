# Current state — account watch

| Capability | Status | Notes |
|------------|--------|-------|
| Design (aw0) | Accepted (Hongwei, 2026-12-16; AW004 2026-12-17; AW005 2026-12-29) | [DESIGN.md](DESIGN.md), AW001–AW005 |
| The read, the route, the shell paths (aw1) | Done (lib-v4.1.0) | `TX_TO_ACCOUNT` (`Chain::transfersTo`, `Client::fetchTransfersTo`); pp-http `/api/chain/accounts/{id}/transfers`; `op transfer --meta`, `pp-client transfers-to`. Tests: the chain's (`TransfersToAnAccountComeFromFinalBlocks`), L-SMOKE-WATCH |
| The tail past the final height (aw2) | Built, in review | AW004: `TX_TO_ACCOUNT` version 2 (`throughTip`, each transfer's `finalAt`); pp-http `throughTip=1` (`finalAt`, `final`); `pp-client transfers-to --through-tip`. Tests: the chain's (`TransfersThroughTheTipCarryWhenEachIsFinal`: the final times, a dropped block as `rewound` and gone from the tail, version 1 unchanged), the client's (`test_transfers_to`: both versions on the wire, version 1 sent unless the tail is asked for) |
| The transfers from the account (aw3) | Built, in review | AW005: `TX_TO_ACCOUNT` version 3 (`alsoFrom`, `transfersFrom`); `verify::transfersFrom`, `verify::checkTransferFrom`; pp-http `alsoFrom=1`; `pp-client transfers-to --also-from`. Tests: the chain's (`TransfersFromAnAccountComeBesideThoseToIt`), the client's (`test_transfers_to`: version 3 on the wire, sent only with `alsoFrom`), the checked reads' (`ATransferFromAnAccountIsCheckedAsOneToItIs`) |

## Known limits

- **A node started from a checkpoint names no genesis** (`genesisHash` empty, `null` on the route), so a reader follows
  nothing from it. Relays always start at genesis, so every relay serves the read; a miner started from a checkpoint
  does not. Its `networkAnchor.genesisHash` pin is not served instead: the miner checks the authority it reaches from
  that genesis, not that its blocks hash back to it.
- **Program calls are not listed.** Programs are off on every network so far; when one switches them on, its calls
  move balances too and this read does not list them yet.
