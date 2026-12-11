# Programs — decisions

Rationale for [DESIGN.md](DESIGN.md). An entry is **Accepted** where Hongwei agreed it and **Proposed** where it waits.
When a part ships, promote it into `docs/contracts/` and mark the entry **superseded by** that doc.

## PG001 — Generic programs, two users each

**Date:** 2026-12-11  
**Status:** Proposed  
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
**Status:** Proposed  
**Decision:** `T_PROGRAM_CREATE` (24) creates a program account and `T_PROGRAM_CALL` (25) calls one. Every program and
method goes through them. Types 0–23 stay as they are.  
**Rationale:** New programs then need no new transaction type, and contracts later use the same two. Moving the
existing types into programs would change a live wire for nothing.  
**Alternatives rejected:** a type per program method (the list grows with every program); folding transfers and the
other existing types into programs (a wire change for no gain).

## PG003 — Program ids share the account id space

**Date:** 2026-12-11  
**Status:** Proposed  
**Decision:** A program id is a `u64` account id. Built-in programs take reserved system ids, `[2¹⁶, 2²⁰)`, with no
record; a user program later is the account holding its code. An id names fixed behaviour: a change is a new id, and
an old id can be closed to new accounts while its accounts keep running. Each program is switched on at an epoch the
genesis quorum signs. Methods are a `u16` per program.  
**Rationale:** One namespace: a program is always "what account *X* does", and an id already addresses everything on
the ledger. Accounts' terms were written against a behaviour, so the behaviour can't change under them.  
**Alternatives rejected:** a hash of the code (built-in programs have no code bytes, and 32 bytes on every reference);
a separate small registry of program numbers (a second namespace, and nowhere for user programs to go); versions under
one id (an account couldn't know which rules its terms meant).

## PG004 — Programs reach the ledger only through host functions

**Date:** 2026-12-11  
**Status:** Proposed  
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
**Status:** Proposed  
**Decision:** A program calls another program account's method. The callee sees its caller (the signer, or the calling
program account), never the signer behind a program. A call to an account already on the call stack fails. Depth is
limited (4 by default). Costs add up along the chain, paid in advance by the signer.  
**Rationale:** Authority by who called is what the programs need (a distribution created by a bond) and avoids the
best-known class of contract bugs: a signer's authority used by a program it didn't mean to trust, and re-entry.  
**Alternatives rejected:** passing the signer through (`tx.origin`); allowing re-entry with guards per program (each
program would have to get it right).

## PG006 — A missing program refuses the transaction

**Date:** 2026-12-11  
**Status:** Proposed  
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
**Status:** Proposed  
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
**Status:** Proposed  
**Decision:** Program accounts renew like every account. Renewal takes its fee only from native balance above `held`;
anyone may top an account up (`fund`). An account that can't pay ends, and its balances, `held` included, go where its
`onEnd` says (recycle, the creator, or a named account; recycle by default). No program code runs at renewal.  
**Rationale:** Renewal bounds the ledger's state and makes every byte pay, contracts included, which most ledgers never
achieved. What an account holds for others must not shrink to pay its rent, and where it goes at the end must be known
when the account is made, not decided by code.  
**Alternatives rejected:** program accounts exempt from renewal (state that grows forever); rent taken from held money
(a bond or a pot that shrinks unseen); an end hook running code (a program run by the renewal timer).

## PG009 — The ledger owns two formats: statements and leaves

**Date:** 2026-12-11  
**Status:** Proposed  
**Decision:** A signed statement is `domain`, `sequence`, `contentHash`, signed by one key. A leaf is `key`,
`contentHash` and an optional `amount`; plain and sum trees are binary Merkle trees over leaves sorted by key, SHA-256
with domain tags. Services sign and commit in these formats.  
**Rationale:** The ledger can check a fault only in a format it knows. Two small formats let any service's receipts,
batches and books be checked without the ledger knowing what they mean.  
**Alternatives rejected:** each service's own formats, checked by its own transaction types (back to PG001's special
cases).

## PG010 — No wider than the first programs need

**Date:** 2026-12-11  
**Status:** Proposed  
**Decision:** The slot, the host functions and the formats are only as wide as the four programs need. No engine, no
deployment, no metering, and nothing for a contract nobody has asked for. The host function list grows when a program
needs it.  
**Rationale:** What's fixed now is frozen on the wire with only built-in programs to test it; the narrower it is, the
less there is to get wrong.  
**Alternatives rejected:** designing the contract engine now (a choice made before anyone needs it).

## PG011 — Faults are checked by the ledger alone

**Date:** 2026-12-11  
**Status:** Proposed  
**Decision:** A bond is slashed only on equivocation (two statements, one key, domain and sequence), a missed
commitment (a deadline passed with none in the series), or an unanswered challenge (a statement the ledger was not
shown in the committed tree in time). Each is checked from signatures, paths, heights and amounts, with no judge. A
prover gets a share; the rest goes as the bond's terms say.  
**Rationale:** As [LS004](../ledger-services/DECISIONS.md#ls004--bonds-and-slashing-for-services) found: slashing free
of judgment, and a challenge turns "it was left out", which can't be proven, into "it wasn't shown", which can.  
**Alternatives rejected:** a committee or arbiter deciding faults (trust where the point is to need none).

## PG012 — A series commits in order and checks cover when written

**Date:** 2026-12-11  
**Status:** Proposed  
**Decision:** A series commits its periods in order, each before its deadline, so a missed deadline is final and
provable from the series alone. It may carry cover terms: then a commitment's declared total may not exceed its cover
accounts' balance in the block that includes it, nor a ratio times its bond's `held`. A commitment that breaks either is
refused.  
**Rationale:** Anyone holding others' money (custodians, prepaid service credit) can then prove, at each commitment,
that what they owe is covered; one that is short can't commit, and a missing commitment is already a fault. Checked
once, when written, it costs nothing afterwards.  
**Alternatives rejected:** "uncovered" as a fourth fault proven later (a window where it stands unchallenged); cover
outside the ledger (a statement no one is bound by).

## PG013 — A distribution's window is its paid rent

**Date:** 2026-12-11  
**Status:** Proposed  
**Decision:** A distribution lives as long as its rent is paid, from the pot's surplus above `held` and any top-up; when
it ends, what is unclaimed goes where its `onEnd` says. A slash pays the new distribution's rent for a window set in
the bond's terms (at least a network minimum).  
**Rationale:** Under renewal nothing lives without paying; making the window the paid rent says how long claims stay
open when the pot is made, and needs no timer.  
**Alternatives rejected:** "nothing is ever swept" (an account renewal can't keep alive for free); a separate claim
deadline (a second clock beside the rent).

## PG014 — Nothing runs by itself

**Date:** 2026-12-11  
**Status:** Proposed  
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
