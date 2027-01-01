# Ledger & block wire schema

Canonical description of the live account ledger and block/transaction wire
format. This document matches the code under `src/ledger/` and `src/chain/`.
There is **no backward compatibility** with earlier block versions: a network moves to a new format only by a new
genesis, and a node started on blocks of another format refuses them and leaves them as they are. The formats by
library tag: [RELEASE.md § Formats by library version](../ops/RELEASE.md#formats-by-library-version).

Related: [DESIGN.md](../product/DESIGN.md) (product overview), [LEDGER_STORAGE.md](LEDGER_STORAGE.md)
(on-disk volumes), [LEDGER_TOPOLOGY.md](../architecture/LEDGER_TOPOLOGY.md) (RPC / STATUS),
[BEACON_AUTHORITY.md](BEACON_AUTHORITY.md) (certificates, signed tips, adoption).

## Encoding

| Layer | Format |
|-------|--------|
| Consensus / disk | Binary LTS via `OutputArchive` / `InputArchive` (big-endian integers; length-prefixed strings) from pp-cpp-common |
| Nested payloads | `binaryPack` / `binaryUnpack` |
| Digests on wire | **Raw 32-byte** SHA-256 (`utl::sha256Raw`), not hex |
| JSON / HTTP / CLI | Display only; binary fields use `toJsonSafeString` (`0x` + hex when needed) |
| RPC frame | `u32` BE length + `Client::Request` / `Response` payload (version 2: `deadlineMs`, `retryAfterMs` — [AMP_TRANSPORT.md § Protocol](AMP_TRANSPORT.md#protocol)) |

Genesis `previousHash` is `utl::zeroHash()` (32 zero bytes).

## Block

`Ledger::Block::CURRENT_VERSION` is the on-disk/header version prefix: **11** (7: state roots commit
to account attachments, account leaf v2; 8: `finalAt`; 9: `producerSignatures`; 10: miner producer
keys, account leaf v3; 11: [programs](#programs-records-24-and-25) — records 24 and 25, the wallet's
`pledgedTo` (reserved), `T_END_USER`'s destination, account leaf v4). A block of another version is not read.

### Header (hashed)

Block hash = `SHA-256(headerToString())` where `headerToString` packs:

| Field | Type | Notes |
|-------|------|-------|
| `version` | `uint16` | `CURRENT_VERSION` |
| `index` | `uint64` | Height |
| `timestamp` | `int64` | Unix seconds; the seal time, in `[slotEnd, slotEnd + window)` ([Slot timing](#slot-timing)) |
| `previousHash` | 32 bytes | Parent digest |
| `slot` | `uint64` | Consensus slot |
| `slotLeader` | `uint64` | Account id elected for the slot |
| `epoch` | `uint64` | Must equal `epochFromSlot(slot)` |
| `txIndex` | `uint64` | Cumulative tx count before this block |
| `txRoot` | 32 bytes | Commitment to body |
| `stateRoot` | 32 bytes | Post-apply account state |
| `stakeSnapshotHash` | 32 bytes | Stake set used for leader election |
| `epochSeed` | 32 bytes | Epoch lottery seed (same for all blocks in an epoch) |
| `finalAt` | `int64` | Unix seconds from which this block and every block below it are final ([Config updates](#config-updates)) |

Full block LTS for disk also appends the body after the header fields (`Block::ltsToString`,
version **9**; other versions are refused). Hash does **not** include the body bytes directly.

### Body

- `records`: ordered list of `Record` (see below), committed by `txRoot`.
- `committee`: in the **first block of an epoch**, the stakeholders `{id, stake}` the epoch elects
  leaders from, sorted by id — the preimage of `stakeSnapshotHash`; empty in every other block.
  Checked in every admission mode (`chain_block::validateBlockCommittee`): a node warming up from a
  checkpoint, which holds only some accounts, takes each epoch's leaders from it.
- `producerSignatures`: the slot leader's signatures, as it held its signing keys before the block —
  its producer key alone (one signature) when it has one, else its keys and `minSignatures`
  ([Miner producer keys](#miner-producer-keys)) — over

  ```
  "pp-ledger/block-producer/v1" || pack(networkId) || pack(block hash)
  ```

  Only the account elected for a slot produces its block: the leader is public, so a block anyone
  sealed from public chain data in its name is refused. Checked in Full admission, on every node
  (`Chain::checkProducerSigned`); the miner signs right after the seal. Empty only in blocks with no
  producer (genesis, import blocks). Not hashed, and not counted in `maxBlockBytes` (at most one
  signature per key that signs for the leader). A producer key a block certifies signs from the next
  block.

### Commitments

| Root | Domain / rule |
|------|----------------|
| `txRoot` | `SHA-256("pp-ledger/txroot/v1" \|\| pack(each binaryPack(record)))` |
| `stateRoot` | O(1) root of the **account sparse Merkle tree** (depth 64 over `accountId`). Leaves are `SHA-256("pp-ledger/account-leaf/v4" \|\| pack(id, wallet, blockId, attachmentHash))`, where `attachmentHash` = `SHA-256("pp-ledger/attachment/v1" \|\| meta)` over the account's attachment (`UserAccount.meta`, canonical bytes) as its last write recorded it — so the root covers the whole account, profiles included (beacon-authority B031). The attachment itself stays in that record, in the block log; a renewal must carry it unchanged (checked against the hash). Updates are path-copied O(depth) per touched account — never a full-account scan, including at checkpoints. |
| `stakeSnapshotHash` | `SHA-256("pp-ledger/stake/v1" \|\| pack(id, stake)…)` stakeholders sorted by id |
| `epochSeed` | See [Epoch seed](#epoch-seed) |

`Chain::sealBlock` applies records once to the tip `AccountBuffer`, then sets
`stateRoot`, `finalAt` and `hash`. The matching `addBlock` persists without re-applying.
Validation of received blocks still applies on `addBlock` and checks `stateRoot`
against the live tree root (O(1)) and `finalAt` against the rule (a node holding no block below
its first checks only that it is not earlier than the block's own term).

Genesis: `index=slot=slotLeader=epoch=txIndex=0`, empty stake snapshot, genesis
`epochSeed`, then records: `T_GENESIS`, then `T_NEW_USER` for fee, reserve,
registrar and recycle (in that order: fee first, since the others pay their fees
into it; only reserve is funded), and any **genesis miners** — `T_NEW_USER` from
genesis into the issued range with a positive stake and the exact fee (and the producer key
its entry names, if any: [Miner producer keys](#miner-producer-keys)). Reserve
amount + all stakes + all fees equal the initial supply. Genesis miners are the stake at start: system accounts never count.

An **importing genesis** (a re-genesis, [BEACON_AUTHORITY.md § Importing genesis](BEACON_AUTHORITY.md#importing-genesis))
holds `T_GENESIS` only, its meta carrying `hasImport` and the import; no supply rule. Blocks 1 … *k*
— the import span — hold `T_IMPORT` records only, at slot 0, no leader, epoch 0, stamped at genesis
time, with the empty stake snapshot, the genesis seed and no committee, each within `maxBlockBytes`;
no slot, leader, timing or body-policy checks apply to them, and they take no stake snapshot, so the
first produced block takes epoch 0's from the imported accounts.

## Transaction record

```text
Record { type: uint16, data: bytes, signatures: bytes[] }
```

`data` is `binaryPack` of the typed payload (`TxDefault`, `TxGenesis`, …).

### Signing message

Signatures are ML-DSA-65 over:

```text
binaryPack(type, networkId, data)
```

(`Ledger::Record::makeSigningMessage`). `networkId` comes from
`BlockChainConfig.networkId` in genesis (also returned on STATUS when set).
Changing `type` or replaying onto another network invalidates signatures.

### Live types

| Id | Name | Role |
|----|------|------|
| 0 | `T_DEFAULT` | Transfer |
| 1 | `T_GENESIS` | Genesis config + genesis account |
| 2 | `T_NEW_USER` | Register / fund account |
| 3 | `T_CONFIG` | Config update |
| 4 | `T_USER_UPDATE` | Account self-update |
| 5 | `T_RENEWAL` | Miner renew |
| 6 | `T_END_USER` | Miner close |
| 7 | `T_DOMAIN_ASSIGN` | The registrar gives an issued account its domain ([Domains](#domains)) |
| 16 | `T_MINER_REGISTER` | Account registers as a miner ([Miner registration and liveness](#miner-registration-and-liveness)) |
| 17 | `T_MINER_REVOKE` | Account revokes its miner registration |
| 18 | `T_BEACON_CERT` | Admin set certifies the next beacon generation ([BEACON_AUTHORITY.md](BEACON_AUTHORITY.md#later-generations--t_beacon_cert-record-18)) |
| 19 | `T_RECOVERY` | Recovery set announces a new admin set, applied `delayEpochs` later ([BEACON_AUTHORITY.md](BEACON_AUTHORITY.md#recovery--t_recovery-record-19)) |
| 20 | `T_IMPORT` | Re-genesis: one account of the predecessor network, in an import block; unsigned, fee 0 ([BEACON_AUTHORITY.md § Importing genesis](BEACON_AUTHORITY.md#importing-genesis)) |
| 21 | `T_ACCOUNT_RECOVERY` | An account's recovery set announces its next keys (the account frozen until they apply), withdraws that, or changes itself ([Account recovery](#account-recovery)) |
| 22 | `T_BEACON_SEED` | The beacon reveals its seed contribution for the next epoch ([Record 22](#t_beacon_seed-record-22)) |
| 23 | `T_MINER_PRODUCER_KEY` | Account certifies (or clears) its miner producer key ([Miner producer keys](#miner-producer-keys)) |
| 24 | `T_PROGRAM_CREATE` | Makes a program account ([Programs](#programs-records-24-and-25)); refused while the network has no program on |
| 25 | `T_PROGRAM_CALL` | Calls a program account's method; the record carries what the call did ([Programs](#programs-records-24-and-25)); refused while the network has no program on |


Ids 8–15 are reserved for name-directory / attachment (`docs/product/NAME_DIRECTORY.md`);
not installed in `RecordHandler`.

### Config updates

`T_CONFIG` (signed by the genesis quorum, fee `0`) carries a full
`GenesisAccountMeta`: the next `BlockChainConfig` and the genesis account.

- **The config applies at the next epoch boundary.** A `T_CONFIG` in a block of
  epoch *e* is pending until the first block of epoch *e + 1*, which is checked
  and applied under the new config. Everyone sees a change for the rest of its
  epoch before it binds.
- **One pending update at a time.** A `T_CONFIG` is refused while another is
  pending, so at most one config takes effect per epoch. Limits held in the
  config follow the same rule, so a raised limit cannot be used in the epoch
  that raised it.
- **The genesis account (keys, rotation) is replaced at once.**
- Fields that may not move: `genesisTime`, `slotDuration` and `slotsPerEpoch` — slot timing
  is fixed at genesis (the slot schedule is set once from it; slot and epoch numbering stay
  continuous for every node). `networkId` is fixed at genesis too: records and producer signatures are checked under
  the config's id, the beacon authority's under the genesis id, so the two stay one
  ([B040](../../projects/beacon-authority/DECISIONS.md#b040--a-config-update-cannot-change-the-network-id); a
  library rule from `lib-v7.8.0`, [RELEASE § Networks and formats](../ops/RELEASE.md#networks-and-formats)).
- **Liveness limits** (beacon `--init` and every `T_CONFIG`): `heartbeatSlots ≤ slotsPerEpoch`
  (`0` = no heartbeats), so an idle chain still gets a block every epoch; `minerDueAfterSlots`
  is `0` (never due) or at least 12 hours of slots (`⌈43200 / slotDuration⌉`), so miners do not
  owe an empty block in nearly every slot they lead. Code: `chain_tx::validateLivenessSettings`.
- **The finality bound** (beacon `--init` and every `T_CONFIG`; [projects/finality](../../projects/finality/DESIGN.md)):
  `finalitySeconds` from 3600 (an hour) to 2 592 000 (30 days); 86 400 (a day) by default at
  `--init`. Each block's header carries **`finalAt`** ([projects/finality](../../projects/finality/DECISIONS.md)
  FN007): the later of the block below's `finalAt` and the block's slot start plus the bound in force
  at its epoch (block 0: its slot start plus genesis's bound). A change binds blocks committed under
  it only, so a raised bound never reopens a final block; the running maximum makes finality
  prefix-closed, so a lowered one never makes a block final before the ones under it. The producer
  sets it at seal; every node checks it with `stateRoot` and refuses a block with another value. A
  node's **finalized height** is the highest block whose `finalAt` has passed by its own clock
  (corrected by its upstream within 15 s; none while past that, [LEDGER_TOPOLOGY.md § Time and slots](../architecture/LEDGER_TOPOLOGY.md#time-and-slots));
  a client reads the same from headers a signed tip vouches for, by the tip block's slot start
  (`verify::finalUnderTip`, projects/finality FN009), or from the beacon's statement beside the
  tip, which names that block (`STATUS.signedFinal`, `verify::finalOfTip`, FN010;
  [BEACON_AUTHORITY.md § Signed final block](BEACON_AUTHORITY.md#signed-final-block)). Nodes never undo a final block on
  their own ([BEACON_AUTHORITY.md § Rewind](BEACON_AUTHORITY.md#rewind)). Code:
  `chain_tx::validateFinality`, `Chain::expectedFinalAt`, `Chain::checkFinalAt`, `Chain::finalizedHeight`.
- **A genesis renewal carries the config state.** Genesis meta (`GenesisAccountMeta`, version
  16) is `config`, `genesis`, a pending section (`hasPending`, `pending` = activation epoch +
  config), `authority` (below), and an import section (`hasImport`, `import` — a re-genesis's
  `T_GENESIS` only; `T_CONFIG` and renewals carrying one are refused). `T_GENESIS` and `T_CONFIG` carry no pending section (a
  `T_CONFIG`'s `config` is the update). A genesis `T_RENEWAL` — what a node starting from its
  checkpoint reads — must carry the config in force for its block, if an update is still pending
  (its epoch has not come) that update in the pending section, the authority in force, and the
  admin set in force (the genesis account's keys, threshold and key type) — all as the block's
  epoch holds them, so a renewal in a recovery's apply epoch carries the new admin set. The slot
  leader signs renewals (as it signs its blocks: [Miner producer keys](#miner-producer-keys)): it
  re-records the admin set, it never chooses it. Validators refuse
  anything else.
- **A config update cannot change the authority:** a `T_CONFIG`'s `authority` must equal the one
  in force.

### Chain authority

The genesis meta's `authority` — recovery set, beacon certificate in force, any pending recovery
— is set by `T_GENESIS` and changed only by `T_BEACON_CERT` and `T_RECOVERY` (a `T_CONFIG`
replaces the admin set, not the authority). Those records, the beacon's signed tips and how nodes
adopt blocks under them are specified in [BEACON_AUTHORITY.md](BEACON_AUTHORITY.md).

## Account / ledger model

- **Account-based**, multi-token `map<tokenId, int64>` balances (not UTXO).
- Account id ranges (`AccountIds.h`):

  | Range | Kind | Created by | Rules |
  |-------|------|------------|-------|
  | `[0, 1<<20)` | **System** — Genesis `0`, Reserve `1`, Registrar `2`, Fee `3`, Recycle `4`; rest reserved | Genesis block only | Never terminated (`T_END_USER` refused); renewal fee must be `0` (genesis included: it issues the native token, so a fee would be minted) |
  | `[1<<20, 1<<30)` | **Issued** (token issuers, operator-created accounts) | Registrar | Normal renewal / termination; issues the token whose id is its own (below) |
  | `[1<<30, 1<<63)` | **Users** | Any funded account except genesis | Normal renewal / termination |

  Account ids stay below 2⁶³: the state tree's keys from there up are [domains](#domains)'.

  **Custom tokens.** An issued account issues one token, the one whose id is its account id: it
  sends it without holding it, and its balance of it goes negative — minus the supply outstanding
  (`AccountBuffer::issuesToken`; admission checks the same). Every other balance, and every
  balance of a user account, stays at or above `0`. Fees are always native, so an issuer keeps a
  native balance for its renewals: one that cannot pay is ended, and its balances (the negative one
  included) go to the recycle account.

  Every `T_NEW_USER` after genesis pays at least the meta-size fee plus the
  one-time `newAccountFee` (chain config, may be `0`); genesis-block records pay
  exactly the meta-size fee. Fees are paid in advance: the meta-size fee at
  creation (the same formula as renewal) covers the first period, until the
  account's renewal falls due; each renewal pays for the period after it.

  System ids follow a token's life: minted (genesis), held (reserve), spent on
  new issued accounts (registrar), collected (fee, recycle). After genesis the
  genesis account creates no accounts and transfers only to reserve: every
  transfer out of genesis mints, so new supply has one path (genesis → reserve).
  Net issuance per epoch (amount + fee) is capped by `maxIssuancePerEpoch`,
  measured against genesis's balance at the epoch's first block.

  System ids 5 … 2²⁰−1 are reserved and **no rule creates them**: the genesis
  block can hold only the four system accounts above (records 1–4) and genesis miners
  (issued range), and `NEW_USER` into the system range is refused after
  genesis. Adding a system account is a protocol change — a constant in
  `AccountIds.h` plus code for its role and an explicit creation rule (e.g. a
  `T_CONFIG` from the genesis quorum at an activation epoch) — not a config
  setting.

- Renewal re-records an account's state in a recent block so old blocks can be
  dropped after a checkpoint; every account, system ones included, must renew
  when due: an account last written before block `maxBlockIdForRenewal(x)` is due in block *x*,
  where the cut-off is the newer limit of `x - checkpoint.minBlocks + 1` and the first block at or
  after `slotStart(x.slot) - checkpoint.minAgeSeconds` (`calculateMaxBlockIdForRenewal`; the
  block's slot time, never a node's clock). The slot leader signs renewals (with its producer key when it
  has one), so a renewal re-records
  the account **as it is**: its keys, threshold, key type and meta must equal the committed ones
  (the meta recorded at the account's last write); only the renewal fee leaves its balance. That fee
  is **exactly** the account's renewal fee (`calculateMinimumFeeForAccountMeta` on its committed
  meta), never the leader's choice, and the renewal is valid only when the account's native balance
  covers it (a program account's native balance above its `held`: [Programs](#programs-records-24-and-25)).
  Only a **due** account is renewed or ended: none before the first cut-off
  (`maxBlockIdForRenewal` 0), and an account written at or after the cut-off is not due (the
  checkpoint's genesis renewal excepted). Changing them takes the account's own `T_USER_UPDATE`, signed by the keys in force: it replaces the
  keys, threshold and meta (and names the account's first recovery set: [Account
  recovery](#account-recovery); refused while a recovery is announced), and pays its fee from the account's native balance **as the chain has
  it** — balances in its meta are ignored, so renewals or transfers landing between its making and
  its inclusion do not void it (refused when that balance cannot pay the fee). An account that cannot pay its renewal fee is ended
  instead (`T_END_USER`, fee `0`): its `meta` carries the balances it leaves and the account they go to
  (packed `{map<tokenId, int64> balances, uint64 to}`, exact bytes). `to` is the recycle account, or, for
  a program account, the account its `onEnd` names while that account exists; Full checks both against the
  account, so the leader chooses neither, and a node that does not hold the account still credits `to`.
  A leader lists the due records in the order they apply, each made for the state the ones before it leave
  (an ended account credits another, which may be due later in the list).
- **Due renewals may wait** when they do not fit the block's limits (beacon-authority B035): a
  block that leaves a due renewal out holds renewals (`T_RENEWAL`, `T_END_USER`) only — at least
  one — and at most a `T_BEACON_CERT`; every other block renews every account due. Leaders take
  them genesis and system accounts first, then by id, while they fit.
- Live state is an in-memory `AccountBuffer`; durable history is the block log.
- **Checkpoints** are where a miner can start (BLOCK_PIPELINE § Checkpoints and late join): block
  *C* is **eligible** when it is the first block of its epoch, at least `checkpoint.minBlocks`
  after the current one, and the current one's block is more than `checkpoint.minAgeSeconds` older
  than the slot of block *C−1* — so every account last written before the current checkpoint was
  due by then. An eligible block **is** the next checkpoint when it opens with the genesis renewal
  (due or not): config, pending update, admin set and authority. It may only when no account last
  written before the current checkpoint still waits for its renewal (Full validation, state before
  the block); otherwise the genesis renewal waits (it may not appear elsewhere in an eligible
  block), and the checkpoint with it, to a later epoch start (B035). The newest two are kept;
  `STATUS.checkpointId` is the older, where a joining miner starts.
- <a id="block-size"></a>**Block size** (B034): a block's packed bytes (`Block::ltsToString`, as
  stored and sent) may not pass `maxBlockBytes`, nor its records `maxTransactionsPerBlock` —
  renewals included. `maxBlockBytes` is at most 4 MiB (what the RPC carries in one message,
  [AMP_TRANSPORT.md](AMP_TRANSPORT.md#protocol)) and leaves room for the largest record:
  `maxCustomMetaSize` + 256 KiB (keys, signatures, fields) + 64 KiB (header) ≤ `maxBlockBytes`
  (`chain_tx::validateBlockLimits`, at `--init` and every `T_CONFIG`).
- A transfer (`T_DEFAULT`) cannot pay its own account.

`BlockChainConfig` (embedded in genesis meta, `GenesisAccountMeta::VERSION` **16**)
includes slot timing, fees, checkpoint policy, `networkId`, `heartbeatSlots`
(empty-seal lag; `0` disables), issuance and account fees, the miner settings
([Miner registration and liveness](#miner-registration-and-liveness)), `maxBlockBytes`
([Block size](#block-size); version 11), `finalitySeconds` ([Config updates](#config-updates);
version 14), and `programs` ([Programs](#programs-records-24-and-25); last, version 16).

## `T_BEACON_SEED` (record 22)

`{epoch, reveal}` (`TxBeaconSeed`; `reveal` 32 raw bytes). Signed by the certified beacon key,
no fee. The certificate in force commits to a hash chain: `seedAnchor` = `H^N(s)`,
`H(x) = SHA-256("pp-ledger/beacon-seed/v1" || x)`, `N` = `seedChainLength` (1 to 100000),
valid from `seedAnchorEpoch` ([BEACON_AUTHORITY.md](BEACON_AUTHORITY.md#seed-chain)).

- Valid only in a block of epoch `tx.epoch − 1`, with `seedAnchorEpoch < tx.epoch ≤
  seedAnchorEpoch + N`.
- `reveal` = `H^(N − (e − seedAnchorEpoch))(s)` for `e = tx.epoch`: `H` applied
  `e − seedAnchorEpoch` times gives the anchor.
- At most one per epoch, and at most one per block; allowed in a renewals-only block.
- A certificate with an empty `seedAnchor` accepts none: every epoch's seed is the absent one.
- CheckpointReplay records it without checking it (the source is trusted there); Full checks it.

## Epoch seed

Public 32-byte seed for the SlotCommittee lottery, committed on every block
header (`epochSeed`). Same value for all blocks in an epoch. It carries no
block hash and no stake hash, so no block producer can steer it: the only
input after epoch `E-1` begins is the beacon's reveal, which the beacon
committed to in advance ([Record 22](#t_beacon_seed-record-22)).

Implemented in `consensus::EpochSeed` + `Chain::ensureEpochSeed` / `sealBlock`:

| Epoch | Derivation |
|-------|------------|
| `0` | `SHA-256("pp-ledger/epoch-seed/genesis/v1" \|\| len(networkId) \|\| networkId \|\| genesisConfigDigest \|\| 32×0)` |
| `E>0` | `SHA-256("pp-ledger/epoch-seed/v2" \|\| E \|\| len(networkId) \|\| networkId \|\| seed(E-1) \|\| present \|\| reveal)` |

`present` is one byte, `1` with the 32-byte `reveal` of epoch `E` following it, `0`
with nothing after it (the beacon's chain is empty, exhausted, or no reveal was
recorded). `seed(E-1)` is the seed of the previous epoch whether or not it had
blocks: seeds chain through any run of empty epochs, each from the one before, up to
**`kMaxEmptyEpochs` (1024)** in a row after the last block's epoch; past that no seed is
derived and the chain stops. Once a block of `E` is held, `E`'s seed is read from its
header, not derived again.

Validators reject blocks whose `epochSeed` ≠ the locally derived/installed seed
for that epoch. The seed of `E` is fixed once the reveal for `E` is on chain (during
`E-1`); an unrecorded reveal means the "absent" seed.

## Leader election (live)

Implemented in `consensus::SlotCommittee` (beacon-centered schedule; **not**
classic Ouroboros / stake-weighted VRF on blocks):

1. Stakeholders = **registered miners** ([Miner registration and liveness](#miner-registration-and-liveness)):
   non-system accounts (`!isSystemAccount`, id ≥ `1<<20`) with a positive native balance of at
   least `minerMinStake`. Reserve, registrar, fee and recycle hold protocol funds and never
   lead; a new chain's committee is its genesis miners (registered at block 0).
2. Eligible **committee** = all if ≤`kMaxLeaderPoolSize` (**100**), else top
   **100** by stake (id tie-break). Constant:
   `SlotCommittee::kMaxLeaderPoolSize` — not chain config; parameterizing later
   requires genesis config (fork-critical). See
   [BLOCK_PIPELINE.md — Protocol constants](../architecture/BLOCK_PIPELINE.md#protocol-constants-fork-critical-if-changed).
   Stake gates **entry** into the committee only.
3. Require `epochSeed` for the slot’s epoch (forced leaders in tests bypass).
4. Leader = committee member at index from the first 8 bytes (BE) of
   `SHA-256("pp-ledger/slot-committee/v2" \|\| u64be(slot) \|\| u64be(epoch) \|\| epochSeed)`
   modulo pool size (**equal weight** within the committee — **designed
   behavior**, not a temporary stand-in for stake-proportional sampling).

Blocks commit `epoch` + `stakeSnapshotHash` + `epochSeed` so verifiers can check
the election inputs.

**Committee lag (fork-critical):** the committee of epoch `E` is the state after the last
block of epochs ≤ `E-2` — the stake snapshot taken at `E-1`'s first block, or the
current candidates when `E-1` has no blocks (also `E` = 0 or 1). The reveal behind `E`'s
seed is public during `E-1`, so nothing done after it can reorder `E`'s committee.
A checkpoint joiner never took `E-1`'s snapshot for its first Full epoch: there it
trusts the committee carried by the epoch's opening block (checked against
`stakeSnapshotHash`), for that one epoch only. A producer that cannot form the
committee refuses to seal. Neither committee nor seed depends on when a node's clock
crossed the epoch boundary: a node may elect leaders with a provisional committee/seed
ahead of the first block, but re-derives both at it, and a late block from an earlier
epoch drops anything recorded for later epochs. Demo VRF / `EpochNonce` under `SlotLeaderSelection` are
**not** on the live `Chain` path. Ouroboros is a literature reference only.

**Domain:** `slot-committee/v2` (binary domain + seed). Block `CURRENT_VERSION` is **11**.

## Slot timing

A slot's leader **collects for the whole slot and seals once it has ended**; the block must reach
the beacon within the **delivery window** after the slot's end.

- **Window** `D = min(slotDuration / 3, 2 s)` (`SlotCommittee::deliveryWindowMs`), fixed in code.
  Always shorter than a slot, so the next leader — who seals at the end of its own slot, after
  this slot's deadline — always seals on a settled tip: block *s*, or nothing for *s*. A leader
  never builds past a block still in flight.
- **Timestamp** (structural, every node, replay included): a block for slot *s* carries its seal
  time, `slotEnd(s) ≤ timestamp` and `timestamp·1000 < slotEnd(s)·1000 + D` (whole seconds,
  rounded down). A timestamp inside the slot is refused.
- **Delivery window** (beacon only, live admission): `BLOCK_ADD` for slot *s* is taken only in
  `[slotEnd(s) − D/2, slotEnd(s) + D)` on the beacon's clock ("arrived outside its delivery
  window"; `SlotCommittee::isInDeliveryWindow`). After it, the slot is empty. Before it — a block
  for a slot not ended, which would skip the leaders of the slots before it while they run — it is
  refused; the `D/2` allows a leader's clock a little ahead, and leaves every earlier leader its
  whole window (`D ≤ slot / 3`). Never checked on replay, late join or by relays: every node
  follows the beacon's chain.
  An already-held block is still answered as such (idempotent resend).
- **Leader** (`MinerServer::handleSlotLeaderRole`): pulls the beacon's pool one pull wait
  (`min(1 s, slot / 3)`) before its slot ends, then seals in `[slotEnd, slotEnd + D)`. Its pending
  transactions are validated against the slot the block will carry
  (`SlotCommittee::getProductionSlot`: the previous slot while inside its window).
- **Clocks:** a miner's clock is its own, corrected by the beacon's time (`CALIBRATION`) by at most 15 s; one
  further off seals nothing and says why, and one still skewed by more than `D` misses its slots rather than
  splitting the chain ([LEDGER_TOPOLOGY.md § Time and slots](../architecture/LEDGER_TOPOLOGY.md#time-and-slots)).

Open follow-ups (beacon failover, miner bonds, private leader selection):
[architecture/SLOT_COMMITTEE_OPEN_ITEMS.md](../architecture/SLOT_COMMITTEE_OPEN_ITEMS.md).

## Empty heartbeat blocks

**Settled policy:** heartbeat proves the chain is **active**. Any tip-advancing
work counts; the lag rule applies only to **empty** bodies.

When a slot leader has **no** renewals and **no** pending txs, they may still
seal a normal block with empty `records` if:

`currentSlot - tip.slot >= BlockChainConfig.heartbeatSlots`

(`heartbeatSlots == 0` disables). Default at beacon `--init` when the field is
omitted: about 5 minutes of slots, `⌈300 / slotDuration⌉` and at most `slotsPerEpoch` (43 at 7 s;
projects/finality FN011), so on a quiet chain a payment turns final for a client that checks
within a heartbeat of its `finalAt`. Networks made before it keep theirs until a `T_CONFIG` moves it
(`pp-client op config-set --heartbeat-slots N`, [OPERATION_FILE.md § Config updates](OPERATION_FILE.md#config-updates)).

No special record type; fees are zero for the empty body. A **due miner**'s empty
block is admitted whatever the lag ([Miner registration and liveness](#miner-registration-and-liveness)).
**Validators enforce** the lag threshold on other empty bodies via `checkBlockBodyPolicy` (seal pre-apply +
`Full` `checkBlock`); premature empties and all empties when
`heartbeatSlots == 0` are rejected. Non-empty bodies (including renewals) are
**not** subject to the lag rule — they already demonstrate liveness. Leader,
time window, and header commitments still apply. Policy helper:
`shouldSealEmptyHeartbeat` / `validateEmptyHeartbeatPolicy`; miner UX gate in
`Miner::shouldAttemptProduction`. Pipeline:
[BLOCK_PIPELINE.md](../architecture/BLOCK_PIPELINE.md)
(Empty heartbeat settled note + Late join Full gate).

## Miner registration and liveness

Only **registered miners** are elected ([Leader election](#leader-election-live)). Registration is
on-chain account state (`Wallet.miner`, `UserAccount` version **6**): `registered`,
`lastProducedSlot`, `missedDue`, `autoDeregisteredEpoch`, and `producerKey`
([Miner producer keys](#miner-producer-keys)). Account creation and update cannot
set it (a new account carries the default state; an update or renewal keeps it); only the rules
below change it, in place — the account's `blockId` (where renewal reads its meta) does not move.

| Chain config | Beacon `--init` default | Meaning |
|--------------|-------------------------|---------|
| `minerMinStake` | 0 | Native balance a miner needs to register (after the fee) and to be elected |
| `minerRegistrationFee` | 0 | Flat fee `T_MINER_REGISTER` pays on top of the meta-size fee |
| `minerDueAfterSlots` | one day of slots | Slots after its last block (or registration) a miner is **due**; `0` = never, else ≥ 12 h of slots |
| `minerMaxMissedSlots` | 3 | Due misses in a row that deregister a miner; `0` = never |
| `minerReregisterCooldownEpochs` | 0 | Epochs after an automatic deregistration before it may register again |

All five are chain config: a `T_CONFIG` changes them at the next epoch boundary.

**Transactions** (`TxMiner`: `walletId`, `fee`, `meta`, `idempotentId` (non-zero),
`validationTsMin`, `validationTsMax`), signed by the account's own keys:

- `T_MINER_REGISTER` — refused for a system account, an account already registered, one in its
  cool-down (`epoch − autoDeregisteredEpoch < minerReregisterCooldownEpochs`), or one whose
  native balance after the fee is below `minerMinStake`. Fee ≥ meta-size fee +
  `minerRegistrationFee`, to the fee account. Sets `registered`, `lastProducedSlot` = the
  block's slot (a new miner is not due at once), `missedDue = 0`, and clears
  `autoDeregisteredEpoch`.
- `T_MINER_REVOKE` — the account must be registered; meta-size fee. Clears `registered`.

Either takes effect in the committee two epochs on: it reaches the stake snapshot at the next epoch's
first block, and the committee of an epoch is that snapshot of the epoch before it
([Committee lag](#leader-election-live)).
Genesis miners are registered at block 0. There is no slashing: the cool-down is the penalty.

**Liveness.** A registered miner is **due** at slot `s` when `minerDueAfterSlots > 0` and
`s − lastProducedSlot ≥ minerDueAfterSlots`. On an idle chain a missing block proves nothing,
so the obligation is explicit: a due miner must produce in a slot it leads — an empty block if
it has no work — and that empty block is admitted whatever the tip lag (the producer's
on-chain state before the block decides). The leader schedule is unchanged.

After a block's records apply (fork-critical order, before `stateRoot`), every node:

1. for each slot the block skipped **in its own epoch** (after the previous block's slot), takes
   the slot's elected leader; if it was due at that slot, `missedDue += 1`; at
   `minerMaxMissedSlots` the miner is deregistered (`registered = false`, `missedDue = 0`,
   `autoDeregisteredEpoch` = the block's epoch) and leaves the committee as a revoke does;
2. if the producer is registered, sets its `lastProducedSlot` to the block's slot and
   `missedDue = 0`.

Skipped slots of an earlier epoch are not charged, nor any skipped by a block that commits a beacon
certificate with a cutover — the first block after a beacon outage
([BEACON_AUTHORITY.md § Taking over](BEACON_AUTHORITY.md#taking-over)). Code: `MinerTxHandler`, `MinerLiveness`
(`isMinerDue`, `applyMinerLiveness`); `pp-client miner-register` / `miner-revoke`; pp-miner
warns when its account is not a registered miner.

### Miner producer keys

A miner's account may certify a **producer key**: one public key, of the account's key type, that signs
for the account as a miner — the blocks it leads (`producerSignatures`), its sign-in
([Miner sign-in](#miner-sign-in-register-request)) and the records a slot leader signs in its place
(`T_RENEWAL`, `T_END_USER`). It signs nothing else: it cannot move the account's balances, change its
keys or registration, or certify another producer key. So the miner host holds only it, and the
account's keys stay off the host (offline, M-of-N if they like). An account without one signs with its
own keys, as before (`chain_tx::producerSigner`).

**`T_MINER_PRODUCER_KEY` (23)** — `TxMinerProducerKey`: the `TxMiner` fields (`walletId`, `fee`, `meta`,
`idempotentId` (non-zero), `validationTsMin`, `validationTsMax`) and `producerKey` (raw public key, or
empty). **Signed by the account's own keys**, never by a producer key; a frozen account's is refused, as
its other records are. Fee ≥ the meta-size fee (the key is not billed), to the fee account. Sets
`Wallet.miner.producerKey`, registered or not (a miner may certify one before it registers, and keeps it
after a revoke); an empty `producerKey` clears it. Refused for a system account, a key that is not an
ML-DSA-65 public key, one of the account's own keys, the key already in force, or clearing none.

**From the next block.** Every signature is checked against the signing keys as held when it applies:
a block's `producerSignatures` against those before the block, so the block that certifies a key is
signed by the keys before it and the next block by the new key. A slot leader's renewals in its block
are checked as held when they apply; pp-miner puts its renewals before any other record of its block,
so they are signed as the block is (`Miner::signingKeys`, before the seal).

**Genesis miners** may name theirs: `producerKey` (hex) in their `init-config.json` entry, none of their
`publicKeys`; the genesis block's `T_NEW_USER` carries it in the miner state (the only new account that
may).

**Recovery clears it.** When an account's recovery applies ([Account recovery](#account-recovery)), its
producer key is cleared with the old keys: whoever held them may have certified one. The new keys
certify the next. While the account is frozen its producer key still signs its blocks; a re-genesis
carries it over with the account.

pp-miner signs with the held key whose public key is the producer key in force, else with every held key
(the account's own); one that holds neither cannot sign and says so. Its config's `keys` therefore hold
the producer key alone once one is certified. Code: `MinerTxHandler` (`Kind::ProducerKey`),
`Chain::checkProducerSigned`, `Chain::verifyProducerSignatures`, `Miner::selectSigningKeys`;
`pp-client miner-producer-key`, `pp-client op miner-producer-key` (a multi-signature account,
[OPERATION_FILE.md](OPERATION_FILE.md)).

## Account recovery

Any account but genesis — user, issued, and the system accounts reserve, registrar, fee and recycle —
may name a **recovery set**: keys that stand above the account's own. The set can give the account
new keys — when its keys are lost, or stolen — and only the set changes itself (design and rationale:
`projects/account-recovery`). **Genesis has none:** its way back is the genesis recovery set in the
chain authority ([BEACON_AUTHORITY § Recovery](BEACON_AUTHORITY.md#recovery--t_recovery-record-19)).
A genesis wallet carrying a recovery is refused on every path that writes it (genesis, `T_CONFIG`,
the leader-signed renewal), and a due recovery never applies to genesis. A re-genesis carries an account's set over
(a system account's excepted: it takes new keys and no set); an announcement waiting restarts its delay from
the new network's start ([BEACON_AUTHORITY § Importing genesis](BEACON_AUTHORITY.md#importing-genesis)). It is account state in the account's leaf,
so proven like a balance ([Account proofs](#account-proofs)): `Wallet.recovery` (`AccountRecovery`,
`UserAccount` version **6**):

| Field | Holds |
|-------|-------|
| `publicKeys`, `minSignatures` | The recovery set and how many of it sign its actions (none: no recovery) |
| `delaySeconds` | From an announcement's slot to the earliest its keys take over: at least half an epoch |
| `pending`, `nextPublicKeys`, `nextMinSignatures`, `applyEpoch`, `announcedAt` | An announcement waiting: the account's next keys, the epoch they take over at, the block that announced them |

**The first set.** Account creation (`T_NEW_USER`) or the account's own update (`T_USER_UPDATE`,
signed by its keys) may name it while the account has none: `publicKeys` (1–32 distinct ML-DSA-65
keys), `minSignatures` (1 … their number), `delaySeconds` ≥ half an epoch (`slotDuration ×
slotsPerEpoch / 2`); never for a system account, never the pending fields
(`AccountPolicy::validateRecoverySet`). At creation the opening account signs, not the new account's
keys: the opener chooses its keys, threshold and set. Once it has a set, every update and renewal carries
`recovery` unchanged: the account's keys neither change nor remove it.

**`T_ACCOUNT_RECOVERY` (21)** — `TxAccountRecovery`: `walletId`, `fee`, `meta`
(`AccountRecoveryAction`: `kind`, `publicKeys`, `minSignatures`, `delaySeconds`), `idempotentId`,
`validationTsMin`, `validationTsMax`. **Signed by the account's recovery set** (its threshold), never
by its keys; refused for an account with no set. Fee ≥ the base fee (billed size 0: keys are not
custom metadata), from the account's native balance, to the fee account.

| `kind` | Does | Refused when |
|--------|------|--------------|
| 1 `ANNOUNCE` | Sets `pending` with the next `publicKeys` and `minSignatures`, `applyEpoch` (below), `announcedAt` = its block | An announcement is pending; the keys are not a valid set; a delay is named |
| 2 `WITHDRAW` | Clears the pending fields | Nothing is pending; keys or a delay are named |
| 3 `CHANGE` | Replaces the set: `publicKeys`, `minSignatures`, `delaySeconds` as for the first set, or none (removed) | An announcement is pending (withdraw it first) |

**Frozen while announced.** From the record that announces to the block that applies (or the
withdrawal), every record the account's own keys sign — `T_DEFAULT` from it, `T_NEW_USER` from it,
`T_USER_UPDATE`, `T_MINER_REGISTER`, `T_MINER_REVOKE`, `T_MINER_PRODUCER_KEY` — is refused, in the pool and in blocks, by the
state at that point of the block (`RecordHandler::checkNotFrozen`). Transfers to it, its renewals and
its recovery set's records go on.

**Applying.** `applyEpoch` is the first epoch that starts at least `delaySeconds` after the
announcing slot starts: `ceil((slot + ceil(delaySeconds / slotDuration)) / slotsPerEpoch)`
(`chain_tx::recoveryApplyEpoch`) — an announcement late in an epoch never takes over at the next
epoch's start unless the delay has passed. At the first block of an epoch (or the first a node holds
of it), **after its records**, every pending announcement with `applyEpoch` ≤ that epoch applies, in
account-id order: the account's keys and threshold become the announced ones, its miner producer key
clears, and the pending fields clear; the set and delay stay. In place, as miner state: the account's `blockId` does not move
(`AccountBuffer::applyDueRecoveries`, `Chain::applyDueAccountRecoveries`).

## Domains

A system or issued account may have a **domain**: a symbol of capital letters that is its token's
ticker and its domain (design: `projects/domains`). It is account state in the account's leaf
(`Wallet.domain`, `UserAccount` version **6**), and each domain has a leaf of its own, so both
directions are proven ([Account proofs](#account-proofs)).

| Accounts | Domain | Given by |
|----------|--------|----------|
| System | 1–3 letters `A`–`Z` | The genesis block: the genesis record (`genesis.wallet.domain`) and the system accounts' records; init-config `systemNames` (defaults `PPL`, `RSV`, `REG`, `FEE`, `RCY`; provisional) |
| Issued | 4–7 letters `A`–`Z` | The registrar: in the `T_NEW_USER` that creates it, or later by `T_DOMAIN_ASSIGN` |
| User | none | — |

Every domain is bound to one account at most, and an account has at most one
(`chain_tx::validateNewDomain`). Once given, it never changes while the account lives: updates,
renewals, config updates and genesis renewals carry it as held. **When the account ends, its domain
is free again**; only the registrar gives it again. Ended account ids are free too (a later
`T_NEW_USER` makes a new account); a rule for reusing either is open.

**`T_DOMAIN_ASSIGN` (7)** — `TxDomainAssign`: `walletId` (an issued account with no domain), `domain`,
`fee`, `meta`, `idempotentId`, `validationTsMin`, `validationTsMax`. Signed by the registrar (account
2), which pays the fee (meta-size) to the fee account. Applied in place, as miner state: the
account's `blockId` does not move; its next renewal re-records the domain with the rest of it.

**The domain leaf.** At key `2⁶³ + code(domain)`, where `code` reads the letters as base-27 digits
(`A` = 1 … `Z` = 26, most significant first); the leaf is `SHA-256("pp-ledger/domain-leaf/v1" ‖
pack(domain, accountId))`. It is there while its account is (`AccountBuffer::setLeaves` derives it
from the account, for a snapshot or a node joining from a checkpoint).

**`DOMAIN_GET` (request 2101).** Payload `binaryPack(std::string domain)` (capital letters); reply
`binaryPack(DomainProof)`: `domain`, `blockId`, `stateRoot`, `present`, `accountId`, `siblingMask`,
`siblings` — the path as `ACCOUNT_PROOF`'s. `verify::checkDomainProof` checks it against a verified
block; an absent domain is proven absent. `pp-client domain NAME`, `verified-domain NAME
--genesis-hash H` (the domain, then its account, both proven from block 0's hash).

## Programs (records 24 and 25)

The rules: [PROGRAMS.md](PROGRAMS.md); the reasons: [projects/programs](../../projects/programs/DECISIONS.md). **No network has a program on**: the
built-in registry holds the five programs, and until a `T_CONFIG` adds a program id to `programs.enabled`, both
types are refused like an unknown record. The formats below are what a network that switches one on will carry.

**Program account.** An account in the user range with no keys (`publicKeys` empty, `minSignatures` 0) whose
attachment (`UserAccount.meta`) is `ProgramAccount`: `uint32` tag `0x70670002` (never an ordinary attachment's
version), then `program` (`uint64`), `terms` (bytes), `onEnd` (`uint64` account id), `capacity` (`uint64`), `held`
(`map<tokenId, uint64>`: ascending, no zero amount, at most 16 entries;
[PG052](../../projects/programs/DECISIONS.md#pg052--a-program-instance-names-its-token-held-money-and-a-calls-payment-are-maps)),
`storage` (`map<bytes, bytes>`). Read as exact bytes; the state (16 per `held` entry other than the native token's,
and 16 + key + value per storage entry) is within `capacity`. Its rent is the size fee on 52 + `terms` + `capacity`
bytes, whatever the state takes, and the network's size limit bounds that count. `held`'s count takes the 8 bytes
`held` had in the first form; its native entry (16 bytes) is counted in neither, so a native instance's rent is as it
was, and an account holding native money is 16 bytes longer than its rent bytes. A renewal carries it whole, within
the room a block keeps beside its largest record (256 KiB). That first
form (tag `0x70670001`, a native `uint64` `held`) was on no chain: it reads as neither a program attachment nor an
ordinary one. The account's leaf holds the hash of these bytes
(`attachmentHash`), which follows every change; a call changes `held` and `storage` in place and does not
move the account's `blockId`.

**Reserved: `pledgedTo`.** `Wallet.pledgedTo` (`uint64`, last wallet field, `UserAccount` version **6**) is always 0,
left from cover by pledges, which was dropped
([PG048](../../projects/programs/DECISIONS.md#pg048--cover-by-pledges-is-dropped)). A new account carries 0, an update
or renewal carries it as held, and nothing sets it. It goes at the next wallet format, by a rule epoch.

**`T_PROGRAM_CREATE`** (`TxProgramCreate`): `fromWalletId` (signer and payer), `toWalletId` (the new account, a free
user id), `program`, `onEnd` (the recycle account or a user account, not the new one), `capacity`, `amounts` (the
funding, `map<tokenId, uint64>` in `held`'s form), `held` (the same form; each entry ≤ that token's in `amounts`),
`fee`, `meta` (the terms), `idempotentId`, `validationTsMin`, `validationTsMax`. The program must be on, not closed,
and accept the request. `amounts` names only the instance's token (the one its terms name) and the native token; `held`
only the instance's token; each token one the rules in force take (the native token only, until other tokens are
taken). Fee ≥ the account's rent + `newAccountFee`.

**`T_PROGRAM_CALL`** (`TxProgramCall`): `fromWalletId` (signer), `toWalletId` (the account called), `method`
(`uint16`), `amounts` (paid into the account before the method runs, in `held`'s form and under the create's rule on
tokens), `newAccountIds` (the ids the call's
new accounts take, in order; it may create fewer, and the ids left over stay free and unchecked, [PG051](../../projects/programs/DECISIONS.md#pg051--a-call-may-make-fewer-accounts-than-it-names)), `fee`, `meta` (the arguments), `idempotentId`, `validationTsMin`,
`validationTsMax`, `outcome` (`uint8`: 0 as signed, 1 ran), `effects` (packed `ProgramEffects`).

- **Signed without `outcome` and `effects`**: the signing message packs the call with `outcome` 0 and `effects`
  empty. The leader that includes the call runs it and fills both; a block carries only calls with `outcome` 1.
- **Fee**, taken before the call runs: ≥ the size fee on `meta` + `effects` bytes + 8 per id in `newAccountIds`,
  plus `programs.costs` for every method the call runs (chained calls included), plus, per account it creates, that
  account's rent + `newAccountFee`. The accounts it created are the ones with a `created` part in `effects`.
- **`ProgramEffects`**: accounts by ascending id; each `id`, a `uint8` of the parts present, then those parts in
  order: 1 `created` (the new account's `UserAccount`, no balances), 2 `deltas` (`map<tokenId, int64>`, none 0), 4
  `held` (the account's whole `held` map after the call), 8 `writes` (`{key, offset, bytes}[]`, in the order made). The
  fee is not among them.
- **Full** runs the call and refuses the record unless its effects are these bytes; a node warming up from a
  checkpoint applies them to the accounts it holds.
- Both records are read as exact bytes (`Record::decode` refuses trailing or non-canonical bytes). The genesis account
  signs neither.

**`programs`** (`ProgramsConfig`, in `BlockChainConfig`): `enabled` and `closed` (`uint64[]`, ascending; built-in
program ids are `[2¹⁶, 2²⁰)`; `closed` within `enabled`), `maxCallDepth` (`uint32`, 1–16, default 4), `maxPledges`
(`uint32`, ≤ 1024, default 16; reserved, read by nothing, PG048), `params` (`{program uint64, bytes}[]`, ascending by program, each once), `costs`
(`{program, method, cost}[]`, by program then method). A `T_CONFIG` never takes a program out of `enabled` or `closed`
(`chain_tx::validatePrograms`, `validateProgramsChange`). Genesis meta version **17**.

`params` holds each program's own network parameters
([PG030](../../projects/programs/DECISIONS.md#pg030--each-program-owns-its-network-parameters)): bytes the program
writes and checks (`Program::checkParams`: they read exactly, at a version it knows, within its bounds), set out in its
section below. An entry must name a program the node runs; every program that is on and takes parameters must have
one. A new network starts with every built-in program's defaults, on or not. A program reads its own and others'
parameters from `Network::params`.

**Built-in program ids:** series `2¹⁶ + 1`, bond `2¹⁶ + 2`, challenge `2¹⁶ + 3`, distribution `2¹⁶ + 4`,
vault `2¹⁶ + 5` (`ledger/program/BuiltIn.h`).

**What a program sees of the network** (`program::Network`): the parameters above, `slotDuration`, the renewal period
(`checkpoint.minAgeSeconds`) and the `networkId`. **The finalized slot** (`Host::finalizedSlot`): the slot of the
highest block below the call's whose `finalAt` is at or before the start of the call's slot, read from the headers
(0 when none is). **A signer's key** (`Host::signerKey(i)`): key `i` of the signer's account, only when one of the
record's signatures verifies under it. **Rent** (`Host::rentOf`): the size fee on an account's rent bytes, one renewal
period.

Code: `ProgramAccount`, `program::Host` / `Program` / `Registry` (`ledger/program/Program.h`, the `pp_program` library), `ProgramEngine`,
`ProgramTxHandler`, `EndUserTxHandler`.

### Shared formats: statements, leaves, the tree

What programs check and services sign and commit off the ledger ([PROGRAMS § 8](PROGRAMS.md#8-shared-formats)). Integers are big-endian; `LenBytes` and
`LenUtf8` are a `u64` length, then the bytes; `Bytes32` is 32 bytes as they are. `H(tag ‖ x)` is SHA-256 over the tag's
ASCII bytes followed by `x`, no separator. Every reader refuses bytes left over.

**Frozen from `lib-v5.0.0`.** The bytes of the shared formats don't change in place from that release on:
- statements and leaf statements;
- leaves, the tree and its paths;
- owned leaves, credit lists and credit ids, authorizations and their purposes, and the salt chain ([§ Owned
  leaves](#owned-leaves));
- the bytes an owner or a holder makes for a vault: `depositReference`, `payoutPurpose`, `debitOf`, `redirectBytes`
  ([§ The vault](#the-vault)).

A change comes as a new version byte or tag beside the old one, which keeps reading. Services sign and commit these
bytes off the ledger, before any network switches a program on. The programs' own terms, arguments and storage are not
frozen by this; they change in place until a network switches the program on
([PHASES](../../projects/programs/PHASES.md), pg8).

**Statement.** Signed bytes: `"pp-ledger:statement" ‖ 00 ‖ u8 1 ‖ LenUtf8 domain ‖ u64 sequence ‖ Bytes32 contentHash ‖
ext area` (the ext area as pp-cpp-common's `ExtArea`: `u64` length, then entries sorted by type, bit 15 critical).
Carried: `u8 version (1) ‖ LenUtf8 domain ‖ u64 sequence ‖ Bytes32 contentHash ‖ ext area ‖ LenBytes signature`, the
signature `u8 alg ‖ bytes` (1 = ML-DSA-65, 3 309 bytes) over the signed bytes. `domain` is 1–128 bytes. Another
version, another algorithm or a critical ext entry the reader doesn't know: "update needed". Code: `program::Statement`.

**Leaf.** `key` (1–128 bytes), `contentHash` (32 bytes), `amount` (`u64` ≤ 2⁶³ − 1; 0 for a leaf that carries none).
`leafHash = H("pp-ledger/tree-leaf/v1" ‖ LenBytes key ‖ Bytes32 contentHash ‖ u64 amount)`. The first key byte is the
kind: `0x01` a statement, `0x02` a claimable leaf and `0x03` a hold (each exactly 33 bytes), `0x80`–`0xFF` a
service's own; `0x00` and `0x04`–`0x7F` are refused.

- `0x01`: `0x01 ‖ H("pp-ledger/statement-leaf/v1" ‖ LenUtf8 domain ‖ u64 sequence)`
- `0x02`: `0x02 ‖ H("pp-ledger/claim-leaf/v1" ‖ Bytes32 salt ‖ Bytes32 accountId)`
- `0x03`: `0x03 ‖ H("pp-ledger/hold-leaf/v1" ‖ Bytes32 salt ‖ Bytes32 payerId ‖ Bytes32 payeeId ‖ u64 expirySlot)`
- A statement that names a leaf has `contentHash = H("pp-ledger/leaf-statement/v1" ‖ LenBytes key ‖ u64 amount ‖
  u64 debited ‖ Bytes32 lastAuth ‖ Bytes32 other)`, `lastAuth` the id of the owner's authorization it applies (zeros
  for none, and for a service's own leaf).

**Tree.** One binary sum tree; a tree whose leaves all carry 0 is the plain tree. Leaves sorted by key, ascending,
bytewise, each key once. A node is `(hash, sum)`: a leaf's is `(leafHash, amount)`; two nodes join as
`(H("pp-ledger/tree-node/v1" ‖ Bytes32 L ‖ u64 Lsum ‖ Bytes32 R ‖ u64 Rsum), Lsum + Rsum)`, a sum past 2⁶³ − 1
refused; the empty node is `(H("pp-ledger/tree-empty/v1"), 0)`. `depth` is the least `d` with `2^d ≥ n` leaves (at most
63); the leaves fill from the left and the level is padded with empty nodes. No leaves: depth 0, the empty node as the
root; one leaf: depth 0, the leaf as the root. A **path**: `u64 index ‖ u8 count ‖ count × (Bytes32 hash ‖ u64 sum)`,
siblings from the leaf up; bit `i` of `index` says whether the node at level `i` is a right child. Code:
`program::Leaf`, `Node`, `Path`, `Tree`.

Known answers (`src/program/test/test_formats.cpp`, computed apart from the code):

| Input | Output (hex) |
|---|---|
| statement key, domain `example:balance`, sequence 7 | `0145b5db6b0d97f786ab6be8a7781c2189102946f2317a018aa297885ece77cd24` |
| claim key, salt 32 × `s`, account id 32 × `a` | `02c2b1fb4e58f5956d98368d26949dde10cb82652738722f92fa4b104804ddf680` |
| that claim key named, amount 40, debited 0, `lastAuth` zeros, other 32 × `o` | `725b8e0c81ba17043e79ad9b9bfd63dd480978250cf5fa1743256bbd129c7d06` |
| the empty node | `cdc584763ad39ba2a4ccb81f5881cc4be79b35a7477d942dc6a1373855a2cf77` |
| a tree of keys `80 61`, `80 62`, `80 63`, content 32 × `a`/`b`/`c`, amounts 0, 10, 20 | root `77daa51552afbf35fb6d35b147c7ec1a123c0e129ee6b7264eb38d3775a5f0f4`, sum 30 |

### Owned leaves

Claimable (`0x02`) and hold (`0x03`) leaves are owned ([PROGRAMS § 8](PROGRAMS.md#8-shared-formats); PG033, PG034, PG036, PG039–PG041): lowered only by
their owner's authorization, each listing the credits of its period. Code: `program::Authorization`, `program::owned`
(`ledger/program/Owner.h`).

**Content.** An owned leaf's `contentHash` is `H("pp-ledger/owned-leaf/v1" ‖ u64 debited ‖ Bytes32 lastAuth ‖ u64
creditedBefore ‖ Bytes32 creditsRoot ‖ Bytes32 content)`: `debited` its lowering so far, `lastAuth` the id of the last
authorization applied (zeros before the first), `creditedBefore` its `amount + debited` before the period's credits,
`creditsRoot` the root of its credit list, `content` the service's.

**Credit list.** A tree in the format above whose leaves are the period's credits: key a credit id, content 32 zero
bytes, amount the amount credited. Credit ids: `0x01 ‖ authorization id` (a payer's authorization), `0x02 ‖
H("pp-ledger/deposit-id/v1" ‖ u64 vault ‖ u64 number)` (a vault's deposit), `0x80`–`0xFF` the service's own. Its
total is derived, never stated: a path gives it, or the root **opened** one level, `u8 form ‖ …`: `0` the empty list;
`1 ‖ LenBytes key ‖ Bytes32 content ‖ u64 amount` its one entry; `2 ‖ Bytes32 L ‖ u64 Lsum ‖ Bytes32 R ‖ u64 Rsum` the
root's two children.

**Salts.** A leaf's chain of states: `state_{p+1} = H("pp-ledger/salt-state/v1" ‖ state_p)`; its salt in period *p* is
`H("pp-ledger/salt/v1" ‖ state_p)`.

**Authorization.** Signed bytes: `"pp-ledger:leaf-debit" ‖ 00 ‖ u8 1 ‖ u64 series ‖ LenUtf8 domain ‖ LenBytes key ‖ u64
prevDebited ‖ u64 decrease ‖ Bytes32 purpose ‖ ext area`. Carried: `u8 version (1) ‖` the fields from `series` ‖ `LenBytes
signature` (`u8 alg ‖ bytes`, 1 = ML-DSA-65). The key is a claimable leaf's or a hold's; `decrease` > 0;
`prevDebited + decrease` ≤ 2⁶³ − 1. Its **id** is `H("pp-ledger/leaf-debit-id/v1" ‖ signed bytes)`.

**Credit purposes.** To a claimable leaf of the payee's key: `H("pp-ledger/credit/v1" ‖ u8 2 ‖ Bytes32 payeeId ‖ u64
credited ‖ Bytes32 nonce)`; to a hold: `H("pp-ledger/credit/v1" ‖ u8 3 ‖ Bytes32 payerId ‖ Bytes32 payeeId ‖ u64
expirySlot ‖ u64 credited ‖ Bytes32 nonce)`.

**Owner ids.** `u8 kind ‖ Bytes32 accountId ‖ (hold) Bytes32 payerId ‖ u64 expirySlot`: with a salt, a claimable leaf's
key from its owner's Account ID, or a hold's from its payee (`accountId`), payer and expiry.

**Consent.** A payee's key signs `"pp-ledger:credit-check" ‖ 00 ‖ u8 1 ‖ u64 series ‖ LenBytes creditId`; a delegation
is `"pp-ledger:credit-consent" ‖ 00 ‖ u8 1 ‖ u64 series ‖ LenBytes delegatePublicKey ‖ u64 expirySlot`. Carried as
`u8 form ‖ LenBytes publicKey ‖ LenBytes signature ‖ (form 2) LenBytes delegatePublicKey ‖ u64 expirySlot ‖ LenBytes
delegateSignature`, signatures `u8 alg ‖ bytes` (1 = ML-DSA-65). Form 1: `publicKey` signed the consent. Form 2:
`publicKey` signed the delegation and the delegate the consent, at a slot up to `expirySlot`. Either way `publicKey`'s
Account ID is the payee's (a claimable leaf's owner, or either party of a hold). `series` is the series account.

Known answers (`src/program/test/test_owner.cpp`, computed apart from the code):

| Input | Output (hex) |
|---|---|
| leaf statement: the claim key above, amount 40, debited 5, `lastAuth` 32 × `l`, other 32 × `o` | `df81ea46418061e430800e3c3ee0b79897ade6f7f495bd8a16f7187b1e0f71ea` |
| hold key, salt 32 × `s`, payer 32 × `p`, payee 32 × `q`, expiry 1000 | `0376e909061ff399601213897c03725db09c8b0f76189c38109251bd0d26c9858b` |
| owned content: debited 5, `lastAuth` 32 × `l`, creditedBefore 30, root 32 × `r`, content 32 × `c` | `a555271121d141deff9bb0df7a9df31a888937050bddd1ab3d4f3559f42fa5e9` |
| next state of 32 × `x` | `71dcecae3cbabeae670b7b5d03158ec3174e4f53a63992f1fb6f855d63368de2` |
| salt of state 32 × `x` | `39e5cc25fbda626cd0bb6c85c3f5a4abb1a8f795b5e4eb1dca35d12f6bcf1415` |
| credit purpose to claim, payee 32 × `q`, credited 70, nonce 32 × `n` | `8be3061605fcf4963fdf55c528c6842fbba0c2f05e480f8f482c0d309f0f433a` |
| credit purpose to hold, payer `p`, payee `q`, expiry 1000, credited 70, nonce `n` | `b1e35099b5f30c2f9edcbdf79a323cd01066b1b747df2b2236a76744a35b6865` |
| deposit credit id, vault 9, number 3 | `02b669961c1f2d3de716a6e6a8692ae14bcd9627fb85ed06e104f59d3de027b1f6` |
| authorization id: series 4, domain `example:balance`, the claim key, prevDebited 5, decrease 20, purpose 32 × `u`, no ext | `a8ad8fa2eeb61c55dc9047e04788491341ad7f1842abaa7bddab576d543b1f07` |

### Tokens

([PG052](../../projects/programs/DECISIONS.md#pg052--a-program-instance-names-its-token-held-money-and-a-calls-payment-are-maps))
A series, a bond, a distribution and a vault each name one token in their terms (`tokenId`, right after the version):
the native token (0) or an issued one (`[2²⁰, 2³⁰)`); terms naming any other id do not read. Every amount inside the
instance is in that token. A challenge names none: it is native. Creation is refused unless the token is one the rules
in force take, which today is the native token alone, and unless linked instances name the same token: a vault's
series, a bond's series and vault, and for a distribution a bond or a vault makes, its maker. The checks on links come
before the one on taken tokens. The fee, and a challenge's deposit, stay native.

Known answers (the program account's bytes; SHA-256 over the terms' bytes):

| Input | Output (hex) |
|---|---|
| program account: program `2¹⁶ + 1`, terms `t`, `onEnd` 4, capacity 16, `held` {0: 5, 2²⁰: 7}, no storage | `7067000200000000000100010000000000000001740000000000000004000000000000001000000000000000020000000000000000`<br>`0000000000000005000000000010000000000000000000070000000000000000` |
| series terms: token 2²⁰, owner 2³⁰ + 1, startSlot 100, periodSlots 100, deadlineSlots 10, graceSlots 720, kept 3, domain `example:balance`, bond 2³⁰ + 101, lateFee 100, vault 2³⁰ + 102 (96 bytes) | `21b7acf4d5f26e994495a31d4d56fa281ad1e27a703e6eef80baa6bfba8ebecb` |

### The series

Program `2¹⁶ + 1` ([PROGRAMS § 9.2](PROGRAMS.md#92-series)). Code: `program::series`.

**Terms** (the creation's `meta`), times in slots (a client converts seconds as `⌈s / slotDuration⌉`): `u8 version (2) ‖
u64 tokenId ‖ u64 owner ‖ u64 startSlot ‖ u64 periodSlots ‖ u64 deadlineSlots ‖ u64 graceSlots ‖ u32 kept ‖ LenUtf8
domain ‖ u64 bond ‖ u32 lateFee ‖ u64 vault`. Period `n` covers slots `[startSlot + n·periodSlots, startSlot +
(n+1)·periodSlots)`; its deadline is `deadlineSlots` after its end, its grace's end `graceSlots` after that. Creation is
refused unless: the creator is `owner`; `startSlot` ≥ the creation's slot; `periodSlots` 1 to 2⁴⁰, `deadlineSlots` and
`graceSlots` ≤ 2⁴⁰; `graceSlots` within `⌈graceMinSeconds / slotDuration⌉` to `⌈graceMaxSeconds / slotDuration⌉`; `kept`
1 to `maxKept`; `domain` 1–128 bytes; with no bond (0), `lateFee` and `vault` 0; with a vault
([PG047](../../projects/programs/DECISIONS.md#pg047--the-vault-joins-the-series-and-the-bond-as-built-and--96-is-amended)),
`vault` a user-range id other than the bond and the series; with a bond, `bond` a user-range id and `lateFee` from
`lateFeeMin` to 10 000 (parts in 10 000 of the bond's `held` a day); `capacity` ≥ `38 + (20 + 81 × kept)`.

**`commit`** (method 1, from `owner`): `u8 version (2) ‖ u64 period ‖ Bytes32 root ‖ u64 total ‖ u8 depth ‖ u64
lastSequence ‖ u8 final (0 or 1) ‖ u64 deposits`, `total` ≤ 2⁶³ − 1, `depth` ≤ 63; `deposits` 0 with no vault, and
never below the last commitment's. For the next period, judged by the slot of the block that
includes it: refused unless `period` is that one ([PG049](../../projects/programs/DECISIONS.md#pg049--a-commitment-names-its-period)), before the period's end, after a final commitment, past the grace's end (missed: never again),
and when `lastSequence` is below the last commitment's. With a bond, `depth` ≤ `log2 shardLeaves + 10` (the
distribution's parameter, its default where the network sets none): the deepest tree a settlement splits. With a bond,
read on every commitment, the bond must be an account running the bond program whose terms name this series, whose
`owner` is the series' and which is open (not slashed). With a vault, it must be a vault account whose
terms name this series, its bond and its owner; `deposits` at most the deposits it has recorded and at least every one
recorded more than `⌈finalitySeconds / slotDuration⌉` slots before the period's start; and `total` ≤ its `held` less
every payout it owes. Late with a bond, the call's `amount` must be
at least the fee `⌈lateFee × held × min(t, periodSlots) × slotDuration / (10 000 × 86 400)⌉`, `t` the slots past the
deadline; the fee goes to the fee account. The rest of `amount` goes back to the caller. With a bond, the series then
pays its rent through every window the commitment may need ([PG046](../../projects/programs/DECISIONS.md#pg046--a-bond-is-bound-to-its-series-terms-and-its-series-lives-through-every-window)): its native balance above its
`held` is at least `k × rentOf(series)`, `k = ⌈(until − slot) × slotDuration / max(renewalSeconds, slotDuration)⌉`
(renewals come at least that far apart), where `until` is `graceEnd(next + 1) + ⌈finalitySeconds / slotDuration⌉ +`
the bond's `checkWindowSlots`, or for a final commitment the call's slot plus the bond's `releaseDelaySlots` and
`checkWindowSlots` ([PG047](../../projects/programs/DECISIONS.md#pg047--the-vault-joins-the-series-and-the-bond-as-built-and--96-is-amended)); the bond's balance above its `held`, and the vault's, each cover their own
rent through the same `until`. Nothing but rent leaves a series' balance; anyone may fund it with a transfer.

**Storage.** `"state"`: `u64 next ‖ u8 ended ‖ u64 floor` (`floor`: the `lastSequence` of the newest commitment no
longer kept). `"ring"`: commitment `p` at byte `(p mod kept) × 81`: `u64 period ‖ Bytes32 root ‖ u64 total ‖ u8 depth
‖ u64 lastSequence ‖ u64 deposits ‖ u64 height ‖ u64 slot` (the block it was written in, and that block's slot). A statement's period is the oldest kept commitment whose `lastSequence` ≥ its
sequence; none at or below `floor` once a commitment was dropped; past the newest, the final one once the series
ended, else none yet. Standing (read, never stored): `closed` after a final commitment, else for the next period
`current` up to its deadline, `late` up to its grace's end, `missed` after.

**Parameters** (`series::Params`): `u8 1 ‖ u32 maxKept ‖ u64 graceMinSeconds ‖ u64 graceMaxSeconds ‖ u32 lateFeeMin`.
`maxKept` 1–1024 (default 30); `graceMinSeconds` ≤ `graceMaxSeconds` ≤ one year (defaults 86 400 and 604 800);
`lateFeeMin` ≤ 10 000 parts (default 100).

### The bond

Program `2¹⁶ + 2` ([PROGRAMS § 9.3](PROGRAMS.md#93-bond)). Code: `program::bond`.

**Terms:** `u8 version (2) ‖ u64 tokenId ‖ u64 owner ‖ u64 series ‖ u8 keyCount (1–8) ‖ keyCount × LenBytes key ‖ u8
faults ‖ u32 proverShare ‖ u64 payTo ‖ u64 releaseDelaySlots ‖ u32 rentPeriods ‖ u64 checkWindowSlots ‖ Bytes32
seriesTerms ‖ u64 vault ‖ u32 timelyPeriods`.
Each key is a raw
ML-DSA-65 public key (1 952 bytes); `faults` a bit per fault (1 equivocation, 2 missed, 4 unanswered; at least one);
`proverShare` in parts in 10 000 of `held`; `payTo` an account, or 0 for distributions. Creation is refused unless:
the creator is `owner`; the account's `onEnd` is the recycle account; `held` > 0; `series` a user-range id;
`proverShare` ≤ `proverShareMax`; `releaseDelaySlots` from `⌈releaseDelayMinSeconds / slotDuration⌉` to 2⁴⁰;
`checkWindowSlots` from `⌈checkWindowMinSeconds / slotDuration⌉` to 2⁴⁰; `rentPeriods` from `minRentPeriods` to
100; `capacity` ≥ 203, plus `34 + 12 × timelyPeriods` with a vault; and the series comes first ([PG046](../../projects/programs/DECISIONS.md#pg046--a-bond-is-bound-to-its-series-terms-and-its-series-lives-through-every-window)): the account at `series`, as the
transaction finds it, is a series whose `owner` is the bond's, whose terms name this bond, and whose terms hash to
`seriesTerms` (`SHA-256("pp-ledger/series-terms/v1" ‖ terms)`), and it pays its rent as a commitment's above, through
`graceEnd(0) + ⌈finalitySeconds / slotDuration⌉ + checkWindowSlots`. Every read of the series through the bond checks
the hash too: a series made again at the id with other terms answers for nothing. The series and the bond name each
other: a series' terms name the bond, the bond's the series, and each refuses the other otherwise when it reads it. Each also refuses the other when their `owner`s
differ ([PG045](../../projects/programs/DECISIONS.md#pg045--a-bond-answers-only-for-a-series-of-its-own-owner)): an
id is its creator's choice and free again once its account ends, so naming alone doesn't say who made the account
there. A series commits only while its bond is open. The bond's own native balance above `held` pays its rent
through the same slot.

**With a vault** ([PG047](../../projects/programs/DECISIONS.md#pg047--the-vault-joins-the-series-and-the-bond-as-built-and--96-is-amended)), `vault` is the series' (a series naming another vault or none
refuses), and the bond comes last: the account at `vault` is a vault whose terms name this series, this bond and
the bond's `owner`, whose own balance above `held` pays its rent through the same slot; `faults` is all three and
`payTo` 0; `timelyPeriods` is at least `⌊(deadlineSlots + graceSlots + checkWindowSlots + ⌈answerWindowSeconds /
slotDuration⌉) / periodSlots⌋ + 1`, the series' and the challenge's (its default where the network sets none), and at
most 2²⁰. Without a vault, `timelyPeriods` is 0.

**Storage:** `"state"`, 182 bytes: `u8 status (0 open, 1 slashed, 2 released, 3 settled) ‖ u32 openChallenges ‖
u32 openTimely ‖ u8 hasBad ‖ u64 badPeriod ‖ u8 hasBefore ‖ beforeBad (81 bytes, as the series' ring; zeros when
hasBefore is 0) ‖ u8 hasNewest ‖ newestAtSlash (81 bytes, the same; zeros when hasNewest is 0)`. `newestAtSlash` is
the series' newest kept commitment as the slash found it ([PG046](../../projects/programs/DECISIONS.md#pg046--a-bond-is-bound-to-its-series-terms-and-its-series-lives-through-every-window)). `openTimely` counts the open challenges that are timely; `badPeriod` is the earliest period a timely
challenge was left unanswered on, and `beforeBad` the commitment that challenge copied before it, if any
([PG038](../../projects/programs/DECISIONS.md#pg038--a-slash-settles-on-a-commitment-its-owners-had-time-to-check)).
With a vault, `"timely"`: `u64 stuckPeriod ‖ u32 stuckCount ‖ timelyPeriods × (u64 period ‖ u32 count)`, the open
timely challenges by the period of the commitment each copied, period `p` at entry `p mod timelyPeriods` (a count of 0
is empty). A challenge opening on an entry held by another period with a count moves that count to the stuck one (the
lowest period such a count had): those challenges are past answering. An end lowers its period's entry, or else the
stuck count. The vault reads the lowest period with a count, the stuck one included.

**`slash`** (method 1, anyone): `u8 version (2) ‖ u8 fault ‖ proof`. Version 1, from before the leaf faults, still
reads: its fault 1 has no form byte and is form 1. Refused unless the bond's terms slash for the fault, and the bond is
open (or, for fault 3 only, slashed or settled). The proofs:

| Fault | Proof | Accepted when | The share goes to |
|---|---|---|---|
| 1 equivocation | `u8 form ‖` the form's proof, below | as the form says | the caller |
| 2 missed | none | the series hasn't ended and the finalized slot is past its next period's grace | the caller |
| 3 unanswered | `u64 challenge` | a challenge of this bond, still open, its deadline before the finalized slot | the challenge's challenger |

Equivocation's forms ([PG033](../../projects/programs/DECISIONS.md#pg033--no-leaf-is-lowered-without-its-owner),
[PG039](../../projects/programs/DECISIONS.md#pg039--each-owned-leaf-lists-the-credits-of-its-period)), where `named`
is `LenBytes key ‖ u64 amount ‖ u64 debited ‖ Bytes32 lastAuth ‖ Bytes32 other` (what a statement naming a leaf
hashes), `opened` is `u64 period ‖ LenBytes key ‖ u64 amount ‖ u64 debited ‖ Bytes32 lastAuth ‖ u64 creditedBefore ‖
LenBytes credits (the list opened) ‖ Bytes32 content ‖ path` (an owned leaf, [§ Owned leaves](#owned-leaves)), and
`link` is `Bytes32 state ‖ LenBytes ids` (the earlier leaf's chain state and its owner's ids):

| Form | Proof | Accepted when |
|---|---|---|
| 1 two contents | `LenBytes statement ‖ LenBytes statement` | one of the bond's keys signed both, in the series' domain, one sequence, two content hashes |
| 2 debited lowered | `LenBytes statement ‖ named ‖ LenBytes statement ‖ named ‖ u8 hasLink ‖ (if 1) link` | the bond's keys signed both, in the series' domain, the first earlier in sequence; each names its leaf; the leaf is owned; the same key, or with a link, the keys of the two statements' periods (both kept, the first the earlier) by the chain; the second's `debited` below the first's |
| 3 sum rule | `opened` | an owned leaf of a kept period, its path reaching that commitment, whose `amount + debited` is not `creditedBefore` plus its list's total |
| 4 the chain | `opened ‖ opened ‖ link` | two owned leaves of kept periods, the first the earlier, their keys linked by the chain, each reaching its commitment; the later's `debited` below the earlier's, or its `creditedBefore` below the earlier's `amount + debited` (the floor) |

For fault 3 the bond settles the challenge in the same call (its whole balance back to its challenger), counts it
closed and, if it is timely and its period is below `badPeriod` (or there is none), sets `badPeriod` to its period
and `beforeBad` to the commitment it copied before it. Then, if the bond was open: it is slashed, and first `held`
keeps the rent of the bond and of its vault through `max(newest slot + checkWindowSlots + answer window + finality lag,
the call's slot) + checkWindowSlots` (`newest` the commitment copied below; the call's slot with none), less what each
has above `held`, at most what `held` has: the bond's part is freed, the vault's paid to it
([PG047](../../projects/programs/DECISIONS.md#pg047--the-vault-joins-the-series-and-the-bond-as-built-and--96-is-amended)). Then the prover's share (`⌊rest × proverShare / 10 000⌋`) leaves `held` for the
account above; the rest stays held for `settle`. A bond
already slashed or settled pays no share: such a call only settles its challenge.

The call that slashes an open bond copies the series' newest kept commitment into `newestAtSlash`, if the series is
there and keeps one. A first slash for fault 3 reads no series otherwise, and goes through with it gone, the copy
empty.

**`settle`** (method 5, anyone): `u8 version (1) ‖ u32 count ‖ count × (Bytes32 hash ‖ u64 sum)`, the shard nodes,
`count` ≤ 2¹⁰.
Refused unless the bond is slashed, `openTimely` is 0, and the call's slot is past `newestAtSlash`'s slot plus
`checkWindowSlots` (no wait with none). The last good commitment is `beforeBad` when `badPeriod` is set (none if it
has none), or else `newestAtSlash`. It reads no series. `held` is freed and the bond is settled. With a vault still
there, the bond calls its `drain` with that commitment's period and `deposits` (or none), and adds what the vault pays
it to the rest. The rest goes to
`payTo` (the recycle account when `payTo` is no longer an account), or, with none, into distributions over the last good commitment. With no such commitment (or a total of 0),
the rest goes to the recycle account. A tree no deeper than a shard (`log2 shardLeaves`, the distribution's parameter) makes one
distribution, and the call carries no nodes; a deeper one (at most 10 levels deeper) needs every node at the shard level, left to right, that
join up to the commitment's root and total, and each node with a sum above 0 makes one. Each distribution: terms as
below, `onEnd` the recycle account, its bitmap's `capacity`, `held` its pot, and `rentPeriods × rentOf` above it. Pots are
`⌊(rest − all rents) × sum / total⌋`; if the rents take all of the rest, it goes to the recycle account, as does what rounding
leaves. Nothing a slash or a settlement moves reaches the bond's `onEnd`. The call names an id for each distribution it
may make (each node with a sum above 0, or one); it makes none when all goes to the recycle account.

**`release`** (method 2, the owner): refused unless the bond is open, no challenge is open, the series has made a final
commitment, the call's slot is at least `releaseDelaySlots` after that commitment's slot, and, with a vault, the vault
is drained or closed. Pays the bond's whole native balance to the owner.

**`challenge`** (method 3, anyone; the call's `amount` is the deposit): `u8 version (1) ‖ u8 kind ‖ LenBytes statement
‖ (holds only) LenBytes key ‖ u64 amount ‖ u64 debited ‖ Bytes32 lastAuth ‖ Bytes32 other ‖ u8 hasTarget ‖ (if 1)
u64 targetPeriod ‖ Bytes32 state ‖ LenBytes ids`. Kind 1 `included`, kind 2 `holds` (the statement's content hash
must be the leaf-statement hash of `key`, `amount`, `debited`, `lastAuth`, `other`). A target is for an owned leaf
only: `state` is the leaf's chain state in the statement's period and `ids` its owner's ids
([§ Owned leaves](#owned-leaves)), which with `state`'s salt must rebuild `key`. Refused unless the bond is open or
slashed, its terms slash for an unanswered challenge, one of its keys signed the statement, in the series' domain,
and the series finds the statement a period; a target must be a later period the series keeps. The challenge copies
the target's commitment (or the statement's period's) and the one before it, and is timely when the call's slot is
at most that commitment's slot plus `checkWindowSlots`.

Kind 3 `credited` ([PG039](../../projects/programs/DECISIONS.md#pg039--each-owned-leaf-lists-the-credits-of-its-period)):
`u8 version (1) ‖ u8 3 ‖ LenBytes payer ‖ u8 applied ‖ …applied… ‖ LenBytes purpose ‖ LenBytes consent`. `payer` is
an owner's proof (below): the payer's authorization, its public key, salt and ids. `applied` 1, a debit statement:
`LenBytes statement ‖ u64 amount ‖ u64 debited ‖ Bytes32 other`, its content hash the leaf-statement hash of the
authorization's key with these and the authorization's id as `lastAuth`, checked as any challenge's statement; or 2,
the payer's leaf: `u64 period ‖ u64 amount ‖ u64 debited ‖ u64 creditedBefore ‖ LenBytes credits ‖ Bytes32 content ‖
path`, the authorization's key with the owned content hash of these (the authorization's id as `lastAuth`), its path
reaching that period's commitment, which the series keeps. `purpose` is the purpose opened, `LenBytes ids ‖ u64
credited ‖ Bytes32 nonce`, and must be the authorization's purpose ([§ Owned leaves](#owned-leaves)); `consent` the
payee's consent for the credit id `0x01 ‖` the authorization's id. Refused unless the payer's proof passes the owner's
check (below) in the debit's period, and the consent checks at the call's slot. The challenge copies the debit's
period's commitment. Makes a challenge account
(terms below, `onEnd` the challenger, `capacity` 22) funded with the whole `amount`, which must be at least
the challenge's `minDeposit` plus `(⌈answerWindowSeconds / renewal⌉ + 1) × rentOf` (every renewal the window can meet);
`held` is `amount` less that rent. The deadline is the call's slot plus `⌈answerWindowSeconds / slotDuration⌉`.
`openChallenges` counts it, and `openTimely` if it is timely (with a vault, also `"timely"` by its commitment's period).

Kind 4 `deposit` ([PG047](../../projects/programs/DECISIONS.md#pg047--the-vault-joins-the-series-and-the-bond-as-built-and--96-is-amended)): `u8 version (1) ‖ u8 4 ‖ u64 vault ‖ u64 number ‖
Bytes32 accountId ‖ Bytes32 refNonce ‖ u64 amount ‖ LenBytes consent`. Refused unless `vault` is the bond's; the
vault keeps deposit `number`, its reference is `depositReference(accountId, refNonce)`, and `amount` is above 0 and at
most its amount left less what is returning; the commitment held to is the series' oldest kept one whose `deposits`
is above `number`, and not the ring's oldest past period 0 (a dropped one may have counted it first); and `consent` is
the payee's (`accountId`'s) for the credit id `depositCreditId(vault, number)`. The challenge copies that commitment
and the one before it.

**`answered`** (method 4): only from a challenge of this bond, once it is answered; `openChallenges` goes down by one,
and `openTimely` too if it is timely (with a vault, also its period's count in `"timely"`). An unanswered timely
challenge's slash ends its count the same way.

**Parameters** (`bond::Params`): `u8 2 ‖ u64 releaseDelayMinSeconds ‖ u32 minRentPeriods ‖ u64 checkWindowMinSeconds ‖
u32 proverShareMax`. `releaseDelayMinSeconds` ≤ one year (default 604 800); `minRentPeriods` 1–100 (default 1);
`checkWindowMinSeconds` ≤ 90 days (default 86 400); `proverShareMax` ≤ 10 000 (default 1 000). Version 1, the first
two members alone, still reads, the other two at their defaults: a network made before them carries it in every
config it updates.

### The challenge

Program `2¹⁶ + 3` ([PROGRAMS § 9.4](PROGRAMS.md#94-challenge)). Code: `program::challenge`. Made only by its bond (creation refused when the creator
is the signer, or not the bond its terms name).

**Terms:** `u8 version (1) ‖ u64 bond ‖ u64 challenger ‖ LenBytes opening ‖ commitment (81 bytes, as the series' ring) ‖
u8 hasBefore ‖ (if 1) the commitment before (81 bytes) ‖ u64 statementPeriod ‖ u64 deadlineSlot ‖ u8 timely (0 or
1)`, the opening as the bond's `challenge` arguments. **Storage:** `"state"`: `u8 status (0 open, 1 answered, 2 settled)`.

**`answer`** (method 1, anyone, up to the deadline slot): `u8 version (1) ‖ u8 form ‖ …`:

- form 1, a path: `Bytes32 contentHash ‖ u64 amount ‖ path` (the shared path format). For `included` the leaf is the
  statement's (`statementKey`, its content hash, amount 0) and the first two fields are not read; for `holds` of a
  service's own leaf it is `key` with this content hash and an amount at least the challenged one. The path has the
  commitment's depth and reaches its root and total.
- form 2, `holds` only, a later statement: `LenBytes statement ‖ LenBytes key ‖ u64 amount ‖ u64 debited ‖ Bytes32
  lastAuth ‖ Bytes32 other ‖ owner`: in the same domain, its sequence above the challenged one and at most the
  commitment's `lastSequence`, signed by one of the bond's keys, its content hash the leaf-statement hash of these.
  For a service's own leaf, `key` is the challenged one; for an owned leaf, below.
- form 3, `holds` of an owned leaf: `u64 amount ‖ u64 debited ‖ Bytes32 lastAuth ‖ u64 creditedBefore ‖ LenBytes
  credits ‖ Bytes32 content ‖ path ‖ owner`, `credits` the leaf's credit list opened
  ([§ Owned leaves](#owned-leaves)). The leaf is the commitment's key with the owned content hash of these, and the
  path reaches the commitment's root and total.
- form 4, `credited` or `deposit`: `Bytes32 salt ‖ u64 amount ‖ u64 debited ‖ Bytes32 lastAuth ‖ u64 creditedBefore ‖ Bytes32
  content ‖ path ‖ u64 creditAmount ‖ creditPath`. The credit entry (`0x01 ‖` the authorization's id, `creditAmount`,
  at least the purpose's `credited`; for `deposit`, the entry `depositCreditId(vault, number)` with at least the
  opening's `amount`) and `creditPath` give the list's root and total; the payee's leaf is the purpose's ids' key
  (for `deposit`, the claimable key of `accountId`) with `salt`, its owned content hash of these and that root, and its path reaches the
  commitment's root and total; it passes the sum rule with that total.

`owner` is `u8 has ‖ (if 1) LenBytes proof`. An **owner's proof** is `LenBytes authorization ‖ LenBytes publicKey ‖
Bytes32 salt ‖ LenBytes ids`; it passes the **owner's check** in a period when the authorization is for the bond's
series and domain, `salt` and `ids` rebuild the key it names, `publicKey` owns that leaf in that period (a claimable
leaf's Account ID; a hold's payee, or its payer in a period that starts after `expirySlot`), and it verifies the
signature.

**The owner's test** ([PG033](../../projects/programs/DECISIONS.md#pg033--no-leaf-is-lowered-without-its-owner)). An
owned leaf's keys run from the statement's period to the commitment's: with a target, the chain from `state` and
`ids`; without, `key` alone. The commitment's key is the last. A form 3 answer passes the **sum rule** (`amount +
debited` is `creditedBefore` plus the list's total) and, with a target, the **floor** (`creditedBefore` at least the
statement's `amount + debited`). These sums, and those of the slash forms, are exact: none wraps at 2⁶⁴. A form 2 answer names the commitment's key, or an earlier one of the chain with
`amount` 0 (an account its owner emptied needn't keep a leaf). Either way: `debited` is at least the statement's, and
`amount + debited` at least the statement's; and if `debited` is above the statement's, `owner` is there, with
`prevDebited + decrease` its `debited` and its id `lastAuth`, naming one of the leaf's keys, and passing the owner's
check in that key's period.

The challenge's whole balance goes to the caller, and it calls the bond's `answered`.

**`settle`** (method 2, only from its bond, by a `slash` for it): once the finalized slot is past the deadline and it
is still open, its whole balance goes back to the challenger.

**Parameters** (`challenge::Params`, read by the bond that opens one): `u8 1 ‖ u64 minDeposit ‖ u64
answerWindowSeconds`. `minDeposit` 1 to 2⁶³ − 1 (default 100); `answerWindowSeconds` 3 600–2 592 000 (default
259 200).

### The distribution

Program `2¹⁶ + 4` ([PROGRAMS § 9.5](PROGRAMS.md#95-distribution)). Code: `program::distribution`. Anyone may make one; a bond's slash does.

**Terms:** `u8 version (2) ‖ u64 tokenId ‖ Bytes32 root ‖ u64 total (1 to 2⁶³ − 1) ‖ u8 depth ‖ u64 pot`. Creation is
refused unless `depth` ≤ `log2 shardLeaves`, `held` = `pot`, and `capacity` ≥ `23 + ⌈2^depth / 8⌉`.
**Storage:** `"claimed"`: leaf `i` is bit `i mod 8` (least first) of byte `⌊i / 8⌋`.

**`claim`** (method 1): `u8 version (1) ‖ u8 form ‖ Bytes32 salt ‖ u8 kind ‖ (kind 3) Bytes32 payeeId ‖ u64
expirySlot ‖ Bytes32 contentHash ‖ u64 amount ‖ path ‖ …`, the path of the distribution's depth. Kind 2, a claimable
leaf: the leaf is `claimKey(salt, accountIdOf(key))`; kind 3, a hold claimed by its payer (PG034): `holdKey(salt,
accountIdOf(key), payeeId, expirySlot)`; any other kind doesn't read. The leaf, with that content hash and amount,
must reach the root and total. Form 1, from an account: `u32 keyIndex`; the signer calls directly, key
`keyIndex` of its account signed the transaction, and the signer is paid. Form 2, with the key: `LenBytes publicKey ‖
u64 destination ‖ LenBytes signature`, the signature `u8 1 ‖ ML-DSA-65` over `"pp-ledger:claim" ‖ 00 ‖ u8 1 ‖
LenUtf8 networkId ‖ u64 distribution ‖ u64 leafIndex ‖ u64 destination`; the destination is paid. Each leaf once (its
bit set by a one-byte write); the share is `⌊pot × amount / total⌋`, out of `held`.

**Parameters** (`distribution::Params`): `u8 1 ‖ u64 shardLeaves`. A power of two, 1 to 2²³ (default 2²⁰).

### The vault

Program `2¹⁶ + 5` ([PROGRAMS § 9.6](PROGRAMS.md#96-vault),
[PG047](../../projects/programs/DECISIONS.md#pg047--the-vault-joins-the-series-and-the-bond-as-built-and--96-is-amended)).
Code: `program::vault`. Made between its series and its bond.

**Terms:** `u8 version (2) ‖ u64 tokenId ‖ u64 owner ‖ u64 series ‖ u64 bond ‖ Bytes32 seriesTerms ‖ u32 depositsKept ‖
u32 payoutsKept ‖ u64 minDeposit`. Creation is refused unless: the creator is `owner`; `onEnd` is the recycle account;
`held` is 0; `series` and `bond` are user-range ids, apart and not the vault's; `depositsKept` and `payoutsKept` are 1
to 2²⁰; `minDeposit` is at least the network's, at most 2⁶³ − 1; `capacity` ≥ `93 + 64 × depositsKept + 65 ×
payoutsKept`; and the account at `series`, as the transaction finds it, is a series whose terms name this vault and
`bond`, whose `owner` is the vault's, and whose terms hash to `seriesTerms` (checked again on every read).

**Storage:** `"state"`, 25 bytes: `u64 deposits ‖ u64 payouts ‖ u8 phase (0 open, 1 drained, 2 closed) ‖ u64
refundFrom` (how many of each it has recorded; after a drain or a close, the first deposit refunded). `"deposits"`:
deposit `n` at byte `(n mod depositsKept) × 64`: `u64 sender ‖ u64 left ‖ u64 returning ‖ u64 slot ‖ Bytes32
reference`. `"payouts"`: payout `n` at byte `(n mod payoutsKept) × 65`: `u8 status (1 owed, 2 paid, 3 cancelled) ‖
u64 amount ‖ u64 destination ‖ Bytes32 debit (zeros for a return) ‖ u64 period ‖ u64 deposit (a return's number + 1;
0 for a withdrawal)`. Every method but `drain`, `refund` and `pay` after a drain reads the series and the bond (the
bond there, naming the vault and the series, the series' owner's); `deposit`, `withdraw`, `return` and `pay` are
refused while the bond is slashed and the vault not yet drained.

**Hashes**, each `SHA-256(tag ‖ bytes)`, with the shared formats (`program::owned`, `pp_program_formats`): a deposit's `reference` is `depositReference(accountId, refNonce)`, tag
`"pp-ledger/deposit-ref/v1"` over `Bytes32 accountId ‖ Bytes32 refNonce`; a withdrawal's authorization `purpose` is
`payoutPurpose(vault, amount, destination)`, tag `"pp-ledger/payout/v1"` over `u64 vault ‖ u64 amount ‖ u64
destination`; a payout's `debit` is `debitOf(key, prevDebited)`, tag `"pp-ledger/payout-debit/v1"` over `LenBytes key ‖
u64 prevDebited`. A redirect is signed over `"pp-ledger:payout-redirect" ‖ 00 ‖ u8 1 ‖ u64 vault ‖ LenBytes key ‖ u64
prevDebited ‖ u64 from ‖ u64 to`.

**`deposit`** (method 1, anyone; the call's `amount` is the deposit): `u8 version (1) ‖ Bytes32 reference`. Refused
unless the vault is open, `amount` ≥ `minDeposit`, the bond is open, and the series is neither `missed` nor
`closed`. A full ring drops its oldest record only when no return of it is pending, the series' oldest kept commitment
whose `deposits` is above its number has stood `checkWindowSlots`, and the bond's lowest open timely period is above
that commitment's. Records `(caller, amount, 0, slot, reference)` and holds `amount`.

**`withdraw`** (method 2, anyone): `u8 version (1) ‖ LenBytes owner ‖ u64 amount ‖ u64 destination ‖ u8 proof ‖ u64
leafAmount ‖ …`, `owner` an owner's proof ([§ The challenge](#the-challenge)) of a claimable leaf. Proof 1, a
statement: `LenBytes statement ‖ Bytes32 other`, signed by one of the bond's keys in the series' domain, its content
hash the leaf-statement hash of the authorization's key, `leafAmount`, `prevDebited + decrease` and the
authorization's id; its period is the oldest kept commitment whose `lastSequence` reaches its sequence. Proof 2, the
leaf: `u64 period ‖ u64 creditedBefore ‖ LenBytes credits ‖ Bytes32 content ‖ path`, the authorization's key with the
owned content hash of these (`debited` `prevDebited + decrease`, `lastAuth` the authorization's id), its path reaching
that period's kept commitment. Refused unless the owner's check passes in that period, the authorization's purpose is
`payoutPurpose(vault, amount, destination)`, `0 < amount ≤ decrease`, `destination` is an account, and no kept payout
has its `debit`. Records an owed payout of that period. The payout ring drops its oldest only when it is paid or
cancelled and, for a withdrawal, its period is below the series' oldest kept.

**`return`** (method 3, the owner): `u8 version (2) ‖ u64 deposit ‖ u64 keep`, `keep < left − returning`. Records an
owed payout of `left − returning − keep` to the deposit's sender, its period the series' `next`, and adds it to
`returning`, so `left − returning` becomes `keep`. Sent again it returns nothing more, before or after the payout is
paid, since paying lowers `left` and `returning` alike
([PG050](../../projects/programs/DECISIONS.md#pg050--a-return-names-what-the-deposit-keeps)).

**`pay`** (method 4, anyone): `u8 version (1) ‖ u64 payout`, an owed one. While the vault is open: the series stands
`current` or `closed`; the payout's period is below the series' `next`; the call's slot is past that commitment's slot
plus `checkWindowSlots` (for a period the ring dropped, the smaller of the oldest kept's slot and the period's grace
end); and the bond's lowest open timely period is above the payout's. After a drain or a close none of these is read.
Pays `amount` from `held` to `destination`; for a return, lowers the deposit's `left` and `returning` by it.

**`redirect`** (method 5, anyone): `u8 version (1) ‖ u64 payout ‖ u64 destination ‖ LenBytes key ‖ u64 prevDebited ‖
LenBytes publicKey ‖ Bytes32 salt ‖ LenBytes ids ‖ LenBytes signature`. An owed withdrawal whose `debit` is
`debitOf(key, prevDebited)`; `salt` and `ids` rebuild `key`, `publicKey`'s Account ID is the leaf's owner's, and it
signed the redirect from the payout's `destination` to the new one, which must be an account.

**`drain`** (method 6, only from its bond's `settle`): `u8 version (1) ‖ u8 hasGood ‖ u64 period ‖ u64 deposits`. Owed
payouts of a later period (all of them without `hasGood`) are cancelled, a cancelled return's amount leaving its
deposit's `returning`. `held` keeps every owed payout plus every deposit from `deposits` on (0 without `hasGood`)
`left − returning`, at most what it held; the vault keeps the bond's `rentPeriods × rentOf(vault)` from its balance
above that, or from the rest of `held`. The phase is drained, `refundFrom` is `deposits`, and the rest of its native
balance goes to the bond.

**`refund`** (method 7, anyone, after a drain or a close): `u8 version (1) ‖ u64 deposit`, from `refundFrom` on. Pays
`left − returning` from `held` to its sender.

**`close`** (method 8, anyone): the bond's `settle` arguments (shard nodes). Refused unless the vault is open, the bond
open with no challenge open, and the series has made a final commitment at least `max(releaseDelaySlots,
checkWindowSlots + 1)` slots ago. As a `drain` over the final commitment, phase closed; what is free then goes into
distributions over it as a settlement's would, or to the recycle account when its total is 0.

**Parameters** (`vault::Params`): `u8 1 ‖ u64 minDeposit`, 1 to 2⁶³ − 1 (default 100).

Known answers (`src/program/test/test_vault.cpp`, computed apart from the code):

| Input | Output (hex) |
|---|---|
| deposit reference, account 32 × `a`, nonce 32 × `n` | `cb118426a3685fcd3495b8aee12a4f258cbaa61c98bf2ed38735cdf61d6dce40` |
| payout purpose, vault 9, amount 400, destination 7 | `b3706e985c126a097b5695591b27078f196dabec4100473771b3e10319504ed8` |
| payout debit, the hold key above, prevDebited 5 | `7d9cf3e2f45b273a124fab9d9216649a51664e3574397694439fece88e840d6c` |

## Producer statistics

`PRODUCER_STATS` (request 1006; `pp-client producers --from A --to B`) counts blocks `[from, to)`
(block 0 excluded) per account: blocks produced (`slotLeader`), the fees of their transactions,
and the **misses charged** — the slots it led while due and skipped (§ Miner registration and
liveness, step 1). Not every empty slot: an idle chain seals a heartbeat block every `heartbeatSlots`, so
a skipped slot is a miss only for a due leader. A reply covers at most 1,000 blocks
(`kMaxProducerStatsBlocks`) and stops at the node's tip; `nextBlockId` says where to ask again.

Misses charged are not on the chain: each node records them as it applies blocks (`Chain`, by block,
rebuilt by its replay at start), so any node holding the range answers the same. Refused for blocks
before the node's first (a node started at a checkpoint).

## Transfers to an account

`TX_TO_ACCOUNT` (request 3006; `pp-client transfers-to --account A --from H [--after HASH] [--through-tip]
[--also-from]`; pp-http `/api/chain/accounts/{id}/transfers`, [SERVICE_API.md](SERVICE_API.md); projects/account-watch
AW001, AW004, AW005) reads the transfers to one account in **final** blocks, from a height on, for a service that
counts what it was paid — or, asked to (version 2), up to the tip, each with when its block is final; and, asked to
(version 3), the transfers from the account in the same blocks, for a wallet that shows the account's history.

Request (`Client::TransfersToRequest`, binary-packed): `u32 version (1, 2 or 3) ‖ u64 accountId ‖ u64 fromHeight ‖
Bytes afterHash`, in version 2 and above `‖ bool throughTip`, and in version 3 `‖ bool alsoFrom`. `afterHash` is the
32-byte hash of block `fromHeight - 1` as the reader holds it, or empty (a first read, no check). Another version is
refused; `Client::fetchTransfersTo` sends version 3 when `alsoFrom` is set, else 2 when `throughTip` is, else 1.

Reply (`Client::TransfersToResponse`), in the request's version: `u32 version ‖ Str networkId ‖ Bytes genesisHash ‖
bool hasFinalized ‖ u64 finalizedHeight ‖ bool rewound ‖ transfers ‖ u64 nextHeight ‖ Bytes lastHash`, each transfer
`u64 height ‖ u64 index ‖ u16 type ‖ u64 tokenId ‖ u64 fromAccountId ‖ u64 amount ‖ u64 fee ‖ Bytes meta`; in version
2 and above then `‖ i64[] finalAt`, one a transfer in their order (a reply with another count is malformed): its
block's `finalAt`, the Unix second from which it is final. In version 3 then `‖ transfersFrom`, each `u64 height ‖ u64
index ‖ u16 type ‖ u64 tokenId ‖ u64 toAccountId ‖ u64 amount ‖ u64 fee ‖ Bytes meta ‖ i64 finalAt` (empty unless
`alsoFrom` was asked).

- **Which records:** a `T_DEFAULT` whose `toWalletId` is the account (any token), and the `T_NEW_USER` that opened it,
  in block order, then record order. `(height, index)` names a transfer: `index` is the record's position in its
  block. `meta` is the record's, as its sender signed it.
- **Each moved its amount:** a block applies whole or is refused — a record that fails (balance, fee, window,
  duplicate id, an ended or missing account) fails its block, and `stateRoot` commits to the result — so every listed
  transfer moved `amount` from `fromAccountId` to the account and paid its `fee`.
- **Final only:** blocks `[fromHeight, finalizedHeight]`, at most 1,000 (`kMaxTransfersToBlocks`) and a block's worth
  of bytes a reply, whole blocks. `nextHeight` is the next block to read and `lastHash` the hash of block
  `nextHeight - 1`: the next request's `fromHeight` and `afterHash`. With nothing final at or above `fromHeight`, the
  reply is empty and `nextHeight` is `fromHeight`.
- **The chain:** `networkId` and `genesisHash` (block 0's hash; empty when the node holds the chain from a
  checkpoint, as a miner may and a relay never does) name the chain read. When the node's block `fromHeight - 1` is
  not the one `afterHash` names, the reply is `rewound` and reads nothing: the reader's chain and the node's differ
  below where it reads.
- **Through the tip** (version 2, `throughTip`; AW004): blocks `[fromHeight, tip]` with the same bounds, final or
  not; a transfer is final when its `height` is at or below `finalizedHeight`. A block above `finalizedHeight` can
  still be dropped (a rewind above the final height runs on its own, [BEACON_AUTHORITY.md §
  Rewind](BEACON_AUTHORITY.md#rewind)): a reader keeps this cursor apart from the final one and, on `rewound`, reads
  the tail again from the final one. A transfer it no longer lists is gone; the same transfer sent again can come
  back in another block, with a later `finalAt`.
- **From the account** (version 3, `alsoFrom`; AW005): in the same blocks, each `T_DEFAULT` whose `fromWalletId` is
  the account (any token) and each `T_NEW_USER` it opens and funds, in block order, then record order, with the
  account paid (`toAccountId`) and its block's `finalAt`. The bounds and paging are the same: a page's bytes count
  both lists. A transfer from the account to itself (the chain refuses one) is listed among the transfers to it only:
  a record is in one list at most, so a block's rows take fewer bytes than the block, and a page whose first block is
  taken whole fits one message.
- **Not listed**, in either list: what a program's records move — the funding of a `T_PROGRAM_CREATE`, the amount of
  a `T_PROGRAM_CALL`, what a call's effects pay an account — and the fees of other records. The lists are the
  transfers to the account and from it, not everything that changed its balance.
- **Refused** for a block the node does not hold (before its first, or above its tip), and for `afterHash` with
  `fromHeight` 0.

## Account proofs

A client can know an account without believing the node that tells it (a wallet's verified read):

1. **Block 0** is the one whose hash it pinned (from a source it trusts): its hash recomputed from its
   contents (`verify::checkGenesis`).
2. **The beacon key in force**: `AUTHORITY_PROOF` replayed from block 0, each step signed by the admin
   set in force at its point (`verify::authorityAt`, `AuthorityTrail::replayProof`); a node can leave
   steps out, not forge them — a tip signed by a later generation then fails to verify. The same replay
   gives **the config in force** at that epoch and any update pending, with the epoch it applies from
   (`AuthorityTrail::config`, `AuthorityTrail::pending`; [§ Config updates](#config-updates)): no state
   root commits the config, and the genesis account's attachment is its own, not the config. A node
   leaving out the latest `T_CONFIG` gives an older config, as it gives an older authority.
3. **The signed tip** (`STATUS.signedTip`), checked with that key (`AuthorityTrail::verifyTip`).
4. **The blocks under it**: each hash recomputed, each linked by `previousHash`, the first the tip's, and
   each block's records the ones its header commits (`txRoot`, § Commitments): a block's hash covers its
   header only, so a node could otherwise serve a true header with a record left out
   (`verify::checkBlocksUnderTip`). Neither `committee` nor `producerSignatures` is covered: a client
   reads neither from a node's block. The transfers to an account in a checked block are
   `verify::transfersTo`, the filter `TRANSFERS_TO` uses; those from it, `verify::transfersFrom`.
5. **The account**: `ACCOUNT_PROOF` (request 2003, payload `uint64 accountId`) answers with the account
   in the state root of the node's tip block — `blockId`, `stateRoot`, whether present, the leaf's fields
   (`wallet`; `lastWriteBlockId`, the block of the account's last whole rewrite: its registration, a
   renewal, a self-update (record 4), or for genesis a config update (record 3). A program call, miner
   state, a domain or an account recovery change it in place and leave it as it was, so it does not say
   when the account last changed; `attachmentHash` follows every change) and the path's siblings, the empty subtree's
   left out (`siblingMask` bit *h*: `siblings` carries height *h*'s, leaf level first). The client
   recomputes the leaf (§ Commitments) and the root along the path, and compares it with that block's
   `stateRoot` (`verify::checkAccountProof`). An absent account's leaf is the empty one: absence is
   proven too.
6. **Its attachment** (`UserAccount.meta`: what a program keeps there, read with the program's own
   reader): held to the proof's `attachmentHash` (`verify::checkAttachment`). One fetched apart from the
   proof can be newer than it, and is then refused: ask again.

`verify::readAccount` (`ledger/chain/CheckedRead.h`) does all six through one node's `Client`. A
checked tip still leaves one thing to the node: which tip it shows. `verify::tipTime` gives the tip
block's slot and that slot's start, for a client to compare with its own clock.

A transfer listed by `TX_TO_ACCOUNT` is the node's word until it is checked. `verify::checkTransfer`
finds it in a block under a checked tip: its type, token, sender, amount, fee and meta, and its
`finalAt` when the listing gives one. It is final when that block's `finalAt` is at or before the
tip block's slot start. Given `STATUS.signedFinal`, the run goes down from the block the statement
names, and a transfer at or below that block is final (FN010). `verify::checkTransferFrom` checks one
listed among `transfersFrom` the same way (AW005). What a listing leaves out stays the node's choice.

A node refuses `ACCOUNT_PROOF` while its account state is ahead of its tip (a block being sealed); a
proof above the latest signed tip waits for the next one. `pp-client verified-account ID
--genesis-hash HEX` does all five and prints the account only if they hold.

## Miner sign-in (`REGISTER` request)

Network-level: a miner announces itself to its upstream. It does not make the account a miner
on chain ([Miner registration and liveness](#miner-registration-and-liveness)).

`MinerInfo` (Meta, binary-packed in the request): `id`, `issuedAt` (signer's Unix seconds),
`peerId` (the AMP peer id the miner sends from), `signatures` (`binaryPack(vector<string>)`), and
`tLastMessage` (set by the beacon when recorded). `MINER_LIST` leaves `peerId` out.

Each signature is an ML-DSA signature by what signs for the miner — its producer key when it has one,
else its account's keys ([Miner producer keys](#miner-producer-keys)) — over:

```
"pp-ledger/miner-register/v3" || pack(networkId) || pack(id) || pack(issuedAt) || pack(peerId)
```

`networkId` is the one the upstream advertises in `STATUS`. Accepted only if the
signatures satisfy the producer key in force (one signature), else the account's `publicKeys` /
`minSignatures` (not a system account), the account is a **registered miner on chain** (`T_MINER_REGISTER`; the beacon checks),
`|now − issuedAt| ≤ 5 min`, and `issuedAt` is newer than the recorded registration (a miner signs none more than
5 min ahead of its own clock: [LEDGER_TOPOLOGY.md § Time and slots](../architecture/LEDGER_TOPOLOGY.md#time-and-slots)). The node a
registration reached directly trusts **the peer it names** (`peerId`), and only when that peer sent
it — never whichever peer delivered it; one peer per miner, a newer registration's replacing it.

## ChainNode / storage envelope

```text
ChainNode { block, hash }  // hash = SHA-256(header)
RawBlock  { data = Block::ltsToString(), hash }
```

Persisted via `VolumeStore` / `FileDirStore` / `FileStore` — see [LEDGER_STORAGE.md](LEDGER_STORAGE.md).
