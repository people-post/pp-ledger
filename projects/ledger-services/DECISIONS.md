# Ledger services — decisions

Rationale for [DESIGN.md](DESIGN.md). The program these follow is pp-specs
[programs/node-services](https://github.com/people-post/pp-specs/tree/main/programs/node-services) (its decisions are
NS, cited with the program's name). This is direction: an entry is **Accepted** where Hongwei agreed it, **Proposed**
where it waits, **Open** where it is still to be designed. When a feature ships, promote it into `docs/contracts/` and
mark the entry **superseded by** that doc.

## LS001 — Services anchor on the ledger; the ledger does not host them

**Date:** 2026-11-29  
**Status:** Accepted (Hongwei, 2026-11-29, as node-services NS003 and NS004)  
**Decision:** A service that needs the ledger's order or time does its work off the ledger (a community's sequencer,
a bank's books, a meter) and puts a commitment on it: a Merkle root per batch, one transaction per batch, by an
ordinary account. An anchor proves "no later than" and that one history was committed, nothing more. How an anchor is
carried (a transaction of its own, or an existing field) is to be designed.  
**Rationale:** The ledger is slow, public and charges per transaction; services are fast, often private and many. An
anchor gives accountability (a sequencer can't match two orders to one root) at one fee per batch.  
**Alternatives rejected:** services running on the ledger per event (fees, latency, privacy); no anchor (a node would
be trusted for order, against NS003).

## LS002 — Expiry is lazy, read at a stated height

**Date:** 2026-11-29  
**Status:** Accepted (Hongwei, 2026-11-29, as node-services NS010)  
**Decision:** A condition such as an expiry or a validity is evaluated against ledger time when it is read, with no
transaction. Every such rule names the height it reads: a read that moves value or gives up custody reads the
finalized height ([FN007](../finality/DECISIONS.md#fn007--each-blocks-header-carries-when-it-is-final)); a read that
only shows something may read the tip. Gateways never supply the time
([ledger-topology § Time](../ledger-topology/DESIGN.md)).  
**Rationale:** Most deadlines need nothing to happen at the deadline, only a correct answer afterwards. Nodes may
rewind above the finalized height ([FN003](../finality/DECISIONS.md)), so a value decision on the tip could be undone.

## LS003 — Ledger timers are a short list; new ones paid when created

**Date:** 2026-11-29  
**Status:** Accepted (Hongwei, 2026-11-29, as node-services NS010)  
**Decision:** The ledger applies a timer itself only for a system action. The ones it already runs stay as they are:
account renewals (each renewal pays for the period after it; an account that can't pay ends,
[WIRE_SCHEMA § Account / ledger model](../../docs/contracts/WIRE_SCHEMA.md#account--ledger-model)), recovery takeovers
([AR005](../account-recovery/DECISIONS.md#ar005--applied-at-an-epochs-first-block-after-its-records),
[AR008](../account-recovery/DECISIONS.md#ar008--the-delay-ends-at-an-epoch-start-at-least-half-an-epoch-on)) and
deregistering miners that miss their slots
([WIRE_SCHEMA § Miner registration and liveness](../../docs/contracts/WIRE_SCHEMA.md#miner-registration-and-liveness)).
A new timer (releasing a bond, say) is added only when lazy reads, claims and bounty keepers can't serve, and the
transaction that creates it pays for it. Anything else is lazy (LS002), claimable, or triggered by a keeper.  
**Rationale:** Every timer is work for every producer in some block; keeping them few keeps blocks predictable.

## LS004 — Bonds and slashing for services

**Date:** 2026-11-29; the design 2026-12-10  
**Status:** Accepted as [programs](../../docs/contracts/PROGRAMS.md) builds it (Hongwei, 2026-12-13; was Proposed 2026-12-10,
needed by node-services NS008 and pp-specs bank BA010): the same checks as generic programs behind two transactions;
the seven types below (point 6) and "nothing is swept" (point 4, now a pay-out that lives as long as its rent is paid)
are superseded by it.  
**Decision:** The ledger lets an account lock a bond that a stated proof of misbehaviour slashes: first for a custodial
bank (LS005), later for community sequencers and keepers. As designed in [§ 4.1](DESIGN.md#41-the-bond-ls004):
1. **Every proof is checked by the ledger alone** (signatures, Merkle paths, heights, amounts), no judge. For a bank:
   a missing anchor past its period's deadline; two receipts the bank signed for one journal entry; a receipt, or an
   account's balance, the bank could not show in its anchored trees when challenged.
2. **The anchor is checked when written:** refused above the reserve accounts' balance, above `ratio × bond`, or a
   second time for one period. A bank that is short can't anchor, and a missing anchor is a proof.
3. **Absence is a challenge:** the challenger posts a signed receipt and a small deposit; the bank answers with a short
   Merkle path; unanswered past the deadline, anyone claims the slash. Deadlines are read lazily (LS002), never timers.
4. **The slashed bond** pays a bounty to the prover and the rest to the customers, in proportion to their balances in
   the last good anchor, each claiming with their own inclusion proof. Nothing is swept.
5. **Release is a claim** after a cooling-off period past the bank's last anchor, with no challenge open (not a ledger
   timer, LS003).
6. **A short list of native transaction types** (`bond_lock`, `anchor`, `challenge`, `answer`, `slash`, `claim_share`,
   `bond_release`), not general contracts (LS008). The ratio and the periods are per network (LS010).

Miners are not affected: their penalty stays the cool-down. Two format needs follow for LS005 and pp-specs bank BA012:
the anchor carries a Merkle root over the period's journal entries (so an answer is a short path, not the chain of every
later entry), and a receipt carries the account's balance after its entry (so a balance can be challenged).  
**Rationale:** Proof of reserves without a cost for failing it is only a statement; a bond makes the custodial tier
accountable before channels exist. Checks the ledger makes alone keep slashing free of judgment, and challenges turn
"the bank left it out", which can't be proven directly, into "the bank could not show it", which can.  
**Alternatives rejected:** a bond that covers all customer money (no bank would lock it; the ratio and the caps bound
the gap instead); a committee that judges disputes (trust where the point is to need none); general smart contracts for
it (a larger surface to audit than seven fixed transactions).

## LS005 — Proof of reserves for custodial banks

**Date:** 2026-11-29  
**Status:** Accepted as direction (Hongwei, 2026-11-29, as node-services NS008); the format is open  
**Decision:** A custodial bank anchors, each period, a commitment to its customers' balances (a Merkle sum tree) and
holds at least their sum on the ledger. Each customer can check that their balance is included and the sum is covered;
a bank deposit leaves its books only at finality
([finality](../finality/DESIGN.md)). A failed check is the proof LS004 slashes on.  
**Rationale:** Custody first is the simplest fast tier ([product DESIGN § 9](../../docs/product/DESIGN.md#9-off-chain-settlement--small-transactions-and-periodic-sync)
names its counterparty risk); proof of reserves bounds that risk without channels.

## LS006 — Locks and timeouts, ready for channels and escrow

**Date:** 2026-11-29  
**Status:** Proposed  
**Decision:** Hash locks, time locks (claimable after T, refundable after T′) and the multi-signature the ledger already
has are the building blocks for non-custodial payment channels and for escrow with an arbiter (k-of-n, with a
dispute). They come after custodial banks (node-services NS008, NS013), and are designed so channels can be added
without changing the bank's interface.  
**Rationale:** Channels and escrow remove trust in a bank, but cost a design and watchtowers; designing the locks now
only keeps the door open.

## LS007 — Randomness for value waits for a verifiable source

**Date:** 2026-11-29  
**Status:** Accepted (Hongwei, 2026-11-29)  
**Decision:** The epoch seed ([WIRE_SCHEMA § Epoch seed](../../docs/contracts/WIRE_SCHEMA.md#epoch-seed)) is not used
as randomness for anything that moves value or picks a party (an arbiter, a lottery): the beacon knows its future
reveals ([BEACON_AUTHORITY § Seed chain](../../docs/contracts/BEACON_AUTHORITY.md#seed-chain)), a bit can still be
biased, and it changes once per epoch. Such uses wait for a verifiable random function or a commit-reveal among the
parties.  
**Rationale:** The seed is fit for leader election, which is what it was built for; a service drawing value from it
would trust the beacon more than the ledger does.

## LS008 — Smart contracts, zero-knowledge proofs and credentials: planned, scope open

**Date:** 2026-11-29  
**Status:** Open (Hongwei, 2026-11-29: they belong to the ledger, node-services NS004)  
**Decision:** Self-executing rules (planned in [product DESIGN § 6](../../docs/product/DESIGN.md#6-user-accounts--holding-and-doing)),
zero-knowledge proofs ([ENCRYPTED_TOKEN.md](../../docs/product/ENCRYPTED_TOKEN.md)) and credentials with revocation
(NAME_DIRECTORY § 6.2's attestations) are ledger work. What the services need from them first: private tallies, a
credential shown selectively, revocation checked lazily (LS002). Their scope is decided when a tier needs them.
[Programs](../../docs/contracts/PROGRAMS.md) (accepted 2026-12-13) fixes the slot contracts would take (program accounts, two
transactions, host functions); the engine stays open here.

## LS009 — Names need no reclaim timer

**Date:** 2026-11-29  
**Status:** Accepted (Hongwei, 2026-11-29)  
**Decision:** A domain ends with its account
([DN004](../domains/DECISIONS.md#dn004--a-domain-ends-with-its-account)), which ends when it stops renewing (LS003), so
no timer reclaims an expired name. A local's optional `expires`
([NAME_DIRECTORY.md](../../docs/product/NAME_DIRECTORY.md)) is read lazily (LS002).

## LS010 — Every feature is per network

**Date:** 2026-11-29  
**Status:** Accepted (Hongwei, 2026-11-29)  
**Decision:** Each ledger feature here is a feature of whichever ledger a network's card chooses, never of our
network's ledger in particular. A service names the network its anchors, bonds and
deadlines are on.  
**Rationale:** Ledger-first must not make the org's network a dependency.
