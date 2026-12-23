# Current state — test chain

| Capability | Status | Notes |
|------------|--------|-------|
| Design (tk0) | Accepted (2026-12-23): the go to build it Hongwei's; the text settled in review | [DESIGN.md](DESIGN.md), TK001–TK007 |
| The test chain (tk1) | Built, in review | `pp::ledger_test_chain` (`include/ledger/test_chain/TestChain.h`); `Server::serveNow`; the beacon on its slots' clock. Tests: `test_test_chain` (accounts and programs at the start; a transfer in a block, final once the clock passes its bound; nothing moves by itself; the chain's clock and network id; two runs count the same from genesis; a long move across epochs); `test_beacon_server` (`serveNow` refuses once the server was run) |

## Known limits

- **One beacon, one miner.** No relays, sync, several miners, rewinds or transport ([TK006](DECISIONS.md#tk006--what-it-shows-and-what-stays-with-a-network-run)).
- **No admin calls.** The admin keys stay inside: a test makes no config update of its own yet. One would be a new call
  in a minor version, when a consumer needs it.
