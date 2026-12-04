# Monitoring

A Grafana dashboard for pp-ledger networks: `grafana-dashboard.json`, made by `gen_grafana_dashboard.py` from the
series in [NODE_METRICS.md](../../docs/contracts/NODE_METRICS.md). As pp-node's (people-post/pp-node,
`packaging/pp-node/monitoring`), whose layout and options it follows.

## How the series get there

Nodes serve no HTTP. Beside each node, pp-http runs as its exporter and a collector scrapes it:

```bash
pp-http --metrics-only --bind 127.0.0.1 --port 18520 \
  --metrics-target relay-1=$(cat /data/listen.multiaddr)    # or PP_HTTP_METRICS_ONLY=1, PP_HTTP_METRICS_TARGETS=...
```

The collector (an OpenTelemetry Collector's Prometheus receiver, or Prometheus) scrapes `127.0.0.1:18520/metrics` and
adds two labels to every series, as it does for pp-node: `host_name` (the node) and `deployment_environment` (its
network: `devnet`, `testnet`, `mainnet`). The dashboard selects by both.

## Panels

| Row | Shows |
|-----|-------|
| Networks | Nodes up, down, not ready; halted, standing down or a recovery pending (each an incident); chain tip and signed tip, blocks per minute, sync lag, the version each node runs, the beacon generation |
| Nodes | One row per node: network, role, version, up, ready, uptime, lag, last sync, links, halted |
| Miners | Blocks sealed, committed, abandoned; seal delay; miner peers |
| Beacon pool | Transactions pooled and the oldest's wait; added and included; refusals |
| Load | Requests by type, mean wait and service, busy / refused / expired, queue depth, run loop, report age |
| Transport | Amp bytes, retransmitted and lost packets, rejected datagrams, UDP drops, mean RTT |
| Process | Memory, CPU, threads and fds; the machine's CPU and memory (the collector's hostmetrics) |

## Regenerating

```bash
python3 deploy/monitoring/gen_grafana_dashboard.py > deploy/monitoring/grafana-dashboard.json
# A deployment that provisions it: its own data sources, networks, uid and title, read-only.
python3 deploy/monitoring/gen_grafana_dashboard.py --datasource <uid> --env Testnet=testnet --env Mainnet=mainnet \
  --uid pp-ledger --title "PP ledger" --read-only
```

`scripts/check/check_dashboard.sh` (CI) fails when the JSON is not the generator's output, or when the generator
queries a series NODE_METRICS.md does not list.
