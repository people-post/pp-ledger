# Release — decisions

Rationale for [DESIGN.md](DESIGN.md). When behaviour ships, promote it into `docs/` and mark the entry
**superseded by** that doc.

## RL001 — pp-ledger releases as a product: release branches and candidates

**Date:** 2026-11-24
**Status:** Accepted (Hongwei, 2026-11-24). Supersedes, for pp-ledger, the earlier rule "the libraries (pp-cpp-*) and
pp-ledger have only `main`".
**Superseded by:** [docs/ops/RELEASE.md](../../docs/ops/RELEASE.md) (the process; this entry keeps the why).
**Decision:** pp-ledger has `main` and one `release/X.Y` per minor release, with a backport bot, a release-branch PR
check and a release issue per branch, as the project's release train.
**Rationale:** pp-ledger is a network's software, not only a library compiled into a product: operators run its
nodes and need a fix without taking main's features, and a chain's format is frozen once a network runs. The
machinery already exists and works elsewhere in the project; copying it keeps one way of releasing across the repos.
**Alternatives:** Main plus tags, as the pp-cpp-* libraries (a fix to a running network would carry everything since
its release); a branch cut only when needed (the first fix is the worst moment to set it up).

## RL002 — Tags are vX.Y.Z-rc.N and vX.Y.Z

**Date:** 2026-11-24
**Status:** Accepted (Hongwei, 2026-11-24).
**Decision:** Candidates `vX.Y.Z-rc.<n>` and releases `vX.Y.Z`, on `release/X.Y` only. The `release/vX.Y.Z` form is
retired; its tags stay (immutable) and the release workflow no longer takes it.
**Rationale:** `release/…` names a branch here from now on, as elsewhere in the project; a tag of the same shape is a
trap. The form matches the project's other release tags.
**Alternatives:** Keep `release/vX.Y.Z` (clashes with the branch names).

## RL003 — Built once: a release promotes its candidate

**Date:** 2026-11-24
**Status:** Accepted (Hongwei, 2026-11-24).
**Decision:** A candidate builds the image once, runs the image smoke on the pushed image, attests its build
provenance and publishes a prerelease with the tarball. The release tag on the same commit re-tags that image
(`docker buildx imagetools create`, same digest) and releases that tarball with its SHA-256. `latest` moves only
for the newest `vX.Y.Z`. Dev images (`0.0.0-dev.<sha>`) are built by hand from main only, untagged.
**Rationale:** What operators run is exactly what was tested. The old workflow rebuilt on every tag and moved
`latest` on any tag, so a fix to an older line would have become `latest`.
**Alternatives:** Build on the release tag (a rebuild is not the tested bytes).

## RL004 — The first release is 2.0.0

**Date:** 2026-11-24
**Status:** Accepted (Hongwei, 2026-11-24).
**Decision:** The first real release is 2.0.0: the first a network launches on, and from which the chain format is
frozen ([RL006](#rl006--a-live-chain-is-read-forever-rules-change-at-a-signed-epoch)). That network is the testnet
([RL009](#rl009--three-networks-devnet-testnet-then-mainnet-long-after)); mainnet launches later, on the release of the
day.
**Rationale:** Nothing has been released for real, so 1.0.0 was considered first; but `release/v1.0.0` …
`release/v1.8.1` already exist as development pins, and a `v1.0.0` beside them would read as older than them, and
the consumers' pins would seem to go backwards. 2.0.0 is past all of them.
**Alternatives:** 1.0.0 (clashes with the old tags); 1.9.0 (continues a numbering that never meant a release).

## RL005 — Consumers pin candidates on main, releases on release branches

**Date:** 2026-11-24
**Status:** Accepted (Hongwei, 2026-11-24). Superseded in part by [RL013](#rl013--the-library-has-its-own-tags-lib-vxyz-consumers-pin-those)
(what consumers pin); the guarantee it keeps, that a consumer's release ships only tested ledger code, stands.
**Decision:** Consumers' `main` may pin a pp-ledger candidate or release; their release branches pin releases only.
A consumer's release branch that needs a ledger fix takes a pp-ledger patch release from the branch it pins.
**Rationale:** Release tags now come only from release branches, so a consumer needing a ledger change on main would
otherwise wait for a release. Candidates are immutable tags too, so a pin on one is reproducible; a product release
still ships only on a tested pp-ledger release.
**Alternatives:** Releases only (a release for every pin bump); commit SHAs on main (no tag says what was tested).

## RL006 — A live chain is read forever; rules change at a signed epoch

**Date:** 2026-11-24
**Status:** Accepted (Hongwei, 2026-11-24): the mechanism is built before 2.0.0. The testnet launches on the `lib-v4`
line instead ([RL014](#rl014--the-testnet-launches-on-the-lib-v4-line-programs-off)): the mechanism is built before
that launch.
**Decision:** From the network that launches on 2.0.0 on — the testnet
([RL010](#rl010--the-testnet-is-live-the-freeze-starts-at-its-launch)) — every release reads and verifies every block
that network, and every later one, made, with the rules it was made under. A consensus change ships in a release that knows both rules and switches on at
an epoch the genesis quorum signs after operators upgraded; a node that does not know the rules a signed activation
names stops before its epoch with "update needed". Re-genesis stays the emergency path. Until then, today's rule
(a format change is a new network) stands.
**Rationale:** A chain's history cannot be re-encoded, and its nodes are run by different people who upgrade at
different times. Without an activation in 2.0.0, the network's first rule change could only be a re-genesis: a new
network id, every signature void, every service and wallet re-pointed. Signed by the genesis quorum like `T_CONFIG`,
so nothing new holds the power to change the rules.
**Alternatives:** Activation at a height compiled into the release (operators who have not upgraded fork off
silently, and a bad height needs another release); re-genesis per rule change (above).

## RL007 — A network launch is not a release

**Date:** 2026-11-24
**Status:** Accepted (Hongwei, 2026-11-24).
**Decision:** Launching a network has its own runbook in this repository: the genesis key ceremony, the beacon's
init, publishing the network id and genesis block hash (the pin consumers trust) and the version table's network row.
It runs twice: for the testnet, then for mainnet, each with its own keys and holders
([RL009](#rl009--three-networks-devnet-testnet-then-mainnet-long-after)).
Where the nodes run is infrastructure's (Leo's); its hosts, accounts and deploys stay out of this public repository.
**Rationale:** A launch happens once and is about keys and trust, a release happens often and is about bytes; mixing
them would make every release look like a launch, or hide the launch's steps in a release checklist.

## RL008 — Hongwei is the release owner

**Date:** 2026-11-24
**Status:** Accepted (Hongwei, 2026-11-24).
**Decision:** Hongwei (`@yhw1630`, the repo variable `RELEASE_OWNER`) owns pp-ledger's releases: cuts `release/X.Y`,
pushes the candidate and release tags, reviews backport PRs and records the go / no-go in the release issue.
**Rationale:** One person answers for what a network runs; the backport bot asks the release owner to review.

## RL009 — Three networks: devnet, testnet, then mainnet long after

**Date:** 2026-11-27
**Status:** Accepted (Hongwei, 2026-11-27).
**Decision:**

| Network | For | Runs | Reset | Tokens |
|---------|-----|------|-------|--------|
| **devnet** | Us: tests, rehearsals (the launch runbook first), the lab | Dev images of main | At will | Worthless |
| **testnet** | Users trying the chain before the real thing; operators practising; the soak | Candidates first, then releases | Rarely: only at a critical failure ([RL010](#rl010--the-testnet-is-live-the-freeze-starts-at-its-launch)) | Worthless, handed out by hand ([RL012](#rl012--testnet-tokens-by-hand-from-an-onboarding-account)) |
| **mainnet** | The real chain | Releases only, after the testnet ran them | Never (re-genesis is an emergency) | Real |

The testnet launches on 2.0.0 (the `lib-v4` line since
[RL014](#rl014--the-testnet-launches-on-the-lib-v4-line-programs-off)) and runs for a noticeable time before mainnet: mainnet launches only when the go-ahead
criteria hold ([RL011](#rl011--mainnet-launches-when-the-testnet-met-its-go-ahead-criteria)), on the release of that
day, with a genesis and keys of its own. Every release reaches the testnet before mainnet. Where the networks run is
infrastructure's (Leo's): the devnet apart from the two public networks.

A client chooses its ledger network itself, by network card (network id and genesis hash), not through anything else
it is configured for: during the soak the only public chain is the testnet, so a product's production setup runs on
it. Our app ships our networks' cards (mainnet the default, the testnet beside it) and lets a user add any other; no
network is mandatory and there is no signed list of networks. A successor of our mainnet after a re-genesis reaches
users as the app's new default, with our announcement. For the app this means a tester build opens only our test
networks, keys are per network and the network is always shown.
**Rationale:** Users and operators need a chain to try with nothing at stake, and the release process needs a place
where every release runs before it touches value; we need a third we can break. A long testnet run before mainnet
finds what only time and strangers find, and exercises the upgrade path (rule activation) before it matters.
**Alternatives:** A testnet only (it could no longer be reset at will, and every experiment would be public); mainnet
first, testnet beside it later (the upgrade path first tried on real value).

## RL010 — The testnet is live: the freeze starts at its launch

**Date:** 2026-11-27
**Status:** Accepted (Hongwei, 2026-11-27). It launches on the `lib-v4` line, not 2.0.0
([RL014](#rl014--the-testnet-launches-on-the-lib-v4-line-programs-off)).
**Decision:** The testnet is the first live network: from its launch on 2.0.0 the chain format is frozen (RL006), a
consensus change switches on at a signed epoch, and every release reads every block it made. It is reset only at a
critical failure the network cannot otherwise survive (keys lost or stolen with no recovery, a consensus failure with
no fix that keeps the chain): by re-genesis ([RE_GENESIS.md](../../docs/ops/RE_GENESIS.md)), announced ahead,
accounts carried over. Never to make an upgrade easier.
**Rationale:** The soak is worth most if the testnet lives under mainnet's rules: an upgrade through rule activation
runs there first, with outside operators, where a mistake costs nothing real. A testnet that resets on every breaking
change would leave that path untried until mainnet.
**Alternatives:** Resets at will (cheaper, but tests nothing mainnet needs); never reset (a critical failure would
leave it dead).

## RL011 — Mainnet launches when the testnet met its go-ahead criteria

**Date:** 2026-11-27
**Status:** Accepted (Hongwei, 2026-11-27): the starting numbers; changed here when they change.
**Decision:** Mainnet's go-ahead, recorded with who decided and when (the release issue of its release):
- the testnet ran **at least 3 months**;
- **at least one release upgraded the testnet through rule activation**, and a miner producer key replacement and a
  beacon key rotation were drilled on it;
- **no consensus incident in the last 30 days**, and none open;
- **at least 3 outside operators** ran relays or miners on it;
- **a load test** at several times the load expected at mainnet's launch passed;
- **an external security review** of consensus and the cryptography is done and its findings handled.
**Rationale:** "A noticeable time" needs a definition that says when it is over; each criterion is something only a
long, public run (or someone from outside) can show.

## RL012 — Testnet tokens by hand, from an onboarding account

**Date:** 2026-11-27
**Status:** Accepted (Hongwei, 2026-11-27).
**Decision:** Testnet tokens are handed out by hand at first, from an onboarding account: an ordinary account with a
small balance, topped up from the reserve now and then ([CONFIGURATION.md](../../docs/ops/CONFIGURATION.md), key
custody tiers). The reserve and registrar keys stay cold on the testnet as on mainnet. A faucet service may come later.
**Rationale:** A faucet is a service to build, run and protect from being drained; by hand is enough while users are
few, and the custody practice is the one mainnet will use.

## RL013 — The library has its own tags, lib-vX.Y.Z; consumers pin those

**Date:** 2026-12-03
**Status:** Accepted (Hongwei, 2026-12-03).
**Decision:** pp-ledger has two version lines on one `main`:
- **The library** (the headers under `include/ledger/`, the CMake targets and the `pp::ledger` namespace that
  consumers build against) is tagged `lib-vX.Y.Z` on `main`. A library release bumps the version in the feature PR
  (its last commit), not in a PR of its own; the merge commit is tagged (annotated) once every check of the PR
  passed. Its version is semver on that API (a namespace or header change that breaks a consumer is a major). It
  publishes nothing: no image, no GitHub release.
- **The product** (the nodes' image and binaries) keeps RL001–RL003: `release/X.Y`, `vX.Y.Z-rc.N`, `vX.Y.Z`.

The two numbers are independent; the library starts at `lib-v1.0.0`, the commit `v2.0.0-rc.1` was cut from.
Consumers pin `lib-v*` tags: their `main` any, their release branches only one whose commit a released `vX.Y.Z`
contains (`git merge-base --is-ancestor lib-vA.B.C vX.Y.Z`; their CI checks it). When a product release changes the
library, its commit also gets a `lib-v*` tag, so a tested pin always exists. The release workflow triggers on `v*`
only, which `lib-v*` does not match; a ruleset keeps `lib-v*` tags from being moved or deleted.
Amended 2026-12-17 (Hongwei): consumers pin `lib-v*` tags on `main` and on release branches alike, any of them. A
library tag is the library's release: cut on a `main` whose checks passed, semver on the API. On a release branch a
pp-ledger pin is a `lib-v*` tag, never a candidate, a dev tag, a branch or a commit; the consumer's CI checks the tag's
form, not its ancestry. A product release is about the network and its operators; a consumer's own candidates test
what the consumer ships. "Only one a released `vX.Y.Z` contains" is withdrawn.
**Rationale:** A consumer needing a library change (the `pp::ledger` namespace, 2026-12-03) had to wait for, or cut, a
product candidate: images and a release issue for an API change. And a product release is about the network
(protocol, activation epochs, operator notes), which a library version does not describe.
**Alternatives:** One version line (library users wait for product releases, every library change forces one); a
repo for the library (it shares its code and tests with the nodes, and a repo is born only for a second user).

## RL014 — The testnet launches on the lib-v4 line, programs off

**Date:** 2026-12-16
**Status:** Accepted (Hongwei, 2026-12-16). Replaces "on 2.0.0" in RL006, RL009 and RL010; the rest of them stands.
**Decision:**
- **The testnet launches on the `lib-v4` line** (block header 11, account 6, genesis meta 17, state export 5;
  [RELEASE.md § Formats by library version](../../docs/ops/RELEASE.md#formats-by-library-version)), with no program
  switched on. Its chain formats are frozen from its launch (RL006, RL010). The product release it launches on is
  numbered later, by the release owner, above 2.0.0; `release/2.0` (block 10) gets no testnet. The devnet starts afresh now on the current `lib-v4`, programs off.
- **Programs are switched on, on any public network, only once the program phases are finished and their formats
  settled** ([projects/programs PHASES](../programs/PHASES.md)): pg8, a `T_CONFIG` at an epoch after every node runs a
  library that has them. Switching them on needs no new genesis.
- **Once a program is on, its formats change only as a consensus change:** a release reads both versions, and the new
  one is written from an epoch the genesis quorum signs (RL006). A format changed in place would leave the network's
  recorded calls unverifiable on replay, its program accounts' storage misread and signed statements refused.
**Rationale:** 2.0.0's candidates are block 10, which the current library does not read (a format change is a new
genesis); a testnet launched on them would need a re-genesis before its first upgrade. The remaining program phases
change program formats only, not the chain's, so the testnet can launch before them and switch programs on later by
config alone.
**Alternatives:** Launch on 2.0.0 (block 10: the testnet would start on a line nothing builds on); wait for the
programs (a launch held on work that does not touch the chain's formats).
