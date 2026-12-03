# GitHub Copilot Instructions

This file provides context for GitHub Copilot and Copilot coding agents working on `pp-ledger`.

## Documentation

Canonical map: [`docs/README.md`](../docs/README.md) — tiers `architecture/` · `contracts/` · `product/` · `ops/` · `print/`.

## Project Summary

`pp-ledger` is a C++20 blockchain with SlotCommittee leader election (beacon-centered), written with CMake. Optional Docker packaging: `Dockerfile`, `deploy/`. Key binaries: `pp-beacon` (validator), `pp-relay` (trusted intermediary), `pp-miner` (block producer), `pp-client` (CLI), `pp-http` (HTTP API proxy).

## Repository Layout

```
pp-ledger/
├── src/
│   ├── lib/          # Core utilities: Logger, Serialize, BinaryPack, ResultOrError
│   ├── consensus/    # SlotCommittee + EpochManager, SlotLeaderSelection, SlotTimer
│   ├── ledger/       # Blockchain storage: Ledger, FileStore, DirStore, etc.
│   ├── network/      # AMP ledger RPC: runtime, server binding, network tuning
│   ├── chain/        # Chain, AccountBuffer, tx helpers
│   ├── server/       # Beacon + Relay + Miner server logic
│   ├── client/       # Ledger RPC client library
│   ├── lib/http/     # Vendored cpp-httplib (used by pp-http), built with -DPP_LEDGER_BUILD_HTTP=ON
│   └── app/          # Entrypoints: pp-beacon, pp-relay, pp-miner, pp-client, pp-http
├── scripts/      # Helper scripts
├── docs/         # architecture / contracts / product / ops / print — see docs/README.md
├── AGENTS.md     # Cursor Cloud agent instructions
└── .aicodeguide  # General AI coding conventions
```

## Build

```bash
mkdir -p build && cd build
cmake -DCMAKE_BUILD_TYPE=Release -DCMAKE_EXPORT_COMPILE_COMMANDS=ON ..
make -j$(nproc)
```

- C++20, GCC 13+ or Clang 12+, CMake 3.15+
- Required: `build-essential`, `libstdc++-14-dev` (for Clang)
- Vendored: CLI11 under `src/cli`; crypto via pp-cpp-crypto (libsodium + ML-DSA-65); Value/JSON via pp-cpp-common
- HTTP server: add `-DPP_LEDGER_BUILD_HTTP=ON`

## Test

```bash
cd build && ctest --output-on-failure
```

326 tests across lib, consensus, ledger, network, and server.

## Lint

```bash
clang-tidy -p build src/common/**/*.cpp src/consensus/*.cpp src/ledger/*.cpp \
  src/network/*.cpp src/chain/*.cpp src/server/*.cpp src/client/*.cpp src/app/*.cpp
```

Run lint before submitting PRs. Config is in `.clang-tidy` at repo root.

## Code Conventions

See `.aicodeguide` for the full style guide. Key points:

- **Namespace**: all code under `pp::` (sub-namespaces: `pp::consensus`, `pp::ledger`, `pp::network`, etc.)
- **Naming**: CamelCase classes, camelCase functions, trailing `_` for private members
- **Smart pointers**: `ukp` prefix for `unique_ptr`, `sp` for `shared_ptr`, `p` for raw
- **One class per file**: each class gets its own `.h` / `.cpp` pair
- **Headers**: `.h` for regular, `.hpp` for header-only/templates
- **Include guards**: `#ifndef PP_LEDGER_<COMPONENT>_H`
- **Error handling**: use `pp::ResultOrError<T>` for expected failures; exceptions for unexpected ones
- **CMake targets**: named `ppledger_<component>` (e.g., `ppledger_lib`, `ppledger_consensus`)
- When adding files: update the component's `CMakeLists.txt`

## Critical Gotchas

- **Miner config uses `"keys"` (array of file paths)**, NOT `"privateKey"`. Each file contains a hex-encoded ML-DSA-65 private key (8064 hex chars).
- **Beacon must be initialized with `--init` on first run**, then started without `--init` thereafter.
- **Relay does NOT require `--init`** — it auto-creates `config.json` on first run.
- **Relay config uses a `"beacon"` object** (single upstream beacon), NOT a `"beacons"` array like miners use.
- **Miners point their `"beacons"` config to relay endpoints**, not directly to beacon endpoints in production deployments.
- **Nodes never serve or link HTTP.** Beacon/relay/miner speak only the ledger RPC; cpp-httplib is for `pp-http` only. Health and metrics are the `HEALTH` RPC, exposed over HTTP by `pp-http` (`/metrics`, `/api/*/health`) and probed with `pp-client health` — never add an HTTP endpoint to a node (`docs/architecture/SERVER.md` § RPC requests).
- **HTTP API routes are prefixed with `/api/`** (e.g., `/api/beacon/state`, `/api/miner/status`). The README may not reflect this.
- **VRF leader election is probabilistic** — a miner may not be elected for many consecutive slots. This is normal.
- **`test-network.sh`** is the correct script name (not `start-test-network.sh`).

## Default Ports

| Service    | Port |
|------------|------|
| Beacon     | 8517 |
| Relay      | 8519 (configure to avoid conflict with beacon/miner) |
| Miner      | 8518 |
| HTTP API   | 8080 |

## Common Tasks (Skills)

| Task | Command |
|------|---------|
| Build | `cd build && cmake .. && make -j$(nproc)` |
| Run all tests | `cd build && ctest --output-on-failure` |
| Lint | `clang-tidy -p build src/common/**/*.cpp ...` |
| Start test network | `./test-network.sh` |
| Init beacon (first time) | `./build/app/pp-beacon -d beacon --init` |
| Start beacon | `./build/app/pp-beacon -d beacon` |
| Start relay | `./build/app/pp-relay -d relay1` |
| Start miner | `./build/app/pp-miner -d miner1` |
| Check beacon status | `./build/app/pp-client -b status` |
| Submit transaction | `./build/app/pp-client -m add-tx <from> <to> <amount>` |
| Start HTTP API | `./build/app/pp-http --port 8080 --beacon '<beacon-adp-multiaddr>' --miner '<miner-adp-multiaddr>'` |

## PR Checklist

- [ ] Project builds without errors: `make -j$(nproc)`
- [ ] All tests pass: `ctest --output-on-failure`
- [ ] `clang-tidy` reports no new warnings
- [ ] `CMakeLists.txt` updated if files were added or removed
- [ ] No use of `"privateKey"` in miner config examples (use `"keys"` array instead)
