# Current state — account watch

| Capability | Status | Notes |
|------------|--------|-------|
| Design (aw0) | Proposed | [DESIGN.md](DESIGN.md), AW001–AW003 |
| The read, the route, the shell paths (aw1) | Built, in review | `TX_TO_ACCOUNT` (`Chain::transfersTo`, `Client::fetchTransfersTo`); pp-http `/api/chain/accounts/{id}/transfers` and `meta` in `/api/chain/blocks`; `op transfer --meta`, `pp-client transfers-to`. Tests: the chain's (`TransfersToAnAccountComeFromFinalBlocks`), L-SMOKE-WATCH |
