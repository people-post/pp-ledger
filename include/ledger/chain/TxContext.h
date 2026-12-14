#ifndef PP_LEDGER_TX_CONTEXT_H
#define PP_LEDGER_TX_CONTEXT_H

#include "ledger/chain/BlockAdmission.h"
#include "ledger/chain/Types.h"
#include "ledger/chain/AccountBuffer.h"
#include "ledger/chain/AccountStateTree.h"
#include "ledger/program/Program.h"
#include "ledger/chain/TxFees.h"
#include "ledger/chain/TxIdempotency.h"
#include "ledger/consensus/SlotCommittee.h"
#include "ledger/ledger/Ledger.h"
#include "ledger/common/Crypto.h"

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace pp::ledger {

/** Callables for scanning block records for serialized account metadata. */
struct FnAccountMetaForRecord {
  std::function<std::optional<std::string>(const Ledger::Record&, uint64_t)> fnUser;
  std::function<std::optional<std::string>(const Ledger::Record&, const Ledger::Block&)> fnGenesis;
};

/**
 * An importing genesis's span in progress (beacon-authority B032): set by its T_GENESIS, advanced
 * by each T_IMPORT, ended by the block that imports the last account — once the old leaves hash to
 * the predecessor's state root.
 */
struct ImportProgress {
  ChainPredecessor predecessor;
  uint64_t accountCount{0};
  uint64_t imported{0};
  std::optional<uint64_t> lastId;
  /** Keys the system accounts take (reserve, registrar, fee, recycle). */
  std::vector<SystemAccountKeys> systemKeys;
  /** The imported accounts' leaves as the old chain hashed them. */
  AccountStateTree oldLeaves;

  bool complete() const { return imported == accountCount; }
};

/**
 * The seed chain the newest beaconReveals entries were checked against: entries from `fromEpoch` on
 * lie on the chain of (`anchor`, `anchorEpoch`), so a later reveal under the same certificate
 * chain may be checked against the last of them instead of the anchor.
 */
struct BeaconRevealChain {
  std::string anchor;
  uint64_t anchorEpoch{0};
  uint64_t fromEpoch{0};
};

/**
 * Chain subsystem bundle passed to transaction handlers.
 * Chain owns a single TxContext member; handlers take TxContext & or
 * const TxContext & depending on whether they may mutate chain state.
 */
struct TxContext {
  Crypto crypto;
  consensus::SlotCommittee consensus;
  Ledger ledger;
  AccountBuffer bank;
  std::optional<BlockChainConfig> optChainConfig{std::nullopt};
  /** Accepted `T_CONFIG` not yet in force; Chain activates it at its epoch. */
  std::optional<PendingChainConfig> pendingChainConfig{std::nullopt};
  /** Recovery set + beacon certificate, set by the genesis record (beacon-authority). */
  std::optional<ChainAuthority> optAuthority{std::nullopt};
  /** Set by Chain at each epoch's first block; bounds issuance per epoch. */
  std::optional<IssuanceBaseline> issuanceBaseline{std::nullopt};
  Checkpoint checkpoint{};
  /**
   * The beacon's seed reveals by the epoch they are for (T_BEACON_SEED, recorded during the epoch
   * before). Chain keeps the last few epochs.
   */
  std::map<uint64_t, std::string> beaconReveals;
  std::optional<BeaconRevealChain> beaconRevealChain{std::nullopt};
  /** While an importing genesis's span is open (blocks 1..k); none otherwise. */
  std::optional<ImportProgress> importProgress{std::nullopt};
  std::optional<FnAccountMetaForRecord> fnAccountMetaForRecord{std::nullopt};
  std::optional<chain_tx::FnIdempotencyKeyForRecord> fnIdempotencyKeyForRecord{std::nullopt};
  /** What the idempotency scan keeps of each block (read and decoded once; lr8). */
  std::shared_ptr<chain_tx::IdempotencyScanCache> idempotencyScanCache{
      std::make_shared<chain_tx::IdempotencyScanCache>()};
  std::optional<chain_tx::FnBillableCustomMetaSizeForFee> fnBillableCustomMetaSizeForFee{std::nullopt};
  /** The programs this node can run (projects/programs); the network's config says which are on. */
  const program::Registry* programs{&program::Registry::builtIn()};
};

/** Scratch-buffer / mempool path after signature validation. */
struct BufferApplyContext {
  const TxContext& ctx;
  uint64_t blockId{0};
  uint64_t effectiveSlot{0};
  chain_block::BlockAdmissionMode admissionMode{chain_block::BlockAdmissionMode::Full};
  /**
   * Where a handler puts the record's payload as a block must carry it, when that is more than its
   * signer sent: a T_PROGRAM_CALL's outcome and effects, which this draft computed (PG007). Left
   * alone by every other record; null when the caller keeps the record as it is.
   */
  std::string* completedData{nullptr};
  /** The record being applied, its signatures checked (RecordHandler sets it). */
  const Ledger::Record* record{nullptr};
};

/** Committed-chain (block replay) path after signature validation. */
struct BlockApplyContext {
  TxContext& ctx;
  uint64_t blockId{0};
  uint64_t blockSlot{0};
  uint64_t slotLeaderId{0};
  chain_block::BlockAdmissionMode admissionMode{chain_block::BlockAdmissionMode::Full};
  /** The record being applied, its signatures checked (RecordHandler sets it). */
  const Ledger::Record* record{nullptr};
};

} // namespace pp::ledger

#endif
