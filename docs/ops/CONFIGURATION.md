# Configuration reference

The one place that lists every config field. Each file is JSON in the role's
work directory (`-d <dir>`). Omitted optional fields take the defaults below;
anything not listed here is fixed in code. Every `config.json` field a deployment sets, and the
command-line options, can come from the environment instead ([Environment](#environment)).

| File | Role | Read when |
|------|------|-----------|
| `init-config.json` | beacon | `pp-beacon --init --genesis-key …` or `--plan-genesis` only (genesis); a missing file is written as a template. `--init` refuses a work directory whose `data/` already holds a chain (`--force` replaces it, destroying it); a failed `--init` leaves no `data/` behind |
| `config.json` | beacon, relay, miner | every start, optional when the environment sets what the role needs ([Environment](#environment)). With neither, the beacon runs on its defaults (nothing is written); the relay and miner write a template (upstream, account id, keys cannot be guessed) and stop |
| `keys/amp-identity.txt` | beacon, relay, miner | every start; created on first start by the beacon and relays (a miner only reads one it is given) — unless `PP_LEDGER_IDENTITY_KEY` sets the identity |
| `keys/beacon-signing.key`, `.pub` | beacon | `--init`; created when absent (or pre-generated with `pp-client keygen -o keys/beacon-signing`). Every start: both must be present |
| `keys/beacon-signing.next.key`, `.pub` | beacon | Optional, every start: a key staged for a rotation ([Identity keys](#identity-keys)) |
| `keys/beacon-seed.secret` | beacon | `--init` / `--plan-genesis`; created (hex, 0600) when absent, never overwritten. The seed chain secret behind the certificate's anchor ([BEACON_AUTHORITY.md § Seed chain](../contracts/BEACON_AUTHORITY.md#seed-chain)); back it up with the signing key |
| `keys/beacon-seed.next.secret` | beacon | Optional: the secret of a promoted generation's seed chain (`pp-client beacon-seed-keygen -o`); the beacon uses whichever file matches the certificate in force |
| `data/signed-tip.dat` | beacon | every start; rewritten with each block. Not config: the latest signed tip ([BEACON_AUTHORITY.md § Signed tip](../contracts/BEACON_AUTHORITY.md#signed-tip)). Keep it with the ledger; do not delete or copy it between beacons |
| `data/rewind.dat`, `data/rewound.dat` | beacon, relay, miner | Not config: a rewind ordered before a restart (applied and removed at the next start) and the last one applied ([LEDGER_STORAGE.md § Node state files](../contracts/LEDGER_STORAGE.md#node-state-files)). Do not edit |
| `data/beacon-cert.dat` | beacon, relay, miner | every start, when present. Not config: the highest beacon certificate seen out of band, not on chain yet ([BEACON_AUTHORITY.md § Certificates out of band](../contracts/BEACON_AUTHORITY.md#certificates-out-of-band)); removed once the chain commits it. Deleting it makes the node forget a cutover it enforces |
| `data/generation-tip.dat` | beacon, relay, miner | every start, when present. Not config: the lowest tip verified of the highest beacon generation known; for a certificate held out of band, the bound on the older generations ([BEACON_AUTHORITY.md § Certificates out of band](../contracts/BEACON_AUTHORITY.md#certificates-out-of-band)). Deleting it makes the node forget the bound until it reads a tip of that generation again |
| `data/equivocation.dat` | beacon, relay, miner | every start, when present. Not config: equivocation evidence the node halts on ([BEACON_AUTHORITY.md § Equivocation halt](../contracts/BEACON_AUTHORITY.md#equivocation-halt)); removed once a later generation is certified. Deleting it makes the node forget evidence it halts on (its upstreams may serve it again) |

## Environment

Variables override the matching `config.json` field (the file may be absent) and pass the same
checks. A secret marked `[_FILE]` can instead be given as a file path in `NAME_FILE` (Docker /
Kubernetes secrets); setting both is an error. Lists take commas or newlines.

| Variable | Role | Sets |
|----------|------|------|
| `PP_LEDGER_WORK_DIR` | beacon, relay, miner | `-d` |
| `PP_LEDGER_LOG_LEVEL` | all, pp-http | `--log-level`: `debug`, `info` (default), `warning`, `error` (`--debug` = `debug`) |
| `PP_LEDGER_LOG_FILE` | beacon, relay, miner | `--log-file`: also log to this file (relative: to the work directory); `none`: stderr only, for a container's log driver. Default `<role>.log` in the work directory |
| `PP_LEDGER_PORT` | beacon, relay, miner | `port` |
| `PP_LEDGER_ALLOWED_PEERS` | beacon, relay, miner | `allowedPeers` (list) |
| `PP_LEDGER_MAX_LINKS`, `PP_LEDGER_HANDSHAKE_BACKLOG` | beacon, relay, miner | `maxLinks`, `handshakeBacklog` |
| `PP_LEDGER_UDP_BUFFER_BYTES` | beacon, relay, miner | `udpBufferBytes` |
| `PP_LEDGER_AMP_PER_SOURCE`, `PP_LEDGER_AMP_MAX_SOURCES`, `PP_LEDGER_AMP_PER_ASSOCIATION`, `PP_LEDGER_AMP_OPENS`, `PP_LEDGER_AMP_MIN_REKEY_INTERVAL_MS` | beacon, relay, miner | `ampBudgets.perSource`, `.maxSources`, `.perAssociation`, `.opens`, `.minRekeyIntervalMs` |
| `PP_LEDGER_UPSTREAMS` | relay, miner | `beacons` (list of upstream multiaddrs) |
| `PP_LEDGER_NETWORK_ID`, `PP_LEDGER_GENESIS_HASH`, `PP_LEDGER_TRUSTED_CHECKPOINT`, `PP_LEDGER_PREDECESSOR_DIR` | relay, miner | `networkAnchor.networkId`, `.genesisHash`, `.trustedCheckpointId`, `.predecessorDir` |
| `PP_MINER_ID` | miner | `minerId` |
| `PP_MINER_KEYS` `[_FILE]` | miner | `keys` (list: hex keys or key file paths) |
| `PP_GENESIS_KEY_FILES` | beacon `--init` | `--genesis-key` (list of key files; keeps keys out of argv) |
| `PP_LEDGER_IDENTITY_KEY` `[_FILE]` | beacon, relay, miner | the network identity (hex private key) instead of `keys/amp-identity.txt`: a stable peer id, nothing written |
| `PP_BEACON_SIGNING_KEY` `[_FILE]` | beacon (`--init` and every start) | the beacon signing key (hex private key) instead of `keys/beacon-signing.key` / `.pub`; its public key is derived. Nothing is written |
| `PP_BEACON_SIGNING_NEXT_KEY` `[_FILE]` | beacon | a key staged for a rotation, instead of `keys/beacon-signing.next.*` |
| `PP_HTTP_PORT`, `PP_HTTP_BIND`, `PP_HTTP_CORS_ORIGIN`, `PP_HTTP_BEACON`, `PP_HTTP_MINER` | pp-http | `--port`, `--bind`, `--cors-origin`, `--beacon`, `--miner` |
| `PP_HTTP_METRICS_TARGETS` | pp-http | `--metrics-target` (list of `NAME=MULTIADDR`: more nodes on `/metrics`) |
| `PP_HTTP_METRICS_ONLY` | pp-http | `--metrics-only`: serve only `/metrics` for the `--metrics-target` nodes, no `--beacon` or `--miner` (a per-host exporter, [NODE_METRICS.md § Per-host exporter](../contracts/NODE_METRICS.md#per-host-exporter)) |

A command-line option given explicitly wins over its variable. Peer ids can be worked out before
anything starts: `pp-client peer-id <key>` prints the peer id and public key of a private key (hex
or a key file), so upstream multiaddrs can be written ahead. For example, a relay with no files:

```bash
PP_LEDGER_WORK_DIR=/data PP_LEDGER_UPSTREAMS=/ip4/10.0.0.1/udp/8517/adp/2/p2p/<beacon peer id> \
  PP_LEDGER_LOG_LEVEL=info pp-relay
```

## Health and metrics

Nodes have no HTTP server (no HTTP library is linked into them; [SERVER.md](../architecture/SERVER.md#rpc-requests)).
Health is a ledger RPC, `HEALTH`, which every node answers to any peer at once, from a snapshot its
server thread publishes about once a second: it never waits in the request queue, and is not subject
to `allowedPeers` (it tells a caller only what `STATUS` does, plus readiness). HTTP is pp-http's job.

| Field | Meaning |
|-------|---------|
| `role`, `peerId`, `networkId` | Identity |
| `ready`, `notReady` | Ready to serve, else why not: `starting`, `not synced from the upstream`, `N blocks behind the upstream`, `halted on equivocation evidence`, `stood down…`. Beacon: running, not stood down or halted. Relay: synced and at most 3 blocks behind its upstream's signed tip. Miner: synced |
| `reportAgeMs` | Since the server thread published. Live: under 30 s (`NodeHealth::live()`); a stuck server thread shows here |
| `nextBlockId`, `upstreamNextBlockId`, `lastSyncAgeSeconds`, `signedTipHeight`, `generation`, `halted`, `recoveryPending`, `standingDown`, `requestQueueDepth` | Chain and node state, for metrics |
| `finalFault` | Relay: the beacon generation whose final block statements it withdrew ([BEACON_AUTHORITY.md § Signed final block](../contracts/BEACON_AUTHORITY.md#signed-final-block)); absent when none. Blocks flow on: keep `data/final-fault.dat` and report it to whoever holds the key |
| `requests` (per type: `served`, `waitMs`, `serviceMs`), `requestsBusy`, `requestsRefused`, `requestsExpired` | Load, counted from the node's start: each request once — served (queue wait and handler time summed), busy (queue full), refused unserved (too large, peer not allowed, malformed, unsupported, wrong direction) or expired (its client had given up) |
| `loopTurnsSlow`, `loopTurnMaxMs`, `rssBytes` | Run-loop turns over a second (a slow handler or duty delays the node's own work), the longest turn of the last 10–20 s, resident memory (Linux) |
| `links`, `minerPeers` | Peer links held (at most `maxLinks`); peers that registered a miner through the node in the last 10 minutes (trusted: their requests go first) |
| `udpReceiveBufferBytes`, `udpReceiveDrops` | The UDP socket's receive buffer as the OS granted it ([`udpBufferBytes`](#udpbufferbytes-any-role)), and the datagrams the OS dropped for want of room since the start (Linux): any growth under load means the buffer is too small |
| `blocksSealed`, `blocksCommitted`, `blocksAbandoned`, `lastSealDelayMs` | Miner: blocks it produced, committed on the beacon's signed tip, taken by no upstream; how long after its slot ended it sealed the last |
| `version`, `commit`, `tag` | What the node runs ([NODE_METRICS.md § Build identity](../contracts/NODE_METRICS.md#build-identity)) |
| `startTimeSeconds`, `cpuMs`, `threads`, `openFds` | Its process: start (Unix seconds), CPU time, threads, open file descriptors (where the platform tells) |
| `ampTxDatagrams`, `ampTxBytes`, `ampRxDatagrams`, `ampRxBytes`, `ampRxRejected`, `ampReliableSent`, `ampRetransmits`, `ampReliableLost`, `ampRttSamples`, `ampRttSumMs` | Its Amp transport from the start: datagrams and bytes each way, datagrams rejected, reliable packets sent, retransmitted and lost, round trips measured and their sum |
| `txPoolRecords`, `txPoolBytes`, `txPoolOldestAgeSeconds`, `txPoolAdded`, `txPoolDuplicates`, `txPoolFull`, `txPoolSenderFull`, `txPoolExpired`, `txPoolIncluded`, `txPoolDropped` | Beacon: its transaction pool now, and what became of submitted transactions (`SenderFull`: its payer had its share pooled; `Dropped`: could no longer apply after a block) |

A node answers `HEALTH` from the moment it listens, before a relay or miner's startup sync: a node
still syncing is live but not ready. It writes its listen multiaddr (loopback for a wildcard bind)
to `<work dir>/listen.multiaddr`, so a probe on the same host or in the same container needs no
address:

| Tool | Use |
|------|-----|
| `pp-client --host-file <work dir>/listen.multiaddr health` | Prints the JSON; exit 0 when live. `--ready`: exit 0 only when also ready. The image's `HEALTHCHECK`; a Kubernetes `exec` liveness / readiness probe |
| pp-http `GET /api/beacon/health`, `GET /api/miner/health` | The JSON of its `--beacon` / `--miner`: `200` when the node answered (see `ready`), `502` when not |
| pp-http `GET /metrics` | Prometheus text for its `--beacon` (`node="beacon"`), `--miner` (`node="miner"`) and each `--metrics-target NAME=MULTIADDR` (`node="NAME"`), asked in parallel: every series and its rules in [NODE_METRICS.md](../contracts/NODE_METRICS.md) (`pp_ledger_*`: identity and build, readiness and sync, load, transport, process, the miner's blocks, the beacon's pool) |

Prometheus scrapes pp-http, not the nodes; one pp-http can watch a whole deployment with
`--metrics-target` (it needs no `allowedPeers` entry for `HEALTH`), or, as deployments do, one beside each node in
`--metrics-only` mode, scraped by that host's collector.

## `init-config.json` (beacon, genesis)

```json
{
  "networkId": "my-network",
  "systemAccounts": {
    "genesis":   {"publicKeys": ["<hex>", "<hex>", "<hex>"], "minSignatures": 2},
    "reserve":   {"publicKeys": ["<hex>"]},
    "registrar": {"publicKeys": ["<hex>"]},
    "fee":       {"publicKeys": ["<hex>"]},
    "recycle":   {"publicKeys": ["<hex>"]}
  },
  "recovery": {"publicKeys": ["<hex>", "<hex>", "<hex>"], "minSignatures": 2},
  "genesisMiners": [
    {"id": 1048576, "publicKeys": ["<hex ML-DSA-65 public key>"]}
  ]
}
```

```bash
pp-beacon -d beacon --init --genesis-key genesis1.key --genesis-key genesis2.key
```

**Keys: each holder makes its own** (`pp-client keygen -o <name>` writes
`<name>.key` and `<name>.pub`; with `--card-name "<whose, what for>" --role <role>` also `<name>.ppcard`, the key's
card signed by the key, for whoever builds the genesis: [§ Key cards](#key-cards)). The config holds public keys only; the beacon
never generates or stores an account's private key. `--genesis-key` (repeat
for M-of-N) signs the genesis block; the keys must be distinct genesis keys and
at least its `minSignatures`. To keep them off the beacon host, `--plan-genesis` writes block 0
as an operation file the holders sign offline, and `--init --genesis-op` writes the signed one
([OPERATION_FILE.md § Genesis](../contracts/OPERATION_FILE.md#genesis)).

**The genesis account is the admin key.** After genesis it only signs config
updates (`T_CONFIG`) and issues new supply to reserve (it may transfer to no
other account and creates no accounts), so it must be M-of-N from the start: at
least 3 keys and 2 signatures (the shape its renewals and updates are held to).
Keep its keys offline with different people; the beacon needs them only for
`--init --genesis-key` (never with an offline-signed genesis). A config update can replace the genesis keys (rotation, immediate);
its config applies at the next epoch boundary, one update at a time
([WIRE_SCHEMA.md](../contracts/WIRE_SCHEMA.md#config-updates)).

**The registrar creates issued accounts** (2²⁰ ≤ id < 2³⁰: token issuers,
operator accounts); no other account can. It starts empty and spends real
tokens that reserve sends it, so its balance bounds what it can create.

**Key custody: keep hot keys away from supply.** Creating user accounts
(id ≥ 2³⁰) needs no system key: any funded account signs its own `NEW_USER`
and pays the new account's balance and fee. Recommended tiers (the accounts'
powers are chain rules; the custody is a practice):

| Tier | Account | Signs | Keys |
|------|---------|-------|------|
| Admin | genesis | config (`T_CONFIG`), issuance to reserve, key rotation | cold, M-of-N |
| Treasury | reserve | occasional top-ups of the registrar and onboarding accounts | cold or warm, M-of-N |
| Registrar | registrar | every issued-range `NEW_USER` | warm, M-of-N |
| Onboarding | an ordinary user or issued account | every user-range `NEW_USER` | hot, small balance |

A leaked onboarding key loses at most that account's balance; stop refilling it
and create another. Run several (per region or service) with separate keys and
budgets rather than signing onboarding with reserve or genesis.

| Field | Default | Meaning |
|-------|---------|---------|
| `networkId` | **required** | This chain's name. Part of genesis: every signature and the epoch seed bind to it; offline signing (`pp-client sign-tx --network-id`) must name it |
| `systemAccounts` | **required** | `genesis`, `reserve`, `registrar`, `fee`, `recycle`: each `{publicKeys, minSignatures?}` (default: all keys must sign). Genesis: ≥ 3 keys, ≥ 2 signatures |
| `slotDuration` | 7 | Seconds per slot |
| `slotsPerEpoch` | 86400 | Slots per epoch |
| `heartbeatSlots` | about 5 minutes: `⌈300 / slotDuration⌉`, at most `slotsPerEpoch` (projects/finality FN011) | Empty block when the tip lags this many slots (0 = off; at most `slotsPerEpoch`) |
| `maxTransactionsPerBlock` | 10240 | Records a block may hold, renewals included (due renewals that do not fit wait) |
| `maxBlockBytes` | 4 MiB | Bytes a block may take, as stored and sent; at most 4 MiB (what the RPC carries) and room for the largest record: `maxCustomMetaSize` + 320 KiB ([WIRE_SCHEMA.md § Block size](../contracts/WIRE_SCHEMA.md#block-size)) |
| `maxCustomMetaSize` / `freeCustomMetaSize` | 1 MiB / 1024 | Account meta bytes allowed / free of fee |
| `minFeeCoefficients` | `[1, 1, 1]` | Fee = a + b·x + c·x², x = non-free meta KiB (rounded up) |
| `newAccountFee` | 0 | One-time fee every account creation after genesis pays on top of the above, to the fee account. `0` = none. Creation pays both up front: the meta-size fee (the same formula renewal charges) covers the account's first period, until renewal falls due about a year later; each renewal then pays for the next period |
| `checkpointMinBlocks` / `checkpointMinAgeSeconds` | 2²⁰ / 1 year | Renewal cut-off (accounts last written before it must renew) and checkpoint spacing: a checkpoint is the first block of an epoch at least `checkpointMinBlocks` after the previous one, whose block is more than `checkpointMinAgeSeconds` old ([BLOCK_PIPELINE.md](../architecture/BLOCK_PIPELINE.md#checkpoints-and-late-join)). Both read slot times, not a node's clock |
| `maxValidationTimespanSeconds` | 86400 | Widest allowed transaction validity window |
| `finalitySeconds` | 86400 | How old (in slot time) a block must be to be **final**: no node undoes it on its own, and services beside the chain (the bank) treat it as settled. 3600 to 2 592 000 (an hour to 30 days); changed by a config update, binding blocks committed under it only ([projects/finality](../../projects/finality/DESIGN.md)) |
| `maxIssuancePerEpoch` | 0 | Most native tokens genesis may issue to reserve per epoch (amount + fee, net of anything sent back to genesis). `0` = no issuance until a config update raises it — which itself takes effect only at the next epoch |
| `minerMinStake` | 0 | Native balance a miner needs to register (after its fee) and to be elected |
| `minerRegistrationFee` | 0 | Flat fee for `T_MINER_REGISTER` on top of the meta-size fee, to the fee account |
| `minerDueAfterSlots` | one day of slots (`⌈86400 / slotDuration⌉`) | A miner whose last block (or registration) is this many slots old is due: it must produce, an empty block if need be, in a slot it leads. `0` = never due; otherwise at least 12 hours of slots (`⌈43200 / slotDuration⌉`) |
| `minerMaxMissedSlots` | 3 | Slots a due miner may miss in a row before it is deregistered. `0` = never |
| `minerReregisterCooldownEpochs` | 0 | Epochs an automatically deregistered miner waits before registering again |
| `genesisMiners` | none | Miner accounts created at genesis (below), registered at block 0 |
| `recovery` | **required** | `{publicKeys, minSignatures?, delayEpochs?}`: the key set whose only power is replacing the admin (genesis account) keys, after `delayEpochs` (default: ~30 days of epochs). Keys are held apart and must not be admin keys. Fixed at genesis |

**Genesis miners.** System accounts (genesis, reserve, registrar, fee, recycle) never
lead slots, and only registered miners are elected, so a new chain needs miners from block 0.
Later miners register on chain with `pp-client -b --host <relay> miner-register <account> -f <fee>
-k <key>` (rules: [WIRE_SCHEMA.md § Miner registration and liveness](../contracts/WIRE_SCHEMA.md#miner-registration-and-liveness)). Each entry creates one:

- `id` — in the issued range `[1048576, 1073741824)` (2²⁰ ≤ id < 2³⁰)
- `publicKeys` — hex ML-DSA-65 public keys; the miner keeps the private keys
  (`pp-client keygen`)
- `minSignatures` — optional, default: all keys
- `stake` — optional initial balance taken from reserve; default an equal share
  of 10% of the supply among miners without an explicit stake
- `producerKey` — optional hex ML-DSA-65 public key, none of `publicKeys`: the miner's **producer
  key**, the one key its host signs blocks and sign-ins with, so the account's keys never reach it
  ([WIRE_SCHEMA.md § Miner producer keys](../contracts/WIRE_SCHEMA.md#miner-producer-keys)). A miner
  certifies or replaces one later with `pp-client -b --host <relay> miner-producer-key <account>
  --producer-key <key.pub> -f <fee> -k <account key>` (multi-signature: `pp-client op miner-producer-key`)

**Re-genesis** (`pp-beacon --init --import-state state.snap`, case 1; runbook
[RE_GENESIS.md](RE_GENESIS.md), rules [BEACON_AUTHORITY.md § Importing genesis](../contracts/BEACON_AUTHORITY.md#importing-genesis)):
`networkId` (new, not the snapshot's), `systemAccounts` (the new keys) and `recovery` are required
as above; `genesisMiners` is refused (miners come with the import). Every other field is the old
network's, from the snapshot, unless set here.

## Beacon `config.json`

```json
{ "port": 8517 }
```

| Field | Default | Meaning |
|-------|---------|---------|
| `port` | 8517 | UDP listen port |
| `allowedPeers` | anyone | Peer ids served (see below); typically the beacon's relays |

Moving the beacon to another host (all keys safe) is plain operations:
[MOVING_THE_BEACON.md](MOVING_THE_BEACON.md).

### Promoting a relay (case 2: the beacon key was stolen)

When the beacon's key is stolen, the admins certify a new key held on one of the maintainer's relays
([BEACON_AUTHORITY.md § Taking over](../contracts/BEACON_AUTHORITY.md#taking-over)):

1. On the chosen relay's host: `pp-client keygen -o <relay dir>/keys/beacon-signing` — the new
   beacon's key pair; send the `.pub` to the admins.
2. The admins: `pp-client -b --host <relay> mk-beacon-cert --network-id <id> --generation <N+1>
   --pubkey beacon-signing.pub --cutover <last trusted block> --dial-hint <gateway relay> -o cert.tx`,
   then `sign-tx` with enough admin keys. The gateways are relays that will follow the new beacon.
3. `pp-client -b --host <relay> submit-tx cert.tx` to the maintainer's relays (the chosen one too).
   Every node rewinds to the cutover and the old beacon stands down.
4. Stop the chosen relay and start `pp-beacon -d <relay dir> --promote`. It checks the directory and
   the host's clock, keeps `config.json` as `config.relay.json` and writes a beacon's (`port`,
   `allowedPeers` kept), and takes over. Later starts are plain `pp-beacon -d <relay dir>`.
5. Point the gateways at it (their `beacon` / `beacons`). The next slot leader commits the
   certificate; relays and miners follow the new generation through the gateways.

## Relay `config.json`

```json
{ "beacon": "/ip4/10.0.0.1/udp/8517/adp/2/p2p/<beacon peer id>" }
```

| Field | Default | Meaning |
|-------|---------|---------|
| `beacon` | **required** (or `beacons`) | Upstream multiaddr (the beacon or another relay), ending in `/p2p/<peer id>` |
| `beacons` | none | More upstream multiaddrs, after `beacon`; the relay follows the best of them (below) |
| `port` | 8519 | UDP listen port |
| `allowedPeers` | anyone | Peer ids served; typically the relay's miners and clients |
| `networkAnchor.networkId`, `.trustedCheckpointId` | none | An upstream serving another network, or a checkpoint below this one, is not followed (as for a miner) |
| `networkAnchor.genesisHash` | none | Hex hash of the genesis this relay syncs from (as `pp-client block 0` prints it); without it the relay takes genesis from its upstream on trust |
| `networkAnchor.predecessorDir` | none | After a re-genesis: this node's work directory on the old network (stopped). The new genesis must name block *H* of that ledger — same network, block hash and state root — or the node refuses to follow it, and refuses when that ledger does not hold *H* ([BEACON_AUTHORITY.md § Importing genesis](../contracts/BEACON_AUTHORITY.md#importing-genesis)). Checked when syncing block 0 and at every start |

## Miner `config.json`

```json
{
  "minerId": 1048576,
  "keys": ["key.txt"],
  "beacons": ["/ip4/10.0.0.2/udp/8519/adp/2/p2p/<relay peer id>"]
}
```

| Field | Default | Meaning |
|-------|---------|---------|
| `minerId` | **required** | The miner's account id (e.g. a genesis miner) |
| `keys` | **required** | Files with the hex private keys it signs with: its **producer key** alone once its account certified one ([WIRE_SCHEMA.md § Miner producer keys](../contracts/WIRE_SCHEMA.md#miner-producer-keys)), else the account's keys. The first is also the miner's network identity unless it is given one ([§ Identity keys](#identity-keys)). It signs with the held key of the producer key in force, else with every key; holding neither, it warns and produces nothing |
| `beacons` | **required** (or `beacon`) | Upstream multiaddrs (relays, or the beacon), each ending in `/p2p/<peer id>`; `beacon` (one) is read as for a relay |
| `port` | 8518 | UDP listen port (miners only dial out; nothing needs to reach it) |
| `networkAnchor` | none | Optional pins checked against upstreams: `{"networkId", "genesisHash", "trustedCheckpointId", "predecessorDir"}` (`predecessorDir`: as for a relay above; a miner fetches block 0 to check it, even when starting at a checkpoint). `genesisHash` is the hex block hash (as `pp-client block 0` prints it, `0x` optional). With it, a fresh miner starting at a checkpoint replays the upstream's `AUTHORITY_PROOF` from genesis and requires the checkpoint to carry the authority it reaches, else starts at genesis |
| `allowedPeers` | anyone | Peer ids served (a miner serves reads to local clients) |

Relays and miners read the same fields the same way: `beacon` and/or `beacons` (in order, a
repeat dropped), `port`, `allowedPeers` and `networkAnchor`. A node also refuses an upstream that
serves another network than the chain it holds. Relays and miners follow the upstream whose signed tip has the highest beacon generation they could
verify, then the longest chain, and re-rank every minute, on a failed sync and on a new beacon
certificate. A beacon certificate's dial hints (`mk-beacon-cert --dial-hint`) are added as upstreams
once the node has loaded its chain — configure at least one upstream reachable at start
([BEACON_AUTHORITY.md § Upstreams](../contracts/BEACON_AUTHORITY.md#upstreams)).

## `allowedPeers` (any role)

An array of peer ids (the `/p2p/` part of a node's multiaddr). When present,
the node serves only those peers and its own upstreams; any other sender gets
"Peer not allowed" before its request is queued — a large one (a block) when its channel opens,
before its body arrives. `HEALTH` is answered to anyone. Listed peers are also trusted: their
requests go first, in a queue lane of their own (load-resilience LR009) — as are the node's
upstreams and the miners registered through it. Absent = anyone; `[]` = only
upstreams. Typical: the beacon lists its relays, so only relays reach the
terminal; a relay lists its miners and trusted clients.

## `maxLinks`, `handshakeBacklog` (any role)

How many peers a node holds, like a TCP server's connections and listen backlog (load-resilience
LR005). `maxLinks` (default 1,024): peers linked at once; when full, the node closes its
longest-idle inbound link (no request open, silent for a second; that peer simply redials later),
else refuses the newcomer at once — the client sees "refused by the peer" and backs off.
`handshakeBacklog` (default 128, at most `maxLinks`): handshakes in progress; when full, a new
client's hello is dropped and its resend (on a doubling interval, about six seconds in all) gets in
once the handshakes ahead finish. A failed dial backs off from one second, doubling to 30 s,
jittered. The defaults are provisional until memory per link is measured
([projects/load-resilience](../../projects/load-resilience/PHASES.md), lr8).

## `udpBufferBytes` (any role)

The receive and send buffers a node asks for its UDP socket (default 8 MiB; 0 = the OS default).
One socket carries every peer: on Linux's default of 208 KiB, a few peers sending large requests at
once made the kernel drop datagrams of every peer alike — handshakes, health probes, the node's own
upstream link (load-resilience M12). The OS grants at most its cap; the node logs the sizes granted
at start and warns when they are smaller than asked. Either raise the cap on the host:

```bash
sysctl -w net.core.rmem_max=8388608 net.core.wmem_max=8388608
# persist: /etc/sysctl.d/90-pp-ledger.conf with the same two lines (key = value)
```

or give the node `CAP_NET_ADMIN`, which takes its size past the cap. A container cannot set these
sysctls (they exist only in the host's network namespace; `docker run --sysctl` refuses them), so
the image carries the capability on `pp-beacon`, `pp-relay` and `pp-miner` as permitted only
(`setcap cap_net_admin+p`) and [deploy/compose.yml](../../deploy/compose.yml) grants it
(`cap_add: [NET_ADMIN]`): the node makes it effective for sizing its socket alone. Without the
grant the node starts all the same and gets what the host allows. Neither works with rootless
containers or `no-new-privileges`; use the host sysctl there. `HEALTH`'s `udpReceiveDrops` shows
whether the buffer is large enough.

## `ampBudgets` (any role)

What a stranger or a peer may make the node do: pp-cpp-amp's budgets (`PeerLinkBudgets`, its
[TUNING.md § Budgets](https://github.com/people-post/pp-cpp-amp/blob/main/docs/ops/TUNING.md#budgets-peerlinkconfigbudgets)).
Amp v8 turns them on everywhere; a standalone node runs a **serving node's** values — those a
host gives a node serving many, which a hosted ledger runs under — so a standalone node and a
hosted one behave alike. An object; each key absent keeps
its default, `0` turns that limit off:

| Key | Default | Limits |
|-----|---------|--------|
| `perSource` | 256 | Datagrams a second from one source (an IPv4 address or an IPv6 /64) that name no association yet — the start of a handshake. Past it they are dropped before any work; a client's handshake resends them |
| `maxSources` | 16,384 | Sources counted in one second; a further source waits for the next (at least 1 while `perSource` is on) |
| `perAssociation` | 256 | Plain datagrams an association takes before it has keys (an honest handshake needs fewer, more on a slow path) |
| `opens` | 2,048 | Channels a peer may open a second. Each ledger request opens one: a peer's requests past it are refused ("channel not open: refused") and resent by the client like any unsent request |
| `minRekeyIntervalMs` | 10,000 | A peer's rekey request sooner than this after the last waits until then |

Raise `perSource` when many clients reach the node from one address (a NAT, a load generator on one
host); `opens` bounds one peer's request rate (a relay forwarding for many clients is one peer to its
upstream). The node logs the budgets in force at start; `HEALTH` does not report them. On a host
the host's budgets apply and `ampBudgets` is not read. Client processes (`pp-client`, its
`load`, `pp-http`) keep Amp's own defaults (a desktop's: 64 a second per source and per peer's
opens), which bound what others can make them do; they serve no one.

## Identity keys

The beacon signs with its own key, `keys/beacon-signing.key` (`.pub` beside it), separate from its
network identity. `--init` creates the pair when neither file exists, else reuses it when both exist
and match; the genesis record certifies its public key as beacon generation 1. Every start loads
it and signs each committed block with it (`pp-client status` shows `Signed tip: block …`).

**Rotating the key** (same server; the next generation). Stage the new pair beside the current
one and restart the beacon so it holds both; then the admins write, sign and submit a
`T_BEACON_CERT` for it ([BEACON_AUTHORITY.md § Later generations](../contracts/BEACON_AUTHORITY.md#later-generations--t_beacon_cert-record-18)):

```bash
pp-client keygen -o keys/beacon-signing.next                  # on the beacon host; restart pp-beacon
pp-client mk-beacon-cert --network-id <id> --generation <current + 1> \
  --pubkey keys/beacon-signing.next.pub -o cert.tx
pp-client sign-tx -k admin1.key --network-id <id> cert.tx   # each admin, offline, until the quorum
pp-client submit-tx -b <relay or beacon> cert.tx
```

To hand the signed certificate to nodes out of band (another relay, a node that never sees it commit), write it as
a `.ppcert`, which `submit-tx` takes as it takes `cert.tx`:
`pp-client beacon-cert-file cert.tx -o beacon-gen<n>.ppcert` (also from a complete operation file, when the
admins signed it with `op sign`).

For a new seed chain too, add `pp-client beacon-seed-keygen -o keys/beacon-seed.next.secret` and
`--seed-anchor <printed anchor> --seed-anchor-epoch <n>` to `mk-beacon-cert`
([BEACON_AUTHORITY.md § Seed chain](../contracts/BEACON_AUTHORITY.md#seed-chain)); without one the
beacon contributes no seed.

From the block that commits the certificate the beacon signs with the next key, and relays and
miners follow (`pp-client status` shows the new generation). At a later restart the operator may
move `beacon-signing.next.*` over `beacon-signing.*`. A certificate for a key the beacon does not
hold makes it stand down (reads only): the network waits for the beacon that holds that key.

No `--cutover` here: the current key is not suspect, so it signs until the certificate commits. A
cutover is for a **stolen key**: `--cutover <the last height you trust>` makes every node that
holds the certificate refuse the old generation's tips above that height, before any block
commits it. `mk-beacon-cert` then needs a node to read that block from — give `-b --host <relay>`
before the subcommand — fills in its hash, and prints how many blocks (and hours of chain time) the
cut drops; check that before signing. Add `--dial-hint <relay multiaddr>` (repeatable) for the
relays in front of the new beacon. Hand it to the network with `submit-tx` to any relay, miner or the beacon; each node
it passes keeps it (`data/beacon-cert.dat`) and serves it on `STATUS`, from where the others take
it. **A cutover below a node's tip is a rewind order:** every node holding blocks above it drops
them by restarting itself, unattended, and waits at the cutover
([BEACON_AUTHORITY.md § Rewind](../contracts/BEACON_AUTHORITY.md#rewind)) — when it drops no final
block (`finalitySeconds`, a day by default). A cut into final blocks is an emergency and waits for
each node's operator: check the certificate, then restart the node (`pp-beacon`, `pp-relay`,
`pp-miner`) with `--approve-rewind <generation>`; it is reported as having crossed finality.
A node holding another block at the cutover height than the certificate names does not rewind at
all (a fork, or a wrong height): it stops and alerts. Bringing up the new beacon is part 2 of
[beacon-authority](../../projects/beacon-authority/DESIGN.md).

**Replacing the admin keys** (lost or stolen admin keys; the recovery set's only power). The
recovery key holders write, sign and submit a `T_RECOVERY` naming the new admin set — at least 3
keys and a threshold of at least 2 — held apart from the recovery keys
([BEACON_AUTHORITY.md § Recovery](../contracts/BEACON_AUTHORITY.md#recovery--t_recovery-record-19)):

```bash
pp-client keygen -o admin-new1                                # each new admin, offline; likewise 2, 3
pp-client mk-recovery --network-id <id> --admin-pubkey admin-new1.pub --admin-pubkey admin-new2.pub \
  --admin-pubkey admin-new3.pub --min-signatures 2 -o recovery.tx
pp-client sign-tx -k recovery1.key --network-id <id> recovery.tx   # each recovery holder, until its quorum
pp-client submit-tx -b <relay or beacon> recovery.tx
```

Once a block commits it, `pp-client status` shows `Recovery: pending, applies at epoch E`, and every
node logs an alert each epoch until then. Meanwhile the current admin set is frozen: no config
update, no beacon certificate — so a stolen admin key gets nothing out of the wait, and an honest
admin who sees an unexpected recovery has `delayEpochs` to act out of band (the admins cannot
cancel it). From the first block of epoch E the new keys are the admin set.

The beacon and each relay create `keys/amp-identity.txt` on first start; its
peer id is the `/p2p/` part of their multiaddr, printed at start as
`AMP ledger listener: ...`. A miner's identity is the identity key it is given —
`PP_LEDGER_IDENTITY_KEY` (or `_FILE`), else a `keys/amp-identity.txt` in its work directory — and
without one its first signing key (its producer key, or its account's first key). Give a miner one:
its peer id then stays when its producer key is replaced, and the key that connects is not the key
that signs its blocks. A miner never creates one (a miner's peer id would change on upgrade).

## Network timing (fixed)

Not configurable. Every request deadline derives from one RPC timeout T = 15 s
(`NetworkTuning`), so they cannot drift apart:

| Deadline | Value |
|----------|-------|
| Light requests (status, calibration, register, miner list) | T |
| Data requests (blocks, transactions, accounts) | 2T |
| Server drops a request still queued after | T/2 |
| RPC channel with nothing inbound is reset after | 2T on the server, the call's deadline on the client |
| Upstream holds a `BLOCK_WAIT` for | T/2 |
| Relay / miner startup sync (a miner's wait for an upstream to answer included): given up after this long with no block authenticated or applied — a long sync that keeps going is not cut off | 5 min |

The request queue holds 1024 requests (reads get a further quarter in a
low-priority lane, at most 16 per peer) and 64 MiB of request bodies. A peer may have 16 requests
arriving at once; requests other than `BLOCK_ADD` and `TX_ADD` are at most 64 KiB, those two up to
a block (4 MiB) plus 64 KiB ([AMP_TRANSPORT.md](../contracts/AMP_TRANSPORT.md#protocol)).

## Key cards

A key card (`.ppcard`, pp-specs [contracts/sharing/CARD.md](https://github.com/people-post/pp-specs/blob/main/contracts/sharing/CARD.md))
is how a key holder hands over a public key: named, with its role, and signed by the key itself, so nobody can hand
in a key they do not hold or put another name on someone's key. It never holds a secret. The desktop apps
read and write the same files.

```bash
pp-client keygen -o kim --card-name "Kim, admin" --role admin        # a new key and its card (kim.ppcard)
pp-client card make keys/producer.key --name "Miner 3, producer" --role producer -o producer.ppcard   # a key made before
pp-client card show kim.ppcard                                       # its name, keys and fingerprints
```

Roles: `admin`, `recovery`, `reserve`, `registrar`, `fee`, `recycle`, `beacon`, `miner`, `producer`, `owner`,
`operator`. The signature proves the key holder made the card, not who they are: before a key goes into a genesis,
an operation or a certificate, compare its fingerprint (`card show`, four groups of four characters) with its holder,
by phone or in person. A card renamed after signing, or signed by another key, shows as refused, with why.

