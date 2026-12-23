# Finality — decisions

Rationale for [DESIGN.md](DESIGN.md). When behaviour ships, promote it into `docs/contracts/` and mark
the entry **superseded by** that doc.

## FN001 — A finality bound in the chain config

**Date:** 2026-10-20
**Superseded by:** [WIRE_SCHEMA.md § Config updates](../../docs/contracts/WIRE_SCHEMA.md#config-updates) and [BEACON_AUTHORITY.md § Rewind](../../docs/contracts/BEACON_AUTHORITY.md#rewind) (normative; this entry keeps the why).
**Decision:** `BlockChainConfig.finalitySeconds`, 24 hours by default, from 1 hour to 30 days, set at
genesis and changed by `T_CONFIG` like any config.
**Rationale:** Services that move value off the chain need a time after which a block stands; it must
be the chain's (every node and every service agree on one number), not a constant compiled in. The
owner's call: 24 hours for now, changeable once the network runs. The floor keeps a change from removing
the network's way back from a takeover; the ceiling keeps "final" meaning something.
**Alternatives:** The seven-day constant (`kMaxAutomaticRewind`: not the chain's, and approval reaches
past it); a fixed number of blocks (slots, not blocks, measure time: an idle chain makes few blocks).

## FN002 — A block keeps the bound it was committed under

**Date:** 2026-10-20
**Superseded by:** [WIRE_SCHEMA.md § Config updates](../../docs/contracts/WIRE_SCHEMA.md#config-updates) and [BEACON_AUTHORITY.md § Rewind](../../docs/contracts/BEACON_AUTHORITY.md#rewind) (normative; this entry keeps the why).
**Decision:** A block's finality time is its slot's start plus the bound in force for it. The finalized
height is the highest block such that it and every block below it are past their finality times.
**Rationale:** A service relies on "final" once it holds: raising the bound must not make a final block
undoable again. Prefix-closed, a lowered bound cannot make a block final before the blocks under it —
a rewind drops a suffix.
**Alternatives:** The bound in force now for every block (a raise would reopen history).

## FN003 — Nodes rewind on their own only above the finalized height; deeper is an operator's emergency

**Date:** 2026-10-20
**Superseded by:** [WIRE_SCHEMA.md § Config updates](../../docs/contracts/WIRE_SCHEMA.md#config-updates) and [BEACON_AUTHORITY.md § Rewind](../../docs/contracts/BEACON_AUTHORITY.md#rewind) (normative; this entry keeps the why).
**Decision:** A rewind that drops no final block happens on its own, as today's within-seven-days.
One that drops a final block waits for the operator's approval (`--approve-rewind`), alerts, and is
reported (`crossedFinality`).
**Rationale:** The owner's call: recovering history lost to an undetected takeover is a decision for
the chain's human operators, so the emergency stays. Services treat the bound as solid and carry that
rare risk; the report tells them it happened.
**Alternatives:** A hard limit, no approval past the bound (a takeover noticed late could never be
undone).

## FN004 — A verifying gateway in pp-http for services in other languages

**Date:** 2026-10-20
**Superseded by:** [VERIFIED_API.md](../../docs/contracts/VERIFIED_API.md) (normative; this entry keeps the why).
**Decision:** pp-http gains `/v1/`, answering only what it verified from a pinned genesis hash: the
authority, signed tips, blocks under them, account proofs. Its existing routes stay as they are.
**Rationale:** The bank and the exchange are TypeScript. Verification stays in the C++ the ledger tests
and maintains; services get a narrow JSON API. pp-http already is the client's HTTP face.
**Alternatives:** A Node addon binding `pp::Client` (native code inside a money service: a crash is the
service's; per-platform builds; releases tied together); a TypeScript port (two verifiers that drift);
calling `pp-client` (slow, fragile); WebAssembly (later, for browsers).

## FN005 — Balances by height, from account proofs of touched accounts

**Date:** 2026-10-20
**Superseded by:** [VERIFIED_API.md](../../docs/contracts/VERIFIED_API.md) (normative; this entry keeps the why).
**Decision:** The gateway follows verified blocks; for each tip it proves the watched accounts the new
blocks' records name, and records their balances at that height; a rewind drops what it recorded above
the cutover.
**Rationale:** A service needs balances at two heights — final and recent — and nodes prove an account
only at their tip. Proofs give balances from the state root, as a wallet reads them; only touched
accounts are proven, so thousands of watched accounts cost nothing while idle.
**Alternatives:** Proving every watched account at every tip (cost grows with the pool); re-executing
records to track balances (a second implementation of the rules: fees, renewals, recovery).

## FN006 — A gateway beside each service

**Date:** 2026-10-20
**Superseded by:** [VERIFIED_API.md](../../docs/contracts/VERIFIED_API.md) (normative; this entry keeps the why).
**Decision:** The gateway runs in the service's pod, on localhost (optionally a bearer token); its
history in its own data directory.
**Rationale:** Each service verifies for itself; a shared gateway would be one more party to believe,
and one more network path to guard.
**Alternatives:** One shared internal gateway (fewer processes, a trusted middleman).

## FN007 — Each block's header carries when it is final

**Date:** 2026-10-20
**Decision:** The block header gains `finalAt`: the later of the block below's `finalAt` and this block's
slot start plus the `finalitySeconds` in force at its epoch (genesis: its slot start plus genesis's).
The producer sets it at seal; every node checks it where it checks the state root (a block with another
value is refused). A node's finalized height is the highest block whose `finalAt` has passed; the
gateway reads it from the headers it verified.
**Rationale:** Security first (the owner's call). Finality was computed from the bound history, which a
client learns from a node's authority proof: a proof that left out a config update raising the bound
could not be seen, and a gateway would call blocks final early. In the header, every signed tip vouches
for it — no history, no config decoding, nothing to leave out. A running maximum makes it prefix-closed
by construction (FN002), and one header says when everything below it is final, so blocks below a
gateway's start need no guess.
**Alternatives:** The config in force committed to the state root, proven like an account (gives the bound
now, not the bounds of the blocks below a start); `finalitySeconds` alone in each header (a client would
still take the running maximum over blocks it does not hold); keeping the history and cross-checking the
node's STATUS (catches only a node that lies inconsistently).

## FN008 — Services follow their own relay; no verifying gateway

**Date:** 2026-10-21
**Supersedes:** FN004–FN006.
**Decision:** The verifying gateway (pp-http `/v1/`, `pp_gateway`) is removed. A service runs its own
relay and reads it through pp-http's stateless `/api/chain/` (status with the finalized height, blocks
as transfers, balances; [SERVICE_API.md](../../docs/contracts/SERVICE_API.md)); it credits from the
blocks it follows, final at or below the finalized height, and walks back on a rewind by `previousHash`.
**Rationale:** Every service can run a relay, and a relay already verifies the chain in full. The
gateway was a second implementation of the node's authority and finality rules, which drifted (a held
certificate it did not re-check after an admin change) and made pp-http — the thin helper beside the
servers — stateful and security-critical. One verifier, in the node, is less to get right.
**Alternatives:** Keep the gateway (two implementations to keep in lockstep); move it into a binary of
its own (less exposure in pp-http, the same duplication); per-request proofs only (`pp-client
verified-account`: kept, for a one-off check from a node one does not run).

## FN009 — A client that takes no node's word reads finality under a signed tip, at the tip's slot start

**Date:** 2026-12-23
**Status:** Accepted on review (2026-12-23, built in lib-v7.2.0), as it changes nothing the chain does.
**Decision:** `verify::finalUnderTip(trail, tip, blocks)` (`ledger/chain/ClientVerify.h`) gives the highest of
`blocks` that `tip` shows final. It checks first, itself, what it reads: the tip by the authority trail
(`AuthorityTrail::verifyTip`), then the headers under it (their hashes and links; it reads no record, so a caller may
clear them). A block is final when its `finalAt`
(FN007) is at or before the start of the tip block's slot, `genesisTime + slot × slotDuration` (slot timing is fixed
at genesis). The rule is a program's finalized slot (PROGRAMS § 9.3) with the tip's block in place of the one that
includes the call. A service that does not take its relay at its word credits only at or below that block;
SERVICE_API names it. For such a service a relay's `finalizedHeight` is neither an upper nor a lower bound, only a
place to start probing (from review: searching only below it lets a relay that reports it low hold the final block
down).
**Rationale:** FN008 lets a service take its own relay's `finalizedHeight`. A service whose design says a wrong
relay may stop it but not move its money needs finality it checks itself, as it checks accounts. Its own clock would
let a skewed clock decide early. A distance in slots from the bound in force would be wrong once a lowered bound is in
force, since `finalAt` is a running maximum that carries a larger bound forward, and it is the history-based reading
FN007 removed. The tip's slot start is in a header the beacon's signature covers, so a relay can neither move it nor
`finalAt`; a stale tip only makes less final. The call takes the trail and the tip and checks them itself, so a
caller can't get "final" out of an unchecked answer by mistake. It is a pure function, not a second verifier that
follows the chain (FN008's concern with the gateway): the same comparison the node makes, with a time a signed tip
vouches for.
**Cost:** a block turns final only once a tip lands past its `finalAt`: on a quiet network a due miner's block (a
day by default), the next heartbeat (an epoch by default then; about 5 minutes on a new network since FN011), or
the next record a caller sends. The blocks must reach down to the final one, some 12,000
headers at a day's bound with a block every slot: a one-shot check (`pp-client`) or a backstop, not something to
rebuild at every step. A caller that steps often holds the links it checked and probes few blocks.
With it, two client checks a block's hash alone did not give (from review): `checkBlocksUnderTip` checks each
block's records against its `txRoot`, since the hash covers the header only and a relay could serve a true header
with a record left out; and `verify::transfersTo`, the transfers to an account in a checked block, by the filter
`TRANSFERS_TO` uses, so a client counts what the node lists.
**Alternatives:** The client's clock against `finalAt` (no node's word, but the clock's); a distance in slots (wrong
after a lowered bound); a type that marks checked blocks (a larger change to `Client`; the call checking for itself
is the smallest step to the same end).

## FN010 — The beacon names the final block with each tip

**Date:** 2026-12-23
**Status:** Accepted (Hongwei, 2026-12-23). It adds a signed format, frozen once released, and needs a node release on
each network.
**Decision:** With each tip it signs, the beacon signs a statement naming the final block as of the tip block's slot
start (FN009's rule): `Client::SignedFinal` v1 over `"pp-ledger/signed-final/v1"`, served beside the tip under a new
`STATUS` key `signedFinal`. Relays check it against their own headers and pass it on unchanged. A mismatch is
refused and reported, not a halt; so are two validly signed statements for one tip that name different final blocks
(a final equivocation, a provable fault of the key). A relay that withdrew statements after a fault serves
`STATUS.finalFault` (the generation), so a client tells it from a relay that serves none; the flag changes the
reason shown, never what counts final. A client verifies a statement with the tip (`verify::finalOfTip`); with none
served, it falls back to FN009, or counts nothing final, never to a relay's `finalizedHeight`. That rule is for a
client that checks; FN008 stands for a service reading its own relay. The payments at or below the final block need
no format change: blocks checked against their `txRoot` and `verify::transfersTo` (FN009); a cheaper proof is a later
decision, not a precondition. A refusal shows in `HEALTH.finalFault` and the gauge `pp_ledger_final_fault`; a
statement whose tip the relay has not adopted waits (lag is not a mismatch). A node's own `finalizedHeight` moves by
its clock, a checking client's by blocks, so on a quiet chain the two differ by up to one heartbeat (or about a day
where a due miner makes the block): not a fault. A short heartbeat (FN011) keeps the difference small.
[DESIGN.md](DESIGN.md) § Finality a client checks.
**Rationale:** FN009 makes the client rebuild the final block from up to 370,000 headers at the 30-day bound. A
statement makes it one verified read at any bound, with no state in the client. The beacon computes it from headers it
already signs, every relay can recompute it, and a client that takes the beacon's signature for the chain trusts
nothing new.
**Alternatives:** A run of headers the client holds and extends (state in every client, its own rewind rules, close to
what FN008 removed); a second `SignedTip` version carrying the final block (every reader refuses another version, and
the tip sits in the tip file and in equivocation evidence); a relay's `finalizedHeight` (the relay's word).

## FN011 — New networks start with a heartbeat of about 5 minutes

**Date:** 2026-12-23
**Status:** Accepted (Hongwei, 2026-12-23); separate from FN010, so each is accepted alone.
**Decision:** The default `heartbeatSlots` for a new network (`defaultConfig`, the beacon's `--init`) is about 5
minutes of slots (43 at 7 s), not an epoch. A running network changes by a `T_CONFIG` signed by the genesis quorum, in
force from the next epoch boundary: operations.
**Rationale:** Finality by the tip (FN009, FN010) moves only when a block lands, so on a quiet chain the heartbeat is
how late a payment turns final for a client that checks. The rule behind the number: well under the shortest finality
bound (an hour) and under an hour, since a service may admit a payer for an hour past a payment's `finalAt`. Cost: an
empty block is 3,647 bytes (measured on the test chain), some 1.05 MB a day at 5 minutes on a chain with nothing else
to seal. It also lets a client read a tip older than a few heartbeats as stale. [DESIGN.md](DESIGN.md) § Finality a
client checks (A quiet network).
**Alternatives:** The beacon signs a statement as of a later slot on the same tip (finality moves with time and no
block): the slot carries only the beacon's clock, where a block's slot is checked by every node; the statement
becomes a function of (tip, slot); and it serves FN010 clients only, not FN009's. A shorter heartbeat, a minute
(about 5 MB a day): more bytes for little the hour does not already give. The epoch (today): up to a day of wait where
miners are due, a week where none is.
