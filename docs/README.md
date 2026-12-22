# Documentation map

pp-ledger docs are split by **stability and blast radius**.

| Tier | Folder | Change bar | Purpose |
|------|--------|------------|---------|
| **Architecture** | [`architecture/`](architecture/) | Rare; wide consequences | Roles, topology, testing doctrine, server shape, open consensus items |
| **Contracts** | [`contracts/`](contracts/) | Versioned; additive preferred | Wire formats, Amp transport, on-disk storage |
| **Product** | [`product/`](product/) | Evolve with product | Vision / design overview, name directory, encrypted-token extension |
| **Ops** | [`ops/`](ops/) | Freely | Setup, CI, test strategy, budget/roadmap |
| **Print** | [`print/`](print/) | Assets | Diagrams, print CSS, HTML exports |

**`docs/` = what the system is.** In-tree module notes (`src/consensus/README.md`,
`src/server/SERVER.md` stub) point here for the canonical copy.

Agent entry: [`AGENTS.md`](../AGENTS.md). Deploy howto: [`deploy/README.md`](../deploy/README.md).
Work in progress (design, decisions, phases): [`projects/`](../projects/README.md).

---

## Architecture

| Doc | Topic |
|-----|--------|
| [architecture/LEDGER_TOPOLOGY.md](architecture/LEDGER_TOPOLOGY.md) | Beacon / relay / miner topology, RPC, sync, STATUS |
| [architecture/PLATFORM_INTEGRATION.md](architecture/PLATFORM_INTEGRATION.md) | Cross-repo dependencies, library shape, a ledger role on a host |
| [architecture/SERVER.md](architecture/SERVER.md) | Server components, APIs, usage |
| [architecture/LOAD_RESILIENCE.md](architecture/LOAD_RESILIENCE.md) | Behaviour under load: every limit on a request's path, overload answers and retries, deadlines, chain work first, restart and startup sync |
| [architecture/FOLDER_DEPENDENCY.md](architecture/FOLDER_DEPENDENCY.md) | Source folder dependency graph |
| [architecture/TESTING.md](architecture/TESTING.md) | Testing doctrine (tiers, push-down, skip taxonomy) |
| [architecture/SLOT_COMMITTEE_OPEN_ITEMS.md](architecture/SLOT_COMMITTEE_OPEN_ITEMS.md) | Unsettled SlotCommittee / beacon decisions |
| [architecture/BLOCK_PIPELINE.md](architecture/BLOCK_PIPELINE.md) | Seal / ingest / replay admission modes and check layers |
| [architecture/THREADING.md](architecture/THREADING.md) | Pump thread owns AMP; server thread owns state; queues between them |

---

## Contracts (normative)

| Doc | Topic |
|-----|--------|
| [contracts/WIRE_SCHEMA.md](contracts/WIRE_SCHEMA.md) | Block/record layouts, **SlotCommittee** leader election |
| [contracts/BEACON_AUTHORITY.md](contracts/BEACON_AUTHORITY.md) | Beacon certificates, signed tips, adoption rule, equivocation halt, recovery; their RPC fields |
| [contracts/AMP_TRANSPORT.md](contracts/AMP_TRANSPORT.md) | Amp / ADP multiaddrs, ledger RPC over Amp |
| [contracts/LEDGER_STORAGE.md](contracts/LEDGER_STORAGE.md) | On-disk volumes / indexes; node state files (signing keys, signed tip, certificate, evidence) |
| [contracts/PROGRAMS.md](contracts/PROGRAMS.md) | Programs: program accounts, the two transactions, host functions, chained calls, effects, and the five built-in programs' rules (series, bond, challenge, distribution, vault) |
| [contracts/OPERATION_FILE.md](contracts/OPERATION_FILE.md) | Operation files: multi-signature transactions passed between signers as JSON; `pp-client op` |
| [contracts/SERVICE_API.md](contracts/SERVICE_API.md) | pp-http `/api/chain/` for a service beside the chain, on its own relay: blocks as transfers, finality, rewinds, when to stop crediting |
| [contracts/NODE_METRICS.md](contracts/NODE_METRICS.md) | pp-http `/metrics`: every `pp_ledger_*` series, its labels and rules; build identity; the per-host exporter |
| [contracts/NETWORK_CARD.md](contracts/NETWORK_CARD.md) | Network cards: a network's id, genesis hash and nodes, what a reader pins; `pp::ledger::NetworkCard` |
| [contracts/KEY_BACKUP.md](contracts/KEY_BACKUP.md) | Key backups: one key encrypted under a passphrase, the format wallets export to and import from; `pp-client key-export` / `key-import` |

---

## Product

| Doc | Topic |
|-----|--------|
| [product/DESIGN.md](product/DESIGN.md) | Product design overview (EN) |
| [product/DESIGN.zh.md](product/DESIGN.zh.md) | Product design overview (ZH) |
| [product/NAME_DIRECTORY.md](product/NAME_DIRECTORY.md) | Domains / memorable names (schema; not fully live) |
| [product/ENCRYPTED_TOKEN.md](product/ENCRYPTED_TOKEN.md) | Encrypted-token extension (EN) |
| [product/ENCRYPTED_TOKEN.zh.md](product/ENCRYPTED_TOKEN.zh.md) | Encrypted-token extension (ZH) |

---

## Ops

| Doc | Topic |
|-----|--------|
| [ops/SETUP.md](ops/SETUP.md) | Local beacon / relay / miner / client setup |
| [ops/CONFIGURATION.md](ops/CONFIGURATION.md) | Every config field: `init-config.json`, each role's `config.json`, fixed network timing |
| [ops/MOVING_THE_BEACON.md](ops/MOVING_THE_BEACON.md) | Runbook: move the beacon to another host (same key and generation) |
| [ops/RE_GENESIS.md](ops/RE_GENESIS.md) | Runbook: a new network from the old one's state (every key lost) |
| [ops/RELEASE.md](ops/RELEASE.md) | Release branches, candidates and releases; what a release may change; the version table |
| [ops/TEST_STRATEGY.md](ops/TEST_STRATEGY.md) | Purpose IDs (`L-*`), smoke driver, CI ladder |
| [ops/FUZZ.md](ops/FUZZ.md) | Fuzz targets: every decoder of outside bytes, its target and seeds |
| [ops/GITHUB_ACTIONS.md](ops/GITHUB_ACTIONS.md) | CI / Actions setup |

Smoke scripts: `scripts/test/pp_ledger_local_test.sh`. Image compose: `deploy/`.

---

## Print / exports

See [print/README.md](print/README.md). Pre-built HTML under [print/html/](print/html/).
