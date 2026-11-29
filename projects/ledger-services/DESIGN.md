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
| **Anchored commitments** (a Merkle root per batch, "no later than") | community logs, social posts, metering batches, tallies, proof of reserves | designed for social posts (pp-browser social-posts S006); no dedicated transaction | LS001 |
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
   ordinary account (a pp-node-plus service), not a ledger role
   ([platform-integration PI003](../platform-integration/DECISIONS.md#pi003--one-ledger-role-per-pp-node-keys-from-files)).
4. **Ledger timers,** applied by block producers, a short list ([LS003](DECISIONS.md#ls003--ledger-timers-are-a-short-list-new-ones-paid-when-created)).

## 4. Banks

Banks start custodial (NS008): balances on the bank's books, deposits and withdrawals on the ledger, a deposit leaving
the books only at finality. What the ledger adds for them: proof of reserves anchored per period, each customer able to
check their own inclusion (LS005); a bond slashed when a proof fails (LS004); and later the locks and timeouts that
non-custodial channels need (LS006). The unit question (`pp_credit` against the ledger token) is the program's NS009.

## 5. What this project does not change

The consensus, the beacon's authority and the miners' rules stay as their projects decide. In particular, bonds for
services (LS004) don't bring slashing to miners, and LS007 doesn't change the epoch seed: it only says what the seed
may be used for.
