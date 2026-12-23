# Beacon authority — decisions

Rationale for [DESIGN.md](DESIGN.md). Outcomes move to `docs/contracts/` when they ship; mark the
entry **superseded by** that doc then. Part 1 shipped (ba8): every entry names the doc that is now
normative (B003, moving the server, since its runbook shipped in bp4); read it there, read the why
here.

## B001 — Authenticate the beacon end to end, anchored in genesis

**Date:** 2026-10-15
**Superseded by:** [BEACON_AUTHORITY.md § Trust chain](../../docs/contracts/BEACON_AUTHORITY.md#trust-chain) (normative; this entry keeps the why).
**Decision:** The admin set signs a beacon certificate (generation + beacon public key); the beacon
signs every tip it commits; nodes adopt blocks only up to a signed tip they can verify back to
genesis. Pinned Amp peer ids remain, but only as a convenience.
**Rationale:** Peer-id pinning authenticates one hop, and miners usually dial relays. Blocks carry
no signature, so a fake upstream can serve a valid-looking chain. A signed tip authenticates every
block below it through the hash chain, without changing the block format.
**Alternatives:** Pinned peer ids only (one hop; does not survive promotion). A beacon signature
stored with every block (offline auditability, but a block-format change and ~3.3 KB per block).

## B002 — Only the admin set raises the generation

**Date:** 2026-10-15
**Superseded by:** [BEACON_AUTHORITY.md § Later generations](../../docs/contracts/BEACON_AUTHORITY.md#later-generations--t_beacon_cert-record-18) (normative; this entry keeps the why).
**Decision:** A new generation needs a certificate signed by the admin set. A beacon cannot sign
a handover to a successor.
**Rationale:** A thief holding the beacon key could otherwise hand itself a higher generation and
fence out the real network.
**Alternatives:** Beacon-signed handover for planned moves (convenient, but breaks case 2).

## B003 — Moving the server is plain operations

**Date:** 2026-10-15
**Superseded by:** [MOVING_THE_BEACON.md](../../docs/ops/MOVING_THE_BEACON.md) (the runbook, bp4; this entry keeps the why).
**Decision:** With all keys safe, moving the beacon to a new host keeps its key and generation:
stop writes, copy data and key, start the new host, retire the old. Rotating to a new key is
optional, at the operator's choice.
**Rationale:** Nothing in the protocol changes, so nothing in the protocol is needed. Running both
hosts at once is an operator error the equivocation halt (B005) catches.
**Alternatives:** Always rotate (an admin-key session for every routine move).

## B004 — Recovery set: narrow, slow, visible

**Date:** 2026-10-15
**Superseded by:** [BEACON_AUTHORITY.md § Recovery](../../docs/contracts/BEACON_AUTHORITY.md#recovery--t_recovery-record-19) (normative; this entry keeps the why).
**Updated:** 2026-10-15 — delay and admin freeze in B007.
**Decision:** Genesis carries a recovery key set with its own threshold. Its **only** power is to
replace the admin set. A recovery action is announced on chain and takes effect only after a
delay; the admin set cannot block it. The recovery set changes only with its own signatures and
cannot be changed by `T_CONFIG`.
**Rationale:** Some key set has to be on top; the safest one is the set used least. The delay and
the announcement give people time to notice and step in (out of band) before a recovery takes
effect. Letting the admin set veto would let stolen admin keys defeat the recovery.
**Alternatives:** A stronger admin threshold only (e.g. 3 of 5 held apart) — simpler and no format
change, but losing a majority of admin keys at once means re-genesis. Admin-set veto (rejected:
defeats recovery from admin theft).

## B005 — Equivocation halts nodes

**Date:** 2026-10-15
**Superseded by:** [BEACON_AUTHORITY.md § Equivocation halt](../../docs/contracts/BEACON_AUTHORITY.md#equivocation-halt) (normative; this entry keeps the why).
**Decision:** Two different signed tips at the same generation and height halt block commits and
production above that height on any node that sees them; nodes keep serving reads, alert, pass the
evidence on, and resume on a valid higher-generation certificate. The beacon signs only after a
durable commit and persists its last signed height, so an honest beacon cannot equivocate.
**Rationale:** Equivocation means a stolen beacon key or two hosts running it; either way following
it splits the network for good (there is no fork choice). Producing the evidence takes the beacon
key, so halting adds no new denial of service.
**Alternatives:** Alert only (nodes keep following a possibly stolen beacon).

## B006 — A separate beacon signing key

**Date:** 2026-10-15
**Superseded by:** [BEACON_AUTHORITY.md § Genesis authority](../../docs/contracts/BEACON_AUTHORITY.md#genesis-authority), [LEDGER_STORAGE.md § Node state files](../../docs/contracts/LEDGER_STORAGE.md#node-state-files) (normative; this entry keeps the why).
**Decision:** The beacon signs tips with its own ML-DSA key, `keys/beacon-signing.key`, generated at
`pp-beacon --init`; the generation-1 certificate is signed there by the genesis keys. The Amp
identity key stays transport-only. The certificate binds the signing key; it may carry the current
Amp peer id as an unsigned dial hint.
**Rationale:** Each key rotates alone: a new Amp identity is an operations change, a new signing key
is a new generation. Chain authority does not depend on transport details.
**Cons:** Two keys to protect and back up. No help against theft — both live on the beacon host.
**Alternatives:** Reuse the Amp identity key (one key, but rotating transport would need an admin
session).

## B007 — Recovery delay about a month; admin set frozen meanwhile

**Date:** 2026-10-15
**Superseded by:** [BEACON_AUTHORITY.md § Recovery](../../docs/contracts/BEACON_AUTHORITY.md#recovery--t_recovery-record-19) (normative; this entry keeps the why).
**Decision:** A recovery action applies a fixed number of epochs after it is announced (~30 days of
slots; set in genesis). While it is pending, the admin set can issue no beacon generation and no
`T_CONFIG`. The pending recovery is shown on `STATUS`, in logs and as an operator alert.
**Rationale:** A month gives people time to notice and act. Freezing the admin set stops stolen
admin keys from using that month; counting in epochs makes every node apply it at the same block.
**Cons:** Lost admin keys plus a lost beacon can stall the chain for up to the delay (no new
generation until the recovery applies). If the recovery set is the stolen one, honest admins are
frozen for the month too (they could not block it anyway).
**Alternatives:** Shorter delay (less time to react); no freeze (stolen admin keys keep full power
for the month).

## B008 — Breaking genesis change, no migration

**Date:** 2026-10-15
**Superseded by:** [BEACON_AUTHORITY.md § Formats](../../docs/contracts/BEACON_AUTHORITY.md#formats) (normative; this entry keeps the why).
**Decision:** The recovery set and generation-1 certificate go into genesis as a breaking change.
Existing (test) networks start from a new genesis; no bootstrap path.
**Rationale:** Nothing is released, so no chain needs to survive. A bootstrap path would leave the
admin set on top until it ran.
**Cons:** Every test network and fixture re-genesises; consumers reading genesis or `STATUS`
(apps, hosts) update in the same release window.

## B009 — Sign every block; keep only the latest signed tip

**Date:** 2026-10-15
**Superseded by:** [BEACON_AUTHORITY.md § Signed tip](../../docs/contracts/BEACON_AUTHORITY.md#signed-tip) (normative; this entry keeps the why).
**Decision:** The beacon signs every block it commits. The beacon and every node keep only the
latest signed tip (and any equivocation evidence), not a signature per block.
**Rationale:** Signing and verifying ML-DSA cost well under a millisecond — negligible per slot.
Keeping every signature would cost ~3.3 KB per block (~140 MB a day at 2 s slots) for little gain:
the hash chain already ties all history to the latest tip.
**Cons:** No proof later that the beacon signed a specific old block, only that it vouched for a
tip that includes it.
**Alternatives:** Sign every N blocks (fewer signatures, longer unauthenticated window); keep every
signature (offline per-block audit at the storage cost above).

## B010 — The authority rides the genesis account meta

**Date:** 2026-10-15
**Superseded by:** [WIRE_SCHEMA.md § Config updates](../../docs/contracts/WIRE_SCHEMA.md#config-updates), [BEACON_AUTHORITY.md § Formats](../../docs/contracts/BEACON_AUTHORITY.md#formats) (normative; this entry keeps the why).
**Decision:** The recovery set and the current beacon certificate (`ChainAuthority`) live in
`GenesisAccountMeta` (version 8) beside the config. `T_GENESIS` sets them — so the admin keys that
sign genesis sign the generation-1 certificate; `T_CONFIG` and genesis renewals must carry them
unchanged. The certificate has no `issuedAt` (the committing block dates it). The beacon signing key
is a file pair, `keys/beacon-signing.key` / `.pub` (the format `pp-client keygen -o` writes):
`--init` creates it when absent, reuses it when both exist and match. `recovery.delayEpochs`
defaults to ~30 days of epochs.
**Rationale:** Genesis renewals are what a node joining from a checkpoint reads, so the authority
reaches it the same way the config does, with no new record or sync path. A file pair lets an
operator generate the key off the beacon first; ML-DSA private keys here cannot yield their public
key.
**Alternatives:** Fields in `BlockChainConfig` (would make the authority look like config that
`T_CONFIG` may change); a separate genesis record for the certificate (deferred to ba2's
`T_BEACON_CERT` for later generations).

## B011 — `T_BEACON_CERT`: a record of its own, one per block, in force at once

**Date:** 2026-10-15
**Superseded by:** [BEACON_AUTHORITY.md § Later generations](../../docs/contracts/BEACON_AUTHORITY.md#later-generations--t_beacon_cert-record-18) (normative; this entry keeps the why).
**Decision:** Later generations ride a new record type, `T_BEACON_CERT` (18), signed by the admin
set (genesis account), fee `0`, whose `meta` is the `BeaconCertificate` (versioned). On chain it
must be exactly the next generation, with a fresh key (not the current beacon, admin or recovery
key) and a `cutoverHeight` that does not go back and lies below the committing block. It is in
force as soon as its block applies (not at an epoch boundary), and a block holds at most one: the
draft refuses a second (`AccountBuffer` draft tags), since drafts check against the committed
authority and two would both pass there yet seal a block the chain refuses. Out of band,
`Chain::verifyBeaconCertificateRecord` accepts any higher generation the admin set signed. The
tooling is the existing offline flow: `pp-client mk-beacon-cert` writes the unsigned record,
admins `sign-tx --network-id`, anyone `submit-tx`.
**Rationale:** A takeover (case 2) wants the new beacon recognised in the next block, not an epoch
later; the cutover height, not the record's block, bounds what the old generation may sign. A
dedicated record keeps the authority off the config path (`T_CONFIG` still cannot touch it, B010)
and gives the admin set a narrow, auditable action. Skipping generations out of band lets a node
that missed a block still follow the newest beacon (ba5); on chain, exact succession keeps the
history gap-free.
**Cons:** A leaked admin quorum can certify a beacon at once — the same trust as `T_CONFIG`
replacing the admin keys at once; the recovery set (ba7) is the remedy.
**Alternatives:** Carry the certificate in `T_CONFIG` (would apply at the epoch boundary and blur
config with authority); several certificates per block applied in order (needs per-draft authority
state for one rare record).

## B012 — Signed tip: one file, written before it is served; relays keep the newest

**Date:** 2026-10-15
**Superseded by:** [BEACON_AUTHORITY.md § Signed tip](../../docs/contracts/BEACON_AUTHORITY.md#signed-tip), [LEDGER_STORAGE.md § Node state files](../../docs/contracts/LEDGER_STORAGE.md#node-state-files) (normative; this entry keeps the why).
**Decision:** The beacon signs each block right after `Chain::addBlock` commits it, under the
certificate in force after that block, and writes the tip to `data/signed-tip.dat` (versioned;
write aside, then rename) before any reply can carry it. The file is the "last signed height":
signing a different block at or below it is refused, and at start a ledger that ends below it or
holds another block at its height is refused (restore the ledger). A start signs the committed tip
if it is unsigned, which covers genesis and a crash between commit and signing. A beacon whose key
the certificate in force does not name keeps running and signs nothing. The tip travels as a
packed field on `STATUS` and in a new `TipReply {nextBlockId, signedTip?}` that replaces the
`BLOCK_WAIT` and `BLOCK_ADD` reply payloads (breaking, B008). Relays hold the newest tip they hear
on any of `STATUS` / `BLOCK_WAIT` / `BLOCK_ADD` / `REGISTER` (higher height, or higher generation
at one height) and serve it unverified; a second tip for the same generation and height is
ignored with a warning. The current certificate on `STATUS` moves to ba5, which needs it.
**Rationale:** Writing before serving is what makes "never two tips at one height" survive a
crash: a signature that was never stored was never sent. Signing in the commit path, not on a
timer, gives every block its own tip with no extra state. A relay serving what it heard, unchecked,
keeps ba3 to transport; verification belongs with the adoption rule (ba4), where a node also has
to decide what to do with a bad tip.
**Cons:** A relay can serve a tip ahead of the blocks it holds (it heard the tip first); downstreams
sync to it. Until ba4 a relay passes on a forged tip as readily as a real one.
**Alternatives:** Persist only the height and re-sign on start (a restart would produce a second,
different signature for the same tip, which ba6 could mistake for equivocation unless signatures
are deterministic); verify at the relay now (needs the generation rules of ba5 to be complete).

## B013 — Adoption: authenticate the range, then apply; first block on trust

**Date:** 2026-10-15
**Superseded by:** [BEACON_AUTHORITY.md § Adoption rule](../../docs/contracts/BEACON_AUTHORITY.md#adoption-rule) (normative; this entry keeps the why).
**Decision:** `BlockSync` takes the upstream's signed tip from `STATUS` (replacing `CALIBRATION`),
verifies it against the generation in force locally, then works in two passes. *Authenticate:*
fetch the blocks from the local tip to the signed height and check that each one's computed hash
is the next link, ending at the signed hash; nothing is committed. *Apply:* commit them in order,
each matching its authenticated hash. Up to 1024 bodies are kept between the passes; beyond that
only hashes (32 bytes a block) and the bodies are fetched again. Blocks above the signed tip wait
for the next tip. A miner commits its own block only when a `BLOCK_ADD` reply carries a verified
tip for exactly that block; a relay stores a forwarded block under the same rule; relays keep only
tips that verify. A node with no blocks takes its first block (genesis, or a miner's checkpoint
renewal) on trust, because that block is where it learns the beacon's key.
**Rationale:** One signature authenticates a whole range only through the hash chain from its top,
so a range can be trusted only once its last block is seen; committing as blocks arrive would let a
fake upstream plant blocks below a tip it cannot forge. Two passes bound memory on a long
catch-up without a header-only RPC. Committing only on a covering tip closes the old gap where a
miner committed its block on any upstream success, even one that never reached the beacon.
**Cons:** Near the head, a block commits a little later (after the whole range arrives, not as each
does). A catch-up beyond 1024 blocks downloads most bodies twice. The first block is a trust root
taken from the upstream: a miner can pin genesis (`networkAnchor.genesisHash`), but nothing ties a
checkpoint start to it yet — to close with ba5, which already has to carry certificates forward
from genesis.
**Alternatives:** Apply as blocks arrive and roll back on a bad tip (needs rewind, part 2);
fetch backwards from the tip (same memory problem, more complex); verify a checkpoint start from
the pinned genesis now (needs the generation rules of ba5 when the key changed since genesis).

## B014 — Generations follow the admin-signed trail; rotation by a staged key

**Date:** 2026-10-15
**Superseded by:** [BEACON_AUTHORITY.md § Adoption rule](../../docs/contracts/BEACON_AUTHORITY.md#adoption-rule), [§ Signed tip](../../docs/contracts/BEACON_AUTHORITY.md#signed-tip) (normative; this entry keeps the why).
**Decision:** A node checks a signed tip against the generation in force *at the tip's height*,
found by following the blocks from its own state (`AuthorityTrail`): a `T_CONFIG` replaces the
admin set and a `T_BEACON_CERT` raises the generation, each only if the admin set in force there
signed it. `BlockSync` checks a tip of the current generation at once and one of a later
generation after following the range; a covering `BLOCK_ADD` tip at a relay is checked over the
block it covers (a miner already applied its sealed block). A tip of an older generation is
superseded. The beacon holds `keys/beacon-signing.key` and an optional staged
`keys/beacon-signing.next.key`, and signs with whichever the certificate in force names: that is
a same-server rotation. If it holds neither, it stands down: it refuses `BLOCK_ADD`, `TX_ADD`,
`TX_PULL` and `REGISTER` and serves reads. Miners choose the upstream with the highest tip
generation, then height. A miner that pins genesis also pins its first block: the checkpoint when
it carries the genesis authority, else genesis (and syncs from it). Certificates that are not on
chain yet (STATUS, any peer, a file; the highest seen persisted; `cutoverHeight` against them) are
split into ba5b.
**Rationale:** On chain, every certificate arrives inside the blocks being synced, so following
them needs no new wire field or stored state, and admin signatures root the trail in what the
node already trusts — an upstream cannot move it. Following `T_CONFIG` too keeps a node that slept
through an admin rotation able to verify a later certificate. A staged key gives a rotation with
no gap in signing and no restart at the switch, and makes generations testable end to end
(`--suite rotation`). "Runs as a relay" needs the new beacon's address, which is part 2
(candidate lists), so for now standing down means read-only. Out-of-band certificates matter only
when the old beacon will not commit the new one (stolen, case 2), which part 2 handles with
rewind; ba5b prepares the channel.
**Cons:** Until ba5b a stolen beacon key keeps signing for nodes the admins cannot reach on chain.
`cutoverHeight` is enforced only implicitly (generation N signs nothing at or above the block
that certifies N+1). (B017 makes it explicit: a certificate commits by the block after its cutover.) Relays and unanchored miners still take their first block on trust. A
certificate for a key no running beacon holds halts the chain until that beacon runs (part 2).
**Alternatives:** The current certificate on `STATUS`, checked against the node's admin set
(fails after an admin rotation the node has not applied; kept for ba5b's out-of-band channel);
rename the next key over the current one at the switch (file moves in the commit path; left to
the operator at a restart).

## B015 — A checkpoint is where a miner can start: an epoch start, self-describing

**Date:** 2026-10-15
**Superseded by:** [BLOCK_PIPELINE.md § Checkpoints and late join](../../docs/architecture/BLOCK_PIPELINE.md#checkpoints-and-late-join), [WIRE_SCHEMA.md § Account / ledger model](../../docs/contracts/WIRE_SCHEMA.md#account--ledger-model) (normative; this entry keeps the why).
**Decision:** A checkpoint is the first block of an epoch, at least `checkpoint.minBlocks` after the
current checkpoint, whose previous block's slot starts more than `checkpoint.minAgeSeconds` after
the current checkpoint's block (`chain_block::rotatesCheckpoint`). It opens with the genesis
renewal (due or not), carrying config, pending update, admin set and authority. Every epoch's first
block carries its committee, the preimage of `stakeSnapshotHash` (ba5b.3). A miner starts at the
upstream's previous checkpoint (`lastId`): it installs what the genesis renewal carries, replays
blindly while every account renews (all are due by the block before the current checkpoint), and
from the current checkpoint checks every block and may seal. Renewal due-sets and rotation read
the block's slot time and stored blocks, never a node's clock.
**Rationale:** A checkpoint is defined as the point a miner can join and start working, so the
checkpoint itself must hold what a joining node lacks: config and authority (the genesis renewal),
and the committee each epoch elects leaders from (liveness charges for skipped slots depend on it,
and a node that holds only some accounts cannot compute it). Patching joiners instead — warm-up
without config, recording liveness charges in every block — would fix symptoms of a checkpoint that
was not a starting point. The old rules also read the wall clock: with the 1-year default
`checkpointMinAgeSeconds`, nodes disagreed on due renewals and a replay could refuse history.
**Cons:** Breaking chain-format and rule changes (no release yet). Checkpoints rotate up to an epoch
later than before; the genesis account renews up to twice as often. Warm-up state is still taken on
trust (the beacon vouches through its signed tip), not re-validated.
**Alternatives:** Start from older checkpoints (does not converge: an inexact committee keeps
producing wrong charges); a self-checking Full gate on a matching `stateRoot` (may never come while
slots are skipped); liveness charges listed in each block (works, but fixes a symptom and costs
every block); the whole state in the checkpoint block (unbounded size).

## B016 — Warm-up is exact, or it stops

**Date:** 2026-10-15
**Superseded by:** [BLOCK_PIPELINE.md § Checkpoints and late join](../../docs/architecture/BLOCK_PIPELINE.md#checkpoints-and-late-join) (normative; this entry keeps the why).
**Decision:** A node warming up from a checkpoint (CheckpointReplay) applies every effect a record
has on the accounts it holds, whoever else the record touches: payer debit, payee credit and fee
credit each land if that account is held (`chain_tx::applyTransferToHeldAccounts`); a new
account is created whether or not its payer is held; a miner record's fee reaches a held fee
account; the checkpoint block's liveness charges start at its epoch's first slot. `T_END_USER`
carries the balances it writes off (Full checks them), so a node that does not hold the ended
account still credits the recycle account. Renewals of held accounts keep their balance and
miner-state checks while warming up, and the first Full block checks `stateRoot` and the stake
snapshot: a diverged warm-up stops the node with an error. A node started at a checkpoint seals
only once its blocks reach back over the transaction validity window (`Chain::sealReadiness`).
**Rationale:** The rotation smoke showed the old soft paths skipping effects (fees of transfers
between accounts not yet held never reached the held fee account); an audit of every handler found
the rest. Recording what a warming node cannot derive (the written-off balances, like the epoch
committee in B015) keeps the warm-up a pure replay of block data. Idempotency is checked against
held blocks, so sealing before the history covers the validity window could include a repeated
transaction — the smoke's freshly joined miner did, and every block it sealed was refused.
**Cons:** With a chain younger than the validity window (one day by default) a joined miner
validates but does not seal; with the defaults (checkpoints a year apart) it never waits.
**Alternatives:** Renewals overwrite a held account without checking (self-heals a divergence but
hides bugs); a rotation rule tied to the validity window (misses a later `T_CONFIG` raising it).
Also fixed here: a transfer to the payer itself minted its amount (`transferBalance` read both
balances before writing) — refused now.

## B017 — Certificates out of band bound the old generation; the cutover bounds the commit

**Date:** 2026-10-15
**Superseded by:** [BEACON_AUTHORITY.md § Certificates out of band](../../docs/contracts/BEACON_AUTHORITY.md#certificates-out-of-band), [§ Later generations](../../docs/contracts/BEACON_AUTHORITY.md#later-generations--t_beacon_cert-record-18) (normative; this entry keeps the why).
**Decision:** Every node keeps the highest admin-signed `T_BEACON_CERT` it sees outside the blocks
(`Chain::offerCertificate`, verified against its committed admin set and generation), from
`STATUS` (`certificate`: the one held, else the latest on chain), a `TX_ADD` passing through it
(relays and miners keep it and forward it; the beacon keeps it and pools it), or an operator's
`submit-tx` to the node; it is written to `data/beacon-cert.dat` before the offer returns and
offered again at start (a node with no block yet waits for its first). Until a block commits that
generation, a tip of an older generation above its cutover does not verify (`AuthorityTrail`);
`BlockSync` offers the upstream's certificate before checking its tip, a relay stops serving a
tip it rules out, a miner skips such an upstream. A beacon holding no key it names stands down; a
beacon holding it commits no block above the cutover that does not commit a certificate. It is
dropped once committed (or a later one is), or when an admin rotation leaves it unsigned. On chain
the cutover rule changes: a certificate commits **by the block after its cutover** (was: the
cutover below the commit block); the certificate in force carries the block before its commit as
its cutover; `2^64−1` (`mk-beacon-cert` without `--cutover`) means none. A tip of the new
generation still verifies only along blocks that commit it.
**Rationale:** Out of band is what a stolen key needs (case 2): its holder will never commit its
successor, so nodes must refuse its tips on the admins' word alone, and only a self-verifying
certificate carries that word. Checking it against the node's own admin set keeps an upstream from
planting one. The old on-chain rule allowed `cutover < commit block`, so the old generation could
sign blocks above its cutover that then stayed on chain: once nodes refuse those tips out of band,
an honest rotation with a cutover below its commit block deadlocks (nodes refuse the blocks the
certificate must be committed above). Bounding the commit by the cutover makes the two agree; the
in-force cutover keeps "cutover does not go back" meaningful after a generous one. An honest
rotation needs no bound at all, hence "none". Following the new generation before its certificate
is on chain would let a node accept blocks the new beacon has not yet committed; that, and
rewinding nodes past the cutover, is part 2.
**Cons:** Nodes holding blocks above a cutover stop following and need part 2's rewind. A cutover
the chain passes before the certificate commits makes it uncommittable (the staged beacon stops at
the cutover instead of passing it; a new certificate is needed). (B026 drops cutovers in the future: a cutover now names an existing block by its hash.) Another admin-signed certificate
for the generation held is refused (the first stays) — the admins issue a higher generation
instead. A node with no blocks syncs its first range under the authority of its first block only.
**Alternatives:** Keep `cutover < commit` and enforce cutovers only once on chain (no protection
before the commit: useless against a stolen key); accept the new generation's tips out of band
(lets a node follow a branch no block certifies); refuse certificates in `TX_ADD` and use only
`STATUS` and a file (a cut-off node's operator then needs a new tool; `submit-tx` to the node
already reaches every role).

## B018 — Equivocation: evidence by block hash, halt at the tip gate, resume on a later generation

**Date:** 2026-10-15
**Superseded by:** [BEACON_AUTHORITY.md § Equivocation halt](../../docs/contracts/BEACON_AUTHORITY.md#equivocation-halt) (normative; this entry keeps the why).
**Decision:** Evidence is two signed tips of one network, generation and height naming different
blocks (`Client::Equivocation`), checked against that generation's key — in force, or held out of
band. Equal block hashes with different signatures are no evidence. A node keeps one piece per
generation (`Chain::offerEquivocation`, persisted in `data/equivocation.dat`) and halts by refusing
that generation's tips above the height in `AuthorityTrail::verifyTip`; the beacon refuses commits
above it and producer writes, taking only a beacon certificate. Any later certificate, out of band
or on chain, supersedes the generation and resumes. Evidence travels down on `STATUS`
(`equivocation`) and up by `EQUIVOCATION_ADD`; relays build it from two upstream tips at one height,
miners from tips of different upstreams, and push it up (miners to every upstream).
`pp-client mk-equivocation` makes drill evidence from a beacon key.
**Rationale:** ML-DSA signatures are randomized, so a re-signed block would look like equivocation
by signature. Every adoption path already ends in `verifyTip`, so one gate halts sync, own-block
commits and relays alike. A certificate is the only resume B005 allows; any later generation means
the admins acted. Pushing up reaches the beacon (it must halt too); each side of a two-host split
learns through the miners that see both.
**Cons:** Only the latest tip is kept (B009), so a conflicting tip below a node's latest goes
unnoticed; evidence for a generation the node cannot check yet is refused until its certificate
arrives. The beacon accepts evidence against its own key from any downstream — producing it takes
that key, so this adds no denial of service.
**Alternatives:** Compare signatures (false positives from randomized signing); halt every write
including certificates (no way out without an operator); keep every tip seen for detection
(storage B009 avoided).

## B019 — Recovery: a record of its own, pending in the authority, applied in place at its epoch

**Date:** 2026-10-16
**Superseded by:** [BEACON_AUTHORITY.md § Recovery](../../docs/contracts/BEACON_AUTHORITY.md#recovery--t_recovery-record-19) (normative; this entry keeps the why).
**Decision:** The recovery set announces a new admin set with `T_RECOVERY` (record 19), signed by
the recovery set in the chain authority rather than by an account. Committed, it sits in
`ChainAuthority` as pending (`GenesisAccountMeta` v9), so genesis renewals and checkpoints carry it.
`applyEpoch` is the announcing block's epoch plus `delayEpochs`. The first block at or after that
epoch replaces the genesis account's keys and threshold in place, before its records. One recovery
is pending at a time; the admin set cannot cancel it. While it is pending, `T_CONFIG` and
`T_BEACON_CERT` are refused, in blocks of earlier epochs and out of band. A certificate held out of
band is checked again when the announcement commits and when it applies. `AuthorityTrail` follows
the same rules, and each `AuthorityStep` carries its block's epoch so proof replays apply the
recovery where the chain did. Visibility: `STATUS.recovery`, `pp-client status`, and error-level
alerts at the announcement, each epoch while pending, and the apply.
On the way, two fixes:
- A genesis renewal must carry the admin set in force. The slot leader signs renewals and could
  otherwise slip its own keys in as the admin set.
- Renewals are built and checked as the block's epoch holds the authority, so the apply epoch's
  renewal carries the new set.
**Rationale:** The recovery set is no account, so its signature check is the authority's own. In
the authority, the pending recovery reaches checkpoint starters with no new sync path (B010).
Applying at an epoch's first block makes every node apply it at the same block; in place keeps
renewal's meta lookup where it was. The freeze is B007's: generations and config.
**Cons:** Issuance by the admin set is not frozen (B007 names generations and config only), so
stolen admin keys can still mint up to `maxIssuancePerEpoch` per epoch while a recovery waits. A
lost beacon plus lost admin keys stalls the chain until the recovery applies. The recovery set
cannot change itself yet. One recovery at a time: a mistaken announcement waits out its delay.
**Alternatives:** An explicit "effect" record at the apply epoch (an extra record nobody needs to
sign); keep the pending recovery outside the authority (checkpoint starters would miss it);
replace the genesis account through `replaceGenesisAccount` (moves its blockId, breaking renewal
when the apply block holds no genesis meta).

## B020 — The authority is a contract of its own; one certificate per block is a block rule

**Date:** 2026-10-16
**Superseded by:** [BEACON_AUTHORITY.md](../../docs/contracts/BEACON_AUTHORITY.md), [LEDGER_STORAGE.md § Node state files](../../docs/contracts/LEDGER_STORAGE.md#node-state-files) (normative; this entry keeps the why).
**Decision:** The beacon authority's normative text — formats and versions, records 18 / 19, signed
tip, adoption rule, certificates out of band, equivocation halt, authority proof, RPC fields — is
one contract, `docs/contracts/BEACON_AUTHORITY.md`; WIRE_SCHEMA keeps record ids and the genesis
meta and points there. Node state files are part of the disk contract (`LEDGER_STORAGE.md`). "At
most one `T_BEACON_CERT` (and one `T_RECOVERY`) per block" becomes a structural block rule checked
in every admission mode (`chain_block::validateAuthorityRecordCount`) and by `AuthorityTrail`, not
only a producer's draft check; a node's certificate file is removed as soon as the chain drops the
certificate.
**Rationale:** The authority grew phase by phase inside a document about block layouts; protocol
behaviour (who refuses what, when) does not belong there, and one file per concern is easier to keep
true. Checking every claim against the code found the draft-only rule: a block certifying N+1 and
N+2 passed each certificate's own checks in turn, so validators accepted a generation jump the
contract forbids.
**Cons:** A block holding two certificates was valid before and is not now (breaking; nothing is
released, B008). The state files are not synced to the device: a power loss can tear one (the node
then refuses to start) — durability is left open (closed by B021).
**Alternatives:** Keep the authority in WIRE_SCHEMA with sub-headings (one long file mixing layout
and protocol); fix the per-block rule by checking "exactly next generation" against the trail
(already true per record — the gap is two records in one block).

## B021 — Durable commits: the block-file header is the commit point; the beacon commits every block

**Date:** 2026-10-16
**Superseded by:** [LEDGER_STORAGE.md § Durability](../../docs/contracts/LEDGER_STORAGE.md#durability) (normative; this entry keeps the why).
**Decision:** Nothing was synced to the device: streams were flushed to the OS only. Now a block
file's header count is the commit point — appends write data; `FileStore::commit` syncs it, writes
the count, syncs again — and mount keeps the committed blocks and truncates the rest. The beacon
commits every block before it signs it (`Ledger::CommitPolicy::everyBlock`); relays and miners
commit every 1000 blocks or 5 s, and on shutdown. The three indexes are written only when the
structure they list changes, durably (aside, sync, rename, directory sync), each new block file or
volume synced before an index names it; an index naming a missing block file is refused. The node
state files are replaced the same way (`utl::replaceFile`).
**Rationale:** "Never two tips at one height" (B009, B012) assumes the signed block and the stored
tip survive whatever stops the beacon. After a power loss an unsynced tip file could come back
older than a tip already served, and an unsynced block could be gone while its tip was served —
the beacon would then sign a second block at a served height, which every node takes as
equivocation. Syncing the block before signing and the tip before serving closes that. Making the
header count the commit point gives mount a boundary to trust: before, the count was rewritten on
every append in the page cache, and the FileDirStore index was rewritten in place on every append —
a crash mid-write left an index that would not mount, and a block written without its count was
read back at the wrong id after the next append.
**Cons:** Each beacon block costs two data syncs plus the tip file's sync and rename (milliseconds on
an SSD, per block, not per transaction). A relay or miner crash loses its uncommitted tail (it syncs
it again). Two processes must not mount one ledger directory (a mount trims the other's tail).
**Alternatives:** Sync every block on every node (a relay's catch-up of a long chain would pay one
sync per block); checksums per block to find a torn tail (a format change, and the header count
already bounds what was committed); trust a scan of the file (zero-filled pages parse as empty
blocks).

## B022 — A rewind is a restart

**Date:** 2026-10-16
**Decision:** A node rewinds by restarting, never in place: it writes a durable marker
(`data/rewind.dat`: the target height and the certificate ordering it) and stops; the app's `main()`
builds a fresh role server on the same work directory, which applies the marker before anything
mounts the ledger — truncate to the cutover, or discard and join fresh when the cutover lies below
the node's starting checkpoint — and then starts as from cold. One rewind per certificate
generation; a marker that survives its restart stops the node with an error.
**Rationale:** Part 2's events are rare — perhaps once in a network's life — so maintainability
beats speed (the user's call: slow is fine, even a reboot). A restart rebuilds chain state,
committee, idempotency, pools, sync and network from the ledger through paths every node runs
daily; an in-place rewind needs undo for each of them, code that would run once a year and break
unnoticed. Applying the marker before mount means no live object holds a file and no in-memory
state is half-updated; the ledger's commit point (B021) makes each step safe to repeat after a
crash.
**Cons:** A rewind costs a full reload (the beacon and relays replay from genesis, as at every
start). The node is unavailable for the restart.
**Alternatives:** Undo records per block (fast, much new state); rewind in place and reload the chain
object only (other objects keep stale state); exit and rely on a supervisor (third-party nodes may
have none — B023).

## B023 — Every node adopts a cutover on its own

**Date:** 2026-10-16
**Decision:** A node that keeps a certificate whose cutover is below its committed tip rewinds
without an operator: the restart of B022 happens inside the process (a loop in `main()` around a
fresh server), so no service supervisor is needed. Only an admin-signed certificate of a higher
generation, verified against the node's own admin set, can order it. The node alerts and reports
the rewind (log, `STATUS`).
**Rationale:** Many miners and relays are not operated by the chain's maintainer; a case-2 recovery
that waits for each of them to act would leave the network split for as long as the slowest
operator. The authority to order a rewind already exists — the admin set signs the cutover (B017) —
so the node needs no further trust to act on it, and a stolen beacon key or a lying upstream cannot
trigger one.
**Cons:** Clients see history above the cutover disappear and must resubmit; a mistaken cutover
from the admins rewinds the whole network.
**Alternatives:** Operator-driven rewind (slow, partial); exit for a supervisor to restart (not every
node has one).

## B024 — Case 2: certificate v2, a promoted relay, no outage charges

**Date:** 2026-10-16
**Decision:** For case 2 (beacon key stolen):
- **Certificate v2** adds, admin-signed, `cutoverHash` (block *C*'s hash; empty with no cutover)
  and `dialHints` — multiaddrs of **gateways** in front of the new beacon (the maintainer's
  relays), never the beacon itself, which stays private. A node holding the certificate may sync
  to (*C*, `cutoverHash`) with no signed tip; a node whose block *C* differs rewinds below it
  (fresh join).
- **The new beacon is one of the maintainer's relays**, promoted with `pp-beacon --promote` on its
  work directory (chain from genesis, identity, the kept certificate); a beacon holding a later
  certificate that names its own key takes over instead of standing down, and commits only block
  *C*+1 carrying it.
- **No liveness charges across the outage:** the block committing a certificate with a cutover
  charges no skipped slots.
- **Clock:** the beacon's host clock (NTP); takeover refused beyond a skew bound against its relays'
  calibrated time; nodes recalibrate when they follow a new generation.
- **Pool and registry** rebuild from scratch (re-registration within a minute; clients resubmit).
**Rationale:** Once the old generation is refused above *C*, nothing vouches for block *C* until
*C*+1 is signed: without `cutoverHash` a node behind *C* could not reach it, and the new beacon
would have no signed starting point. Hints must name relays because the beacon is hidden behind
its relays and usually has no public address (the user's point); upstreams are opaque and relays
chain, so a hinted relay is just another candidate. A relay already holds everything a beacon needs
but its key and config, so promotion is a restart on the same data (B022's spirit). The outage is
not the miners' fault; charging it would deregister due miners for it.
**Cons:** A certificate format change (breaking; nothing released, B008). Hinted relays are fixed at
issuance. The skew bound can refuse a takeover until the host's clock is fixed.
**Alternatives:** Hints naming the beacon (it has no public address); unsigned hints on `STATUS`
(the old beacon's side would not serve them); a fresh beacon host synced from scratch (slower,
nothing gained); charging the outage and re-registering miners afterwards.

## B025 — A node rewinds on its own only seven days deep

**Date:** 2026-10-16
**Superseded by:** [BEACON_AUTHORITY.md § Rewind](../../docs/contracts/BEACON_AUTHORITY.md#rewind) (normative; this entry keeps the why). The seven days were replaced by the chain's finality bound: a node rewinds on its own only when it drops no final block ([projects/finality FN003](../finality/DECISIONS.md)).
**Decision:** A node applies a rewind unattended (B023) only when it reaches back at most seven days
of slot time — from the cutover block, or the first block it holds when the cutover is older, to
the last block it would drop (`rewind::kMaxAutomaticRewind`). Deeper, or when that cannot be read,
it holds back: it keeps refusing the old generation past the cutover (so it stops at its tip),
alerts once per certificate, and applies the rewind only when its operator restarts it with
`--approve-rewind <generation>`. A node that was down during a cut checks for the order once it has
loaded and whenever a sync finishes (a requested restart ends a startup sync instead of failing it).
**Rationale:** The user's call: the bound is there to stop a catastrophic cut — a typo'd or otherwise
mistaken certificate rewinding every node's history unattended — not to slow a real recovery, so it
is generous. A theft is usually caught within hours (the equivocation halt), well inside it. Holding
back costs nothing irreversible: the node already refuses the old generation past the cutover, so it
waits safely while a human looks. A node coming back online used to fail its startup sync on blocks
that no longer link (the network moved on) and exit, never reaching the run loop's check.
**Cons:** A real theft found after more than a week needs every operator to approve — the deep case
trades B023's automation for safety. Slot time measures the chain, not the wall clock, so a chain that
was idle for long counts its idle slots.
**Alternatives:** No bound (the admins' signature alone; one mistake cuts everything); a bound in
blocks (block rates vary); approval over RPC (anyone who can reach the node could approve) or a file
in the data directory (easy to leave behind).

## B026 — A cutover names a block by its hash, and commits right after it

**Date:** 2026-10-16
**Superseded by:** [BEACON_AUTHORITY.md § Later generations](../../docs/contracts/BEACON_AUTHORITY.md#later-generations--t_beacon_cert-record-18), [§ Certificates out of band](../../docs/contracts/BEACON_AUTHORITY.md#certificates-out-of-band), [§ Rewind](../../docs/contracts/BEACON_AUTHORITY.md#rewind) (normative; this entry keeps the why).
**Decision:** `BeaconCertificate` v2 (genesis meta v10) adds `cutoverHash` and `dialHints` (B024).
A certificate with a cutover carries the 32-byte hash of block *C* and commits exactly in block
*C*+1, whose `previousHash` it must equal; without a cutover the hash is empty. Above generation 1,
*C* is above the cutover in force, so the block that committed the generation in force stays. A
node holding another block at *C* never rewinds on that certificate — not even approved — and
alerts. A node behind *C* syncs to (*C*, `cutoverHash`) with no tip; a node with no blocks checks
its upstream's `STATUS` certificate against the authority it builds from its first block and is
bounded by it (ending its range at *C* when the certificate is newer than the tip).
`mk-beacon-cert --cutover` reads block *C* from a node, computes its hash and prints the depth.
**Rationale:** The hash makes the cutover an exact block, which is what lets the certificate vouch
for it when no tip can (the takeover gap) and what turns a mistaken height into a refusal instead of
a deeper cut — the user asked for guards against cutting too much. A hash can only name a block that
exists, so a cutover can no longer sit in the future: B017's "honest rotation with a margin" goes,
and honest rotations use no cutover (they never needed one). Keeping the block that committed the
generation in force avoids a chain whose own certificate is gone. A node with no blocks had no
chain to check a certificate against; the authority it builds from its first block is the same
root it trusts for everything else.
**Cons:** Breaking certificate and genesis-meta formats (nothing released, B008). An operator must
reach a node to write a certificate with a cutover. A node with no blocks still takes its first
block on trust when unpinned, and its upstream chooses which certificate it shows.
**Alternatives:** A height alone (a typo cuts more; nothing vouches for the block); a hash checked
only out of band (the chain would accept a certificate naming the wrong block); letting an approval
override a fork (the operator would be approving an unknown cut).

## B027 — Nodes rank their upstreams; "own upstream" is the one followed

**Date:** 2026-10-16
**Superseded by:** [BEACON_AUTHORITY.md § Upstreams](../../docs/contracts/BEACON_AUTHORITY.md#upstreams), [LEDGER_TOPOLOGY.md § Request direction](../../docs/architecture/LEDGER_TOPOLOGY.md#request-direction) (normative; this entry keeps the why).
**Decision:** Relays and miners keep a list of upstream candidates — configured (relays may now list
several, `beacons`), then the `dialHints` of the certificate held and the one in force, never the
node itself — and rank them (`UpstreamSet`): `STATUS` from all in parallel, what they carry offered
first, then the highest tip generation the node could verify, then the longest chain, keeping the
one followed unless it is more than 2 blocks behind in that generation. They rank at start, every
minute, on a new certificate and on a failed sync (the failed one avoided for a minute). A new
certificate goes to every candidate. Only the candidate followed counts as the node's upstream for
request direction. Each upstream has its own AMP dial key, and `BlockSync` its own client.
**Rationale:** Failure-driven rotation cannot reach a new beacon: a relay behind a beacon that stood
down keeps syncing successfully up to the cutover, so only comparing what upstreams serve moves it.
Ranking only generations a certificate here names stops a node claiming generation 99 from
attracting everyone. Request direction by the upstream followed: in a takeover, a relay that was
below another can become its candidate, and a fixed set would refuse its writes and `BLOCK_WAIT`.
Dial keys: the miner registered every upstream under one key, and AMP keeps the peer id first
registered for a key and reuses its live link, so its probes "to each upstream" could all reach the
first one. A sync bound to its own client cannot be redirected midway by a new choice.
**Cons:** A `STATUS` to every candidate each minute. Hints are learnt once the chain loads, so a
miner whose configured upstreams are all gone does not start (relays do: they rank after loading).
A follower may trail the best upstream by 2 blocks.
**Alternatives:** Rotating on failure only (above); probing serially on the server thread (blocks
requests for seconds); unsigned hints on `STATUS` (the old side would not serve them, B024); request
direction by every candidate (above).

## B028 — The leader carries the takeover certificate; a cutover certificate has no window

**Date:** 2026-10-16
**Superseded by:** [BEACON_AUTHORITY.md § Taking over](../../docs/contracts/BEACON_AUTHORITY.md#taking-over), [§ Later generations](../../docs/contracts/BEACON_AUTHORITY.md#later-generations--t_beacon_cert-record-18), [WIRE_SCHEMA.md § Miner registration and liveness](../../docs/contracts/WIRE_SCHEMA.md#miner-registration-and-liveness) (normative; this entry keeps the why).
**Decision:** Taking over (B024) works as follows:
- **The certificate reaches block *C*+1 with its leader:** a slot leader whose chain ends at *C*, holding a certificate with
  that cutover, adds it to its block itself (after its renewals) — not through the beacon's pool.
- **No window for a cutover certificate:** a certificate with a cutover has no validity window or
  idempotency key on chain.
- **Taking over:** a beacon holding a certificate out of band that names its key, above one in force
  that does not, takes over instead of standing down. `pp-beacon --promote` checks a relay's
  directory before tip signing opens (which would sign with a key in force) and before it writes
  anything, checks the clock against the relay's upstreams and the certificate's gateways (median,
  bound: the delivery window; no answer: a warning), then rewrites the config.
- **Clocks:** relays and miners recalibrate when the generation in force rises; offsets are kept in
  milliseconds.
- **A refused block re-ranks:** a refused block makes a relay or miner re-rank its upstreams (at most
  every 5 s).
**Rationale:**
- **The leader, not the pool.** A pool record expires with its validity window and dies with a
  restart, and the beacon is taking over with an empty pool; every node already holds the
  certificate, so the leader is where it surely is.
- **No window.** `mk-beacon-cert` gives a record an hour, and a takeover may come days after the
  admins sign. A lapsed window cannot be renewed: a second record of the same generation is a
  conflict nodes refuse. The window gives nothing here: the record binds nodes out of band without
  one, its block is pinned by `cutoverHash`, and a generation commits once.
- **Milliseconds.** Seal and delivery decisions are in milliseconds (the smoke's delivery window is
  666 ms), so whole-second offsets — and local time read in seconds — could put a node a second off
  its upstream.
- **Re-ranking on a refusal.** In the drill, nodes followed the old side for up to a minute after
  the new beacon signed, sealing stale heights meanwhile; a refused block is the signal that the
  choice is stale.
**Cons:**
- A cutover certificate can still be committed any time later in its block *C*+1 — by design.
- The clock check trusts the nodes it asks, and passes with a warning when none answers.
- Promotion requires a cutover; a takeover without one (an old key lost but not stolen) uses a
  cutover at the last block anyway.
**Alternatives:**
- Pooling the held certificate at the new beacon's start (expiry, ordering).
- A longer window from `mk-beacon-cert` (still finite; still a conflict to renew).
- A clock check at every start of a beacon taking over (it has no upstreams once promoted).

## B029 — A beacon with no signed tip does not sign a ledger past genesis unasked

**Date:** 2026-10-16
**Superseded by:** [BEACON_AUTHORITY.md § Signed tip](../../docs/contracts/BEACON_AUTHORITY.md#signed-tip), [MOVING_THE_BEACON.md](../../docs/ops/MOVING_THE_BEACON.md) (normative; this entry keeps the why).
**Decision:** Case 3 stays plain operations (B003): copy the whole work directory after a clean
stop, retire the old host, start the copy; relays list the new address as a second candidate ahead.
One guard is added: a beacon that holds the key in force, has no `data/signed-tip.dat`, and whose
ledger holds blocks past genesis refuses to start, unless the operator passes
`--accept-ledger-tip`. Not refused: genesis only, a key not in force (it signs nothing), a beacon
taking over, and a start whose rewind just dropped the tip.
**Rationale:**
- **The tip file is what stops a second signature.** With it, a ledger older than the tip is
  refused (ba3). Without it the beacon signed whatever its ledger ended at — a copy taken from a
  running beacon, or an old backup, would then sign heights the last host already signed, and the
  next block at such a height is equivocation: every node halts until the admins certify a new
  generation. A forgotten file in a routine move must not cost a network halt.
- **Nothing else needs to change.** The drill showed a moved beacon resumes with the same peer id
  at another address; relays with two candidates move to it within a minute or two (a dial that
  failed before the new host was up waits Amp's 30 s backoff; re-ranking runs every minute and on a
  failed sync).
**Cons:**
- The operator must remember the flag when the file is truly lost; the error says so.
- Relays and miners keep the clock offset they took from the old host (no recalibration within one
  generation): the runbook requires NTP on both hosts.
- The outage's skipped slots are charged like any outage (no certificate commits): a miner already
  due may be charged; a move of minutes charges nobody in practice.
**Alternatives:**
- Refuse whenever the file is missing (breaks a rewound beacon and one taking over).
- Recalibrate on every change of upstream (relays switch upstreams among relays too; miners behind
  a relay would still keep theirs).
- Always rotate to a new key on a move (B003's rejected alternative: an admin-key session for every
  routine move).

## B030 — Re-genesis: a new network that imports the old state, checked against its state root

**Date:** 2026-10-16
**Superseded by:** [BEACON_AUTHORITY.md § Importing genesis](../../docs/contracts/BEACON_AUTHORITY.md#importing-genesis), [RE_GENESIS.md](../../docs/ops/RE_GENESIS.md) (normative; this entry keeps the why).
**Decision:** Case 1 (no authority left the protocol could follow) is a new network: new
`networkId`, new genesis, admin, recovery and beacon keys. Its genesis imports the old network's
account state at a chosen height *H* verbatim and names its predecessor `{networkId, height,
blockHash, stateRoot}` (genesis meta v11). Every node checks the import against
`predecessor.stateRoot`; the chain does not start otherwise. It is ordered out of band; nothing on
the old chain can order it.
**Rationale:**
- **No protocol path.** With the admin and recovery sets gone, anything that could hand the chain to
  a new authority would hand it to a thief too (part 2's "no new authority").
- **The state root already exists.** Block headers commit to the account tree; checking the import
  against block *H*'s root takes nothing from the old chain but one header, so a node of the new
  network verifies the whole import alone. The people running the re-genesis choose *H*, keys and
  config — they cannot move a balance, change a key or add an account.
- **A new network id is the clean break.** Every signature binds it (records, tips, certificates,
  registrations), so nothing crosses between the networks, whoever keeps the old one running.
- **Accounts survive.** Users and miners keep ids, keys and balances; only signatures after *H* are
  redone.
**Cons:**
- Transactions after *H* are lost unless signed again; clients and operators must switch by hand.
- Two networks may run side by side (a thief keeps the old one); only the announcement decides.
- History is split at *H*: explorers join the two through the predecessor link.
**Alternatives:**
- Continue the old network under a hard-coded or social authority (would serve a thief).
- A fresh network funded by `T_NEW_USER` from a list (one balance per account, no miner state,
  nothing checks the list against the old chain).
- Keep the old history in the new network (`startingBlockId` = *H* + 1): the new network would need
  the old blocks for attachments and renewals, under a network id that no longer verifies them.
- **Re-anchor in place:** keep the old chain; at *H* + 1 a record signed by a new admin set takes
  over, accepted because each operator configures its hash. No snapshot, history kept — but the
  authority trail gets a permanent exception ("from *H* on, trust this instead"), every node joining
  later needs the override to verify from genesis, and the network id must change at *H* (or the
  thief's fork replays onto the honest one), so verifiers track ids by height. Special code that
  runs once in a network's life (B022's principle), for no saving in operator work: every operator
  acts by hand either way.
- Not a rebuild: the import is the account table at *H* (one record per account, ~2–3 KB with one
  key — about the size of one round of renewals, which the old chain already writes before every
  checkpoint), not the old blocks.

## B031 — The state root commits to the whole account

**Date:** 2026-10-16
**Superseded by:** [WIRE_SCHEMA.md § Commitments](../../docs/contracts/WIRE_SCHEMA.md#commitments) (normative; this entry keeps the why).
**Decision:** The account leaf becomes `SHA-256("pp-ledger/account-leaf/v2" || pack(id, wallet,
blockId, attachmentHash))`, where `attachmentHash` is the SHA-256 of the account's packed
`AccountAttachment` (empty attachment: the hash of an empty one). `AccountBuffer` keeps the hash per
account; it changes only where the attachment does (`T_NEW_USER`, `T_USER_UPDATE`, renewals).
Breaking ([B008](#b008--breaking-genesis-change-no-migration)).
The attachment itself — the account's profiles: per publisher a slot with its data, sequence and
optional attestation — is stored as before, in full, in the block log (the record that last wrote
the account), and read from there; the hash is added beside it, not in place of it.
**Rationale:** Leaf v1 covers the attachment only through `blockId` — the block that holds it. A
re-genesis importing an attachment could not be checked without the old blocks, so profile data and
attestations could be changed unnoticed. With the hash in the leaf, the state root is a complete
commitment, which is what an import (B030) and any future state proof need.
**Cons:** 32 bytes per account in memory; every account write hashes its attachment (already in hand).
**Alternatives:** Leave attachments unchecked in an import; drop attachments in a re-genesis; check
them against old blocks (needs the old chain at every node).

## B032 — The import rides in import blocks after genesis

**Date:** 2026-10-16
**Superseded by:** [BEACON_AUTHORITY.md § Importing genesis](../../docs/contracts/BEACON_AUTHORITY.md#importing-genesis), [WIRE_SCHEMA.md](../../docs/contracts/WIRE_SCHEMA.md) (record 20) (normative; this entry keeps the why).
**Decision:**
- **`T_IMPORT` (20)** carries one account: id, wallet, its full attachment (profiles), old
  `blockId`. Unsigned.
- **Import span.** Block 0 holds `T_GENESIS` only (with the predecessor; no system records); blocks 1
  … *k* hold only `T_IMPORT`, ids strictly ascending across the span, at slot 0, each within
  `maxBlockBytes` (B034); the last one is marked as the end. Nodes fold the old leaves into a tree as the span
  arrives and require its root at *k* to equal `predecessor.stateRoot`.
- **Applied:** an account's `blockId` becomes its import block; slot- and epoch-valued miner fields
  are reset (`lastProducedSlot` 0, `missedDue` 0, `autoDeregisteredEpoch` never; `registered` kept);
  system accounts keep balances and take their keys from the new `init-config.json`.
- **Genesis rules for an importing genesis:** no initial-supply rule (the supply is what was
  imported); epoch 0's committee is the registered miners after block *k*; the old
  `BlockChainConfig` is carried except `networkId` (must differ) and `genesisTime`, and
  `init-config.json` may override fields.
**Rationale:**
- **Size.** A block is bounded by `maxBlockBytes` (B034; 4 MiB, a few thousand one-key accounts). A
  span of ordinary blocks scales to any state and reuses sync, adoption up to a signed tip, storage
  and checkpoints unchanged.
- **Full attachments.** Each record carries the account's whole profile, stored in the new block
  log as any account's is; B031's hash only checks it.
- **Unsigned records.** The predecessor's state root authenticates every record; signatures would
  only add ~3.3 KB each and a key that must exist at import time.
- **Resetting slot fields.** They count slots of the old genesis time; carried as numbers they would
  make miners due or deregistered at once. They are checked as imported, then reset by one rule
  every node applies.
**Cons:** Import blocks are a special case in validation (slot 0, no leader, no fees); a large state
takes a long first sync (as a chain from genesis does).
**Alternatives:** Everything in block 0 (bounded by `maxBlockBytes`); a snapshot file fetched out of
band with only its hash in genesis (a second transport for nodes).

## B033 — Re-genesis tooling and roles

**Date:** 2026-10-16
**Superseded by:** [BEACON_AUTHORITY.md § State export](../../docs/contracts/BEACON_AUTHORITY.md#state-export), [RE_GENESIS.md](../../docs/ops/RE_GENESIS.md) (normative; this entry keeps the why).
**Decision:**
- **Export** offline from a copy of a full node's directory (a relay holds the chain from genesis):
  `pp-client export-state -d <copy> --height H -o state.snap` cuts the copy after *H*, loads it, and
  writes a versioned `StateSnapshot` — header = the predecessor; accounts by id with their old leaf
  fields — after checking its root against block *H*'s `stateRoot`.
- **New genesis:** `pp-beacon --init --import-state state.snap` with a new `init-config.json`
  (refuses the old network id), writes blocks 0 … *k* and signs the tip at *k*.
- **Check:** `pp-client check-predecessor -d <old ledger> --host <node of the new network>` compares
  the new genesis's predecessor with block *H* of a ledger the operator already trusts.
- **Join:** relays and miners start fresh for the new network, pinning its genesis hash
  (`networkAnchor.genesisHash`); miners keep their keys and ids. A runbook
  (`docs/ops/RE_GENESIS.md`) and a smoke drill (`--suite regenesis`) cover it.
**Rationale:** Every step reuses what operators already run (`--init`, anchors, fresh joins); the
only new trust input — "block *H* is the old network's" — is one hash anyone with the old chain can
check, offline.
**Cons:** Fully manual; every operator acts. That is the point of "out of band", and case 1 is the
case nobody should reach.
**Alternatives:** Nodes switch on their own when they see a new genesis naming their network as
predecessor (a thief could announce one too: the check proves the state, not who should run it).

## B034 — Blocks have a byte limit; the RPC carries what consensus allows

**Date:** 2026-10-16
**Superseded by:** [WIRE_SCHEMA.md § Block size](../../docs/contracts/WIRE_SCHEMA.md#block-size), [AMP_TRANSPORT.md § Protocol](../../docs/contracts/AMP_TRANSPORT.md#protocol) (normative; this entry keeps the why).
**Decision:**
- **`maxBlockBytes`** joins `BlockChainConfig` (set in genesis, changed by `T_CONFIG`; default
  4 MiB): the packed block a node stores and sends. The slot leader stops adding records before the
  next would pass it; every node refuses a larger block. Renewals share both limits
  ([B035](#b035--due-renewals-may-wait-a-checkpoint-waits-for-them)).
- **One record always fits:** config checks (init and `T_CONFIG`) keep the largest record —
  `maxCustomMetaSize` plus the most keys and signatures an account may have — well under
  `maxBlockBytes`.
- **The transport follows the chain.** Messages that carry blocks or records — `BLOCK_GET` and
  `ACCOUNT_GET` replies, `BLOCK_ADD` and `TX_ADD` requests, `TX_PULL` and `TX_GET_*` replies — may be
  `maxBlockBytes` plus a 64 KiB envelope, over Amp's Bulk profile (messages up to 4 MiB + 64 KiB);
  `maxBlockBytes` may not exceed what the transport carries. Every other request keeps a small cap.
  Replies listing many items (`TX_PULL`, `TX_GET_BY_WALLET`) stop at the cap and page as they do now.
- **Memory stays bounded:** a request is checked against its type's cap as it arrives; a peer has
  at most 16 requests arriving at once — the ledger's server counts them per peer from channel open
  to complete body, no Amp change needed; the request queue bounds bytes (64 MiB) as well as count.
**Rationale:**
- **The two limits disagreed.** The RPC capped every message at 512 KiB, a constant of the Amp
  channel profile chosen, while consensus bounded only the transaction count (10240 a block): about
  150 ML-DSA-signed transfers already pass 512 KiB. A leader could seal a block it cannot send up
  and no node can fetch — with a busy pool, every leader in turn, and the chain stalls. A 1 MiB
  account meta (`maxCustomMetaSize`) was legal yet could not even be submitted.
- **A limit in consensus is the honest one.** Every node agrees on it, it is checked where blocks
  are made and accepted, and the transport is sized from it instead of the other way round.
- **4 MiB** is what Amp's Bulk profile carries in one message today: no chunking needed. Larger
  blocks later mean fetching a block in pieces, not a smaller chain.
**Cons:** Large messages cost memory per peer, hence the per-type caps and the in-flight bound; a
config change of `maxBlockBytes` above the transport's ceiling needs a transport change first.
**Alternatives:** Raise the RPC constant alone (the two limits still disagree); a byte limit only in
the transport (blocks made that cannot travel); chunked block transfer now (not needed at 4 MiB).

## B035 — Due renewals may wait; a checkpoint waits for them

**Date:** 2026-10-16
**Superseded by:** [WIRE_SCHEMA.md § Config updates](../../docs/contracts/WIRE_SCHEMA.md) (renewals, checkpoints), [BLOCK_PIPELINE.md § Checkpoints and late join](../../docs/architecture/BLOCK_PIPELINE.md#checkpoints-and-late-join) (normative; this entry keeps the why).
**Decision:**
- **A renewal backlog is allowed.** Every due renewal still goes into the next block that has room,
  but a block may leave due renewals out when they do not fit. A block that leaves any out holds
  only renewals — at least one — and at most a beacon certificate (a takeover's block *C*+1 must not
  wait). It replaces the renewal-only overflow past `maxTransactionsPerBlock`: renewals count
  toward both limits. Honest leaders fill such a block to the limits, genesis and system accounts
  first, then by account id.
- **A checkpoint waits for the backlog.** A block rotates the checkpoint only when, besides today's
  rules, no account last written before the current checkpoint is still waiting for its renewal
  (state before the block, the same for every node); otherwise the next epoch start is tried. The
  checkpoint block still opens with the genesis renewal.
**Rationale:**
- **The due set has no size bound.** The deadline slides with the block's slot time: after a quiet
  period, one block inherits the renewals of every block written in the matching stretch a period
  ago, each carrying the account's full meta. "All due renewals in this block" cannot hold under a
  byte limit — and was already a liveness risk past the RPC cap.
- **Order, not completeness, is what renewals need.** Fees and terminations apply a little later;
  nothing reads an account's renewal before it lands. What must hold is B015's invariant — at a
  checkpoint every account has a record after the previous one — so a miner warming up from it
  meets every account; the checkpoint condition keeps it.
- **No new trust.** Validators check that a short block holds only renewals; a lazy leader slows
  the backlog, it cannot stop it (every next leader adds more) or skip an account.
**Cons:** Ordinary transactions wait while a backlog drains; a checkpoint may slip an epoch.
**Alternatives:** Exempt renewals from the byte limit (blocks that cannot travel); renew everything
at the checkpoint (unbounded checkpoint block, B015's rejected option); validators recompute the
first renewal left out and check it would not fit (exact, but heavy for a liveness property).

## B036 — Importing genesis: how it is built (bp9)

**Date:** 2026-10-16
**Superseded by:** [BEACON_AUTHORITY.md § Importing genesis](../../docs/contracts/BEACON_AUTHORITY.md#importing-genesis), [WIRE_SCHEMA.md](../../docs/contracts/WIRE_SCHEMA.md) (record 20, the importing genesis) (normative; this entry keeps the why).
**Decision:** B032 as built, with these choices:
- **Genesis meta v12** (v11 went to `maxBlockBytes`): `hasImport` + `GenesisImport {predecessor,
  accountCount, systemKeys}`. Only an importing `T_GENESIS` carries it; a `T_CONFIG` or renewal
  carrying one is refused, and a genesis renewal built from block 0 drops it.
- **The span ends by count**, not by a marker: the block that imports the `accountCount`-th account
  checks the root and closes the span.
- **System keys travel in the genesis meta**, signed by the new admin keys. The `T_IMPORT` records
  stay the old accounts verbatim, so their old leaves still hash to the predecessor's root.
- **The genesis account** is created by `T_GENESIS` with the new admin keys and no balances; its
  `T_IMPORT` adds only the imported balances, its `blockId` stays 0 — so genesis renewals and
  checkpoints read its meta from block 0 as on any chain.
- **Import blocks have their own path** in `Chain` (`isImportBlock`): no arrival, slot, leader,
  timing or body-policy checks, no stake snapshot and no issuance baseline; their own header rules
  (`validateImportBlockBody`). The first produced block then takes epoch 0's stake snapshot from the
  imported registered miners, and the issuance baseline from the imported genesis balance.
- **`maxTransactionsPerBlock` does not bind import blocks**; `maxBlockBytes` does (the transport).
- **The tip at *k* is signed by `--init`** (a beacon would otherwise start on a ledger past genesis
  with no signed tip, refused by B029).
- **Config:** the snapshot's, overridden only by the fields `init-config.json` sets (presence, not
  defaults).
**Rationale:** Each choice keeps the import's check and the chain's daily paths apart: the old
leaves are checked as they were; the new state is built so that every later rule (renewals,
checkpoints, committees, issuance) sees an ordinary chain from block *k* + 1.
**Cons:** Imported miners may be charged skipped slots between genesis and the first produced block
if already due — none are, their counters having just been reset.

## B037 — A re-genesis's predecessor is checked by the nodes that ran the old network

**Date:** 2026-10-16
**Superseded by:** [BEACON_AUTHORITY.md § Importing genesis](../../docs/contracts/BEACON_AUTHORITY.md#importing-genesis), [CONFIGURATION.md](../../docs/ops/CONFIGURATION.md) (`networkAnchor.predecessorDir`) (normative; this entry keeps the why).
**Decision:**
- **The root is bound to the block.** The predecessor carries block *H*'s header (StateSnapshot v2,
  `GenesisImport`); every node requires it to be block *H*, to hash to `blockHash` and to hold
  `stateRoot`.
- **Old nodes vouch.** A relay or miner configured with `networkAnchor.predecessorDir` (its work
  directory on the old network) requires the new genesis to name block *H* of that ledger — network
  id, block hash, state root — and refuses to follow it otherwise, or when its ledger does not hold
  *H*. Checked when syncing block 0 (`BlockSync` hook), at every relay start, and by a miner fetching
  block 0.
**Rationale:**
- **What was unchecked.** Every node checked the import against `predecessor.stateRoot`, but that
  root — and that block *H* is the old network's — came from whoever ran `--init`: a made-up state
  with a root of its own would pass. And `blockHash` and `stateRoot` were independent fields, so
  checking only the block hash against the old chain (the planned manual tool) would miss a
  made-up root.
- **The operators are the auditors.** The miners and relays moving to the new network held the old
  chain; comparing one block of their own ledger is cheap, needs no new trust, and makes the check
  automatic: a dishonest re-genesis is refused by every node that held the real block *H*.
**Cons:** A node that never held the old chain cannot check; it relies on the announcement and on
the nodes that do. A node whose old ledger ends below *H* refuses (it cannot vouch) — its operator
drops the setting knowingly.
**Alternatives:** A proof any node checks from the old genesis hash alone (the old genesis block,
its authority proof, an old signed tip at or above *H* and the headers between) — set aside for
now: larger, and the nodes that matter most already hold the old chain. Only the manual
`check-predecessor` tool (an audit nobody is made to run).

## B038 — A held rotation certificate is bounded by the lowest tip of its generation

**Date:** 2026-12-23
**Status:** Accepted (Hongwei, 2026-12-23). Changes what nodes follow and serve: a node release on each network. Adds a
node state file and a `STATUS` key, both holding the existing `SignedTip` bytes; no record or block format changes.
Until it is released on a network, no planned rotation there.
**Decision:**
- **The rule.** A node holding a certificate for generation N+1 out of band keeps the lowest tip of N+1 it has
  verified (`networkId` the chain's, `generation` N+1, the signature checked against the certificate's key; the block
  it names is not checked), at height *h*. Until a block commits N+1, a tip of generation N or below at *h* or above
  does not verify: the same effect as a cutover at *h* − 1. *h* only goes down.
- **What it bounds.** Generation N, on nodes that hold N+1's certificate out of band and have read a tip of N+1. A
  certificate with a cutover is bounded by its cutover as before; this gives a rotation certificate (no cutover) a
  bound too.
- **Which tip: the generation's first.** Every tip a node reads counts (an upstream's `STATUS`, `BLOCK_ADD` replies),
  and `STATUS` gains `generationTip`: the lowest tip the node has verified of the highest generation it knows, held
  or in force. The beacon's is the tip it signed on the block that commits its certificate; relays and miners keep
  the lowest they verify and serve it. Reading one honest node after the rotation gives *h* = the commit block *c*,
  so N ends at *c* − 1, as the chain says. From a node that serves none (an older build), *h* is the first tip of
  N+1 the node reads, and N still verifies from *c* up to it.
- **Where it lives.** `data/generation-tip.dat` (the `SignedTip` versioned bytes of `signed-tip.dat`), written when
  the node takes a lower tip and verified again at start, so a restart keeps *h*. It is a new node state file
  ([LEDGER_STORAGE.md § Node state files](../../docs/contracts/LEDGER_STORAGE.md#node-state-files)); `beacon-cert.dat`
  is unchanged. The tip it holds for a held generation is dropped with the certificate (a block commits N+1 or later,
  a higher certificate replaces it, or
  [B039](#b039--at-one-generation-a-cutover-certificate-replaces-one-without) replaces it at the same generation).
- **Tip readers too.** The rule lives in `AuthorityTrail`, which nodes use and which a client checking tips itself
  builds (`verify::authorityAt`) and hands a certificate (`acceptOutOfBand`). The trail takes a tip of the held
  generation beside the certificate (from `STATUS.generationTip` or any tip read), and `verifyTip` refuses N at *h*
  and above for every reader alike. Like the certificate, the tip is the caller's to keep: the trail holds it in
  memory, and a caller that builds a new trail hands both again. A reader that keeps neither is bounded as today, by
  nothing until a block commits N+1.
**Rationale:**
- **The bound the chain already implies.** The block that commits N+1 is the first N+1 signs; N signs up to the block
  below it. A tip of N+1 at *h* puts the commit at *h* or below, so N signs nothing at *h* or above. The node applies
  that before it holds the committing block; the first tip makes it exact.
- **Not by headers.** A node could walk the headers under an N+1 tip down to the block that commits N+1. An upstream
  that serves those headers serves the blocks, and then the adoption rule commits through *c* and puts N+1 in force:
  that is a sync, which nodes already run. The bound is for when no such upstream answers.
- **A tip of N+1 below its commit block** (only the holder of N+1's key can sign one): nodes holding the certificate
  wait from *h* to the commit. N+1's tip on the commit block verifies along the blocks (the adoption rule), and they
  commit the range at once.
- **Withdrawing N+1.** If the certificate for N+1 must be replaced, the admin set in force certifies N+1 again with a
  cutover; it replaces the held one (B039) and the bound goes with it. While a recovery is pending the admin set is
  frozen, so the wait is the recovery's own.
- **After the commit.** A rewind cannot take out the block that committed N+1: a cutover may not drop the block that
  committed the generation in force (bp2a). So once N+1 is on chain, the chain bounds N, with no file.
**Alternatives:**
- **A floor in the network card** (the latest certificate, or a minimum generation and height): it would also reach a
  node with no blocks. Not decided: the card is the anchor that does not change, and a floor would date a published
  card at every rotation. It stays open
  ([BEACON_AUTHORITY.md § Certificates out of band](../../docs/contracts/BEACON_AUTHORITY.md#certificates-out-of-band)).
- **The first tip read only** (no `generationTip`): no served data, but *h* is wherever the node first looks, and a
  node that was away keeps N open from *c* to there.
- **Rotations with a cutover:** the admins would sign after the block they cut at, which a planned rotation does not
  wait for, and the certificate would lose its window
  ([B028](#b028--the-leader-carries-the-takeover-certificate-a-cutover-certificate-has-no-window)).
- **No bound:** a retired key is the operators' to destroy, and the held certificate bounds nothing until it commits.

**Built 2026-12-23 (`lib-v7.8.0`), two points read in the build:** miners keep the tip and bound by it, and serve
none (a miner serves no tips: its `STATUS` is not the beacon state); beacons and relays serve it. At the block that
commits the held generation the tip is not dropped: it stays as the tip of the generation now in force (`STATUS`
serves it), and only the bound on the older generations ends there, the chain bounding them from then on.

## B039 — At one generation, a cutover certificate replaces one without

**Date:** 2026-12-23
**Status:** Accepted (Hongwei, 2026-12-23). Changes what nodes keep: a node release on each network; no format change.
Not a consensus rule: old and new builds accept the same blocks and differ only in what they hold before the commit, so
a mixed network is safe.
**Decision:** A node holding a certificate for generation N+1 with no cutover, offered another valid one for N+1
**with** a cutover, keeps the new one (a replacement: written to `data/beacon-cert.dat`, logged, forwarded like a
newer one). Every other second certificate for a held generation stays refused as today (the first stays): one
without a cutover over any, and one with a cutover over one with a cutover. A beacon whose staged key the
replacement no longer names stands down; one holding the key it names takes over, as for any held certificate.
**Rationale:**
- **What it bounds.** A takeover certificate reaches the nodes that already hold a rotation to the same generation. A
  block commits a certificate only for exactly the generation in force + 1 (`validateNextBeaconCertificate`), so a
  takeover while a rotation to N+1 is held is certified at N+1 too.
- **Why the cutover wins.** A certificate with a cutover names the block the admins vouch for and commits at one
  height only; one without is a planned rotation. Both are admin-signed; the one that bounds more is the later
  intention.
- **N+2 only when staged.** Staged here means the rotation to N+1 has committed at or below the takeover's cutover
  *C*: N+1 is then in force at *C*, and a takeover for N+2 commits at *C* + 1 as the rule requires. If the rotation
  has not committed by *C*, the takeover must be N+1, which is the case this decision serves.
**Alternatives:** The higher `cutoverHeight` or the later signing time wins (neither says which answers the other);
the admins certify N+2 and commit N+1 first (two commits where one is needed); keep the first, so that a takeover
during a rotation waits for the rotation to commit.

## B040 — A config update cannot change the network id

**Date:** 2026-12-23
**Status:** Accepted (Hongwei, 2026-12-23), with option 1 for activation (at every height, in a node release). A
consensus rule (validation): a node release on each network.
**Decision:** `T_CONFIG` refuses a config whose `networkId` differs from the one in force, as it does for the genesis
time, the slot duration and slots per epoch (`validateConfigChange`). A network that needs another id is a new network
(re-genesis, [B030](#b030--re-genesis-a-new-network-that-imports-the-old-state-checked-against-its-state-root)).
**Rationale:**
- **One id.** The authority trail (`AuthorityTrail`) checks admin records, certificates, recoveries and tips under
  the genesis id; the chain checks records and producer signatures under the config's id (`Chain::getNetworkId`).
  The rule keeps them one id, as the network card and every signature assume. A later admin record could not verify
  under both ids, so a working network holds no such update, and the rule refuses nothing one holds.
- **Activation: two options.**
  1. **At every height, in a node release** (chosen). Costs a running network the release it takes anyway and
     one check before it (below); no epoch to schedule, no new mechanism. While a network is mixed, old and new nodes
     differ on one record only the admin quorum signs; no `T_CONFIG` is sent in that window (below).
  2. **As the first rule switched on by rule activation** (release R3, not started), or with the next consensus
     change a network takes. No mixed window at all and no history check, as the rule holds from its epoch; costs
     the wait for R3.
- **Replay is safe** under option 1 when no block of the network holds such an update: replaying every height under
  the new rule gives the same chain. **Each network checks it** before the release: a relay of the new build joining
  fresh from genesis reaches the tip (a block against the rule would stop it there, named), or, cheaper, every
  `T_CONFIG` along the chain names the genesis id.
- **The upgrade window.** Under option 1, while a network mixes builds with this rule and builds without it, no
  `T_CONFIG` is sent on it; under option 2 there is no such window. Before a build with the rule exists, every build
  treats a network-id change alike, and the clients refuse one: `op show` marks it `REFUSED` above everything,
  `op sign` refuses it and `op submit` does not send it (`checkConfigNetwork`).
**Alternatives:** The authority trail follows the config's id (the id becomes a mutable name every signature depends
on, and a published card's `networkId` dates); the clients alone refuse it (a quorum with its own tool goes around
them).
**Narrowed 2026-12-23:** the upgrade window holds back one update only. While a network mixes builds with and without
the rule, the one update they judge differently is one that changes the network id, which the tools refuse; every other
update follows the pair's mixed run ([RELEASE § Networks and formats](../../docs/ops/RELEASE.md#networks-and-formats)).
