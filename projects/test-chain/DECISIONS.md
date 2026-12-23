# Decisions — test chain

## TK001 — A ledger in the test's process, on a clock the test moves

**Date:** 2026-12-23
**Status:** Accepted (2026-12-23): the go to build it Hongwei's; the text settled in review
**Decision:** A library target, `pp::ledger_test_chain`, built only with `PP_LEDGER_BUILD_TEST_CHAIN` (on with this
repository's tests, off for a consumer unless its tests turn it on). It runs a beacon's request handlers and a miner
in the caller's process on one clock the test moves (the chain's existing clock override), with the chain's rules as
every network has them: the finality bound, the fees, the admin quorum.

**Rationale:**
- The finality bound is a safety rule for every network (FN001); a test network with a shorter one would run other
  rules than the networks it stands for.
- A clock the test moves keeps the rule and costs no time: an hour is one call.
- The beacon's handlers and the miner are the network's code, so a consumer's test reads the answers a network
  gives.
- A separate target off by default keeps it out of products; it is a test helper, which a consumer's tests may
  turn on (a dependency's test helpers may be on, its tests never).

**Alternatives:**
- A lower floor for test networks (a setting, or a build of the binaries): a weaker consensus rule in the code
  networks run.
- Real binaries with the bound as it is: hours per test run.
- A consumer's own fake of the ledger: it would answer as its writer expects, not as the chain does.

## TK002 — The test's clock is the chain's

**Date:** 2026-12-23
**Status:** Accepted (2026-12-23): the go to build it Hongwei's; the text settled in review
**Decision:** The chain's clock starts at genesis time, which the beacon's `--init` takes from the wall clock, and
only moves forward: so the chain is never behind the wall clock, and a window signed from `now()` has never ended
by the wall clock the Client's retry cap reads. A test signs every window, and
takes every time it compares with the chain's, from `now()`. In the client library the wall clock is read in one
place, `Client::submitTransaction`, to stop retrying once the transaction's window has ended. It decides nothing
about validity, and the retry is bounded by `maxWait` (2 minutes by default) and only follows an overload or
transport error; the test chain answers at once and refuses for good, so a refused transaction returns at once. A
test passes a short `maxWait`.

**Rationale:** The client library takes its times from the caller already (windows, `createdAt`); only the caller
knows which clock it runs on.

**Alternatives:** A clock the Client takes: a change to a public API for one retry cap that cannot hang a test.

## TK003 — Nothing runs by itself

**Date:** 2026-12-23
**Status:** Accepted (2026-12-23): the go to build it Hongwei's; the text settled in review
**Decision:** No thread or timer. Only `step()`, `advance()` and `finalize()` make blocks or move the clock; the
beacon's loop duties (refresh, the seed reveal) run inside them. The clock starts at genesis exactly, so a test does
the same on every run in everything counted from genesis: heights, slots, epochs, the blocks `create()` and a long
`advance()` make. Only the absolute times differ, with the wall clock at `create()`, and what the keys sign (hashes,
signatures), the keys being new each run.

**Rationale:** A test that depends on timing fails now and then; one that drives every step fails the same way each
time.

## TK004 — A network id of its own

**Date:** 2026-12-23
**Status:** Accepted (2026-12-23): the go to build it Hongwei's; the text settled in review
**Decision:** The chain's network id is `pp-test-chain` unless a test sets another; no network uses it. Signatures
bind to the network id, so what the chain or a test signs for it holds on no other network, and its keys, which the
test holds, are good for it alone.

**Rationale:** Its accounts' keys are the test's and the test chain holds its admin keys: nothing they sign may be
mistaken for a network's.

## TK005 — The one request entry, and what it skips

**Date:** 2026-12-23
**Status:** Accepted (2026-12-23): the go to build it Hongwei's; the text settled in review
**Decision:** `Server::serveNow(body)` serves one packed request on the caller's thread and returns the packed reply.
It is the request path without the transport and the queue: no connection limits or refusals at the door, no queue
capacity, wait or expiry, no lanes (projects/load-resilience). The request's deadline, the role's admission and the
handlers, the pool's limits among them, are as on the wire. A test through it covers no overload behaviour. A
request answered later (`BLOCK_WAIT`) gets no reply through it. A server that was run serves its queue on its own
thread, and `serveNow` refuses there, in every build.

**Rationale:** The handlers are what a client's test needs; the door and the queue have tests of their own.

**Alternatives:** The Amp transport over loopback: a network stack, ports and threads in every consumer test, for a
path the network runs cover.

## TK006 — What it shows, and what stays with a network run

**Date:** 2026-12-23
**Status:** Accepted (2026-12-23): the go to build it Hongwei's; the text settled in review
**Decision:** It shows what one beacon and one miner do with a client's requests: transactions taken or refused,
blocks, signed tips, authority and account proofs, finality and the programs. It does not show the transport,
overload at the door, several miners, sync, relays or rewinds. A consumer moves here the tests of its own logic
against the chain's answers; its tests of the network path stay with a network run. A relay's answer to a duplicate
transaction, for one, was found by a network run and would not be here.

## TK007 — The changes outside the target

**Date:** 2026-12-23
**Status:** Accepted (2026-12-23): the go to build it Hongwei's; the text settled in review
**Decision:** Outside the target, only:
- `Server::serveNow` (TK005);
- the beacon reads the clock its slots run on (`NodeCore::getConsensusTimestamp`) for admission, its pool and its
  miner registry, where it read the wall clock: the same time on a network (the beacon's offset is 0), the test's
  clock on a test chain, where admission and the slots must agree;
- `BeaconServer::openForTest` registers the request handlers, as a start does, and `setClockForTest` moves the clock
  of a chain it opened.

Nothing on the wire, on disk or in consensus changes. The public header holds the calls in
[DESIGN.md](DESIGN.md#what-it-is) and no more; it is a promise to consumers like any public header, so it is added
in a minor library version.
