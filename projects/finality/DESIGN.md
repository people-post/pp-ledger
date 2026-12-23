# Finality — a rewind bound on the chain, and a verifying gateway

**Status:** built. The bound (fn1) is normative in [WIRE_SCHEMA § Config updates](../../docs/contracts/WIRE_SCHEMA.md#config-updates) and [BEACON_AUTHORITY § Rewind](../../docs/contracts/BEACON_AUTHORITY.md#rewind); since fn4 each header carries when it is final (FN007). The verifying gateway below (fn2, fn3) was removed (FN008): services follow their own relay ([SERVICE_API.md](../../docs/contracts/SERVICE_API.md)); its sections stay as the record of why it was built. Phases: [PHASES.md](PHASES.md) · decisions: [DECISIONS.md](DECISIONS.md) ·
status: [CURRENT_STATE.md](CURRENT_STATE.md).

Services beside the chain — the bank (the payment service, projects/bank b4), the
exchange — must know **when a block can no longer be undone**: the bank lets a deposit leave its
books only then. Today none can: a beacon takeover rewinds the chain to its cutover
([BEACON_AUTHORITY § Rewind](../../docs/contracts/BEACON_AUTHORITY.md#rewind)), on its own up to seven
days of slot time (`rewind::kMaxAutomaticRewind`), deeper with an operator's approval. And those
services are not written in C++: they need what a pp-ledger client verifies, without linking it.

This project gives the chain a **finality bound** — a block older than it is final, and no node undoes
it on its own — and pp-http a **verified API** a service runs beside itself.

## The finality bound (FN001–FN003)

### In the config (FN001)

`BlockChainConfig.finalitySeconds`: **24 hours** at genesis by default; between **1 hour** and **30
days**. Changed like any config — a `T_CONFIG` signed by the admin set, applied at the next epoch
boundary ([WIRE_SCHEMA § Config updates](../../docs/contracts/WIRE_SCHEMA.md#config-updates)) —
checked with the liveness settings (`chain_tx::validate…`) at `pp-beacon --init` and every `T_CONFIG`.
The floor keeps a change from taking the network's way back from a takeover; the ceiling keeps "final"
meaning something.

### A block keeps its bound (FN002)

A block's **finality time** is its slot's start plus the `finalitySeconds` **in force for that block**
(its epoch's config). A change never reaches back: lowering it lets blocks committed under it become
final sooner; raising it never makes a block that was final undoable again.

A node's **finalized height** is the highest block such that it and every block below it have passed
their finality times (by the node's calibrated clock). It only grows — prefix-closed, so a lowered
bound cannot make a block final before the ones under it.

### What a node rewinds on its own (FN003)

A node rewinds on its own only when **no block it would drop is final**: the cutover is at or above its
finalized height. This replaces the seven-day measure (`kMaxAutomaticRewind`). Deeper — a certificate
whose cutover drops a final block — is the **emergency**, kept: the node refuses the old generation's
tips past the cutover, alerts, and waits for its operator to approve (`--approve-rewind <generation>`),
as today. Whether lost history is recovered is the chain's operators' decision; services that treat
the bound as solid carry that rare risk.

Reported: `STATUS` carries `finalizedHeight` and the `finalitySeconds` in force; `RewindReport` gains
`crossedFinality` (an approved rewind that dropped final blocks).

## The verifying gateway (FN004–FN006)

### pp-http, verified (FN004)

pp-http (`src/app/http.cpp`, `PP_LEDGER_BUILD_HTTP`) is the HTTP face of `pp::Client`; its routes pass
on what nodes answer. It gains a route group, **`/v1/`, that answers only what it verified** — the
way `pp-client verified-account` does
([WIRE_SCHEMA § Account proofs](../../docs/contracts/WIRE_SCHEMA.md#account-proofs)):

1. **Block 0** is the one the configured `genesisHash` names (`verify::checkGenesis`) — required for
   `/v1/`.
2. **The authority**: `AUTHORITY_PROOF` replayed from block 0 (`verify::authorityAt`); certificates and
   equivocation evidence held as a relay holds them.
3. **Signed tips**, checked with the beacon key in force (`AuthorityTrail::verifyTip`); **blocks under
   them**, hash by hash (`verify::checkBlocksUnderTip`).
4. **Accounts**, by `ACCOUNT_PROOF` against the verified block (`verify::checkAccountProof`).

The existing routes stay as they are (unverified, documented as such).

### Balances by height, from proofs (FN005)

A service watches accounts — the bank its deposit accounts. The gateway follows verified blocks; for
each new tip, it finds the watched accounts the new blocks' records name, takes their account proofs at
that tip, and records each one's balances at that height. An account's balance at any height since it
was watched is the last recorded at or below it. It never re-executes records: balances come from the
state root, as a wallet reads them.

Kept in its data directory, so a restart neither loses history nor re-reads the chain. On a rewind (a
held certificate whose cutover is below the gateway's tip), what it recorded above the cutover is
dropped, and the rewind reported.

### Beside each service (FN006)

The gateway runs **beside the service that uses it** — a sidecar in its pod — listening on localhost,
optionally behind a bearer token. Each service verifies for itself: a shared gateway would be one more
thing to believe. Amounts are decimal strings (64-bit values do not survive JSON numbers).

### The API

As designed; built and normative in [VERIFIED_API.md](../../docs/contracts/VERIFIED_API.md), which adds
what building it showed: balances are not known between two writes one proof covers (`409`); a sweep
catches writes no record names (`unexplained`); `forked`; final blocks forgotten after
`--v1-keep-days`; and finality read from headers (FN007), so the trust its first start places in one
node's authority proof cannot move it.

| Route | Answers |
|-------|---------|
| `GET /v1/tip` | `{height, hash, slot, slotTime, generation, finalizedHeight, finalitySeconds}` — the latest verified tip |
| `GET /v1/blocks/{height}` | `{height, hash, slot, slotTime, finalityTime}` — a verified block's header facts |
| `PUT /v1/watch/{accountId}` | Start watching (from the current tip: its proof is the first record). `DELETE` stops |
| `GET /v1/accounts/{accountId}/balances?at=final\|tip\|{height}\|time:{unixSeconds}` | `{accountId, height, balances: {tokenId: "amount"}}` — at the finalized height, the tip, a height, or the last block whose slot started at or before a time (a service's own wait, e.g. a minute); `409` before the account was watched |
| `GET /v1/events?after={seq}` | `{events: [{seq, kind, …}]}` — `rewind` (`keptUpTo`, `droppedUpTo`, `generation`, `crossedFinality`), `equivocation` (the halted height), `certificate` (a new generation) |
| `POST /v1/tx/submit` | A transaction signed elsewhere, passed on (later: withdrawals; the gateway holds no key) |

## Finality a client checks (FN009, FN010)

**FN009 (built): from the headers under a signed tip.** `verify::finalUnderTip(trail, tip, blocks)` checks the tip and
the headers under it, and gives the highest block whose `finalAt` is at or before the start of the tip block's slot: a
program's finalized slot (PROGRAMS § 9.3) with the tip's block in place of the call's. The caller hands the run from
the tip down to the final block: some 12,300 headers at a day's bound with 7 s slots and a block in every slot, some
370,000 at the 30-day bound. A service that follows the chain keeps the links it checked and probes a few blocks. A
phone or a small node can do neither, and a node that counts payments from ledger nodes it does not run takes their
`finalizedHeight` on their word today. Nothing signed names the final block, so a client must rebuild it.

FN008 stands: a service may read `finalizedHeight` from its own relay, which it runs and trusts. The rule below,
never a relay's `finalizedHeight`, is for a client that checks: one reading a relay it does not run, or a service
built so that a wrong relay can stop it but not move its money.

**FN010 (accepted): the beacon names the final block with each tip.**

- **The statement** (`Client::SignedFinal`, version 1): `networkId`, `generation`, `tipHeight`, `tipHash`, `hasFinal`,
  `finalHeight`, `finalHash`, `finalSlot`, and an ML-DSA-65 `signature` by the generation's key over
  `"pp-ledger/signed-final/v1"` ‖ pack(each field). The final block is FN009's: the highest whose `finalAt` is at or
  before the tip block's slot start; none when no block is yet. It is a function of the headers the tip already
  signs, so it adds no trust to a client that takes the beacon's signature for the chain.
- **Signed with each tip.** Right after it signs a tip (`TipSigner`), the beacon finds the final block in its own
  headers by bisection on `finalAt`, as `finalizedSlotBelow` does for a program (O(log n) block reads), signs the
  statement, and writes it to `data/signed-final.dat` after `signed-tip.dat`. At start it signs one for the stored tip
  if there is none (it names the same block every time: nothing to equivocate). A rewind that drops the tip drops it.
- **How it travels.** `STATUS` gains a key, `signedFinal`, served only beside the `signedTip` it names. Old readers
  ignore it: `BeaconState` reads named keys. The tip itself does not change: a second `SignedTip` version is out,
  since every reader refuses another version (`Client::SignedTip::ltsFromString`), and the same bytes sit in the
  beacon's tip file and inside equivocation evidence. `TipReply` (`BLOCK_WAIT`, `BLOCK_ADD`) does not carry it.
- **Relays check it.** A relay keeps the statement with the tip it names, recomputes the final block from its own
  headers (it holds every block up to a tip it adopted), and passes it on unchanged only when they agree. A
  statement for a tip the relay has not adopted yet waits with that tip: lag is not a mismatch. The check runs
  when the tip is adopted; a statement whose tip is never adopted (dropped by a rewind) is dropped with it.
- **A client reads it.** `verify::finalOfTip(trail, tip, signedFinal)` verifies the tip (`verifyTip`), that the
  statement names exactly that tip (network, generation, height, hash), and its signature by that generation's key,
  then gives the final block it names. Constant cost at any bound, no run and no state. A block at or below it is
  read as a follower reads one: linked up to its hash, its records checked against its `txRoot`
  (`checkBlocksUnderTip`). FN009's call stays, as the check behind it and the fallback. The statement carries no
  `finalAt`: a client that wants a time past it reads F's header, one block whose hash is `finalHash`.
- **A service that follows the chain needs none.** It links the run from the tip down anyway, since it reads final
  blocks and their records under the tip. With a statement, its search for the final block becomes: verify it, link
  down to F, check that `finalHash` is the run's hash at F. The probes go; the walk stays. The one gain is a mark a
  relay cannot lower. Without one, a relay's `finalizedHeight` is neither an upper nor a lower bound for a follower,
  only a place to start probing: a follower that searches only below it can be held down by a relay that reports
  it low. It searches from there up toward the tip and down, each probe checking `finalAt` itself (so a number set
  high costs probes, not finality), for the same walk and O(log gap) probes. The statement is for clients that keep no run: phones and small nodes.

**Two statements for one tip: a final equivocation.** The statement is a function of the tip, so one tip has one.
Two statements, both validly signed by the generation's key, naming the same tip (network, generation, height,
hash) and different final blocks (`hasFinal`, `finalHeight`, `finalHash` or `finalSlot`) prove the key misused, with
no header needed to check it: a provable fault of the key, as two tips at one height are (`Equivocation`). Two
statements with the same fields and different signature bytes are not one: ML-DSA signs with fresh randomness, and
the beacon re-signs at start. A relay or client that holds both handles it as a mismatch (below), keeping both
statements as the evidence.

**A statement that does not match a relay's headers.** Only the generation's key signs it, and an honest beacon
computes it from the headers it signed, so a mismatch shows the key misused or the beacon broken. The rule: refuse
and report, not halt. The relay does not pass it on, logs an error-level alert, keeps the statement and the tip in
`data/final-fault.dat`, and passes no `signedFinal` of that generation afterwards, so its clients fall back (below).
The chain need not stop: every node checks `finalAt` in each header itself, so blocks are unaffected; only the
shortcut is withdrawn. The other way is to treat it as an equivocation, halting above it: heavier, for a fault that
moves no block. Spreading the evidence to other nodes, as `EQUIVOCATION_ADD` does, can follow. A service that
follows the chain and holds a validly signed statement that does not match its own checked headers does as a relay
does: it goes by its headers, keeps the statement as evidence, raises an alarm, and does not stop.

In its place `STATUS` carries `finalFault`: the generation whose statements it withdrew. A client tells the two cases apart by it:
no `signedFinal` and no `finalFault` is a relay that does not serve statements (an old relay, or a beacon that does
not sign one yet); `finalFault` is a withdrawal after a fault, which the client reports as such. The flag is a
reason to show, not a check: a relay that wants to can omit both, so both cases lead to the same fallback, and a
client never counts more final because of the flag. A service that follows the chain treats it the same way: it shows
the alarm and goes on by its own headers.

Operators see it where they look, not only in the log: `HEALTH` gains `finalFault` (the generation, beside
`halted`) and pp-http exports it as a gauge, `pp_ledger_final_fault` (docs/contracts/NODE_METRICS.md), with the
`STATUS` key above for clients. What the operator does: keep `data/final-fault.dat`, which is evidence against the
key, and report it to whoever holds the key; there is nothing to clear and nothing to restart. Blocks keep flowing.
Statements pass again from the next generation (a new key, by the beacon authority's rotation), as a halt on
equivocation ends; the flag stays until then.

**A relay that serves no statement** (an old relay, or a beacon that does not sign one yet). A client that can falls
back to FN009, from the headers. One that can't, such as a phone, counts nothing final and says why ("no signed final
block from this relay"). Neither falls back to the relay's `finalizedHeight`.

**The payments at or below the final block: no format change.** The statement names a block F. A payment counted
final must still be shown in a block at or below F, and a node that counts payments from ledger nodes it does not
run takes the transfer list on their word today. It needs nothing new in a format: the blocks linked from the tip
down to the payment's block, each checked against its `txRoot` (`checkBlocksUnderTip`), and the payment read from a
checked block by the filter the node's `TRANSFERS_TO` uses (`verify::transfersTo`). Both are in the library now
(FN009's review). Its cost is the run of blocks again, from the tip down to the payment, which a follower already
holds and a client fetches once per payment. A cheaper proof for a busy network, an account proof at F or a
commitment in the account leaf to what it received, is a later decision: a format change and a major
release, not a precondition of FN010. F's height, hash and slot compose with either way, since each shows a
payment at or below F.

**A quiet network (FN009 and FN010 alike).** Finality by the tip advances only when a tip lands past a block's
`finalAt`. On a quiet chain the next block is the next heartbeat (`heartbeatSlots`: about 5 minutes on a new network,
FN011; an epoch on one made before it) or a due miner's empty block (`minerDueAfterSlots`, a day by default), so on
an older network a payment can wait about a day past its `finalAt` to be final for a client that checks, while a
node's own `finalizedHeight`, which reads the node's clock, moves on.
"The newest tip is too old" cannot be told from "the network is quiet" for as long. The two readings differ on a quiet
chain by up to one heartbeat, or about a day where a due miner makes the block: a reader should not take the
difference for a fault.

**FN011 (accepted): new networks start with a heartbeat of about 5 minutes** (`heartbeatSlots` 43 at 7 s slots,
from an epoch). The rule behind the number: well under the shortest finality bound (an hour, `kMinFinalitySeconds`)
and under an hour, since a service may admit a payer for an hour past a payment's `finalAt` and finality by the tip
must arrive within it. No new mechanism: the default in `defaultConfig` and in the beacon's `--init`. An empty block
is 3,647 bytes, measured on the test chain (a sealed block with its records removed: header, hash and one producer
signature): some 287 blocks and 1.05 MB a day, some 380 MB a year, on a chain with nothing else to seal; a busy
chain makes no extra block. A running network changes by a `T_CONFIG` signed by the genesis quorum, in force from the
next epoch boundary: an operations matter. A client then reads a tip older than a few heartbeats as stale. The other way, the beacon signing a statement as of a later slot
on the same tip, makes the statement a function of (tip, slot): a relay must check the slot against its own clock,
which no block's checks cover, "two statements for one tip" becomes per slot, and it serves FN010 clients only,
not FN009's. Which heartbeat each network runs is an operations choice.

**Rollout and cost.** A pp-ledger minor release, then a node release on each network (beacon and relays). Until a
network's beacon signs statements, clients fall back as above. One more signature per committed block (about 3.3 KB in
`STATUS`) and O(log n) reads to sign it. Once released, the statement's format is frozen.

## Wire

- `BlockChainConfig` gains `finalitySeconds`; the genesis meta's version rises: networks start from a
  new genesis (none is live).
- `STATUS` gains `finalizedHeight`, `finalitySeconds`; `RewindReport` gains `crossedFinality`.
- `pp-beacon --init` / init-config: `finalitySeconds` (default 86400).

## Phases

[PHASES.md](PHASES.md): the bound in the chain (fn1), the gateway (fn2), docs (fn3); the bank's adapter
is its own (projects/bank b4).
