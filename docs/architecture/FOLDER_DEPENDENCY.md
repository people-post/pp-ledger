# Folder dependency graph

This document describes how the main source folders in **pp-ledger** depend on each other (build and `#include` dependencies). The diagram omits test subfolders; see **Tests** below.

For integration with **pp-cpp-common** and with a host that embeds a ledger role, see [`platform-integration.md`](PLATFORM_INTEGRATION.md).

## Diagram (Mermaid)

```mermaid
flowchart TD
    subgraph base[" "]
        lib["lib"]
    end

    subgraph core[" "]
        consensus["consensus"]
        network["network"]
        ledger["ledger"]
    end

    subgraph services[" "]
        client["client"]
        program["program"]
        chain["chain"]
    end

    subgraph servers[" "]
        server["server"]
        gateway["gateway"]
    end

    subgraph apps[" "]
        app["app"]
    end

    consensus --> lib
    network --> lib
    ledger --> lib

    client --> lib
    client --> ledger
    client --> network
    client -.-> consensus

    program --> lib
    program --> ledger

    chain --> lib
    chain --> ledger
    chain --> program
    chain --> client
    chain --> consensus
    chain --> network

    server --> lib
    server --> ledger
    server --> client
    server --> consensus
    server --> network
    server --> chain

    gateway --> lib
    gateway --> client
    gateway --> chain

    app --> lib
    app --> server
    app --> gateway
    app -.-> client
    app -.-> ledger
    app -.-> consensus
```

- **Solid arrows**: direct CMake `target_link_libraries` dependency (and typical `#include` use).
- **Dashed arrows**: include-only dependency (e.g. `app` and `client` use consensus types via headers; `client` does not link `pp_consensus` in CMake).

**Notes**

- **`chain`** is the `pp_chain` static library: `Chain`, `AccountBuffer`, transaction helper modules (`ChainTx*`), and `Genesis` (block 0's records from a plan, for the beacon's init and an offline-signed genesis). Its data types (`Types.h`: chain config, genesis meta, beacon certificate, recovery announcement) are `pp_chain_types`, which links only `lib` and `ledger` — no network code.
- **`program`** is `pp_program`: what a program is to the ledger (`program::Program`), the host functions it reaches the ledger through (`program::Host`) and the programs a node can run (`program::Registry`); the built-in programs join it ([projects/programs](../contracts/PROGRAMS.md)). It links `lib` and `ledger` only, and `scripts/check/check_includes.sh` holds its includes to those two and itself: a program cannot name the accounts' buffer, a block or the network. Running programs is the chain's (`ProgramEngine`, `ProgramTxHandler` in `src/chain`), which implements `Host` over its account state. A program account's stored form (`ProgramAccount`) is in `ledger`, with the other account types. The shared formats (`Bytes`, `Statement`, `Tree`, `Owner`: statements, leaves and sum trees, owned leaves, and the vault's bytes an owner makes) are their own library, `pp_program_formats`, which links `lib` alone: a service committing to the ledger builds on them without the programs or the chain, and `check_includes.sh` holds them to one another and common.
- **`operation`** is `pp_operation`: operation files ([OPERATION_FILE.md](../contracts/OPERATION_FILE.md)). It links `pp_chain_types`, `ledger` and `lib` only, so an offline signer needs no network code. Account state types (`UserAccount`, `Wallet`, `MinerState`) live in `ledger` (`Account.h`) for the same reason; `Client` keeps aliases.
- **`server`** still links `lib`, `ledger`, `client`, `consensus`, and `network` directly because Beacon / Miner / Relay code includes those headers for AMP and consensus types, in addition to linking **`pp_chain`** for chain state and validation.

## Includes

The library layout, as in the other pp-cpp libraries:

| Header | Where | Included as | By |
|--------|-------|-------------|----|
| Public | `include/ledger/<folder>/X.h` | `"ledger/<folder>/X.h"` | anyone: the library, its tests and apps, embedders |
| Private | `src/<folder>/X.h` | `"<folder>/X.h"` | this repo's sources only |

Sources and unit tests (`test/`) are in `src/<folder>/`. Targets export only `include/`; `src/` is
an include directory of this repo's targets (a directory property, not a usage requirement), so an
embedder cannot reach a private header. A public header includes public headers and dependencies
only. Public is what an embedder needs: the headers its consumers (a host's ledger role, the
desktop apps) include, and what those include — 49 of 109 headers. Make a header public when an
embedder needs it, and keep internals out of public headers instead of hiding them (the restart
loop is private `server/RoleLoop.h`, so `RoleRunner.h` needs no server).

Other quoted includes are a dependency's (`common/…` pp-cpp-common, `crypto/…` pp-cpp-crypto,
`amp/…` pp-cpp-amp, `core/…` pp-cpp-core's card, which only pp-client's `app/ClientCards` links) or a file beside its
includer (an app's, a test fixture). Of pp-cpp-amp, only its supported headers (its
`docs/HOST_API.md`): none of its internal ones, tests included. The vendored CLI11
and cpp-httplib keep their own (`<CLI/CLI.hpp>`, `<httplib.h>`). `scripts/check/check_includes.sh`
(CI) holds the line.

## Tests

| Location | Linked targets | Purpose |
|----------|----------------|---------|
| `src/chain/test/` | `pp_chain`, gtest | `test_chain`, `test_account_buffer` |
| `src/operation/test/` | `pp_operation`, gtest | `test_operation` (links no network code) |
| `src/program/test/` | `pp_program`, gtest | `test_program`: a program run behind a host made in the test (no chain); `test_program_describe`: every amount a program shows through the caller's text; `test_program_formats` and `test_owner` link `pp_program_formats` only |

Other component tests remain under their folders (e.g. `src/common/test`, `src/ledger/test`, `src/network/test`).

## Layer summary

| Layer | Folders | Depends on |
|-------|---------|------------|
| **1 – Base** | `common` | — |
| **2 – Core** | `consensus`, `network`, `ledger` | `common` |
| **3 – Client API** | `client` | `common` + core; also uses `consensus` (types, no link) |
| **3 – Programs** | `program` | `common`, `ledger` |
| **4 – Chain domain** | `chain` | `common`, `ledger`, `program`, `client`, `consensus`, `network` |
| **5 – Servers** | `server` | `chain` and the same core/client stack as before (direct links plus `pp_chain`) |
| **6 – Test support** | `test_chain` | `server`, `operation`, `client` (only with `PP_LEDGER_BUILD_TEST_CHAIN`) |
| **6 – Entrypoints** | `app` | `common`, `server`; some executables also use `client`, `ledger`, `consensus` as needed |

## Per-folder dependencies

| Folder | Depends on | Notes |
|--------|------------|--------|
| **common** | — | Logger, Module, Service, ResultOrError, Serialize, BinaryPack shims; Utilities (ML-DSA via pp-cpp-crypto); Value/Meta/JSON via pp-cpp-common. Public headers are `include/ledger/common/` |
| **consensus** | common | SlotCommittee, EpochManager, SlotTimer, SlotLeaderSelection |
| **network** | common | AMP ledger RPC: AmpHost (LedgerAmpRuntime, HostedAmpRuntime), AmpLedgerServer, ServerAmpSupport, NetworkTuning |
| **ledger** | common | Ledger, DirStore, FileStore, FileDirStore, VolumeStore |
| **client** | common, ledger, network | Client; also includes `consensus/Types.hpp` (no `pp_consensus` link in CMake) |
| **program** | common, ledger | `pp_program`: Program, Host, Registry, and the built-in programs; `pp_program_formats` (the shared formats) links common only |
| **chain** | common, ledger, program, client, consensus, network | `pp_chain`: Chain, AccountBuffer, `Tx*`, handler interface, the program engine; `pp_chain_types` (Types) links common and ledger only |
| **operation** | common, ledger, chain (`pp_chain_types` only) | `pp_operation`: operation files — build, read, sign, merge, summarize |
| **server** | common, ledger, client, consensus, network, **chain** | Beacon, Miner, Relay, `Server*` facades (Chain comes from `pp_chain`) |
| **test_chain** | common, ledger, client, operation, server | `pp_ledger_test_chain`: a ledger in a test's process on a clock the test moves ([projects/test-chain](../../projects/test-chain/DESIGN.md)); built with `PP_LEDGER_BUILD_TEST_CHAIN` |
| **app** | common, server, chain | `pp-beacon`, `pp-relay`, `pp-miner` link `pp_server`; `pp-client` links `pp_client`, `pp_ledger`, `pp_operation`; `pp-http` links `pp_client` and `pp_chain` (decoding) |

## Root CMake order

The root `CMakeLists.txt` adds `src/`, and `src/CMakeLists.txt` adds subdirectories in dependency order:

1. `src/cli` (only with `PP_LEDGER_BUILD_APPS`), `src/common`
2. `src/consensus`
3. `src/network`
4. `src/client`
5. `src/ledger`
6. `src/program`
7. **`src/chain`**
8. `src/operation`
9. `src/server`
10. `src/test_chain` (only with `PP_LEDGER_BUILD_TEST_CHAIN`)
11. `src/app`

This order respects the folder dependency graph above (`chain` before `server`).
