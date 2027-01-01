# Beacon authority

How a node tells the real beacon's chain from any other, through any number of relays: what the
beacon signs, who certifies its key, how nodes adopt blocks, and how the authority changes hands.
Normative; rationale and history in [projects/beacon-authority](../../projects/beacon-authority/DESIGN.md)
([DECISIONS.md](../../projects/beacon-authority/DECISIONS.md)). Encoding conventions, records and the
genesis meta are in [WIRE_SCHEMA.md](WIRE_SCHEMA.md); the node files named here in
[LEDGER_STORAGE.md § Node state files](LEDGER_STORAGE.md#node-state-files).

## Trust chain

```text
genesis block (T_GENESIS, signed by the genesis quorum)
 ├─ recovery set ──── T_RECOVERY ───► replaces the admin set (announced, applied delayEpochs later)
 ├─ admin set (genesis account) ── T_CONFIG ──► replaces itself
 │                               └─ T_BEACON_CERT ──► beacon generation N+1 (its signing key)
 └─ beacon generation 1 (its signing key)
                                   beacon key ──► signed tip ──► every block below it (hash chain)
```

A node checks a signed tip by following this chain from what it already holds — never on an
upstream's word. A client holding nothing but block 0's hash follows it the same way, down to an
account in a block's state root ([WIRE_SCHEMA.md § Account proofs](WIRE_SCHEMA.md#account-proofs)). Peer ids pinned in configs remain a convenience, not the trust anchor.

## Formats

Versioned forms start with their `uint32` version and are refused at any other version; there is
no migration (networks start from a new genesis on a change).

| Form | Version | Fields, in order | Carried in |
|------|---------|------------------|-----------|
| `ChainAuthority` | — (genesis meta v14) | `recovery {publicKeys, minSignatures, delayEpochs}`, `beacon` (a `BeaconCertificate`, unversioned), `hasPendingRecovery`, `pendingRecovery {announcement, announcedAt, applyEpoch}` | `GenesisAccountMeta.authority` ([WIRE_SCHEMA.md § Config updates](WIRE_SCHEMA.md#config-updates)) |
| `BeaconCertificate` | 3 | `networkId`, `generation`, `publicKey`, `cutoverHeight`, `cutoverHash`, `dialHints`, `seedAnchor`, `seedAnchorEpoch`, `seedChainLength` | `T_BEACON_CERT` `meta` |
| `RecoveryAnnouncement` | 1 | `networkId`, `adminPublicKeys`, `adminMinSignatures` (`uint8`) | `T_RECOVERY` `meta` |
| `SignedTip` | 1 | `networkId`, `generation`, `height`, `blockHash` (raw), `signature` | `STATUS.signedTip`, `data/signed-tip.dat`; `STATUS.generationTip`, `data/generation-tip.dat` |
| `TipReply` | — | `nextBlockId`, `hasSignedTip`, `signedTip` (unversioned) | `BLOCK_WAIT`, `BLOCK_ADD` replies |
| `SignedFinal` | 1 | `networkId`, `generation`, `tipHeight`, `tipHash` (raw), `hasFinal`, `finalHeight`, `finalHash` (raw), `finalSlot`, `signature` | `STATUS.signedFinal`, `data/signed-final.dat` ([§ Signed final block](#signed-final-block)) |
| `FinalFault` | 1 | `tip` (unversioned), `statement` (unversioned), `equivocation`, `other` (unversioned) | a relay's `data/final-fault.dat` |
| `Equivocation` | 1 | `first`, `second` (unversioned tips, `first.blockHash < second.blockHash`) | `STATUS.equivocation`, `EQUIVOCATION_ADD`, `data/equivocation.dat` |
| `AuthorityProof` | — | `steps`: `AuthorityStep {blockId, epoch, record}`… | `AUTHORITY_PROOF` reply |
| `RecoveryStatus` | — | `announcedAt`, `applyEpoch`, `adminPublicKeys`, `adminMinSignatures` | `STATUS.recovery` |
| `RewindReport` | 2 | `keptUpTo`, `droppedUpTo`, `generation`, `crossedFinality` | `STATUS.rewound`, `data/rewind.dat`, `data/rewound.dat` |
| `GenesisImport` | — (genesis meta v14) | `predecessor {networkId, height, blockHash, stateRoot, header}`, `accountCount`, `systemKeys`: `{id, publicKeys, minSignatures}`… (reserve, registrar, fee, recycle) | `GenesisAccountMeta.import` of a re-genesis's `T_GENESIS` ([§ Importing genesis](#importing-genesis)) |
| `T_IMPORT` meta | — | a `StateSnapshot` account: `id`, `wallet`, `blockId` (the old chain's), `attachment` | `T_IMPORT` (20) |
| `StateSnapshot` | 3 | `predecessor {networkId, height, blockHash, stateRoot, header}` (raw hashes; `header`: block *H* without its body), `config` (`BlockChainConfig` in force at `height`), `accounts`: `{id, wallet, blockId, attachment}`… by ascending id — the account leaf's fields (`attachment` in full; the leaf hashes it) | `pp-client export-state` file, for a re-genesis to import ([§ State export](#state-export)) |

Code: `include/ledger/chain/Types.h` (authority, certificate, announcement), `include/ledger/client/Client.h` (tip,
final block statement, evidence, replies), `src/server/FinalStatementCheck.h` (`FinalFault`).

## Genesis authority

Set by `T_GENESIS` (so signed by the genesis quorum) and carried unchanged by every later genesis
meta, except as the records below change it.

| Field | Meaning |
|-------|---------|
| `recovery.publicKeys` | Raw ML-DSA-65 keys of the recovery set: distinct, none an admin (genesis account) key |
| `recovery.minSignatures` | 1 ≤ m ≤ key count |
| `recovery.delayEpochs` | ≥ 1; epochs between announcing and applying a recovery |
| `hasPendingRecovery`, `pendingRecovery` | A recovery announced and not applied yet (below); none at genesis |
| `beacon.networkId` | The chain's `networkId` |
| `beacon.generation` | 1 at genesis |
| `beacon.publicKey` | Raw ML-DSA-65 beacon signing key: neither an admin nor a recovery key |
| `beacon.cutoverHeight` | 0 at genesis |
| `beacon.cutoverHash`, `beacon.dialHints` | Empty hash at genesis; hints optional (as below) |
| `beacon.seedAnchor`, `beacon.seedAnchorEpoch`, `beacon.seedChainLength` | The beacon's seed chain ([§ Seed chain](#seed-chain)); `--init` sets anchor `H^10000(s)`, epoch 0, length 10000 |

Code: `ChainAuthority`, checks in `chain_tx::validateGenesisAuthority`. `pp-beacon --init`
generates the generation-1 key (`keys/beacon-signing.key`, `.pub`) and the seed secret
(`keys/beacon-seed.secret`, hex, 0600), and certifies both in the genesis record.

## Later generations — `T_BEACON_CERT` (record 18)

The admin set (genesis account, its `minSignatures`) certifies the next beacon. The record's `meta`
is a `BeaconCertificate` (version `3`, then `networkId`, `generation`, `publicKey`,
`cutoverHeight`, `cutoverHash`, `dialHints`, `seedAnchor`, `seedAnchorEpoch`, `seedChainLength`); fee `0`; when `idempotentId` is non-zero (`mk-beacon-cert` sets one), an
idempotency key (genesis account, `idempotentId`) with the usual validation window — except a certificate
with a cutover, which has neither: it commits only in block `cutoverHeight` + 1, after the new beacon
takes over, and binds nodes out of band until then ([§ Taking over](#taking-over)). Rules (`chain_tx::validateNextBeaconCertificate`):

- `networkId` is the chain's; `generation` is exactly the one in force + 1;
- `publicKey` is a well-formed ML-DSA-65 key that is not the current beacon key, an admin key or a
  recovery key;
- `cutoverHeight` (the last height the previous generation may sign) does not go back, and the
  block that commits the record is at most `cutoverHeight + 1`: the previous generation never
  signs past it. `2^64−1` (`mk-beacon-cert` without `--cutover`; `kNoCutover`) is none — the old
  key signs until the certificate commits: an honest rotation. In force, the certificate's
  `cutoverHeight` is the block before the one that commits it: the last block the previous
  generation signed (`chain_tx::certificateInForce`);
- **with a cutover**, `cutoverHash` is the 32-byte hash of block `cutoverHeight` — the admins vouch
  for it — and the record commits exactly in the next block, whose `previousHash` it must equal
  (`validateCutoverBlock`; `AuthorityTrail` checks it too); without one, `cutoverHash` is empty. The
  cutover may not drop the block that committed the generation in force: above generation 1 it is
  above the cutover in force. `mk-beacon-cert --cutover` reads block `cutoverHeight` from a node
  (`-b --host`), computes its hash and prints what the cut drops before the admins sign;
- `dialHints`: at most 8 multiaddrs (each 1–256 bytes) of gateways — relays in front of the new
  beacon, never the beacon itself — where nodes may look for it (`--dial-hint`). Hints only: nodes
  trust tips, not addresses;
- `seedAnchor` is empty or 32 bytes; with an anchor, `seedChainLength` is 1 to 100000
  ([§ Seed chain](#seed-chain)). A certificate without one is legal: the beacon contributes no seed;
- not in the genesis block (that block certifies generation 1);
- **at most one per block** — a block holding two is refused whole (`validateAuthorityRecordCount`;
  `AuthorityTrail` likewise). The certificate is in force as soon as its block applies; a genesis
  meta (renewal, `T_CONFIG`) from then on carries it.

Out of band (a certificate a node receives outside a block), `Chain::verifyBeaconCertificateRecord`
checks the same record against the authority the node has: any generation above the one in force
passes, so a node that is behind can still recognise a newer beacon.

## Seed chain

The beacon contributes to each epoch's seed without being able to choose it late. The certificate
commits to a hash chain: `seedAnchor` = `H^N(s)` for a secret `s`, `H(x) = SHA-256("pp-ledger/beacon-seed/v1" || x)`,
`N` = `seedChainLength`, counted from `seedAnchorEpoch`. The reveal for epoch `e`
(`seedAnchorEpoch < e ≤ seedAnchorEpoch + N`) is `H^(N − (e − seedAnchorEpoch))(s)`; the beacon
publishes it during epoch `e − 1` in a `T_BEACON_SEED` record ([WIRE_SCHEMA.md](WIRE_SCHEMA.md#t_beacon_seed-record-22)),
signed by the certified beacon key, and the seed of `e` mixes it
([WIRE_SCHEMA.md § Epoch seed](WIRE_SCHEMA.md#epoch-seed)). An empty `seedAnchor`, a chain used up, or
a missing reveal gives the "absent" seed for that epoch: the network goes on, only without the
beacon's contribution.

What can still bias a seed is a bit, never a value. The beacon may withhold a reveal (the absent
seed instead of its reveal). A producer has the same include/omit bit, only when every earlier
block of `e − 1` left the pooled reveal out: the leader of `e − 1`'s last block then picks the
reveal seed or the absent seed for `e`. Honest leaders keep the pooled reveal a place ahead of
due renewals, so it lands even in renewals-only blocks and this case is rare.

Secret files (hex, 0600, in the beacon's work directory):

| File | Use |
|------|-----|
| `keys/beacon-seed.secret` | Written by `--init` (never overwritten); its anchor is in the genesis certificate |
| `keys/beacon-seed.next.secret` | Optional; staged for a promoted generation |

The beacon matches the certificate in force against both files and pools its reveal for the next
epoch each turn until the chain records it. If neither matches, it logs a warning and reveals nothing.
Permissions are not checked on load.

**Promotion.** The new beacon's chain is made before the certificate:

1. `pp-client beacon-seed-keygen -o beacon-seed.next.secret [--length N]` prints the anchor and
   length (default 10000); the secret is never printed. Copy the file to the promoted beacon's
   `keys/beacon-seed.next.secret`.
2. `pp-client mk-beacon-cert ... --seed-anchor <hex> --seed-anchor-epoch <n> --seed-chain-length <N>`;
   `<n>` is an epoch at or before the one the certificate commits in. Without `--seed-anchor` the
   certificate has no seed chain and the tool says so; `--seed-anchor-epoch` or
   `--seed-chain-length` without `--seed-anchor` is refused.
3. The admins sign (`sign-tx`) and `submit-tx`, as for any certificate.

This change is for new networks only: certificates before version 3 are not readable.

## Recovery — `T_RECOVERY` (record 19)

The recovery set replaces the admin set, announced on chain and applied `delayEpochs` later. The
record's `meta` is a `RecoveryAnnouncement` (version `1`, then `networkId`, `adminPublicKeys`,
`adminMinSignatures`); fee `0`; idempotency key (genesis account, `idempotentId`, non-zero) with the
usual validation window. It is **signed by the recovery set** in the authority —
`recovery.minSignatures` of its keys — not by any account. Rules
(`chain_tx::validateRecoveryAnnouncement`):

- `networkId` is the chain's; no recovery is pending already; at most one per block (a block
  holding two is refused whole); not in the genesis block;
- the new admin set has the genesis shape — 3 to 32 distinct well-formed ML-DSA-65 keys,
  2 ≤ `adminMinSignatures` ≤ key count — and none of its keys is a recovery key or the beacon key.

Committed in a block of epoch E, it is put in the authority as pending: `announcedAt` = that
block, `applyEpoch` = E + `delayEpochs`. Genesis metas carry it from then on, so a node starting
at a checkpoint sees it too.

- **Freeze:** while it is pending, the admin set issues nothing that changes the authority or the
  config — a `T_CONFIG` or a `T_BEACON_CERT` in a block of an epoch before `applyEpoch` is refused,
  and out of band every certificate is refused (one already held is dropped when the announcement
  commits). The admin set cannot cancel the recovery.
- **Apply:** the first block whose epoch is at or after `applyEpoch` replaces the genesis account's
  keys and threshold with the new set **before its records apply**, in place (the account's
  `blockId`, where renewal reads its meta, does not move), and clears the pending recovery. A
  certificate held out of band is checked again (the admins who signed it are gone).
- **Visible:** the beacon's and relays' `STATUS` carries `recovery` (`announcedAt`, `applyEpoch`,
  the new keys and threshold; absent if none) and `pp-client -b status` prints it; every node logs an error-level alert when the
  announcement commits, at each new epoch while it is pending, and when it applies.
- **Following it** (`AuthorityTrail`): sync and `AUTHORITY_PROOF` replays verify the announcement
  against the recovery set, apply the freeze, and replace the admin set at the apply epoch. Each
  authority step carries its block's epoch (`AuthorityStep {blockId, epoch, record}`); a replay up
  to a block takes that block's epoch too.

Tooling: `pp-client mk-recovery --network-id … --admin-pubkey … ×N --min-signatures M -o file`,
then `sign-tx` by each recovery key holder, then `submit-tx` to a relay or the beacon.

## Signed tip

The beacon signs **every block it commits** with its signing key, after the block is durably
stored, and keeps only the latest signature (`Client::SignedTip`):

| Field | Meaning |
|-------|---------|
| `networkId` | The chain's |
| `generation` | The beacon certificate in force for that block |
| `height` | Block index |
| `blockHash` | Raw block hash |
| `signature` | ML-DSA-65 by the certificate's key over `"pp-ledger/signed-tip/v1"` ‖ pack(`networkId`) ‖ pack(`generation`) ‖ pack(`height`) ‖ pack(`blockHash`) |

One signature authenticates the hash chain below it, so the block format does not change.

- **Never two tips at one height.** The beacon commits the block durably, then writes the tip to
  `data/signed-tip.dat` (version `1`, synced to the device) before serving it
  ([LEDGER_STORAGE.md § Durability](LEDGER_STORAGE.md#durability)), and never signs a different block at or below the height stored there.
  At start it refuses a ledger that ends below that tip or holds another block at its height
  (restore the ledger it signed), and signs the committed tip if it is not signed yet (genesis
  after `--init`, or a crash between commit and signing). With **no** `signed-tip.dat`, a beacon
  holding the key in force whose ledger holds blocks past genesis refuses to start — a directory
  moved without the file, whose ledger may be older than the tip the last host signed — unless
  started with `--accept-ledger-tip`; a rewind that dropped the tip, or a beacon taking over, is
  not refused (bp4). Moving the beacon keeps its key, generation and this file
  ([MOVING_THE_BEACON.md](../ops/MOVING_THE_BEACON.md)).
- **Only the certified key signs.** The beacon holds `keys/beacon-signing.key` and, staged for a
  rotation, `keys/beacon-signing.next.key`; it signs with whichever the certificate in force names.
  If it names neither — or a later certificate it holds out of band names another key — that
  generation belongs to another beacon: this one **stands down**. It refuses `BLOCK_ADD`,
  `TX_ADD` (except a beacon certificate, which it keeps but does not pool), `TX_PULL` and
  `REGISTER`; it serves reads and still takes `EQUIVOCATION_ADD`.
- **Where it travels:** the beacon's and relays' `STATUS` (`signedTip`, the packed versioned tip;
  absent before the first; beside it `certificate`, see [Certificates out of band](#certificates-out-of-band),
  and `equivocation`, see [Equivocation halt](#equivocation-halt)), and the `BLOCK_WAIT` and
  `BLOCK_ADD` replies, which are `TipReply {nextBlockId, hasSignedTip, signedTip}`. A `BLOCK_ADD`
  reply for a new block carries the tip that covers it; for a block the node already holds, the
  latest tip it holds (which may be higher). Relays keep the newest tip they hear from upstream
  that verifies (higher height, or higher generation at one height) and pass it on unchanged. A
  miner's `STATUS` is its own `MinerStatus` and carries none of these.

## Signed final block

With each tip it signs, the beacon signs a statement naming the final block under it (projects/finality FN010):
the highest block whose `finalAt` is at or before the start of the tip block's slot (FN009's rule), or none yet
(`Client::SignedFinal`):

| Field | Meaning |
|-------|---------|
| `networkId`, `generation`, `tipHeight`, `tipHash` | The signed tip it is for, exactly |
| `hasFinal` | Whether a block is final under that tip yet; without one, the three below are 0, empty and 0 |
| `finalHeight`, `finalHash`, `finalSlot` | The final block: its index, raw hash and slot |
| `signature` | ML-DSA-65 by the generation's key over `"pp-ledger/signed-final/v1"` ‖ pack(`networkId`) ‖ pack(`generation`) ‖ pack(`tipHeight`) ‖ pack(`tipHash`) ‖ pack(`hasFinal`) ‖ pack(`finalHeight`) ‖ pack(`finalHash`) ‖ pack(`finalSlot`) |

It is a function of the headers the tip already signs (`Chain::finalStatementFor`), so it adds no trust to a client
that takes the beacon's signature for the chain. It carries no `finalAt`: a client that wants it reads the one block
whose hash is `finalHash`.

- **The beacon** signs it right after the tip and writes it to `data/signed-final.dat` after `signed-tip.dat`. One
  tip has one statement: it never signs a second naming another block for a tip (`TipSigner::signFinal`). At start
  it signs one for the stored tip if it has none; a statement for an older tip (a crash between the two writes) is
  not read, and a rewind that drops the tip drops its statement. A failure to make one is logged; the tip is then
  served without one.
- **Where it travels:** `STATUS.signedFinal`, only beside the `signedTip` it names. `TipReply` does not carry it.
  Old readers ignore the key, and a reader takes a version it does not know as no statement, never as a failed
  `STATUS` (`SignedFinal::versionOf`); version-1 bytes that do not parse are a broken reply. A relay's tip may
  briefly show without its statement: a tip from a reply that does not carry one (`BLOCK_WAIT`, `BLOCK_ADD`,
  `REGISTER`) has it fetched with a `STATUS` refresh once the relay holds the tip's block. No statement never
  means nothing is final.
- **Relays check it.** A relay keeps the statement heard beside the tip it holds, when that generation's key
  signed it, and checks it against its own headers once it holds the tip's block (`FinalStatementCheck`); it serves
  it only then, unchanged. A statement whose tip's block is not held yet waits: lag is not a mismatch.
- **A client reads it** with `verify::finalOfTip(trail, tip, statement)`: the tip checked (`verifyTip`), the
  statement naming exactly that tip, signed by that generation's key, a final block below the tip with a 32-byte
  hash, or none. A client that reads the named block itself checks its hash, height and slot against the
  statement. With no statement served, it falls back to `verify::finalUnderTip` (from the headers), or counts
  nothing final: never to a relay's `finalizedHeight`.

**A final equivocation:** two statements, both validly signed by the generation's key, for one tip (network,
generation, height, hash) naming different final blocks (`hasFinal`, `finalHeight`, `finalHash` or `finalSlot`).
It proves the key misused with no header needed. The same naming with other signature bytes is not one (ML-DSA
signs with fresh randomness, and the beacon re-signs at start).

**A mismatch or a final equivocation is refused and reported, not a halt.** Every node checks `finalAt` in each
header itself, so blocks are unaffected; only the shortcut is withdrawn. The relay passes the statement on no
further, logs an error-level alert, keeps the evidence in `data/final-fault.dat` (`FinalFault`: the tip, the
statement, and the second statement of an equivocation), and passes no `signedFinal` of that generation afterwards.
`STATUS.finalFault` and `HEALTH.finalFault` (gauge `pp_ledger_final_fault`, [NODE_METRICS.md](NODE_METRICS.md)) name
the generation, so a client tells a withdrawal from a relay that serves no statements; the flag is a reason to show,
never a check. The operator keeps `data/final-fault.dat` and reports it to whoever holds the key: nothing to clear,
nothing to restart. Statements pass again from the next generation (a new key, by rotation); the flag stays until
then, across restarts.

## Adoption rule

Relays and miners adopt blocks under this rule. A tip *verifies* when it names this chain's
`networkId` and the beacon generation in force at its height, and its signature checks with that
generation's key. The node finds that generation by following the blocks up to the tip from its own
state (`AuthorityTrail`): a `T_CONFIG` replaces the admin set, a `T_BEACON_CERT` raises the
generation, each only if the admin set in force at that point signed it (for a certificate, under
the on-chain rules above), and a `T_RECOVERY` signed by the recovery set freezes the admin set and
later replaces it. A tip of an older generation is superseded — once a certificate for generation
N+1 is in force, generation N signs nothing above it (in force, its `cutoverHeight` is the block
before the certifying one); a later generation no block certifies does not verify. Nor does a tip
above the cutover of a later certificate the node holds out of band, or a tip of a generation it
holds equivocation evidence for, above that evidence's height.

- **Sync** (`BlockSync`) commits only blocks a verified tip vouches for: it takes the upstream's
  tip from `STATUS`, fetches the blocks from the local tip up to it, checks that each hashes to
  what it claims and extends the one below it up to the signed hash, and only then applies them.
  Blocks above the tip wait for the next tip. A local tip at the signed height with another hash
  fails the sync.
- **Own blocks:** a miner commits the block it produced only when a `BLOCK_ADD` reply carries a
  verified tip for exactly that block (height and hash); a relay forwarding a `BLOCK_ADD` stores
  the block under the same rule. Otherwise the block arrives later by sync, if the beacon took it.
- **Upstream choice:** a relay or miner with several upstreams follows the one whose signed tip has
  the highest generation it could verify, then the longest chain; a false claim fails its sync and
  the node moves on ([§ Upstreams](#upstreams)).
- **First block:** a node with no blocks authenticates its whole range from its first block —
  genesis (its `T_GENESIS`) or a checkpoint (its opening genesis renewal) — which gives the
  authority and admin set the tip must verify under; nothing commits before. Later genesis
  renewals must agree with the authority followed. That first block is the node's root of trust:
  - a **relay** starts at genesis and may pin it (`networkAnchor.genesisHash`);
  - a **miner** starts at the upstream's checkpoint. Pinning genesis, it fetches `AUTHORITY_PROOF`
    up to the checkpoint and replays it from genesis (below); the checkpoint's renewal must carry
    the authority and admin set the replay reaches, else the miner starts at genesis. The sync
    checks the block it actually starts from again.

  Without a pin the first block is taken on trust.

## Certificates out of band

A certificate is self-verifying (genesis → admin set → certificate), so it may reach a node before
any block commits it — the case of a stolen beacon key, whose holder will never commit its
successor. Every node keeps the highest one it sees:

- **Channels.** The beacon's and relays' `STATUS` carries `certificate` (the packed `T_BEACON_CERT`
  record): the one the node holds out of band, else the latest committed one in the blocks it holds
  (absent at generation 1, and on a node that started at a checkpoint above the certifying block).
  A `TX_ADD` of a `T_BEACON_CERT` is offered at every node it passes — relays and miners keep it and
  forward it, kept or not (when forwarding fails, the reply still says it was kept); the beacon
  keeps it and pools it (a beacon that stood down keeps it only), and refuses one that is not
  above the generation in force or held. An operator hands a node a certificate file with
  `pp-client submit-tx` to that node: the signed record, or the same bytes as a `.ppcert`
  (`pp-client beacon-cert-file`; kind `beacon-certificate`, pp-specs
  [contracts/sharing/FILES.md](https://github.com/people-post/pp-specs/blob/main/contracts/sharing/FILES.md)), which
  any channel may carry: the node verifies it against genesis and the admin set either way.
- **Kept** (`Chain::offerCertificate`): verified against the node's own committed state as above;
  kept if its generation is above both the one in force and the one held. At the generation held, one with a
  cutover replaces one without, kept and forwarded like a newer one
  ([B039](../../projects/beacon-authority/DECISIONS.md#b039--at-one-generation-a-cutover-certificate-replaces-one-without));
  any other is refused with a warning, the first staying. The record is written to
  `data/beacon-cert.dat` before the offer returns and offered again at start. It is dropped, and
  its file removed, once a block commits its generation (or a later one), or when an admin
  rotation leaves it unsigned. A node with no blocks cannot verify it: it keeps a stored one until
  its first block and refuses offers until then, so **its first sync is not bounded by it**.
- **Effect**, until a block commits that generation: a tip of an older generation **above its
  cutover does not verify**, whatever key signed it — at sync (the upstream's `STATUS` certificate
  is offered before its tip is checked), on `BLOCK_ADD` replies, and for the tip a relay serves (a
  relay stops serving one the certificate rules out). Relays and miners rank such an upstream last
  ([§ Upstreams](#upstreams)). A beacon holding no key the certificate names stands down; one that holds it (a staged rotation)
  commits no block above the cutover that does not commit a certificate; one that holds it but not the
  key in force takes over ([§ Taking over](#taking-over)).
- **A rotation's bound**
  ([B038](../../projects/beacon-authority/DECISIONS.md#b038--a-held-rotation-certificate-is-bounded-by-the-lowest-tip-of-its-generation)):
  a certificate with no cutover bounds nothing by itself. A node holding one keeps the lowest tip
  of its generation it verifies (this network's, that generation's, signed by the key the
  certificate names; the block it names is not checked), at height *h*; until a block commits the
  generation, a tip of an older generation **at *h* or above does not verify**, as with a cutover at
  *h* − 1, and such an upstream ranks last. *h* only goes down. Every tip the node reads counts: an
  upstream's `STATUS` (`generationTip`, then `signedTip`), `BLOCK_WAIT` and `BLOCK_ADD` replies. The
  tip is written to `data/generation-tip.dat` when taken, verified again at start, and dropped with
  its certificate (a higher one, a replacement at its generation, or one no longer signed); the
  block that commits the generation keeps it, as the generation in force's. A client checking tips
  hands it to its trail beside the certificate (`AuthorityTrail::acceptGenerationTip`, after
  `acceptOutOfBand`); it keeps both and hands them to every trail it builds.
- **The generation tip a node serves** (`STATUS.generationTip`): the lowest tip it has verified of
  the highest generation it knows: the one held out of band, else the one in force. The beacon's is
  the one it signed on the block that committed its certificate (a beacon running since genesis
  serves its first); relays and miners keep the lowest they verify, and relays serve it. A node of an
  older build serves none, and one a reader cannot read counts as none.

- **Behind the cutover** (bp2): once the old generation is refused past the cutover, no tip vouches
  for the blocks up to it until the new beacon signs the next one. A node behind it syncs first to
  the block its held certificate vouches for — (`cutoverHeight`, `cutoverHash`) — checking the hash
  chain up to it with no signed tip (`BlockSync`, `Chain::vouchedCutover`).
- **A node with no blocks** cannot check a certificate against a chain yet: it reads the
  upstream's `STATUS` certificate, checks it against the authority it builds from its first block
  (`AuthorityTrail::acceptOutOfBand`) before the range commits, and is bounded by it like a held
  one; when the certificate is of a later generation than the tip (or there is no tip), the range
  ends at its cutover block.

A tip of the new generation still verifies only along blocks that commit its certificate: the
certificate bounds the old generation, it does not let a node follow the new one before the chain
does (the new beacon commits it right after the cutover, [§ Taking over](#taking-over)).

**Open: a reader that never meets the certificate.** These rules bound only a node that holds a
certificate. A node with no blocks, or a client holding only block 0's hash, is bounded by the
certificates its upstreams show it. Not decided: a floor the network card would carry (the latest
certificate, or a minimum generation and height;
[B038](../../projects/beacon-authority/DECISIONS.md#b038--a-held-rotation-certificate-is-bounded-by-the-lowest-tip-of-its-generation),
alternatives). Meanwhile the operators destroy a retired key and publish each certificate file
(`.ppcert`) beside the card; an operator hands it to a node with `pp-client submit-tx`.

## Upstreams

Relays and miners find the beacon through their upstreams (`UpstreamSet`, beacon-authority bp2b).
Upstreams are opaque: a relay or the beacon, the same RPC either way.

- **Candidates.** The configured ones (relay `beacon` / `beacons`, miner `beacons`), then the
  `dialHints` of the certificate held out of band and of the one in force — gateways in front of a
  new beacon — once the node has loaded its chain. A hint is added once, only if it is a valid ADP
  multiaddr and not the node itself; at most 32 candidates. Hints are only addresses: what a
  candidate serves is checked like any upstream's.
- **Ranking.** `STATUS` from every candidate in parallel; the certificates and equivocation
  evidence they carry are offered first, then two candidates serving tips of one generation and
  height for different blocks are offered as evidence (ba6). A candidate whose `STATUS` is for
  another network is disregarded, as is one whose tip this node could not verify
  (`Chain::mayFollowTip`): an older generation than the one in force; a generation no certificate
  here names (anyone can claim one); past a held certificate's cutover; above held equivocation
  evidence. Among the rest: the highest tip generation, then the highest `nextBlockId` — the one
  followed stays while of that generation and at most 2 blocks behind. None qualifying, the node
  keeps its upstream.
- **When.** At start (the node waits for it), every 60 s with more than one candidate, on a new
  certificate, when a sync fails — the failed upstream is avoided for 60 s and the next one tried at
  once — and when the upstream followed refuses a block (a miner's block no upstream took, a relay's
  forwarded `BLOCK_ADD`), unless a round ran within 5 s. A relay behind a beacon that stood down syncs without failing (it serves tips up to
  the cutover), so ranking, not failure, moves it to the new beacon's gateways.
- **Certificates go up.** A node keeping a new certificate, from any channel, sends it (`TX_ADD`) to
  every candidate, not only the one followed, so the old beacon's side learns it from below.
  Equivocation evidence a node finds goes to every candidate too.
- **Which is "upstream".** Only the candidate followed now is the node's upstream for
  [request direction](../architecture/LEDGER_TOPOLOGY.md#request-direction); every candidate passes
  `allowedPeers`.

## Taking over

Case 2 (beacon-authority bp3): the beacon key is stolen. The admins certify generation N+1 for a key
held on one of the maintainer's relays — with a cutover *C* and, as `dialHints`, gateways in front of
it — and hand the certificate to their relays. Every node rewinds to *C* ([§ Rewind](#rewind)); the old
beacon stands down.

- **Promotion.** `pp-beacon --promote -d <relay dir>` turns a relay's work directory into the beacon:
  same ledger, identity and port. Before it writes anything it requires no `data/signed-tip.dat` (the
  directory was never a beacon's), a certificate held with a cutover naming a key in
  `keys/beacon-signing.{key,pub}` (the certified key, put there by the maintainer) while the one in
  force names none of its keys, and block *C* held with `cutoverHash`. It then checks the host's
  clock (below), keeps the relay's `config.json` as `config.relay.json` and writes the beacon's
  (`port` and `allowedPeers` kept). Refused, nothing changes; later starts run the beacon plainly.
- **Taking over** (`Beacon::takingOver`): a beacon holding a certificate out of band that names its
  key, above one in force that does not, does not stand down. It serves reads and `STATUS` (the
  certificate, no signed tip), takes registrations and transactions, commits nothing above the
  cutover but a block that commits a certificate, and signs from there — as generation N+1 once it is
  in force.
- **Block *C*+1** carries the certificate: its slot leader, holding the certificate with its chain
  ending at *C* (`Chain::certificateDueAt`), adds it itself after its renewals. The block charges no
  skipped slots for miner liveness — the gap is the outage
  ([WIRE_SCHEMA.md § Miner registration and liveness](WIRE_SCHEMA.md#miner-registration-and-liveness)).
- **Reaching it.** Its gateways are upstream candidates of every node holding the certificate
  ([§ Upstreams](#upstreams)): a miner's block reaches the new beacon through them, and relays and
  miners follow generation N+1 there once it signs.
- **Clocks.** A beacon's clock is its host's. Promotion asks the relay's configured upstreams and the
  certificate's gateways for `CALIBRATION` and refuses when their median is further from this host
  than the delivery window (`min(slot / 3, 2 s)`); with no answer it warns and goes on. Relays and
  miners calibrate at start through the upstream they follow, again when the generation in force
  rises and every minute (`clock_calibration::ClockFollower`), in milliseconds, and take the correction
  within 15 s only ([LEDGER_TOPOLOGY.md § Time and slots](../architecture/LEDGER_TOPOLOGY.md#time-and-slots)).
- **Pool and registry** start empty: miners re-register within a minute; clients resubmit what the
  dropped blocks held.

## Rewind

A certificate's cutover below a node's committed tip is an order to rewind: the blocks above the
cutover were signed by the superseded generation past it, so they are invalid by the certificate's
own terms. Every node acts on it alone, with no operator and no service supervisor; only an
admin-signed certificate of a higher generation, kept as above, can order it
([projects/beacon-authority B022, B023, B025](../../projects/beacon-authority/DECISIONS.md)).

- **Order** (`Chain::rewindOrder`): the node holds a certificate out of band and blocks above its
  cutover. It checks for one once it has loaded (a certificate kept before it went down), whenever
  a sync finishes — startup syncs too: a node back online with blocks past the cutover cannot sync,
  and a requested restart ends its startup sync instead of failing it — and in its run loop.
- **Same block, or nothing** (bp2): a node holding another block at the cutover height than the one
  `cutoverHash` names does not rewind — its history forked at or below it, or the certificate names
  the wrong block — not even when approved: it refuses the old tips past the cutover, alerts once,
  and waits for an operator.
- **Above finality** (`rewind::schedule`, [projects/finality](../../projects/finality/DESIGN.md)
  FN003): a node rewinds on its own only when **no block it would drop is final** — the cutover is
  at or above its finalized height ([WIRE_SCHEMA.md § Config updates](WIRE_SCHEMA.md#config-updates):
  the blocks' `finalAt`, from `finalitySeconds`, a day by default). Deeper, or when that cannot be read, it does nothing more
  than before: it refuses the old generation's tips past the cutover, so it stops at its own tip, and
  logs one error-level alert per certificate. Undoing final blocks is the **emergency**: its operator
  checks the certificate and restarts the node with `--approve-rewind <generation>`; the order is
  then written `crossedFinality`. A mistaken certificate thus cannot cut final history unattended,
  and services that treat final blocks as settled learn when it was.
- **Order written.** Within reach (or approved), it writes the order (`RewindReport`: the cutover as
  `keptUpTo`, its last block as `droppedUpTo`, the generation) to `data/rewind.dat`, logs an
  error-level alert, keeps serving for 2 s (a forward in flight — the certificate itself —
  finishes), and restarts.
- **Restart.** A fresh server runs on the same work directory (`RoleRunner`, which `pp-beacon`,
  `pp-relay`, `pp-miner` and a host embedding a role use); every object is rebuilt from disk, as at
  a cold start. A stop (a signal, the host) ends the loop.
- **Apply**, at start, before the ledger mounts: the ledger keeps the blocks up to `keptUpTo`
  (`Ledger::rewindTo`); when that lies below the ledger's first block (a miner started at a later
  checkpoint) the ledger is removed and the node joins fresh. A beacon also drops a stored signed tip
  above `keptUpTo`. The order is then kept as `data/rewound.dat` and removed; each step may be
  repeated after a crash. An order that cannot be applied stops the start with an error.
- **Afterwards** the node holds the certificate as before (it refuses the old generation above the
  cutover) and syncs what is valid. Its blocks no longer pass the cutover, so the order is not
  issued again. A miner starts even when its registration is refused (a beacon that stood down
  refuses them) and registers again every minute.
- **Reported:** the beacon's and relays' `STATUS` carries `rewound` (the last `RewindReport`, with
  `crossedFinality`; absent if none), `finalizedHeight` (absent while no block is final) and
  `finalitySeconds`; `pp-client -b status` prints them. Clients that read blocks above the cutover
  see history change; transactions from them must be resubmitted (idempotency keys make that safe;
  re-signed if their validity window passed).

A cutover at or above the tip orders nothing: honest rotations (no cutover, or one not reached)
never rewind.

## Equivocation halt

Two signed tips of one network, generation and height that name **different blocks** prove the
generation's key signed twice — it is stolen, or two hosts run it. An honest beacon cannot produce
them (it never signs a second block at or below its stored height). Signatures alone may differ
for one block (ML-DSA signs with fresh randomness): only the block hash counts.

- **Evidence** (`Client::Equivocation`, version `1`): the two tips, ordered by block hash. It
  verifies when both tips are of one network, generation and height with different hashes, and
  both signatures check with that generation's key — the one in force, or the certificate held out
  of band. Evidence for an older generation is moot (superseded); for a generation no
  certificate here names, it is refused until the certificate arrives.
- **Halt:** a node holding evidence for generation G at height H verifies no tip of G above H
  (`AuthorityTrail`), so it commits nothing past H by any path (sync, own block, relay). Miners
  produce nothing above H (choosing an upstream at start, they skip one serving such tips); relays stop serving a held tip
  above H; the beacon commits no block above H and refuses `BLOCK_ADD`, `TX_PULL`, `REGISTER` and
  `TX_ADD` — except a beacon certificate, the way out (and it still takes `EQUIVOCATION_ADD`). Every node keeps serving reads, logs an
  error-level alert, and keeps the evidence in `data/equivocation.dat` (written before the offer
  returns; offered again at start). A node holds at most one piece: other evidence is ignored
  while it does. A node with no blocks keeps stored evidence until its first block and refuses
  offers until then, so its first sync is not halted by it.
- **Resume:** a certificate of a later generation — seen out of band or committed — supersedes G;
  the evidence is dropped and its file removed.
- **Where it travels:** down on `STATUS` (`equivocation`, the packed versioned evidence; absent if
  none), offered after `certificate` and before the tip; up by `EQUIVOCATION_ADD` (request 1005,
  payload the packed evidence, reply a short text; downstream to upstream only): relays keep it
  and forward it, kept or not; miners keep it and forward it to their active upstream; the beacon
  keeps it. A relay whose upstream sends a second verified tip for another block at one height
  builds the evidence and pushes it up; so does a miner whose upstreams serve such tips when it
  compares them (choosing its upstream at start), to every upstream — each side of a split runs
  its own beacon host. `pp-client add-equivocation <file>` submits evidence to any role;
  `pp-client mk-equivocation` signs drill evidence with a beacon key.

Only the latest tip is kept, so evidence is found when two tips of one height meet at a node; a
conflicting tip below a node's latest goes unnoticed.

## State export

The first step of a re-genesis (case 1, beacon-authority B030–B033; the import: [§ Importing
genesis](#importing-genesis)): the account state of a network at a height *H*, checkable against block *H*.

- `pp-client export-state -d <full node's directory> --height H -o state.snap` works on a copy of
  the node's ledger (a relay's: it starts from genesis; a ledger starting at a checkpoint is
  refused), in a scratch directory that must not exist (`--scratch`, default `<out>.scratch`;
  removed after). It cuts the copy after *H*, replays it from genesis in Full mode, and writes every
  account with the fields its state-root leaf hashes and its attachment in full. The node's own
  directory is left as it is; export from a stopped node (only committed blocks are copied).
- Before writing, it checks the accounts' root — `StateSnapshot::accountsRoot()`, account leaf v2 —
  against block *H*'s `stateRoot`, and each attachment against the hash its account holds. The file
  is never overwritten.
- What it vouches for is block *H* itself: anyone holding the old chain compares the snapshot's
  `predecessor` (network id, *H*, block hash) with their own block *H*; the accounts then follow
  from the root.

## Importing genesis

The new network of a re-genesis (case 1, B030, B032; runbook [RE_GENESIS.md](../ops/RE_GENESIS.md)): its
genesis imports a `StateSnapshot`. Anyone holding the old chain checks it by hand with
`pp-client --host <node> check-predecessor -d <old work dir>` (the check below).

- **`pp-beacon -d <dir> --init --import-state state.snap`** with an `init-config.json` naming a new
  `networkId` (it must differ from the snapshot's), the new genesis (admin), system and recovery
  keys, and no `genesisMiners` (miners come with the import). The config is the snapshot's — the
  old network's — but for the fields `init-config.json` sets. The snapshot's accounts must hash to
  the state root it names before anything is written.
- **Block 0** holds `T_GENESIS` only. Its meta's `import` (`GenesisImport`) names the predecessor,
  the number of accounts to import, and the keys reserve, registrar, fee and recycle take; the
  genesis account takes the meta's `genesis` keys, with no balances yet. The admin keys that sign
  it vouch for all of it.
- **The root is bound to the block** (B037): the predecessor carries block *H*'s header, which must
  be block *H*, hash to `blockHash` and hold `stateRoot`. Whoever checks the block hash against the
  old chain has checked the root the accounts are checked against.
- **Blocks 1 … *k*** (the import span) hold `T_IMPORT` records only, unsigned, fee 0, by strictly
  ascending account id, at slot 0, stamped at genesis time, each within `maxBlockBytes`. Every node
  folds each account's leaf **as the old chain hashed it** into a tree; the block that imports the
  last account must make it hash to the predecessor's `stateRoot`, or it is refused — so the import
  is exactly the old state at *H*. The span ends there; block *k* + 1 is produced as usual.
- **Applied:** each account enters at its import block (its `blockId`; renewals are due from
  there) with its balances, keys, threshold, profile (stored in full in its `T_IMPORT`) and miner
  registration; its `lastProducedSlot`, `missedDue` and `autoDeregisteredEpoch` are reset (they
  counted the old network's slots). A **pending account recovery** restarts its delay from the new
  network's start: `applyEpoch` = `recoveryApplyEpoch(config, 0, delaySeconds)`, `announcedAt` = its
  import block — never sooner than the owner was promised, at most one delay later. System accounts take the genesis's keys; the genesis account
  takes only the imported balances (its keys, profile and block 0 stay the genesis record's). Epoch
  0's committee is the registered miners after the import. The issuance baseline starts at the
  first produced block.
- **The tip.** `--init` signs block *k* with the generation-1 key (the ledger is past genesis, so a
  beacon starting without it would refuse, B029).
- Relays and miners join fresh, pinning the new genesis (`networkAnchor.genesisHash`); syncing the
  span checks it as above. Miners keep their keys and account ids. A signature for the old network
  is no good on the new one (every signature binds the network id).
- **Nodes that ran the old network check the predecessor themselves** (B037): with
  `networkAnchor.predecessorDir` — their old work directory (stopped) — a relay or miner requires
  the new genesis to name block *H* of that ledger: the same network id, block hash and state root.
  Otherwise it refuses to follow the new network, as it does when that ledger does not hold *H* (it
  cannot vouch for it). Checked when syncing block 0, at every relay start, and by a miner fetching
  block 0 (also when it starts at a checkpoint). Every operator of the old network is then an
  auditor: a re-genesis whose operator made up a state is refused by every node that held the real
  block *H*. A node with no old ledger relies on the announcement (and on those that check).

## Authority proof

`AUTHORITY_PROOF` (request 1004, payload `uint64 upToBlockId`, reply the packed `AuthorityProof`;
low-priority lane). The records that changed the authority (`T_CONFIG`, `T_BEACON_CERT`,
`T_RECOVERY`) from genesis up to that block, each with its block id and epoch, in chain order
(`Client::AuthorityProof`). Served by nodes holding the chain from genesis (beacon, relays); refused
by a node that started at a checkpoint, and for a block at or beyond the node's tip. Miners do not
serve it. A node replays it from a genesis block it trusts (`AuthorityTrail::replayProof`), taking
each step only if the admin set in force there signed it: an upstream can withhold or reorder steps
(the replay then misses the starting block's authority or fails), not forge them. Its `T_CONFIG` steps
also give the config in force at the block's epoch and any update pending (`AuthorityTrail::config`,
`AuthorityTrail::pending`); a genesis renewal followed must carry that same config state.

## RPC

What the beacon authority adds to the ledger RPC ([LEDGER_TOPOLOGY.md § Realization contract](../architecture/LEDGER_TOPOLOGY.md#realization-contract)):

| Request (id) | Change |
|--------------|--------|
| `STATUS` (1), beacon and relays | Meta keys, each absent when there is none: `signedTip` (`SignedTip`, versioned bytes), `certificate` (packed `T_BEACON_CERT` record), `equivocation` (`Equivocation`, versioned bytes), `recovery` (packed `RecoveryStatus`), `rewound` (`RewindReport`, versioned bytes), `finalizedHeight` and `finalitySeconds` (numbers; projects/finality), `signedFinal` (`SignedFinal`, versioned bytes, only beside the `signedTip` it names), `finalFault` (a number; [Signed final block](#signed-final-block)) and `generationTip` (`SignedTip`, versioned bytes; [Certificates out of band](#certificates-out-of-band), B038). A syncing node offers `certificate`, then `generationTip` and `signedTip` for its generation tip, then `equivocation`, then checks `signedTip` |
| `BLOCK_ADD` (1002), `BLOCK_WAIT` (1003) | Reply payload is a packed `TipReply` |
| `AUTHORITY_PROOF` (1004) | New: [Authority proof](#authority-proof). Answered by nodes holding the chain from genesis |
| `EQUIVOCATION_ADD` (1005) | New: payload `Equivocation` (versioned bytes), reply a short text; downstream to upstream only ([Equivocation halt](#equivocation-halt)) |
| `TX_ADD` (3002) | A `T_BEACON_CERT` is also kept by every node it passes ([Certificates out of band](#certificates-out-of-band)) |

A beacon that stood down, or holds equivocation evidence, refuses `BLOCK_ADD`, `TX_PULL`,
`REGISTER` and every `TX_ADD` but a beacon certificate; it serves every read and takes
`EQUIVOCATION_ADD`.
