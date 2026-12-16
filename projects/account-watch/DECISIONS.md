# Decisions — account watch

## AW001 — One read for transfers to an account, final blocks only

**Date:** 2026-12-16
**Status:** Accepted (Hongwei, 2026-12-16)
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
- Include blocks above the final height, marked: every reader would then need the rewind logic.

## AW002 — pp-http serves it; `/api/chain/blocks` stays as it is

**Date:** 2026-12-16
**Status:** Accepted (Hongwei, 2026-12-16)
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
**Status:** Accepted (Hongwei, 2026-12-16)
**Decision:** `pp-client op transfer` takes `--meta TEXT`, as `op batch` already does; `pp-client transfers-to
--account A [--from H] [--after HASH]` prints one page as JSON.
**Rationale:** An operator can pay with a reference, and read what an account was paid, without an app.
