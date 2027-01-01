# Operation file

A transaction that several people sign, carried between them as a file: what it does, who must sign
it, the signatures collected so far. Normative. The record it carries and its signing message are
[WIRE_SCHEMA.md](WIRE_SCHEMA.md)'s; the library is `pp_operation` (`include/ledger/operation/Operation.h`),
the commands `pp-client op …` (§ Commands). The desktop apps read and write the same files.

An operation file is one of the shared files (pp-specs [contracts/sharing/FILES.md](https://github.com/people-post/pp-specs/blob/main/contracts/sharing/FILES.md)):
saved as `.ppop` (one saved before as `.json` still reads), it never holds a secret, so it may travel by any channel.
`pp-client op` reads one only after those checks: a JSON object with `format` and `version`, and no secret's field
(`seed_b64`, a private key, …) at any depth.

## Flow

```text
create (op transfer | mint | new-account | wrap) ──► copy to each signer
   each signer: op show, op sign  (own copy, in parallel, offline)
   op merge copies ──► op submit (needs the quorum) ──► relay or beacon
```

Nobody waits for another signer: each signs their own copy, and any copies of one operation merge.

## Format

UTF-8 JSON, one object. Byte strings are base64 (RFC 4648, with padding), except `genesisHash`
(hex).

| Field | Type | Holds |
|-------|------|-------|
| `format` | string | `pp-ledger-operation` |
| `version` | integer | `1`; a reader refuses any other |
| `networkId` | string | The chain's network id: part of the signing message |
| `genesisHash` | hex string | Block 0's hash (32 bytes), or `""` when the creator did not know it |
| `kind` | string | `transfer`, `batch`, `mint`, `new-account`, `account-update`, `account-recovery`, `domain-assign`, `miner-producer-key`, `config-update`, `program-create`, `program-call`, `beacon-certificate`, `recovery`, `genesis`, or `record` (any other type) |
| `record` | object | `type` (the record type, integer) and `data` (base64 of the packed payload): what is signed |
| `signers` | object | `account` (integer; absent for a key set), `minSignatures` (integer ≥ 1), `publicKeys` (base64 ML-DSA-65 public keys) |
| `signatures` | array | Base64 ML-DSA-65 signatures of `record` collected, in any order |
| `moreRecords` | array | A `genesis`'s (§ Genesis): block 0's further records; a `batch`'s (§ Batch): its other transfers. Each `{type, data, signatures}` |
| `program` | integer | A `program-call`'s only, optional: the program the creator says the account runs (§ Programs). Not signed |
| `configBefore` | base64 | A `config-update`'s only, optional: the packed config it replaces, as its creator says they read it (§ Config updates). Not signed, and not checked by `op show` |
| `notes` | string | The creator's free text |
| `createdAt` | integer | Unix seconds when the operation was made |

The signed bytes are `record.signingMessage(networkId)` ([WIRE_SCHEMA.md § Signing message](WIRE_SCHEMA.md#signing-message)):
a signature in the file is exactly a signature the node checks.

## Rules

- **Read.** A reader refuses a file whose `format` or `version` it does not know; whose `record`
  does not decode as its type; whose `kind` is not the record's (§ Kinds); whose keys are not
  ML-DSA-65 public keys; that needs more signatures than it lists keys; or whose `signers.account`
  is not the account the chain checks the record against (§ Kinds). Signatures are not checked on
  reading.
- **Meaning comes from the record.** What a tool shows of an operation is computed from `record`
  every time; `kind` is a check, and `notes` are shown as the creator's words, never as what the
  operation does.
- **Amounts.** The chain holds amounts as integers in base units, and this library holds no units.
  A summary writes each amount through the caller's text for it (value and token; every fee is in
  the native token, 0), so a tool shows amounts in its own units; without one, in base units with
  the token named when it is not the native one. Counts, heights, sizes and times are not amounts.
  A program account's creation and a call show what they pay in, and what it starts holding, token
  by token ([PG052](../../projects/programs/DECISIONS.md#pg052--a-program-instance-names-its-token-held-money-and-a-calls-payment-are-maps)).
  The built-in programs' own lines (terms, call arguments, params, state) take the same text: under
  the rules in force every program instance is of the native token.
- **Words.** A summary is also given as phrases, so a tool can say it in its own language: each
  title, headline, line label and line value is a key naming an English template, with its
  arguments, or data shown as it is (an amount in the caller's text, a number, a fingerprint, a
  name from the file). `summaryKeys()` lists every key with its English template; the English text
  is the same phrases said with that table. An argument is put in once and never read for
  placeholders again, so a name in a file holding `{amount}` shows as typed. A tool says a summary
  in another language only when it holds every key in it, each with exactly its English
  template's placeholders; otherwise it shows the whole summary in English. A key's template may be
  reworded; its placeholders and its meaning never change, and a different meaning is a new key.
  A program's own lines have no key yet.
- **Signatures.** A signature counts when it verifies under one of `signers.publicKeys` and that
  key has not been counted already; others are invalid (shown, never submitted). Only a signer
  signs, and each key once. With `moreRecords`, a key has signed once it has signed every record.
- **Merge.** Copies merge when everything but the signatures is identical, the unsigned `program` and
  `configBefore` included: a copy that would show otherwise is refused. The result keeps the valid
  signatures of each record, one per key, in `publicKeys` order. A copy saved by a tool that does not
  know one of those two fields carries none, and does not merge with a copy that has it: the signer
  signs with a tool that knows the field (lib-v4.1.0 or later for `program`, lib-v7.7.0 or later for
  `configBefore`).
- **Submit.** Only with `minSignatures` valid signatures; the node's network id must be
  `networkId`, and its block 0 hash `genesisHash` when one is named. The submitted record carries
  the valid signatures only; a batch's records are submitted one by one. Submitting again is harmless (the pool keeps one copy; the chain one
  transaction per payer and idempotent id).
- **Validity.** The record's validity window (`validationTsMin`…`validationTsMax`) is the deadline
  for every signer; the chain caps its length (`maxValidationTimespanSeconds`, default one day).
  An expired operation is made again: a change to the record is a new operation.

## Kinds

| `kind` | Record | Signed by (`signers.account`) |
|--------|--------|-------------------------------|
| `mint` | `T_DEFAULT` from genesis (0) to the reserve (1): the only way to mint | The genesis (admin) account, 0 |
| `transfer` | Any other `T_DEFAULT` | Its `fromWalletId` |
| `batch` | Two or more transfers (`record`, then `moreRecords`) from one account | Their `fromWalletId` |
| `new-account` | `T_NEW_USER` | Its `fromWalletId` |
| `account-update` | `T_USER_UPDATE` | Its `walletId`: the keys in force sign for the keys and threshold that replace them (and the first recovery set) |
| `domain-assign` | `T_DOMAIN_ASSIGN` | The registrar, 2 ([WIRE_SCHEMA § Domains](WIRE_SCHEMA.md#domains)) |
| `miner-producer-key` | `T_MINER_PRODUCER_KEY` | Its `walletId`: the account's keys certify (or clear) its producer key ([WIRE_SCHEMA § Miner producer keys](WIRE_SCHEMA.md#miner-producer-keys)) |
| `account-recovery` | `T_ACCOUNT_RECOVERY` | Its `walletId`, but its keys are the account's **recovery set** and its threshold ([WIRE_SCHEMA § Account recovery](WIRE_SCHEMA.md#account-recovery)) |
| `config-update` | `T_CONFIG` | The genesis account, 0 |
| `program-create` | `T_PROGRAM_CREATE` | Its `fromWalletId` |
| `program-call` | `T_PROGRAM_CALL` | Its `fromWalletId` |
| `beacon-certificate` | `T_BEACON_CERT` | The genesis account, 0 |
| `recovery` | `T_RECOVERY` | The recovery key set ([BEACON_AUTHORITY.md](BEACON_AUTHORITY.md)): no `account` |
| `genesis` | `T_GENESIS` | The genesis account, 0 |
| `record` | Any other type | Not checked |

## Batch

Several transfers from one account, reviewed and signed together (the desktop fee app pays a
round's recipients this way).

- `record` is the first transfer, `moreRecords` the others: 2 to 1,000 (`kMaxBatchTransfers`), each
  a `T_DEFAULT` from `signers.account` (not a mint), no two the same. Each has its own idempotent id;
  they share the validity window, the fee (each pays it) and, when given, the metadata.
- A key signs every transfer at once; the summary is the table — each recipient and amount, the
  totals per token, the fees.
- Each transfer is its own transaction: submitted one by one, admitted and applied on its own (the
  pool takes up to 1,000 pending per account), possibly in different blocks. A transfer the
  account cannot cover when it applies is refused alone; the creator checks the total against the
  balance.

## Genesis

Block 0 signed offline: the genesis keys never reach the beacon host.

- `record` is the genesis record (`T_GENESIS`); `moreRecords` the rest of block 0, in order — the
  fee, reserve, registrar and recycle accounts, then the genesis miners (`T_NEW_USER` from the
  genesis account, each). A reader refuses `moreRecords` in any other kind, and any record there
  but such an account.
- `networkId` and `signers` (account 0, the admin keys and threshold) are the genesis record's;
  `genesisHash` is empty (there is no block 0 yet).
- The genesis record's config names the network's start (`genesisTime`): nodes stay at slot 0
  until then. A late start is harmless (missed slots are charged within the first block's epoch
  only, as when miners come up after any start).
- `pp-beacon -d DIR --plan-genesis FILE [--start T] [--notes TEXT]` writes the plan from `DIR`'s
  `init-config.json`, certifying `DIR`'s beacon signing key (made if missing). `--start`: Unix
  seconds or `+N` seconds from now; default now.
- `pp-beacon -d DIR --init --genesis-op FILE` writes block 0 from a complete genesis operation; it
  refuses one certifying another beacon key, and one short of its quorum. The chain checks every
  record's signatures as it would those of a key-signed genesis.
- A re-genesis (`--import-state`) is still signed with `--genesis-key` on the beacon host.

## Config updates

A `config-update` carries the whole config, and the admin keys sign all of it, so where "the rest as in force"
comes from matters: a node that served a changed fee or issuance limit beside the setting asked for would have the
admins sign it. `op config-set` and `op programs-on` therefore read it only under a tip checked from block 0, as a
wallet does, never on a node's word:

- **`--genesis-hash` is required:** block 0's hash, as the admins know it. The node's block 0 must match.
- **What is read:** the config in force, the admin keys and the authority come from the authority trail under the
  signed tip (`verify::authorityAt`, `verifyTip`). The genesis account's balances come from its proof under that tip.
  Its attachment is taken as the node has it, but only if it matches the proof's hash. The signers are the admin keys
  as checked, unless `--signer-key` names them.
- **One at a time:** with an update pending, both refuse to make another (the chain would refuse it anyway).
- **What signers see:** `op show` lists every setting the update signs, always, and also the admin keys and the
  genesis account's attachment that it replaces. A baseline only marks what differs, old → new `[changed]`, and the
  output names it under "Compared against":
  - **The file's `configBefore`:** the config its creator read, carried unsigned. It is the creator's word, not
    checked by `op show`, and it holds no keys or attachment, so those show as "not compared".
  - **The signer's own read:** `op show FILE --genesis-hash H` with a node (`-b`/`--host`) reads the config, admin
    keys and attachment in force exactly as `op config-set` does (under a tip checked from block 0), and compares the
    update with that instead of the file.

  Sign after you have seen it against a node of your own. A change the creator left out of the file's comparison
  still shows its signed value in the full list, and your own read marks it.
- **Not listed:** the authority (recovery set, beacon certificate), the genesis account's domain and its balances.
  The update carries them, but a node refuses one that changes any of them (`ConfigTxHandler`), so they can only be
  as in force.
- **The network id stays:** an update whose config names another network than the file's `networkId` shows as
  `REFUSED`, its first line "NOT FOR THIS NETWORK". `op sign` refuses it, and `op submit` does not send it
  (`checkConfigNetwork`, also in `signedRecords`). `op config-set` and `op programs-on` never make one.

## Programs

Program accounts ([WIRE_SCHEMA § Programs](WIRE_SCHEMA.md#programs-records-24-and-25)) are made and called by the
records any account signs, so their operations are ordinary ones: `program-create` and `program-call`, signed by the
account that pays.

- **What a signer sees.** A program says how a person reads it
  ([PG031](../../projects/programs/DECISIONS.md#pg031--a-program-describes-itself-the-tools-know-no-program)):
  `op show` prints a creation's terms through the program the record names, and a call through the program in the
  file's `program` field, labelled as the creator's word. A call's file with no `program` (or one no tool knows) shows
  its method number and the size of its arguments.
- **Submit.** `op submit` reads the account's program from the node and refuses a call whose `program` names another,
  before anything is sent.
- **Switching on.** `op programs-on` makes the `config-update` the admin keys sign (§ Config updates); it takes effect at the next epoch
  start, as every config change. No network people use switches a program on before the programs project's phases pg5
  and pg6 are built (the L1 smoke's throwaway chain does, to test them): the programs built so far predate its settlement rules
  ([PHASES](../../projects/programs/PHASES.md), pg8).

`pp-client program …` makes them. Each creation or call signs with `-k KEY` and sends, or writes an operation file
with `-o FILE` for the account's signers; both take `--from ACCOUNT` (it signs and pays), `-f FEE`, `--valid-for`
(default 3600) and `--notes`. Every command reads the chain (`-b --host …`) but `statement`, `tree` and `owner …`,
which only sign and write files.

| Command | Does |
|---------|------|
| `program show ACCOUNT` | Its program, terms and state, as the node has them |
| `program statement -k KEY --domain D --sequence N (--content-hash H \| --names-leaf KEY --amount N [--other H]) -o FILE` | A signed statement, written as its bytes in hex |
| `program tree LEAVES -o FILE` | A tree file from a leaves file |
| `program series create --domain D --period-seconds P --deadline-seconds S --kept K --amount N [--start-slot S] [--grace-seconds G --bond B --late-fee F [--vault V]] [--id ID]` | A series (its period 0 starts two slots from now by default). With `--vault`, the vault is its cover: made next, then the bond ([PG047](../../projects/programs/DECISIONS.md#pg047--the-vault-joins-the-series-and-the-bond-as-built-and--96-is-amended)). With a bond, `--amount` is its rent ahead: the bond and every commitment are refused unless it pays its renewals through the next period's grace, the finality lag and the bond's check window ([PG046](../../projects/programs/DECISIONS.md#pg046--a-bond-is-bound-to-its-series-terms-and-its-series-lives-through-every-window)); top it up with a plain transfer |
| `program series commit --series S --tree FILE --last-sequence N [--period P] [--deposits N] [--final] [--pay N]` | A period's commitment: the period (by default the one the series has due, read from the node), the tree's root, total and depth; `--pay` a late one's fee; with a vault, `--deposits` how many of its deposits the commitments have credited (every one final before the period starts at least) |
| `program bond create --series S --statement-key K… --stake N [--faults …] [--prover-share P] [--pay-to A] [--release-delay-seconds S] [--check-window-seconds W] [--rent-periods R] [--amount N] [--id ID]` | A bond answering for a series that names it; its stake held. The series comes first: refused unless it is the signer's and names a bond, made at that id (`--id`, if given, must be it; [PG045](../../projects/programs/DECISIONS.md#pg045--a-bond-answers-only-for-a-series-of-its-own-owner)). The bond binds the series' terms as read (their hash), and the ledger checks the same and the series' rent ([PG046](../../projects/programs/DECISIONS.md#pg046--a-bond-is-bound-to-its-series-terms-and-its-series-lives-through-every-window)). With a vault the bond comes last and names it, and counts its timely challenges over the periods the series' terms and the network's answer window need; `--amount` above the stake pays its rent through the same windows |
| `program bond release --bond B` | Its stake back to its owner, after the final commitment and the delay |
| `program bond slash --bond B (--equivocation FILE FILE \| --debited FILE FILE --names N --names N [--link-state H --link-ids IDS] \| --sum-rule LEAF --tree FILE --period P \| --chain LEAF LEAF --tree FILE --tree FILE --period P --period P \| --missed \| --unanswered C)` | A slash as its prover, the share paid at once (an unanswered challenge's to its opener, its deposit back); on a slashed bond, `--unanswered` only settles the challenge. An owned leaf's faults ([WIRE_SCHEMA § Owned leaves](WIRE_SCHEMA.md#owned-leaves)): `--debited`, two statements naming one leaf (each `--names KEY,AMOUNT,DEBITED,LAST_AUTH,OTHER`), the later with the lower debited, across periods linked by the first leaf's chain state and ids; `--sum-rule`, an owned-leaf file whose leaf breaks the sum rule; `--chain`, two owned-leaf files of one chain, the first with its state, the later below the earlier's floor or debited |
| `program bond settle --bond B [--tree FILE]` | A slashed bond's rest paid out once every commitment stood its check window; with the last good commitment's tree, one distribution per shard |
| `program challenge open --bond B (--statement FILE [--holds KEY --amount N [--debited N --last-auth H] [--other H] [--target-period P --state H --ids IDS]] \| --credited --payer-say FILE --purpose FILE --consent FILE (--statement FILE --amount N --debited N [--other H] \| --payer-leaf LEAF --period P --tree FILE) \| --vault-deposit N --for ID --ref-nonce H --amount N --consent FILE) [--deposit N] [--id ID]` | A challenge: the statement is not committed, or its leaf does not hold what it names (with `--target-period`, an owned leaf held to its leaf of a later period, [PG036](../../projects/programs/DECISIONS.md#pg036--a-balance-is-held-to-in-every-later-period)); or, `--credited`, a credit the payer's say made is not in the payee's leaf of the debit's period ([PG039](../../projects/programs/DECISIONS.md#pg039--each-owned-leaf-lists-the-credits-of-its-period)): the debit shown by its statement or by the payer's leaf; or, `--vault-deposit`, a deposit of the bond's vault is not in its payee's leaf with at least `--amount`, in the commitment that first counts it |
| `program challenge answer --challenge C (--tree FILE \| --owned LEAF --tree FILE \| --later FILE --amount N [--debited N --last-auth H] [--other H] [--later-key KEY]) [--owner-say FILE]` | The answer: the leaf's path in the commitment; an owned leaf opened (a holds challenge's, or a credited one's payee leaf with the credit in its list); or a later statement. `--owner-say` is the owner's say for a debited that grew since the statement ([PG033](../../projects/programs/DECISIONS.md#pg033--no-leaf-is-lowered-without-its-owner)) |
| `program owner key --ids IDS --state H [--periods N]` | An owned leaf's key and salt in each period, from its chain state ([PG041](../../projects/programs/DECISIONS.md#pg041--a-leafs-salt-comes-from-a-chain-state-only-its-owner-reveals)) |
| `program owner leaf --ids IDS (--state H \| --salt H) --amount N [--debited N] [--last-auth H] [--credit ID:N…] [--credited-before N] [--content H] -o FILE` | An owned-leaf file; `--credit auth:AUTH_ID:N` names a credit by the authorization that made it; `--credited-before` defaults to what the sum rule gives |
| `program owner authorize -k KEY --series S --domain D --ids IDS (--state H \| --salt H) [--prev-debited N] --decrease N (--purpose H \| --credit-to IDS --credited N [--nonce H] --purpose-out FILE \| --payout VAULT,AMOUNT,DESTINATION) -o FILE` | The owner's say lowering its leaf: the signed authorization with the key, salt and ids that show the owner; prints its id (the leaf's `lastAuth` once applied) and, with `--credit-to`, the credit's id; `--payout`, a withdrawal through a vault |
| `program owner delegate -k KEY --series S --delegate PUB --expiry-slot N -o FILE` | A delegation: the delegate's key consents for the party until the slot |
| `program owner consent -k KEY --series S --credit-id H [--delegation FILE] -o FILE` | A payee's consent to a credited challenge of one credit, signed by the payee or its delegate; `--credit-id` is the id, or `auth:AUTH_ID`, or `deposit:VAULT:NUMBER` |
| `program distribution create --tree FILE --pot N [--amount N] [--id ID]` | A pot paid out over a tree's amounts |
| `program claim --distribution D --tree FILE --salt H (--key-index I \| --claim-key KEY [--claim-pub PUB] --to A) [--hold-payee ID --hold-expiry SLOT]` | A leaf's share: from the account holding the key (its key at index I signs), or with the key itself, paid to A; with `--hold-payee`, a hold claimed by its payer (the payee's Account ID and the expiry rebuild its key) |
| `program vault create --series S --deposits-kept N --payouts-kept N [--min-deposit N] [--amount N] [--id ID]` | A vault for a series that names it (and a bond), made before the bond; `--amount` is its rent ahead ([WIRE_SCHEMA § The vault](WIRE_SCHEMA.md#the-vault)) |
| `program vault deposit --vault V --amount N (--for ID --ref-nonce H \| --reference H)` | A deposit for a leaf owner (Account ID or public key) and the nonce its holder gave, or the reference itself. Deposits are numbered from 0 in order: `program show` gives how many are recorded |
| `program vault withdraw --vault V --owner-say FILE --amount N --to A (--statement FILE --leaf-amount N --other H \| --owned LEAF --tree FILE --period P)` | A payout the leaf's owner signed (`owner authorize --payout`), with the holder's debit statement or the lowered leaf in its period's tree |
| `program vault return --vault V --deposit N (--keep K \| --amount A)` | The owner queues part of a deposit back to its sender, paid after the next commitment's check window: what stays of it not returned (`--keep`), or what goes back (`--amount`, read against the deposit on the node) |
| `program vault pay --vault V --payout N` | A payout paid once its period's commitment stood its check window, no timely challenge at or below it open |
| `program vault redirect --vault V --payout N --to A --owner-say FILE --owner-key KEY [--owner-pub PUB]` | An owed withdrawal re-pointed, signed by its leaf's owner |
| `program vault refund --vault V --deposit N` | After a drain or a close, a deposit no good commitment counts back to its sender |
| `program vault close --vault V [--tree FILE]` | After the series' final commitment and the bond's release delay: what the vault doesn't owe goes into distributions over the final tree (`--tree` for a deep one); the bond releases only after |

Two files carry what the proofs are built from:

- A **statement file** is a statement's bytes ([WIRE_SCHEMA § Shared formats](WIRE_SCHEMA.md#shared-formats-statements-leaves-the-tree))
  in hex.
- A **tree file** (`format` `pp-ledger-tree`, `version` 1) lists the tree's leaves (`key`, `contentHash` in hex,
  `amount`) with its `root`, `total` and `depth`. A reader builds the tree again from the leaves and refuses the file
  when they don't make its root; every path is built from it. A **leaves file**, one leaf a line (`#` comments), makes
  one: `statement,FILE` (a statement's leaf), `claim,SALT,ID,AMOUNT[,CONTENT]` (a claim leaf; ID an account id in hex
  or a public key, hex or a `.pub` file), `owned,FILE` (an owned-leaf file's leaf) or `leaf,KEY,CONTENT,AMOUNT`.

An owned leaf's owner keeps more, each file JSON with `format` and `version` 1 (`IDS` is `claim:ACCOUNT_ID`, the
account id or a public key, or `hold:PAYER:PAYEE:EXPIRY_SLOT`):

- An **owned-leaf file** (`pp-ledger-owned-leaf`): one owned leaf of one period, opened: `ids`, `salt` (and its chain
  `state`, when known), `key`, `amount`, `debited`, `lastAuth`, `creditedBefore`, `credits` (`id`, `amount` each) and
  `content`. A reader refuses one whose `key` its ids and salt don't make.
- An **owner's-say file** (`pp-ledger-owner-say`): a signed `authorization` in hex, its `authorizationId`, the
  owner's `publicKey`, and the `salt` and `ids` that show the key is the owner's.
- A **delegation file** (`pp-ledger-delegation`): `series`, the party's `publicKey`, the `delegate`'s key,
  `expirySlot` and the party's `signature`.
- A **purpose file** and a **consent file** are bytes in hex: the credit's purpose opened (payee ids, credited, nonce)
  and the consent ([WIRE_SCHEMA § Owned leaves](WIRE_SCHEMA.md#owned-leaves)).

## Commands

`pp-client op …` ([SETUP.md § Client](../ops/SETUP.md#client)):

| Command | Does | Node |
|---------|------|------|
| `op transfer --from A --to B --amount N [--token T] [--meta TEXT] -f FEE -o FILE` | A transfer from A (of token T; default 0, the native token), carrying TEXT as its `meta` when given (a payment's reference) | When not given `--network-id` and `--signer-key` |
| `op mint --amount N -f FEE -o FILE` | A mint (genesis → reserve) | Same |
| `op new-account --from A --id ID --account-key K… [--account-min-signatures N] --amount N [--domain NAME] -f FEE -o FILE` | A new account, funded by A, that N of its keys sign for (default 1); an issued one may carry its domain (from the registrar) | Same |
| `op assign-domain --account A --domain NAME -f FEE -o FILE` | Issued account A's domain (4–7 letters, once), signed by the registrar | Same |
| `op miner-producer-key --account A (--producer-key K \| --clear) -f FEE -o FILE` | A's miner producer key: the one key A's miner host signs blocks and sign-ins with; `--clear`: A's keys sign again | Same |
| `op update-keys --account A --new-key K… [--new-min-signatures N] -f FEE -o FILE` | A's keys and threshold replaced (default: all new keys); the rest of A's meta as the node has it | Always |
| `op set-recovery --account A (--recovery-key K… [--recovery-min-signatures N] --delay-seconds S \| --none) -f FEE -o FILE` | A's recovery set (N of the keys, default 1) and delay: named by A's keys when A has none; after that a change signed by A's recovery set (`--none` removes it) | Always |
| `op recover --account A --new-key K… [--new-min-signatures N] -f FEE -o FILE` | A's recovery set announces A's next keys; A is frozen until they take over (the first epoch start after A's delay); A pays the fee | When not given `--network-id` and `--signer-key` |
| `op withdraw-recovery --account A -f FEE -o FILE` | A's recovery set withdraws the recovery announced: A's keys sign again | Same |
| `op batch --from A --payments CSV [--meta TEXT] -f FEE -o FILE` | A batch from A: a transfer per CSV line `to,amount[,token]` (`#` comments), each paying FEE and carrying TEXT | When not given `--network-id` and `--signer-key` |
| `op wrap TX-FILE -o FILE` | An operation of a record made by `mk-beacon-cert`, `mk-recovery`, `mk-tx`, … (its signatures dropped) | Same; a recovery always needs `--signer-key` |
| `op show FILE [--genesis-hash H]` | What it does (its title, then one sentence naming what decides it: amounts, accounts, keys), every line it signs, its deadline, who signed (key fingerprints), whether complete; a config update against the config in force read from a node with `--genesis-hash` (§ Config updates) | Only with `--genesis-hash` |
| `op sign FILE -k KEY [-o OUT]` | Add a signature (replaces FILE unless `-o`) | No |
| `op merge FILE… -o OUT [--force]` | Merge signed copies (`--force` replaces OUT) | No |
| `op programs-on --genesis-hash H --program NAME\|ID… -o FILE` | A config update switching programs on (`series`, `bond`, `challenge`, `distribution` or an id), the rest of the config as in force (§ Config updates), signed by the admin keys | Always |
| `op config-set --genesis-hash H --heartbeat-slots N -o FILE` | A config update changing the settings named (`--heartbeat-slots`: slots of lag before an empty block is due, at most an epoch), the rest of the config as in force (§ Config updates), signed by the admin keys | Always |
| `op submit FILE` | Submit a complete operation (`-b --host <relay or beacon>`); a batch transfer by transfer, reporting any refused; not a genesis (§ Genesis); a `program-call` only when the account runs the program the file names | Yes |

Creators take `--valid-for SECONDS` (default 86400; the window opens a minute before now),
`--notes`, and, offline, `--network-id`, `--genesis-hash`, `--signer-key` (repeat) and
`--min-signatures` (default: all keys). With a node they read the network id, block 0's hash and
the signing account's keys and threshold from it (the account's recovery set for what that set signs).

A key's **fingerprint** is the first 8 bytes of BLAKE2b-256 of the raw public key, as 16 lowercase
hex digits in groups of four (`8c1b-ed17-c668-92a4`): what signers compare. It is the card's
fingerprint ([pp-specs `contracts/sharing/CARD.md`](https://github.com/people-post/pp-specs/blob/main/contracts/sharing/CARD.md)),
so the same key shows the same fingerprint here, on its key card and in the apps.
