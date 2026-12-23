# Test chain

**Builds on:** [finality](../finality/DESIGN.md) (FN001 the bound, FN007 final times in the header) and
[load-resilience](../load-resilience/DESIGN.md) (the request path).

A test of anything that waits for a block to be final waits at least an hour on a real network: every network's
finality bound is an hour or more (FN001), and the binaries run on the wall clock. This project gives tests a ledger
in their own process that keeps that rule and runs on a clock the test moves
([TK001](DECISIONS.md#tk001--a-ledger-in-the-tests-process-on-a-clock-the-test-moves)). A test makes a payment,
moves the clock an hour on, and reads it final, in milliseconds.

## What it is

`pp::ledger::TestChain` ([`include/ledger/test_chain/TestChain.h`](../../include/ledger/test_chain/TestChain.h),
target `pp::ledger_test_chain`, option `PP_LEDGER_BUILD_TEST_CHAIN`):

- **The network's own parts.** A beacon made as an operator makes one (`init-config.json`, `--init` with two of
  three admin keys), its request handlers, and one miner, the whole committee, sealing and checking blocks.
- **Ready to use.** User accounts funded by the reserve, and every built-in program in force, switched on by a
  config update the admin keys sign, as an operator does (`op programs-on`).
- **A client's path.** `transport()` gives a `ledger::Client` its requests' replies from the beacon's handlers, on
  the caller's thread ([TK005](DECISIONS.md#tk005--the-one-request-entry-and-what-it-skips)).
- **The clock.** `now()`, `advance(seconds)`, `step()` (the next block) and `finalize()` (every block so far
  final). Nothing else makes a block or moves time
  ([TK003](DECISIONS.md#tk003--nothing-runs-by-itself)).
- **A beacon key change** (BEACON_AUTHORITY § Later generations, § Certificates out of band). `rotateBeacon()`
  commits the next generation's certificate in a block, as an operator rotates the key: the new key staged at the
  beacon, which restarts with it, and signs from that block on. `certifyNextBeacon(cutover)` makes one the admin set
  signs and sends nowhere: the test holds it out of band, hands it to a reader or keeps it from one; the chain's
  beacon never sees it and goes on signing. `beaconKeys()` and `signTip(key, height)` give a tip any generation's
  key signs, as a superseded or stolen key would, and `signFinal(key, statement)` a final statement naming whatever
  the test sets, as a beacon that signs wrongly would; `serveFinal(statement)` has `STATUS` serve it in place of the
  beacon's own. Each is for a reader to refuse. After a failed call the chain is half changed: a test makes a new one.

## Using it

- **Sign by its clock.** A test takes the windows of what it signs, and any time it compares with the chain's, from
  `now()`, never from the wall clock: the chain starts at genesis time and, once moved, runs hours ahead
  ([TK002](DECISIONS.md#tk002--the-tests-clock-is-the-chains)). `Client::submitTransaction` reads the wall clock
  only to cap its retries; a test passes a short `maxWait`.
- **Its network only.** Its network id (`pp-test-chain` unless set) is no network's, and its keys are the test's:
  nothing it signs holds elsewhere ([TK004](DECISIONS.md#tk004--a-network-id-of-its-own)).
- **No waiting calls.** A client's calls that wait for the next block (`BLOCK_WAIT`) do not wait here: the test
  makes the block with `step()`, then reads.
- **No empty blocks on demand.** `step()` refuses when there is nothing to seal, as a miner would, with the code
  `E_NOTHING_TO_SEAL`, so a test tells it from a failure; a long `advance` lets the miner take its turn every half
  epoch, so each epoch gets the beacon's seed reveal.

## What it shows, and what it does not

It shows what one beacon and one miner do with a client's requests: transactions taken or refused, blocks, signed
tips, proofs, finality, the programs and a beacon key change. It does not show the transport, overload at the door,
several miners, sync, relays or rewinds: a network run covers those
([TK006](DECISIONS.md#tk006--what-it-shows-and-what-stays-with-a-network-run)). A consumer moves here the tests of
its own logic against the chain's answers (what it sends, what it reads, how it waits for final); its tests of the
network path stay with a network run.

## Changes outside the target

Kept to what the test chain needs and nothing a network runs differently
([TK007](DECISIONS.md#tk007--the-changes-outside-the-target)): one request entry on `Server`, the beacon reading the
clock its slots run on, and two test hooks on the beacon.
