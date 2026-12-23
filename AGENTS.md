# Agent guide for pp-ledger

Read the [common agent guide](https://github.com/people-post/pp-specs/blob/main/agents/COMMON.md) first. This file adds
what is specific to this repository.

## What this repository is

A C++20 ledger. Its blocks are made by a SlotCommittee (an equal-weight committee of the top stakes) under a beacon's
authority. It builds the nodes `pp-beacon` (validator), `pp-relay` (between the beacon and miners) and `pp-miner`
(block producer); the CLI `pp-client`; the HTTP proxy `pp-http`; and the library `pp::ledger` (`include/ledger/`),
which a host builds against to run a ledger role or read the chain. It also holds the ledger's programs (series, bond,
challenge, distribution) in `src/program/`. It owns no transport, crypto or user interface.

## What it builds on

Pinned in `cmake/PpPins.cmake`, one release tag each:

- **pp-cpp-common:** the runtime, Value/Meta/JSON, logging, `Roe`, serialization.
- **pp-cpp-crypto:** sodium, ML-KEM and ML-DSA, SHA-256.
- **pp-cpp-amp:** the links the ledger RPC runs on. Amp is transport only; RPC and sync stay here
  ([docs/contracts/AMP_TRANSPORT.md](docs/contracts/AMP_TRANSPORT.md)).
- **pp-cpp-core:** for the apps only: the card (`pp-client`) and `pp::http` (`pp-http`).
- **pp-cpp-third-party:** googletest, for the tests.

CLI11 is vendored in `src/cli` and left as it came. To build against a checkout: `-DPP_CPP_AMP_SOURCE_DIR=…` (one
repository), `-DPP_CPP_AMP_GIT_TAG=…` (one tag) or `-DPP_SIBLINGS_DIR=..` (all from sibling checkouts); see
[PLATFORM_INTEGRATION.md § Dependencies](docs/architecture/PLATFORM_INTEGRATION.md#dependencies).

## Docs

- [docs/README.md](docs/README.md): the map. `docs/` is in tiers: `architecture/`, `contracts/` (normative bytes and
  APIs), `product/`, `ops/`, `print/`.
- [projects/README.md](projects/README.md): work in flight, each with `DESIGN.md`, `DECISIONS.md` and its status in
  `CURRENT_STATE.md`.
- Read first: [FOLDER_DEPENDENCY.md](docs/architecture/FOLDER_DEPENDENCY.md) (which folder may use which),
  [WIRE_SCHEMA.md](docs/contracts/WIRE_SCHEMA.md) (every byte format),
  [TESTING.md](docs/architecture/TESTING.md) and [TEST_STRATEGY.md](docs/ops/TEST_STRATEGY.md) (the test tiers and
  purpose ids), [RELEASE.md](docs/ops/RELEASE.md) (branches and tags).

## Build, test and checks

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j && ctest --test-dir build -j8
```

Options: `PP_LEDGER_BUILD_APPS` and `PP_LEDGER_BUILD_TESTS` (on at the top level), `PP_LEDGER_BUILD_HTTP` (off; builds
`pp-http`), `PP_LEDGER_BUILD_TEST_CHAIN` (as the tests: the in-process test chain,
[projects/test-chain](projects/test-chain/DESIGN.md)), `PP_LEDGER_WARNINGS_AS_ERRORS` (on at the top level). The multi-process smoke suites (L0, L1, late join,
image and more) run from `scripts/test/pp_ledger_local_test.sh` ([TEST_STRATEGY.md](docs/ops/TEST_STRATEGY.md));
the `PP_LEDGER_SMOKE_*_PORT` variables move its ports when the defaults are taken
([SETUP.md § Default ports](docs/ops/SETUP.md#default-ports)).

Before a pull request, the checks CI runs (`.github/workflows/build-project.yml`):

- `scripts/check/check_format.sh` (`--fix` to apply), with exactly clang-format 23.1.5 (`CLANG_FORMAT=<binary>` picks
  it; other versions format differently);
- `scripts/check/check_dashboard.sh`, `scripts/check/check_common_cmake_copies.sh` and
  `scripts/check/check_includes.sh`;
- `python3 scripts/check/check_third_party_notices.py` (pp-cpp-common's, copied unchanged): `THIRD_PARTY_NOTICES.md`
  in step with `UPSTREAM.json` and what the build fetches.

CI then builds and tests on Linux, macOS and Windows, and builds the consumer in `cmake/consumers/library`. A draft, or
a pull request that changes no platform file, builds Linux only, so leave the draft before trusting the other two. The
one required check is `required`. `.clang-tidy` is there for a local `clang-tidy -p build`; CI doesn't run it.

## Rules here

- **Nodes never serve or link HTTP.** The beacon, relay and miner speak only the ledger RPC; cpp-httplib is for
  `pp-http` alone. A new node capability is a new RPC request type, plus a `pp-http` route if HTTP needs it
  ([SERVER.md § RPC requests](docs/architecture/SERVER.md#rpc-requests)).
- **The include layout is checked:** public headers are `include/ledger/<folder>/X.h`, private ones `src/<folder>/X.h`.
  A program (`src/program`) reaches the ledger only through `program::Host` and includes only the stored formats.
  `check_includes.sh` enforces both, and holds Amp to its supported surface.
- **Formats:** what WIRE_SCHEMA, LEDGER_STORAGE and the other `docs/contracts/` describe is the chain's history. A
  released format changes only by a new version of itself, and a network's config must keep validating.
- **Two kinds of tags.** `vX.Y.Z` is a product release, cut from `release/X.Y` by the maintainers. `lib-vX.Y.Z` is a
  library pin, tagged on `main` on the merge commit of a green pull request. Library consumers pin `lib-v*`; a
  `release/*` branch pins only a library a release contains ([RELEASE.md](docs/ops/RELEASE.md)).
- **Every compiler is strict.** Warnings are errors everywhere, and Apple clang and MSVC refuse things GCC accepts
  (an unused private field, POSIX names such as `getpid`).
- **A `Roe` holds its value.** A reference bound to `getAccount(id).value()` dangles once the temporary `Roe` goes;
  keep the `Roe` in a named variable.
- **Code style:** everything in `pp::`; files and classes CamelCase, functions camelCase, private members end in `_`;
  one class per file; expected failures return `Roe`.

## Common tasks

| Task | Where to look |
|------|---------------|
| Change a byte format | [WIRE_SCHEMA.md](docs/contracts/WIRE_SCHEMA.md) or [LEDGER_STORAGE.md](docs/contracts/LEDGER_STORAGE.md), with its decision in the owning project |
| Add a node RPC | `include/ledger/client/Client.h`, [SERVER.md § RPC requests](docs/architecture/SERVER.md#rpc-requests) |
| Add a `pp-client` command | `src/app/`, [OPERATION_FILE.md](docs/contracts/OPERATION_FILE.md) for multi-signature ones |
| Change a program | `src/program/`, `include/ledger/program/`, [projects/programs](projects/programs/) |
| Run a network by hand | [docs/ops/SETUP.md](docs/ops/SETUP.md) |
| Add a smoke check | `scripts/test/`, [TEST_STRATEGY.md](docs/ops/TEST_STRATEGY.md) |
| Add a node metric | [NODE_METRICS.md](docs/contracts/NODE_METRICS.md), then `check_dashboard.sh` |
| Move a pin | `cmake/PpPins.cmake` |
| Vendor or fetch third-party code | `UPSTREAM.json` and `THIRD_PARTY_NOTICES.md` in the same pull request |
| Release | [docs/ops/RELEASE.md](docs/ops/RELEASE.md) |
