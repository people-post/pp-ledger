# Current state — account watch

| Capability | Status | Notes |
|------------|--------|-------|
| Design (aw0) | Accepted (Hongwei, 2026-12-16) | [DESIGN.md](DESIGN.md), AW001–AW003 |
| The read, the route, the shell paths (aw1) | Built, in review | `TX_TO_ACCOUNT` (`Chain::transfersTo`, `Client::fetchTransfersTo`); pp-http `/api/chain/accounts/{id}/transfers`; `op transfer --meta`, `pp-client transfers-to`. Tests: the chain's (`TransfersToAnAccountComeFromFinalBlocks`), L-SMOKE-WATCH |

## Known limits

- **A node started from a checkpoint names no genesis** (`genesisHash` empty, `null` on the route), so a reader follows
  nothing from it. Relays always start at genesis, so every relay serves the read; a miner started from a checkpoint
  does not. Its `networkAnchor.genesisHash` pin is not served instead: the miner checks the authority it reaches from
  that genesis, not that its blocks hash back to it.
- **Program calls are not listed.** Programs are off on every network so far; when one switches them on, its calls
  move balances too and this read does not list them yet.
