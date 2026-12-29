# Service API (pp-http `/api/chain/`)

What a service beside the chain — a bank crediting deposits, an exchange — reads, and how it relies on
it. Normative.

## Trust: your own relay

A service runs **its own relay** (`pp-relay`), and pp-http beside it on localhost pointed at that
relay (`--beacon <relay multiaddr>`). The relay is the verifier: it follows the chain from its
genesis, checks every block in full (the slot leader's signature, records, state root, `finalAt`),
the beacon authority, signed tips, certificates and equivocation evidence, as every node does. pp-http
is a stateless translation of the relay's answers to JSON; it keeps nothing and checks nothing of its
own. Its routes answer what the relay holds, so they are as trustworthy as the relay the service runs
— never point it at someone else's node.

**Pin the genesis, twice.** A relay pins block 0 only when configured to (`networkAnchor.genesisHash`
in its config, or `PP_LEDGER_GENESIS_HASH`); without it, it takes block 0 from whichever beacon it is
pointed at — a hijacked or mistyped address would make it follow another chain. Start the service's
relay with the network's genesis hash (from the network's announcement), and have the service check it
too: `GET /api/chain/blocks?from=0&limit=1` must answer the same `hash`, or the service follows nothing.
The relay must hold block 0 (follow the network from genesis, not from a checkpoint).

pp-http binds `127.0.0.1` by default; keep it on localhost, in the service's pod.

## Following the chain

A service follows blocks in order and credits what it sees once it is final:

1. **Read** `GET /api/chain/blocks?from=H&limit=N` from the last height it holds, oldest first. Each
   block names its `previousHash`: a block that does not link to the hash the service holds for the
   height below means the relay rewound — walk back to the last height whose hash still matches, and
   drop what was recorded above it.
2. **Final**: a block at or below the relay's `finalizedHeight` is final. Above it, blocks may still
   rewind (rarely: a beacon takeover's cutover); below it they rewind only by an operator's emergency
   ([BEACON_AUTHORITY § Rewind](BEACON_AUTHORITY.md#rewind)). Credit what may still rewind only as far
   as the service can take it back. A service that does not take its relay at its word (it reads
   blocks and accounts by their proofs, as `pp-client` does) reads finality the same way:
   `verify::finalUnderTip` (`ledger/chain/ClientVerify.h`) checks the signed tip and the blocks under
   it, and gives the highest block whose `finalAt` is at or before the start of the tip block's slot
   ([projects/finality](../../projects/finality/DECISIONS.md) FN009). Not its own clock, and not a
   distance in slots: `finalAt` is a running maximum, which carries a larger bound forward after a
   lowered one. For such a service the relay's `finalizedHeight` is neither an upper nor a lower bound,
   only a place to start probing: searching only below it lets a relay that reports it low hold the
   service's final block down. An account proof shows the account as of the block the relay chose: take
   one at the checked tip, and read "now" from that tip. A client that keeps no run of blocks (a phone, a
   small node) reads the final block from the beacon's statement beside the tip instead
   (`STATUS.signedFinal`, `verify::finalOfTip`, FN010): one verified read at any bound. A relay may show a
   tip briefly without its statement (until its next sync), so none served never means none final: it
   falls back to `finalUnderTip`, or counts nothing final, never to the relay's number. A service that
   follows the chain needs none: it links the run anyway, and checks a statement against it when one comes.
3. **Stop** crediting, for a person to look, when:
   - a rewind drops a block at or below the `finalizedHeight` the service last read;
   - the status shows `equivocation` (the beacon key signed two blocks at one height; the relay halts
     above it until a later generation is certified);
   - the status shows a `certificate` of a later `generation` than the tip's, with a `cutoverHeight`
     (a takeover under way: blocks above the cutover go).

Transfers are `T_DEFAULT` (any token; an issuer sending its own token issues it) and the native
funding of a new account (`T_NEW_USER`). An account ended (`T_END_USER`, its renewal unpaid) leaves
every balance to the recycle account. Fees and renewals move only native balances; no other record
moves a balance while programs are off, as they are on every network so far. Once a network switches programs on
([projects/programs](../../projects/programs/CURRENT_STATE.md)), program calls move balances too, and these routes do
not list them yet.

## Routes

JSON. **Heights, ids, amounts and times are decimal strings** (64-bit values do not survive a JSON
number). Errors are `{"error": "<message>"}`: `400` for a bad request, `404` only when the relay answered
that it holds no such account (`Client::E_ACCOUNT_NOT_FOUND`), `503` when it was busy (with `Retry-After` when it said
when), and `502` when it did not answer. Hashes are lowercase hex.

### `GET /api/chain/status`

| Field | Meaning |
|-------|---------|
| `networkId` | The chain's network |
| `nextBlockId` | One above the relay's last block |
| `finalizedHeight` | The highest final block (from headers' `finalAt`); `null` before any |
| `finalitySeconds` | The bound in force |
| `tipHeight`, `generation` | The beacon's signed tip the relay holds, and its generation |
| `certificate` | `{generation, cutoverHeight}` of the latest certificate the relay holds (`cutoverHeight` `null`: none); absent at generation 1 |
| `equivocation` | `{generation, height}` when the relay holds evidence; absent otherwise |

### `GET /api/chain/blocks?from={height}&limit={n}`

Blocks `[from, from + n)` the relay holds (`n` 1–100, default 20; fewer at its tip), with `status` as
above, read first.

| Block field | Meaning |
|-------------|---------|
| `height`, `hash`, `previousHash` | The block, and the one it links to |
| `slot`, `timestamp` | Its slot, and its seal time (Unix seconds, just after the slot ends) |
| `finalAt` | Unix seconds from which it is final |
| `transfers` | `{index, type ("transfer" or "new-account"), tokenId, from, to, amount, fee}` in record order; `index` is the record's position in the block |
| `ended` | `{index, account}`: accounts ended in it |

### `GET /api/chain/accounts/{id}`

`{id, balances: {tokenId: amount}}` in the relay's tip state.

### `GET /api/chain/accounts/{id}/transfers?from={height}&after={hash}&throughTip={0|1}&alsoFrom={0|1}`

The transfers to account `id` in **final** blocks from `from` on: what a service reads to count what it was paid
([WIRE_SCHEMA.md § Transfers to an account](WIRE_SCHEMA.md#transfers-to-an-account)). One page of at most 1,000
blocks; read again from `nextHeight` with `after` set to `lastHash`. `after` (hex) is the hash of block `from - 1` as
the service holds it; leave it out only on a first read. To count only from now on, read `status` and start at its
`finalizedHeight + 1`: the first page is empty and its `nextHeight` and `lastHash` are the cursor. `from` may be at
most the relay's tip + 1. An account the relay does not hold is not an error here: its pages are empty (an account that
ended keeps the transfers it had); `GET /api/chain/accounts/{id}` tells whether it exists.

| Field | Meaning |
|-------|---------|
| `networkId`, `genesisHash` | The chain the relay follows; check both against the network's announcement on every page (`genesisHash` `null`: the node does not hold block 0 — a miner started from a checkpoint; a relay always holds it — so follow nothing from it) |
| `finalizedHeight` | The highest final block; `null` before any (then nothing is read) |
| `rewound` | `true`: the relay's block `from - 1` is not `after`. Nothing is read: walk back, and stop crediting for a person to look if it is at or below a height you took as final (§ Following the chain) |
| `transfers` | `{height, index, type, tokenId, from, amount, fee, meta}`, block by block in record order: each `T_DEFAULT` to the account (any token) and the `T_NEW_USER` that opened it. `(height, index)` names a transfer; count each once. `meta` is hex, as its sender signed it |
| `nextHeight`, `lastHash` | The next block to read, and the hash of the one before it (`null` at 0): the next page's `from` and `after` |
| `finalAt`, `final` (with `throughTip=1`) | On each transfer: when its block is final (Unix seconds), and whether it is now (its height at or below `finalizedHeight`) |

Nothing above `finalizedHeight` is read, so a transfer listed here is final, and it moved its amount: a block holds
no record that failed (§ Transfers to an account). The stop signs of § Following the chain still hold (read `status`
beside it). A transfer's `meta` is listed here only, not in `/api/chain/blocks`.

**`throughTip=1`** (projects/account-watch AW004) reads past `finalizedHeight` up to the relay's tip, for a service
that lets a payer in once the payment is in a block, until it is final (pp-specs
[PAYMENT.md § Admitted before it is final](https://github.com/people-post/pp-specs/blob/main/contracts/relay/PAYMENT.md#admitted-before-it-is-final)). A
block above `finalizedHeight` can still be dropped: keep this cursor apart from the final one, count payments only
from the final one, and on `rewound` read the tail again from the final cursor — a transfer it no longer lists is
gone. The same transfer sent again can come back in another block with a later `finalAt`: key on its `meta`, not on
`(height, index)`. A relay built before this answers `502` to it.

**`alsoFrom=1`** (projects/account-watch AW005) adds `transfersFrom`: the transfers from account `id` in the same
blocks, `{height, index, type, tokenId, to, amount, fee, meta, finalAt, final}`, each `T_DEFAULT` it pays (any token)
and each `T_NEW_USER` it opens and funds. It is for showing an account's own history; a service counting what it was
paid reads `transfers` only. Neither list has what a program's records move (the funding of a `T_PROGRAM_CREATE`, the
amount of a `T_PROGRAM_CALL`, what a call's effects pay an account) or the fees of other records: they are the
transfers to the account and from it, not everything that changed its balance. A relay node built before this
refuses it (`502`); a pp-http built before this ignores `alsoFrom`, and its reply has no `transfersFrom`: read a
missing list as not asked, never as none.

## Compatibility

Routes change only by adding fields and routes; services ignore what they do not know.
