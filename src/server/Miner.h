#ifndef PP_LEDGER_MINER_H
#define PP_LEDGER_MINER_H

#include "server/FollowerCore.h"

#include <cstdint>
#include <memory>
#include <queue>
#include <optional>
#include <string>
#include <vector>

namespace pp::ledger {

/**
 * Miner - Block Producer
 *
 * Responsibilities:
 * - Produce blocks when selected as slot leader
 * - Maintain local blockchain and ledger state
 * - Process transactions and include them in blocks
 * - Sync with network to get latest blocks
 * - Reinitialize from checkpoints when needed
 * - Validate incoming blocks from other miners
 *
 * Design:
 * - Miners are the primary block producers in the network
 * - Multiple miners compete via SlotCommittee (top‑N, equal-weight lottery)
 * - Can sync from checkpoints to reduce initial sync time
 * - Maintains transaction pool for pending transactions
 * - Uses SlotCommittee consensus for slot leader selection
 */
class Miner : public FollowerCore {
public:
  struct InitConfig {
    std::string workDir;
    int64_t timeOffsetMs{0};
    uint64_t minerId{0};
    uint64_t startingBlockId{0};
    std::vector<std::string> privateKeys; // hex-encoded private keys (multiple signatures)
  };

  Miner();
  ~Miner() override = default;

  // ----------------- accessors -------------------------------------
  bool isSlotLeader() const;
  /** True if this miner is slot leader for the given slot. */
  bool isSlotLeaderForSlot(uint64_t slot) const;
  /** True when chain config is ready (from T_GENESIS or T_CONFIG). */
  bool isConfigReady() const;
  Roe<uint64_t> getSlotLeaderId() const;
  Roe<uint64_t> getSlotLeaderIdForSlot(uint64_t slot) const;
  /** Epoch of the tip block (0 before any block). */
  uint64_t getTipEpoch() const;

  uint64_t getStake() const;
  /**
   * The keys this miner signs with now (WIRE_SCHEMA § Miner producer keys): its blocks, its sign-in and
   * the records it signs as slot leader. The held key of the producer key its account has in force,
   * else every held key (the account's own). An error when the account has a producer key this miner
   * does not hold: it cannot sign for it.
   */
  Roe<std::vector<std::string>> signingKeys() const;
  /**
   * The keys of `privateKeys` (their public keys `publicKeys`, in order) a miner signs with for an
   * account whose miner state is `state` (none known: every held key).
   */
  static Roe<std::vector<std::string>> selectSigningKeys(const std::vector<std::string>& privateKeys,
                                                         const std::vector<std::string>& publicKeys,
                                                         const Client::MinerState* state, uint64_t minerId);
  /** True once init() has run (the chain is mounted). */
  bool isInitialized() const { return !config_.privateKeys.empty(); }
  size_t getPendingTransactionCount() const;
  /** Slot this miner collects for / seals now (the previous slot inside its delivery window). */
  uint64_t getProductionSlot() const;
  /** Milliseconds until `slot` ends (negative once it has ended). */
  int64_t msUntilSlotEnd(uint64_t slot) const;
  /** Consensus (beacon) time in seconds. */
  int64_t getConsensusTimestamp() const;
  /** Start time of the given slot (consensus timestamp in seconds). */
  int64_t getSlotStartTime(uint64_t slot) const;

  // ----------------- methods -------------------------------------
  Roe<void> init(const InitConfig& config);

  Roe<void> addTransaction(const Ledger::Record& record);
  /** FollowerCore::addBlock; the tip moved, so this slot's leader state is rebuilt. */
  Roe<void> addBlock(const Ledger::ChainNode& block) override;

  Roe<bool> produceBlock(Ledger::ChainNode& block);
  void markBlockProduction(const Ledger::ChainNode& block);
  /**
   * Drop a produced block that will not be committed (e.g. broadcast failed):
   * roll back the tip seal and return its pool transactions to the pending set.
   */
  void abandonBlock(const Ledger::ChainNode& block);

private:
  struct Config {
    uint64_t minerId{0};
    uint64_t startingBlockId{0};
    uint64_t tokenId{AccountBuffer::ID_GENESIS};
    std::vector<std::string> privateKeys; // hex-encoded (multiple signatures)
    std::vector<std::string> publicKeys;  // of privateKeys, in order (to find the producer key's)
  };

  /** Per-slot leader state built from the tip; reset whenever the tip moves. */
  /** What a block may still take (B034, B035): records and bytes. */
  struct BlockBudget {
    uint64_t recordsLeft{0};
    uint64_t bytesLeft{0};

    /** Takes `record` if it fits. */
    bool take(const Ledger::Record& record);
  };

  struct SlotCache {
    bool ready{false};
    uint64_t slot{0};
    bool isLeader{false};
    /** Records the leader adds itself, rebuilt every slot: renewals, then a certificate due (bp3). */
    std::vector<Ledger::Record> leaderRecords;
    /** What the block may still take after the leader's records. */
    BlockBudget budget;
    /** Due renewals did not all fit: the block holds renewals only (and a certificate due). */
    bool renewalsWait{false};
    /** The budget already holds a place for the pending beacon seed reveal (taken before renewals). */
    bool seedRevealReserved{false};
  };
  /** The seal found the block larger than maxBlockBytes (the leader's estimate was short). */
  constexpr static const int32_t E_BLOCK_TOO_LARGE = 31;

  /** Transactions for the next block and count of pending included (for trimmed). */
  struct BlockTxSet {
    std::vector<Ledger::Record> records;
    size_t nPendingIncluded{0};
  };

  BlockTxSet getBlockTransactionSet() const;

  /**
   * Local UX gate only: whether this leader should attempt Assemble/seal now.
   * Admission (seal checkBlockBodyPolicy) still enforces empty-heartbeat rules.
   * On success with empty body, tipSlotOut is the tip slot used for the lag check.
   */
  Roe<bool> shouldAttemptProduction(uint64_t slot, uint64_t& tipSlotOut) const;

  Roe<void> initSlotCache(uint64_t slot);
  Roe<Ledger::ChainNode> createBlock(uint64_t slot, const std::vector<Ledger::Record>& records);

  Config config_;
  AccountBuffer bufferBank_;
  std::vector<Ledger::Record> pendingTxes_;

  uint64_t lastProducedBlockId_{0};
  // slot last produced block in (at most one per slot)
  uint64_t lastProducedSlot_{0};
  SlotCache slotCache_; // Cache data for block production
  /** Why the last slot this miner led was not sealed (logged once per reason). */
  std::string sealNotReadyReason_;
};

} // namespace pp::ledger

#endif // PP_LEDGER_MINER_H
