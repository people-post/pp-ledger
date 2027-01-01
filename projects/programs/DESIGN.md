# Programs — design

The design is built and lives in [docs/contracts/PROGRAMS.md](../../docs/contracts/PROGRAMS.md), with the bytes in
[WIRE_SCHEMA § Programs](../../docs/contracts/WIRE_SCHEMA.md#programs-records-24-and-25): those are the rules, and
where a decision here and they differ, they are right. This folder keeps why ([DECISIONS.md](DECISIONS.md), PG001–PG047),
what is left ([CURRENT_STATE.md](CURRENT_STATE.md), [PHASES.md](PHASES.md): switching on, per network) and the
review history below. Accepted (Hongwei, 2026-12-13); built in pg1–pg6.

## Settled in review

Hongwei, 2026-12-13:

1. `held` is native only; other tokens later, at a rule epoch
   ([PG008](DECISIONS.md#pg008--program-accounts-pay-rent-on-what-they-dont-hold)).
2. Built-in programs take `[2¹⁶, 2²⁰)` ([PG003](DECISIONS.md#pg003--program-ids-share-the-account-id-space)).
3. Program storage pays the same size fee as any attachment, with no separate coefficient (PG008).
4. Storage writes are ranges, and a call doesn't move the account's full record
   ([PG015](DECISIONS.md#pg015--storage-is-written-in-ranges-a-call-doesnt-move-the-full-record)); a large
   distribution is sharded by subtree
   ([PG016](DECISIONS.md#pg016--a-large-distribution-is-sharded-by-subtree-when-it-is-made)); claims come from an
   account holding the key or carry the key
   ([PG017](DECISIONS.md#pg017--a-claimable-leaf-binds-a-key-claims-from-an-account-or-with-the-key)).

Amended, Hongwei, 2026-12-13, from a first user's formats:

5. A statement's period comes from the commitments' `lastSequence`, never the challenger
   ([PG018](DECISIONS.md#pg018--a-statements-period-comes-from-the-commitments)).
6. The ledger fixes the leaf kinds and keeps them apart by a prefix
   ([PG019](DECISIONS.md#pg019--the-ledger-defines-the-leaf-kinds-and-keeps-them-apart)).
7. A statement can name a leaf, and a `holds` challenge holds its signer to it
   ([PG020](DECISIONS.md#pg020--a-statement-can-name-a-leaf-and-be-held-to-it)).
8. Cover is pledged by the accounts that give it
   ([PG021](DECISIONS.md#pg021--cover-is-pledged-by-the-accounts-that-give-it); superseded 2026-12-21 by
   [PG048](DECISIONS.md#pg048--cover-by-pledges-is-dropped): a series' cover is its vault).

Settled while building the slot (pg1), 2026-12-13; items 9–11 accepted by Hongwei the same day:

9. The leader fills a call's `outcome` and `effects`; the signer signs the call without them
   ([PG022](DECISIONS.md#pg022--the-leader-fills-a-calls-outcome-and-effects)).
10. A pledge is recorded on both sides, so an id taken anew inherits none
    ([PG021](DECISIONS.md#pg021--cover-is-pledged-by-the-accounts-that-give-it), amended; dropped with it by PG048).
11. A call can pay native tokens into the account it calls
    ([PG023](DECISIONS.md#pg023--a-call-can-pay-into-the-account-it-calls)).

Amended, Hongwei, 2026-12-13: time to react before a slash.

12. A series may commit late within its `grace`, for a fee by the time late that the call brings; past it the missed
    commitment is a fault, provable once that limit is final
    ([PG024](DECISIONS.md#pg024--a-series-may-commit-late-within-a-grace-for-a-fee)).
13. A series ends with a final commitment, and its bond is released only after it
    ([PG025](DECISIONS.md#pg025--a-series-ends-with-a-final-commitment-a-bond-is-released-after-it)).
14. A challenge's answer window is 72 hours whatever the period, with no late answer, and a challenge carries the
    commitments it is judged by
    ([PG026](DECISIONS.md#pg026--a-challenge-has-one-window-and-carries-its-commitments)).

## Tokens other than the native one (PG052)

Step 1 (the formats, [Two steps](#two-steps)) is built, and [PROGRAMS.md](../../docs/contracts/PROGRAMS.md) and
[WIRE_SCHEMA](../../docs/contracts/WIRE_SCHEMA.md) state it; step 2 is design only. Decided by Hongwei, 2026-12-31: one token per
program instance; the account's `held` and a call's `amount` as maps (candidate B below); programs are on no network,
so the new forms replace the old ones with no second version.

### The question

PG008 (accepted 2026-12-13): `held` is native only, "other tokens later, at a rule epoch". Services that hold others'
money in an issued token (a custodian of a token, an escrow in it, a market's deposits) need a program account to hold
that token, take it in on a call and pay it out. Today the native token is assumed in:

1. `ProgramAccount` (tag `0x70670001`): `held` is one `u64`.
2. `T_PROGRAM_CREATE` (`amount`, `held`) and `T_PROGRAM_CALL` (`amount`): native only, so a call can't pay an issued
   token into an account; the vault's `deposit` is that `amount`.
3. `ProgramEffects` part 4, `held`: a `u64`.
4. The host: `setHeld(u64)`, a chained `call`'s `value`, and `transfer`'s "never below `held`" guard.
   A chained call's `value` is in no bytes (the effects carry `deltas` by token): it is step 2's host change, and
   step 1 leaves it.
5. Every amount inside the four money programs: the series' `total` and cover, the vault's deposit and payout records,
   the bond's `lateFee`, slash and prover's share, a distribution's pot and its claims.

Not assumed native, and unchanged: the signed statement, the leaf kinds and the sum tree, the deposit reference
(`pp-ledger/deposit-ref/v1`), the payout purpose (`pp-ledger/payout/v1`), the redirect message, the credit id, the
owned leaf's content. Renewal, `onEnd` and rent need no rule change: rent is native and taken from native above the
native `held`; an account holding an issued token pays its rent from its native balance; `onEnd` already moves every
balance and is never an issuer.

### The rule: one token per program instance

A series, a vault, a bond and a distribution each name one token in their terms (terms version 2: a `tokenId`), and
every amount inside the instance is in that token. A holder of several tokens runs one instance set per token.

- The frozen shared formats stay byte for byte: the vault's id says the token, so the payout purpose, the deposit
  reference and the leaves need no token field.
- A sum tree never adds two units.
- The bond's `lateFee`, its slash and the prover's share are in the instance's token: a bond per token needs no price.
  The late fee goes, as today, to the fee account, now in that token: the series passes it out of the call's
  `amounts` entry in its token, and the fee account holds it as any account holds a balance. Kept choice 2 below is
  the ledger's price for a record, unchanged; a penalty inside a program's money is not that price. In the rules in
  force, nothing moves a balance of the fee account on its own: one leaves only by a transfer its key holders sign,
  which may carry any token. Step 2 states, before it is built, what becomes of the fee account's balances in issued
  tokens.
- **Linked instances name the same token.** Where an instance's terms name another instance, the creation that makes
  the link is refused unless both name the same token. The vault's creation refuses a series of another token; the
  bond's creation refuses a series or a vault of another token; a distribution that a bond's `settle` or a vault's
  `close` makes is in its maker's token, and one made directly names its own. The series, made first, checks nothing
  new: a bond counts for it only when it names the series back (PG045), and that bond's creation checked the token. The
  challenge names no token: it holds its native deposit, and what a slash pays out of the bond is in the bond's token.
  So cover compares one unit, and a settlement pays in the token its tree counts.
- **A create or a call pays an instance in its token and in the native token, no other.** A create or a call whose
  `amounts` name a third token is refused. In an instance of another token the native entry pays only rent and the
  challenge's deposit: the instance's own rent at its create (what a bond or a vault is made with above its stake pays
  its windows, PG046), and the deposit and rent of the challenge a bond's `challenge` call makes. It is never a stake,
  a vault deposit, cover, the late fee, a slash or a payout, and such an instance's `held` has no native entry. After
  the create, the instance's own rent comes only by a plain transfer to it. The fee is apart from `amounts`, native as
  for every record.
- Both rules are written and tested in step 1, where they can't fail (only the native token is taken), so that step 2
  only lifts a refusal (condition (2) below).
- The challenge keeps a native deposit (below).

### Two steps

- **Step 1, before any network switches a program on:** the formats name a token from the first switch-on, and
  only the native token is taken.
- **Step 2, later:** other tokens are taken, with no second format. If no network has switched programs on by then, it
  is only build order; if one has, it is a rule change at an epoch (RL006): a release that knows both rules, switched
  on at the epoch the genesis quorum signs.

The two steps hold when (1) every token field step 2 needs is in step 1's bytes, (2) step 2 only lifts step 1's
refusal and adds behaviour that changes no result for a native instance, and (3) if a network has switched programs on
by then, step 2 ships as RL006 says: the four built-in programs are library code, so step 2's new money paths are then
a consensus change, through an epoch like any rule.

**Step 2 states, before it is built, where native rent comes from when the stake is of another token.** Two paths
pay native rent out of a bond's stake today: at a slash, the bond's and its vault's rent through `settle`
(`rentToSettle`), and at `settle` or a vault's `close`, each distribution's rent for its window before its pot
(`distribute`). For a bond of another token the stake cannot pay them; the bond's native balance above its native
`held` is the candidate.

**This holds no switch-on that wasn't held already.** RL014 switches programs on only once "the program phases are
finished and their formats settled"; step 1 is part of settling them. As read: pp-devnet-1's config in force has
`programs.enabled` empty (read 2026-12-31); a testnet on the lib-v4 line has programs off by
RL014 whether launched or not. So no program record exists on a chain, and step 1 changes program formats without a
second version, as RL014 allows for the remaining phases.

### Testing condition (1) against the uses already named

The candidate bytes first, then each use. Candidate A: one held token per account, fixed at creation; one token on a
call's `amount`. Candidate B: `held` a map `token → u64` and a call's `amounts` a map (at most one entry, native, in
step 1).

| Use | Candidate A enough? |
|---|---|
| LS006 hash lock / time lock (claimable after T, refundable after T′) | Yes: one lock holds one token |
| Escrow with an arbiter (k-of-n, a dispute), one deal paid in one token | Yes |
| A swap on chain as two hash locks on one secret | Yes: one lock per side |
| A swap on chain as one account holding both sides until both are in | **No**: two tokens in one account |
| A distribution that pays in a token (a pot, claims) | Yes |
| A market's holds (hold leaves in a per-token series, deposits in a per-token vault) | Yes |
| A custodian of several tokens (N instance sets) | Yes |
| A pool that prices one token in another (both sides in one account), a loan (collateral and debt) | **No**: two tokens in one account; adding to a pool pays two tokens in one call |

So candidate A is short exactly where one account holds a pair, or one call pays two tokens. Those can still be built
under A as two linked single-token accounts moved in one call (a call's effects already move any token on any
account), at a second account's rent and id. Under B they need no second format.

**Recommendation: B**, in the form the record already uses. Only `held` (the account, the create, effects part 4)
and the create's and call's `amount` are native only today: effects part 2 `deltas` is already
`map<tokenId, int64>` (ascending token, none 0), and `Host::transfer` already takes a token. B's maps take that same
canonical form, unsigned here (`map<tokenId, u64>`, ascending token, no zero amount, no duplicate): one form in the
record, not a new one.

- **Bound.** The bytes take at most 16 entries; the record checks refuse more. The rule in force bounds it below
  that: at most one entry, the native token, until step 2; step 2 moves the rule (a rule of the release, no config
  or format change). Tried at 0 entries (an account holding nothing for others, a call paying nothing), 1, 16 and 17.
- **Rent.** Today rent is the size fee on 52 + `terms` + `capacity` bytes, `held` a fixed 8 of the 52. Under B the 52
  stays: its 8 bytes are the native entry's place, and each further entry counts 16 bytes (token and amount) inside
  `capacity`, as storage does. So a native instance's rent is the same in step 1 and after step 2 (condition (2)). In
  step 2, an effect that would give an account a new `held` entry beyond what its `capacity` has room for fails the
  call, as a storage write past `capacity` does, and nothing of the call is applied: never a dropped entry. Step 1 has
  no second entry. As built, the 8 bytes hold the map's count and the native entry's 16 bytes count nowhere: rent is
  as stated, and an account holding native is 16 bytes longer than its rent bytes, which the size limit bounds
  ([WIRE_SCHEMA](../../docs/contracts/WIRE_SCHEMA.md#programs-records-24-and-25)).
- **Create.** Per token, `held[t] ≤ amounts[t]`. The fee is native, as for every record, and still covers the new
  account's rent and `newAccountFee`; renewal takes native above `held[native]` alone. A create that pays only an
  issued token has no native for its renewals beyond what its fee covered, as for any account, and is refused when its
  fee is short, never accepted short.

The four programs keep one token per instance as a rule of their terms, not of the account's bytes. B is taken now
because moving from A to B later would cost a second `ProgramAccount` tag, a second create and call form and a second
effects part, carried forever.

### The three choices kept native or fixed, with reasons and the cost of changing them later

1. **The held token fixed at creation** (candidate A only; moot under B). Reason: cover, rent above `held` and `onEnd`
   read one token without asking which. Later change: candidate B's formats, above.
2. **The fee stays native.** Reason: the fee is the ledger's price for every record type (size fee, rent,
   `newAccountFee`, `programs.costs`), paid to the fee account in native; a program record is no different. Later
   change: a fee in another token would be a chain-wide fee rule across every record type, not a program format.
3. **The challenge's deposit stays native.** Reason: it pays the challenge window's rent (native) and prices spam; it
   is not money held for others. Later change: a challenge terms version 3 beside version 2 (terms carry their
   version), no account or record format.

### Published bytes step 1 touches

- **pp-specs vectors:** none change. The vectors that use these formats hold statements, leaf keys, the salt chain,
  purposes, authorizations, owned leaves, trees, deposit references and credit ids: none carries the program account,
  a create or call record, or terms.
- **Frozen strings:** none change (`pp-ledger/deposit-ref/v1`, `pp-ledger/payout/v1`, `pp-ledger/payout-debit/v1`,
  `pp-ledger:payout-redirect`, `pp-ledger:statement`, the leaf tags).
- **The new forms replace the old ones** that no chain ever carried: `ProgramAccount` tag `0x70670002` (one line in
  WIRE_SCHEMA says the tag moved and why; the old form is in git), terms version 2 for the four programs, the create
  and call records' new form.
- **The create and call signing messages change.** Every tool that builds them follows in its own change once a
  library tag has step 1; in this repository, pp-client (`program …` and the operation files).

### Hostile input, in the record checks and at each program's creation, before first use

The new token id is tried:
- at 0 (the native token: taken);
- at its largest (`2⁶⁴ − 1`, past `ID_LIMIT`: refused, not a token);
- at an id in the issued range with no issuer (refused in step 1 as not native; in step 2, a token that doesn't exist is
  refused at creation and on a call);
- at a token whose issuer ends later (step 2 states what an instance holding it does then, before it is built: its
  `held` stays a balance like any account's, and payouts still move it);
- at a late fee in an issued token, which reaches the fee account (step 2 states, before it is built, what becomes of
  the fee account's balances in issued tokens: in the rules in force they stay until its key holders send them);
- in the user and system ranges (not a token: refused);
- under B: a map out of order, with a duplicate key, a zero amount, a second entry (refused, step 1), or more than 16
  entries (refused by the bytes);
- across linked instances, one try per link: a vault over a series of another token, a bond over a series of another
  token, a bond over a vault of another token (each refused at creation), a distribution made by `settle` or `close`
  (its terms carry the maker's token), and a call paying an instance in another token (refused). In step 1 the
  non-native id is refused first, so the link checks are tried directly with two token ids, and end to end in step 2;
- in step 2, a call whose effects would add a `held` entry with `capacity` full (the call fails, nothing applied).

### Sizes

- **Step 1:** one PR of moderate size: the formats, the refusals, the operation-file summaries, the WIRE_SCHEMA,
  OPERATION_FILE and PROGRAMS § 9 text, the token checks between linked instances, known answers and the refusal
  tests. No money logic. pp-client keeps making native instances: a flag for another token comes with step 2, where
  one can be made.
- **Step 2:** about two to three times step 1: the host per token, every money path of the four programs in the
  instance's token (deposit, withdraw, pay, return, refund, drain, close, cover, slash, `lateFee`, distributions,
  claims), tests per program with an issued token, the L1 smoke with one, and an epoch's release if a network has
  switched programs on by then.

## A lowering tied to a credit in another series (PG053)

Design only: nothing here is built yet. It rests on [PG052](DECISIONS.md#pg052--a-program-instance-names-its-token-held-money-and-a-calls-payment-are-maps)
(one token per instance) and is built after PG052's step 2, since a tie between two series of the native token
trades nothing. Its formats go in before any network switches programs on, as PG052's step 1 does.

### The question

A trade between two tokens is two legs in two series of one owner: the trader's leaf in token X's series is lowered,
and the trader's own leaf in token Y's series is credited. Each series' checks see one leg. Today an owner's
authorization ([PG033](DECISIONS.md#pg033--no-leaf-is-lowered-without-its-owner)) lowers a leaf by an exact step, and
a `credited` challenge ([PG039](DECISIONS.md#pg039--each-owned-leaf-lists-the-credits-of-its-period)) holds the payee's
credit to the same series' tree. Nothing holds the Y leg to the X leg: the holder could apply the lowering and never the
credit, with the trader's signature to show for it. [PG034](DECISIONS.md#pg034--a-hold-leaf-has-two-owners) set aside
a release proven by a matching credit, because the ledger would read two statements as one entry. Here the two legs
are read from two series' kept commitments, on chain, under one owner, and that is what this design adds.

Three needs shape it:

1. **The trader is held to its own terms whatever the other legs are**, and the terms are signed before a counterparty
   is known (an order resting in a book).
2. **An order fills in parts**, over one period or many, and the sum of fills never passes what the trader put in, at
   no worse than its rate.
3. **No price on chain.** The ledger compares an amount in Y with an amount in X only through the trader's own rate.

### The lead tried first, and why it is not taken

The lead was an authorization (a version 2 beside PG033's) that names, besides its lowering, the credit its owner must
get: the other series, the owner's own leaf there, a least amount, the same period. It holds the trader to one fill
signed at that fill. For a resting order filled in parts it needs either one signature per fill (the trader online at
every match) or a standing authorization whose fills run across periods; the latter needs running totals of both the
lowering and the credit across every period of the order, and a challenge then has to prove a chain of credits in the
other series, period by period, or trust a stated running total that the holder writes. Both grow with the order's
life, and a new authorization form joins PG033's frozen one.

### The design: an order leaf

**A leaf kind `0x04`, an order:** `0x04 ‖ H("pp-ledger/order-leaf/v1" ‖ Bytes32 salt ‖ Bytes32 ownerId ‖ u64
creditSeries ‖ Bytes32 creditAccountId ‖ u64 rateNum ‖ u64 rateDen ‖ u64 expirySlot)`, 33 bytes as the other kinds.
Its amount is what is still offered, in the series' token. The key carries the terms, so every commitment that holds
the leaf commits to them, and the owner signed them once, when it paid into the leaf.

- **Paid into by its owner:** an authorization of PG033's form, unchanged, lowers the owner's claimable leaf, its
  purpose a credit to an order leaf (a new credit purpose kind, `u8 4`, over the order's ids, `credited` and a
  nonce). The `credited` challenge holds that credit as it holds any. A trade done at once is an order paid into and
  filled in one period.
- **Lowered by fills.** The holder lowers the leaf without a signature, and every period's lowering is checked against
  a credit in the same period of `creditSeries`: the owner's claimable leaf there (`creditAccountId`, the owner's
  Account ID in that series) lists a fill credit, id `0x03 ‖ H("pp-ledger/fill-id/v1" ‖ u64 series ‖ Bytes32
  orderKey)`, `orderKey` the order leaf's key in that period, of at least `⌈filled × rateNum / rateDen⌉`, the product
  taken without wrapping. `filled` is the period's lowering (`debited` in the period less `debited` before it) less
  what the owner's authorization lowered in it (its `decrease`). The order key changes each period with the salt, so
  the id does too: one fill credit per order per period, its amount the period's total for that order, and a later
  period's fills are a new entry.
- **Lowered by its owner** with an authorization of PG033's form, at any time (taking back what is not filled), at
  most one in a period: `lastAuth` shows only the last, so a second waits for the next period. Fills may come on both
  sides of it: those before it are its `prevDebited` less `debited` before the period, those after are `debited` in
  the period less `prevDebited + decrease`, neither below 0. So for an order leaf, unlike PG033's owned leaves, the
  `debited` a statement names may be above the authorization's `prevDebited + decrease`.
- **No fill after `expirySlot`, held to the period:** a period that starts after it has `filled` 0, so the owner's
  rate can't be used against a market that has moved on. The ledger holds an expiry only to the end of the period
  that contains it: a fill in that period after `expirySlot` can't be seen in a commitment, and that the holder
  honours the exact slot is its promise, provable from its own records only.
- **One period checks alone.** The check is per period, so no total runs across periods: a credit of at least
  `⌈filled × rate⌉` in each period makes the sum of credits at least the sum of fills at the rate (need 2), rounding
  each time for the owner. What the owner put in bounds the sum of fills, since a leaf's amount can't go below 0.
- **The other series:** `creditSeries` must be a series other than the order's, of another token, with a bond, the
  order's series' owner and the same schedule: the same `periodSlots`, `deadlineSlots`, `graceSlots` and `kept`, and
  a `startSlot` on the same grid (equal modulo `periodSlots`). "The same period" is then the period of `creditSeries`
  with the same first slot. A tie that breaks this can't be shown, so a fill of such an order is a fault and an order
  with no fill is not: the ledger refuses the tie rather than defining it across schedules. The same owner keeps a
  slash on one owner: a fault in the credit's series never slashes a stranger's bond. A bond on it lets the owner hold
  its credited leaf there as any. `creditSeries` is named by a leaf, not by an instance's terms, so PG052's rule that
  linked instances name the same token does not apply; this tie asks the opposite.
- **Units:** the rate compares base units of the two tokens. The ledger knows no decimals; a wallet that shows a price
  converts it by each token's decimals before the owner signs.
- **Each field of the key at its edges.** The ledger never sees the key's terms when an order is paid into (the key is
  a hash); it reads them when a `filled` challenge opens them. Each edge is either taken or makes any fill a fault (an
  order with no fill is never one, and its owner takes it back):

  | Field | Edge | Outcome |
  |---|---|---|
  | `creditSeries` | 0, its largest, an id that is no series, the order's own series, a series of the same token, one with no bond, another owner or schedule | any fill is a fault |
  | `creditSeries` | a series that made its final commitment before `p`, or missed `p` for good | a fill in `p` is a fault |
  | `rateDen` | 0 | any fill is a fault |
  | `rateNum` | 0 (a credit of 0 would do: the owner's money given away by a slip) | any fill is a fault |
  | the product | `⌈filled × rateNum / rateDen⌉` above 2⁶³ − 1 | no leaf amount can meet it: that fill is a fault |
  | `expirySlot` | 0, or any slot before the period | a fill in a period that starts after it is a fault |
  | `expirySlot` | its largest | taken: no expiry (below, open point 2) |
  | `creditAccountId` | all zeros | any fill is a fault (no key has that Account ID) |
  | `creditAccountId` | another's Account ID | taken: the ledger can't know the owner's Account ID in another series; the owner's signature names it |

### The challenge: `filled` (kind 5)

Opened through the order's series' bond, like the other kinds, by anyone who has the order leaf's ids and its chain
state in a period `p` the series keeps (the owner, or a watcher it gave them to): it carries no signature or consent.
Refused unless the ids and state rebuild a `0x04` key. `creditSeries` is read from the chain when it opens:

- if it breaks a condition above (no series, the same one, the same token, no bond, another owner or schedule), or
  made its final commitment before `p`, or missed `p` for good, the challenge opens on the order's series alone, and
  the only good answer has `filled` 0;
- if it has not yet committed `p` and may still, the challenge is refused: it opens once both have;
- if it no longer keeps `p`, the challenge is refused: the owner opens it while both series keep `p`. *K*, how many
  commitments a series keeps, is its owner's term (1 to the network's `maxKept`), and the rules in force set no floor
  on it against the check window: each commitment drops the oldest from the ring. So the order's own ring already
  bounds the owner's time to open any challenge, and the same `kept` (above) keeps the credit series' ring from
  bounding it more, but for the grace by which one series may commit after the other;
- otherwise the challenge copies its commitment of `p` too.

It is timely until the later of the two commitments' slots plus the bond's check window. It copies the order series'
commitments of `p` and `p − 1`, and in the last case `creditSeries`' commitment of the same period: one commitment
(81 bytes) more in its terms than today's challenges, so its deposit covers a little more rent.

**The answer** shows:

- the order leaf in `p`: its owned content and path;
- what it had lowered before `p`: its leaf in `p − 1` (owned content and path), or nothing when the leaf in `p` has
  `creditedBefore` 0 (nothing was ever paid in before `p`, so nothing was lowered);
- the owner's authorization, when one was applied in `p` (`lastAuth` changed), passing the owner's check;
- when `filled` is above 0: the owner's claimable leaf in the credit series' commitment (salt, owned content, path),
  passing the sum rule, and the fill credit's entry and path in its list, as a `credited` answer (form 4) shows its
  payee's leaf.

The order leaf's `debited` must not fall from `p − 1` to `p`. With no answer by the deadline, the bond is slashed as
for any unanswered challenge.

`holds` keeps holding an order leaf to its total ever paid in (`amount + debited`, and the floor with a target), but
its owner's test does not ask an authorization for a rise in `debited`: fills raise it, and `filled` checks each
period's rise.

**Size.** At most three leaf paths and one credit path, about 1.2 KB each at depth 30, the owned contents, and the
owner's authorization when one is there (about 5.3 KB with ML-DSA-65): under 11 KB at depth 30, near PG033's 9 KB
for a `holds` answer. It does not grow with the order's life or its number of fills.

### What the ledger checks, and what it doesn't

- **Checked:** each order's own terms, period by period, whatever its counterparty's legs. A trade between two traders
  is two orders, each checked alone; the holder's own leaves (`0x80`+) have no owner the ledger knows, as today.
- **Not checked:** which orders were matched with which, in what order, or at what price beyond each order's limit.
  An order filled at its limit when a better price was on offer is no fault here; that needs the order log.
- **Not checked:** an order the holder never fills. The owner takes it back by its own authorization.
- **Not checked:** when the holder applies a take-back. Until it is applied, or the period that contains the expiry
  ends, fills at the owner's rate stand, and the holder decides which side of the take-back a fill falls on. The
  expiry is the owner's only bound on that, as it is on the exact time of expiry (above).

### Testing it against the uses already named

| Use | How it goes |
|---|---|
| A trade done at once | An order paid into and filled in one period; the answer reads the leaf in `p` with `creditedBefore` 0 |
| A resting order filled in parts over periods | One fill credit per period with fills; each period checked alone |
| A trade of three or more parties (X for Y, Y for Z, Z for X) | One order per party, each checked alone, as two parties' are |
| One lowering tied to two credits (a basket) | Not covered: it is two orders, each tied alone, so one can fill without the other |
| Transfers in several tokens in one entry, no trade | No order: each leg is an owner's authorization in its own series, as today |
| An order log | The order key changes each period with the salt; a log binds to the key in the period of its first pay-in, from which the owner's ids and chain rebuild every later key. The ledger needs no id of its own |
| The credit series commits late | `filled` waits until both have committed `p` (above) |
| The credit series misses `p` for good | Fills in `p` are a fault of the order's series; the credit series' bond answers for its miss too; one owner |
| The order's series ends, is slashed or its vault closes with orders open | An order leaf holds its owner's money as a hold holds its payer's: taken back by the owner's authorization while the series runs, and after a slash or a close claimed by its owner from the distributions over the last good commitment, the claim carrying the order's other ids (as a hold's claim carries the payee's) |

### Open points

1. **Timeliness, taken:** the credit series may commit `p` up to its grace after the order's series; a `filled`
   challenge opens only once both have, and its window counts from the later commitment (above).
2. **The order leaf in every period, taken:** the answer reads the leaf in `p` and `p − 1`, so an order leaf is in
   every period's tree from its first payment until a period that starts after its `expirySlot`, even at amount 0;
   with no expiry (`expirySlot` at its largest), for as long as the series runs. The ledger does not bound the expiry:
   it never sees it when an order is paid into, and a holder that applies a pay-in takes on keeping that leaf, so a
   holder refuses the pay-in of an order whose expiry it won't keep. The other way, letting an emptied order leaf leave
   the tree, fails on the period after: a later pay-in brings the leaf back, and the answer could then read `debited`
   before that period only by proving the leaf absent (two neighbouring leaves' paths), a further form and a larger
   answer, while a holder could hide a lowering by claiming an absence it can't be held to cheaply.
3. **The owner's consent** for the pay-in to its own order leaf: the `credited` challenge asks the payee's consent;
   here payer and payee are one owner, and the authorization may stand for both. A standing delegation (consent form
   2) covers it as any. `filled` needs no consent.
4. **A least fill:** each period's rounding is the owner's gain, so dust fills cost the holder, not the owner. No
   least fill is proposed.
5. **The shared formats:** kind `0x04`, credit purpose kind `4`, credit id kind `0x03` and challenge kind 5 are
   additions; no frozen byte changes, and every format a chain carries today reads as before.
