# Programs

Rules the ledger runs on accounts: five generic programs built in (series, bond, challenge, distribution, vault),
behind two transactions, and the slot where contracts go later. Exact bytes are in
[WIRE_SCHEMA § Programs](WIRE_SCHEMA.md#programs-records-24-and-25); operator commands in
[OPERATION_FILE § Programs](OPERATION_FILE.md#programs). Why each rule is as it is: the decisions PG001–PG047 in
[projects/programs](../../projects/programs/DECISIONS.md). Built; **no network has a program on** until one switches
it on by `T_CONFIG` ([§ 3](#3-program-ids-and-methods), [§ 12](#12-network-parameters)).

## 1. Why

Services ask the ledger for a few things it doesn't do today: commitments it checks, money locked against stated
faults, and pay-outs anyone can claim with a proof ([ledger-services](../../projects/ledger-services/DESIGN.md) LS001, LS004,
LS005). Adding each as its own transaction type would give a list of special cases, each named after its first user,
and code that contracts would later replace.

Instead, the ledger gets **one slot for programs**: an account can run a program, and two transactions create such an
account and call it. The first programs are built into the node and are **generic**: none names a service, and each is
in only because at least two kinds of service need it ([PG001](../../projects/programs/DECISIONS.md#pg001--generic-programs-two-users-each)).
Contracts later plug into the same slot ([§ 10](#10-contracts-later)): the wire, the accounts and the host functions
stay; only who writes a program changes.

## 2. Program accounts

A **program account** is an ordinary account (user range, `[2³⁰, 2⁶³)`, [WIRE_SCHEMA § Account / ledger
model](WIRE_SCHEMA.md#account--ledger-model)) whose record also holds:

| Field | Set | What it is |
|---|---|---|
| `program` | at creation, never changed | the program id the account runs ([§ 3](#3-program-ids-and-methods)) |
| `terms` | at creation, never changed | the program's parameters for this account, in the program's own format |
| `held` | at creation (at most its funding), then by the program | native balance the account holds for others: renewal never takes it ([§ 7](#7-renewal-and-state)). Native only; other tokens later, at a rule epoch |
| `storage` | by the program | the account's state, keyed, in the program's own format; written in ranges ([§ 6](#6-effects-in-the-record)) |
| `pledges` | by the accounts that pledge | the accounts pledged to this one, ascending (below) |
| `capacity` | at creation, never changed | the most bytes `storage` and `pledges` may hold (16 beside each entry's key and value, 8 a pledge); the account's rent is charged as if they were full ([§ 7](#7-renewal-and-state)) |
| `onEnd` | at creation, never changed | where the balances go if the account ends: an account id, the recycle account by default. Any other user account may be named (the creator names itself); never an issuer, whose own token would leave circulation |

They live in the account's attachment (`UserAccount.meta`), so the state root covers them through `attachmentHash` as it
covers any attachment today, and a renewal carries them unchanged. The attachment leads with a tag of its own
(`0x70670001`), never an ordinary attachment's version, so the bytes say which they are; an ordinary account can't
turn into a program account by updating its attachment. A program account has no keys of its own and signs
nothing: only its program moves its balances. The `program` field, not the id, says what an account is: no id range
is set apart.

Creation writes no storage: the program is only asked whether the account may be made (its terms, capacity, funding
and who makes it), so the account's first record follows from the request alone.

An account proof (`ACCOUNT_PROOF`'s path, and the attachment its hash names) proves a program account's state like
any other, so a light client can check, say, a series' latest root without running anything.

**Pledges** ([PG021](../../projects/programs/DECISIONS.md#pg021--cover-is-pledged-by-the-accounts-that-give-it)). An ordinary account may
pledge itself to one program account at a time: `pledgedTo`, a field in its record that the ledger changes in place,
as it does the miner state. It is set only by the account's own call of the program account's pledge method (a series
with cover has `pledge` and `unpledge`, [§ 9.2](#92-series)), signed by its keys, its consent; only while it has no
pledge that counts; and cleared by its own call of the unpledge method. No account update or creation sets or lifts
it. **A pledge is recorded on both sides and counts only while both agree**: the account names the program account
(`pledgedTo`), and the program account lists it (`pledges`). So when either account ends nothing is swept, and an id
taken anew after its account ended inherits nothing: the new account lists nobody, and the accounts that named the old
one are free to pledge elsewhere. Entries left behind in a list take no place: they are dropped when the next pledge
is set. A pledge moves no money: the account spends freely, and what reads it (a series' cover, [§ 9.2](#92-series))
reads its native balance when it checks. One field, so one account's money never backs two promises. A program account
takes at most `maxPledges` pledges.

## 3. Program ids and methods

- **A program id is a `u64` from the account id space**
  ([PG003](../../projects/programs/DECISIONS.md#pg003--program-ids-share-the-account-id-space)). Built-in programs take reserved system ids,
  `[2¹⁶, 2²⁰)`; a built-in program has no account record, its code is the node's. System ids 5 … 2²⁰−1 are reserved
  today and no rule creates them, so a program id there never meets an account or a token (a token's id is its
  issuer's, from `[2²⁰, 2³⁰)`), and the rules that refuse a new account or a transfer there already guard it.
  `[5, 2¹⁶)` stays for system accounts. A user program later is an account holding code, and its id is that
  account's id. So "program *X*" always means "account *X*'s behaviour".
- **A program id names fixed behaviour.** An account's terms were written against it. A change of behaviour is a new
  id; the old one can be closed to new accounts while the accounts that run it keep running. A consensus bug is fixed
  through a rule epoch, like any rule ([RL006](../../projects/release/DECISIONS.md#rl006--a-live-chain-is-read-forever-rules-change-at-a-signed-epoch)).
- **Each program is switched on at an epoch** the genesis quorum signs, per network: a `T_CONFIG` adds its id to
  `programs.enabled`, in force from the next epoch; once on it stays on, and once closed it stays closed
  ([LS010](../../projects/ledger-services/DECISIONS.md#ls010--every-feature-is-per-network)). Before it, its id is unknown, and
  until a network switches its first program on, types 24 and 25 are refused there like any unknown record. So the
  new rules are a rule epoch ([RL006](../../projects/release/DECISIONS.md#rl006--a-live-chain-is-read-forever-rules-change-at-a-signed-epoch)):
  a library release carries them, the hosts that run the network's nodes take it and release, and only then does the
  network switch a program on ([PHASES](../../projects/programs/PHASES.md)); a node on an older library never sees a block it can't read.
- **Methods are a `u16` per program**; arguments are bytes in the program's format. The ledger owns the formats of the
  built-in programs ([WIRE_SCHEMA § Programs](WIRE_SCHEMA.md#programs-records-24-and-25)).

## 4. Two transactions

| Id | Name | Carries |
|---|---|---|
| 24 | `T_PROGRAM_CREATE` | `program`, `terms`, `onEnd`, `capacity`, the new account's id, its funding (native, and `held`), the fee |
| 25 | `T_PROGRAM_CALL` | the account called, `method`, `args`, `amount` (native tokens the signer pays into the account with the call), the ids of the accounts the call creates, the fee, `outcome`, `effects` |

Both are signed by an ordinary account (the **signer**), which pays the fee and any funding. The genesis account
signs neither: its balance is the supply it has yet to issue, so what it paid a program would be minted. Types 0–23
stay as they are; nothing moves into programs ([PG002](../../projects/programs/DECISIONS.md#pg002--two-transactions-not-one-per-feature)).

- **The signer signs a call without `outcome` and `effects`; the leader that includes it fills them**
  ([PG022](../../projects/programs/DECISIONS.md#pg022--the-leader-fills-a-calls-outcome-and-effects)). What a call does depends on the state
  it runs on, which the signer can't know; the leader runs it on its draft of the block and records what it did. The
  signature covers everything the signer chose, so a leader can change none of it.
- **The fee is paid in advance** and is the signer's own, taken before the call runs. A creation pays at least the
  account's first rent and the network's new-account fee. A call pays at least the size fee on its `args` and
  `effects`, the cost of every method it runs ([chained calls](#chained-calls)), and, for each account it creates,
  that account's first rent and the new-account fee.

- **The new ids are the signer's choice**, as `T_NEW_USER`'s is today: the creating transaction names them, in the
  order its calls create accounts, and an id that exists refuses the transaction, as does a call that creates fewer
  or more accounts than it names. No allocator, nothing to guess.
- **`outcome`** is `ok` today: a leader runs a call before including it, and leaves out one that fails. The field is
  there so that contracts later can be included as `failed(code)` with the fee as their only effect, without a format
  change ([PG006](../../projects/programs/DECISIONS.md#pg006--a-missing-program-refuses-the-transaction)).
- **`effects`** lists what the call did ([§ 6](#6-effects-in-the-record)).

## 5. Running a call

### Host functions

A program reaches the ledger only through the **host functions**
([PG004](../../projects/programs/DECISIONS.md#pg004--programs-reach-the-ledger-only-through-host-functions)):

| Function | Does |
|---|---|
| `self`, `state` | the account whose program runs, and its program, terms, `held`, pledges and storage as the call has left them |
| `readAccount` | an account's keys, balances and `pledgedTo`, and, for a program account, its program, terms, `held`, pledges (as listed; `pledges` gives the ones that count) and storage, as the transaction has left them so far |
| `pledges` | the accounts pledged to the running account (each naming it back), and their native balances |
| `now` | the block's height, slot, slot time and epoch, for deadlines read lazily ([LS002](../../projects/ledger-services/DECISIONS.md#ls002--expiry-is-lazy-read-at-a-stated-height)) |
| `finalizedSlot` | the slot of the highest block whose `finalAt` is at or before the start of the call's slot, from the headers: what a fault past a deadline is read at ([§ 9.3](#93-bond)) |
| `signerKey` | one of the signer's keys, only when it signed the transaction: a claim from an account ([§ 9.5](#95-distribution)) |
| `rentOf` | what one renewal period's rent would be for an account of a given program, terms, `onEnd`, capacity and `held`: what a challenge's deposit and a distribution's window must cover |
| `network` | the network's slot duration, renewal period, finality bound (`finalitySeconds`), `maxPledges`, id, and each program's parameters ([§ 12](#12-network-parameters)) |
| `transfer` | moves tokens out of the account whose program runs, to any account that exists; never below its `held`, and never more than it has |
| `setHeld`, `writeStorage` | the running account's own `held` (at most its native balance), and a range of its storage (`key`, `offset`, `bytes`) |
| `create` | a program account, at the next id the transaction named, funded from the running account |
| `call` | another program account's method, paying `value` native tokens into it first ([chained calls](#chained-calls)) |
| `caller`, `callerIsSigner`, `value` | who called (the signer, or the program account that called), whether the signer called directly, and what it paid in with the call |
| `setPledge` | the signer's own pledge: to the running account, or cleared; only when the signer called directly |

Programs check statements and paths with the ledger's own code for the shared formats ([§ 8](#8-shared-formats)),
not through the host. Programs read **current state only**, never past blocks: a node started from a checkpoint doesn't have them. Anything a
program checks later must be in some account now ([§ 7](#7-renewal-and-state)). The one reading of history is the
finalized slot, from the last day or so of headers, which every node running calls holds; a node warming up applies
recorded effects and doesn't read it.

Execution is deterministic and **all or nothing**: a failure anywhere undoes the whole transaction. A host function
that changes something and fails ends the transaction whatever the program does with the error, so a program can't go
on from a change that was part done. Reading may fail without that: a program may ask for an account that isn't there.

### Chained calls

A program calls another with `call(account, method, args, value)`
([PG005](../../projects/programs/DECISIONS.md#pg005--chained-calls-the-caller-is-who-called)):

- **The callee sees its caller, not the signer.** Authority is "who called me" (a distribution accepts being created by
  a bond, say). The signer's authority never passes down the chain: no `tx.origin`.
- **No re-entry:** a call to an account already on the call stack fails. It removes the classic contract bug, and the
  built-in programs never need it.
- **A depth limit**, `maxCallDepth` (4 by default, per network), counting the transaction's own call as the first.
- **Costs add up** along the chain: each method has a cost in the cost table (a method not listed costs nothing
  beside the size fee), the signer pays the sum in advance, and a call that would cost more than the fee offered is
  refused. Metering replaces the table for contracts later.
- **What a callee is paid comes from its caller's own balance**: the signer's for the first call, the calling
  account's (above its `held`) after that.

### Nothing runs by itself

A program runs only when a transaction calls it ([PG014](../../projects/programs/DECISIONS.md#pg014--nothing-runs-by-itself)). No rule says "at
time *T*, do *X*"; it says "after *T*, anyone may do *X*", and someone always has a reason to:

| What must happen | Who calls it | Why they do |
|---|---|---|
| A series missed a commitment, its grace included | anyone: `slash` | the prover's share |
| A challenge went unanswered | the challenger, or anyone: `slash` | the share and the deposit, which go to the challenger whoever calls |
| A bond's release delay passed | the owner: `release` | its money back |
| A slashed bond's check window passed | anyone, a victim in practice: `settle` | it makes the distributions they claim from |
| A slash's victims are paid | each of them: `claim` | their share |
| A pay-out's window ended | nobody: renewal ends it, the one ledger timer that already runs | — |

- **State that depends on time is computed when it is read.** "Is this series late?" and "is this bond slashable?" are
  functions of the state and the height, answered by a read with no transaction
  ([LS002](../../projects/ledger-services/DECISIONS.md#ls002--expiry-is-lazy-read-at-a-stated-height)). Nothing flips at the
  deadline; the answer changes.
- **Waiting costs the party at fault, never the others.** A series that missed a commitment and that nobody has
  slashed yet is still provably at fault, and stays slashable; its bond is released only after a final commitment
  ([§ 9.3](#93-bond)). So no one has to act at the moment.
- **If an automatic step is ever needed**, the first answer is a keeper fee: terms that set aside a fee for whoever
  makes a given call after *T*. It is still a call, so it needs nothing new, only someone paid to make it. A call the
  ledger schedules and a leader runs in the first block after *T* would be a new ledger timer, added only when a keeper
  can't serve, and paid when created
  ([LS003](../../projects/ledger-services/DECISIONS.md#ls003--ledger-timers-are-a-short-list-new-ones-paid-when-created)).

### A missing program

| Case | What happens |
|---|---|
| `T_PROGRAM_CREATE`, or a call's `create`, names a program that doesn't exist, isn't on yet at this epoch, or is closed to new accounts; `T_PROGRAM_CALL` while no program is on | refused like any invalid record: the pool drops it, Full admission refuses a block that holds it; no fee. Calls to the accounts of a closed program still run |
| A chained call reaches a missing account, an account with no program, or an unknown method | the whole transaction fails, so it isn't included |
| A program goes away under live accounts | built-in programs are never removed; retiring one takes a rule epoch that also says what its accounts become (they end, as their `onEnd` says). For user programs later, a code account can't end while a live account runs it (the rule now, the way it pays later) |

## 6. Effects in the record

A call's effects are computed from state: a slash's bounty is a share of the bond's balance, and the distribution's
root comes from the series' storage. A node warming up from a checkpoint holds only the accounts renewed so far
([BLOCK_PIPELINE § Checkpoints and late join](../architecture/BLOCK_PIPELINE.md#checkpoints-and-late-join)), so
it couldn't compute what happens to the accounts it does hold. Transfers don't have this problem today because their
amounts are in the record, and `T_END_USER` carries the balances it moves for the same reason.

So **a call record carries its effects** ([PG007](../../projects/programs/DECISIONS.md#pg007--a-call-record-carries-its-effects)), in a fixed
order: per account touched, by ascending id, and only the parts the call changed: the account's whole first record
if the call created it, its token deltas, its `held`, its storage writes in the order they were made, its `pledgedTo`
(an ordinary account) or its `pledges` (a program account). The fee is the transaction's own and not among them. A
call ends no account: only renewal does ([§ 7](#7-renewal-and-state)).

**A storage write is a range:** `key`, `offset`, `bytes`
([PG015](../../projects/programs/DECISIONS.md#pg015--storage-is-written-in-ranges-a-call-doesnt-move-the-full-record)). A whole value is
offset 0 and its full length; a write past a value's end, or to a key not there yet, fills the gap with zeros. So a
record grows with what a call changed, not with the account: setting one bit of a 128 KiB bitmap is a 1-byte write.
A write that would take `storage` past the account's `capacity` fails the call, so a 1-byte write at a far offset
can't allocate anything the rent didn't already pay for.

**A call doesn't move the account's full record.** The account's `blockId` (where renewal reads its attachment) stays
where it was, as it does today when the miner rules change an account in place; the account's state is that full
record plus the writes since. So a busy account still renews once a period. This holds with checkpoints as they are,
with no change to them
([BLOCK_PIPELINE § Checkpoints and late join](../architecture/BLOCK_PIPELINE.md#checkpoints-and-late-join)):
a checkpoint forms only once every account whose full record is older than it has renewed, and a joiner replays from
the previous checkpoint. So every live account's full record, and every write since, lies in the blocks a joiner
replays: it takes the account whole at that record and applies the writes after it, as it already does for the miner
rules' changes.

- **The leader computes them** on its draft of the block, and again if the call waits for a later block: the record
  carries the run of the block it is in ([PG022](../../projects/programs/DECISIONS.md#pg022--the-leader-fills-a-calls-outcome-and-effects)).
- **Full admission recomputes** the effects and refuses a block whose record differs by a byte: nothing is trusted
  that isn't trusted today.
- **Warm-up applies** the listed effects to the accounts it holds, as it applies a transfer's legs
  (`applyTransferToHeldAccounts`).
- The list is every account the call changed (not those it only read), so an indexer or a light client follows
  state without running programs.

A renewal still carries the whole attachment (checked against its hash), so a joiner gets a program account's full
state from its renewal, and applies later calls' writes on top of it.

## 7. Renewal and state

Program accounts renew like every account, with no exception
([PG008](../../projects/programs/DECISIONS.md#pg008--program-accounts-pay-rent-on-what-they-dont-hold)): each period, a renewal re-records the
account and pays the size fee (`a + b·x + c·x²`), from the account's own native balance. No program code runs at
renewal.

- **Held money never pays rent.** Renewal takes the fee only from the native balance above `held`. Anyone may top up a
  program account with a plain transfer, so its rent is paid for as long as someone wants it to
  live, and what it holds for others stays whole.
- **Ending is a term, not code.** An account that can't pay its renewal ends, as today; a program account's balances,
  `held` included, go where its `onEnd` says (recycle by default), and its `T_END_USER` record carries them and names
  where they go. If the account `onEnd` names is no longer there when this one ends, they are recycled. The slot
  leader writes the record and chooses none of it: Full admission refuses any other destination. So
  nothing is swept by surprise: how long an account lives is the rent paid for it, visible from the start. A
  distribution's claim window, for one, is the periods its rent was paid for
  ([PG013](../../projects/programs/DECISIONS.md#pg013--a-distributions-window-is-its-paid-rent)).
- **Windows fit what state keeps.** A program checks only what accounts hold now, so a series keeps its last *K*
  commitments ([§ 9.2](#92-series)): a challenge is opened against one of those, and copies what it is judged by,
  so its answer window may outlast them ([§ 9.4](#94-challenge)).
- **Size is paid for, with the same fee as any attachment.** Program storage pays `a + b·x + c·x²` like every
  account, with no separate coefficient, on the attachment as if its storage were at `capacity`: rent is known when
  the account is made and doesn't change as storage fills. `capacity` is set at creation (the program's terms fix it:
  a series' ring, a shard's bitmap) and the whole attachment stays within `maxCustomMetaSize`. Large state is split
  across accounts: a distribution over many leaves is split into shards of `shardLeaves` leaves (2²⁰ by default, a 128 KiB
  bitmap; at most 2²³)
  ([§ 9.5](#95-distribution)). A contract later does the same.

No new ledger timer: renewal is the one that already runs
([LS003](../../projects/ledger-services/DECISIONS.md#ls003--ledger-timers-are-a-short-list-new-ones-paid-when-created)); every
other deadline is read lazily.

## 8. Shared formats

Two formats the ledger owns, because programs check them
([PG009](../../projects/programs/DECISIONS.md#pg009--the-ledger-owns-two-formats-statements-and-leaves)). A service uses them for what it signs
and commits off the ledger, and gets the ledger's checks for free.

- **Signed statement:** a `domain` (text, the service's choice), a `sequence` (u64) and a `contentHash` (32 bytes),
  signed by one key in pp's shared signed shape, as pp-specs' signed formats are:
  `"pp-ledger:statement" ‖ 00 ‖ u8 1 ‖ LenUtf8 domain ‖ u64 sequence ‖ Bytes32 contentHash ‖ ext area`, the ext area
  as pp-cpp-common's, the signature typed by the algorithm registry (`u8 alg ‖ bytes`, 1 = ML-DSA-65). "Two statements
  with the same key, domain and sequence and different `contentHash`" is equivocation, whatever the content means. A
  statement signed by several keys, or by a threshold of them, would be a new statement version.
- **Leaf and tree:** a leaf is `key` (bytes), `contentHash` (32 bytes) and an `amount` (u64; 0 for a leaf that
  carries none). The tree is a binary Merkle tree over leaves sorted by key that also carries each subtree's total
  amount, so a path proves a leaf's amount and the root carries the total; a tree whose leaves carry no amount is the
  plain tree, with every sum 0 ([PG027](../../projects/programs/DECISIONS.md#pg027--one-tree-format-the-sum-tree)). Hashing is SHA-256 with
  domain tags, as the ledger's other trees ([WIRE_SCHEMA](WIRE_SCHEMA.md)).
- **Leaf kinds** ([PG019](../../projects/programs/DECISIONS.md#pg019--the-ledger-defines-the-leaf-kinds-and-keeps-them-apart)). The ledger
  fixes the keys of the leaves it checks, and a 1-byte prefix keeps each kind in a run of its own (leaves sort by key):

  | Prefix | Kind | Key | `contentHash` | `amount` |
  |---|---|---|---|---|
  | `0x01` | a statement | `0x01 ‖ H("pp-ledger/statement-leaf/v1" ‖ LenUtf8 domain ‖ u64 sequence)` | the statement's | none |
  | `0x02` | a claimable leaf | `0x02 ‖ H("pp-ledger/claim-leaf/v1" ‖ salt ‖ accountId)` ([§ 9.5](#95-distribution)) | `H("pp-ledger/owned-leaf/v1" ‖ u64 debited ‖ Bytes32 lastAuth ‖ u64 creditedBefore ‖ Bytes32 creditsRoot ‖ Bytes32 content)`, `content` the service's | the amount owed |
  | `0x03` | a hold | `0x03 ‖ H("pp-ledger/hold-leaf/v1" ‖ salt ‖ payerId ‖ payeeId ‖ u64 expirySlot)` ([PG034](../../projects/programs/DECISIONS.md#pg034--a-hold-leaf-has-two-owners)) | as a claimable leaf's | the amount held |
  | `0x80`–`0xFF` | a service's own leaf | the prefix, then the service's own bytes | the service's | the amount owed, or none |

  Claimable leaves and holds are **owned** ([PG033](../../projects/programs/DECISIONS.md#pg033--no-leaf-is-lowered-without-its-owner)): their
  `contentHash` commits to `debited`, the leaf's lowering so far, and `lastAuth`, the id of the last owner's
  authorization applied to it (zeros before the first), so a path shows both. `amount + debited` is all the leaf was
  ever credited, and never goes down. Each owned leaf also lists the credits of its period
  ([PG039](../../projects/programs/DECISIONS.md#pg039--each-owned-leaf-lists-the-credits-of-its-period)): `creditsRoot` is the root of a sum tree, in the one tree format, of
  every credit the leaf took in the period, keyed by its **credit id** (a 1-byte kind, then 32 bytes) with its amount;
  `creditedBefore` is `amount + debited` before them. The list's total is never stated, only derived: the tree's node
  hashes commit to their sums, so any path in it gives the total, and so does its root **opened** one level (its two
  children's hashes and sums; a one-entry list its entry; the empty list the empty root, 0). So `amount + debited` is
  `creditedBefore` plus the list's total (the **sum rule**), and `creditedBefore` is at least the leaf's `amount + debited`
  in any earlier period (the **floor**); a leaf breaking either fails a `holds` answer ([§ 9.4](#94-challenge)) and
  is a fault by itself ([§ 9.3](#93-bond)). Credit ids: `0x01 ‖` the authorization's id for a payer's authorization whose purpose
  names this leaf (below), `0x02 ‖ H("pp-ledger/deposit-id/v1" ‖ u64 vault ‖ u64 number)` for a vault's deposit
  ([§ 9.6](#96-vault)), and `0x80`–`0xFF` the service's own (its own credits, which only it names). A leaf with
  no credits in a period has the empty list. An owned leaf's salt changes
  each period by a chain of **states**: the state in the series' period *p* + 1 is
  `H("pp-ledger/salt-state/v1" ‖ state_p)` and the leaf's salt in period *p* is `H("pp-ledger/salt/v1" ‖ state_p)`,
  so its key in any later period follows from one state and the owner's ids, and leaves of earlier periods stay
  unlinked ([PG036](../../projects/programs/DECISIONS.md#pg036--a-balance-is-held-to-in-every-later-period)). A salt opens one period's leaf
  only: claims, `withdraw` and answers reveal salts, and only an owner's carry challenge, and an equivocation proof
  across periods, reveal a state ([PG041](../../projects/programs/DECISIONS.md#pg041--a-leafs-salt-comes-from-a-chain-state-only-its-owner-reveals)).
  `0x04`–`0x7F` are the ledger's, kept for later kinds. A service's own leaves are for what the ledger needn't name: it
  checks only their order and their sum; a statement can name one and a `holds` challenge reach it (below), but no one
  can claim it: its share of a pot stays there until the pot ends.
  Statement leaves add nothing to a sum, so one tree holds a period's statements and its balances: the total is still
  the balances', and a subtree holding only statements sums to 0, so a distribution gives it no shard.
- **A statement can name a leaf** ([PG020](../../projects/programs/DECISIONS.md#pg020--a-statement-can-name-a-leaf-and-be-held-to-it)):
  its `contentHash` is `H("pp-ledger/leaf-statement/v1" ‖ LenBytes key ‖ u64 amount ‖ u64 debited ‖ Bytes32 lastAuth ‖ Bytes32 other)`,
  `lastAuth` the id of the owner's authorization the statement applies (zeros for none, and for a service's own
  leaf), `other` the service's (the hash of what the statement is about). A debit statement thus names the one
  authorization it applied ([PG040](../../projects/programs/DECISIONS.md#pg040--a-debit-statement-names-the-authorization-it-applied)). It says "after this, leaf `key` holds `amount`, and
  has been lowered by `debited` in all", and a challenge can hold the signer to it ([§ 9.4](#94-challenge)). `debited`
  only grows: two statements by the bond's keys naming one leaf, the later in sequence with the lower `debited`, are
  a fault like equivocation, also across periods, the proof then carrying the earlier one's state and the owner's ids
  so the chain links the two keys ([§ 9.3](#93-bond),
  [PG033](../../projects/programs/DECISIONS.md#pg033--no-leaf-is-lowered-without-its-owner)).
- **An owner's authorization** ([PG033](../../projects/programs/DECISIONS.md#pg033--no-leaf-is-lowered-without-its-owner)): what the owner
  of a leaf signs to lower it, by its key, in pp's signed shape:
  `"pp-ledger:leaf-debit" ‖ 00 ‖ u8 1 ‖ u64 series ‖ LenUtf8 domain ‖ LenBytes key ‖ u64 prevDebited ‖ u64 decrease ‖ Bytes32 purpose ‖ ext area`.
  It says "my leaf in this series, lowered by `prevDebited` so far, is lowered by `decrease` more, for `purpose`" (the
  service's, a payout's, [§ 9.6](#96-vault), or a **credit**'s). A credit purpose moves money to another owned leaf
  of the series: `H("pp-ledger/credit/v1" ‖ u8 kind ‖ ids ‖ u64 credited ‖ Bytes32 nonce)`, the kind `0x02` with the
  payee's Account ID (any claimable leaf of that key), or `0x03` with a hold's payer and payee Account IDs and
  `expirySlot` (a hold of those), `credited` the amount the payee's leaf gains (the rest of `decrease` is the
  holder's fee; credited to an owned leaf of the holder's, it is listed there by the same id, so one authorization
  can appear in two lists, each its own) and a nonce the payer picks, so the purpose hides who is paid until a dispute
  ([PG039](../../projects/programs/DECISIONS.md#pg039--each-owned-leaf-lists-the-credits-of-its-period)). A capture or release of a hold, and a move to a fresh salt
  ([PG036](../../projects/programs/DECISIONS.md#pg036--a-balance-is-held-to-in-every-later-period)), are credits too. An authorization's
  **id** is `H("pp-ledger/leaf-debit-id/v1" ‖` its signed bytes`)`: the signature is not in it, so the same fields
  signed again have the same id. The series account, its domain and the leaf key are all signed, so
  an authorization counts for one leaf of one series only, even where a key and salt are used again elsewhere. The owner counts its own debits, so it signs `prevDebited` without knowing what was
  credited, and credits never make it sign again. A leaf's **owner** is the key whose Account ID, with the salt,
  rebuilds its key: a claimable leaf's claimant; a hold's payee, and its payer too in a period that starts after its `expirySlot`. A service's own leaf
  has no owner the ledger knows.

Exact bytes, tags, the sort order and known answers are in
[WIRE_SCHEMA § Shared formats](WIRE_SCHEMA.md#shared-formats-statements-leaves-the-tree).

## 9. The first programs

Five programs, and the statement format above. Each lists the services that need it: the reason it is generic.

Exact bytes are in [WIRE_SCHEMA § Programs](WIRE_SCHEMA.md#programs-records-24-and-25).

### 9.1 What they serve

| Need | Program | Used by |
|---|---|---|
| A commitment the ledger checks, one per period, on time | series | anything anchoring a batch ([LS001](../../projects/ledger-services/DECISIONS.md#ls001--services-anchor-on-the-ledger-the-ledger-does-not-host-them)): sequencers, logs, metering, custodians' books |
| Liabilities declared and covered | series (cover terms) | anyone holding others' money: custodians, prepaid service credit |
| Money at stake against stated faults | bond | custodians, sequencers, keepers, oracles, relays |
| "You left this out" | challenge | anyone committing to what it signed: receipts, batches, service records |
| A pay-out anyone claims by proof | distribution | a slash's victims, refunds, insurance, pro-rata grants |
| Money held for others that only leaves as its owners ask | vault | anyone holding others' money who should never be able to spend it: custodians, escrow, prepaid credit |

### 9.2 Series

A sequence of commitments by one account, one per period.

- **Terms:** the owner (the account that commits), the first period's start, the `period`, the `deadline` after a
  period's end, the `grace` after the deadline (within the network's bounds, [§ 12](#12-network-parameters)), all in
  slots (a client converts seconds as ⌈s / slotDuration⌉), *K* (how many commitments it keeps, up to a network maximum), the `domain` of the
  statements it commits (numbered in one sequence, whichever of the bond's keys signs), and optionally its **bond**.
  It may name a **vault** ([§ 9.6](#96-vault)) instead of cover by ratio and pledges, and then has a bond: a
  commitment is refused when its `total` exceeds the vault's `held` less every payout the vault still owes, and it
  states `deposits`, how many of the vault's deposits it has credited: never fewer than before, no more than the
  vault has recorded, and at least every deposit final before the period starts
  ([PG047](../../projects/programs/DECISIONS.md#pg047--the-vault-joins-the-series-and-the-bond-as-built-and--96-is-amended)).
  With a bond it states `lateFee`, what a day of lateness costs in parts in 10 000 of the bond's `held` (at least the
  network's minimum), and it may state **cover**: a ratio to the bond's `held` (a whole multiple), and that the accounts pledged to the
  series cover the declared total ([§ 2](#2-program-accounts),
  [PG021](../../projects/programs/DECISIONS.md#pg021--cover-is-pledged-by-the-accounts-that-give-it)).
- **`commit`** (from the owner): `root`, `total`, the tree's `depth` (`u8`), `lastSequence`, the last statement
  sequence the period covers, `final`, whether it is the series' last, and `deposits` (0 without a vault); for the
  series' next period, in order. The
  depth is what a path already shows, and what a distribution needs to shard over the tree; `lastSequence` is how the
  ledger finds a statement's period
  ([PG018](../../projects/programs/DECISIONS.md#pg018--a-statements-period-comes-from-the-commitments)), and may not go back. Refused
  before that period has ended; with a bond, refused when the tree is deeper than a settlement can split, 10 levels below a
  shard ([PG042](../../projects/programs/DECISIONS.md#pg042--a-bonds-owner-cant-make-its-slash-fail)); with cover, refused when `total`
  exceeds the native balance of the accounts pledged to the series in the block that includes it, or `ratio ×` the
  bond's `held`. So a party that is short can't commit
  ([PG012](../../projects/programs/DECISIONS.md#pg012--a-series-commits-in-order-and-checks-cover-when-written)). The bond it reads, on
  every commitment, is one that names the series back and has the series' owner: a bond somebody else made at the
  id backs nothing ([PG045](../../projects/programs/DECISIONS.md#pg045--a-bond-answers-only-for-a-series-of-its-own-owner)).
- **`pledge`, `unpledge`** (an ordinary account, by its own call, no arguments): the account pledges itself to a
  series with cover, or lifts its pledge ([§ 2](#2-program-accounts),
  [PG021](../../projects/programs/DECISIONS.md#pg021--cover-is-pledged-by-the-accounts-that-give-it)). A series with no cover takes no
  pledge; lifting one is always the pledger's to do.
- **With a bond, the series lives through every window** that may need it ([PG046](../../projects/programs/DECISIONS.md#pg046--a-bond-is-bound-to-its-series-terms-and-its-series-lives-through-every-window)). A commitment is
  refused unless the series' rent is paid through the end of the next period's grace, the finality lag and the bond's
  `checkWindow`; a final one, through the bond's release delay and its `checkWindow`, so `release` and a vault's
  `close` find it ([PG047](../../projects/programs/DECISIONS.md#pg047--the-vault-joins-the-series-and-the-bond-as-built-and--96-is-amended)).
  The bond's rent, and the vault's, are checked to the same slot, each from its balance above `held`. Paid through is a lower bound: renewals come at least
  `renewalSeconds` apart, so `k` renewals' rent lasts at least `k` of them. Nothing but rent leaves a series' balance,
  and anyone may top it up with a transfer. So nobody can let a series lapse right after a commitment its holders
  still have time to check, and a slash or a challenge finds it there.
- **On time, late, missed.** Up to its period's deadline a commitment is on time. After the deadline and up to
  deadline + `grace` it is **late**: accepted when the call's `amount` ([§ 4](#4-two-transactions)) covers the late
  fee, refused when it doesn't. After deadline + `grace` it is refused and the series can never commit again: a missed
  commitment is a fault anyone can prove
  ([PG024](../../projects/programs/DECISIONS.md#pg024--a-series-may-commit-late-within-a-grace-for-a-fee)). Each is judged by the slot of the
  block that includes the call.
- **The late fee** is `lateFee × held × t / 1 day`, rounded up. `held` is the bond's in the block that includes the
  commitment, and `t` is how long past its deadline the commitment comes, in whole slots, at most one `period`.
  Periods late together are committed in order, each for its own fee, so the fees add up to the time since the oldest
  missed deadline: a series' choice of period doesn't change what an outage costs. The series passes the fee to the
  fee account, where every fee goes, and returns the rest of `amount` to the caller. The bond's `held` is not touched.
  A series that names no bond pays no fee.
- **A final commitment** (`final`) ends the series: no period is due after it and no commitment is accepted. A
  statement past its `lastSequence` counts in the final period, since nothing later will cover it, so it can still be
  challenged ([§ 9.4](#94-challenge),
  [PG025](../../projects/programs/DECISIONS.md#pg025--a-series-ends-with-a-final-commitment-a-bond-is-released-after-it)).
- **Storage:** the next period, whether the series has ended, the `lastSequence` of the newest commitment the ring
  dropped, and a ring of the last *K* `(period, root, total, depth, lastSequence, deposits, height, slot)`
  ([WIRE_SCHEMA § The series](WIRE_SCHEMA.md#the-series)).
- **A statement's period** is the oldest commitment in the ring whose `lastSequence` is at or above the statement's
  sequence. A statement past the newest commitment's `lastSequence` has no period yet (after a final commitment, the
  final period); one below the ring's oldest range has none any more. Nobody names a period, so nobody can name a
  wrong one.
- **Standing** is computed when it is read ([§ 5](#nothing-runs-by-itself)), from the next period and the slot:
  `current` while that period's deadline has not passed, `late` from the deadline to deadline + `grace`, `missed`
  after it, `closed` after a final commitment. Nothing is stored for it and nothing flips. Showing it reads the tip; a
  slash reads `missed` at the finalized slot ([§ 9.3](#93-bond)). What a reader does about a `late` series, such as
  taking on no new business with its owner, is the reader's own rule.

### 9.3 Bond

Money locked against faults, in `held`.

- **Terms:** the owner, the series and the keys it answers for, the faults that slash it (any of the three below), the
  prover's share, where the rest goes (a distribution over the last good commitment, or a named account), the
  release delay (at least the network's minimum), how many periods of rent a distribution it creates gets, and the
  **`checkWindow`** (at least the network's minimum): how long the holders of its series' leaves have to check a
  commitment and challenge it ([PG038](../../projects/programs/DECISIONS.md#pg038--a-slash-settles-on-a-commitment-its-owners-had-time-to-check)).
- **Its series is its owner's own.** The bond reads the series its terms name only when that series names the bond
  back and states the bond's owner as its own: otherwise `slash`, `challenge` and `release` are refused. An account
  id is its creator's choice and free again once its account ends, so the id could hold a series somebody else made,
  and whoever commits to a bond's series chooses what the bond is paid out over. The series is made first, then the
  bond that names it: the bond's creation reads the series, as the transaction finds it, and is refused unless it is
  there, its owner's, naming the bond, its rent paid as for a commitment of the period before the first, and its
  terms the ones the bond binds (`seriesTerms`, their hash). Every later read checks the hash too, so a series made
  again at the id with other terms answers for nothing ([PG045](../../projects/programs/DECISIONS.md#pg045--a-bond-answers-only-for-a-series-of-its-own-owner),
  [PG046](../../projects/programs/DECISIONS.md#pg046--a-bond-is-bound-to-its-series-terms-and-its-series-lives-through-every-window)).
- **Faults**, each checked by the ledger alone, with no judge
  ([PG011](../../projects/programs/DECISIONS.md#pg011--faults-are-checked-by-the-ledger-alone)):

| Fault | Proof | The ledger checks |
|---|---|---|
| Equivocation | two signed statements, or committed leaves | one of the bond's keys signed both, in the series' domain, with one sequence and different contents; or two naming the same leaf, the later in sequence with the lower `debited` ([§ 8](#8-shared-formats)); or an owned leaf with its path and its `creditsRoot` opened, breaking the sum rule, or two of one owner's leaves (the chain linking them) where the later's `debited` is lower or its `creditedBefore` is below the earlier's `amount + debited` ([PG039](../../projects/programs/DECISIONS.md#pg039--each-owned-leaf-lists-the-credits-of-its-period)) |
| Missed commitment | the series | its next period's deadline + `grace` has passed with no commitment (read lazily, at the finalized slot) |
| Unanswered challenge | a challenge account | its deadline has passed with no valid answer (the same read) |

- **When a fault is provable.** A commitment, or an answer, is refused once the block that would include it is past
  its limit; a slash is accepted once a block past that limit is final. So a missed commitment is slashable at
  deadline + `grace` + the finality lag (`finalitySeconds`, a day by default:
  [WIRE_SCHEMA](WIRE_SCHEMA.md#config-updates)), and between the limit and that moment nothing
  can change for the series. The lag guards against a rewind; it is not more time to cure. The finalized slot is the
  chain's, read from headers: the slot of the highest block whose `finalAt` is at or before the slot start of the
  block that includes the call, never a node's own clock. A slash needs no past state for it: nothing is accepted past
  a limit, so the account as it stands and that slot decide. Equivocation has no deadline and is slashable at once,
  but a proof that rests on a committed leaf, or on two statements of different periods, needs those periods still
  kept in the series' ring.
- **`slash`** (anyone): with a proof. It sets aside from the stake the rent the bond, and its vault, need until
  `settle` can be called (through the later of the newest commitment's slot plus `checkWindow`, an answer window and
  the finality lag, and the slash's own slot, plus one more `checkWindow`), pays the prover's share of what is left
  at once, and marks the bond slashed; the series commits no more. For an unanswered challenge the share goes to the account that opened the challenge the slash
  names, whoever calls, so the reward reaches whoever brought the evidence and nobody can take it by calling first
  at the deadline; other unanswered challenges get their deposits back when a slash names them. For a missed commitment or
  equivocation the caller brings the proof, and the share goes to the caller. The rest waits for `settle`
  ([PG038](../../projects/programs/DECISIONS.md#pg038--a-slash-settles-on-a-commitment-its-owners-had-time-to-check)). The slash copies
  the series' newest kept commitment into the bond, so `settle` reads no series: one gone after the slash doesn't take
  the holders' payout with it ([PG046](../../projects/programs/DECISIONS.md#pg046--a-bond-is-bound-to-its-series-terms-and-its-series-lives-through-every-window)). A first slash for an unanswered challenge goes through with the
  series gone; the copy is then empty.
- **A timely challenge** is one opened within `checkWindow` of the commitment it holds the holder to (its period's,
  or its target's). Challenges may still be opened and answered after a slash, until `settle`.
- **`settle`** (anyone): once the newest commitment the slash copied (and so every kept one) has stood `checkWindow`
  and every timely challenge is answered or has been named in a slash (anyone may slash for one past its deadline).
  The **last good commitment** is the newest one with no timely challenge left unanswered against
  its period or an earlier one. A late challenge, unanswered, slashes and pays its prover's share to its opener if it
  is the challenge the slash names, and nothing more: lost credits found after the window are not paid, since a late
  claim's only evidence is the owner's own signature or tree, which a slashed owner could fabricate for an accomplice
  to take the stake back ([PG044](../../projects/programs/DECISIONS.md#pg044--lost-credits-found-after-the-check-window-are-not-paid)). It
  never moves the last good commitment back: so what a slash undoes is bounded, about `checkWindow` and an answer window, and a payment older than that stands. `settle` puts the rest to the named account or into distributions: the rent for their
  window first, the remainder as their `held` pots. A tree deeper than a shard is split into one distribution per
  non-empty subtree ([§ 9.5](#95-distribution)), from the subtree nodes `settle` carries. Paid into distributions,
  with no good commitment (none made, or a total of 0) or a rest too small to pay their rents, the rest is recycled;
  so is a rest for a named account that is no longer there
  ([PG042](../../projects/programs/DECISIONS.md#pg042--a-bonds-owner-cant-make-its-slash-fail)); so are what rounding leaves and, as the distributions' `onEnd` is the recycle account, what holders leave unclaimed. A
  bond's own `onEnd` must be the recycle account too, so a bond left to lapse at renewal can't hand its stake back
  past the release delay
  ([PG029](../../projects/programs/DECISIONS.md#pg029--a-bonds-money-never-goes-back-to-its-owner-when-it-ends)). A bond is slashed once.
- **With a vault** ([§ 9.6](#96-vault)), the bond is made last and names it. It counts its timely challenges by
  period, exactly: a ring of `(period, count)` over the periods that can still have an answerable one, sized at its
  creation from the series' terms, its `checkWindow` and the answer window, and one stuck period, the lowest whose
  count left the ring unanswered; the vault reads the lowest period with a count. `settle` first calls the vault's
  `drain`: the vault keeps what it still owes (refunds, the payouts the last good commitment covers, and its rent)
  and pays the rest to the bond, which adds it to the rest it puts into distributions. The prover's share is the
  bond's alone. A bond whose series has a vault slashes for all three faults and puts its rest into distributions,
  never into a named account; its `release` waits until the vault is drained or closed
  ([PG047](../../projects/programs/DECISIONS.md#pg047--the-vault-joins-the-series-and-the-bond-as-built-and--96-is-amended)).
- **`release`** (the owner): claimable once its series has made a final commitment and the release delay has passed
  since, with no challenge open against it (it counts the challenges it opened,
  [PG028](../../projects/programs/DECISIONS.md#pg028--a-bond-counts-the-challenges-it-opened)). A series that is late, or
  that missed a commitment, releases nothing; and after the final commitment holders have the delay to check its tree
  and challenge it. A claim, not a timer.

### 9.4 Challenge

"Show me this is in your commitment", for what can't be proven directly.

- **Created by** a challenger through the bond (`challenge`), with a deposit, kept as it was opened with the
  opener's account: at least a
  network minimum, and enough to pay the challenge's rent for the whole answer window. Refused with less.
- **Holds** its opening (for every kind but a credit shown by the payer's leaf and a deposit, a signed statement by
  one of the bond's keys, in the series' `domain`, its period as the series finds it, [§ 9.2](#92-series): refused
  when it has none), a copy of the commitment it holds the holder to (that period's, or a target's) and of the one
  before it while the series keeps it (each its kept record: `root`, `total`, `depth`, `lastSequence`, `deposits`,
  slot), the kind of challenge, whether it is timely ([§ 9.3](#93-bond)), and the deadline: the slot it was opened in plus
  the network's answer window ([§ 12](#12-network-parameters)), the same for every challenge whatever the series'
  period ([PG026](../../projects/programs/DECISIONS.md#pg026--a-challenge-has-one-window-and-carries-its-commitments)). An answer and a slash
  are checked against the copies, so they need nothing the series' ring has dropped since.
- **Four kinds**, each answered by anyone (the bond's owner in practice); `deposit` (kind 4) is `credited` for a
  vault's deposit, in that row:

  | Kind | Says | Answered by |
  |---|---|---|
  | `included` | "this statement is in your commitment" | the statement's leaf ([§ 8](#8-shared-formats)) and its path to the period's root |
  | `holds` (a statement naming a leaf, with its `key`, `amount`, `debited` and `other`; for an owned leaf, optionally a later **target** period with the statement's chain state and the owner's ids) | "leaf `key` holds at least `amount`, less what its owner lowered it by since, in the statement's period or in the target" | for an owned leaf: its leaf in the target period's tree (the key the salt chain gives for that period), its path, `debited` and `content`, passing the **owner's test**: `debited` at least the statement's; `amount + debited` at least the statement's; the sum rule, the answer opening the leaf's `creditsRoot`, and, when the statement's period is earlier than the leaf's, `creditedBefore` at least the statement's `amount + debited` ([§ 8](#8-shared-formats)); and, when `debited` grew, the owner's authorization whose `prevDebited + decrease` is the leaf's `debited`, with its public key; **or** a later statement up to the target period's `lastSequence`, naming the leaf's key for its own period, passing the same test: one in the target period, or one from before it whose `amount` is 0 (an account its owner emptied needn't keep a leaf; any other earlier statement doesn't excuse a leaf missing from the target). For a service's own leaf, in the statement's period only: the leaf with at least `amount` and its path, or a later statement in the period naming it |
  | `credited` (a payer's authorization with a credit purpose, its public key and salt, and the proof it was applied: the debit statement, which names it as `lastAuth`, or the payer's committed leaf with `lastAuth` its hash; the purpose's opening; and the payee's consent, a signature over `"pp-ledger:credit-check" ‖ 00 ‖ u8 1 ‖ u64 series ‖ LenBytes creditId` by a key whose Account ID the purpose names, for a hold either party's, or by a delegate that key named) | "this credit is in the payee's leaf, in the commitment that applied the debit" ([PG039](../../projects/programs/DECISIONS.md#pg039--each-owned-leaf-lists-the-credits-of-its-period)) | an owned leaf of the purpose's kind in the period of the debit (the period of the statement's sequence, or of the committed leaf), whose key rebuilds from the purpose's ids and a salt the answer gives, its path, and the credit's path in its `creditsRoot`: the id `0x01 ‖ H(authorization)` with at least `credited`, the leaf passing the sum rule with the total the path gives. For a deposit: the vault's record, its reference opened (Account ID and nonce), the owner's consent the same way, and a claimable leaf of that Account ID listing `0x02` and the deposit's id with at least the amount the challenge names (at most the record's amount left less returns queued), in the commitment that first counts the deposit, the oldest kept whose `deposits` is above its number, refused when that is the oldest the series keeps past period 0, since a dropped one may have counted it first ([§ 9.6](#96-vault)) |

- A valid answer ends the challenge, pays its balance (the deposit and what is left of its rent) to the answerer, and
  tells the bond. An answer is refused once the block that would include it is past the deadline: there is no late
  answer and no fee for one, the window is long instead. Once the finalized slot is past the deadline, an unanswered
  challenge is the proof for the bond's `slash`, which settles it and sends its balance back to the challenger; a
  slashed bond still takes that slash, with no prover's share. A bond not slashed for unanswered challenges takes no
  challenge.
- **`holds`** makes the fault a holder of others' money most needs to answer for punishable: a balance left out of
  its tree, or shown lower than it signed
  ([PG020](../../projects/programs/DECISIONS.md#pg020--a-statement-can-name-a-leaf-and-be-held-to-it)). "At least", because a later credit
  may raise it. A target period carries the check across periods: an owner with no statement since period *q* holds
  the holder to its balance in any later period still in the ring, revealing only the chain state of *q*, which links
  its leaves from *q* on ([PG036](../../projects/programs/DECISIONS.md#pg036--a-balance-is-held-to-in-every-later-period)). The owner targets
  the first period whose leaf it can't verify: a slash pays from the commitment before the target, which must not
  already hold the drop. A later debit lowers it
  only as far as the leaf's owner signed
  ([PG033](../../projects/programs/DECISIONS.md#pg033--no-leaf-is-lowered-without-its-owner)): the owner's authorizations carry a running
  total, so one authorization, the one that brought `debited` to the later statement's, answers for every debit
  between, and an answer is about 9 KB (two signatures and a public key) however busy the leaf. A hold's payer
  authorizes only in a period that starts after the hold's expiry, read from the series' terms
  ([PG034](../../projects/programs/DECISIONS.md#pg034--a-hold-leaf-has-two-owners)). A service's own leaf has no owner the ledger knows: a
  later statement lowers it with no authorization, as before.
- **`credited`** makes the other side of a payment checkable: a payer's money the holder debits and keeps, telling
  neither side. A payee checks its own list for the credit's id from a note the payer sends (the authorization's
  hash, `credited` and the nonce), so the receipt, which shows the payer's balance, needn't leave the payer. If the
  credit is missing, the payer hands the receipt over and the payee challenges, or anyone it gives its signed
  consent to (a watcher, say), with
  that one credit and the holder answers with one path, however busy the payee's leaf; the check is by the credit's
  id, so no other credit can stand in for it. Its period is the debit's (for a deposit, that of the commitment that first counts it),
  and it copies that commitment as any challenge does, so it is timely within that commitment's `checkWindow`. The
  answer shows the payee's leaf and its balance, so only the payee can ask for it: the consent keeps a payer of one
  unit, or a depositor, from reading a merchant's balance. A payee away when credits arrive (a salary, a refund)
  **delegates** its consent to a watcher: its key signs
  `"pp-ledger:credit-consent" ‖ 00 ‖ u8 1 ‖ u64 series ‖ LenBytes delegatePublicKey ‖ u64 expirySlot`, and a challenge
  may carry that delegation with the delegate's signature over the credit id in place of the payee's. It counts for
  that series only, grants nothing but this consent (no debit, no claim), and is refused after `expirySlot`, so it
  needs no revoking; a hold's party, or a deposit's owner, delegates the same way. The watcher already sees the
  payee's balance, so nothing new is shown. The answer reveals the leaf's salt, which is all its owner needs to
  claim from it or withdraw from it itself: a holder that credits a leaf whose salt the payee doesn't know has handed
  it over once challenged. A payer signs its next authorization only after the receipt of the last, or after a
  commitment shows the last as its leaf's `lastAuth`, so every debit it signs has a proof; this serializes one
  account's payments across its devices. Two devices signing with the same `prevDebited` is safe: the holder applies
  one and refuses the other, and a refused authorization can't be used in `credited`, since no statement or leaf
  names it as `lastAuth`.

### 9.5 Distribution

A pot paid out pro rata against a sum-tree root.

- **Terms:** the root, its total, its depth and its pot; created with the pot in `held` and its rent above it.
  Anyone may make one (a refund, a grant), no deeper than one shard; a bond's `settle` (and a vault's `close`) makes
  them over a slashed commitment.
- **`claim`**: a claimable (`0x02`) leaf and its path. Pays `pot × amount / total` to the leaf's claimant, once per
  leaf: a bitmap in storage, by the leaf's index, each claim a 1-byte write ([§ 6](#6-effects-in-the-record)).
- **Lives** as long as its rent is paid; what is unclaimed when it ends goes where its `onEnd` says.

**Shards** ([PG016](../../projects/programs/DECISIONS.md#pg016--a-large-distribution-is-sharded-by-subtree-when-it-is-made)). One
distribution covers at most `shardLeaves` leaves, its network parameter (2²⁰ by default: a 128 KiB bitmap). Over a deeper tree,
only a settlement splits: it passes every node at the shard level, each a hash and its sum; the bond checks they hash
up to the root, and each node with a non-zero sum becomes a distribution of its own, its root that node and its pot
the rest after every shard's rent, `× node sum / total` (what rounding leaves is recycled). A node with sum 0 (the padding past the last leaf) gets none. The number of shards is
not chosen ahead: it follows from the tree when the pot is made. A shard's `capacity` is its bitmap (one bit per leaf
of its subtree) and that storage entry's 23 bytes, and its rent for the window is charged on it, so claims filling the bitmap don't shorten the window.

| Leaves | Depth | Shards | Nodes the settlement passes |
|---|---|---|---|
| up to 2²⁰ (1,048,576) | ≤ 20 | 1 (no split) | — |
| 10 million | 24 | 10 (6 of the 16 nodes are padding) | 640 B |
| 100 million | 27 | 96 | 5 KB |
| 1 billion | 30 | 954 | 40 KB, 954 accounts created in one call |

Past about 2³⁰ leaves, a pot could start as one distribution that anyone splits into its two children on demand; not
built until a user needs it ([PG010](../../projects/programs/DECISIONS.md#pg010--no-wider-than-the-first-programs-need)). Until then a tree is
split over at most 10 levels, 1024 shard nodes, and a series with a bond commits none deeper: the owner states the
depth, and a tree too deep to split in one call would be a bond no settlement could pay out
([PG042](../../projects/programs/DECISIONS.md#pg042--a-bonds-owner-cant-make-its-slash-fail)).

**Claims** ([PG017](../../projects/programs/DECISIONS.md#pg017--a-claimable-leaf-binds-a-key-claims-from-an-account-or-with-the-key)). A
claimable leaf's `key` is `0x02 ‖ H(tag ‖ salt ‖ accountId)` ([§ 8](#8-shared-formats)): `accountId` is pp's
Account ID of the claimant's key, the BLAKE2b-256 of the raw ML-DSA-65 public key (pp-specs
`contracts/sharing/CARD.md`), so a service that holds only its users' Account IDs can make the leaves without their
keys. The salt, which only the claimant is given, hides who the
leaf is and can differ per commitment so leaves don't link across them. A claim carries the salt and proves the key
one of two ways:

| Claim | Carries | The ledger checks | Pays | Size (ML-DSA-65) |
|---|---|---|---|---|
| From a ledger account holding the key | salt, leaf, path, which of the signer's keys | the account's own transaction, that key signed it, and its Account ID rebuilds the leaf's key | the signer's account | ~4.3 KB |
| With the key | salt, leaf, path, the public key, a destination, a signature by that key over the network, the distribution, the leaf's index and the destination | the key's Account ID rebuilds the leaf's key, and the signature | the destination | ~9.5 KB |

A hold (`0x03`) is claimed the same ways by its payer, the claim also carrying the payee's Account ID and the
expiry that rebuild its key ([PG034](../../projects/programs/DECISIONS.md#pg034--a-hold-leaf-has-two-owners)).

The first is the normal case: the transaction's own signature is the proof, and the key is already on the ledger. The
second serves a claimant without a ledger account, with anyone paying the fee. A multi-key account claims only with a
key that signed, so its other keys can't claim a leaf that is one key's alone.

**Size at scale.** A pot over 10 million leaves, everyone claiming:

| What | Size |
|---|---|
| Claimed leaves | 10 shard accounts, at most 128 KiB each: 1.25 MB in all |
| The settlement | 640 B of nodes (16, 6 of them padding), and 10 accounts created with their terms and capacity; storage starts empty |
| A claim's effects | ~140 B: one 1-byte write and two token moves (three accounts; the record's 8-byte counts and lengths are most of it) |
| Hashing per claim | at most 128 KiB (the shard's attachment), at most ~120 MiB per full block |
| Renewal, per period | the 10 shards re-recorded, at most 1.25 MB; fee ≈ 153K units at the minimum coefficients (16,513 for a full shard, against ≈ 1.49M for one unsharded 1.25 MB account) |
| The claims | ~43 GB and ~20 hours of full blocks if all claim from ledger accounts; up to ~95 GB with the key |

### 9.6 Vault

Money held for others that leaves only as they ask
([PG035](../../projects/programs/DECISIONS.md#pg035--a-vault-holds-money-that-leaves-only-as-its-owners-ask)). A series' cover says a holder
has the money; a vault says it can't spend it. The money is in `held`; it comes in from anyone and goes out only to
where a leaf's owner signed, or back to whoever paid it in. As built, it joins the series and the bond as
[PG047](../../projects/programs/DECISIONS.md#pg047--the-vault-joins-the-series-and-the-bond-as-built-and--96-is-amended) says.

- **Terms:** the series it backs and that series' bond, the series' terms it was made for (their hash, checked on
  every read, as the bond's), how many deposit records and payouts it keeps (its capacity follows), and its least
  deposit (at least the network's). Its `onEnd` must be the recycle account
  ([PG029](../../projects/programs/DECISIONS.md#pg029--a-bonds-money-never-goes-back-to-its-owner-when-it-ends)). Its owner is the series'.
  Its payout delay is the bond's `checkWindow`: one clock for checking and paying.
- **Made between the series and the bond.** The series names the vault (and so has a bond and no cover ratio), the
  vault is made next and refuses a series that isn't its owner's or doesn't name it, and the bond, the stake, comes
  last: it names the vault too, refuses one that doesn't name the series and the bond, and is refused unless it
  slashes for all three faults and puts its rest into distributions. The series commits only once both are there;
  the vault takes no deposit until its bond is there and open. A stranger taking an id first costs the owner a
  remade account, never a stake.
- **`deposit`** (anyone): pays in (the call's `amount`, [PG023](../../projects/programs/DECISIONS.md#pg023--a-call-can-pay-into-the-account-it-calls)),
  at least the least deposit, with a `reference`: `H("pp-ledger/deposit-ref/v1" ‖ accountId ‖ refNonce)`, the
  Account ID of the leaf owner it is for and a nonce the holder gave, so the ledger can later hold the holder to
  crediting it without anyone seeing whose it is. It numbers deposits in order and records
  `(sender, amount left, amount returning, slot, reference)`; the number gives the deposit's credit id
  ([§ 8](#8-shared-formats)). Refused once the series commits no more (`missed` or `closed`).
- **Deposits a commitment counts.** Each commitment of the series states `deposits`, how many it has credited: at
  least every deposit final (by `finalitySeconds`) before its period starts, at most every one recorded, never going
  back ([§ 9.2](#92-series)). A holder may credit a deposit as soon as it trusts it, at its own risk of a rewind, and
  says so. A deposit's record stays while it can still be named: until the commitment that first counts it has stood
  `checkWindow` with no timely challenge open against its period or an earlier one, and no return of it is pending.
  It can't be dropped before, so a full ring refuses deposits, and the least deposit prices the ring.
- **`withdraw`** (anyone; the holder in practice, or the leaf's owner itself): the owner's authorization with its
  public key and salt ([§ 8](#8-shared-formats)), the payout (`amount`, `destination`), and the proof the leaf was
  lowered by it, either the debit statement (by one of the bond's keys, in the series' domain, naming the
  authorization's key with `debited` its `prevDebited + decrease` and `lastAuth` its hash,
  [PG040](../../projects/programs/DECISIONS.md#pg040--a-debit-statement-names-the-authorization-it-applied)), or that key's leaf in a given
  period's committed tree with its path, `debited` `prevDebited + decrease` and `lastAuth` the authorization's hash.
  The second lets an owner withdraw when the holder keeps the statement back. The authorization's `purpose` is
  `H("pp-ledger/payout/v1" ‖ u64 vault ‖ u64 amount ‖ u64 destination)`, and `amount` is at most the `decrease` (the
  rest is the holder's fee, inside what the owner signed). The destination must exist. The payout is **covered by a
  period**: the leaf's, or the statement's, which is the oldest kept commitment whose `lastSequence` reaches its
  sequence, so the debit must already be in a commitment the ring keeps. One recorded for the same debit
  (`H("pp-ledger/payout-debit/v1" ‖ key ‖ prevDebited)`) is refused. A hold is paid out from the leaf its capture or
  release credits.
- **`return`** (the owner): up to a deposit's amount left less what is returning, to its sender. Queued as a payout
  covered by the period the series commits next, so it waits for a commitment made after it, whose cover counts it:
  money both credited to a leaf and returned leaves that commitment short, and the series can't commit.
- **The payout ring** drops its oldest record only once nothing can still name it: paid or cancelled, and for a
  withdrawal, its period gone from the series' ring, so no proof of its debit is left to withdraw it twice with.
- **A payout is paid** (`pay`, anyone) once all of these hold:
  - its period is committed, and that commitment has stood `checkWindow`; one the series' ring dropped was made no
    later than the ring's oldest, and no later than its own grace's end;
  - no timely challenge against its period or an earlier one is open, open meaning neither answered nor closed by a
    slash, however old ([PG047](../../projects/programs/DECISIONS.md#pg047--the-vault-joins-the-series-and-the-bond-as-built-and--96-is-amended)
    (7)). The bond counts its timely challenges by period, exactly, in a ring sized at its creation, and the vault
    reads its lowest open period ([§ 9.3](#93-bond));
  - the series stands `current`, or `closed` after its final commitment, at the tip;
  - the bond is open: between a slash and its settlement the vault moves nothing (no `deposit`, `withdraw`,
    `return` or `pay`).

  Every due payout is payable, in any order: the series' cover keeps the money for all of them in the vault, so
  none waits on another, and nothing caps what a period pays out
  ([PG037](../../projects/programs/DECISIONS.md#pg037--a-vaults-payouts-have-no-per-period-cap)).

  Nothing paid can be undone by a slash: only a timely challenge against its period or an earlier one could move the
  last good commitment behind it, and a payout waits while one is open
  ([PG038](../../projects/programs/DECISIONS.md#pg038--a-slash-settles-on-a-commitment-its-owners-had-time-to-check)). An honest holder
  answers in minutes, so a payout waits about `checkWindow`; one held longer is held by a challenge already
  slashable, which the payee can slash itself. While the series is `late`, payouts wait; `missed` is a fault, and its
  settlement ends them (below). A payment the ledger refuses (the destination ended, say) leaves the payout owed and
  skipped, not blocking the others; the leaf's owner re-points it (`redirect`, anyone sends it) by signing
  `"pp-ledger:payout-redirect" ‖ 00 ‖ u8 1 ‖ u64 vault ‖ LenBytes key ‖ u64 prevDebited ‖ u64 from ‖ u64 to`, where
  `from` is the payout's destination as it stands, so an old redirect can't be sent again.
- **Cover:** a series with a vault commits only when its `total` is at most the vault's `held` less every payout it
  still owes: a payout's debit is out of the tree once its period is committed, and a return's money is still in a
  leaf until the next. A holder is never owed more than it holds.
- **Credits it records:** a `credited` challenge naming a deposit ([§ 9.4](#94-challenge)) holds the holder to it in
  the commitment that first counts it, the oldest kept whose `deposits` is above its number (refused when that is
  the ring's oldest past period 0: an earlier one, dropped, may have counted it). The leaf is a claimable leaf of the
  Account ID its reference opens to, listing its credit id with at least the amount the challenge names, which is at
  most the deposit's amount left less what is returning ([PG039](../../projects/programs/DECISIONS.md#pg039--each-owned-leaf-lists-the-credits-of-its-period)). So a deposit the holder counts and
  doesn't credit is a fault anyone holding the reference's opening can prove, with one path, whatever else the leaf
  took; one it doesn't count by its due period stops the series committing.
- **`drain`** (from its bond's `settle` only), with the last good commitment's period and `deposits`: payouts of
  later periods are cancelled (their money is still in the owners' leaves in that commitment), and a cancelled
  return no longer counts against its deposit; deposits from that commitment's number on are kept for refunds, since no
  good tree has them, and none below it; payouts of that period or earlier stay owed and are paid without reading
  the series; the vault keeps the bond's `rentPeriods` of its own rent, from its balance above `held` first, then
  from what it holds; everything else goes to the bond for the distributions ([§ 9.3](#93-bond)). With no good
  commitment every owed payout is cancelled and every deposit kept for a refund. The vault takes no deposit after a
  slash.
- **`refund`** (anyone, after a drain or a close): pays a deposit's amount left less what is returning back to its
  sender, for each deposit from the drain's number on.
- **`close`** (anyone): once the series' final commitment has stood the longer of the bond's release delay and its
  `checkWindow`, with the bond open and no challenge open. As a drain over the final commitment, but the vault makes
  the distributions itself, as a settlement does (the shard nodes passed in for a deep tree, their rent from what it
  closes with; a total of 0 is recycled). Nothing pays the owner, and the bond's `release` waits for it
  ([PG047](../../projects/programs/DECISIONS.md#pg047--the-vault-joins-the-series-and-the-bond-as-built-and--96-is-amended) (5)).

What the vault keeps: two rings in storage, deposit records of 64 bytes (sender, amount left, amount returning, slot,
reference) and payouts of 65 (status, amount, destination, the debit's 32-byte hash, period, and a return's deposit),
and a state of 25 (deposits and payouts recorded, whether drained or closed, and the first deposit a drain refunds)
([WIRE_SCHEMA § The vault](WIRE_SCHEMA.md#the-vault)). A holder with 10 000 payouts in its ring
and 50 000 deposits waiting to be counted keeps about 3.9 MB, paid for as rent.

## 10. Contracts later

What is fixed now, on the wire, and what waits for contracts
([LS008](../../projects/ledger-services/DECISIONS.md#ls008--smart-contracts-zero-knowledge-proofs-and-credentials-planned-scope-open)):

| Fixed now | Open until contracts |
|---|---|
| `T_PROGRAM_CREATE` and `T_PROGRAM_CALL`, with `outcome` and `effects` | the engine (WebAssembly or another) |
| the program account (`program`, `terms`, `onEnd`, `capacity`, `held`, `pledges`, `storage`) | metering |
| program ids in the account id space; methods | deploying code, and how code accounts pay their rent |
| who moves what: a signer its own, a program its account's | user program ids in practice |
| chained calls: caller identity, no re-entry, all or nothing | |
| the statement and leaf formats; the host functions (the list grows as programs need) | |

The built-in programs can stay built in (cheaper, audited) or be rewritten as contracts; either way nothing on the wire
changes. The interface is no wider than the first programs need
([PG010](../../projects/programs/DECISIONS.md#pg010--no-wider-than-the-first-programs-need)): no engine, no general framework, nothing for a
contract nobody has asked for.

## 11. What it doesn't change

Types 0–23 and what they do; miners, whose penalty stays the cool-down; the consensus and the beacon's authority;
renewal, except that it never takes a program account's `held`, and that account's ending pays its `onEnd` (recycle
when that account is gone). A network that switches on no program runs exactly
as today.

## 12. Network parameters

Per network ([LS010](../../projects/ledger-services/DECISIONS.md#ls010--every-feature-is-per-network)), changed by `T_CONFIG` at an
epoch boundary like any config. The ledger's own (the programs on and closed, call depth, `maxPledges`, the cost table)
are config fields. Every other parameter belongs to one program, which owns its bytes, defaults, bounds and description
([PG030](../../projects/programs/DECISIONS.md#pg030--each-program-owns-its-network-parameters)); the config carries them as one entry per
program, and a program added later brings its own without changing the chain. The owner is named in brackets:

| Parameter | Default |
|---|---|
| The programs switched on | none |
| Call depth | 4 |
| *K*, a series' commitments kept, most (series `maxKept`) | 30 |
| A challenge's minimum deposit (challenge `minDeposit`) | 100 |
| A challenge's answer window (challenge `answerWindowSeconds`) | 72 hours (259 200 s), the same for every challenge |
| A series' `grace`, least and most (series `graceMinSeconds`, `graceMaxSeconds`) | 24 hours and 7 days |
| A series' `lateFee`, least (series `lateFeeMin`) | 100 parts in 10 000 (1 %) of the bond's `held` a day |
| A bond's release delay, least (bond `releaseDelayMinSeconds`) | 7 days |
| The most leaves one distribution covers (distribution `shardLeaves`) | 2²⁰ |
| `maxPledges`, the most accounts pledged to one program account | 16 |
| The least renewal periods of rent a bond gives each distribution it makes (bond `minRentPeriods`, [PG013](../../projects/programs/DECISIONS.md#pg013--a-distributions-window-is-its-paid-rent)) | 1 |
| A bond's `checkWindow`, least (bond `checkWindowMinSeconds`) | 24 hours |
| A bond's prover's share, most (bond `proverShareMax`) | 1 000 parts in 10 000 (10 %) |
| A vault's least deposit, least (vault `minDeposit`) | 100 |
| The programs closed to new accounts | none |
| The cost table | one entry per method that costs more than its size fee; empty; an entry names a program that is on |

A program switched on stays on, and one closed to new accounts stays closed: `T_CONFIG` refuses the reverse.
