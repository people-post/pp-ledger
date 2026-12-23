# Current state — test chain

| Capability | Status | Notes |
|------------|--------|-------|
| Design (tk0) | Accepted (2026-12-23): the go to build it Hongwei's; the text settled in review | [DESIGN.md](DESIGN.md), TK001–TK007 |
| The test chain (tk1) | Done (#251, lib-v7.1.0) | `pp::ledger_test_chain` (`include/ledger/test_chain/TestChain.h`); `Server::serveNow`; the beacon on its slots' clock. Tests: `test_test_chain` (accounts and programs at the start; a transfer in a block, final once the clock passes its bound; nothing moves by itself; the chain's clock and network id; two runs count the same from genesis; a long move across epochs); `test_beacon_server` (`serveNow` refuses once the server was run) |
| A beacon key change (tk2) | Built, in review | `TestChain::rotateBeacon()` (the next generation's certificate committed in a block, the key staged at the beacon, which restarts), `certifyNextBeacon(cutover)` (one held out of band, sent nowhere), `beaconKeys()`, `signTip(key, height)`, `signFinal(key, statement)`, `serveFinal(statement)`. Tests: `test_beacon_key_change` (a rotation moves the tip to the new key; a full proof refuses the old key above it, a proof that stops below the certificate takes it; the certifying block itself signed by the new key; a wrong final statement signed by the key in force and served in `STATUS`, well formed for `finalOfTip`, refused by the named block's hash; a second rotation; a takeover's certificate held out of band refuses the key in force above its cutover and not at it; a rotation's, out of band, bounds nothing) |

## Known limits

- **One beacon, one miner.** No relays, sync, several miners, rewinds or transport ([TK006](DECISIONS.md#tk006--what-it-shows-and-what-stays-with-a-network-run)).
- **Admin calls: the beacon key only.** The admin keys sign a beacon certificate a test asks for (tk2); a test makes no
  config update of its own yet. One would be a new call in a minor version, when a consumer needs it.
