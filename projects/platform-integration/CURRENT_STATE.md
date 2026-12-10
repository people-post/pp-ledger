# Current state — platform integration

| Capability | Status | Notes |
|------------|--------|-------|
| Design | **Decided** | [DESIGN.md](DESIGN.md), [DECISIONS.md](DECISIONS.md) PI001–PI006 (2026-10-19): one ledger role per pp-node on its mesh runtime, the node's identity, the ledger's own work directory, configured upstreams |
| Shared runtime (pi1) | **Yes** | `Server::runOnHost` serves and calls on a host's Amp runtime (`network::HostedAmpRuntime`); the host keeps runtime-wide settings and advertises `AmpLedgerServer::protocolIds()`; no io-lane call reaches a stopped node — normative in [PLATFORM_INTEGRATION.md § Networking](../../docs/architecture/PLATFORM_INTEGRATION.md#networking), [THREADING.md](../../docs/architecture/THREADING.md) |
| Role runner (pi2) | **Yes** | `RoleRunner`: a role on its work directory until stopped, a fresh server after a rewind, on a host's runtime or its own (a beacon standalone only); `stop()` from any thread or a signal; the apps use it — normative in [PLATFORM_INTEGRATION.md § pp-ledger library shape](../../docs/architecture/PLATFORM_INTEGRATION.md#pp-ledger-library-shape) |
| Mesh as a library (pi3) | **Yes** | The mesh is pp-cpp-mesh v1.0.0; pp-node stays in pp-browser. A host advertises the ledger's protocols while `RoleRunner::Options::onListening` says they are bound (`MeshHost::SetAppProtocols`) |
| Guest view (pi3b) | **Yes** | Library 2.0.0 ([PI007](DECISIONS.md#pi007--pp-ledger-reaches-amp-through-its-guest-view-only), pp-dude capability-repos CR031 step 6): pp-ledger uses Amp's `AmpGuest` only, hosted or standalone; pp-cpp-amp v7.6.0; no wire change |
| Amp v8 (pi3c) | **Yes** | Library 2.1.0 ([PI008](DECISIONS.md#pi008--on-amp-v8-not-sent-is-a-code-and-a-node-of-its-own-serves-as-a-hosted-one), CR031 step 9.3): pp-cpp-amp v8.0.0; `RequestDelivery` on transport errors; `ampBudgets` (a serving node's by default); no wire change |
| pp-node ledger role (pi4) | Not started | Next, in pp-browser: `cmake/PpLedger.cmake` on library 2.0.0 or later (the host hands over `MeshHost::AmpGuest()`), the role in pp-node's config and lifecycle, the two smokes |
