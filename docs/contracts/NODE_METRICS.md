# Node metrics

**Tier:** contract

What pp-http serves at `GET /metrics`: the Prometheus text exposition format 0.0.4, one series per node it watches.
Nodes serve no HTTP ([SERVER.md](../architecture/SERVER.md#rpc-requests)): pp-http asks each node for its `HEALTH`
over the ledger RPC, in parallel, and renders the answers (`client/HealthMetrics.cpp`). The `HEALTH` fields:
[CONFIGURATION.md § Health and metrics](../ops/CONFIGURATION.md#health-and-metrics). Every series is under the prefix
`pp_ledger_`.

## Rules

- Names: `pp_ledger_<name>[_<unit>]`; counters end in `_total`; units are base units (`_seconds`, `_bytes`).
- Every series carries `node`: the name pp-http knows the node by (`beacon` and `miner` for its `--beacon` and
  `--miner`, else the `NAME` of `--metrics-target NAME=MULTIADDR`).
- Other labels are low-cardinality and fixed per series: `type` (a request type), `direction`, `event`. **Never**
  account ids, addresses or content. The node's peer id appears only on `pp_ledger_info`, one series per node.
- A node that did not answer has `pp_ledger_up` 0 and no other series. A value a node does not report (a relay has no
  transaction pool; a platform without `/proc`) has no series. Counters run from the node's start.
- Names are stable: renaming one is a contract change.

## Build identity

`pp_ledger_build_info{version,commit,tag}` says what each node runs (`generated/BuildInfo.h`, written at every build by
`cmake/GenBuildInfo.cmake`):

| Build | `version` | `commit` | `tag` |
|-------|-----------|----------|-------|
| A release candidate (`vX.Y.Z-rc.N`, built once and promoted to `vX.Y.Z`) | `X.Y.Z` | its commit | `vX.Y.Z-rc.N` |
| A dev image (release.yml by hand, on main) | `<lib>-dev.<commit>`, `<lib>` the newest `lib-v*` tag it holds (`7.9.0-dev.0123abcd`) | its commit | empty |
| Anything else | `<project version>-dev` | `git rev-parse HEAD`, or `unknown` | empty |

The image build has no `.git`: release.yml passes them (`PP_LEDGER_RELEASE_VERSION`, `PP_BUILD_COMMIT`,
`PP_BUILD_TAG`, Dockerfile build arguments). A release reports its candidate's tag: it is that candidate's image.

A dev image's `version` is on the library line (`lib-v*`); the other rows are on the product line (`vX.Y.Z`, the
project version). It is a commit at or after that library tag, not the tagged library: the "Pairs passed" rows in
[RELEASE.md § Networks and formats](../ops/RELEASE.md#networks-and-formats) cover only the tagged commit, so
`7.9.0-dev.<commit>` is covered by lib-v7.9.0's row only when `<commit>` is lib-v7.9.0's.
A dev version is not ordered against a tagged one: `7.9.0-dev.<commit>` sorts before `7.9.0` under SemVer, but the
commit is at or after lib-v7.9.0. No tool compares them by version precedence; a deploy picks a dev image by its
commit.

## Per-host exporter

`pp-http --metrics-only --metrics-target NAME=MULTIADDR …` (or `PP_HTTP_METRICS_ONLY=1`) serves only `/metrics`, for
the targets given, and needs no `--beacon` or `--miner`: one beside each node, on `127.0.0.1`, scraped by the host's
collector, which adds the host's labels (host, environment, region). `HEALTH` is answered to
any peer, so the exporter needs no `allowedPeers` entry.

## Series

| Name | Type | Labels | Meaning |
|------|------|--------|---------|
| `pp_ledger_info` | gauge | `role`, `peer_id`, `network` | Always 1: what the node is |
| `pp_ledger_build_info` | gauge | `version`, `commit`, `tag` | Always 1: what it runs (above) |
| `pp_ledger_up` | gauge | | 1 when the node answered and its server thread is reporting |
| `pp_ledger_ready` | gauge | | Ready to serve: synced, not halted, not standing down |
| `pp_ledger_next_block_id` | gauge | | Next block id of its chain |
| `pp_ledger_upstream_next_block_id` | gauge | | Relay, miner: the upstream's, from its signed tip |
| `pp_ledger_sync_lag_blocks` | gauge | | Blocks behind the upstream |
| `pp_ledger_last_sync_age_seconds` | gauge | | Since the last successful sync |
| `pp_ledger_signed_tip_height` | gauge | | The beacon's latest signed tip it holds |
| `pp_ledger_beacon_generation` | gauge | | Beacon generation in force |
| `pp_ledger_halted` | gauge | | 1: halted on equivocation evidence |
| `pp_ledger_final_fault` | gauge | | Relay: the beacon generation whose final block statements it withdrew, 0 when none (projects/finality FN010). Blocks flow on; keep `data/final-fault.dat` and report it to whoever holds the key |
| `pp_ledger_recovery_pending` | gauge | | 1: a recovery of the admin set waits |
| `pp_ledger_standing_down` | gauge | | 1: the beacon stood down (another key is certified) |
| `pp_ledger_request_queue_depth` | gauge | | Requests waiting in the server queue |
| `pp_ledger_report_age_seconds` | gauge | | Since its server thread last reported |
| `pp_ledger_requests_total` | counter | `type` | Requests served |
| `pp_ledger_request_wait_seconds_total` | counter | `type` | Time they waited in the queue |
| `pp_ledger_request_service_seconds_total` | counter | `type` | Time in their handlers |
| `pp_ledger_requests_busy_total` | counter | | Answered busy before queueing |
| `pp_ledger_requests_refused_total` | counter | | Refused unserved (size, peer, form, type, direction) |
| `pp_ledger_requests_expired_total` | counter | | Waited past their client, unserved |
| `pp_ledger_loop_turns_slow_total` | counter | | Run-loop turns over a second |
| `pp_ledger_loop_turn_max_seconds` | gauge | | Longest turn of the last 10–20 s |
| `pp_ledger_links` | gauge | | Peer links held |
| `pp_ledger_miner_peers` | gauge | | Peers that registered a miner through it lately |
| `pp_ledger_udp_receive_buffer_bytes` | gauge | | The UDP socket's receive buffer, as granted |
| `pp_ledger_udp_receive_drops_total` | counter | | Datagrams the OS dropped for want of room (Linux) |
| `pp_ledger_resident_memory_bytes` | gauge | | Resident memory (Linux) |
| `pp_ledger_process_start_time_seconds` | gauge | | When its process started, Unix seconds |
| `pp_ledger_process_cpu_seconds_total` | counter | | User + system CPU time (not Windows) |
| `pp_ledger_process_threads` | gauge | | Threads (Linux) |
| `pp_ledger_process_open_fds` | gauge | | Open file descriptors (Linux) |
| `pp_ledger_amp_datagrams_total` | counter | `direction` = `sent` \| `received` | Amp UDP datagrams |
| `pp_ledger_amp_bytes_total` | counter | `direction` | Amp UDP datagram bytes |
| `pp_ledger_amp_datagrams_rejected_total` | counter | | Received datagrams no association took (bad HMAC or decode) |
| `pp_ledger_amp_reliable_packets_total` | counter | `event` = `sent` \| `retransmitted` \| `lost` | Reliable packets; `lost`: given up after the retry cap |
| `pp_ledger_amp_rtt_seconds` | summary | | `_sum` and `_count` of round trips measured: the mean is `rate(_sum) / rate(_count)` |
| `pp_ledger_blocks_sealed_total` | counter | | Miner: blocks produced and broadcast |
| `pp_ledger_blocks_committed_total` | counter | | Miner: of those, committed on the beacon's signed tip |
| `pp_ledger_blocks_abandoned_total` | counter | | Miner: of those, taken by no upstream |
| `pp_ledger_last_seal_delay_seconds` | gauge | | Miner: its last seal, after its slot ended |
| `pp_ledger_tx_pool_records` | gauge | | Beacon: transactions in its pool |
| `pp_ledger_tx_pool_bytes` | gauge | | Beacon: bytes in its pool |
| `pp_ledger_tx_pool_oldest_age_seconds` | gauge | | Beacon: how long the oldest has waited |
| `pp_ledger_tx_pool_added_total` | counter | | Beacon: taken into the pool |
| `pp_ledger_tx_pool_duplicates_total` | counter | | Beacon: already pooled |
| `pp_ledger_tx_pool_full_total` | counter | | Beacon: refused, the pool full |
| `pp_ledger_tx_pool_sender_full_total` | counter | | Beacon: refused, its payer's share full |
| `pp_ledger_tx_pool_expired_total` | counter | | Beacon: expired in the pool |
| `pp_ledger_tx_pool_included_total` | counter | | Beacon: left the pool in a committed block |
| `pp_ledger_tx_pool_dropped_total` | counter | | Beacon: dropped, no longer applicable after a block |
