# AMP ledger transport (pp-ledger)

AMP is the only fleet transport.

Cross-repo context: [platform-integration.md](../architecture/PLATFORM_INTEGRATION.md).

## Planes

| Plane | Role |
|-------|------|
| **AMP (UDP)** | Sole fleet transport for `/pp-ledger/rpc/1.0.0` and `/pp-ledger/rpc-bulk/1.0.0` |
| **HTTP** | Degraded client path via org relay (a client app's; not in this module) |

There is no other transport (no TCP, no DHT).

## Protocol

| Field | Value |
|-------|-------|
| `protocol_id` | `/pp-ledger/rpc/1.0.0` for requests up to 64 KiB (`kMaxSmallRequestBytes`); `/pp-ledger/rpc-bulk/1.0.0` for larger ones (`kBulkProtocolId`: a block, a large record). The client picks by size; a larger body on the small protocol has its channel reset at its first fragment |
| L3 policy | Bulk (`MakeBulkChannelPolicy`), `read_once=true`; `read_timeout` = the call's deadline on the client, 2T on the server ([CONFIGURATION.md](../ops/CONFIGURATION.md#network-timing-fixed)) |
| Payload | Unframed `binaryPack(Client::Request/Response)` — no length prefix |
| Max size | 4 MiB + 64 KiB (`ledger::rpc::kMaxMessageBytes`, Amp's Bulk message): a block of the largest `maxBlockBytes` a chain may set (4 MiB) plus its envelope. The chain sets block sizes; the transport carries them ([WIRE_SCHEMA.md § Block size](WIRE_SCHEMA.md#block-size)) |
| Requests | `BLOCK_ADD` and `TX_ADD` (a block, a record) up to the max size; every other type at most 64 KiB (`kMaxSmallRequestBytes`), refused before it is queued |
| Per peer | At most 16 small requests arriving at once (channel opened, body not complete; `kMaxReceivingPerPeer`) and 2 large ones in progress (arriving, or waiting for their answer; `kMaxBulkReceivingPerPeer`): one more is answered `E_RATE_LIMITED` at once, so a peer cannot make a node buffer more than that. Clients keep to it: every client on a runtime shares limits of 16 and 2 in flight per peer, the rest waiting their turn (`InFlightLimit`, load-resilience LR007). A node's own chain work (`Client::isChainDuty`: blocks, pulls, sync) keeps 4 of the 16 places and 1 of the 2 that other requests cannot take, and goes first; at most 256 (16 large) other requests wait per peer, and one more is answered `E_BUSY` at once (LR009) |
| Per node | At most 8 large requests in progress from all peers (`kMaxBulkReceivingTotal`): one more is answered `E_BUSY` at once — the client reads the refusal before it sends its body, so a flood of large bodies cannot fill the node's socket or its request queue and starve every other peer (load-resilience LR008). A peer outside `allowedPeers` is refused when its large request's channel opens, before its body arrives |
| Envelope | `Request` version 2: `version`, `type`, `payload`, `deadlineMs` (how long the client waits; 0 unknown). `Response` version 2: `version`, `errorCode`, `payload` (the reply, or the error message), `retryAfterMs`. Version 1 (without the last field) is still read |
| Deadline | A node does not serve a request whose `deadlineMs` passed while it waited (`E_EXPIRED`); a relay forwards with what remains less a margin (a tenth, 250 ms to 2 s), half the default timeout when the client sent none (LR006) |
| Error codes | `1`, `3`: an error (the message says which). Overload and deadline (LR007) — the request was not done, or (13) may have been; the same bytes may be sent again, after `retryAfterMs` when given: `10` `E_BUSY` (queue full, stopping, upstream unreachable), `11` `E_RATE_LIMITED`, `12` `E_POOL_FULL` (the pool, or the payer's share; `retryAfterMs` ≈ the slots to drain it), `13` `E_UPSTREAM_TIMEOUT` (a relay's upstream did not answer in time: it may have taken it), `14` `E_EXPIRED`. `20` `E_ACCOUNT_NOT_FOUND`: `ACCOUNT_GET`, the node holds no such account (a client before it reads it as `3`). `21` `E_DUPLICATE_ID`: `TX_ADD`, the chain holds this account's transaction with the same idempotent id in its window — the same transaction sent again is already in a block, whichever node checked it (a relay checking a transaction itself answers it too); `22` `E_TX_INVALID`: `TX_ADD`, this node never admits these bytes — unreadable to this node's build (a node of a newer library may read them: rebuilding alike loops), of a type only a leader or a genesis writes, or its window ended by the node's clock (build a new record). `23` `E_TX_REFUSED`: `TX_ADD`, the chain's rules refuse the record at the node's state — the signatures against the signer's keys as the chain holds them, the fee, the funds, the accounts it names, a program's check; the same bytes are refused until that state changes. Not named (`1`): a window not open yet, a node stood down or halted, its own failures. Both are the node's word at its tip, not a proof: a client decides on what it can check itself (the accounts, the config, its window). A relay passes all four down as they are; a client before them reads them as `3`, and a node before them answers `1` — a valid answer still, so nothing depends on every node naming them |
| Not sent, or maybe | A call that fails in the transport says how far the request got (`RequestDelivery` on the error; `Client::maybeSent`, `Client::timedOut`), decided by Amp's codes, never by the message: a channel that did not open (any `PortOpenErr`) sent nothing (`NotSent`); after the request was written, a reply that did not come in time (`TimedOut`) or a channel that ended first (`CutOff`: any `ChannelEnd` reason but an open refused) may have delivered it. A relay answers `E_UPSTREAM_TIMEOUT` for `TimedOut` and `E_BUSY` for the others — the replies it gave when the message's text decided |
| Amp budgets | A node of its own runs a serving node's (as a hosted one does under its host): a peer may open 2,048 channels a second — each request opens one, so that bounds a peer's request rate — and a source 256 datagrams a second before it has a session ([CONFIGURATION.md § `ampBudgets`](../ops/CONFIGURATION.md#ampbudgets-any-role)). A request past them is refused as a channel not opened (not sent) |
| Replies | One the max size cannot carry is replaced by an error reply (not a silent timeout). `TX_PULL` returns at most a block's worth of bytes (`maxBlockBytes`), `TX_GET_BY_WALLET` pages whole blocks within it |

## Topology (uniform upstream)

Beacon, relay, and miner expose the **same** `/pp-ledger/rpc/1.0.0` handler surface. Downstream
participants do **not** distinguish relay from beacon on the wire — config fields such as
`beacons[]` (miner) and `beacon` (relay) name **opaque upstream endpoints** only.

- **Gateways** (relay, edge relay, a relay on a host): cache chain data, forward mutating RPCs upstream,
  and may chain (`relay → relay → …`).
- **Terminal beacon**: the only node that **realizes** authoritative mutations (e.g. commits
  `BLOCK_ADD` to the canonical chain). A gateway must not return success on a mutating RPC unless
  its upstream path succeeded (write-through).
- **Reads** (`BLOCK_GET`, `ACCOUNT_GET`, …): gateways serve from their own replica.

Ops chooses what sits behind each multiaddr; miners and clients validate **chain state**
(validation at every node, the network anchor, checkpoints), not peer role.

Topology: [LEDGER_TOPOLOGY.md](../architecture/LEDGER_TOPOLOGY.md).

## Dependency

pp-cpp-amp comes in via CMake, pinned to a release tag in `cmake/PpPins.cmake` (v9.8.1 or later:
the guest view, its internal headers off a consumer's include path, `ChannelSession::Send` and a
closed callback that is told a `ChannelEnd`, budgets on by default, and the request/reply server); `PP_CPP_AMP_SOURCE_DIR` or
`PP_SIBLINGS_DIR` overrides the pin ([PLATFORM_INTEGRATION.md § Dependencies](../architecture/PLATFORM_INTEGRATION.md#dependencies)). pp-ledger uses Amp's guest view only (`pp::amp::AmpGuest`,
[PI007](../../projects/platform-integration/DECISIONS.md#pi007--pp-ledger-reaches-amp-through-its-guest-view-only)), standalone or on a host: a port per protocol (`ProtocolPort`). The server serves each, every
inbound channel arriving bound with its protocol's inbound policy, the peer's authenticated PeerId
beside it; the client opens one channel per request by the peer's dial key (`RegisterEndpoint`),
on its link or after dialing it. None of Amp's internal headers (its `docs/HOST_API.md`) is
included (`scripts/check/check_includes.sh`).

**Ownership:** Amp supplies L1–L3 transport only (`LedgerRpcChannelPolicy` lives in this repo). Chain tip/range sync, checkpoints, and RPC codecs stay in pp-ledger — do not push ledger sync or BitTorrent-style piece swarm into Amp. See [pp-cpp-amp OWNERSHIP](https://github.com/people-post/pp-cpp-amp/blob/main/docs/architecture/OWNERSHIP.md).

## Modules (pp-ledger)

| File | Role |
|------|------|
| `network/LedgerRpcProtocol.h` | Protocol id, channel policy factory, limits |
| `network/AmpLedgerServer.*` | Serves both protocols on a guest's ports with pp-cpp-amp's request/reply server (`pp::amp::RequestServer`, v9.8.1 or later): the ledger's per-lane limits, admission and refusals as its options (`Ports`: serving until unbound) |
| `client/AmpLedgerTransport.*` | `ILedgerTransport` over AMP |
| `network/AmpHost.*` | The runtime servers and clients run on (its guest view, post, io-thread check, in-flight limits, guarded io-lane calls) |
| `network/LedgerAmpRuntime.*` | `AmpHost` of a standalone binary: its own `AmpStack`, socket, identity and pump thread, and the host's part (accept, refuse unhandled opens, listen address, advertising) |
| `network/HostedAmpRuntime.*` | `AmpHost` over a host's guest view: the host's socket, identity and driver |
| `network/ServerAmpSupport.*` | `Server::startAmpServer` glue (own runtime or hosted) |
| `network/amp/AmpIdentity.*` | Identity + multiaddr config helpers; the PeerId is pp-cpp-crypto's `PeerIdFromMlDsaPublicKey` (links: pp-cpp-amp's `PeerIdFromIdentityKey`) |

## Server config (AMP)

**Beacon** (`config.json`):

```json
{
  "host": "0.0.0.0",
  "port": 8517,
  "ampKey": "keys/amp-identity.txt",
  "networkId": "pp-testnet-1",
  "allowedPeers": ["12D3KooW…"]
}
```

`allowedPeers` is the PeerIds this node serves, besides its own upstreams; leave it out to serve anyone. A peer outside
the list is refused before its request is queued (HEALTH is answered to anyone). The environment's
`PP_LEDGER_ALLOWED_PEERS` sets the same list. The older `whitelist` key (IP addresses, from the TCP transport) is no
longer read: a config that still has it gets a warning at start, and no filtering from it.

`port` is the **UDP** listen port. `amp-identity.txt` is created on `pp-beacon --init`.

**Miner**:

```json
{
  "minerId": 1,
  "keys": ["key.txt"],
  "host": "0.0.0.0",
  "port": 8518,
  "beacons": [
    "/ip4/127.0.0.1/udp/8519/adp/2/p2p/<upstream-peer-id>"
  ]
}
```

`beacons[]` lists one or more upstream ledger endpoints (relay or terminal beacon), each an ADP multiaddr string.

Optional network anchor (see [LEDGER_TOPOLOGY.md](../architecture/LEDGER_TOPOLOGY.md#network-anchor)):

```json
"networkAnchor": {
  "networkId": "pp-testnet-1",
  "genesisHash": "<hex>",
  "trustedCheckpointId": 0
}
```

**Relay** (default port 8519):

```json
{
  "port": 8519,
  "keys": ["keys/amp-identity.txt"],
  "beacon": "/ip4/127.0.0.1/udp/8517/adp/2/p2p/<upstream-peer-id>"
}
```

Relay `beacon` is a single **upstream** endpoint (terminal beacon or another relay).

On startup, each server logs its listen multiaddr. Copy that multiaddr into downstream
`beacons[]` / relay `beacon` configs as needed.

A multiaddr names the host by address or by name:

```text
/ip4/<ipv4>/udp/<port>/adp/2/p2p/<peer id>
/ip6/<ipv6>/udp/<port>/adp/2/p2p/<peer id>
/dns4/<host>/udp/<port>/adp/2/p2p/<peer id>     an IPv4 address of <host>
/dns6/<host>/udp/<port>/adp/2/p2p/<peer id>     an IPv6 address
/dns/<host>/udp/<port>/adp/2/p2p/<peer id>      either
```

The segment after `adp` is the Amp wire version (`2`). The older `1.0.0` form still parses (the
version is then settled when dialing); an address naming another wire version is refused.
A node on wire 2 (pp-cpp-amp 4.0 and later) refuses a wire-1 peer, so a fleet's nodes and its
clients move to a new wire together.

A name is resolved when it is dialed (Amp, off the network thread), kept for a minute, and looked
up again after a failed dial, so a node that moves to another address under the same name is
followed without a config change. The peer id still authenticates the node: whoever answers at the
name must hold its identity key.

## Client (`pp-client`)

Pass the target ADP multiaddr as `-H` / `--host`:

```bash
pp-client -b -H '/ip4/127.0.0.1/udp/8517/adp/2/p2p/...' status
```

## Related

- [LEDGER_TOPOLOGY.md](../architecture/LEDGER_TOPOLOGY.md) — network topology (uniform upstream, realization, sync)
- pp-cpp-amp [KEEPALIVE.md](https://github.com/people-post/pp-cpp-amp/blob/main/docs/architecture/KEEPALIVE.md) — NAT link maintenance (v0.1.2+)
- pp-cpp-amp `MemoryDatagramIo::SetReorderWindow` — in-process datagram reorder (v0.1.3+)
- Fleet integration (a ledger role on a host, a client app's): deferred to WS3+
