# Releasing pp-ledger

**Tier:** ops

A release is the nodes' image and binaries (`pp-beacon`, `pp-relay`, `pp-miner`, `pp-client`, `pp-http`). What
consumers (a host's ledger role, the desktop apps) build against is the library, which has its own tags, `lib-vX.Y.Z`
([§ Library tags](#library-tags), [RL013](../../projects/release/DECISIONS.md#rl013--the-library-has-its-own-tags-lib-vxyz-consumers-pin-those)). The first is **2.0.0**
([RL004](../../projects/release/DECISIONS.md#rl004--the-first-release-is-200)). The `release/v1.0.0` … `release/v1.8.1`
tags before it were development pins, cut on `main`, and are no longer taken by the release workflow.

The design and its decisions: [projects/release](../../projects/release/DESIGN.md).

## Branches

| Branch | Role |
|--------|------|
| **`main`** (default) | The integration line: every PR lands here ([build CI](../../.github/workflows/build-project.yml)). No release tag goes on main |
| **`release/X.Y`** | One per minor release, cut from main; takes `vX.Y.*` tags; open while a network runs it |

```text
main ──cut──► release/2.0 ──tag──► v2.0.0-rc.1 … v2.0.0-rc.<n> ──tag (same commit)──► v2.0.0
                         └─backport──► v2.0.1-rc.1 ──► v2.0.1
```

A release branch takes fixes only; fixes land on main first and are backported
([§ Release branches and backports](#release-branches-and-backports)). Release branches are never merged back.

## Tags

Release tags are pushed by the release owner (repo variable `RELEASE_OWNER`,
[RL008](../../projects/release/DECISIONS.md#rl008--hongwei-is-the-release-owner)) and are immutable: never move or
re-push one; a fix is a new candidate. A ruleset lets only a repository admin create, move or delete a `v*` tag; another
makes `release/**` take changes only by PR, with one approval and the build and format checks, as main.
[`release.yml`](../../.github/workflows/release.yml) refuses any other tag form, and any tag whose commit is not on
its release branch (same X.Y).

| Tag | On | What happens |
|-----|----|--------------|
| `vX.Y.Z-rc.<n>` | `release/X.Y` | Release candidate: the image built once, pushed as `ghcr.io/people-post/pp-ledger:X.Y.Z-rc.<n>`, the image smoke (L-SMOKE-IMAGE) run on it, build provenance attested, GitHub prerelease with the linux-x64 tarball |
| `vX.Y.Z` | the commit of a `vX.Y.Z-rc.<n>` | Release: **no build**. The candidate's image gets `X.Y.Z` (and `latest` when it is the newest `vX.Y.Z`; a fix to an older line does not move it); the GitHub release gets the candidate's tarball, its SHA-256 and the image digest |

`-rc.<n>` counts from 1 within a version. The guard refuses `vX.Y.Z-rc.<n>` once `vX.Y.Z` exists.

Every node says what it runs: the candidate's `X.Y.Z`, commit and tag, on `HEALTH` (`pp-client health`) and as
`pp_ledger_build_info` on `/metrics` ([NODE_METRICS.md § Build identity](../contracts/NODE_METRICS.md#build-identity)):
release.yml passes them into the image build.

**Dev images:** Actions → **release** → Run workflow with a ref on main (refused otherwise). It pushes
`pp-ledger:<lib>-dev.<sha>`, `<lib>` the newest `lib-v*` tag the commit holds (`7.9.0-dev.0123abcd`), and runs the
image smoke. No tag, no GitHub release, never `latest`.

## Library tags

| Tag | On | What happens |
|-----|----|--------------|
| `lib-vX.Y.Z` | `main` (or a release branch, for a fix a consumer's release branch needs) | Nothing runs and nothing is published: a pin for consumers. Semver on the library's API (`include/ledger/`, the CMake targets, `pp::ledger`) |

A library release has no version commit: no file names the library's version, the tag does (a dev image takes the
nearest `lib-v*` tag, release.yml). Once every check of the feature PR passed, tag its merge commit (annotated):
`git tag -a lib-vX.Y.Z <merge commit> -m "pp-ledger library X.Y.Z" && git push origin lib-vX.Y.Z`. A ruleset keeps
`lib-v*` tags from being moved or deleted.

**Pins** ([RL013](../../projects/release/DECISIONS.md#rl013--the-library-has-its-own-tags-lib-vxyz-consumers-pin-those)):
a consumer's `main` pins any `lib-v*` tag; its release branches pin only one whose commit a released
`vX.Y.Z` contains (`git merge-base --is-ancestor lib-vA.B.C vX.Y.Z`), which its CI checks. When a release changes the
library, its commit gets a `lib-v*` tag too.

## Maintainer flow

1. Land work on **`main`** (PRs; build CI green).
2. Cut the release branch once per X.Y: `git push origin main:refs/heads/release/2.0`.
   [`release-issue.yml`](../../.github/workflows/release-issue.yml) opens the issue "Release pp-ledger 2.0" from
   [the template](../../.github/ISSUE_TEMPLATE/release.md), assigned to whoever pushed the branch, and creates the
   label `backport release/2.0`. Tick its checklist there; the go / no-go is recorded there.
3. Tag a candidate on the branch:

   ```bash
   git fetch origin && git checkout --detach origin/release/2.0
   git tag -a v2.0.0-rc.1 -m "pp-ledger 2.0.0 rc.1"
   git push origin v2.0.0-rc.1
   ```

4. Test the candidate (the release issue's list). A fix lands on main, is backported, and gets the next candidate.
5. Release the candidate that passed by tagging **its commit**:

   ```bash
   git tag -a v2.0.0 <commit of v2.0.0-rc.N> -m "pp-ledger 2.0.0" && git push origin v2.0.0
   ```

6. Move the consumers' pins to `v2.0.0`; tell operators (the release notes: what changed, the
   upgrade order, any activation epoch).

A hotfix is the same from the affected branch: backport to `release/2.0`, `v2.0.1-rc.1`, then `v2.0.1` on its
commit.

## What a release may change

Until a network runs on a release, the chain format may change freely (today's rule:
[WIRE_SCHEMA.md](../contracts/WIRE_SCHEMA.md) — no backward compatibility, a new network). From the testnet's launch on
the `lib-v4` line on ([§ Networks and formats](#networks-and-formats)), for it and for mainnet after it
([RL006](../../projects/release/DECISIONS.md#rl006--a-live-chain-is-read-forever-rules-change-at-a-signed-epoch),
[RL010](../../projects/release/DECISIONS.md#rl010--the-testnet-is-live-the-freeze-starts-at-its-launch)):

| Change | Takes |
|--------|-------|
| Code only (no bytes on the chain, the wire or a node's files change) | A patch or minor release; operators upgrade when they choose |
| A new readable form (a new RPC field, a new node file version) | A minor release that still reads the old form; the old one is written until every supported release reads the new |
| A consensus change (block or record layout, validation, the committee, fees) | A release that knows the old rules and the new, the new switched on at an epoch the genesis quorum signs after operators upgraded. The mechanism is not built yet ([projects/release PHASES § R3](../../projects/release/PHASES.md#r3--rule-activation)) |
| A break nothing can bridge | A new network ([RE_GENESIS.md](RE_GENESIS.md)): the emergency path, never the upgrade path |

Every block a network made stays readable and verifiable by every later release: a node joining from genesis
replays it with the rules each block was made under.

## Version table

What each release writes and reads. A row changes in the PR that changes the format; the release issue checks it.

| Format | Where | 2.0 writes | 2.0 reads |
|--------|-------|-----------|-----------|
| Block header (`Ledger::Block::CURRENT_VERSION`) | [WIRE_SCHEMA](../contracts/WIRE_SCHEMA.md) | 10 | 10 |
| Genesis meta (`GenesisAccountMeta::VERSION`) | [WIRE_SCHEMA](../contracts/WIRE_SCHEMA.md) | 15 | 15 |
| Account (`UserAccount`, account leaf v3) | [WIRE_SCHEMA](../contracts/WIRE_SCHEMA.md) | 5 | 5 |
| Beacon certificate (`T_BEACON_CERT`) | [BEACON_AUTHORITY](../contracts/BEACON_AUTHORITY.md) | 3 | 3 |
| Ledger RPC protocols | [AMP_TRANSPORT](../contracts/AMP_TRANSPORT.md) | `/pp-ledger/rpc/1.0.0`, `/pp-ledger/rpc-bulk/1.0.0` | the same |
| RPC envelope (`Request` / `Response`) | [AMP_TRANSPORT](../contracts/AMP_TRANSPORT.md) | 2 | 1, 2 |
| Amp wire, addresses | pp-cpp-amp | 2, `/adp/2/` | 2, `/adp/2/` |
| Node files (`SignedTip`, `RewindReport`, `Equivocation`) | [LEDGER_STORAGE](../contracts/LEDGER_STORAGE.md) | 1 | 1 |
| Operation file (`.ppop`; `.json` before it) | [OPERATION_FILE](../contracts/OPERATION_FILE.md) | 1 | 1 |
| Key backup | [KEY_BACKUP](../contracts/KEY_BACKUP.md) | 1 | 1 |
| Key card (`.ppcard`, `pp-card`; pp-client) | pp-specs [CARD](https://github.com/people-post/pp-specs/blob/main/contracts/sharing/CARD.md) | 1 | 1; the earlier `pp-ledger-apps-keycard` 1 and `pp-relay-operator-request` 1, as keys their holders did not sign |
| Certificate file (`.ppcert`, `pp-certificate`; pp-client) | pp-specs [FILES](https://github.com/people-post/pp-specs/blob/main/contracts/sharing/FILES.md) | 1, kind `beacon-certificate` | 1, kind `beacon-certificate` (submit-tx) |

**On main since 2.0** (the next minor's column when it is cut): block header 11, genesis meta 17, account 6 (account
leaf v4), state export 5: the [program slot](../contracts/WIRE_SCHEMA.md#programs-records-24-and-25). Neither a
ledger nor a state export made by 2.0 is read by it: a network on the next release starts afresh. New since 2.0: the
network card, version 1 ([NETWORK_CARD](../contracts/NETWORK_CARD.md)), written and read by the library.

### Formats by library version

The chain formats each tag writes and reads. Each is read at its own version only: blocks are not migrated and a
state export is not converted, so **a network moves to a new format only by a new genesis** (a fresh network, or
[RE_GENESIS.md](RE_GENESIS.md) to carry its accounts). A node started on blocks of another format refuses at mount
(`Ledger::E_BLOCK_FORMAT`, "holds blocks of format N") and leaves its files as they are; it neither loads nor removes
them. A row changes in the PR that changes a format.

| Tags | Block header | Account (leaf) | Genesis meta | State export | Beacon certificate |
|------|--------------|----------------|--------------|--------------|--------------------|
| `release/v1.8.1` | 9 | 4 (v2) | 14 | 3 | 2 |
| `lib-v1.0.0` – `lib-v3.0.0`; `v2.0.0-rc.1` – `rc.4` (`release/2.0`) | 10 | 5 (v3) | 15 | 4 | 3 |
| `lib-v4.0.0` | 11 | 6 (v4) | 16 | 5 | 3 |
| `lib-v4.1.0` on | 11 | 6 (v4) | 17 | 5 | 3 |

The store under them (volume, file and index headers, version 1) is the same in every row; only what the blocks hold
differs.

`lib-v4.1.0` changed the genesis meta in a minor: a genesis written by `lib-v4.0.0` is not read by `lib-v4.1.0` on
(no network was made on it). From here on a stored or wire format changes only with a library major (`lib-vX.0.0`).

`lib-v8.0.0` is such a major for the program formats only
([PG052](../../projects/programs/DECISIONS.md#pg052--a-program-instance-names-its-token-held-money-and-a-calls-payment-are-maps)):
the program account (tag `0x70670002`), `T_PROGRAM_CREATE` and `T_PROGRAM_CALL` carry amounts and `held` by token,
and the four programs' terms are version 2. The chain formats above are unchanged (its row is `lib-v4.1.0 on`).
Programs are on no network, so no chain holds a program record of the old forms. With programs off, a node of this
major runs beside `lib-v7` nodes once L-SMOKE-MIXED has passed for the pair on the tagged commit (its row in
[§ Networks and formats](#networks-and-formats)).

### Networks and formats

Decided by the release owner ([RL014](../../projects/release/DECISIONS.md#rl014--the-testnet-launches-on-the-lib-v4-line-programs-off)):

- **The testnet launches on the `lib-v4` line** (the last row above), with no program switched on, and its chain
  formats are frozen from then: a later release reads every block it made, and a consensus change switches on at a
  signed epoch ([§ What a release may change](#what-a-release-may-change)). The product release it launches on is
  numbered later; `release/2.0` (block 10) gets no testnet. Its number sorts above 2.0.0: a host that follows the newest
  candidate image would otherwise take a 2.0.0 candidate, which is block 10 (or the hosts pin the image). The devnet
  starts afresh on the current `lib-v4`, programs off.
- **Programs are switched on, on any public network, only once the program phases are finished and their formats
  settled** ([projects/programs PHASES](../../projects/programs/PHASES.md)). The phases left change program formats
  only, not the chain's, so switching programs on needs no new genesis: every node first runs a library that has them
  (a node refuses a config naming a program it does not have), then a `T_CONFIG` switches them on at an epoch.
- **Programs are never switched on while any node of the network runs a `lib-v4.x` library.** The program formats
  and rules changed in the majors since, so such a node refuses the `T_CONFIG` (or reads the calls otherwise) and the
  network splits at that block. More generally, every node runs the same library major as the release that switches
  them on (formats change only at a major), at or above the minor that has the programs named. Before the switch the
  operator checks each node: `pp-client --host <node> health` prints its build `version`, `commit` and `tag`
  ([NODE_METRICS.md § Build identity](../contracts/NODE_METRICS.md#build-identity)), and in a pp-ledger clone
  `git merge-base --is-ancestor lib-vX.Y.0 <commit>` says whether that commit carries library `X.Y`. A node built by
  another project reports that project's build; its pin of pp-ledger names the library. The switch waits until
  every node passes. With programs off, nodes of `lib-v4.5.0` and later majors run in one network.
- **A mixed network is tested first.** Nodes of two libraries in one network is the state every node release on a
  running network passes through. It is allowed only for a pair of libraries that L-SMOKE-MIXED
  ([TEST_STRATEGY.md](TEST_STRATEGY.md)) has passed for, in both topologies, on the release's commit. Until it has
  passed, no network stays mixed longer than the upgrade takes, none across a checkpoint or a genesis renewal (the
  slot leader makes one at every checkpoint), and no `T_CONFIG` is sent on one.

  Pairs passed (the run is the record; a pair not listed has not):

  | Older library | Newer library (commit) | `mixed` run | Date |
  |---------------|------------------------|-------------|------|
  | `lib-v4.5.0` | `lib-v7.7.0` (`5fb9670`) | [51321571477](https://github.com/people-post/pp-ledger/actions/runs/51321571477) | 2026-12-23 |
  | `lib-v4.5.0` | `lib-v7.8.0` (`2f06b88`) | [51373234859](https://github.com/people-post/pp-ledger/actions/runs/51373234859) | 2026-12-23 |
  | `lib-v4.5.0` | `lib-v7.9.0` (`70f03cb`) | [51383104613](https://github.com/people-post/pp-ledger/actions/runs/51383104613) | 2026-12-23 |
  | `lib-v4.5.0` | `lib-v7.10.0` (`4d86c58`) | [51472029271](https://github.com/people-post/pp-ledger/actions/runs/51472029271) | 2026-12-24 |
  | `lib-v4.5.0` | `lib-v7.11.0` (`e239802`) | [51813430453](https://github.com/people-post/pp-ledger/actions/runs/51813430453) | 2026-12-25 |
  | `lib-v4.5.0` | `lib-v7.12.0` (`9d36286`) | [51857644994](https://github.com/people-post/pp-ledger/actions/runs/51857644994) | 2026-12-25 |
  | `lib-v4.5.0` | `lib-v7.13.0` (`4919e3f`) | [51864667822](https://github.com/people-post/pp-ledger/actions/runs/51864667822) | 2026-12-25 |
  | `lib-v4.5.0` | `lib-v7.14.0` (`175dc0f`) | [51876673434](https://github.com/people-post/pp-ledger/actions/runs/51876673434) | 2026-12-26 |
  | `lib-v4.5.0` | `lib-v7.14.1` (`2c4cd3e`) | [52553190734](https://github.com/people-post/pp-ledger/actions/runs/52553190734) | 2026-12-29 |
  | `lib-v4.5.0` | `lib-v7.15.0` (`a7b0697`) | [52643873660](https://github.com/people-post/pp-ledger/actions/runs/52643873660) | 2026-12-30 |
  | `lib-v4.5.0` | `lib-v7.15.1` (`671b59b`) | [52658084730](https://github.com/people-post/pp-ledger/actions/runs/52658084730) | 2026-12-30 |

  What a passed run covers for config updates: one made by `op config-set` that changes the heartbeat slots (its one
  setting at each row's newer library), pending across a genesis renewal and in force from its epoch at a checkpoint,
  with renewals and checkpoints sealed by both libraries. Any other config update, any change to `programs` included,
  is not covered by the run and waits until the network runs one build. Programs stay off while any `lib-v4` node is
  in the network.
- **A config update keeps the network id**
  ([B040](../../projects/beacon-authority/DECISIONS.md#b040--a-config-update-cannot-change-the-network-id)): a
  validation change, at every height, from `lib-v7.8.0`. Builds before it take a `T_CONFIG` that
  changes the network id; builds with it refuse one. Before a network takes a node release with it, its operator
  checks the network's history: a relay of the new build, started fresh from genesis, reaches the tip (a block against
  the rule stops it there, named); or every `T_CONFIG` along the chain names the genesis id. While the network mixes
  builds with and without the rule, the one update they judge differently is one that changes the network id, which
  the tools refuse (`op show` marks it `REFUSED`, `op sign` and `op submit` refuse it, from `lib-v7.7.0`); every other
  update follows the pair's mixed run below.
- **No node older than the build that made its network's genesis.** A genesis writes its build's default program
  parameters (`defaultPrograms`), and an older library may not read them: a `lib-v4.5.0` node on a network a later
  major made refuses the first `T_CONFIG` block ("the bond's parameters are of another version") and stalls. Updates
  never rewrite them: `op config-set`, `op programs-on` and every genesis renewal carry the config in force byte for
  byte, so a network keeps the parameters its genesis wrote whichever builds join it later. A re-genesis is a new
  genesis ([RE_GENESIS.md](RE_GENESIS.md)): every node is upgraded to the build that makes it before, never after.
- **Once a program is on, its formats change only as a consensus change:** the release reads both versions, and the
  new one is written from a signed epoch. Changed in place, a network's recorded calls would no longer verify on
  replay, its program accounts' storage would be misread, and statements signed in the old form refused.

Networks ([RL009](../../projects/release/DECISIONS.md#rl009--three-networks-devnet-testnet-then-mainnet-long-after)):
the public ones. Every release runs on the testnet before mainnet. (The devnet is ours: dev images, reset at will, not
listed.)

| Network | Network id | Genesis block hash | Runs | Launched |
|---------|------------|--------------------|------|----------|
| testnet | | | | Not yet: on the `lib-v4` line, programs off ([§ Networks and formats](#networks-and-formats); [projects/release PHASES § R4](../../projects/release/PHASES.md#r4--testnet-launch)) |
| mainnet | | | | Not yet: after the testnet's run ([§ R6](../../projects/release/PHASES.md#r6--soak-then-mainnet)) |

## Upgrading a network

Each node's operator upgrades their own nodes, one at a time, in the order the release notes give. Only a release
whose change is code only or a new readable form ([§ What a release may change](#what-a-release-may-change)) is rolled
out this way; a consensus change waits for rule activation.

**Before**

1. Read the release notes: the order, any step between nodes, any activation epoch.
2. Check the pair: the oldest library running on the network beside the new one is in
   [§ Networks and formats](#networks-and-formats) "Pairs passed". If it is not, the whole network moves in one
   sitting: not mixed across a checkpoint or a genesis renewal, and no `T_CONFIG` sent until every node runs the new
   build. If it is, the only config update sent while the network is mixed is the one the pair's run covers; any
   other, a `programs` change included, waits until every node runs the new build, and programs stay off while any
   `lib-v4` node is in the network ([§ Networks and formats](#networks-and-formats)).
3. Before the first node takes a release from `lib-v7.8.0` on, check the network's history for B040: a relay of the
   new build, started fresh from genesis, reaches the tip, or every `T_CONFIG` along the chain names the genesis id
   ([§ Networks and formats](#networks-and-formats), "A config update keeps the network id").
4. Note what each node runs now: `pp-client --host-file <work dir>/listen.multiaddr health` (its `version`, `commit`
   and `tag`; [NODE_METRICS.md § Build identity](../contracts/NODE_METRICS.md#build-identity)).
5. Keep the previous binary or image. Going back is the same steps with it, on the same work directory: a release
   still writes the old form of anything it can read in a new one until every supported release reads the new. Never
   below the build that made the network's genesis; once programs are on, never off the library major that switched
   them on, nor below its minor that names them. Going back mixes the network again, so step 2 holds on the way back
   too ([§ Networks and formats](#networks-and-formats)).
6. Check each host's clock (`chronyc tracking` or `timedatectl`): a relay or a miner further than 15 s from all of
   its upstreams seals no block, says no block is final and answers no time until the two agree within that. A
   miner whose only upstream is a relay past its bound does not start until that relay's clock is right; the
   relay's `health --ready` says why
   ([LEDGER_TOPOLOGY.md § Time and slots](../architecture/LEDGER_TOPOLOGY.md#time-and-slots)).
7. Run every node under a supervisor that starts it again when it exits (systemd `Restart=on-failure`, or
   `restart: unless-stopped` as in [`deploy/compose.yml`](../../deploy/compose.yml)). A relay or a miner whose
   upstream is not back within its startup window (5 minutes) exits non-zero, its log saying why ("onStart() failed:
   …"); the supervisor brings it back once the upstream is.

**Each node**, with no order in the notes: the beacon, then the relays, then the miners (the order L-SMOKE-MIXED's
topology B runs). For each:

1. Stop it with `SIGTERM` (as `docker stop` does) and wait for it to exit: a clean stop writes its ledger. Never start
   the new build while the old one runs on the same work directory, and never run two beacons with one key, even for
   a moment ([MOVING_THE_BEACON.md § Never](MOVING_THE_BEACON.md#never)).
2. Start the new build on the same work directory, config and keys.
3. Wait for `health --ready` to pass, then check that `health` shows the new build and that `nextBlockId` is within a
   few blocks of the beacon's before the next node.

What each stop does to the network:

- **The beacon:** writes stop for as long as it is down. Transfers through a relay are answered "busy" or "the
  upstream did not answer in time" at once (L-LOAD-UPSTREAM), reads go on, and no block is made. It replays its
  ledger from genesis before it serves, so the pause grows with the chain: time a restart on a copy of the work
  directory first. Once it is back, relays sync again within seconds (a dial that failed waits 1 s, then longer, up
  to 30 s), miners register again within a minute, and the first block skips the slots it missed. Only a miner
  already due (no block for `minerDueAfterSlots`, a day by default) and elected in those slots is charged for them,
  so a restart of minutes charges nobody in practice ([MOVING_THE_BEACON.md](MOVING_THE_BEACON.md)).
- **A relay:** its miners move to their next `beacons[]` entry, or wait for it and register again once it is back.
  Clients reading through it are not answered until it is back.
- **A miner:** its slots go empty while it is down; the chain goes on. Wait until it produces again (`health`
  `blocksCommitted` above 0) before stopping the next one, and do not restart every miner in the epoch a checkpoint
  rotation opens ([SETUP.md § Troubleshooting](SETUP.md#troubleshooting)).

**After:** every node's `health` shows the new build; the release issue records when each network finished.

**After an outage of the whole network** (every node down at once, a host restart, a power loss), start the nodes in
any order. A relay or a miner whose upstream is down waits for it; once the beacon is back the network goes on with
the history every node held, as L-SMOKE-COLD-RESTART checks with the beacon started last. If the beacon stays down
past the startup window, the others exit and their supervisor starts them again.

## Release branches and backports

The rules and bots for `release/X.Y`:

- **What a branch takes:** fixes only. No features and no format changes; an additive change only where a fix needs
  it. The newest branch takes every fix; an older branch a network still runs takes security fixes and fixes for
  that network.
- **Backport:** merge the fix to main, label the PR `backport release/X.Y` (before or after the merge).
  [`backport.yml`](../../.github/workflows/backport.yml) cherry-picks its commits with `-x` onto
  `backport/pr-<N>-to-release-X.Y`, opens a PR to the branch linking the original, asks the release owner (repo
  variable `RELEASE_OWNER`; the author when unset) for review, and dispatches build CI on it. A conflict is reported
  on the original PR with the commands to do it by hand; the bot never resolves one. Whoever does says what differs
  on a line `branch-specific backport: …` in the commit message. A backport touching `.github/workflows/` is done by
  hand (the workflow token cannot push it).
- **A fix only a release branch needs:** a PR straight to the branch with the label `release-branch-only` and a line
  `Why not on main: …`. [`release-branch-pr.yml`](../../.github/workflows/release-branch-pr.yml) checks every PR to a
  release branch: that, or every commit's cherry-pick trailer naming a commit on main (or a `branch-specific
  backport` line).
- **Closing a branch** (no network runs it any more): close its open backport PRs, rename the label to
  `closed release/X.Y`, lock the branch in branch protection. The branch and its tags are kept.

## Checklist before tagging

### Candidate (`vX.Y.Z-rc.<n>`)

- [ ] Fixes on **main** first, backported to **`release/X.Y`**; the commit is on it (the guard refuses it otherwise)
- [ ] `release/X.Y` build CI green
- [ ] The version table row for X.Y matches what the branch writes and reads

### Release (`vX.Y.Z`)

- [ ] The candidate that passed is on **this commit** and its GitHub prerelease exists
- [ ] The release issue's go is recorded
