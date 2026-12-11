# Programs — design

Rules the ledger runs on accounts, built in today and the slot where contracts go later. Decisions are in
[DECISIONS.md](DECISIONS.md) (PG), status in [CURRENT_STATE.md](CURRENT_STATE.md). This is a proposal for review:
nothing here is built.

## 1. Why

Services ask the ledger for a few things it doesn't do today: commitments it checks, money locked against stated
faults, and pay-outs anyone can claim with a proof ([ledger-services](../ledger-services/DESIGN.md) LS001, LS004,
LS005). Adding each as its own transaction type would give a list of special cases, each named after its first user,
and code that contracts would later replace.

Instead, the ledger gets **one slot for programs**: an account can run a program, and two transactions create such an
account and call it. The first programs are built into the node and are **generic**: none names a service, and each is
in only because at least two kinds of service need it ([PG001](DECISIONS.md#pg001--generic-programs-two-users-each)).
Contracts later plug into the same slot ([§ 10](#10-contracts-later)): the wire, the accounts and the host functions
stay; only who writes a program changes.

## 2. Program accounts

A **program account** is an ordinary account (user range, `[2³⁰, 2⁶³)`, [WIRE_SCHEMA § Account / ledger
model](../../docs/contracts/WIRE_SCHEMA.md#account--ledger-model)) whose record also holds:

| Field | Set | What it is |
|---|---|---|
| `program` | at creation, never changed | the program id the account runs ([§ 3](#3-program-ids-and-methods)) |
| `terms` | at creation, never changed | the program's parameters for this account, in the program's own format |
| `held` | by the program | native balance the account holds for others: renewal never takes it ([§ 7](#7-renewal-and-state)) |
| `storage` | by the program | the account's state, keyed, in the program's own format |
| `onEnd` | at creation, never changed | where the balances go if the account ends: recycle (default), the creator, or a named account |

They live in the account's attachment (`UserAccount.meta`), so the state root covers them through `attachmentHash` as it
covers any attachment today, and a renewal carries them unchanged. A program account has no keys of its own and signs
nothing: only its program moves its balances. The `program` field, not the id, says what an account is: no id range
is set apart.

An account proof (`ACCOUNT_PROOF`'s path, and the attachment its hash names) proves a program account's state like
any other, so a light client can check, say, a series' latest root without running anything.

## 3. Program ids and methods

- **A program id is a `u64` from the account id space**
  ([PG003](DECISIONS.md#pg003--program-ids-share-the-account-id-space)). Built-in programs take reserved system ids,
  `[2¹⁶, 2²⁰)` (system ids 5 … 2²⁰−1 are reserved today and no rule creates them); a built-in program has no account
  record, its code is the node's. A user program later is an account holding code, and its id is that account's id. So
  "program *X*" always means "account *X*'s behaviour".
- **A program id names fixed behaviour.** An account's terms were written against it. A change of behaviour is a new
  id; the old one can be closed to new accounts while the accounts that run it keep running. A consensus bug is fixed
  through a rule epoch, like any rule ([RL006](../release/DECISIONS.md#rl006--a-live-chain-is-read-forever-rules-change-at-a-signed-epoch)).
- **Each program is switched on at an epoch** the genesis quorum signs, per network
  ([LS010](../ledger-services/DECISIONS.md#ls010--every-feature-is-per-network)). Before it, its id is unknown.
- **Methods are a `u16` per program**; arguments are bytes in the program's format. The ledger owns the formats of the
  built-in programs (in [WIRE_SCHEMA](../../docs/contracts/WIRE_SCHEMA.md) when built).

## 4. Two transactions

| Id | Name | Carries |
|---|---|---|
| 24 | `T_PROGRAM_CREATE` | `program`, `terms`, `onEnd`, the new account's id, its funding (native, and `held`), the fee |
| 25 | `T_PROGRAM_CALL` | the account called, `method`, `args`, the ids of the accounts the call creates, the fee, `outcome`, `effects` |

Both are signed by an ordinary account (the **signer**), which pays the fee and any funding. Types 0–23 stay as they
are; nothing moves into programs ([PG002](DECISIONS.md#pg002--two-transactions-not-one-per-feature)).

- **The new ids are the signer's choice**, as `T_NEW_USER`'s is today: the creating transaction names them, in the
  order its calls create accounts, and an id that exists refuses the transaction. No allocator, nothing to guess.
- **`outcome`** is `ok` today: a leader runs a call before including it, and leaves out one that fails. The field is
  there so that contracts later can be included as `failed(code)` with the fee as their only effect, without a format
  change ([PG006](DECISIONS.md#pg006--a-missing-program-refuses-the-transaction)).
- **`effects`** lists what the call did ([§ 6](#6-effects-in-the-record)).

## 5. Running a call

### Host functions

A program reaches the ledger only through the **host functions**
([PG004](DECISIONS.md#pg004--programs-reach-the-ledger-only-through-host-functions)):

| Function | Does |
|---|---|
| `verifyStatement` | checks a signed statement ([§ 8](#8-shared-formats)) against a key |
| `verifyPath` | checks a Merkle or sum-tree path ([§ 8](#8-shared-formats)) against a root |
| `readAccount` | an account's keys, balances, and, for a program account, its program, terms, `held` and storage, at the finalized height or the tip, as the rule names ([LS002](../ledger-services/DECISIONS.md#ls002--expiry-is-lazy-read-at-a-stated-height)) |
| `now` | the block's height, slot time and epoch, for deadlines read lazily |
| `transfer` | moves tokens out of the account whose program runs, to any account |
| `setHeld`, `writeStorage` | the running account's own `held` and storage |
| `create` | a program account, at the next id the transaction named |
| `call` | another program account's method ([chained calls](#chained-calls)) |
| `caller` | who called: the signer, or the program account that called |

Programs read **current state only**, never past blocks: a node started from a checkpoint doesn't have them. Anything a
program checks later must be in some account now ([§ 7](#7-renewal-and-state)).

Execution is deterministic and **all or nothing**: a failure anywhere undoes the whole transaction.

### Chained calls

A program calls another with `call(account, method, args)`
([PG005](DECISIONS.md#pg005--chained-calls-the-caller-is-who-called)):

- **The callee sees its caller, not the signer.** Authority is "who called me" (a distribution accepts being created by
  a bond, say). The signer's authority never passes down the chain: no `tx.origin`.
- **No re-entry:** a call to an account already on the call stack fails. It removes the classic contract bug, and the
  built-in programs never need it.
- **A depth limit** (4 by default, per network).
- **Costs add up** along the chain: each method has a cost in the cost table, the signer pays the sum in advance, and a
  call that would cost more than the fee offered is refused. Metering replaces the table for contracts later.

### Nothing runs by itself

A program runs only when a transaction calls it ([PG014](DECISIONS.md#pg014--nothing-runs-by-itself)). No rule says "at
time *T*, do *X*"; it says "after *T*, anyone may do *X*", and someone always has a reason to:

| What must happen | Who calls it | Why they do |
|---|---|---|
| A series missed its deadline | anyone: `slash` | the prover's share |
| A challenge went unanswered | the challenger, or anyone: `slash` | the share, and the challenger's deposit back |
| A bond's release delay passed | the owner: `release` | its money back |
| A slash's victims are paid | each of them: `claim` | their share |
| A pay-out's window ended | nobody: renewal ends it, the one ledger timer that already runs | — |

- **State that depends on time is computed when it is read.** "Is this series late?" and "is this bond slashable?" are
  functions of the state and the height, answered by a read with no transaction
  ([LS002](../ledger-services/DECISIONS.md#ls002--expiry-is-lazy-read-at-a-stated-height)). Nothing flips at the
  deadline; the answer changes.
- **Waiting costs the party at fault, never the others.** A late series nobody has slashed yet is still provably late,
  and stays slashable; its bond can't be released while a fault is provable. So no one has to act at the moment.
- **If an automatic step is ever needed**, the first answer is a keeper fee: terms that set aside a fee for whoever
  makes a given call after *T*. It is still a call, so it needs nothing new, only someone paid to make it. A call the
  ledger schedules and a leader runs in the first block after *T* would be a new ledger timer, added only when a keeper
  can't serve, and paid when created
  ([LS003](../ledger-services/DECISIONS.md#ls003--ledger-timers-are-a-short-list-new-ones-paid-when-created)).

### A missing program

| Case | What happens |
|---|---|
| `T_PROGRAM_CREATE` or `T_PROGRAM_CALL` names a program that doesn't exist, isn't on yet at this epoch, or is closed to new accounts | refused like any invalid record: the pool drops it, Full admission refuses a block that holds it; no fee |
| A chained call reaches a missing account, an account with no program, or an unknown method | the whole transaction fails, so it isn't included |
| A program goes away under live accounts | built-in programs are never removed; retiring one takes a rule epoch that also says what its accounts become (they end, as their `onEnd` says). For user programs later, a code account can't end while a live account runs it (the rule now, the way it pays later) |

## 6. Effects in the record

A call's effects are computed from state: a slash's bounty is a share of the bond's balance, and the distribution's
root comes from the series' storage. A node warming up from a checkpoint holds only the accounts renewed so far
([BLOCK_PIPELINE § Checkpoints and late join](../../docs/architecture/BLOCK_PIPELINE.md#checkpoints-and-late-join)), so
it couldn't compute what happens to the accounts it does hold. Transfers don't have this problem today because their
amounts are in the record, and `T_END_USER` carries the balances it moves for the same reason.

So **a call record carries its effects** ([PG007](DECISIONS.md#pg007--a-call-record-carries-its-effects)), in a fixed
order: per account touched, its token deltas, its `held`, its storage writes, and each account created (its whole first
record) or ended.

- **Full admission recomputes** the effects and refuses a block whose record differs: nothing is trusted that isn't
  trusted today.
- **Warm-up applies** the listed effects to the accounts it holds, as it applies a transfer's legs
  (`applyTransferToHeldAccounts`).
- The list is also every account the call touches, so a node knows what it needs, and a later engine can run calls
  that touch different accounts in parallel. An indexer or a light client follows state without running programs.

A renewal still carries the whole attachment (checked against its hash), so a joiner gets a program account's full
state from its renewal, and applies later calls' writes on top of it.

## 7. Renewal and state

Program accounts renew like every account, with no exception
([PG008](DECISIONS.md#pg008--program-accounts-pay-rent-on-what-they-dont-hold)): each period, a renewal re-records the
account and pays the size fee (`a + b·x + c·x²`), from the account's own native balance. No program code runs at
renewal.

- **Held money never pays rent.** Renewal takes the fee only from the native balance above `held`. Anyone may top up a
  program account (`fund`, a method every built-in program has), so its rent is paid for as long as someone wants it to
  live, and what it holds for others stays whole.
- **Ending is a term, not code.** An account that can't pay its renewal ends, as today; a program account's balances,
  `held` included, go where its `onEnd` says (recycle by default), and its `T_END_USER` record carries them there. So
  nothing is swept by surprise: how long an account lives is the rent paid for it, visible from the start. A
  distribution's claim window, for one, is the periods its rent was paid for
  ([PG013](DECISIONS.md#pg013--a-distributions-window-is-its-paid-rent)).
- **Windows fit what state keeps.** A program checks only what accounts hold now, so a series keeps its last *K*
  commitments ([§ 9.2](#92-series)), and every deadline that refers to a past commitment (a challenge's, a bond's
  release) lies within *K* periods.
- **Size is paid for.** The quadratic fee and `maxCustomMetaSize` bound every program's storage. A bitmap of 100,000
  claims is 12.5 KB. A contract later with large state splits it across accounts; if `c·x²` turns out too steep for
  storage, it is a parameter per network.

No new ledger timer: renewal is the one that already runs
([LS003](../ledger-services/DECISIONS.md#ls003--ledger-timers-are-a-short-list-new-ones-paid-when-created)); every
other deadline is read lazily.

## 8. Shared formats

Two formats the ledger owns, because programs check them
([PG009](DECISIONS.md#pg009--the-ledger-owns-two-formats-statements-and-leaves)). A service uses them for what it signs
and commits off the ledger, and gets the ledger's checks for free.

- **Signed statement:** `domain` (bytes, the service's choice), `sequence` (u64), `contentHash` (32 bytes), signed by
  one key with the ledger's signature schemes. "Two statements with the same key, domain and sequence and different
  contents" is equivocation, whatever the content means.
- **Leaf and trees:** a leaf is `key` (bytes), `contentHash` (32 bytes) and an optional `amount` (u64). A **plain
  tree** is a binary Merkle tree over leaves sorted by key; a **sum tree** also carries each subtree's total amount, so
  a path proves a leaf's amount and the root carries the total. Hashing is SHA-256 with domain tags, as the ledger's
  other trees ([WIRE_SCHEMA](../../docs/contracts/WIRE_SCHEMA.md)).

Exact bytes, tags and the sort order are fixed in the implementation's WIRE_SCHEMA section, reviewed with the code.

## 9. The first programs

Four programs, and the statement format above. Each lists the services that need it: the reason it is generic.

### 9.1 What they serve

| Need | Program | Used by |
|---|---|---|
| A commitment the ledger checks, one per period, on time | series | anything anchoring a batch ([LS001](../ledger-services/DECISIONS.md#ls001--services-anchor-on-the-ledger-the-ledger-does-not-host-them)): sequencers, logs, metering, custodians' books |
| Liabilities declared and covered | series (cover terms) | anyone holding others' money: custodians, prepaid service credit |
| Money at stake against stated faults | bond | custodians, sequencers, keepers, oracles, relays |
| "You left this out" | challenge | anyone committing to what it signed: receipts, batches, service records |
| A pay-out anyone claims by proof | distribution | a slash's victims, refunds, insurance, pro-rata grants |

### 9.2 Series

A sequence of commitments by one account, one per period.

- **Terms:** the owner (the account that commits), the period (in seconds, ⌈s / slotDuration⌉ slots), the deadline after
  a period's end, *K* (how many commitments it keeps, up to a network maximum), and optionally **cover**: the accounts
  whose native balance covers the declared total, and a ratio to a bond.
- **`commit`** (from the owner): `root`, `total`, for the series' next period, in order. Refused before that period
  has ended or after its deadline; with cover, refused when `total` exceeds the cover accounts' balance in the block
  that includes it, or `ratio ×` the bond's `held`. So a party that is short can't commit, and once a deadline passes
  the series can never commit again: a missed commitment is a fault anyone can prove
  ([PG012](DECISIONS.md#pg012--a-series-commits-in-order-and-checks-cover-when-written)).
- **Storage:** the next period, and a ring of the last *K* `(period, root, total, height)`.

### 9.3 Bond

Money locked against faults, in `held`.

- **Terms:** the owner, the series and the keys it answers for, the faults that slash it (any of the three below), the
  prover's share, where the rest goes (a distribution over the last good commitment, or a named account), and the
  release delay, and how many periods of rent a distribution it creates gets.
- **Faults**, each checked by the ledger alone, with no judge
  ([PG011](DECISIONS.md#pg011--faults-are-checked-by-the-ledger-alone)):

| Fault | Proof | The ledger checks |
|---|---|---|
| Equivocation | two signed statements | one of the bond's keys, the same domain and sequence, different contents |
| Missed commitment | the series | its next period's deadline has passed (read lazily, at the finalized height) |
| Unanswered challenge | a challenge account | its deadline has passed with no valid answer |

- **`slash`** (anyone): with a proof. It pays the prover's share to the caller's account, and the rest to the named
  account or into a new distribution: the rent for its window first, the remainder as its `held` pot. The
  distribution's root is the **last good commitment**: for an unanswered challenge, the newest one before the
  challenged period; otherwise the newest one. A bond is slashed once.
- **`release`** (the owner): claimable after the release delay past the series' last commitment, with no challenge
  open against it (the challenges it knows are in its storage) and no fault provable (its series not past a deadline).
  A claim, not a timer.

### 9.4 Challenge

"Show me this is in your commitment", for what can't be proven directly.

- **Created by** a challenger through the bond (`challenge`), with a deposit (at least a network minimum, kept as it was
  opened) that also pays its rent until the deadline.
- **Holds** a signed statement by one of the bond's keys, the period it claims to belong to (still in the series'
  ring), and the deadline.
- **`answer`** (anyone, the bond's owner in practice): a path from the statement's leaf to the period's root, a sum-tree
  path when the statement carries an amount. A valid answer ends the challenge and pays the deposit to the answerer.
  Unanswered past the deadline, it is the proof for `slash`, and the deposit goes back to the challenger.

### 9.5 Distribution

A pot paid out pro rata against a sum-tree root.

- **Terms:** the root and its total; created with the pot in `held` and its rent above it.
- **`claim`** (anyone): a leaf and its path. Pays `pot × amount / total` to the account the leaf's key names, once per
  leaf (a bitmap in storage).
- **Lives** as long as its rent is paid; what is unclaimed when it ends goes where its `onEnd` says.

## 10. Contracts later

What is fixed now, on the wire, and what waits for contracts
([LS008](../ledger-services/DECISIONS.md#ls008--smart-contracts-zero-knowledge-proofs-and-credentials-planned-scope-open)):

| Fixed now | Open until contracts |
|---|---|
| `T_PROGRAM_CREATE` and `T_PROGRAM_CALL`, with `outcome` and `effects` | the engine (WebAssembly or another) |
| the program account (`program`, `terms`, `held`, `storage`, `onEnd`) | metering |
| program ids in the account id space; methods | deploying code, and how code accounts pay their rent |
| who moves what: a signer its own, a program its account's | user program ids in practice |
| chained calls: caller identity, no re-entry, all or nothing | |
| the statement and leaf formats; the host functions (the list grows as programs need) | |

The built-in programs can stay built in (cheaper, audited) or be rewritten as contracts; either way nothing on the wire
changes. The interface is no wider than the first programs need
([PG010](DECISIONS.md#pg010--no-wider-than-the-first-programs-need)): no engine, no general framework, nothing for a
contract nobody has asked for.

## 11. What it doesn't change

Types 0–23 and what they do; miners, whose penalty stays the cool-down; the consensus and the beacon's authority;
renewal, except that a program account's ending follows its `onEnd`. A network that switches on no program runs exactly
as today.

## 12. Network parameters

Per network ([LS010](../ledger-services/DECISIONS.md#ls010--every-feature-is-per-network)), changed by `T_CONFIG` at an
epoch boundary like any config:

| Parameter | Proposed default |
|---|---|
| The programs switched on | none |
| Call depth | 4 |
| *K*, a series' commitments kept (maximum) | 30 |
| A challenge's minimum deposit | 100 × `minFeeCoefficients[0]` |
| A challenge's answer window | one series period |
| The cost table | one entry per method, set with the implementation |

## 13. Open for review

1. Whether a program account should be able to hold tokens other than native in `held` (a bond in a custom token).
   Proposed: native only at first.
2. The built-in id range: `[2¹⁶, 2²⁰)`, or another part of the reserved system ids.
3. Whether the size fee's `c·x²` term needs a separate value for program storage.
4. The effects' encoding: full storage values per write, or a diff for bitmaps.
