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

Design only: nothing here is built yet, and [PROGRAMS.md](../../docs/contracts/PROGRAMS.md) and
[WIRE_SCHEMA](../../docs/contracts/WIRE_SCHEMA.md) change with the build. Decided by Hongwei, 2026-12-31: one token per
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
- **A call pays an instance only in its token.** A call whose `amounts` name any other token is refused; the fee is
  apart from `amounts`, native as for every record.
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
  `capacity`, as storage does. So a native instance's rent is the same in step 1 and after step 2 (condition (2)). In step 2, an effect that
  would give an account a new `held` entry beyond what its `capacity` has room for fails the call, as a storage write
  past `capacity` does, and nothing of the call is applied: never a dropped entry. Step 1 has no second entry.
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

- **Step 1:** one PR of moderate size: the formats, the refusals, the operation-file kinds and pp-client flags, the
  WIRE_SCHEMA, OPERATION_FILE and PROGRAMS § 9 text, the token checks between linked instances, known answers and
  the refusal tests. No money logic.
- **Step 2:** about two to three times step 1: the host per token, every money path of the four programs in the
  instance's token (deposit, withdraw, pay, return, refund, drain, close, cover, slash, `lateFee`, distributions,
  claims), tests per program with an issued token, the L1 smoke with one, and an epoch's release if a network has
  switched programs on by then.
