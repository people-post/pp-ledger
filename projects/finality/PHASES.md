# Finality — phases

Ordering only; status lives in [CURRENT_STATE.md](CURRENT_STATE.md). Design: [DESIGN.md](DESIGN.md).

- [x] **fn0** Design: a finality bound in the config, kept per block; rewinds on their own above the finalized height, deeper an operator's emergency; a verifying gateway in pp-http (this folder)
- [x] **fn1** The bound in the chain: `finalitySeconds` (config, init-config, validation 1 h – 30 days, a new genesis meta version); a block's finality time and the node's finalized height; `rewind::schedule` on the finalized height instead of seven days; `STATUS` `finalizedHeight`, `finalitySeconds`; `RewindReport.crossedFinality`; tests: a raised bound reopens nothing, a lowered one is prefix-closed, a rewind below the finalized height held for approval
- [x] **fn2** The gateway: pp-http `/v1/` — pinned genesis, authority replay, verified tips and blocks, held certificates and evidence; watched accounts proven when touched, balances by height in its data directory, dropped above a rewind; events; localhost, optional token; tests against a local network (a deposit seen at tip then final; a takeover's rewind reported)
- [x] **fn3** Docs: WIRE_SCHEMA (config, STATUS), BEACON_AUTHORITY § Rewind, a contract for the gateway's API, CONFIGURATION, SETUP (running it beside a service)
- [x] **fn4** Finality in the header (FN007, security first): `Block.finalAt` (block version 8), set at seal and checked with the state root; the finalized height from headers (node and gateway); the bound history and the gateway's cross-check gone; tests: a block with another `finalAt` refused, the gateway's finality from headers alone
- [x] **fn5** Services on their own relay (FN008): the gateway removed; pp-http `/api/chain/` (status, blocks as transfers, balances); SERVICE_API.md; the takeover smoke reads the feed
- [x] **fn6** Finality for a client (FN009): `verify::finalUnderTip`, from the headers under a checked signed tip; SERVICE_API names it
- [x] **fn7** Design: the beacon names the final block with each tip (FN010); a mismatch at a relay; a relay serving none
- [x] **fn8** Build FN010: `SignedFinal`, the beacon signs and stores it, `STATUS.signedFinal`, relays check and pass it, `verify::finalOfTip`, `STATUS.finalFault`, `HEALTH.finalFault` and `pp_ledger_final_fault`; BEACON_AUTHORITY, NODE_METRICS, WIRE_SCHEMA, LEDGER_TOPOLOGY; tests across beacon, relay and client
- [x] **fn9** Build FN011: default `heartbeatSlots` about 5 minutes in `defaultConfig` and the beacon's `--init`; WIRE_SCHEMA § Empty heartbeat blocks; a test that a quiet test chain turns a payment final for a checking client within the bound plus a heartbeat
