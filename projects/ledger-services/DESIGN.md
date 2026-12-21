# Ledger services — design

What the services a network of nodes provides ask of the ledger. The master idea is pp-specs
[programs/node-services](https://github.com/people-post/pp-specs/tree/main/programs/node-services): a service is a cell
of function × who × when, and the ledger is the layer of shared truth (order, time, value, rules, uniqueness, proofs),
with banks as fast value, nodes as data and availability, devices as keys and private state. Its NS004 sends anything
that naturally fits the ledger here, even where pp-ledger lacks it today, smart contracts and zero-knowledge proofs
included. Decisions are in [DECISIONS.md](DECISIONS.md) (LS), status in [CURRENT_STATE.md](CURRENT_STATE.md).

"Relay" in this project is always the ledger relay (a full-chain gateway, [product DESIGN § 3](../../docs/product/DESIGN.md#3-network-participants-beacon-relays-and-miners));
the program's message relay is the "mailbox".

## 1. What the ledger is good for

A **slow, global, public, final** clock and order: a 5 s slot, inclusion within seconds, finality at a block's
`finalAt` (a day by default, [finality](../finality/DESIGN.md)), a fee per transaction. So it suits timestamps,
deadlines, global uniqueness, value and custody; it is wrong for anything live, anything private, or one transaction
per event. Most services use it as **two layers: fast and local, anchored globally**: a node or a bank does the work
in real time, and the ledger holds a commitment to what it did, plus money and deadlines where those are involved
([LS001](DECISIONS.md#ls001--services-anchor-on-the-ledger-the-ledger-does-not-host-them)).

## 2. The catalogue

What services need, whether the ledger has it, and who needs it first.

| Feature | Used for | Today | Decision |
|---|---|---|---|
| **Anchored commitments** (a Merkle root per batch, "no later than") | community logs, social posts, metering batches, tallies, proof of reserves | designed for social posts; no dedicated transaction | LS001 |
| **Lazy expiry** against ledger time | invites, grants, credentials, listings, any validity | `validationTsMin/Max` on transactions; no shared rule for reads | LS002 |
| **Ledger timers** | account renewals, recovery takeovers, miner liveness; later bond release | built for the three named | LS003 |
| **Multi-signature** | k-of-n custody, arbiters, shared accounts | built ([product DESIGN § 6](../../docs/product/DESIGN.md#6-user-accounts--holding-and-doing)) | — |
| **Threshold sets with a delay** | recovery, later arbiters | built for recovery ([account-recovery](../account-recovery/DESIGN.md)) | — |
| **Bonds and slashing** | custodial banks, community sequencers, keepers | none (miners: "the cool-down is the penalty") | LS004 |
| **Proof of reserves** | custodial banks | none | LS005 |
| **Hash and time locks** | payment channels, atomic swaps, escrow | none | LS006 |
| **Escrow and dispute** | item exchange where a bank hold isn't enough | none; bank holds come first (NS008) | LS006 |
| **Public randomness for value** | drawing arbiters, lotteries | the epoch seed, not fit for value | LS007 |
| **Smart contracts** | rules the ledger runs | planned ([product DESIGN § 6](../../docs/product/DESIGN.md#6-user-accounts--holding-and-doing)) | LS008 |
| **Zero-knowledge proofs** | private tallies, selective credentials, private balances | [ENCRYPTED_TOKEN.md](../../docs/product/ENCRYPTED_TOKEN.md) (design) | LS008 |
| **Names** (`local@domain`) | Find·public | domains built; locals designed ([NAME_DIRECTORY.md](../../docs/product/NAME_DIRECTORY.md)) | LS009 |
| **Credentials and revocation** | sign-in, tickets, paid access | attestations designed (NAME_DIRECTORY § 6.2) | LS008 |
| **Settlement for banks** | the fast value tier | the pattern is [product DESIGN § 9](../../docs/product/DESIGN.md#9-off-chain-settlement--small-transactions-and-periodic-sync); banks follow finality | LS005 |

Every feature is per network: a network card chooses its ledger
([LS010](DECISIONS.md#ls010--every-feature-is-per-network)).

## 3. Deadlines

A ledger contract is passive: time passing does nothing by itself. The program's NS010 layers deadlines, the simplest
first:

1. **Lazy:** evaluated against ledger time when read ([LS002](DECISIONS.md#ls002--expiry-is-lazy-read-at-a-stated-height)).
   No transaction.
2. **Claimable after T** by the beneficiary.
3. **Bounty keepers:** the contract carries a small fee for anyone who triggers it after the deadline. A keeper is an
   ordinary account (a node's service), not a ledger role
   ([platform-integration PI003](../platform-integration/DECISIONS.md#pi003--one-ledger-role-per-host-keys-from-files)).
4. **Ledger timers,** applied by block producers, a short list ([LS003](DECISIONS.md#ls003--ledger-timers-are-a-short-list-new-ones-paid-when-created)).

## 4. Banks

Banks start custodial (NS008): balances on the bank's books, deposits and withdrawals on the ledger, a deposit leaving
the books only at finality. What the ledger adds for them: proof of reserves anchored per period, each customer able to
check their own inclusion (LS005); a bond slashed when a proof fails (LS004); and later the locks and timeouts that
non-custodial channels need (LS006). The unit question (`pp_credit` against the ledger token) is the program's NS009.
The bank's own interface is pp-specs [programs/bank](https://github.com/people-post/pp-specs/tree/main/programs/bank).

### 4.1 The bond (LS004)

> Superseded by [programs](../../docs/contracts/PROGRAMS.md) (accepted 2026-12-13): the checks below are built as generic programs
> (a series, a bond, a challenge, a distribution) behind two transactions, not as the seven types named at the end.

A bond is money a bank locks on the ledger as its guarantee: the ledger takes it when anyone proves the bank cheated.
Proof of reserves makes cheating visible; the bond makes it cost
([LS004](DECISIONS.md#ls004--bonds-and-slashing-for-services)). Everything below the ledger checks by itself, with no
judge: signatures, Merkle paths, heights and amounts.

**Locking.** `bond_lock` moves tokens from the bank's account into a bond the ledger holds, naming the bank's anchor
account (the one its LS001 anchors come from). Neither the bank nor anyone else can spend a locked bond; `describe` and
every anchor name it, so its size is public.

**The anchor is checked when it is written.** A bank's anchor (LS001, LS005) carries the period, the journal's last
entry and hash, the root of a Merkle tree over the period's entries, and the root and total of the sum tree of balances.
The ledger refuses an anchor whose total exceeds the bank's reserve accounts at that block, or a set multiple of its
bond (the ratio, below), and a second anchor for the same period. So a bank that is short can't anchor at all, and a
missing anchor is itself a proof.

**What counts as proof.** Each is a transaction anyone may send; the ledger checks it and slashes:

| Proof | What it carries | What the ledger checks |
|---|---|---|
| **No anchor** | the bank, the period | the period's deadline has passed (read lazily at the finalized height, LS002) and no anchor for it exists |
| **Two receipts for one entry** | two receipts the bank signed | both signatures, the same journal number, different hashes |
| **A receipt left out** | a receipt the bank signed, for an anchored period | a challenge (below) the bank did not answer in time |
| **A balance left out** | the account's last receipt before an anchor (it carries the balance after the entry) | a challenge the bank did not answer in time |

**Challenges.** Proving that something is *not* in the books needs the bank's answer, so it is a challenge with a
deadline:

1. The challenger posts the receipt and a small deposit (spam costs something).
2. The bank answers with a Merkle path: the entry in the period's entry tree, or the account's leaf, with the receipt's
   balance, in the sum tree. The path is short (logarithmic in the period's entries), so an answer costs little.
3. An answer that verifies ends the challenge; the challenger's deposit goes to the bank (its fee for answering).
4. Past the deadline with no valid answer, anyone may claim the slash (the deadline is read lazily, LS002; a claim is the
   "claimable after T" of § 3, no timer).

**Where slashed money goes.** A share to whoever proved it (a bounty, so people bother to check); the rest to the
bank's customers, in proportion to their balances in the **last good anchor** (the newest one the proof isn't about).
Each customer claims their share with their own inclusion proof in that anchor, which the bank already gave them
(LS005). Nothing is swept: a share stays claimable, read lazily. The bank gets none of it.

**Getting it back.** A bank that stops asks for its bond with `bond_release`. It becomes claimable by the bank only after
a cooling-off period past its last anchor, and only with no challenge open, long enough for anyone holding a receipt to
use it. A claim, not a ledger timer (LS003).

**Size.** A bond deters more than it insures: it covers the customers in full only if it equals what they hold, which no
one will lock. The ratio bounds the rest: an anchor's total may not exceed `ratio × bond` (say 10×; a parameter per
network, LS010). A bank with 1,000 tokens bonded holds at most 10,000 of its customers' money, and the small bank's
per-account caps keep each customer's share small.

**Native transactions, not contracts.** `bond_lock`, `anchor`, `challenge`, `answer`, `slash`, `claim_share` and
`bond_release` are a short list of transaction types with fixed checks, not general smart contracts (LS008): simpler to
audit, and enough for banks. Community sequencers and keepers reuse them later with their own proofs.

## 5. What this project does not change

The consensus, the beacon's authority and the miners' rules stay as their projects decide. In particular, bonds for
services (LS004) don't bring slashing to miners, and LS007 doesn't change the epoch seed: it only says what the seed
may be used for.
