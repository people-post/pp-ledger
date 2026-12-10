# Decisions — platform integration

Agreed with the maintainer on 2026-10-19, after pp-browser's mesh moved to Amp (the first plan had
pp-ledger on TCP, then libp2p at the edge).

## PI001 — A ledger role runs on the node's mesh runtime

**Date:** 2026-10-19
**Superseded by:** [PLATFORM_INTEGRATION.md § Networking](../../docs/architecture/PLATFORM_INTEGRATION.md#networking), [THREADING.md](../../docs/architecture/THREADING.md) rule 6 (normative; this entry keeps the why).
**Decision:** In pp-node a ledger role serves and calls on the node's Amp runtime (`MeshHost`'s
`AmpStack`) through `network::HostedAmpRuntime`, not on a socket of its own.
**Rationale:** Both speak Amp now. One runtime is one UDP port to open and one identity to manage,
and ledger traffic gets the mesh's NAT traversal and circuit relays — it fits a beacon hidden behind
relays.
**Cons:** pp-ledger must live by the host's threading and lifetime (PI006); a seam to keep
(`AmpHost`).
**Alternatives:** A second runtime per node (works almost unchanged; a second port and identity,
no mesh reach for the ledger).

## PI002 — The node's device key is its ledger identity

**Date:** 2026-10-19
**Decision:** On a host the ledger role has the host's identity: pp-node's device ML-DSA key and
its peer id. Standalone relays name a pp-node by that peer id in `beacon` / `beacons` and
`allowedPeers`.
**Rationale:** Follows from one runtime: a runtime has one MSH identity.
**Cons:** A node's ledger role and mesh services share a peer id (and its reputation).

## PI003 — One ledger role per pp-node; keys from files

**Date:** 2026-10-19
**Decision:** A pp-node runs a relay or a miner, chosen in its config — not both. A miner reads its
account keys from files in its ledger work directory, as `pp-miner` does.
**Rationale:** Simple first; both roles in one process may come later, without spending effort on
it now. Files keep pp-node's miner the same as pp-miner (same docs, same tools).
**Alternatives:** Both roles at once (the earlier pp-browser plan); host-held keys
(`ICryptoProvider`, left for pp-browser profiles).

## PI004 — The ledger keeps its own work directory inside the node's

**Date:** 2026-10-19
**Decision:** The role's work directory sits inside the node's data directory and holds pp-ledger's
own `config.json`, keys and data. pp-node's config only chooses the role and points at it.
**Rationale:** pp-ledger stays self-describing: the same files, configuration docs and tools as a
standalone node; nothing to translate.
**Alternatives:** Folding ledger settings into pp-node's config.

## PI005 — Upstreams are configured; discovery later

**Date:** 2026-10-19
**Decision:** A pp-node role's upstreams are configured multiaddrs, as for standalone nodes. Finding
pp-node relays through the mesh directory (`ledger_gateway`) comes later.

## PI006 — On a host, pp-ledger is a guest

**Date:** 2026-10-19
**Superseded by:** [THREADING.md](../../docs/architecture/THREADING.md) rule 6, [AMP_TRANSPORT.md § Modules](../../docs/contracts/AMP_TRANSPORT.md#modules-pp-ledger) (normative; this entry keeps the why).
**Decision:** On a host's runtime pp-ledger never drives it and sets no runtime-wide setting
(advertisement, listen addresses, link limits, refusing unhandled opens): it posts work and binds
and removes its own protocol handlers; the host advertises `AmpLedgerServer::protocolIds()`. Every
call from the io lane into pp-ledger goes through `AmpHost::guard`, so once a node stops none runs.
**Rationale:**
- **The host's runtime outlives the node.** Standalone, a node's runtime stops and joins its pump
  before anything is destroyed; on a host it runs on, so queued work, open channels and late
  replies would reach a destroyed server.
- **Shared settings clobber each other.** pp-node's `MeshHost` replaces the whole advertised list,
  and pp-ledger's own advertising appended to it and never withdrew.
**Cons:** A post from another thread waits for the host's current turn (posted work runs under the
host's io lock); a node's close waits for it too.

## PI007 — pp-ledger reaches Amp through its guest view only

**Date:** 2026-12-09
**Decided at:** pp-dude capability-repos CR031 step 6 (Hongwei, 2026-12-09).
**Decision:** Hosted or standalone, pp-ledger uses only pp-cpp-amp's guest view (`pp::amp::AmpGuest`,
`AmpRuntime::Guest()`, pp-cpp-amp v7.6.0): ports for its two protocols, the io lane, the Amp clock, dial
registration, counts. A host hands over its guest (`HostedAmpRuntime::Host::guest`; pp-cpp-mesh
`MeshHost::AmpGuest()`). A node of its own (`LedgerAmpRuntime`) does the host's part itself — socket,
driver, accepting inbound, refusing unhandled opens, listen address, advertising — through `AmpRuntime`'s
verbs, then hands its servers and clients its own runtime's guest. `AmpHost::guest()` replaces
`runtime()` / `links()`; `AmpLedgerServer` binds on a guest and returns the ports it serves on. No
wire change: one channel per request, the same protocol ids, policies and limits. Library 2.0.0.
**Rationale:**
- **PI006 by type, not by care:** a guest has no verb for what is the host's.
- **One way in:** the same code serves and calls in both modes.
- **Amp's escapes leave at v8** (`Links()`, `WithLiveLink`, `Mux()`, `GetEndpoint()`, the internal
  headers): pp-ledger used them all. A port's session is closed by its link's drop and forgets the
  link, so the client's guard against a channel table torn down under a live session goes too.
**Cons:** A breaking library change (its one consumer, pp-node's ledger role, is not built yet: pi4).
A port per request (one allocation).
**Alternatives:** Keep the host's `MeshRuntime*` until v8; hand over a pair of ports instead of a guest
(dial registration and the lane would then need another way in).

## PI008 — On Amp v8, "not sent" is a code, and a node of its own serves as a hosted one

**Date:** 2026-12-09
**Decided at:** pp-dude capability-repos CR031 step 9 (Hongwei, 2026-12-09: the hard cut; the cleanups found on the
way: "the client keeps 'not sent' by the `PortOpenErr` code, not the message text; the standalone node runs the same
budgets as a hosted one").
**Decision:** pp-ledger moves to pp-cpp-amp v8.0.0 in one change. A transport error carries whether the peer may
have the request (`RequestDelivery`: `NotSent`, or after the write `TimedOut` / `CutOff`), decided by Amp's codes —
a failed open (any `PortOpenErr`) sent nothing; after the write, no reply in time is `TimedOut`, any `ChannelEnd`
but an open refused `CutOff` — and the relay (`E_UPSTREAM_TIMEOUT` for `TimedOut`, else `E_BUSY`) and the load
generator read that, not the text. The relay's replies stay what they were (the wire stays compatible with
released nodes and pp-node release/10.1). A standalone beacon, relay
or miner runs pp-cpp-mesh's serving-node budgets (`ServingNodeLinkBudgets`: 256 per source a second, 16,384
sources, 256 per association, 2,048 opens a peer a second, rekeys 10 s apart), overridable in `ampBudgets`; client
processes keep Amp's defaults. Library 2.1.0: its API only grew (no public signature named a form v8 removed).
**Rationale:**
- **Text drifts, codes do not:** a reworded message silently turned "maybe taken" into "unreachable".
- **Conservative after the write:** a node also resets a request it took and could not answer in time, so an end
  after the write cannot prove the request unread; resending the same bytes is safe either way (LR007).
- **One behaviour hosted or not:** each request opens a channel, so Amp v8's desktop default (64 opens a second from
  a peer) would refuse a busy client or a relay's forwards at a standalone node and not at the same node in pp-node.
**Cons:** A request cut off after its write still reads `E_BUSY` ("unreachable") at a relay's client though it may
have been taken (kept so released clients see the replies they saw; resending is safe). Budgets are one more thing an
operator may have to raise (many clients behind one address); a released peer past them sees its opens refused.
