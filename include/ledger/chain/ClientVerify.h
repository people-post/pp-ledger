#ifndef PP_LEDGER_CLIENT_VERIFY_H
#define PP_LEDGER_CLIENT_VERIFY_H

// What a client — a wallet — checks so that no node need be believed (WIRE_SCHEMA § Account proofs,
// BEACON_AUTHORITY § Trust chain): from the genesis hash it pinned, block 0; from block 0 and an
// authority proof, the beacon key in force; from it, a signed tip; under the tip, blocks by their
// hashes; in a block's state root, an account by its Merkle path. Each step only on what the previous
// one proved.

#include "ledger/chain/AuthorityTrail.h"
#include "ledger/chain/TxError.h"
#include "ledger/client/Client.h"
#include "ledger/ledger/Ledger.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace pp::ledger::verify {

/** Block 0 is the one `genesisHash` names: its hash recomputed from its contents. */
chain_tx::Roe<void> checkGenesis(const Ledger::ChainNode& genesis, const std::string& genesisHash);

/**
 * The beacon authority at block `upToBlockId` of `upToEpoch`: `proof` replayed from block 0 (checked
 * first), each step signed by the admin set in force at its point.
 */
chain_tx::Roe<AuthorityTrail> authorityAt(const Ledger::ChainNode& genesis, const std::string& genesisHash,
                                          const Client::AuthorityProof& proof, uint64_t upToBlockId,
                                          uint64_t upToEpoch);

/**
 * `blocks`, from the signed tip's block down (consecutive, the tip's first), are the chain the tip
 * signs: each hash recomputed from its header, each linked to the next by `previousHash`, the first
 * the tip's height and hash, and each block's `records` the ones its header commits (`txRoot`): a
 * relay can't leave one out, add one or change one. The tip's signature is the trail's to check
 * (AuthorityTrail::verifyTip).
 *
 * A block's hash covers its header only, so this is the check to pass before reading `records`. It
 * does not cover `committee` (committed by `stakeSnapshotHash`, in an epoch's first block only) or
 * `producerSignatures` (they sign the hash): read neither from a block a relay served.
 */
chain_tx::Roe<void> checkBlocksUnderTip(const Client::SignedTip& tip, const std::vector<Ledger::ChainNode>& blocks);

/**
 * The transfers to `accountId` in `block`: its `T_DEFAULT` records paying the account and its `T_NEW_USER` records
 * funding it, in record order, each with the block's height and `finalAt` and its record's index. The same filter
 * the node's TRANSFERS_TO request uses (WIRE_SCHEMA § Transfers to an account), so a client counts what the chain
 * means. Read it only from a block checkBlocksUnderTip passed, or a node's own: a relay's block whose body is
 * unchecked may have a record left out. Not listed, here or in transfersFrom: what a program's records move (the
 * funding of a T_PROGRAM_CREATE, the amount of a T_PROGRAM_CALL, what a call's effects pay an account) and the fees of
 * other records.
 */
std::vector<Client::TransferTo> transfersTo(const Ledger::ChainNode& block, uint64_t accountId);

/**
 * The transfers from `accountId` in `block`: its `T_DEFAULT` records the account pays another account and its
 * `T_NEW_USER` records the account opens and funds, in record order, each with the block's height and `finalAt` and its
 * record's index. A transfer to the account itself is among transfersTo's only: a record is in one list at most. The
 * filter the node's TRANSFERS_TO request uses for `alsoFrom` (version 3, projects/account-watch AW005). As with
 * transfersTo, read it only from a block checkBlocksUnderTip passed, or a node's own, and what a program's records
 * move is not listed: the funding of a T_PROGRAM_CREATE, the amount of a T_PROGRAM_CALL.
 */
std::vector<Client::TransferFrom> transfersFrom(const Ledger::ChainNode& block, uint64_t accountId);

/** A block a signed tip shows final. */
struct FinalBlock {
  uint64_t height{0};
  uint64_t slot{0};
  std::string hash;
  int64_t finalAt{0};
};

/**
 * The highest of `blocks` that `tip` shows final (projects/finality FN009). It checks first, itself, what it reads:
 * `tip` by `trail` (AuthorityTrail::verifyTip: the generation in force, this network, below any cutover or
 * equivocation the trail holds), then `blocks` under it (checkBlocksUnderTip: the tip's block first, each the one
 * below the one before). A block is final when its `finalAt` is at or before the start of the tip block's slot
 * (`genesisTime + slot × slotDuration`; slot timing is fixed at genesis). `finalAt` never falls up the chain (FN007),
 * so every block below the one returned is final too, and one above it is not yet. None when none of `blocks` is:
 * the final ones lie further down, or none is yet.
 *
 * The chain's own rule (a program's finalized slot, PROGRAMS § 9.3), the tip's block in place of the one that
 * includes the call: no clock of the client's and no node's word. A stale tip only makes less final. A service that
 * does not take its relay at its word credits only at or below this block. A relay's `finalizedHeight` is neither an
 * upper nor a lower bound on it, only a place to start probing: a caller that searched only below it would let a
 * relay that reports it low hold the final block down.
 *
 * So a block turns final only once a tip lands past its `finalAt`, not when the time comes. On a quiet network the
 * next block may be a due miner's (`minerDueAfterSlots`, a day by default) or the next heartbeat (`heartbeatSlots`:
 * about 5 minutes on a new network, FN011; an epoch on an older one); a record the caller sends makes one.
 * The caller hands the whole run, from the tip down to the final block: with a day's bound and a block every slot,
 * some 12,000 headers (only headers are hashed, so records may be cleared). A one-shot check; a service that follows
 * the chain keeps the links it checked and probes a few blocks instead.
 */
chain_tx::Roe<std::optional<FinalBlock>> finalUnderTip(const AuthorityTrail& trail, const Client::SignedTip& tip,
                                                       const std::vector<Ledger::ChainNode>& blocks);

/** The final block a beacon's statement names (FN010): its height, slot and hash; no `finalAt` (read its header). */
struct NamedFinal {
  uint64_t height{0};
  uint64_t slot{0};
  std::string hash;
};

/**
 * The final block `statement` names under `tip` (projects/finality FN010), with no run of headers: `tip` checked by
 * `trail` (AuthorityTrail::verifyTip), `statement` naming exactly that tip (network, generation, height, hash) and
 * signed by that generation's key, and its fields well formed (a final block below the tip with a 32-byte hash;
 * none with every final field empty). None when the statement names none yet. A block at or below the one named is
 * read as a follower reads one: linked up to its hash, its records checked against its `txRoot`
 * (checkBlocksUnderTip). A caller that reads the named block itself checks its hash, height and slot against these. With no
 * statement served, fall back to finalUnderTip, or count nothing final: never to a relay's `finalizedHeight`.
 */
chain_tx::Roe<std::optional<NamedFinal>> finalOfTip(const AuthorityTrail& trail, const Client::SignedTip& tip,
                                                    const Client::SignedFinal& statement);

/** When a checked tip is: its block's slot and that slot's start (Unix seconds); slot timing is fixed at genesis. */
struct TipTime {
  uint64_t slot{0};
  int64_t time{0};
};
/**
 * The slot and time of `tip`'s block: `tip` checked by `trail` (AuthorityTrail::verifyTip), `tipBlock` the block it
 * signs (height, and the hash recomputed from its header). A node chooses which signed tip it shows, and an old one
 * still verifies: a caller bounds how old a tip it reads from by comparing `time` with its own clock.
 */
chain_tx::Roe<TipTime> tipTime(const AuthorityTrail& trail, const Client::SignedTip& tip,
                               const Ledger::ChainNode& tipBlock);
/** A transfer as the chain shows it, once checked, and whether the checked tip shows it final. */
struct CheckedTransfer {
  Client::TransferTo transfer;
  bool final{false};
};
/**
 * A transfer a node listed (TX_TO_ACCOUNT) checked against the chain: `blocks` run from the tip's block down to the
 * transfer's (`listed.height`), `tip` checked by `trail`, the headers linked under it, the transfer's block's records
 * the ones its header commits, and at `listed.index` a transfer to `accountId` with every listed field (its `finalAt`
 * too, when listed). Final by the same rule as finalUnderTip: its block's `finalAt` at or before the tip block's slot
 * start. A listing is the node's word until checked; what it leaves out is never checkable short of reading every
 * block. Headers above the transfer's block may have their records cleared.
 */
chain_tx::Roe<CheckedTransfer> checkTransfer(const AuthorityTrail& trail, const Client::SignedTip& tip,
                                             const std::vector<Ledger::ChainNode>& blocks,
                                             const Client::TransferTo& listed, uint64_t accountId);
/**
 * As above, with the beacon's statement of the final block (FN010) in place of the run from the tip: `blocks` run
 * from the block `statement` names (finalOfTip) down to the transfer's, so the transfer is final. Refused when the
 * statement names none yet, or a block below the transfer's: under this tip it is not final, and the run from the
 * tip (the form above) says so.
 */
chain_tx::Roe<CheckedTransfer> checkTransfer(const AuthorityTrail& trail, const Client::SignedTip& tip,
                                             const Client::SignedFinal& statement,
                                             const std::vector<Ledger::ChainNode>& blocks,
                                             const Client::TransferTo& listed, uint64_t accountId);
/** A transfer from an account as the chain shows it, once checked, and whether the checked tip shows it final. */
struct CheckedTransferFrom {
  Client::TransferFrom transfer;
  bool final{false};
};
/**
 * A transfer from `accountId` a node listed (TX_TO_ACCOUNT version 3, `transfersFrom`) checked as checkTransfer checks
 * one to it: `blocks` from the tip's block down to the transfer's, the headers linked under the checked tip, the
 * transfer's block's records the ones its header commits, and at `listed.index` a transfer from `accountId` with every
 * listed field and `finalAt`. Final by the same rule. What a listing leaves out stays the node's choice.
 */
chain_tx::Roe<CheckedTransferFrom> checkTransferFrom(const AuthorityTrail& trail, const Client::SignedTip& tip,
                                                     const std::vector<Ledger::ChainNode>& blocks,
                                                     const Client::TransferFrom& listed, uint64_t accountId);
/** As above, with the beacon's statement of the final block (FN010): as checkTransfer's second form. */
chain_tx::Roe<CheckedTransferFrom> checkTransferFrom(const AuthorityTrail& trail, const Client::SignedTip& tip,
                                                     const Client::SignedFinal& statement,
                                                     const std::vector<Ledger::ChainNode>& blocks,
                                                     const Client::TransferFrom& listed, uint64_t accountId);
/** An account as a proof shows it, once checked: none when the account does not exist. */
struct ProvenAccount {
  uint64_t accountId{0};
  uint64_t blockId{0};
  std::optional<Client::Wallet> wallet;
  /**
   * The block of its last whole rewrite (registration, renewal, self-update, or a config update for genesis): a
   * change made in place (a program call, miner state, a domain, an account recovery) leaves it.
   */
  uint64_t lastWriteBlockId{0};
  std::string attachmentHash;
};

/**
 * `proof` against `block` (checked already): its leaf and path give the block's state root. The
 * proof must be of `accountId`, the account asked for: a node chooses what it answers. It shows the
 * account as of `block`, and a node chooses that block too: a caller that wants the account now takes
 * a proof at the tip it checked, not one further down, and reads "now" from that tip, not the proof.
 */
chain_tx::Roe<ProvenAccount> checkAccountProof(const Ledger::Block& block, const Client::AccountProof& proof,
                                               uint64_t accountId);

/**
 * `attachment` (the account's `UserAccount.meta`, as a node served it) is the one `account`'s proof commits: it hashes
 * to the leaf's `attachmentHash`. A program account's state (its program, terms and storage: ProgramAccount) is its
 * attachment, so this is the check before reading it. Refused when the proof shows no account.
 */
chain_tx::Roe<void> checkAttachment(const ProvenAccount& account, const std::string& attachment);
/** A domain as a proof shows it, once checked (projects/domains): no account when nobody has it. */
struct ProvenDomain {
  std::string domain;
  uint64_t blockId{0};
  std::optional<uint64_t> accountId;
};

/**
 * `proof` against `block` (checked already): the domain's leaf and path give the block's state root.
 * The proof must be of `domain` (normalized), the domain asked for.
 */
chain_tx::Roe<ProvenDomain> checkDomainProof(const Ledger::Block& block, const Client::DomainProof& proof,
                                             const std::string& domain);

} // namespace pp::ledger::verify

#endif // PP_LEDGER_CLIENT_VERIFY_H
