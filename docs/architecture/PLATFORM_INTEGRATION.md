# PP platform integration — cross-repo architecture

How pp-ledger relates to the repositories it depends on, and what a program embedding it gets. Planned integration
(a ledger role on a host's Amp runtime): [projects/platform-integration](../../projects/platform-integration/DESIGN.md).

| Repo | Role |
|------|------|
| [pp-cpp-common](https://github.com/people-post/pp-cpp-common) | `Value` / `Object` / `FiFoMap`, JSON, `Logger`, `Module`, `Roe`, binary serialization |
| [pp-cpp-crypto](https://github.com/people-post/pp-cpp-crypto) | libsodium, ML-DSA, ML-KEM |
| [pp-cpp-amp](https://github.com/people-post/pp-cpp-amp) | Amp transport: ADP (UDP), MSH handshake, channel mux, link manager |
| [pp-cpp-core](https://github.com/people-post/pp-cpp-core) | pp-client only: the card and shared files (`pp_core_people_card`, through its `cmake/PpCoreCard.cmake`: no mesh code, curl or OpenSSL). The libraries never link it |
| **pp-ledger** (this repo) | Standalone ledger: `pp-beacon`, `pp-relay`, `pp-miner`, `pp-client`, optional `pp-http` |

---

## Dependencies

| Repo | Depends on |
|------|------------|
| pp-ledger | pp-cpp-amp, pp-cpp-crypto, pp-cpp-common |
| pp-cpp-amp | pp-cpp-crypto, pp-cpp-common |
| pp-cpp-crypto | pp-cpp-common |

Every pin is one line in `cmake/PpPins.cmake` (a release tag on the dependency's `main`), read through
`cmake/PpFetchPin.cmake`, a byte copy of pp-cpp-common's (`scripts/check/check_common_cmake_copies.sh`
checks it). `cmake/PpLedgerDeps.cmake` adds them in order:

| Repository | Used for | Skipped when |
|------------|----------|--------------|
| pp-cpp-common | everything | `pp_common` already defined |
| pp-cpp-crypto | everything | `pp_crypto` already defined |
| pp-cpp-amp | everything | `pp_amp_l1` already defined |
| pp-cpp-core | the apps (`PP_LEDGER_BUILD_APPS`): `pp-client`'s card alone, and `pp-http`'s `pp::http` (`PP_LEDGER_BUILD_HTTP`) | its targets already defined |
| pp-cpp-third-party | googletest (`PP_LEDGER_BUILD_TESTS`) | `GTest::gtest` already defined |

`-D<PREFIX>_GIT_TAG=…` moves one tag, `-D<PREFIX>_SOURCE_DIR=…` builds one repository from a checkout
(`PP_CPP_AMP_SOURCE_DIR`, …), and `-DPP_SIBLINGS_DIR=..` builds every one from sibling checkouts.

---

## pp-ledger library shape

**Targets** (`cmake/PpLedgerTargets.cmake`): `pp::ledger_common`, `pp::consensus`,
`pp::network`, `pp::ledger`, `pp::client`, `pp::chain_types`, `pp::chain`, `pp::operation`,
`pp::server`, and `pp::ledger_test_chain` (a ledger in the caller's process for tests, built with
`PP_LEDGER_BUILD_TEST_CHAIN`: [projects/test-chain](../../projects/test-chain/DESIGN.md)). `pp::operation` (operation files) needs only `pp::chain_types`, `pp::ledger` and
`pp::ledger_common`: an app that must not reach the network links it alone. `pp_ledger_amp` (static,
no alias) holds the Amp binding and is linked by `pp_client` and `pp_server`.

**Options:** `PP_LEDGER_BUILD_APPS` and `PP_LEDGER_BUILD_TESTS` (ON at top level, OFF when
embedded), `PP_LEDGER_BUILD_HTTP` (OFF), `PP_LEDGER_BUILD_TEST_CHAIN` (as `PP_LEDGER_BUILD_TESTS`: a consumer's tests
turn it on; never a product), `PP_LEDGER_WARNINGS_AS_ERRORS` (ON at top level; when
embedded, the parent's `PP_WARNINGS_AS_ERRORS`, else OFF).

**Embedding** (pp-specs cpp-source-layout § 8): another project takes pp-ledger with `FetchContent` or
`add_subdirectory` and links the targets above. pp-ledger sets none of its dependencies' options and
adds no tests, tools or apps of its own by default. A pin the parent made first wins: its pp-cpp-common,
pp-cpp-crypto, pp-cpp-amp and googletest are reused (pp-ledger's `cmake/PpPins.cmake` tags are then
ignored), and so is its CLI11 when it builds the apps. `cmake/consumers/library/` is such a project, and
CI configures and builds it. Paths are the project's own (`PROJECT_SOURCE_DIR`). Public headers are under `include/ledger/` and every target exports
only `include/`: include them with the prefix (`#include "ledger/operation/Operation.h"`); the rest
are private ([FOLDER_DEPENDENCY.md § Includes](FOLDER_DEPENDENCY.md#includes)).

**Running a role** (`ledger/server/RoleRunner.h`, `pp::ledger::RoleRunner`): what each app's `main()` does — run a
beacon, relay or miner on its work directory (its own `config.json`, keys and data) until stopped,
with a fresh server after each restart (a rewind). `run()` blocks; `stop()` is one atomic store,
safe from any thread or a signal handler, and also holds when it comes between two servers. With
`Options::host` the role runs on a host's Amp runtime (`Server::runOnHost`), handed over as its guest
view (`pp::amp::AmpGuest`; [§ Networking](#networking)); a beacon runs standalone only. It installs no signal handler and sets no log level: those are the process's. A
host runs it on a thread of its own and joins it after `stop()`, before stopping its runtime.
`Options::onListening` tells the host, on the role's thread, when the ledger's protocols are bound
(`true`) and when they are about to be unbound (`false`, at each stop — a restart binds them again):
the host advertises `AmpLedgerServer::protocolIds()` in between. It refuses opens for protocols
nothing serves, so advertising earlier only earns peers refusals.

```cpp
pp::ledger::RoleRunner::Options options;
options.role = pp::ledger::RoleRunner::Role::Relay;          // or Miner
options.workDir = nodeDataDir + "/ledger";
options.host = pp::network::HostedAmpRuntime::Host{host.AmpGuest(),
                                                  [&host] { return host.AmpListenMultiaddr(); }};
options.onListening = [&host](bool listening) {     // host: the program's own runtime owner
  host.SetAppProtocols(listening ? pp::network::AmpLedgerServer::protocolIds()
                                 : std::vector<std::string>{});
};
pp::ledger::RoleRunner runner(std::move(options));
std::thread ledger([&runner] { runner.run(); });
// … at shutdown:
runner.stop();
ledger.join();   // then stop the host's runtime
```

The role reads `PP_LEDGER_*` environment variables as a standalone node does.

**`src/common`** (`pp_ledger_common`) keeps only ledger-specific pieces: `Crypto`, `Meta`
(an alias of pp-cpp-common `Object`), `BinaryPack` wrappers, `Service`, `ThreadSafeQueue`,
`Utilities` (ML-DSA helpers, JSON loading). Everything generic comes from pp-cpp-common. Vendored:
CLI11 and cpp-httplib (HTTP only).

**Crypto:** accounts and transactions are signed with **ML-DSA-65** only (`Crypto::TK_ML_DSA_65`).

---

## Networking

All ledger traffic is Amp over UDP ([AMP_TRANSPORT.md](../contracts/AMP_TRANSPORT.md)):

```text
UDP → ADP → MSH (ML-DSA identity) → channel /pp-ledger/rpc/1.0.0 → binaryPack Client::Request
```

- One handler table for every role: `Server::handle` / `handleLater` per request type, served
  by `Server::serveRequest`. Topology rules:
  [LEDGER_TOPOLOGY.md](LEDGER_TOPOLOGY.md).
- Client side: `ILedgerTransport` (unframed request / response bytes) with `AmpLedgerTransport`
  (threaded over an `AmpHost`, or caller-driven for tests).
- **Amp's guest view only** ([PI007](../../projects/platform-integration/DECISIONS.md#pi007--pp-ledger-reaches-amp-through-its-guest-view-only); library 2.0.0): pp-ledger reaches
  Amp through `pp::amp::AmpGuest` (`AmpHost::guest()`) on a host's runtime and on its own alike —
  ports for its two protocols (`AmpLedgerServer` serves them, `AmpLedgerTransport` opens one channel
  per request by the peer's dial key), the io lane, the Amp clock, dial registration, counts. It
  includes none of Amp's internal headers (`scripts/check/check_includes.sh`; since Amp v8 they are
  off a consumer's include path). A node of its own
  (`LedgerAmpRuntime`) does the host's part itself through `AmpRuntime`'s verbs — the socket and
  driver, accepting inbound associations, refusing opens nothing serves, its listen address,
  advertising `AmpLedgerServer::protocolIds()` once served, a serving node's budgets (as a host
  sets them for a hosted ledger; `ampBudgets`) — then hands its servers and clients its runtime's
  guest.
- **On a host's runtime** (`Server::runOnHost`, `network::HostedAmpRuntime`): a node serves and
  calls on another program's Amp runtime, which hands over its guest view, with its socket,
  identity and listen address; the configured `port`, identity key and `ampBudgets` go unused. The
  host keeps the runtime-wide settings: it drives the runtime, advertises
  `AmpLedgerServer::protocolIds()` with its own protocols while the node's ports serve them (`Server::setOnListening`), sets listen addresses, link limits and
  refusing unhandled opens. A guest cannot touch them; pp-ledger only serves its protocols and
  stops, and no io-lane call reaches a stopped node ([THREADING.md](THREADING.md) rule 6).
  `InProcessLedgerTransport` exists but nothing uses it yet.
- Peers are curated ADP multiaddrs (`/ip4/…/udp/…/adp/2/p2p/<PeerId>`); there is no DHT or
  open discovery.
- pp-ledger contains no libp2p; a node's PeerId is the PeerId of its ML-DSA-65 key, derived by
  pp-cpp-crypto (`pp::PeerIdFromMlDsaPublicKey`, shared with pp-cpp-amp's links), so a relay on a
  host has the host's peer id for the ledger as for everything else the host runs.

---

## Runtime today

| Role | Where it runs |
|------|---------------|
| Beacon, relay, miner, client | Standalone pp-ledger binaries only |
| HTTP / MCP proxy | `pp-http` (built with `PP_LEDGER_BUILD_HTTP`): loopback by default; talks to one relay (`--beacon`) and one miner (`--miner`) over Amp with an ephemeral identity |

Packaging: one image `ghcr.io/people-post/pp-ledger` with all binaries; `deploy/compose.yml` runs
beacon, relay, miner and http ([deploy/README.md](../../deploy/README.md)). CI builds on
ubuntu-24.04, macos-15 and windows-2022 (`scripts/ci-build.sh`).
