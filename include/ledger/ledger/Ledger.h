#pragma once

#include "ledger/ledger/VolumeStore.h"
#include "ledger/common/Meta.h"
#include "common/Module.h"
#include "common/ResultOrError.hpp"
#include "ledger/common/Utilities.h"

#include <atomic>
#include <vector>
#include <chrono>
#include <cstdint>
#include <string>
#include <memory>
#include <optional>
#include <variant>

namespace pp::ledger {

class Ledger : public Module {
public:
  constexpr static uint16_t T_DEFAULT = 0;
  constexpr static uint16_t T_GENESIS = 1;     // Genesis account to initialize the system
  constexpr static uint16_t T_NEW_USER = 2;    // Any account to fund initialize a new user
  constexpr static uint16_t T_CONFIG = 3;      // Genesis account to update the system config
  constexpr static uint16_t T_USER_UPDATE = 4; // User accounts to update their account info
  constexpr static uint16_t T_RENEWAL = 5;     // Miner to renew user/genesis account with latest account info
  constexpr static uint16_t T_END_USER = 6;    // Miner to terminate user account due to insufficient fee.

  // The registrar gives an issued account its domain (projects/domains).
  constexpr static uint16_t T_DOMAIN_ASSIGN = 7;
  // Reserved for name-directory / attachment (docs/product/NAME_DIRECTORY.md); not
  // installed in RecordHandler yet — do not reuse these ids.
  constexpr static uint16_t T_DOMAIN_RENEW = 8;
  constexpr static uint16_t T_DOMAIN_RELEASE = 9;
  constexpr static uint16_t T_NAME_CLAIM = 10;
  constexpr static uint16_t T_NAME_RENEW = 11;
  constexpr static uint16_t T_NAME_RELEASE = 12;
  constexpr static uint16_t T_ATTACH_UPSERT_SLOT = 13;
  constexpr static uint16_t T_ATTACH_DELETE_SLOT = 14;
  constexpr static uint16_t T_ATTACH_REPLACE_ALL = 15;
  // Miner registration (docs/contracts/WIRE_SCHEMA.md § Miner registration and liveness).
  constexpr static uint16_t T_MINER_REGISTER = 16;     // Account opts in as a miner (fee, min stake)
  constexpr static uint16_t T_MINER_REVOKE = 17;       // Account opts out
  constexpr static uint16_t T_BEACON_CERT = 18;        // Admin set certifies the next beacon generation
  constexpr static uint16_t T_RECOVERY = 19;           // Recovery set announces a new admin set
  constexpr static uint16_t T_IMPORT = 20;             // Re-genesis: one account of the predecessor network
  constexpr static uint16_t T_ACCOUNT_RECOVERY = 21;   // An account's recovery set announces its next keys
  constexpr static uint16_t T_BEACON_SEED = 22;        // The beacon reveals its seed for the next epoch
  constexpr static uint16_t T_MINER_PRODUCER_KEY = 23; // Account certifies (or clears) its miner producer key
  // Programs (projects/programs): refused until a network switches a program on.
  constexpr static uint16_t T_PROGRAM_CREATE = 24; // An account creates an account that runs a program
  constexpr static uint16_t T_PROGRAM_CALL = 25;   // An account calls a program account's method

  struct TxCommon {
    uint64_t fee{0};  // Transaction fee, always in native token, always goes to system fee account
    std::string meta; // Transaction metadata

    template <typename Archive>
    void serialize(Archive& ar) {
      ar & fee & meta;
    }

    pp::ledger::Meta ltsToMeta() const;
  };

  /** Optional client-provided idempotency + validation window fields for user-submitted tx types. */
  struct TxIdempotencyWindow {
    uint64_t idempotentId{0};   // Client-chosen unique id to prevent duplicates; 0 = disabled
    int64_t validationTsMin{0}; // Validation window start (Unix seconds)
    int64_t validationTsMax{0}; // Validation window end (Unix seconds)

    template <typename Archive>
    void serialize(Archive& ar) {
      ar & idempotentId & validationTsMin & validationTsMax;
    }

    pp::ledger::Meta ltsToMeta() const;
  };

  struct TxDefault : TxCommon, TxIdempotencyWindow {
    uint64_t tokenId{0};      // Token ID (0 = native token)
    uint64_t fromWalletId{0}; // Source wallet ID
    uint64_t toWalletId{0};   // Destination wallet ID
    uint64_t amount{0};       // Transfer amount

    template <typename Archive>
    void serialize(Archive& ar) {
      ar & tokenId & fromWalletId & toWalletId & amount & fee & meta & idempotentId & validationTsMin & validationTsMax;
    }

    pp::ledger::Meta ltsToMeta() const;
  };
  struct TxGenesis : TxCommon {
    template <typename Archive>
    void serialize(Archive& ar) {
      ar & fee & meta;
    }

    pp::ledger::Meta ltsToMeta() const;
  };
  struct TxNewUser : TxCommon, TxIdempotencyWindow {
    uint64_t fromWalletId{0}; // Source wallet ID
    uint64_t toWalletId{0};   // Destination wallet ID
    uint64_t amount{0};       // Initial funding amount (in genesis/native token)

    template <typename Archive>
    void serialize(Archive& ar) {
      ar & fromWalletId & toWalletId & amount & fee & meta & idempotentId & validationTsMin & validationTsMax;
    }

    pp::ledger::Meta ltsToMeta() const;
  };
  struct TxConfig : TxCommon, TxIdempotencyWindow {
    template <typename Archive>
    void serialize(Archive& ar) {
      ar & fee & meta & idempotentId & validationTsMin & validationTsMax;
    }

    pp::ledger::Meta ltsToMeta() const;
  };
  struct TxUserUpdate : TxCommon, TxIdempotencyWindow {
    uint64_t walletId{0}; // Wallet ID being updated

    template <typename Archive>
    void serialize(Archive& ar) {
      ar & walletId & fee & meta & idempotentId & validationTsMin & validationTsMax;
    }

    pp::ledger::Meta ltsToMeta() const;
  };
  struct TxRenewal : TxCommon {
    uint64_t walletId{0}; // Wallet ID being renewed

    template <typename Archive>
    void serialize(Archive& ar) {
      ar & walletId & fee & meta;
    }

    pp::ledger::Meta ltsToMeta() const;
  };
  struct TxEndUser : TxCommon {
    uint64_t walletId{0}; // Wallet ID being ended

    template <typename Archive>
    void serialize(Archive& ar) {
      ar & walletId & fee & meta;
    }

    pp::ledger::Meta ltsToMeta() const;
  };

  /** T_MINER_REGISTER / T_MINER_REVOKE: signed by the account itself; no account meta. */
  struct TxMiner : TxCommon, TxIdempotencyWindow {
    uint64_t walletId{0}; // Account registering / revoking

    template <typename Archive>
    void serialize(Archive& ar) {
      ar & walletId & fee & meta & idempotentId & validationTsMin & validationTsMax;
    }

    pp::ledger::Meta ltsToMeta() const;
  };
  struct TxMinerRegister : TxMiner {};
  struct TxMinerRevoke : TxMiner {};
  /**
   * T_MINER_PRODUCER_KEY: the account certifies `producerKey` (a public key of its key type) as the
   * key its blocks, sign-ins and leader-signed records are signed with; empty clears it (its own keys
   * sign again). Signed by the account itself; meta-size fee.
   */
  struct TxMinerProducerKey : TxMiner {
    std::string producerKey;

    template <typename Archive>
    void serialize(Archive& ar) {
      ar & walletId & fee & meta & idempotentId & validationTsMin & validationTsMax & producerKey;
    }

    pp::ledger::Meta ltsToMeta() const;
  };

  /**
   * T_BEACON_CERT: the next beacon certificate (beacon-authority ba2), signed by the genesis
   * (admin) account like T_CONFIG. `meta` is the serialized certificate (chain layer). Fee 0.
   */
  struct TxBeaconCert : TxCommon, TxIdempotencyWindow {
    template <typename Archive>
    void serialize(Archive& ar) {
      ar & fee & meta & idempotentId & validationTsMin & validationTsMax;
    }

    pp::ledger::Meta ltsToMeta() const;
  };

  /**
   * T_RECOVERY: a recovery announcement (beacon-authority ba7), signed by the recovery set in the
   * chain authority — not by an account. `meta` is the serialized announcement (chain layer). Fee 0.
   */
  struct TxRecovery : TxCommon, TxIdempotencyWindow {
    template <typename Archive>
    void serialize(Archive& ar) {
      ar & fee & meta & idempotentId & validationTsMin & validationTsMax;
    }

    pp::ledger::Meta ltsToMeta() const;
  };

  /**
   * T_IMPORT: one account of the network a re-genesis comes from (beacon-authority B032), in an
   * import block after an importing genesis. Unsigned: the predecessor's state root authenticates
   * it. `meta` is the account as the old chain held it (chain layer: StateSnapshot::Account). Fee 0.
   */
  struct TxImport : TxCommon {
    uint64_t walletId{0};

    template <typename Archive>
    void serialize(Archive& ar) {
      ar & walletId & fee & meta;
    }

    pp::ledger::Meta ltsToMeta() const;
  };

  /**
   * T_ACCOUNT_RECOVERY (projects/account-recovery): account `walletId`'s recovery set acts on it
   * (`meta`: an AccountRecoveryAction) — announces its next keys (the account frozen until they take
   * over), withdraws that, or changes itself. Signed by the recovery set; the fee from the account.
   */
  struct TxAccountRecovery : TxCommon, TxIdempotencyWindow {
    uint64_t walletId{0};

    template <typename Archive>
    void serialize(Archive& ar) {
      ar & walletId & fee & meta & idempotentId & validationTsMin & validationTsMax;
    }

    pp::ledger::Meta ltsToMeta() const;
  };

  /**
   * T_BEACON_SEED: the beacon's hash-chain reveal for `epoch`, published during epoch `epoch` - 1 and
   * signed by the beacon key (chain layer checks it against the certificate's anchor). No fee.
   */
  struct TxBeaconSeed {
    uint64_t epoch{0};
    std::string reveal; // 32 raw bytes

    template <typename Archive>
    void serialize(Archive& ar) {
      ar & epoch & reveal;
    }

    pp::ledger::Meta ltsToMeta() const;
  };

  /**
   * T_DOMAIN_ASSIGN (projects/domains): the registrar gives issued account `walletId` the domain
   * `domain` (4–7 letters, never given before). Signed by the registrar; the fee from the registrar.
   */
  struct TxDomainAssign : TxCommon, TxIdempotencyWindow {
    uint64_t walletId{0};
    std::string domain;

    template <typename Archive>
    void serialize(Archive& ar) {
      ar & walletId & domain & fee & meta & idempotentId & validationTsMin & validationTsMax;
    }

    pp::ledger::Meta ltsToMeta() const;
  };

  /**
   * T_PROGRAM_CREATE (projects/programs DESIGN § 4): the signer `fromWalletId` creates account
   * `toWalletId` (a user id of its choice, as T_NEW_USER's), which runs `program` under the terms in
   * `meta`. The signer pays `amount` of the native token into it, `held` of that held for others, and
   * the fee: the size fee on the account's attachment with its state at `capacity`, plus the
   * new-account fee. The account starts with no state.
   */
  struct TxProgramCreate : TxCommon, TxIdempotencyWindow {
    uint64_t fromWalletId{0};
    uint64_t toWalletId{0};
    uint64_t program{0};
    uint64_t onEnd{0};    // The account its balances go to if it ends (the recycle account by default)
    uint64_t capacity{0}; // The most bytes its state may take; its rent is charged as if it did
    uint64_t amount{0};
    uint64_t held{0};

    template <typename Archive>
    void serialize(Archive& ar) {
      ar & fromWalletId & toWalletId & program & onEnd & capacity & amount & held & fee & meta & idempotentId &
          validationTsMin & validationTsMax;
    }

    pp::ledger::Meta ltsToMeta() const;
  };

  /**
   * What a T_PROGRAM_CALL did, beside its fee (projects/programs PG007): per account touched, by
   * ascending id, each part only when the call changed it. Full admission recomputes these bytes and
   * refuses a record that differs; a node warming up applies them to the accounts it holds.
   */
  struct ProgramEffects {
    /** `bytes` written at `offset` of storage value `key` (PG015). */
    struct Write {
      std::string key;
      uint64_t offset{0};
      std::string bytes;

      bool operator==(const Write& other) const = default;

      template <typename Archive>
      void serialize(Archive& ar) {
        ar & key & offset & bytes;
      }
    };

    struct Account {
      constexpr static uint8_t F_CREATED = 1;
      constexpr static uint8_t F_DELTAS = 2;
      constexpr static uint8_t F_HELD = 4;
      constexpr static uint8_t F_WRITES = 8;
      constexpr static uint8_t F_PLEDGED_TO = 16;
      constexpr static uint8_t F_PLEDGES = 32;

      uint64_t id{0};
      /** The account's whole first record (a UserAccount, no balances), when the call created it. */
      std::string created;
      /** Token id → what the call added to the account's balance (never 0). */
      std::map<uint64_t, int64_t> deltas;
      /** A program account's `held` after the call. */
      std::optional<uint64_t> held;
      /** A program account's storage writes, in the order the call made them. */
      std::vector<Write> writes;
      /** An ordinary account's `pledgedTo` after the call. */
      std::optional<uint64_t> pledgedTo;
      /** A program account's `pledges` after the call. */
      std::optional<std::vector<uint64_t>> pledges;

      bool operator==(const Account& other) const = default;
      /** The parts present; an unknown bit, or a part named and empty, does not read back as written. */
      uint8_t flags() const {
        return static_cast<uint8_t>((created.empty() ? 0 : F_CREATED) | (deltas.empty() ? 0 : F_DELTAS) |
                                    (held ? F_HELD : 0) | (writes.empty() ? 0 : F_WRITES) |
                                    (pledgedTo ? F_PLEDGED_TO : 0) | (pledges ? F_PLEDGES : 0));
      }

      template <typename Archive>
      void serialize(Archive& ar) {
        uint8_t parts = flags(); // written as computed; read from the record
        ar & id & parts;
        if (parts & F_CREATED) {
          ar & created;
        }
        if (parts & F_DELTAS) {
          ar & deltas;
        }
        if (parts & F_HELD) {
          uint64_t value = held.value_or(0);
          ar & value;
          held = value;
        }
        if (parts & F_WRITES) {
          ar & writes;
        }
        if (parts & F_PLEDGED_TO) {
          uint64_t value = pledgedTo.value_or(0);
          ar & value;
          pledgedTo = value;
        }
        if (parts & F_PLEDGES) {
          std::vector<uint64_t> value = pledges.value_or(std::vector<uint64_t>{});
          ar & value;
          pledges = std::move(value);
        }
      }
    };

    std::vector<Account> accounts;

    bool operator==(const ProgramEffects& other) const = default;

    template <typename Archive>
    void serialize(Archive& ar) {
      ar & accounts;
    }

    pp::ledger::Meta ltsToMeta() const;
  };

  /**
   * T_PROGRAM_CALL (projects/programs DESIGN § 4): the signer `fromWalletId` calls `method` of program
   * account `toWalletId` with the arguments in `meta`, paying `amount` of the native token into it
   * first. `newAccountIds` are the ids of the accounts the call creates, in the order it creates them
   * (the signer's choice, as T_NEW_USER's). The signer signs all of that and the fee
   * (`asSigned`); the slot leader that includes the call fills in `outcome` and `effects`.
   */
  struct TxProgramCall : TxCommon, TxIdempotencyWindow {
    constexpr static uint8_t OUTCOME_NONE = 0; // As signed: not run yet
    constexpr static uint8_t OUTCOME_OK = 1;   // Ran; `effects` is what it did

    uint64_t fromWalletId{0};
    uint64_t toWalletId{0};
    uint16_t method{0};
    uint64_t amount{0};
    std::vector<uint64_t> newAccountIds;
    uint8_t outcome{OUTCOME_NONE};
    std::string effects; // Packed ProgramEffects

    template <typename Archive>
    void serialize(Archive& ar) {
      ar & fromWalletId & toWalletId & method & amount & newAccountIds & fee & meta & idempotentId & validationTsMin &
          validationTsMax & outcome & effects;
    }

    /** The call as its signer signs it: no outcome, no effects. */
    TxProgramCall asSigned() const {
      TxProgramCall call = *this;
      call.outcome = OUTCOME_NONE;
      call.effects.clear();
      return call;
    }

    pp::ledger::Meta ltsToMeta() const;
  };

  /**
   * In-memory typed transaction payload for centralized dispatch. Variant order is not the
   * record type id (16..21 follow 0..6, then 7, then 22 to 25; 8..15 are reserved): use typeOf().
   */
  using TypedTx = std::variant<TxDefault, TxGenesis, TxNewUser, TxConfig, TxUserUpdate, TxRenewal, TxEndUser,
                               TxMinerRegister, TxMinerRevoke, TxBeaconCert, TxRecovery, TxImport, TxAccountRecovery,
                               TxDomainAssign, TxBeaconSeed, TxMinerProducerKey, TxProgramCreate, TxProgramCall>;
  /** Record type id (T_*) of a typed transaction. */
  static uint16_t typeOf(const TypedTx& tx);

  struct Error : RoeErrorBase {
    using RoeErrorBase::RoeErrorBase;
  };
  /**
   * mount() found blocks of a format this build does not read (Block::CURRENT_VERSION). It
   * refuses before reading further and leaves the files as they are: blocks are not migrated, a
   * network moves to a new format only by a new genesis (docs/ops/RELEASE.md § Formats by library
   * version).
   */
  constexpr static int32_t E_BLOCK_FORMAT = 1;

  template <typename T>
  using Roe = ResultOrError<T, Error>;

  struct Record {
    uint16_t type{T_DEFAULT};
    std::string data; // Packed typed transaction payload (binaryPack(TxX))
    std::vector<std::string> signatures;

    template <typename Archive>
    void serialize(Archive& ar) {
      ar & type & data & signatures;
    }

    /**
     * Canonical message signed by account keys:
     * binaryPack(type, networkId, data). Binds signatures to tx type and chain.
     */
    static std::string makeSigningMessage(uint16_t type, const std::string& networkId, const std::string& payload);

    /**
     * makeSigningMessage(type, networkId, data) — for a T_PROGRAM_CALL, over the call as signed
     * (`TxProgramCall::asSigned`): its outcome and effects are the including leader's to fill.
     */
    std::string signingMessage(const std::string& networkId) const;

    /** Decode this Record's packed payload into TypedTx. */
    Roe<TypedTx> decode() const;

    pp::ledger::Meta ltsToMeta() const;
  };

  /** A member of an epoch's committee: a stakeholder and its stake (consensus::Stakeholder). */
  struct CommitteeMember {
    uint64_t id{0};
    uint64_t stake{0};

    bool operator==(const CommitteeMember& other) const { return id == other.id && stake == other.stake; }
    template <typename Archive>
    void serialize(Archive& ar) {
      ar & id & stake;
    }
  };

  /**
   * Block data structure (without hash).
   *
   * Header fields are committed by the block hash (see headerToString).
   * Body: `records` committed via `txRoot`, `committee` via `stakeSnapshotHash`.
   */
  struct Block {
    // 7: state roots commit to account attachments (account leaf v2, beacon-authority B031).
    // 8: finalAt (projects/finality FN007).
    // 9: producerSignatures (the slot leader signs its block).
    // 10: miner producer keys (account leaf v3: the miner state carries the producer key).
    // 11: programs (account leaf v4: the wallet carries `pledgedTo`; T_END_USER names where the
    //     balances go; types 24 and 25).
    static constexpr uint16_t CURRENT_VERSION = 11;

    // --- Header (hashed) ---
    uint64_t index{0};
    int64_t timestamp{0};
    /** Raw 32-byte SHA-256 previous block hash (zeros at genesis). */
    std::string previousHash;
    uint64_t slot{0};
    uint64_t slotLeader{0};
    /** Epoch containing `slot` (must match consensus epoch-from-slot). */
    uint64_t epoch{0};
    /** Cumulative count of transactions in all previous blocks (block 0 has 0). */
    uint64_t txIndex{0};
    /** Raw 32-byte SHA-256 commitment to `records`. */
    std::string txRoot;
    /** Raw 32-byte SHA-256 commitment to post-block account state. */
    std::string stateRoot;
    /**
     * Raw 32-byte commitment to the stakeholder set used for leader election
     * in this epoch (see chain_block::calculateStakeSnapshotHash).
     */
    std::string stakeSnapshotHash;
    /**
     * Raw 32-byte epoch lottery seed for this block's epoch (SlotCommittee v2).
     * Epoch-stable; derived at epoch boundary — see docs/contracts/WIRE_SCHEMA.md.
     */
    std::string epochSeed;
    /**
     * Unix seconds from which this block and every block below it are final (projects/finality
     * FN007): the later of the block below's and this block's slot start plus the finalitySeconds
     * in force at its epoch. Set at seal, checked with stateRoot.
     */
    int64_t finalAt{0};

    // --- Body (not hashed directly) ---
    /** Committed via txRoot. */
    std::vector<Record> records;
    /**
     * In the first block of an epoch: the committee the epoch elects leaders from, sorted by id —
     * the preimage of stakeSnapshotHash. Empty in every other block. A node that holds only part
     * of the accounts (warming up from a checkpoint) takes the epoch's leaders from it.
     */
    std::vector<CommitteeMember> committee;
    /**
     * The slot leader's signatures over producerSigningMessage(networkId, block hash): only the account
     * elected for the slot produces its block. By its producer key (one signature) when it certified
     * one, else by its account's keys, as held before the block. Not hashed (they sign the hash). Empty
     * in blocks with no producer (genesis, import blocks).
     */
    std::vector<std::string> producerSignatures;

    template <typename Archive>
    void serialize(Archive& ar) {
      ar & index & timestamp & previousHash & slot & slotLeader & epoch & txIndex & txRoot & stateRoot &
          stakeSnapshotHash & epochSeed & finalAt & records & committee & producerSignatures;
    }

    /** Domain-separated bytes the slot leader signs: the network and the block's hash. */
    static std::string producerSigningMessage(const std::string& networkId, const std::string& blockHash);
    /**
     * What maxBlockBytes bounds: the block's bytes but its producer's signatures, which come after
     * the seal (at most one per key of the leader's account, checked with them).
     */
    uint64_t boundedBytes() const;

    /** Binary LTS of header fields only (used for block hash). */
    std::string headerToString() const;
    /** Full block LTS for disk / RawBlock (header + body). */
    std::string ltsToString() const;
    bool ltsFromString(const std::string& str);
    pp::ledger::Meta ltsToMeta() const;
  };

  /**
   * ChainNode data structure (Block + hash)
   * Simple struct for in-memory representation
   */
  struct ChainNode {
    Block block;
    /** Raw 32-byte SHA-256 of block.headerToString(). */
    std::string hash;

    /**
     * Serialize to binary (same format as stored on disk).
     * For network transport, hex-encode the result.
     */
    std::string ltsToString() const;

    /**
     * Deserialize from binary string.
     * @param str Output of ltsToString() (or hex-decode of wire format).
     * @return true if successful
     */
    bool ltsFromString(const std::string& str);

    pp::ledger::Meta ltsToMeta() const;
  };

  Ledger();
  ~Ledger() override = default;

  struct InitConfig {
    std::string workDir;
    uint64_t startingBlockId{0};
  };

  /**
   * When appended blocks are committed (made durable; see DirStore::commit): once this many are
   * uncommitted, or the oldest has waited this long, the append that reaches it commits. A crash
   * loses only uncommitted blocks — a relay or miner syncs them again; the beacon, which signs
   * what it commits, commits every block (everyBlock()).
   */
  struct CommitPolicy {
    uint64_t maxUncommittedBlocks{1000};
    std::chrono::milliseconds maxUncommittedAge{5000};

    static CommitPolicy everyBlock() { return CommitPolicy{1, std::chrono::milliseconds(0)}; }
  };

  uint64_t getNextBlockId() const;
  /**
   * Changes whenever blocks already held may differ from before (init, mount, rewindTo), so a cache
   * of what blocks hold can tell it must start over. Appending does not change it.
   */
  uint64_t getRevision() const { return revision_; }
  /** readBlock calls so far (what a scan costs; tests hold replay to a linear count). */
  uint64_t getBlockReadCount() const { return blockReads_; }
  /** First valid block ID (same as startingBlockId from init/mount). No blocks when getNextBlockId() <= getStartingBlockId(). */
  uint64_t getStartingBlockId() const;

  Roe<void> init(const InitConfig& config);
  Roe<void> mount(const std::string& workDir);
  /** Append `block`; it is committed when the commit policy says so (commit()). */
  Roe<void> addBlock(const ChainNode& block);
  /** Commit every block appended so far: it survives a crash or a power loss. */
  Roe<void> commit();
  /**
   * Drop every block from `nextBlockId` on (beacon-authority bp1: a rewind to a certificate's
   * cutover), durably, with the checkpoints among them. `nextBlockId` must not be below the
   * ledger's first block.
   */
  Roe<void> rewindTo(uint64_t nextBlockId);
  void setCommitPolicy(const CommitPolicy& policy) { commitPolicy_ = policy; }
  Roe<void> updateCheckpoints(const std::vector<uint64_t>& blockIds);
  Roe<ChainNode> readBlock(uint64_t blockId) const;
  Roe<ChainNode> readLastBlock() const;
  /** Smallest blockId such that block.timestamp >= timestamp (O(log n) block reads). */
  Roe<ChainNode> findBlockByTimestamp(int64_t timestamp) const;
  uint64_t countSizeFromBlockId(uint64_t blockId) const;

private:
  /**
   * RawBlock data structure for file storage
   * Stores block as serialized string to be version-agnostic
   */
  struct RawBlock {
    std::string data; // Serialized Block data (from Block::ltsToString())
    std::string hash;

    template <typename Archive>
    void serialize(Archive& ar) {
      ar & data & hash;
    }
  };

  /**
   * Index file header structure - minimal header
   */
  struct IndexFileHeader {
    static constexpr uint32_t MAGIC = 0x504C4C44; // "PLLD" (PP Ledger Ledger Data)
    static constexpr uint16_t CURRENT_VERSION = 1;

    uint32_t magic{MAGIC};
    uint16_t version{CURRENT_VERSION};

    IndexFileHeader() = default;

    template <typename Archive>
    void serialize(Archive& ar) {
      ar & magic & version;
    }
  };

  /**
   * Metadata structure - holds ledger metadata
   */
  struct Meta {
    uint64_t startingBlockId{0};
    std::vector<uint64_t> checkpointIds;

    Meta() = default;

    template <typename Archive>
    void serialize(Archive& ar) {
      ar & startingBlockId & checkpointIds;
    }
  };

  std::string workDir_;
  std::string volumesDir_;
  std::string indexFilePath_;
  Meta meta_;
  VolumeStore store_;

  CommitPolicy commitPolicy_;
  uint64_t uncommittedBlocks_{0};
  std::chrono::steady_clock::time_point oldestUncommittedAt_{};

  /** Cached latest block for fast readLastBlock/readBlock(lastId) access. */
  mutable std::optional<ChainNode> latestBlockCache_;
  uint64_t revision_{0};
  mutable std::atomic<uint64_t> blockReads_{0};

  bool loadIndex();
  bool saveIndex();
  /** E_BLOCK_FORMAT unless the first stored block is of Block::CURRENT_VERSION. */
  Roe<void> checkBlockFormat() const;
  Roe<void> cleanupData();
};

} // namespace pp::ledger