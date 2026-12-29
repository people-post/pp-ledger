# Decisions — account watch

## AW001 — One read for transfers to an account, final blocks only

**Date:** 2026-12-16
**Status:** Accepted (Hongwei, 2026-12-16); amended by [AW004](#aw004--the-tail-past-the-final-height-opt-in-with-each-blocks-final-time)
(final blocks stay the default; a reader may ask for the blocks above too) and
[AW005](#aw005--the-transfers-from-the-account-too-opt-in-for-an-accounts-own-history) (the transfers from the account
too, when asked)
**Decision:** A ledger request, `TX_TO_ACCOUNT` (3006), served by every node on the low-priority lane: transfers to
one account in final blocks from a height on, at most 1,000 blocks and a block's worth of bytes a reply, whole blocks
([WIRE_SCHEMA.md § Transfers to an account](../../docs/contracts/WIRE_SCHEMA.md#transfers-to-an-account)).
- The transfers are each `T_DEFAULT` to the account (any token) and the `T_NEW_USER` that opened it, each named by
  `(height, index)`, with its token, payer, amount, fee and `meta` as signed.
- The reply names the chain (`networkId`, block 0's hash) and the final height. It carries `nextHeight` and
  `lastHash` for the next page.
- The request carries the hash of the reader's block before `from`. A node whose block there differs answers
  `rewound` and reads nothing.
- Request and reply start with a version (1).

**Rationale:**
- A service counts a payment once it is final and only once. A height and an index name a record for good once its
  block is final, and reading only final blocks spares every reader the rewind logic above the final height.
- The hash of the block before `from` catches the rare case below it (an operator's emergency, FN003) without a
  second request.
- Naming the chain on every page lets a reader check it is still on the network it pinned.
- The scan is bounded the way `PRODUCER_STATS` is, so its cost does not grow with the chain.

**Alternatives:**
- An index by receiving account: faster for an old account, but more state on every node for one reader's
  convenience. The scan is cheap at today's sizes and can gain an index later behind the same request.
- Read through `BLOCK_GET` block by block: a request a block, and no `meta` without decoding records in the reader.
- Include blocks above the final height, marked: every reader would then need the rewind logic. Taken later as an
  opt-in ([AW004](#aw004--the-tail-past-the-final-height-opt-in-with-each-blocks-final-time)): only the reader that
  asks carries it.

## AW002 — pp-http serves it; `/api/chain/blocks` stays as it is

**Date:** 2026-12-16
**Status:** Accepted (Hongwei, 2026-12-16); amended by AW004 (`throughTip=1`, and `finalAt` and `final` on each
transfer then)
**Decision:** `GET /api/chain/accounts/{id}/transfers?from=&after=` returns the page as JSON: hashes and `meta` in
hex, numbers as decimal strings, `null` where there is none ([SERVICE_API.md](../../docs/contracts/SERVICE_API.md)).
`/api/chain/blocks` does not gain `meta`.
**Rationale:** Anything over HTTP is a pp-http route over a node request; nodes never serve HTTP. A reader that needs
`meta` reads the account route. On the blocks route, `meta` (up to the network's limit, twice that in hex) on every
transfer of up to 100 blocks would grow a released route's reply with nothing needing it.
**Alternatives:** `meta` as text: it is bytes, and a reference compares byte for byte. `meta` in `/api/chain/blocks`
too (the first draft): left out, as above.

## AW003 — The shell paths

**Date:** 2026-12-16
**Status:** Accepted (Hongwei, 2026-12-16); amended by AW004 (`transfers-to --through-tip`)
**Decision:** `pp-client op transfer` takes `--meta TEXT`, as `op batch` already does; `pp-client transfers-to
--account A [--from H] [--after HASH]` prints one page as JSON.
**Rationale:** An operator can pay with a reference, and read what an account was paid, without an app.

## AW004 — The tail past the final height: opt-in, with each block's final time

**Date:** 2026-12-17
**Status:** Accepted (Hongwei, 2026-12-17)
**Decision:** `TX_TO_ACCOUNT` version 2 adds `throughTip` to the request. With it, the node reads past its final
height up to its tip, and each transfer carries its block's `finalAt`: the Unix second from which that block is
final (FN007, in the header). A transfer is final when its height is at or below the reply's final height.
- Version 1 is unchanged, and a node answers in the request's version. `Client::fetchTransfersTo` sends version 1
  unless the tail is asked for, so a reader of final blocks still reads from a node built before version 2.
- On the wire the rows stay version 1's; version 2 appends the final times, one a transfer, after them
  ([WIRE_SCHEMA.md § Transfers to an account](../../docs/contracts/WIRE_SCHEMA.md#transfers-to-an-account)).
- pp-http takes `throughTip=1` and adds `finalAt` and `final` to each transfer; `pp-client transfers-to
  --through-tip`.
- A reader of the tail keeps two cursors. The final one counts payments, once, as AW001 does. The tail one starts
  from it, and goes back to it whenever the node answers `rewound`: a block above the final height can be dropped (a
  rewind whose cutover lies above the final height runs on its own, FN003), and a transfer the tail no longer lists
  is gone. The same transfer sent again can come back in another block, with a later `finalAt`: a reader keys on what
  the transfer carries (its `meta`), not on `(height, index)`.

**Rationale:** A payee that lets a payer in once the payment is in a block, until it is final, needs the blocks above
the final height and when each turns final (pp-specs
[PAYMENT.md § Admitted before it is final](https://github.com/people-post/pp-specs/blob/main/contracts/relay/PAYMENT.md#admitted-before-it-is-final)).
`finalAt` is in every header, so the read adds no state and no format. An opt-in keeps AW001's promise to every other
reader: nothing they read is ever taken back.
**Alternatives:**
- A new request for the tail: a second scan with the same bounds and the same `rewound` check.
- Every reply with the tail: every reader would then carry the rewind logic (AW001's reason).
- Only the final height and the tip's final time, no time a transfer: the reader would read each block's header to
  learn when its transfer is final.

## AW005 — The transfers from the account too: opt-in, for an account's own history

**Date:** 2026-12-29
**Status:** Accepted (Hongwei, 2026-12-29)
**Decision:** `TX_TO_ACCOUNT` version 3 adds `alsoFrom` to the request. With it, the reply lists the transfers from
the account in the same blocks too (`transfersFrom`): each `T_DEFAULT` the account pays another account (any token)
and each `T_NEW_USER` it opens and funds, named by `(height, index)`, with its token, the account paid, amount, fee,
`meta` and its block's `finalAt`. The bounds, the paging and the `rewound` check are AW001's and AW004's.
- A record is in one list at most: a transfer from the account to itself (the chain refuses one) is among the
  transfers to it only. So a block's rows take fewer bytes than the block, and a page, which takes its first block
  whole, always fits one message.
- Versions 1 and 2 are unchanged, and a node answers in the request's version. `Client::fetchTransfersTo` sends the
  lowest version that carries what is asked, so a reader that does not ask for the transfers from the account still
  reads from a node built before version 3, and one that does is refused there (and can fall back to the transfers
  to it).
- On the wire the version 2 reply is unchanged; version 3 appends the list of transfers from the account after the
  final times ([WIRE_SCHEMA.md § Transfers to an account](../../docs/contracts/WIRE_SCHEMA.md#transfers-to-an-account)).
- A client checks a listed transfer from the account as one to it: `verify::checkTransferFrom`, with the filter the
  node uses (`verify::transfersFrom`).
- pp-http takes `alsoFrom=1` and adds `transfersFrom`; `pp-client transfers-to --also-from`.
- **Not listed**, in either list: what a program's records move — the funding of a `T_PROGRAM_CREATE`, the amount of
  a `T_PROGRAM_CALL`, what a call's effects pay an account — and the fees of other records. The two lists are the
  transfers to the account and from it, not everything that changed its balance.

**Rationale:** A wallet shows an account's history: the transfers to it and from it, each line proven in its block
under a tip it checked. The transfers to the account are listed already; the transfers from it come from the same
blocks, read by the same scan, so the read adds no state, no format on the chain and no second request. An opt-in
keeps every other reader's reply as it was.
**Alternatives:**
- A second request for the transfers from an account: the same scan twice, with its own paging and `rewound` check.
- `TX_GET_BY_WALLET`: it names no block or index for a record, so nothing it lists can be checked, and it pages 32
  blocks a request.
- The wallet's own record of what it sent: it misses what another wallet sent from the same account.
- Every record that changes the account (a key update, a renewal): those are not transfers, and a renewal is no record
  at all. Left out; the history says it lists transfers.
- Program rows, both directions: a payment into a program account (a creation's funding, a call's amount) and what
  a call's effects pay an account (per token, signed, several accounts a record). One side alone would show a
  deposit leaving and never its withdrawal coming back. Left for a later version, with a design of its own.

