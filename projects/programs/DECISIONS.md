# Programs — decisions

Rationale for the programs. An entry is **Accepted** where Hongwei agreed it and **Proposed** where it waits. Every
entry here is built and promoted (pg7): what the rule is lives in [PROGRAMS.md](../../docs/contracts/PROGRAMS.md)
and [WIRE_SCHEMA § Programs](../../docs/contracts/WIRE_SCHEMA.md#programs-records-24-and-25), which supersede the
entries' wording; where an entry and those docs differ, the docs are right. The entries stay for why.

## PG001 — Generic programs, two users each

**Date:** 2026-12-11  
**Status:** Accepted (Hongwei, 2026-12-13)  
**Decision:** What the ledger runs for services is a few generic programs: a series of commitments, a bond, a
challenge and a distribution. None is named after a service or knows one; a program is added only when at least two
kinds of service need it, and what only one needs stays in that service's own software.  
**Rationale:** A feature named after its first user ends up shaped by it, and the next user gets a second, slightly
different one. Generic pieces with fixed checks cover the first user as well and the next ones for free, with less to
audit.  
**Alternatives rejected:** one transaction type per service need, as first designed in
[LS004](../ledger-services/DECISIONS.md#ls004--bonds-and-slashing-for-services) (seven types around one kind of
service); general contracts now (a far larger surface than four programs, and an engine to choose before anyone needs
one).

## PG002 — Two transactions, not one per feature

**Date:** 2026-12-11  
**Status:** Accepted (Hongwei, 2026-12-13)  
**Decision:** `T_PROGRAM_CREATE` (24) creates a program account and `T_PROGRAM_CALL` (25) calls one. Every program and
method goes through them. Types 0–23 stay as they are.  
**Rationale:** New programs then need no new transaction type, and contracts later use the same two. Moving the
existing types into programs would change a live wire for nothing.  
**Alternatives rejected:** a type per program method (the list grows with every program); folding transfers and the
other existing types into programs (a wire change for no gain).

## PG003 — Program ids share the account id space

**Date:** 2026-12-11  
**Status:** Accepted (Hongwei, 2026-12-13)  
**Decision:** A program id is a `u64` account id. Built-in programs take reserved system ids, `[2¹⁶, 2²⁰)`, with no
record; a user program later is the account holding its code. An id names fixed behaviour: a change is a new id, and
an old id can be closed to new accounts while its accounts keep running. Each program is switched on at an epoch the
genesis quorum signs. Methods are a `u16` per program.  
**Rationale:** One namespace: a program is always "what account *X* does", and an id already addresses everything on
the ledger. Accounts' terms were written against a behaviour, so the behaviour can't change under them. The reserved
system range has no accounts and no rule that creates one, and a token's id is its issuer's (from `[2²⁰, 2³⁰)`), so a
built-in id never meets an account or a token, and today's refusals (no new account there, no transfer to a missing
account) already guard it; `[5, 2¹⁶)` stays for system accounts. The range was agreed in review (Hongwei,
2026-12-13).  
**Alternatives rejected:** a hash of the code (built-in programs have no code bytes, and 32 bytes on every reference);
a separate small registry of program numbers (a second namespace, and nowhere for user programs to go); versions under
one id (an account couldn't know which rules its terms meant).

## PG004 — Programs reach the ledger only through host functions

**Date:** 2026-12-11  
**Status:** Accepted (Hongwei, 2026-12-13)  
**Decision:** A program verifies statements and paths, reads accounts (at a stated height), reads the time, moves its
own account's tokens, writes its own `held` and storage, creates program accounts and calls others, through a fixed
list of host functions, and nothing else. It reads current state only, never past blocks. Execution is deterministic
and all or nothing.  
**Rationale:** The host functions are most of the code, and they are what a contract engine needs later: built once.
Current state only, because a node started from a checkpoint has no older blocks.  
**Alternatives rejected:** built-in programs reaching into the chain's internals (nothing a contract could reuse, and
no boundary to audit); programs reading past blocks (a joiner couldn't run them).

## PG005 — Chained calls: the caller is who called

**Date:** 2026-12-11  
**Status:** Accepted (Hongwei, 2026-12-13)  
**Decision:** A program calls another program account's method. The callee sees its caller (the signer, or the calling
program account), never the signer behind a program. A call to an account already on the call stack fails. Depth is
limited (4 by default). Costs add up along the chain, paid in advance by the signer.  
**Rationale:** Authority by who called is what the programs need (a distribution created by a bond) and avoids the
best-known class of contract bugs: a signer's authority used by a program it didn't mean to trust, and re-entry.  
**Alternatives rejected:** passing the signer through (`tx.origin`); allowing re-entry with guards per program (each
program would have to get it right).

## PG006 — A missing program refuses the transaction

**Date:** 2026-12-11  
**Status:** Accepted (Hongwei, 2026-12-13)  
**Decision:** A create or call naming a program that doesn't exist, isn't on yet, or is closed to new accounts is
refused like any invalid record. A chained call that reaches a missing account, an account with no program or an
unknown method fails the whole transaction, which a leader then leaves out. The record has an `outcome` field, `ok`
today, so that contracts later can be included as failed, paying their fee, without a format change. Built-in programs
are never removed; retiring one takes a rule epoch that says what its accounts become. A code account later can't end
while a live account runs it.  
**Rationale:** Built-in programs are cheap to run, so a leader can try a call and leave out a failure; contracts won't
be, so their failures must pay, and the field for it costs nothing now.  
**Alternatives rejected:** including failed calls now (a fee charged for something the leader could have refused);
leaving `outcome` out until contracts (a second record format).

## PG007 — A call record carries its effects

**Date:** 2026-12-11  
**Status:** Accepted (Hongwei, 2026-12-13)  
**Decision:** A `T_PROGRAM_CALL` record lists its effects in a fixed order: per account touched, its token deltas, its
`held`, its storage writes, and each account created (whole) or ended. Full admission recomputes them and refuses a
block that differs; warm-up applies them to the accounts it holds.  
**Rationale:** A call's effects come from state that a node warming up from a checkpoint may not hold, so it couldn't
compute the effect on the accounts it does hold. Transfers carry their amounts, and `T_END_USER` its balances, for the
same reason. The list also names every account a call touches, lets an indexer follow state without running programs,
and lets a later engine run calls on different accounts in parallel.  
**Alternatives rejected:** warm-up running programs (it lacks their inputs); joiners holding every account from the
start (the checkpoint design is that they don't).

## PG008 — Program accounts pay rent on what they don't hold

**Date:** 2026-12-11  
**Status:** Accepted (Hongwei, 2026-12-13). "`held` is native only" is amended by
[PG052](#pg052--a-program-instance-names-its-token-held-money-and-a-calls-payment-are-maps).  
**Decision:** Program accounts renew like every account, and pay the same size fee (`a + b·x + c·x²`) on their
attachment, storage counted at its `capacity` (PG015), with no separate coefficient. Renewal takes its fee only from
native balance above `held`, and `held` is native only (other tokens later, at a rule epoch); anyone may top an
account up (`fund`). An account that can't pay ends, and its balances, `held` included, go where its `onEnd` says
(recycle, the creator, or a named account; recycle by default). No program code runs at renewal. The fee and
native-only `held` were agreed in review (Hongwei, 2026-12-13).  
**Rationale:** Renewal bounds the ledger's state and makes every byte pay, contracts included, which most ledgers never
achieved. What an account holds for others must not shrink to pay its rent, and where it goes at the end must be known
when the account is made, not decided by code.  
**Alternatives rejected:** program accounts exempt from renewal (state that grows forever); rent taken from held money
(a bond or a pot that shrinks unseen); an end hook running code (a program run by the renewal timer).

## PG009 — The ledger owns two formats: statements and leaves

**Date:** 2026-12-11  
**Status:** Accepted (Hongwei, 2026-12-13)  
**Decision:** A signed statement is `domain`, `sequence`, `contentHash`, signed by one key in pp's shared signed
shape: `"pp-ledger:statement" ‖ 00 ‖ u8 1 ‖ LenUtf8 domain ‖ u64 sequence ‖ Bytes32 contentHash ‖ ext area`, with a
registry-typed signature. Several keys or a threshold would be a new statement version. A leaf is `key`,
`contentHash` and an optional `amount`; plain and sum trees are binary Merkle trees over leaves sorted by key, SHA-256
with domain tags. Services sign and commit in these formats.  
**Rationale:** The ledger can check a fault only in a format it knows. Two small formats let any service's receipts,
batches and books be checked without the ledger knowing what they mean. The shared signed shape is the one pp's other
signed records use (pp-specs), so a service has one convention, not a second one for the ledger.  
**Alternatives rejected:** each service's own formats, checked by its own transaction types (back to PG001's special
cases).

## PG010 — No wider than the first programs need

**Date:** 2026-12-11  
**Status:** Accepted (Hongwei, 2026-12-13)  
**Decision:** The slot, the host functions and the formats are only as wide as the four programs need. No engine, no
deployment, no metering, and nothing for a contract nobody has asked for. The host function list grows when a program
needs it.  
**Rationale:** What's fixed now is frozen on the wire with only built-in programs to test it; the narrower it is, the
less there is to get wrong.  
**Alternatives rejected:** designing the contract engine now (a choice made before anyone needs it).

## PG011 — Faults are checked by the ledger alone

**Date:** 2026-12-11  
**Status:** Accepted (Hongwei, 2026-12-13)  
**Decision:** A bond is slashed only on equivocation (two statements, one key, domain and sequence), a missed
commitment (a deadline passed with none in the series), or an unanswered challenge (a statement the ledger was not
shown in the committed tree in time). Each is checked from signatures, paths, heights and amounts, with no judge. A
prover gets a share; the rest goes as the bond's terms say.  
**Rationale:** As [LS004](../ledger-services/DECISIONS.md#ls004--bonds-and-slashing-for-services) found: slashing free
of judgment, and a challenge turns "it was left out", which can't be proven, into "it wasn't shown", which can.  
**Alternatives rejected:** a committee or arbiter deciding faults (trust where the point is to need none).

## PG012 — A series commits in order and checks cover when written

**Date:** 2026-12-11  
**Status:** Accepted (Hongwei, 2026-12-13)  
**Amended:** 2026-12-13 (PG024): a commitment may come late within the series' grace, so the deadline that is
final is deadline + grace. 2026-12-21 ([PG048](#pg048--cover-by-pledges-is-dropped)): the cover terms are dropped; a
series' cover is its vault.  
**Decision:** A series commits its periods in order, each before its deadline, so a missed deadline is final and
provable from the series alone. It may carry cover terms: then a commitment's declared total may not exceed the
native balance of the accounts pledged to it (PG021) in the block that includes it, nor a ratio times its bond's
`held`. A commitment that breaks either is refused.  
**Rationale:** Anyone holding others' money (custodians, prepaid service credit) can then prove, at each commitment,
that what they owe is covered; one that is short can't commit, and a missing commitment is already a fault. Checked
once, when written, it costs nothing afterwards.  
**Alternatives rejected:** "uncovered" as a fourth fault proven later (a window where it stands unchallenged); cover
outside the ledger (a statement no one is bound by).

## PG013 — A distribution's window is its paid rent

**Date:** 2026-12-11  
**Status:** Accepted (Hongwei, 2026-12-13)  
**Decision:** A distribution lives as long as its rent is paid, from the pot's surplus above `held` and any top-up; when
it ends, what is unclaimed goes where its `onEnd` says. A slash pays each new distribution's rent for a window set in
the bond's terms (at least a network minimum), charged on the distribution's `capacity` (its bitmap full, PG015), so
claims don't shorten the window.  
**Rationale:** Under renewal nothing lives without paying; making the window the paid rent says how long claims stay
open when the pot is made, and needs no timer.  
**Alternatives rejected:** "nothing is ever swept" (an account renewal can't keep alive for free); a separate claim
deadline (a second clock beside the rent).

## PG014 — Nothing runs by itself

**Date:** 2026-12-11  
**Status:** Accepted (Hongwei, 2026-12-13)  
**Decision:** A program runs only when a transaction calls it. Every step that must follow a deadline is a call anyone
may make after it, by someone with a reason to: the prover's share for a slash, the owner's money for a release, each
claimant's share for a claim. State that depends on time is computed when read. A bond can't be released while a fault
against it is provable, so waiting costs only the party at fault. Ending stays with renewal. If an automatic step is
needed later, a keeper fee in an account's terms comes first; a call the ledger schedules is a new timer (LS003).  
**Rationale:** Every timer is work for every producer, at a moment no one chose
([LS003](../ledger-services/DECISIONS.md#ls003--ledger-timers-are-a-short-list-new-ones-paid-when-created)). With an
incentive on each step and state read lazily, nothing needs to happen at the deadline itself, and a step nobody takes
leaves the state correct.  
**Alternatives rejected:** scheduled calls run by leaders now (a timer per program, no one asking for it); steps with no
one rewarded for taking them (they would rely on goodwill).

## PG015 — Storage is written in ranges; a call doesn't move the full record

**Date:** 2026-12-13  
**Status:** Accepted (Hongwei, 2026-12-13)  
**Decision:** A storage write, in `writeStorage` and in a call's effects, is `key`, `offset`, `bytes`; a whole value
is offset 0, and a write past a value's end or to a new key fills the gap with zeros. A program account has a
`capacity`, set at creation: a write that would take storage past it fails, and rent is charged as if storage were at
capacity. A call doesn't move the account's `blockId`: its state is its last full record (creation or renewal) plus the
writes since, and it renews once a period however busy it is. Checkpoints stay as they are: one forms only after every
account whose full record is older than it has renewed, and a joiner replays from the previous one, so it sees every
live account's full record and the writes since.  
**Rationale:** A record must grow with what a call changed, not with the account: with full values, each claim on a
pot over 10 million leaves would repeat a 1.25 MB bitmap, three claims to a block. A range is generic, not a bitmap
special case. Keeping the full record where it is follows what the miner rules already do in place, and keeps the
renewal the one place an account is whole, which is what a checkpoint needs. Capacity bounds the zero-fill (a 1-byte
write at offset 2³⁰ would otherwise allocate a gigabyte) and makes rent known when the account is made, which a pot's
window needs.  
**Alternatives rejected:** full values per write (records the size of the account); a diff type per data structure (a
format per program); a call moving `blockId` (a busy account would never renew, and its state would be spread over
blocks a checkpoint drops); checkpoints storing each account materialized (a new checkpoint format, where the current
rule already keeps what a joiner needs); charging each write on the size after it (rent changing as storage fills, so a
pot's window could shrink).

## PG016 — A large distribution is sharded by subtree when it is made

**Date:** 2026-12-13  
**Status:** Accepted (Hongwei, 2026-12-13)  
**Decision:** One distribution covers at most `distributionShardLeaves` leaves (2²⁰ by default, per network). A
commitment carries its tree's depth. Over a deeper tree, the creator passes every node at the shard level (hash and
sum), checked against the root; each non-zero node becomes a distribution with pot `pot × node sum / total`. The count
follows from the tree when the pot is made, not chosen ahead.  
**Rationale:** At 10 million leaves one bitmap is 1.25 MB: over `maxCustomMetaSize`, ≈ 1.49M in fee per period, and a
1.25 MB hash on every claim. Ten shards of 128 KiB pay ≈ 153K together and hash at most 128 KiB a claim. Sum-tree
nodes carry their totals, so the split is exact. Nobody knows the number of leaves ahead, and the tree says it. The
depth is already visible from any path, so stating it reveals nothing new.  
**Alternatives rejected:** a fixed number of shards in the terms (wrong as the tree grows); one account over any size
(over the attachment limit); splitting on demand by claimants (more calls and a first-claimant cost, unneeded below
about 2³⁰ leaves, PG010); stating the leaf count (reveals it exactly, where the depth reveals a power of two).

## PG017 — A claimable leaf binds a key; claims from an account or with the key

**Date:** 2026-12-13  
**Status:** Accepted (Hongwei, 2026-12-13)  
**Decision:** A claimable leaf's key is `0x02 ‖ H(tag ‖ salt ‖ accountId)` (PG019), `accountId` pp's Account ID of
the claimant's key (BLAKE2b-256 of the raw ML-DSA-65 public key, pp-specs `contracts/sharing/CARD.md`). A claim
carries the salt and either names one of the signer's keys that signed the transaction (paid to the signer's account),
or carries the public key, a destination and a signature by that key (paid to the destination). Paid once per leaf,
recorded by the leaf's index.  
**Rationale:** The salt hides who a leaf is and can change per commitment, so leaves don't link. The Account ID,
not another hash, lets a service that holds only its users' Account IDs make their leaves. With ML-DSA-65 a
claim that carries the key is ~9.5 KB (key, its signature, and the transaction's); from an account that already holds
the key it is ~4.3 KB, since the transaction's signature is the proof. At 10 million claims that is ~43 GB against
~95 GB. The key-carrying form stays for claimants with no ledger account. Requiring that the named key signed keeps a
multi-key account's other keys from claiming one key's leaf. An index bitmap is 1.25 MB at 10 million leaves; the
leaves' 32-byte keys would be 320 MB.  
**Alternatives rejected:** the key-carrying claim only (twice the block space); the account claim only (no claim
without a ledger account); recording claimed leaf keys (256 times the bitmap).

## PG018 — A statement's period comes from the commitments

**Date:** 2026-12-13  
**Status:** Accepted (Hongwei, 2026-12-13)  
**Decision:** A series names the `domain` of the statements it commits, numbered in one sequence. Each commitment
carries `lastSequence`, the last sequence it covers, never going back. A statement's period is the oldest commitment in
the ring at or above its sequence; with none, it can't be challenged.  
**Rationale:** A challenge used to name its period. A challenger naming the wrong one left an honest signer unable to
answer, and slashed for it. Found from the period itself, nobody can get it wrong, and it costs 8 bytes a commitment.  
**Alternatives rejected:** the period packed into the sequence (a number layout forced on every service); the
challenger's period checked by the signer's own claim (two parties' word against each other).

## PG019 — The ledger defines the leaf kinds and keeps them apart

**Date:** 2026-12-13  
**Status:** Accepted (Hongwei, 2026-12-13)  
**Decision:** The ledger fixes the keys of the leaves it checks: a statement's leaf is `0x01 ‖ H(tag ‖ domain ‖
sequence)` with the statement's `contentHash` and no amount; a claimable leaf is `0x02 ‖ H(tag ‖ salt ‖ accountId)`
with its amount. `0x80`–`0xFF` are a service's own leaves (its own key bytes, an amount or none): the ledger checks
only their order and sum, a `holds` challenge reaches them, and none is claimable. `0x03`–`0x7F` are kept for the
ledger. A leaf without an amount adds 0 to a sum.  
**Rationale:** An answer must reach one leaf the ledger can name from the statement alone, or a signer could point at
another. The prefix keeps each kind in its own run of the sorted tree, so one root per period holds both a service's
statements and the balances it owes: the total is the balances', and a run of statements sums to 0 and costs a
distribution no shard.  
A service's range lets it commit what the ledger has no kind for (an amount owed to someone with no key the ledger
could check) in the same tree, without a ledger prefix named after it.  
**Alternatives rejected:** leaf keys left to each service (the ledger couldn't tell which leaf answers); two roots per
commitment (a wider series for one user's sake); a ledger prefix per service's leaf kind (special cases in the
ledger's table, PG001).

## PG020 — A statement can name a leaf, and be held to it

**Date:** 2026-12-13  
**Status:** Accepted (Hongwei, 2026-12-13)  
**Decision:** A statement whose `contentHash` is `H(tag ‖ key ‖ amount ‖ other)` says "after this, leaf `key` holds
`amount`". A `holds` challenge with such a statement is answered by leaf `key` with at least `amount` in the period's
tree, or by a later statement in the same period, by the bond's keys, naming the same key; unanswered, it slashes.  
**Rationale:** Anyone holding others' money can otherwise leave a balance out of its tree, or shrink it, and lower the
total its cover is checked against: the owner sees it in their own proof but can't prove it to the ledger. With this, a
signed "you hold X" is enough to slash. "At least", since later credits raise a balance; a later debit is answered by
its statement, which the answer publishes. The ledger can't tell whether the owner asked for that debit: a forged one
is public and signed by the bond's key, for the owner to dispute off the ledger.  
**Alternatives rejected:** no balance challenge (the main fraud visible but not punishable); the ledger reading each
service's own receipt format (back to PG001's special cases); requiring the owner's signature on every debit (a
service's own rule, not the ledger's, for now).

## PG021 — Cover is pledged by the accounts that give it

**Date:** 2026-12-13  
**Status:** Superseded by [PG048](#pg048--cover-by-pledges-is-dropped) (Hongwei, 2026-12-21); first accepted (Hongwei, 2026-12-13)  
**Amended:** 2026-12-13, in pg1 (accepted, Hongwei, 2026-12-13): the pledge is recorded on both sides.  
**Decision:** An ordinary account pledges itself to one program account at a time, by its own call: a `pledgedTo` field
the ledger changes in place, set only while it has no pledge that counts, and cleared by the account. The program
account lists the accounts pledged to it (`pledges`, within its `capacity`), and a pledge counts only while both sides
name each other. A series' cover is the native balance of the accounts pledged to it, read when it commits. A program
account takes at most `maxPledges` pledges.  
**Rationale:** Cover named in a series' terms needed no consent, so a series could name accounts it doesn't own, and two
series could count the same money. A pledge is the account's own signature, and one field means one promise. It moves
no money: reserves stay spendable, and the next commitment must still be covered. Generic: collateral, escrow backing,
an operator's stake behind a service.  
**Why both sides (pg1):** with `pledgedTo` alone, "void once that program account is gone" isn't enough. An account id
is free again once its account ends, so anyone could make a new program account at the id and inherit the pledges
made to the old one, with other terms: cover its pledgers never agreed to. And reading "who is pledged to me" from one
side needs an index over every account, kept in step in each block draft. With the list, the program account reads
its own state, a new account at an old id lists nobody, and the two sides can only disagree by one being stale, which
counts as no pledge and is dropped when the next pledge is set. It costs 8 bytes of the account's capacity a pledge.  
**Alternatives rejected:** cover accounts co-signing the series' creation (consent once, but still countable twice);
cover moved into `held` (reserves a holder of others' money must be able to pay out from); the pledge on the pledging
account alone (first accepted: an id taken anew inherits it, above); the list alone, without `pledgedTo` (one account
could then back two promises); `pledgedTo` naming the program account and the block it was made in (no inheritance,
but still an index to find the pledgers).

## PG022 — The leader fills a call's outcome and effects

**Date:** 2026-12-13  
**Status:** Accepted (Hongwei, 2026-12-13; settled while building pg1)  
**Decision:** A `T_PROGRAM_CALL` is signed without `outcome` and `effects`: the signing message is the call with both
empty. The slot leader runs it on its draft of the block and puts them in the record; a call that waits for a later
block is run again there. Full admission recomputes and refuses a record whose effects differ by a byte; a node
warming up applies them as recorded.  
**Rationale:** Effects depend on the state the call runs on (a share of a balance, the block's slot), which the signer
doesn't have and which moves until the block is made. Everything the signer chose is under its signature (the account,
method, arguments, amount, new ids, fee and window), so the leader decides nothing: it can only record what the call
does, which every validator checks.  
**Alternatives rejected:** the signer computing the effects (wrong whenever anything it touches moves first, so most
calls on a busy account would fail); effects outside the record, in a block-level list (two places to keep in step,
and a record no longer says what it did on its own).

## PG023 — A call can pay into the account it calls

**Date:** 2026-12-13  
**Status:** Accepted (Hongwei, 2026-12-13; settled while building pg1)  
**Decision:** `T_PROGRAM_CALL` carries `amount`: native tokens that move from the signer to the called account before
the method runs. A chained `call` carries `value` the same way, from the calling account's own balance above its
`held`. The method sees what it was paid (`value`).  
**Rationale:** Funding an account, a deposit and a top-up are each one transaction, and the method knows the payment
arrived: no "transfer, then call" pair that can be half done or front-run. A program can't pull money from its caller,
only receive what the call brought.  
**Alternatives rejected:** a transfer before the call (two transactions, and the method can't tell whose money came);
a host function to take tokens from the signer (the signer's signature would then cover an amount it never saw).

## PG024 — A series may commit late, within a grace, for a fee

**Date:** 2026-12-13  
**Status:** Accepted (Hongwei, 2026-12-13)  
**Decision:** A series' terms state a `grace` after each deadline, within network bounds. A commitment after its
deadline and within the grace is accepted when the call pays the late fee: `lateFee` (a term, at least the network's
minimum) × the bond's `held` × the time late / 1 day, a period counting for at most its own length. The fee comes
with the call (PG023) and goes to the fee account; `held` is not touched. Past deadline + grace the series can never
commit again, and the missed commitment is a fault (PG012) provable once that limit is final. The fee does not grow
with repeats.  
**Rationale:** An outage of a few hours is not fraud, and a rule that takes a whole bond for one leaves room only for
operators that never go down. The deadline stays short, so commitments stay fresh; the grace is the net under it; the
fee is the price of using the net, counted by time, so a series' choice of period doesn't change what an outage
costs. Paid by the caller, it doesn't lower what protects the holders at the moment the owner is shaky, and an owner
that can't pay can't cure.  
**Costs accepted:** grace can't tell an owner that is down from one that is short of cover, and both get the time;
after a real failure, holders wait deadline + grace + the finality lag before the bond is paid out.  
**Alternatives rejected:** a longer deadline alone (no price on slack, so every commitment drifts to the last
moment); the fee taken from `held` (it lowers cover and what a slash pays, and needs a method only the series may
call); a flat fee per late period, or one that doubles (a short period multiplies it: one six-hour outage is six late
hourly periods); a fee per late period sized by the period's whole length (the same as this for an outage longer
than the period, but a weekly period one hour late would pay for seven days); curing until someone slashes (the
outcome becomes a race).

## PG025 — A series ends with a final commitment; a bond is released after it

**Date:** 2026-12-13  
**Status:** Accepted (Hongwei, 2026-12-13)  
**Decision:** `commit` carries `final`. After a final commitment no period is due and no commitment is accepted; a
statement past its `lastSequence` counts in the final period. A bond is released only once its series has made a
final commitment and the release delay (a term, at least a network minimum) has passed since, with no challenge open.  
**Rationale:** Before, an owner left by releasing before its own next deadline, which worked only while the delay was
shorter than a period plus its deadline, and "not past a deadline" would have let a late owner take its bond inside
the grace. One stated end covers both: nothing is due after it, so nothing can be missed; the delay gives holders
time to check the last tree and challenge it; and what the owner signed after it can still be challenged.  
**Alternatives rejected:** release refused only while a period is late (leaving still races the next deadline); a
release delay longer than the grace plus the answer window (an open challenge already blocks a release, and a longer
delay alone makes leaving impossible).

## PG026 — A challenge has one window and carries its commitments

**Date:** 2026-12-13  
**Status:** Accepted (Hongwei, 2026-12-13)  
**Decision:** A challenge's answer window is a network parameter in seconds (72 hours by default), the same for every
challenge, no longer one series period. An answer past the deadline is refused: no late answer, no fee. When opened,
a challenge copies its period's commitment and the one before it, and its deposit must pay its rent for the window.  
**Rationale:** The challenger picks the moment, the owner doesn't. A window of one period gave a series with an
hourly period an hour, and gave anyone who could keep its owner offline that long the prover's share. A sooner answer
is worth little to anyone, so a late fee would buy nothing, and one per late answer could be farmed with many cheap
challenges during an outage. A window that can outlast *K* periods can't rely on the series' ring, so the challenge
holds what it is judged by.  
**Alternatives rejected:** late answers within a grace, for a fee (above); the window as a term of the bond (it would
need a most as well as a least, for no need we have); reading the ring when answered (the commitment may be gone).

## PG027 — One tree format: the sum tree

**Date:** 2026-12-14  
**Status:** Accepted (Hongwei, 2026-12-14)  
**Decision:** The ledger has one tree format, the sum tree: every node carries its subtree's total, and a leaf with no
amount carries 0. What § 8 called a plain tree is a sum tree whose sums are all 0. One leaf hash, one node hash, one
path format and one depth rule (the least `d` with `2^d ≥ n`, padded on the right with a fixed empty node).  
**Rationale:** Two formats meant two hashes, two path formats and two sets of checks for programs to pick between,
for a saving of 8 bytes a node. One tree already holds a period's statements beside its balances (§ 8), so a series
can't know in advance which kind it commits; with one format it needn't. A distribution, a challenge and a service's
client each verify one kind of path.  
**Costs accepted:** a plain tree's nodes and paths are 8 bytes a level larger.  
**Alternatives rejected:** plain and sum trees as separate formats (as § 8 first said); an optional sum flagged per
tree (the same two formats behind one tag).

## PG028 — A bond counts the challenges it opened

**Date:** 2026-12-14  
**Status:** Accepted (Hongwei, 2026-12-14)  
**Decision:** A challenge is opened only through its bond (`challenge`), and a challenge account can only be made by
the bond its terms name. The bond keeps a count of the challenges it opened that are not answered; an answer lowers it
(the challenge tells its bond, which checks the caller is its own answered challenge). `release` needs the count at 0.
An unanswered challenge stays counted: the bond is slashable instead.  
**Rationale:** § 9.3 had the bond list its challenges in storage. A list needs capacity, and a full list would refuse new
challenges: an owner could fill it with challenges it answers itself, paying itself the deposits, and so block every
real one. A count has no limit and costs four bytes. Only a bond making challenges is what lets the count be trusted: a
challenge made by hand could tell the bond it was answered.  
**Alternatives rejected:** a list of open challenges in the bond (above); the bond reading every challenge account at
release (it would need the list to find them).

## PG029 — A bond's money never goes back to its owner when it ends

**Date:** 2026-12-14  
**Status:** Accepted (Hongwei, 2026-12-14)  
**Decision:** Two rules. (1) Nothing a slash moves reaches the bond's `onEnd`: the rest with no good commitment to
pay against, the rest when the distributions' rents take it all, and what rounding leaves go to the recycle account,
and the distributions a slash makes have the recycle account as `onEnd`, so what holders leave unclaimed goes there
too. (2) A bond's own `onEnd` must be the recycle account: creation is refused otherwise. So a bond's stake leaves in
one of three ways: to a prover and holders (or `payTo`) by a slash, to the owner by `release` after the delay, or to
the recycle account.  
**Rationale:** Rule 1 keeps slashed money from returning to the owner by any path, independent of rule 2. Rule 2 is
still needed: renewal ends an account that can't pay its rent and sends all its balances, `held` included, to
`onEnd`. With the owner (or any account it controls) as `onEnd`, an owner could stop paying rent and take the stake
back at the next renewal, with no release delay, before a fault is found and slashed. The release delay is what makes
a bond worth relying on, so the lapse path must not bypass it. A client could check the terms, but only clients that
check would be protected; a ledger rule protects every service's holders.  
**Costs accepted:** an owner who simply forgets the rent loses the stake. Funding a period of rent above `held` when
the bond is made avoids that.  
**Alternatives rejected:** rule 1 alone, leaving `onEnd` free for a lapsed bond (the lapse is the escape above);
refusing only the owner as `onEnd` (any account the owner controls does the same);
`payTo` restricted the same way (it names where a slash pays by the bond's own terms, which a reader judges; an owner
naming itself there is plain to see).

## PG030 — Each program owns its network parameters

**Date:** 2026-12-14  
**Status:** Accepted (Hongwei, 2026-12-14)  
**Decision:** The chain's `ProgramsConfig` keeps only what is the ledger's: the programs on and closed, call depth,
`maxPledges` and the cost table. Every other parameter belongs to one program, which defines its bytes (`u8` version,
then fields), its defaults (a new network starts with every built-in program's), its bounds (`Program::checkParams`)
and how a person reads it (`Program::describeParams`). The config carries one `{program, bytes}` entry per program; a
`T_CONFIG` is refused unless each entry passes its program's check and every program that is on and takes parameters
has one. A program reads parameters, its own or another's, from `Network::params` through the same check. A parameter
two programs use belongs to the one it describes: the answer window is the challenge's, which the bond reads.  
**Rationale:** With a field per parameter in the chain's config, every program added changed the chain's code in some
ten places (the field, its byte order, bounds, defaults, two descriptions, the program's view, the copy between them)
and the config's bytes, and the chain named concepts that are the programs'. Now a program added later brings its
parameters with it and the chain doesn't change; a program's bounds sit beside the code that relies on them. Done
before the config bytes were released, so it cost no format version.  
**Alternatives rejected:** fields in the chain's config (above); a free key–value map of numbers (no types, and bounds
that span fields, like least ≤ most, would sit outside the program).


## PG031 — A program describes itself; the tools know no program

**Date:** 2026-12-14  
**Status:** Accepted (Hongwei, 2026-12-15)  
**Decision:** Each program says how a person reads it: its name, its terms (`Program::describeTerms`), a call by method
and arguments (`describeCall`) and its state (`describeState`), as labelled lines, the way it already describes its
network parameters (PG030). `op show`, `program show` and a creation's or call's summary print those lines, and know no
program by name. An operation file of a call carries the program the creator says it calls (`program`, unsigned);
`op show` reads the call through that program and labels it "as the creator says", and `op submit` refuses the file
when the account on the chain runs another program, before anything is sent.  
**Rationale:** A signer must see what a call does before signing it, and a call's record holds only an account, a
method number and bytes: what they mean is the program's. Kept in the program, a program added later shows correctly
in every tool with no change to them, and the reading sits beside the code it describes. The `program` field is the
creator's word, so it is checked against the chain before sending and never trusted for what is signed.  
**Alternatives rejected:** a describer per program in the tools (each program added would change them); signing the
program into the call (the record's format would change, and the chain already knows the account's program).

## PG032 — The L1 smoke covers what fits in real time

**Date:** 2026-12-14  
**Status:** Accepted (Hongwei, 2026-12-15)  
**Decision:** pg4's L1 smoke runs the programs on a live chain through the operator's commands: the admin keys switch
them on by an operation file, a series commits a period's tree, a challenge is opened and answered with a path, a bond
is slashed for equivocation, and two holders claim from the distribution it makes, one from its own account and one
with the key. A missed commitment, an unanswered challenge and a release are left to the chain tests, which move time
past finality.  
**Rationale:** Those three wait for a finalized slot, and finality is at least an hour on any network
(`kMinFinalitySeconds`), longer than a smoke should run. Lowering that bound for tests would test a chain no network
runs. The chain tests run the same code with the clock moved.  
**Alternatives rejected:** a test-only finality (above); an hour-long smoke in L1.

## PG033 — No leaf is lowered without its owner

**Date:** 2026-12-14  
**Status:** Accepted (Hongwei, 2026-12-14)  
**Decision:** A statement naming a leaf also states `debited`, the leaf's total lowering so far, which only grows. A
leaf's owner (the key that rebuilds its key) lowers it by signing an authorization: the series, the leaf, `prevDebited`,
`decrease` and a `purpose`. An owned leaf's `contentHash` commits to its `debited` and to `lastAuth`, the hash of the last authorization
applied. A `holds` challenge of an owned leaf is answered by its leaf, or by a later statement naming it, only when
`debited` is at least the challenged one's, `amount + debited` (all the leaf was ever credited) is at least the
challenged one's, and, when `debited` grew, with the owner's authorization that brought it to that value. An
authorization counts only for the key it names, in that key's period (linked across periods by PG036's chain). Two
statements naming one leaf, the later with the lower `debited`, are equivocation, across periods too, the proof
carrying the salt that links the keys. A service's own
leaf (`0x80`+) has no owner the ledger knows and keeps PG020's answer. This narrows PG020's answer by a later
statement.  
**Rationale:** Under PG020 a holder could lower a balance with an entry the owner never asked for and answer any
challenge with it; with a vault ([PG035](#pg035--a-vault-holds-money-that-leaves-only-as-its-owners-ask)) that is the
one theft left (lower a leaf, credit a key the holder made, withdraw). A running total makes one authorization
answer for every debit between the challenged statement and the later one, so an answer is two signatures and a
public key, about 9 KB, however busy the leaf. The owner counts its own debits, so it signs without knowing what was
credited (no re-signing when a credit lands first), and it vouches only for its debits: a credit statement someone
else holds keeps its force, because the owner never signed a balance that leaves it out. A credit statement that
understated `debited` to make room would contradict the owner's own receipts, which is the equivocation above.  
**Costs accepted:** a credit never stated to anyone (a payer's money the holder keeps, telling neither side) is not
caught by this; [PG039](#pg039--each-owned-leaf-lists-the-credits-of-its-period) catches it. The leaf statement's
content gains 8 bytes.  
**Alternatives rejected:** the owner signing each step, the answer carrying the chain of statements (size grows with
the leaf's activity); the owner signing the previous statement's hash or balance (one signature answers too, but the
owner then vouches for a whole balance, credits it never saw included, and must sign again whenever a credit lands
first); a size cap on answers (an answer the honest holder can't give would slash it).

## PG034 — A hold leaf has two owners

**Date:** 2026-12-14  
**Status:** Accepted (Hongwei, 2026-12-14)  
**Decision:** A leaf kind `0x03`, a hold: `H(tag ‖ salt ‖ payerId ‖ payeeId ‖ u64 expirySlot)`, the amount a payer set
aside for a payee. The payee's authorization lowers it at any time (a capture). The payer's lowers it only in a period
that starts after `expirySlot` (a release), read from the series' terms and the statement's period. On a slash the
payer claims it.  
**Rationale:** A promise to pay needs money that neither side can take alone: the payer can't spend it before it
expires, the holder can't move it without one of them, and if the holder fails the money goes back to the payer, who
set it aside. The ledger can't pair two statements (a release proven by a matching credit), but it can check a
signature, so the release is the payer's; an app can sign the release when it places the hold, and a hold nobody
releases stays the payer's to claim.  
**Alternatives rejected:** a release proven by a matching credit to the payer's leaf (the ledger would have to read
two statements as one entry); a release with no signature after expiry (the holder could move it anywhere).

## PG035 — A vault holds money that leaves only as its owners ask

**Date:** 2026-12-14  
**Status:** Accepted (Hongwei, 2026-12-14)  
**Decision:** A fifth program, the vault: money held for others in `held`, linked to a series and its bond. It comes
in from anyone (`deposit`, with a reference that hides, and commits to, the Account ID of the leaf owner it is for)
and leaves only as:

- a payout to the destination a leaf's owner signed (`withdraw`, with the owner's authorization, PG033, and the debit
  statement or the committed leaf that shows it applied);
- a return of a recorded deposit to its sender;
- at a settlement or the end: refunds of deposits no good tree has, the payouts the last good (or final) commitment
  covers, then distributions over it.

A payout is paid only once a commitment covering its debit has stood the bond's `checkWindow`, the series stands
`current` (or `closed`), and no timely challenge is open against that commitment's period or an earlier one; due
payouts are paid in any order, with no per-period cap (PG037). A series with a vault
commits only when its total is at most the vault's `held` less the payouts its commitment covers. A deposit record
stays until the first period that can count it has stood the check window and no return of it is pending, and a
`credited` challenge holds the holder to listing it in its owner's leaf
([PG039](#pg039--each-owned-leaf-lists-the-credits-of-its-period)). An authorization pays once: its period is pinned by its key, and its record stays until that
period leaves the series' ring. A payout the ledger can't pay stays owed and its owner re-points it. No method pays
the owner; `onEnd` is the recycle account.  
**Rationale:** Cover proves a holder has the money; a holder could still move it between commitments, and on a fault
the holders of the leaves got the bond, not their money. In a vault the money can't leave except as its owners sign,
in public and after a delay, and a fault returns the money itself. The delay is the check window, from the
commitment that shows a debit, since that is when its owner can see it, and with PG038 it is also what makes a paid
payout final. A payout is held only by what could undo it, a timely challenge against its covering period or an
earlier one, so its wait is bounded (about the check window, an answer window and the finality lag) whatever anyone
opens, and a holder can't stall withdrawals by challenging itself. Deposits commit to their owner and can't be erased before they are
final, so a deposit the holder neither credits nor returns is provable, and every deposit a settlement rolls back can
be refunded.  
**Costs accepted:** a withdrawal waits at least the check window after the next commitment, and pauses while a
timely challenge on its period or an earlier one is open (the vault keeps the lowest period open challenges target,
clamped to the commitments still young enough to have one open, so overlapping challenges hold no payout past the
bound); an owner who doesn't check a commitment within the window can lose to a forged debit (PG038);
a full deposit ring refuses deposits until records are final (the holder prices it by its least deposit); an id
ended and taken anew before a payout is paid pays the new holder of the id; a new account needs an opening statement
to challenge with.  
**Alternatives rejected:** a bond as large as what is held (the same safety, but the holder locks its own money equal
to everything it holds); pledged cover alone (PG021: a fault is caught, the money is gone); a freeze only after a
challenge goes unanswered for hours (a payout could be paid in that time and then undone); no payout while any
challenge is open (a holder challenging itself through another account could stall every payout with no fault); an expiry signed into
each payout (pinning the debit's period does the same with no field); a cancelled payout credited back by the holder
(another credit it could withhold); a leaf proof by `debited` alone (a later or idle leaf would prove an old
authorization again).

## PG036 — A balance is held to in every later period

**Date:** 2026-12-14  
**Status:** Accepted (Hongwei, 2026-12-14)  
**Decision:** An owned leaf's salt changes each period by a chain, `salt_{p+1} = H("pp-ledger/salt/v1" ‖ salt_p)`. A
`holds` challenge of an owned leaf may name a **target** period later than its statement's, still in the series'
ring, with the statement's salt and the owner's ids (for a hold, both parties' and the expiry). The ledger derives the
leaf's key for the target, and the holder answers with that leaf and its path, or with a later statement naming the
leaf's key for its own period, by PG033's test: one in the target period, or an earlier one with `amount` 0 (an
emptied account needn't keep a leaf). The challenge's period is the target: an unanswered one is slashed
with the commitment before the target as the last good one (PG038). So an owner
targets the first period whose leaf it can't verify: a later target's last good commitment would already hold the
drop.  
**Rationale:** Salts change each period so leaves don't link across commitments, and a challenge is judged in its
statement's period. So an account with no entry in a period had nothing to challenge that period's tree with: a
holder could lower a dormant balance in a new period, and the owner's check would show the drop without a statement
to prove it. A chain lets one revealed salt prove the keys of every later period and none of the earlier ones, so a
dispute links an account's leaves only from the statement on, and only when its owner chooses to challenge. A
holder that breaks the chain can't answer, so the chain needs no other enforcement.  
**Costs accepted:** a dispute publicly links the challenger's leaves from its statement's period on; an app that
wants them unlinked again re-keys, its owner authorizing a move of the whole balance to a leaf on a fresh salt (with
its next signed entry, say). The old chain then ends in a statement of 0, which answers any later challenge of it; a
fresh salt with no such move would leave statements already given out on the old chain (a payer's credit receipt,
say) unanswerable. A holder must keep the chain for
every owned leaf. A target that has left the series' ring can't be reached, so an owner checks at least once within
the ring's span (*K* periods); to be made whole, rather than paid from the bond, within the check window (PG038).  
Amended by [PG041](#pg041--a-leafs-salt-comes-from-a-chain-state-only-its-owner-reveals): the chain runs
on a state, and a leaf's salt is derived from it.  
**Alternatives rejected:** a carry-over statement to every account each period (a signature per account per period,
and a holder can simply not issue it); salts from a per-account seed, `H(seed ‖ p)` (one reveal links every period,
earlier ones included); one salt for all periods (every leaf linked always).

## PG037 — A vault's payouts have no per-period cap

**Date:** 2026-12-14  
**Status:** Accepted (Hongwei, 2026-12-14: a per-period cap was considered and dropped)  
**Amended:** 2026-12-20 (PG044): a late challenge pays only its prover's share, so "less what a late
challenge pays" is that share.  
**Decision:** A vault pays every due payout, in any order, with no limit on what one period pays out. The bond's
`held` bounds the slash, not the vault's withdrawals.  
**Rationale:** The aim was to stop a holder moving balances to its own leaf and withdrawing them. For owners who check,
PG033 (no leaf lowered without its owner), the check window and a settlement on a commitment that stood it (PG038)
already stop that. For owners who don't check, a cap only slows the holder: a slash pays out over the stood tree
uncapped, and with no deep rollback the time a cap buys recovers nothing. Its cost was slow exits in a run, the
moment owners most need to leave. With no cap no paying order is needed either: the series' cover keeps every
covered payout's money in the vault, so no payout waits on another.  
**Costs accepted:** an owner who doesn't check a commitment within the window can lose a forged withdrawal in full,
less what a late challenge pays from the bond (PG038); protecting such owners is a watcher's job (the follow-up).  
**Alternatives rejected:** withdrawals paid in one series period capped at the bond's `held` less the prover's share,
paid in the order of their debits' sequence, with one above the cap refused (slows exits in a run, and bounds a
theft from owners who don't check only in time, which recovers nothing); a cap by slot window (the same, on a
second clock).

## PG038 — A slash settles on a commitment its owners had time to check

**Date:** 2026-12-14  
**Status:** Accepted (Hongwei, 2026-12-14; bounded rollback and the challenger's share his decisions)  
**Amended:** 2026-12-20 (PG044): a late challenge, unanswered, still slashes and pays its prover's share;
the set-aside of a `holds` challenge's lost credits is dropped.  
**Decision:** A bond's terms gain `checkWindow` (at least a network minimum): how long the holders of its series'
leaves have to check a commitment. A challenge is timely when opened within `checkWindow` of the commitment it holds
the holder to. A slash, for any fault, pays the prover's share at once (at most a network maximum) and marks the bond
slashed; the rest waits for `settle`, which anyone calls once every kept commitment has stood `checkWindow` and every
timely challenge is answered or past its deadline, the holder still able to answer meanwhile. The prover's share of
an unanswered challenge goes to the account that opened the challenge the slash names, whoever calls `slash`; other
unanswered challenges get their deposits back. For a missed commitment or equivocation it goes to the caller, who
brings the proof. The last good
commitment is the newest with no timely challenge left unanswered against its period or an earlier one; `settle`
drains the vault and makes the distributions from it. A late challenge, unanswered, slashes and is paid from the bond
alone, its prover's share (to its opener, if it is the challenge the slash names) and, for `holds` of an owned leaf,
the credits the leaf lost (the statement's `amount + debited` less the leaf's in the last good commitment, shown
present there by the challenger; an absent leaf proves nothing, since an emptied account needn't keep one), set
aside at `settle` for the Account ID the challenge opens the leaf's key to and claimed as a claimable leaf is (from
a ledger account holding that key, or with the key and a destination), but never moves the last good commitment
back. This
amends the slash for every bond.  
**Rationale:** The last good commitment decides who gets all the money, so it must be one its owners had time to
check. Taken as the newest when the fault is proven, a holder could commit a tree moving balances to its own leaves
and at once prove its own equivocation, or stop, and be paid out over a tree nobody had checked; that also handed a
plain bond back through the holder's own leaves, past PG029. Waiting for every kept commitment's window lets a timely
challenge move the base back; bounding the move by the window makes payments older than it final, so nothing a
vault paid is claimed again and no deposit is lost to a deep rollback. Credits lost are checkable from the leaf
alone; debits are not once the holder is gone (the owner could keep back its own last authorization), so a late
challenge gets no more. The ledger keeps only what checking needs: anyone holding the evidence can challenge, the
evidence (a signed statement, a salt and ids) can be handed over without keys, and the reward reaches the challenger;
the checking itself is left to whoever is paid or moved to do it, with no watcher program, registry or stake
(Hongwei, 2026-12-14). Paying the caller would let anyone wait for a challenge's deadline and take the reward for
the challenger's work. Lost credits go to the leaf's owner, not the opener, as they are the owner's money: a
watcher's pay is the prover's share.  
**Costs accepted:** distributions wait the check window after a slash; an owner absent longer than the window
recovers only what a late challenge pays, from the bond, and a forged debit then only its prover's share (a watcher
that checks for absent owners is the follow-up); the prover's share is capped for every bond.  
**Alternatives rejected:** the newest commitment as the base (above); deep rollback, any challenge in the series'
ring moving the base back (it undoes everyone's last *K* periods, claims paid withdrawals twice and loses deposits
whose records are gone); a late challenge paid pro rata from the vault (an unanswered challenge against a dead holder
proves no loss, and the others would pay for it); paying the prover's share only at settlement, without a maximum (a
holder naming a full share and slashing itself still gets its stake back).

## PG039 — Each owned leaf lists the credits of its period

**Date:** 2026-12-14  
**Status:** Accepted (Hongwei, 2026-12-15)  
**Amended:** 2026-12-20 (PG044): a leaf breaking the sum rule or the floor is still a fault that slashes;
its shortfall, late, is no longer set aside.  
**Decision:** An owned leaf's content gains `creditedBefore` (its `amount + debited` before the period's credits),
`creditsRoot`, a sum tree in the one tree format (PG027) of the credits it took in the period, each keyed by a credit
id with its amount: a payer's authorization (`0x01 ‖ H(authorization)`), a vault's deposit (`0x02` and the deposit's
number), or the service's own (`0x80`+). The list's total is derived, never stated: any path in the list, or its
root opened one level, gives it, as the tree's node hashes commit to their sums. `amount + debited` is
`creditedBefore` plus that total (the sum rule), and `creditedBefore` is at least the leaf's `amount + debited` in any
earlier period (the floor). Both are part of the owner's test of a `holds` answer (the floor against the challenged
statement, when its period is earlier than the leaf's), so a timely challenge moves the base back past a leaf
breaking them; and a leaf breaking them is a fault by itself, proven by its path, or by two paths the chain links,
like equivocation, whose shortfall, late, is set aside for the owner as a late `holds` challenge's lost credits are. A payer moving money to another owned
leaf signs a credit purpose, `H("pp-ledger/credit/v1" ‖ u8 kind ‖ ids ‖ u64 credited ‖ Bytes32 nonce)`, naming the
payee's Account ID (kind `0x02`, any claimable leaf of it) or a hold's ids (kind `0x03`), and the amount the payee
gains. A new challenge kind, `credited`, carries one such authorization, its proof of being applied (PG040's debit
statement, or the payer's committed leaf with it as `lastAuth`), the purpose's opening, and the payee's consent (its
key's signature over the credit id, for a hold either party's, or a delegate's under a delegation that key signed
for this series until an expiry slot); the holder answers with an
owned leaf of the named ids in the debit's period, its salt, and the credit's path in its list. A deposit is the same
challenge: the vault's record, its reference's opening and the owner's consent, answered by a claimable leaf of that
Account ID listing it, with at least the record's amount left (less returns queued or paid),
in any period from the deposit's through the first that starts after it is final (the deadline, not the only place: a
holder may credit a deposit as soon as it trusts it). The holder's fee, the rest of `decrease`, is listed by the same
id where it lands in an owned leaf. A `credited` challenge is timely, settles and pays as any other
(PG038); late and unanswered, it gets its prover's share only. Captures, releases and moves to a fresh salt are credits. This amends PG033
(the credit it left open), PG035 (a deposit is checked by its own challenge, not by naming it in `holds`) and the
owned leaf's content.  
**Rationale:** PG033 holds the holder to the debits an owner signs; the money those debits move went nowhere the
ledger could check, and a deposit was checked only against a lifetime total, which another credit the owner hasn't
heard of can mask (a holder withholds *X* and credits *Y* ≥ *X*). Checking a credit by its id can't be masked, and
answering with one path keeps the answer small however busy the leaf: accounting for a whole period's rise, in the
answer or the challenge, would run to megabytes for a merchant, and an answer an honest holder can't give is a slash
(PG033's alternatives). The consent keeps the answer, which shows the payee's leaf and balance, the payee's to ask for: a payer of one
unit or a depositor can't make the holder publish a merchant's balance, and a watcher the payee consents to still
needs no key. Per-credit consent would need the payee's key online for each credit, and the credits that arrive while
it is away are the ones a watcher exists for; a delegation, bounded by its series, its use and its expiry, hands that
consent over without the key, and expiring needs no revoke. `creditedBefore` makes the list's total checkable from one leaf, and its floor across
periods closes the one way left to hide a listed credit (lowering what came before); a leaf absent in a period breaks
nothing, as `creditedBefore` is compared with any earlier one. Both rules sit in the owner's test as well: as
faults alone, a slash could settle on the very commitment short by the hidden credit, while in the test a timely
`holds` challenge moves the base back past it, and forces out a faulty leaf's path the holder keeps to itself. A late
`credited` challenge gets only its share, as a late `holds` challenge gets no more than it shows (PG038): unanswered
against a gone holder it proves no loss, and the payee can't show the credit absent, as any leaf of its id may hold
it. Naming the payee's Account ID rather than a leaf needs no
invoice or published code and survives a move to a fresh salt: any claimable leaf of that key is the payee's, as only
the payee's key lowers it, and the answer's salt is all the payee needs to claim or withdraw from it. A hold is named
by all its ids, since a hold of a payee's id can be its payer's after expiry. The purpose names what is credited, so
the holder's fee is explicit. Who checks is left to whoever is paid or moved to: a payee checks its own list from a note (the authorization's hash,
the amount, the nonce), so the payer's receipt, which shows its balance, leaves it only for a dispute, and the evidence
carries no key.  
**Costs accepted:** an owned leaf's content gains 40 bytes, and a `holds` answer by a leaf the root's opening (up to 80 bytes); the holder keeps a list per leaf per
period it credits; a dispute shows the payer's and payee's salts and that one payment's link; a challenge carries two
signatures and a public key (about 9 KB); a payer waits for each receipt, or for a commitment showing its last debit,
before signing the next, else a debit that isn't its period's last and has no receipt can't be traced to its payee;
the service's own credits (`0x80`+) are listed but checked only by their sum; a credit withheld from a payee who
doesn't check within the window is lost to it, the challenge paying only its share; a payer can't challenge without
the payee's consent (its receipt already shows it paid).  
**Alternatives rejected:** consent only per credit (a payee away can't sign, and its credits lapse past the window);
a delegation with no expiry (it would need a revoke the ledger keeps); a `credited` challenge open to anyone holding the receipt (a payer of one unit, or a
depositor, could read the payee's balance and link its later leaves); a late `credited` challenge setting aside the
named amount (every payee of a gone holder could claim each credit of the ring again from the bond); the sum rule and
floor as faults only (the base could be the short commitment); the list's total stated in the leaf (a stated total could leave a listed credit out, and would need its own
check against the tree); the payee's lifetime total, with the challenge naming its receipts (masked, as above, and a
busy payee must name nearly all of them); the answer accounting for the whole rise since a statement (megabytes for a
busy leaf); the purpose pinning one payee leaf through a code the payee publishes (an invoice or address to keep, and a
link to carry across a move to a fresh salt, for nothing the Account ID doesn't give); a running hash of credit ids in
the leaf (an answer must reveal the whole period's chain); `amount + debited` compared only with the previous
period's (a leaf absent in that period would break the chain).

## PG040 — A debit statement names the authorization it applied

**Date:** 2026-12-14  
**Status:** Accepted (Hongwei, 2026-12-15)  
**Decision:** A leaf statement's content gains `lastAuth`, the hash of the owner's authorization it applies (zeros
for none, and for a service's own leaf). Where a debit statement proves an authorization was applied (`withdraw`, a
`credited` challenge), its `lastAuth` must be that authorization's hash. This amends PG033's statement and PG035's
`withdraw`.  
**Rationale:** An owner can sign two authorizations with the same `prevDebited` and `decrease` and different purposes.
Matched by the numbers alone, a debit statement for the one the holder applied would prove the other too: the owner
could withdraw through the vault with the second while the first's payee was credited, and the series' cover would
then fail at its next commitment, or a payee of the second could hold an honest holder to a credit it never owed.
Naming the authorization binds the statement to the one applied, as a committed leaf's `lastAuth` already does.  
**Costs accepted:** a leaf statement's content gains 32 bytes.  
**Alternatives rejected:** refusing a second authorization with the same `prevDebited` (the ledger sees authorizations
only when they are used, and never the one applied off-ledger).

## PG041 — A leaf's salt comes from a chain state only its owner reveals

**Date:** 2026-12-14  
**Status:** Accepted (Hongwei, 2026-12-15)  
**Decision:** An owned leaf's chain (PG036) runs on a state: `state_{p+1} = H("pp-ledger/salt-state/v1" ‖ state_p)`,
and its salt in period *p* is `H("pp-ledger/salt/v1" ‖ state_p)`. A salt opens that period's leaf only. Claims,
`withdraw` proofs and answers (`holds`, `credited`) reveal salts; a carry challenge (a `holds` with a target), a
cross-period equivocation proof and a floor fault (PG039) reveal a state, which links the leaf's keys from its
period on. This amends PG036.  
**Rationale:** Under PG036 a salt was also the next period's seed, so every revealed salt linked the leaf's later
keys: a claim, an owner's own withdrawal or a `credited` answer would publish the account's future leaves. With a
state behind the salt, only an act that needs the link reveals it, and the carry challenge, its main use, is the
owner's choice, as before.  
**Costs accepted:** one more hash per period per leaf; the owner keeps a state where it kept a salt.  
**Alternatives rejected:** PG036's single chain (every salt reveal links forward); a fresh unlinked salt each period
(no carry challenge, PG036's reason).


## PG042 — A bond's owner can't make its slash fail

**Date:** 2026-12-19  
**Status:** Accepted (Hongwei, 2026-12-20)  
**Decision:** Two rules. (1) A tree is split over at most 10 levels (`distribution::Params::MAX_SHARD_LEVELS`): a
slash carries at most 2¹⁰ shard nodes, and a series that names a bond commits no tree deeper than the distribution's
shard depth plus 10 (depth 30 at the default shard of 2²⁰ leaves, which is also what counts where a network sets no
distribution parameters). A series with no bond keeps the tree format's own limit, 63. (2) When a slash's rest is owed
to `payTo` and that account is no longer there, the rest goes to the recycle account.  
**Rationale:** A slash is all or nothing, so whatever makes its last step fail makes the bond unslashable, and both of
these were the owner's to arrange. The owner states a commitment's `depth` and nothing in a root contradicts it. As
built, `commit` took any depth up to 63, while a slash over it must carry every node at the shard level: past a
4 MiB block from 17 levels (2¹⁷ nodes of 40 bytes), and refused outright past 20. An owner who committed such a tree
could sign two contents for one sequence and never be slashed for it, then make a final commitment and release the
stake after the delay. A `payTo` is checked for its range only, and a transfer to a missing account fails: an owner
naming an account it lets end got the same result. Ten levels is the scope PG016 already states (on-demand splitting
"unneeded below about 2³⁰ leaves"): a billion leaves, 954 shards, 40 KiB of nodes in one call. The depth is refused at
the commitment, where an honest owner learns of it at once and nobody else is hurt; the payee is settled at the
slash, the only moment it matters.  
**Costs accepted:** a series with a bond holds at most 2^(shard depth + 10) leaves until on-demand splitting is built
(PG016). A config that lowers `shardLeaves` leaves a commitment kept deeper than the new limit unsplittable until it
leaves the ring: the genesis quorum's change to weigh. Not solved here: an owner can still commit a tree with a leaf
in each of 1024 shards, so that a small stake goes to the distributions' rents and is recycled (PG029); the owner
loses the stake either way, but the holders get nothing.  
**Alternatives rejected:** a slash that recycles the rest when the tree is too deep (the owner loses the stake, but
so do the holders, where refusing the commitment costs them nothing); on-demand splitting now (the full answer past
2³⁰ leaves, and a larger change than the gap needs, PG010); the limit as a network parameter (a new version of the
distribution's parameters for a number nobody needs to tune); the same limit for every series (one that only anchors
is never split); refusing a bond whose `payTo` is missing at creation (the account can end later).

## PG043 — A set-aside is proven against the base once it can no longer move

**Date:** 2026-12-20  
**Status:** Superseded by [PG044](#pg044--lost-credits-found-after-the-check-window-are-not-paid) (Hongwei, 2026-12-20); accepted the same day  
**Decision:** What a late item sets aside for an owner (an unanswered late `holds` challenge's lost credits, a late
leaf fault's shortfall, [PG039](#pg039--each-owned-leaf-lists-the-credits-of-its-period)) is proven against the last
good commitment `settle` pays over, and only once nothing can move it. Five rules. (1) **The base fixes itself at a
slot**: the later of the newest kept commitment's slot plus `checkWindowSlots` and the latest deadline of any timely
challenge the bond opened, which the bond keeps (one `u64` in its state, raised as each timely challenge opens). No
commitment enters after a slash (a series commits only while its bond is open), no timely challenge can open after
that slot and none is answered late, so from then on the base is what the bond's own state gives (`badPeriod` and
`beforeBad`, as [PG038](#pg038--a-slash-settles-on-a-commitment-its-owners-had-time-to-check) built them); a proof or
`settle` is refused while a timely challenge is still counted open. The windows below run from the fix slot, not from
when the last timely challenge is closed; that is safe because anyone, the prover included, may close a past-deadline
one, so a slow closer can't starve the proving window. (2)
**Proving**: from that slot, anyone proves a set-aside for an unanswered late challenge or a proven late leaf fault
against the base, in a new bond method. The bond keeps one record per owned leaf chain (the owner's Account ID and the
leaf's ids), the largest amount proven for it: two late items on one chain show one loss, not two. (3) **Challenges
end at the fix**: a challenge through the bond is refused from that slot on. (4) **The window**: a late leaf fault
presented before the fix is recorded then (its owned leaf chain, without an amount, which needs the base), so it counts
as a late item. `settle` may run at that slot when the bond has no unanswered late challenge and no late leaf fault
recorded; otherwise once two of the
challenge's answer windows have passed since it, so every late challenge opened before the fix has a whole answer
window after its deadline to be proven. No new parameter. (5) **Paying**: `settle` pays the set-asides first, from
what the bond still holds (the prover's shares went at the slash), and only the rest goes to `payTo` or the
distributions. When the set-asides add up to more than that, each is scaled by the same fraction (rounded down, what
rounding leaves recycled). Each is claimed as a claimable leaf is, and what is unclaimed when the bond ends is
recycled. With a vault, the vault's order at `settle` is unchanged.  
**Rationale:** A set-aside is what the distribution will not pay the owner, so its base can only be the commitment the
distribution is built over; a proof against an earlier newest kept commitment can be wrong either way. That base is
fixed by a time the bond can compute, like everything else here that is read rather than stored, so there is no
"settling" state and no first call anyone must make before owners can prove. The window makes every proof known
before anything is paid, so the first provers can't take all of a bond too small for them.  
**Costs accepted:** a late challenge costs only a deposit it gets back, so anyone can make a settlement wait two
answer windows; the wait is bounded, and stated here. A late item nobody proves before `settle` loses its set-aside.
One more `u64` in the bond's state (its format is pg5's and unreleased).  
**Alternatives rejected:** `settle` in two calls, the first fixing the base and opening the window (right, but one
more state and a call somebody must make; kept if the bond ever can't compute the slot); the settler bringing every
proof (the caller picks what to leave out, and requiring all of them lets one unprovable item block the payout);
proving at each challenge's deadline and again at `settle` (two proofs for one amount); paying proofs as they come
(first come takes all); the sum of an owner's set-asides (counts one loss twice); a separate window parameter (the
answer window already bounds what must fit in it).

## PG044 — Lost credits found after the check window are not paid

**Date:** 2026-12-20  
**Status:** Accepted (Hongwei, 2026-12-20)  
**Decision:** No late set-aside. A late challenge left unanswered, and a leaf breaking the sum rule or the floor
proven after the check window, still slash the bond and pay the prover's share (to the challenge's opener, or to the
caller), as [PG038](#pg038--a-slash-settles-on-a-commitment-its-owners-had-time-to-check) has it; nothing more is
paid for them. Lost credits found after the window are not paid by the ledger: the window is the protection, and an
owner still takes its base leaf's share of everything a slash distributes. `settle` keeps PG038's condition as built
(every kept commitment has stood the window, no timely challenge is open). This removes the set-aside from PG038 and
PG039 and supersedes [PG043](#pg043--a-set-aside-is-proven-against-the-base-once-it-can-no-longer-move).  
**Rationale:** A late claim's only evidence is the bond owner's own signature or the owner's own tree. The owner can
sign a statement of any amount for an accomplice's owned leaf, or plant a chain with a shortfall of any size, and let
the challenge go unanswered; the ledger can't tell that from a real lost credit. So whatever pool late claims are
paid from, a slashed owner takes it back through the accomplice, ahead of the holders who checked in time: paid
first, it beats the distributions; paid only from what is left above the base's total, it is still the stake (with
a vault, the holders' leaves are the vault's to pay, and all the bond distributes is stake), and the real late
claimants scale to nothing. That is the stake going back to its owner past
[PG029](#pg029--a-bonds-money-never-goes-back-to-its-owner-when-it-ends), the path PG038 itself refuses. In the
timely path a fabricated statement gains nothing beyond the committed tree, which cover already limits. Without
set-asides, PG029 holds with no exception, and the proving method, its records, the wait for them and the claim
order they needed are not built.  
**Costs accepted:** an owner who doesn't check within the window loses what a fault took from its leaf, beyond its
share of the slash; a watcher that checks for absent owners stays the follow-up (PG038).  
**Alternatives rejected:** set-asides paid first (PG043: the owner takes the stake back); paid from what is left
above the base's total (the same, as that is the stake); a late pool capped by a bond term under a network maximum
(bounded, but the owner can always take that share back, so it protects only against a service at fault that doesn't
bother).

## PG045 — A bond answers only for a series of its own owner

**Date:** 2026-12-20  
**Status:** Accepted (Hongwei, 2026-12-21)  
**Decision:** A bond reads the series its terms name only when that series' terms state the bond's `owner` as their
own; otherwise `slash`, `challenge` and `release` are refused, as they are when the series names another bond. A
series reads its bond (on every commitment) only when the bond's `owner` is the series'. The two are made in
this order: the series, then the bond that names it, and `program bond create` refuses a bond whose series
isn't there, doesn't name it or isn't the signer's.  
**Rationale:** The series and the bond name each other by account id, and that was the only link either checked. An
account id is its creator's choice, and it is free again once its account ends
([PG021](#pg021--cover-is-pledged-by-the-accounts-that-give-it) says the same of a pledge). So the id a bond names
could hold a series somebody else made: before the owner made its own, since a bond's creation checks the id's range
and not what is there, or after the owner's series ended for its rent. That series names the bond back, and whoever
commits to it chooses what the bond is slashed for and paid out over: it commits a tree of one leaf, its own, lets
the next period go by, and slashes for the miss. As built, a stake of 10 000 at a 10 % share went 1 000 to the
stranger as prover and 8 997 into a distribution over the stranger's root, and the owner could do nothing, since
only the stranger's series could make the final commitment a release needs. A series is made by its owner
(`checkCreate`), so its `owner` can't be another's: equal owners mean the bond's owner made the series.
[PG038](#pg038--a-slash-settles-on-a-commitment-its-owners-had-time-to-check) caps the prover's share, but the rest
would still follow the stranger's commitments. The same holds the other way: a bond somebody else made at the id a
series names would give that series cover its owner never staked.  
**Costs accepted:** A stranger can still take the id first. The bond then answers for nothing: it is neither slashed
nor released, and its stake is recycled when it ends
([PG029](#pg029--a-bonds-money-never-goes-back-to-its-owner-when-it-ends)). The stranger gains nothing and pays for
an account; an owner avoids it by making the series first, as the L1 smoke does (a stranger who then takes the
bond's id only makes the bond's creation fail, with nothing staked yet). Not solved here: (1) a bond is still
accepted when no series is at the id, because `checkCreate` reads no account (`Creation` carries none); (2) an owner
whose series ended can make a new, empty one at the id, and the bond answers for it, its old commitments gone: the
bond's terms would have to bind the series' terms, a change of the bond's format; (3) a bond whose series is
gone can't be slashed for equivocation or a miss.  
**Alternatives rejected:** the bond's terms carrying a hash of the series' terms now (closes (2) too, but changes the
bond's format; decide it with (1), before any network switches programs on); `checkCreate` reading accounts, to refuse a bond with no series (the
host's surface at creation, wider than this gap needs, PG010; worth deciding with (2)); the series checking at its
creation that the bond is its owner's (the bond isn't there yet); ids derived from their creator (closes every case
of an id taken first, and changes a transaction that is built).

## PG046 — A bond is bound to its series' terms, and its series lives through every window

**Date:** 2026-12-21  
**Status:** Accepted (Hongwei, 2026-12-21)  
**Decision:** Four changes, closing what [PG045](#pg045--a-bond-answers-only-for-a-series-of-its-own-owner) left
open.

1. **The series comes first, and the ledger says so.** A bond's creation reads the account at `series`. It is refused
   unless that account is a series whose `owner` is the bond's, whose terms name the bond's id, and whose terms hash to
   the bond's new term `seriesTerms` (`H("pp-ledger/series-terms/v1" ‖ terms)`, 32 bytes). A program's creation check
   gains a read of accounts, the one a call has: the state as of the transaction, nothing written.
2. **The bond answers only for those terms.** Every read of the series through the bond also checks the hash.
3. **A series with a bond lives through every window that may need it.** A commitment of period `n`, and the bond's
   creation (as for `n = −1`), is refused unless the series' rent is paid through the end of period `n + 1`'s grace,
   plus the network's finality bound, plus the bond's `checkWindow`; a final commitment, through its own slot plus
   the `checkWindow`. Nothing but rent leaves a series' balance, so what a commitment found stays. Paid through is read as a lower bound: renewals
   are at least `renewalSeconds` apart, so a series holding `k` renewals' rent (`rentOf`) lives at least
   `k × renewalSeconds` from now. Programs learn the finality bound (`finalitySeconds`) beside `renewalSeconds`.
4. **A slash copies what `settle` needs.** At its slash the bond copies the series' newest kept commitment into its
   state (`u8 has ‖ Kept`, 74 bytes). `settle` then reads no series. The check window runs from the copy's slot, and
   `settle` pays over the copy, or over `beforeBad`
   ([PG038](#pg038--a-slash-settles-on-a-commitment-its-owners-had-time-to-check)), which a timely challenge already
   copied from its own. A first slash for an unanswered challenge reads no series otherwise; if the series is gone by
   then (an answer window longer than a period, or a late challenge, after nobody took the miss), the copy is empty
   and the slash still goes through, its share to the challenger. A timely one then pays over `beforeBad` (by (3),
   every window has passed before the series can be gone); a late one leaves no base, and the rest is recycled.

**Rationale:** PG045 left three gaps:
- A bond could be made before its series, and a stranger who took the series' id left it answering for nothing.
- An owner whose series ended could make it again at the id, empty, then give it a final commitment and release the
  stake past every fault of the old one.
- A series gone after a slash took the holders' payout with it, since `settle` read the series, and the stake was
  recycled instead ([PG029](#pg029--a-bonds-money-never-goes-back-to-its-owner-when-it-ends)).

How each change answers them:
- (1) closes the first in the ledger, not only in pp-client.
- (2) closes the second. A series made again after its start slot has other terms, since a start slot is never
  before its series' creation. Made again no later than its old start slot, it can have the same terms. That is
  harmless: nothing commits before the start slot, so nothing was lost, and the same keys and domain still answer.
- (4) closes the third, and is small. The ring is frozen at the slash, since a series commits only while its bond is
  open. `settle` needs only its newest entry and the one `beforeBad` already holds, so one commitment is copied, not
  the ring.
- (3) is what makes (4) safe. Without it, an owner who funds the series to end at a known renewal could commit a tree
  of its own leaves just before it, slash itself at once and let the series end. Opening a challenge reads the
  series, so nobody could challenge the tree, and `settle` would pay the stake over it once the window passed: PG038's
  own hole, and with a vault, the holders' money too.

The bound in (3) is exact for what reads a series:
- Opening a challenge reads it. An open challenge carries its own copy, and its slash and `settle` read no series.
- A slash for equivocation or a miss reads it.

So the newest commitment's check window is covered, since its slot is before its period's grace end. A miss of
period `n + 1` stays slashable for a whole check window once it is final. A service that simply stops leaves that
miss, with time and the prover's share for anyone to take it. A creation that reads is safe for nodes that hold only
some accounts: a node warming up applies a creation as its record says and runs no check.  For pg6, by the same rule: after
its bond's slash or release, a vault reads no series. So `pay` after a drain reads no series, every window having
passed. `drain` takes `lastSequence` and height from the copy or `beforeBad`. `withdraw` is refused between the slash
and the drain, as `deposit` is. `close` needs the series until the release delay has passed, so a final commitment's
bound reaches that far with a vault, or `release` closes the vault.  
**Costs accepted:**
- The bond's terms grow by 32 bytes and its state by 74 (capacity 113 to 187), beside its terms' ML-DSA keys of
  1 952 bytes each. The formats change in place, as no network has a program on.
- The creation check's surface widens by one read ([PG010](#pg010--no-wider-than-the-first-programs-need)).
- A series with a bond must keep its rent ahead. Where `renewalSeconds` is longer than the bound, that is one
  renewal's rent always held. An owner who lets it run low has its commitments refused, and misses unless it funds
  the series within the grace.
- The lower bound holds while renewals can't come early and the rent doesn't rise. A rent raised by a config change
  shortens how long a series' balance lasts (anyone may fund it); that is the genesis quorum's to weigh, as PG042
  says of `shardLeaves`.
- A series gone before any slash, with its rent kept as (3) asks, has had every window run out. What it leaves
  unslashed is a fault found later still: its holders lose what that fault took, and with a vault that is their
  money, not only a share of the stake.

**Alternatives rejected:**
- Copying the whole ring at the slash: up to `maxKept` × 73 bytes, 2.2 KB by default, of which `settle` reads one
  entry.
- `settle` using the copy only when it had already stood its window at the slash, and reading the series otherwise:
  safe, but a series gone after a slash on a recent commitment still takes the payout with it.
- Binding the bond to the series' creation slot or block: not in what a program reads.
- The hash without the creation read: a bond made first still answers for nothing.
- Ids derived from their creator: closes every case of an id taken first, and changes a transaction that is built.
- Proving an equivocation of two statements against a gone series from its terms' bytes: a path for a case (3) now
  keeps from arising.

## PG047 — The vault joins the series and the bond as built, and § 9.6 is amended

**Date:** 2026-12-21  
**Status:** Accepted (Hongwei, 2026-12-21)  
**Decision:** How the vault ([PG035](#pg035--a-vault-holds-money-that-leaves-only-as-its-owners-ask)) fits the series
and bond as [PG045](#pg045--a-bond-answers-only-for-a-series-of-its-own-owner) and
[PG046](#pg046--a-bond-is-bound-to-its-series-terms-and-its-series-lives-through-every-window) left them (1–6, 9), and two
amendments to PG035's design in [§ 9.6](../../docs/contracts/PROGRAMS.md#96-vault) (7, 8).

1. **The series and the bond both name the vault.** The series' terms gain `vault` (0 for none). With one, the series
   has a bond and no cover ratio: the vault is its cover. The bond's terms gain `vault` too, and its creation refuses
   one that isn't the series'. So the bond finds its vault without reading the series, which it doesn't after a slash.
2. **The stake goes last: series, then vault, then bond.** The vault's creation reads the series and refuses unless it
   is its owner's, names this vault, and hashes to the vault's `seriesTerms` (checked on every read, as the bond's).
   The bond's creation reads the series and the vault, and with a vault refuses unless the vault names the series and
   the bond and is its owner's, and the bond slashes for all three faults and pays its rest into distributions. The
   series commits only once its bond and vault are there and name it; the vault takes no deposit until its bond is
   there and names it. An id a stranger takes first costs the owner a remade account, never a stake.
3. **The vault reads its bond instead of being told.** The bond keeps, exactly, how many timely challenges are open
   against each period (8 below), and the vault reads it at `pay`. No call from the bond to the vault as a challenge
   opens or ends.
4. **Between the slash and the drain the vault moves nothing.** It reads its bond's status: once the bond is slashed,
   `deposit`, `withdraw`, `return` and `pay` are refused until the bond's `settle` drains it. After the drain, `pay`
   and `refund` read no series: every window has passed.
5. **A bonded series lives through its release.** A final commitment's bound becomes its slot plus the bond's release
   delay plus its `checkWindow`, so `release` and the vault's `close` find the series, with a check window left to call
   `close` in. `release` is refused while the bond's vault is neither drained nor closed: the owner's stake waits on
   the holders' money having gone out, and `close` stays anyone's, so the holders wait on nobody.
6. **Everything a series with a bond needs stays alive.** Each commitment, and the bond's creation (made last, so the
   one that knows the check window), needs the rent of the series, its bond and its vault paid through the bound, each
   from its balance above `held`.
   At its slash the bond keeps, from the stake and before the prover's share, its own rent and its vault's through the
   later of the first slot `settle` can run (the newest commitment's slot plus `checkWindow`, an answer window and the
   finality lag) and the slash's own slot, plus a `checkWindow` to call `settle` in, and pays the vault's part to it.
   Where the stake can't cover that, it keeps what there is. At a drain or a close the vault keeps the bond's `rentPeriods` of its
   own rent, from its balance above `held` first, then from what it holds, so refunds and owed payouts have as long as
   a distribution's claims.
7. **A payout waits for every timely challenge that could undo it** (amends § 9.6). A payout covered by period `p` is
   payable once its commitment has stood `checkWindow` and no timely challenge against a period at or below `p` is
   open, open meaning neither answered nor closed by a slash, however old. § 9.6's clamp by the commitment's age is
   dropped.
8. **The bond counts timely challenges by period, exactly** (with 7). It keeps a ring of `(period, count)` over the
   periods that can still have an answerable timely challenge, sized at its creation from the series' terms (period,
   deadline, grace) and its own `checkWindow` with the network's answer window, and one stuck period, the lowest whose
   count left the ring unanswered (such a challenge can only end in a slash, and the first slash stops the vault, 4).
   The vault reads the lowest period with a count, or the stuck one.
9. **A commitment states the deposits it has credited** (amends § 9.6). A commitment of a series with a vault carries
   `deposits`: the highest deposit number credited so far, at least the last due by its period and at most the last
   recorded, never going back, checked by the series against the vault. The drain refunds every deposit above the last
   good commitment's number and keeps none below it; a `credited` challenge holds the holder to every deposit at or
   below the number of the commitment that first counts it. A deposit record stays until that commitment has stood
   `checkWindow` with no timely challenge open against it or an earlier period, and no return of it is pending. Kept,
   and the bond's copies of it, gain those 8 bytes.

**Rationale:**
- (1) and (2) are PG045 and PG046 applied to a third account. The stake goes last because a stranger taking the id of
  an account made after the bond would leave the series unable to commit: period 0 missed and slashed, the share to
  the stranger and the rest recycled. Made last, the bond risks nothing until everything it answers for exists.
- (3) drops a chained call per challenge and a second copy of what the bond already counts.
- (4) A payout paid after a slash and before the drain could be one the drain cancels, and a deposit or withdrawal
  then would race the settlement. The drain keeps every payout the last good commitment covers.
- (5) closes a gap PG046 left for every bond: `release` reads the final commitment at least the release delay after
  it, and the bound reached only a check window. With a vault it was the holders' money, since `close` reads the
  series too.
- (6) A bond or vault that can't pay its rent ends into the recycle account, the vault with its holders' money. The
  series reads both at every commitment, so it checks their rent where it checks its own. After a slash nothing may
  depend on the owner paying, so the stake pays the rent through `settle`, with a check window to call it in: a slash
  for a miss comes long after the newest commitment, and nobody is bound to settle at the first slot it can.
- (7) § 9.6 freed a payout by its commitment's age, since "a timely challenge can't still be open against an older
  commitment". It can: one left unanswered stays open until somebody calls `slash`, and at the moment the clamp
  lifted it was slashable, not slashed. The owner commits a tree crediting an accomplice, signs the payout, leaves a
  victim's timely challenge unanswered, and races `pay` against `slash`: paid first, the payout can't be cancelled
  and the distributions are short by it, with no cap (PG037). Safety can't rest on who calls first.
- (8) With no clamp, a stale lowest period would let an owner chain challenges against itself, keeping the count above
  0, and freeze every payout with no fault. Exact counts hold a payout past its bound only for a challenge that is
  already slashable, which the payee can slash itself. Counts by period cost nothing per challenge, so filling them
  can't block challenges.
- (9) § 9.6 kept for refunds only deposits recorded after the base's height. A deposit recorded a little before is due
  only in the first period after it is final, so the base need not hold it: its money went to the distributions and
  its depositor had neither a leaf nor a refund, on every slash. Cutting by the due period instead would refund a
  deposit a holder had credited early, and pay it in the leaf too. The commitment saying what it credited is exact,
  and early crediting is declared instead of invisible.

**Costs accepted:**
- The series' terms grow by 8 bytes; Kept, the commit call and the bond's copies by 8; the bond's terms by 8 and its
  state by its ring of counts (12 bytes a period it covers, a few dozen for day-long periods). The formats change in
  place, as no network has a program on.
- A bonded series holds rent through the release delay after its final commitment, and the series' rent covers its
  bond's and vault's: with a renewal of a year, still one renewal's rent each.
- The holder keeps the vault's rent ahead, rings included (about 3.5 MB for the example in § 9.6).
- Everything in the vault waits while a slash settles: at most the check window, as a payout already does.
- A slash takes the rent through `settle` from the stake before the prover's share.
- A config change that lengthens the answer window can age a count out of the bond's ring while its challenge is still
  answerable: its answer then lowers the stuck count, and the stuck period holds payouts until that count is 0. That
  costs liveness, never safety.

**Alternatives rejected:**
- Series, bond, then vault: the stake locked before everything it answers for exists.
- The bond telling the vault as challenges open and end (§ 9.6 as written): a chained call per challenge for a count
  the bond already has.
- § 9.6's clamp by age, or a lowest period kept until no challenge is open: unsafe, and a freeze with no fault.
- `release` closing the vault: `close` is anyone's, so the holders' money would wait on the owner.
- The drain cutting deposits by height, or by due period: the first loses the last day's deposits, the second pays
  early-credited ones twice.

## PG048 — Cover by pledges is dropped

**Date:** 2026-12-21  
**Status:** Accepted (Hongwei, 2026-12-21)  
**Decision:** A series' cover is its vault ([PG047](#pg047--the-vault-joins-the-series-and-the-bond-as-built-and--96-is-amended))
and nothing else. The series' terms lose `coverRatio` and the series its `pledge` and `unpledge` methods; the program
account loses `pledges`, the host its `pledges` and `setPledge`, and a call's effects their `pledgedTo` and `pledges`
parts. This supersedes [PG021](#pg021--cover-is-pledged-by-the-accounts-that-give-it) and the cover terms of
[PG012](#pg012--a-series-commits-in-order-and-checks-cover-when-written). Two fields stay, reserved, because networks
that run already carry them:
- the wallet's `pledgedTo` (`UserAccount` version 6, hashed into the state root): always 0. No transaction sets it,
  and an account update or creation that changes it is refused, as before;
- the config's `programs.maxPledges`: nothing reads it, and `T_CONFIG` still bounds it.

Both go at the next change of those formats, which is a consensus change and takes a rule epoch.  
**Rationale:** A pledge moves no money: the pledger spends freely, and a short series is found out only at its next
commitment, after the money is gone (PG035 rejected pledged cover alone for that reason). The vault holds the money
behind a total and pays it back to the holders. With two kinds of cover, the weaker one carried most of the machinery:
a list in every program account, a field in every wallet, two host functions and two effect parts. The ratio to the
bond's `held` went with it, since a series with a vault never had one.  
**Costs accepted:**
- A series with a bond and no vault has no cover check. Its total is the owner's word, as with no bond, and the bond
  still answers for a miss, an equivocation and a false balance.
- The two reserved fields stay until a rule epoch.
- The program formats change in place, as no network has a program on:
  - the series' terms are 4 bytes shorter;
  - the program account's attachment loses one list;
  - effect parts 16 and 32 are gone (a record that carries them doesn't read back as written, so it is refused).

**Alternatives rejected:**
- Keeping pledges beside the vault: two covers, and the weaker one needs the most code.
- Removing the reserved fields now: a consensus change on every running network, to save 12 bytes.

## PG049 — A commitment names its period

**Date:** 2026-12-22  
**Status:** Accepted (Hongwei, 2026-12-22)  
**Decision:** The series' `commit` arguments carry the period they commit (`u64 period`, after the version byte), and
the series refuses a commitment unless that is the period it has due (`next`). Its version byte goes to 2, so a
reader of the old layout refuses it as another version instead of reading the period as the root; nothing else is
kept for version 1, since the series is not switched on on any network and its arguments are not frozen (pg8).  
**Rationale:** A commitment took the period due when it was included. So one signed for period *p*, still pending
when *p* is committed by another, could be included later as *p + 1*'s once *p + 1* had ended: a service catching up
in its grace would find a tree committed for a period it was not made for, with its total, its `lastSequence` and its
deposits counted there. Naming the period binds the signature to it, at 8 bytes a commitment.  
**Costs accepted:** A commitment is 8 bytes longer, and its sender reads which period is due before signing
(`pp-client program series commit` reads it from the node unless `--period` names it).  
**Alternatives rejected:** Relying on the call's validity window alone: it bounds when a record can be included, not
which period it lands in, and a window is chosen by the sender.

## PG050 — A return names what the deposit keeps

**Date:** 2026-12-22  
**Status:** Accepted (Hongwei, 2026-12-22)  
**Decision:** The vault's `return` arguments name `keep`, what stays of a deposit's amount not yet returned
(`left − returning`) once the return is queued, in place of the amount that goes back. It is refused unless `keep` is
below `left − returning`; it queues one payout of the difference. Version 2, as PG049's commitment, with nothing kept
for version 1.  
**Rationale:** A return of an amount adds up: sent twice, by a retry after a lost reply or a resend after a rewind
past its validity window, it returns twice. `left − returning` moves only by a return (down) and by a drain's cancel
(up, after which no return is taken), while paying a return lowers `left` and `returning` alike. So a return named by
what stays counts once, whenever it is sent again. Naming the total `returning` would not, since paying lowers it.  
**Costs accepted:** Its sender reads the deposit before signing (`pp-client program vault return --amount` reads it
from the node; `--keep` names it).  
**Alternatives rejected:** Relying on the idempotency key alone: it refuses the same key only inside the sender's
validity window, and a resend after that window is a new record. A no-op in place of a refusal when nothing is left
to return: it would put a record that changes nothing in a block, and PG049 refuses the same way.

## PG051 — A call may make fewer accounts than it names

**Date:** 2026-12-23  
**Status:** Accepted (Hongwei, 2026-12-23)  
**Decision:** A program call may create fewer accounts than its transaction names ids for. The accounts it creates
take the named ids in order; the ids left over stay free and are never checked, so one may even name an account that
exists, harmlessly. A call that creates more accounts than it names is still refused. The size fee counts the named
ids: a call's minimum fee is the size fee on its `args`, its `effects` and 8 bytes for each named id (bytes that, as
any billed, stay within `maxCustomMetaSize`), plus what its
chain of calls owes, which counts a new account's rent and the new-account fee only for each account it made. The fee
is taken as stated, before the call runs: what it holds beyond that minimum (the charges of accounts not made among
it) is not given back, as for any fee above the minimum.  
**Rationale:** What a call creates can depend on the state it runs on, which its signer cannot know (PG022): a vault's
`close` and a bond's `settle` make no distribution when nothing is left for one, when the final tree's total is 0, or
when the shards' rents would take all that is left, which goes to the recycle account. An exact count made such a call
fail on every send while that state held: a vault never closed, so its deposits were never refunded and its bond never
released, the normal case for a vault whose holders all withdrew before it closed. Named at most, a sender names the
most the call may make and prices it at its largest. Counting the ids in the size fee keeps the ids a call does not use
from riding in a block unpaid; no new parameter is needed for it.  
**Costs accepted:** The count of ids named is no longer a guard that the call made that many accounts: a signer or a
reader that needs to know what was made reads it from the call's `effects` in its block (the accounts with a `created`
record, the first ones named). Every call that names ids pays 8 bytes of size fee for each. A rule of which calls are
valid changes: a call refused before may now be in a block, so every node runs the same rule; the programs are not
switched on on any network, and their rules are not frozen (pg8).  
**Alternatives rejected:** Keeping the exact count, with each sender working out how many accounts the call will make:
that repeats the vault's and the bond's arithmetic (what a drain leaves, each shard's rent) in every client, and a
client whose copy is behind sends a call refused for good. A cap on the ids a call may name: a new chain parameter,
where a settlement may rightly name up to 2^(depth − shardDepth) of them.

## PG052 — A program instance names its token; held money and a call's payment are maps

**Date:** 2026-12-31  
**Status:** Accepted (Hongwei, 2026-12-31); step 1 (the formats) built, step 2 design only
([DESIGN § Tokens other than the native one](DESIGN.md#tokens-other-than-the-native-one-pg052)). Amends PG008's
"`held` is native only".  
**Amended:** 2027-01-01 (accepted, Hongwei, 2027-01-01): an instance's native rent comes with its create, and a bond's
`challenge` call brings the challenge's native deposit and rent, so a create or a call pays an instance in its token
and in the native token, the native only for rent and the challenge's deposit.  
**Decision:** A series, a vault, a bond and a distribution each name one token in their terms (terms version 2), and
every amount inside the instance is in it. Instances linked by their terms (a series, its vault and its bond; a
distribution and the bond or vault that makes it) name the same token: the creation that makes a link refuses another
token's. A create or a call pays an instance in its token and in the native token, no other; in an instance of another
token the native token pays only rent (the instance's own, at its create, and that of an account a call makes) and the
challenge's deposit, and is never a stake, a deposit, cover, a late fee, a slash or a payout. A program account's
`held`, and the `amount` a create or a call pays in, become maps `token → u64` in the canonical form of the effects'
`deltas` (ascending token, no zero amount): at most 16 entries in the bytes, and at most one, the native token, until
other tokens are taken. The fee and the challenge's deposit stay native. Built in two steps: the formats before any
network switches a program on (they replace the old forms, which no chain ever carried); other tokens taken later, with
no second format, through a rule epoch (RL006) only if a network has switched programs on by then.  
**Rationale:** Services that hold others' money in an issued token need a program account to hold it, take it in on a
call and pay it out. One token per instance keeps every frozen shared format byte for byte (the instance says the
token), never adds two units in one sum tree, and lets a bond per token stand without a price. Maps rather than one
token per account, because a program that holds a pair in one account (a swap kept in one account, a pool, a loan)
or a call that pays two tokens would otherwise need a second account format, carried forever once programs are on.  
**Costs accepted:** The maps' canonical checks and their bound, and 16 bytes of `capacity` for each token beyond the
native one. A holder of several tokens runs one instance set per token: more rent and more stakes.  
**Alternatives rejected:** One held token per account, fixed at creation (smaller, but short for a pair in one account
or two tokens in one call); several tokens in one instance (a new commitment form with a root per token, against
frozen formats); leaving `held` native until a rule epoch (the formats would change after a switch-on, carried twice).

## PG053 — An order leaf is lowered only with a credit in another series, period by period

**Date:** 2026-12-31  
**Status:** Accepted (Hongwei, 2026-12-31); design only, not built
([DESIGN § A lowering tied to a credit in another series](DESIGN.md#a-lowering-tied-to-a-credit-in-another-series-pg053)).  
**Decision:** A leaf kind `0x04`, an order, whose key carries its terms: its owner, the series to credit, the owner's
Account ID there, a rate and an expiry. Its owner pays into it with an authorization of PG033's form and takes back
from it the same way, at most once a period; the holder lowers it without a signature, and each period's lowering by fills must be matched,
in the same period, by a fill credit to the owner's claimable leaf in the named series of at least the lowering at
the rate, rounded up, in base units. A challenge kind `filled` holds one period to it; the ledger holds the expiry to
the end of the period that contains it. The named series must be another series, of another token, with a bond, the
same owner and the same schedule; a tie that breaks that, or a rate or Account ID at an edge the design lists, can't
be shown, so its fill is a fault.  
**Rationale:** A trade between two tokens is two legs in two series of one owner, and nothing held one leg to the
other. Terms in the key are signed once and committed every period, so an order rests before its counterparty is
known and fills in parts with no further signature; a check per period needs no running total across periods and
an answer that does not grow with the order's life. The rate rounds for the owner each period, so the sum of credits
is at least the sum of fills at the rate, and what the owner paid in bounds the fills.  
**Costs accepted:** a new leaf kind, credit purpose kind, credit id kind and challenge kind (additions; no frozen byte
changes); a challenge that reads two series and copies one commitment more; an order leaf kept in every period until
its expiry has passed.  
**Alternatives rejected:** an authorization version 2 naming the credit for each lowering (one signature per fill,
or a standing authorization whose fills need running totals proven across periods); a hold carrying the order (its
key has no room for a rate, and its payee's capture is signed by the payee, not the trader); a tie across series of
different owners or schedules (a fault in one would slash the other's bond; "the same period" would need defining).
