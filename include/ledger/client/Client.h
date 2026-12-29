#ifndef PP_LEDGER_CLIENT_H
#define PP_LEDGER_CLIENT_H

#include "ledger/client/ILedgerTransport.h"
#include "ledger/client/InProcessLedgerTransport.h"
#include "ledger/network/LedgerAmpRuntime.h"
#include "ledger/network/NetworkTuning.h"
#include "ledger/common/Meta.h"
#include "common/Module.h"
#include "common/ResultOrError.hpp"
#include "ledger/chain/Types.h"
#include "ledger/ledger/Account.h"
#include "ledger/ledger/Ledger.h"
#include "ledger/consensus/Types.hpp"

#include <chrono>
#include <memory>
#include <optional>

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace pp::ledger {

class Client : public Module {
public:
  /** Account state types (src/ledger/Account.h): no network code needed to read or build them. */
  using MinerState = pp::ledger::MinerState;
  using AccountRecovery = pp::ledger::AccountRecovery;
  using Wallet = pp::ledger::Wallet;
  using UserAccount = pp::ledger::UserAccount;

  struct Error : RoeErrorBase {
    using RoeErrorBase::RoeErrorBase;
    /** When the node said when to try again (Response::retryAfterMs); 0: it did not. */
    uint32_t retryAfterMs{0};
    /** A transport error's (isTransportError): how far the request got (maybeSent, timedOut). */
    RequestDelivery delivery{RequestDelivery::NotSent};
  };

  template <typename T>
  using Roe = ResultOrError<T, Error>;

  // Default connection settings
  static constexpr const char* DEFAULT_HOST = "localhost";
  static constexpr const uint16_t DEFAULT_BEACON_PORT = 8517;
  static constexpr const uint16_t DEFAULT_MINER_PORT = 8518;
  static constexpr const uint16_t DEFAULT_RELAY_PORT = 8519;

  // Request types
  static constexpr const uint32_t T_REQ_STATUS = 1;
  static constexpr const uint32_t T_REQ_REGISTER = 2;
  static constexpr const uint32_t T_REQ_MINER_LIST = 3;
  /** Request precise server timestamp in ms since epoch for time calibration. */
  static constexpr const uint32_t T_REQ_CALIBRATION = 4;
  /**
   * A node's health and gauges (NodeHealth). Answered at once, to any peer, from what the server
   * thread last published: never queued, so probes work while the node syncs or is busy.
   */
  static constexpr const uint32_t T_REQ_HEALTH = 5;

  static constexpr const uint32_t T_REQ_BLOCK_GET = 1001;
  static constexpr const uint32_t T_REQ_BLOCK_ADD = 1002;
  /**
   * Downstream → upstream: payload binaryPack(uint64 knownNextBlockId). The
   * upstream replies binaryPack(TipReply) once its nextBlockId passes the known
   * one, or after a hold (NetworkTuning::blockWaitHold) with it unchanged.
   */
  static constexpr const uint32_t T_REQ_BLOCK_WAIT = 1003;
  /**
   * Payload binaryPack(uint64 upToBlockId); reply binaryPack(AuthorityProof): the records that
   * changed the beacon authority from genesis up to that block. Served by nodes holding the chain
   * from genesis (beacon, relays).
   */
  static constexpr const uint32_t T_REQ_AUTHORITY_PROOF = 1004;
  /**
   * Downstream → upstream (beacon-authority ba6): payload Equivocation::ltsToString(). Each node
   * keeps the evidence if it verifies and halts on it; relays and miners pass it on up, so the
   * beacon halts too. Reply: a short text.
   */
  static constexpr const uint32_t T_REQ_EQUIVOCATION_ADD = 1005;
  /**
   * Payload binaryPack(ProducerStatsRequest); reply binaryPack(ProducerStatsResponse): who produced
   * the blocks of a range, the fees in them, and the misses charged to due miners (WIRE_SCHEMA
   * § Producer statistics). At most kMaxProducerStatsBlocks a reply: page with nextBlockId.
   */
  static constexpr const uint32_t T_REQ_PRODUCER_STATS = 1006;
  /** Small enough that one page is a short item on the role thread (blocks are read and decoded). */
  static constexpr const uint64_t kMaxProducerStatsBlocks = 1000;

  static constexpr const uint32_t T_REQ_ACCOUNT_GET = 2001;
  /** The genesis meta in force at the node's tip: config (and any update pending), admin account, authority. */
  static constexpr const uint32_t T_REQ_CONFIG_GET = 2002;
  /**
   * Payload binaryPack(uint64 accountId); reply binaryPack(AccountProof): the account (or its absence)
   * in the state root of the node's tip block, with its Merkle path (WIRE_SCHEMA § Account proofs).
   */
  static constexpr const uint32_t T_REQ_ACCOUNT_PROOF = 2003;
  /**
   * Payload binaryPack(std::string domain); reply binaryPack(DomainProof): the domain's binding (or
   * its absence) in the state root of the node's tip block, with its Merkle path (projects/domains).
   */
  static constexpr const uint32_t T_REQ_DOMAIN_GET = 2101;
  // Reserved for name-directory (docs/product/NAME_DIRECTORY.md); not wired yet.
  static constexpr const uint32_t T_REQ_NAME_GET = 2102;
  static constexpr const uint32_t T_REQ_NAME_GET_BY_WALLET = 2103;

  static constexpr const uint32_t T_REQ_TX_GET_BY_WALLET = 3001;
  static constexpr const uint32_t T_REQ_TX_ADD = 3002;
  static constexpr const uint32_t T_REQ_TX_GET_BY_INDEX = 3003;
  // 3004 retired (TX_FORWARD: miner→miner forward, replaced by TX_PULL).
  /**
   * Slot leader → upstream: payload binaryPack(uint64 slot); reply
   * binaryPack(vector<Ledger::Record>) — pending transactions from the beacon's
   * pool (TxPool). Relays pass it through.
   */
  static constexpr const uint32_t T_REQ_TX_PULL = 3005;
  /**
   * Transfers to one account in final blocks, from a height on (projects/account-watch AW001), or up
   * to the tip with each block's final time (version 2, `throughTip`, AW004): payload
   * binaryPack(TransfersToRequest), reply binaryPack(TransfersToResponse). At most
   * kMaxTransfersToBlocks blocks a reply: page with nextHeight.
   */
  static constexpr const uint32_t T_REQ_TX_TO_ACCOUNT = 3006;
  /** Small enough that one page is a short item on the role thread (blocks are read and decoded). */
  static constexpr const uint64_t kMaxTransfersToBlocks = 1000;

  /** A request type's name for logs and metric labels ("block_get"); "type_<n>" for one unknown. */
  static std::string requestTypeName(uint32_t type);

  // Overload and deadline codes (load-resilience LR006, LR007): sent by nodes in Response.errorCode,
  // seen by clients as their Error code. All mean "the request was not done; the same bytes may be
  // sent again" — after retryAfterMs when given.
  /** The node's queue is full (or it is stopping). */
  static constexpr const uint16_t E_BUSY = 10;
  /** This peer has more requests at the node than it takes from one peer. */
  static constexpr const uint16_t E_RATE_LIMITED = 11;
  /** The beacon's transaction pool (or this payer's share of it) is full. */
  static constexpr const uint16_t E_POOL_FULL = 12;
  /** A relay's upstream did not answer in time: it may have taken the request (resend the same bytes). */
  static constexpr const uint16_t E_UPSTREAM_TIMEOUT = 13;
  /** The request waited past its deadline at the node and was not served. */
  static constexpr const uint16_t E_EXPIRED = 14;
  /** Whether `code` is one of the codes above. */
  static bool isOverloadCode(int32_t code) { return code >= E_BUSY && code <= E_EXPIRED; }
  /**
   * ACCOUNT_GET: the node answered, and its state holds no such account. Not a failure to reach it:
   * a node that did not answer gives a transport or overload code instead.
   */
  static constexpr const uint16_t E_ACCOUNT_NOT_FOUND = 20;
  /**
   * TX_ADD: the chain holds a transaction of this account with the same idempotent id in its window
   * already. The same transaction sent again lands here once it is in a block: it was done, once.
   */
  static constexpr const uint16_t E_DUPLICATE_ID = 21;
  /**
   * TX_ADD: this node never admits these bytes, at any state of the chain: they are unreadable to
   * this node's build, of a type only a leader or a genesis writes, or the record's validity window
   * has ended (by the node's clock). A window ended needs a new record. Unreadable is this build's
   * word: a node of a newer library may read a record an older one cannot, so a record rebuilt alike
   * is refused alike here (rebuilding at once loops); send it to another node, or check the encoding.
   *
   * The node's word, not a proof: decide on what you can check yourself (the window, the encoding).
   * A node of an older library answers E_SERVER_ERROR here.
   */
  static constexpr const uint16_t E_TX_INVALID = 22;
  /**
   * TX_ADD: the node checked the record against the chain's rules at its own state and refused it:
   * the signatures against the signer's keys as the chain holds them, the fee, the funds, the accounts
   * it names, a program's own check. The same bytes are refused again until that state changes (a key
   * change, a deposit, a config update), which may never happen.
   *
   * The node's word at its own tip, not a proof: another node, or this one a block later, may answer
   * otherwise. Decide on what you can check yourself (read the accounts and the config). A node of an
   * older library answers E_SERVER_ERROR here. Not named: a window not open yet, a node stood down or
   * halted, overload (the codes above), a duplicate (E_DUPLICATE_ID).
   */
  static constexpr const uint16_t E_TX_REFUSED = 23;
  /** Whether a node's `code` reaches the caller as itself; any other code is E_SERVER_ERROR. */
  static bool isNamedCode(int32_t code) {
    return isOverloadCode(code) || code == E_ACCOUNT_NOT_FOUND || code == E_DUPLICATE_ID || code == E_TX_INVALID ||
           code == E_TX_REFUSED;
  }

  // Error codes
  static constexpr const uint16_t E_NOT_CONNECTED = 1;
  static constexpr const uint16_t E_INVALID_RESPONSE = 2;
  static constexpr const uint16_t E_SERVER_ERROR = 3;
  static constexpr const uint16_t E_PARSE_ERROR = 4;
  static constexpr const uint16_t E_REQUEST_FAILED = 5;

  // Get human-friendly error message for an error code
  static std::string getErrorMessage(uint16_t errorCode);

  /**
   * Version 2 (load-resilience LR006) adds `deadlineMs`: how long the client waits for the reply.
   * A version 1 request is still read (no deadline).
   */
  struct Request {
    static constexpr const uint32_t VERSION = 2;

    uint32_t version{VERSION};
    uint32_t type{0};
    std::string payload;
    /** Milliseconds the client waits from sending (0: unknown). A node forwards with what remains. */
    uint32_t deadlineMs{0};
    /** Set by the receiving node, not on the wire: the sender's authenticated peer id ("" unknown). */
    std::string from;

    template <typename Archive>
    void serialize(Archive& ar) {
      ar & version & type & payload;
      if (version >= 2) {
        ar & deadlineMs;
      }
    }
  };

  /**
   * The `type` of a packed Request without unpacking its payload (it follows
   * `version`, both big-endian u32). nullopt when the body is too short.
   */
  /**
   * A node's own chain work rather than a client's request (load-resilience LR009): blocks up the
   * tree, pulls for a slot leader, and the sync and state a follower keeps itself current with. On
   * the way to a peer it goes before forwarded client requests and has places they cannot take.
   */
  static bool isChainDuty(uint32_t type) {
    switch (type) {
      case T_REQ_BLOCK_ADD:
      case T_REQ_TX_PULL:
      case T_REQ_BLOCK_GET:
      case T_REQ_BLOCK_WAIT:
      case T_REQ_STATUS:
      case T_REQ_MINER_LIST:
      case T_REQ_AUTHORITY_PROOF:
      case T_REQ_EQUIVOCATION_ADD:
      case T_REQ_CALIBRATION:
        return true;
      default:
        return false;
    }
  }

  /**
   * A packed Request with its deadline cut to `remainingMs` (load-resilience LR006): a request that
   * waited before it was sent (its client's in-flight limit) tells the node what is left, not what
   * it started with — else a relay forwards with time its client no longer has. Bytes that are not
   * exactly a packed Request, a version 1 one, or one with no deadline are returned unchanged.
   */
  static std::string withRemainingDeadline(const std::string& body, uint32_t remainingMs);

  static std::optional<uint32_t> peekRequestType(const std::string& body) {
    if (body.size() < 8) {
      return std::nullopt;
    }
    uint32_t type = 0;
    for (size_t i = 4; i < 8; ++i) {
      type = (type << 8) | static_cast<uint8_t>(body[i]);
    }
    return type;
  }

  /**
   * Version 2 (load-resilience LR007) adds `retryAfterMs`. A version 1 response is still read.
   * `errorCode` 0: `payload` is the reply; else `payload` is the message. Codes on the wire: 1, 3
   * (any error), and those below; a client sees the ones below as its Error code.
   */
  struct Response {
    static constexpr const uint32_t VERSION = 2;
    uint32_t version{VERSION};
    uint16_t errorCode{0};
    std::string payload;
    /** With an overload code: when to try again (milliseconds; 0: none said). */
    uint32_t retryAfterMs{0};

    template <typename Archive>
    void serialize(Archive& ar) {
      ar & version & errorCode & payload;
      if (version >= 2) {
        ar & retryAfterMs;
      }
    }

    bool isError() const { return errorCode != 0; }
  };

  // Response data structures
  /**
   * A registered miner. No network address: miners are reached only through
   * their relays, and transactions reach the leader by TX_PULL.
   */
  struct MinerInfo {
    uint64_t id{0};
    /** Set by the beacon when it records the registration (its clock). */
    int64_t tLastMessage{0};
    /** Signer's clock (Unix seconds) when signed; the beacon refuses stale or replayed records. */
    int64_t issuedAt{0};
    /** issuedAt may differ from the receiving node's clock by at most this much. */
    static constexpr std::chrono::minutes kMaxIssuedSkew{5};
    /**
     * The AMP peer id the miner sends from (its node's identity). Signed: a node trusts only the
     * peer a registration names, never whichever peer delivered it. Not in MINER_LIST.
     */
    std::string peerId;
    /** Miner account's signatures over signingMessage() (as for its transactions). */
    std::vector<std::string> signatures;

    /** Domain-separated bytes the miner signs: network, id, issuedAt, peerId. */
    std::string signingMessage(const std::string& networkId) const;

    Meta ltsToMeta() const;
    Roe<bool> ltsFromMeta(const Meta& meta);
  };

  struct MinerStatus {
    uint64_t minerId{0};
    uint64_t stake{0};
    uint64_t nextBlockId{0};
    uint64_t currentSlot{0};
    uint64_t currentEpoch{0};
    uint64_t pendingTransactions{0};
    uint64_t nStakeholders{0};
    bool isSlotLeader{false};
    /** The chain's network id (what transactions are signed for); the field BeaconState has too. */
    std::string networkId;

    Meta ltsToMeta() const;
    Roe<bool> ltsFromMeta(const Meta& meta);
  };

  /**
   * The beacon's signature over a block it committed (beacon-authority ba3): only the latest is
   * kept and served. One signature authenticates the hash chain below it; `generation` names the
   * beacon certificate whose key signed.
   */
  struct SignedTip {
    constexpr static const uint32_t VERSION = 1;

    std::string networkId;
    uint64_t generation{0};
    uint64_t height{0};    ///< block index
    std::string blockHash; ///< raw block hash
    std::string signature; ///< ML-DSA-65, by the beacon key, over signingMessage()

    /** Domain-separated bytes the beacon signs: network, generation, height, block hash. */
    std::string signingMessage() const;
    /** True when `signature` is `publicKey`'s over signingMessage(). */
    bool verify(const std::string& publicKey) const;

    bool operator==(const SignedTip& other) const {
      return networkId == other.networkId && generation == other.generation && height == other.height &&
             blockHash == other.blockHash && signature == other.signature;
    }

    template <typename Archive>
    void serialize(Archive& ar) {
      ar & networkId & generation & height & blockHash & signature;
    }

    /** Versioned bytes (disk, and the `signedTip` field of STATUS). */
    std::string ltsToString() const;
    bool ltsFromString(const std::string& str);
  };

  /**
   * Equivocation evidence (beacon-authority ba6): two signed tips of one network, generation and
   * height naming different blocks — proof that the generation's beacon key signed twice (stolen,
   * or two hosts running it). Signatures alone may differ for one block (ML-DSA signs with fresh
   * randomness), so only the block hash counts. Stored in canonical order: first.blockHash <
   * second.blockHash.
   */
  struct Equivocation {
    constexpr static const uint32_t VERSION = 1;

    SignedTip first;
    SignedTip second;

    /** Evidence from two tips, or none if they are not one network, generation and height with
     *  different blocks. Signatures are not checked here (verify()). */
    static std::optional<Equivocation> of(const SignedTip& a, const SignedTip& b);
    /** Same shape as of() requires, and both tips signed by `publicKey`. */
    bool verify(const std::string& publicKey) const;

    const std::string& networkId() const { return first.networkId; }
    uint64_t generation() const { return first.generation; }
    uint64_t height() const { return first.height; }

    bool operator==(const Equivocation& other) const { return first == other.first && second == other.second; }

    template <typename Archive>
    void serialize(Archive& ar) {
      ar & first & second;
    }

    /** Versioned bytes (disk, STATUS `equivocation`, EQUIVOCATION_ADD). */
    std::string ltsToString() const;
    bool ltsFromString(const std::string& str);
  };

  /**
   * The beacon's statement of the final block under a tip it signed (projects/finality FN010): the
   * highest block whose `finalAt` is at or before the start of the tip block's slot (FN009's rule),
   * or none yet. Signed by the tip's generation's key with each tip; served beside it as STATUS
   * `signedFinal`. A function of the tip, so one tip has one statement: two that differ in what they
   * name (sameNaming) are a final equivocation, a provable fault of the key. Two with the same fields
   * and other signature bytes are not (ML-DSA signs with fresh randomness).
   */
  struct SignedFinal {
    constexpr static const uint32_t VERSION = 1;

    std::string networkId;
    uint64_t generation{0};
    uint64_t tipHeight{0};
    std::string tipHash; ///< raw, the signed tip's blockHash
    bool hasFinal{false};
    uint64_t finalHeight{0}; ///< with hasFinal
    std::string finalHash;   ///< raw, with hasFinal
    uint64_t finalSlot{0};   ///< with hasFinal
    std::string signature;   ///< ML-DSA-65, by the generation's beacon key, over signingMessage()

    /** Domain-separated bytes the beacon signs: "pp-ledger/signed-final/v1" ‖ pack(each field). */
    std::string signingMessage() const;
    /** True when `signature` is `publicKey`'s over signingMessage(). */
    bool verify(const std::string& publicKey) const;
    /** True when it names exactly `tip`: network, generation, height and hash. */
    bool names(const SignedTip& tip) const;
    /** Same tip and same final block (the signature aside). */
    bool sameNaming(const SignedFinal& other) const;

    bool operator==(const SignedFinal& other) const { return sameNaming(other) && signature == other.signature; }

    template <typename Archive>
    void serialize(Archive& ar) {
      ar & networkId & generation & tipHeight & tipHash & hasFinal & finalHeight & finalHash & finalSlot & signature;
    }

    /**
     * Versioned bytes (disk, and the `signedFinal` field of STATUS). A STATUS reader takes a version it does not
     * know as no statement (BeaconState::ltsFromMeta), so a later version never breaks an older client's STATUS.
     */
    std::string ltsToString() const;
    bool ltsFromString(const std::string& str);
    /** The version the bytes start with; none when they are too short to hold one. */
    static std::optional<uint32_t> versionOf(const std::string& str);
  };

  /**
   * BLOCK_WAIT and BLOCK_ADD reply: the replying node's next block id and the latest signed tip
   * it holds (relays pass the beacon's on unchanged).
   */
  struct TipReply {
    uint64_t nextBlockId{0};
    bool hasSignedTip{false};
    SignedTip signedTip;

    std::optional<SignedTip> tip() const { return hasSignedTip ? std::optional<SignedTip>(signedTip) : std::nullopt; }
    void setTip(const std::optional<SignedTip>& tip) {
      hasSignedTip = tip.has_value();
      signedTip = tip.value_or(SignedTip{});
    }

    template <typename Archive>
    void serialize(Archive& ar) {
      ar & nextBlockId & hasSignedTip & signedTip;
    }
  };

  /**
   * A record that changed the beacon authority (T_CONFIG, T_BEACON_CERT, T_RECOVERY), its block and
   * that block's epoch (a recovery applies by epoch, ba7).
   */
  struct AuthorityStep {
    uint64_t blockId{0};
    uint64_t epoch{0};
    Ledger::Record record;

    template <typename Archive>
    void serialize(Archive& ar) {
      ar & blockId & epoch & record;
    }
  };

  /**
   * AUTHORITY_PROOF reply (beacon-authority ba5b): the authority steps from genesis up to a block,
   * in chain order. Each step is admin-signed, so a fresh node replays them from a pinned genesis
   * to check a checkpoint's authority without the blocks in between.
   */
  struct AuthorityProof {
    std::vector<AuthorityStep> steps;

    template <typename Archive>
    void serialize(Archive& ar) {
      ar & steps;
    }
  };

  /**
   * A rewind to a certificate's cutover (beacon-authority bp1, B022): the blocks after
   * `keptUpTo` up to `droppedUpTo` were signed by a superseded generation past its cutover and are
   * gone. The order a node writes before it restarts (`data/rewind.dat`), the record it keeps once
   * applied (`data/rewound.dat`), and what STATUS shows.
   */
  struct RewindReport {
    constexpr static const uint32_t VERSION = 2; // 2: crossedFinality (projects/finality)

    uint64_t keptUpTo{0};    ///< the cutover: the last block kept
    uint64_t droppedUpTo{0}; ///< the node's last block when the rewind was ordered
    uint64_t generation{0};  ///< the certificate that ordered it
    /** An operator approved it past the finalized height: final blocks were undone (FN003). */
    bool crossedFinality{false};

    bool operator==(const RewindReport& other) const {
      return keptUpTo == other.keptUpTo && droppedUpTo == other.droppedUpTo && generation == other.generation &&
             crossedFinality == other.crossedFinality;
    }
    template <typename Archive>
    void serialize(Archive& ar) {
      ar & keptUpTo & droppedUpTo & generation & crossedFinality;
    }

    std::string ltsToString() const;
    bool ltsFromString(const std::string& str);
  };

  /**
   * A recovery pending on chain (beacon-authority ba7), as STATUS shows it: the recovery set
   * announced a new admin set at `announcedAt`; it replaces the admin set at the first block of
   * `applyEpoch`, and until then the admin set is frozen.
   */
  struct RecoveryStatus {
    uint64_t announcedAt{0};
    uint64_t applyEpoch{0};
    std::vector<std::string> adminPublicKeys;
    uint8_t adminMinSignatures{0};

    bool operator==(const RecoveryStatus& other) const {
      return announcedAt == other.announcedAt && applyEpoch == other.applyEpoch &&
             adminPublicKeys == other.adminPublicKeys && adminMinSignatures == other.adminMinSignatures;
    }
    template <typename Archive>
    void serialize(Archive& ar) {
      ar & announcedAt & applyEpoch & adminPublicKeys & adminMinSignatures;
    }
  };

  /** Beacon status: checkpoint, block, slot, epoch, timestamp and stakeholders (single round-trip). */
  struct BeaconState {
    int64_t currentTimestamp{0}; /**< Unix time in seconds (server's view of now) */
    uint64_t checkpointId{0};
    uint64_t nextBlockId{0};
    uint64_t currentSlot{0};
    uint64_t currentEpoch{0};
    uint64_t nStakeholders{0};
    /** Optional STATUS v2 fields (see docs/architecture/LEDGER_TOPOLOGY.md). */
    std::string networkId;
    std::string headHash;
    uint64_t registryVersion{0};
    /** The beacon's latest signed tip (a relay serves the one it holds); absent before the first. */
    std::optional<SignedTip> signedTip;
    /**
     * The lowest tip this node has verified of the highest beacon generation it knows, held out of
     * band or in force (beacon-authority B038): a reader holding that generation's certificate takes
     * it (AuthorityTrail::acceptGenerationTip). Absent from a node that serves none (an older build)
     * or has verified none; one this reader cannot read counts as none.
     */
    std::optional<SignedTip> generationTip;
    /**
     * The current beacon certificate (beacon-authority ba5c): the T_BEACON_CERT record of the
     * highest generation this node has seen out of band, else the latest one on chain it holds;
     * absent at generation 1. Self-verifying: the receiver checks the admin signatures. A reader
     * holding the chain's authority skips one of the generation in force or below (on chain already:
     * AuthorityTrail::acceptOutOfBand refuses it) and offers only a higher one.
     */
    std::optional<Ledger::Record> certificate;
    /**
     * Equivocation evidence this node halts on (beacon-authority ba6); absent if none. Receivers
     * check it against their own authority and halt with it.
     */
    std::optional<Equivocation> equivocation;
    /** A recovery pending on this node's chain (beacon-authority ba7); absent if none. */
    std::optional<RecoveryStatus> recovery;
    /** The last rewind this node applied (beacon-authority bp1); absent if none. */
    std::optional<RewindReport> rewound;
    /**
     * The highest block final on this node (projects/finality FN002): it and every block below it
     * are past their finality times; absent while none is.
     */
    std::optional<uint64_t> finalizedHeight;
    /** The finality bound in force, in seconds (FN001); 0 before a config is loaded. */
    uint64_t finalitySeconds{0};
    /**
     * The beacon's statement of the final block under `signedTip` (projects/finality FN010); served
     * only beside the tip it names. Absent from a node that serves none: an old one, a beacon that
     * signs none yet, or a relay that withdrew them (finalFault).
     */
    std::optional<SignedFinal> signedFinal;
    /**
     * The generation whose statements this relay withdrew after a fault (one that did not match its
     * headers, or two for one tip): a reason to show, never a check. No statement counts more final
     * for it.
     */
    std::optional<uint64_t> finalFault;

    Meta ltsToMeta() const;
    Roe<bool> ltsFromMeta(const Meta& meta);
    /**
     * For people and JSON (pp-client status, pp-http /api/beacon/state): ltsToMeta() with its binary
     * fields (headHash and the packed signedTip, signedFinal, certificate, equivocation, rewound, recovery) as
     * 0x-prefixed hex. Not read back: the wire stays ltsToMeta().
     */
    Meta toJsonMeta() const;
  };

  /**
   * HEALTH: liveness, readiness and what pp-http exports as metrics
   * (docs/ops/CONFIGURATION.md § Health and metrics). The server thread publishes it about once a
   * second; reportAgeMs says how long ago, so a stuck server thread shows as not live.
   */
  struct NodeHealth {
    /** Not published for this long: the server thread is stuck. */
    static constexpr int64_t kStaleAfterMs = 30000;

    /** Ready when whyNot is empty, else not ready for that reason: the one way a node sets ready and notReady. */
    void setReadiness(std::string whyNot) {
      ready = whyNot.empty();
      notReady = std::move(whyNot);
    }

    std::string role;      ///< beacon | relay | miner
    std::string peerId;    ///< the node's network identity
    std::string networkId; ///< the chain's
    bool ready{false};
    std::string notReady; ///< why not, when !ready; empty when ready (setReadiness sets both)
    uint64_t nextBlockId{0};
    std::optional<uint64_t> upstreamNextBlockId; ///< relay: from the upstream's signed tip
    std::optional<int64_t> lastSyncAgeSeconds;   ///< relay, miner: since the last successful sync
    std::optional<uint64_t> signedTipHeight;
    uint64_t generation{0}; ///< beacon generation in force
    bool halted{false};     ///< equivocation evidence held (beacon-authority ba6)
    /** Relay: the generation whose final block statements it withdrew (projects/finality FN010); blocks flow on. */
    std::optional<uint64_t> finalFault;
    bool recoveryPending{false}; ///< a recovery waits (ba7)
    bool standingDown{false};    ///< beacon: another key is certified
    uint64_t requestQueueDepth{0};
    int64_t reportAgeMs{-1}; ///< since the server thread published; -1: never

    // Load (load-resilience lr1). Counters run from the node's start.
    /** Requests of one type served (handled, whatever the answer). */
    struct RequestCount {
      uint32_t type{0};
      uint64_t served{0};
      uint64_t waitMs{0};    ///< summed: time in the queue before the handler ran
      uint64_t serviceMs{0}; ///< summed: time in the handler (to its reply, or to handing it on)
    };
    std::vector<RequestCount> requests;
    uint64_t requestsBusy{0}; ///< answered "busy" before queueing: queue full, or stopping
    uint64_t requestsRefused{
        0}; ///< refused unserved: too large, peer not allowed, malformed, unsupported, wrong direction
    uint64_t requestsExpired{0};                   ///< waited longer than its client would, and answered unserved
    uint64_t loopTurnsSlow{0};                     ///< run-loop turns longer than kSlowTurnMs (a slow handler or duty)
    uint64_t loopTurnMaxMs{0};                     ///< the longest run-loop turn in the last 10 to 20 s
    std::optional<uint64_t> rssBytes;              ///< resident memory (where the platform tells)
    std::optional<uint64_t> udpReceiveBufferBytes; ///< the socket's receive buffer, as the OS granted it
    std::optional<uint64_t> udpReceiveDrops;       ///< datagrams the OS dropped for want of room (Linux)
    uint64_t minerPeers{0};        ///< peers that registered a miner through this node lately: trusted (LR009)
    std::optional<uint64_t> links; ///< peer links held (at most maxLinks)
    // Miner
    std::optional<uint64_t> blocksSealed;    ///< blocks it produced and broadcast
    std::optional<uint64_t> blocksCommitted; ///< of those, committed on the beacon's signed tip
    std::optional<uint64_t> blocksAbandoned; ///< of those, taken by no upstream
    std::optional<int64_t> lastSealDelayMs;  ///< the last seal, after its slot ended
    // Beacon: its transaction pool
    std::optional<uint64_t> txPoolRecords;
    std::optional<uint64_t> txPoolBytes;
    std::optional<int64_t> txPoolOldestAgeSeconds;
    std::optional<uint64_t> txPoolAdded; ///< counters, from the start
    std::optional<uint64_t> txPoolDuplicates;
    std::optional<uint64_t> txPoolFull; ///< refused: the pool was full
    std::optional<uint64_t> txPoolExpired;
    std::optional<uint64_t> txPoolIncluded;   ///< left the pool in a committed block
    std::optional<uint64_t> txPoolSenderFull; ///< refused: its payer had its share pooled
    std::optional<uint64_t> txPoolDropped;    ///< removed: could no longer apply after a block
    // Build: what the node runs (docs/contracts/NODE_METRICS.md § Build identity)
    std::string version; ///< X.Y.Z for a release or candidate; <lib>-dev.<commit> for a dev image; <project>-dev else
    std::string commit;  ///< the source commit, or "unknown"
    std::string tag;     ///< the release tag it was built from (vX.Y.Z, vX.Y.Z-rc.N); empty for other builds
    // Process (where the platform tells)
    std::optional<int64_t> startTimeSeconds; ///< Unix seconds the process started
    std::optional<uint64_t> cpuMs;           ///< user + system CPU time, from the start
    std::optional<uint64_t> threads;         ///< (Linux)
    std::optional<uint64_t> openFds;         ///< (Linux)
    // Amp transport (pp-cpp-amp Endpoint), from the start
    std::optional<uint64_t> ampTxDatagrams;
    std::optional<uint64_t> ampTxBytes;
    std::optional<uint64_t> ampRxDatagrams;
    std::optional<uint64_t> ampRxBytes;
    std::optional<uint64_t> ampRxRejected;   ///< received datagrams no association took (bad HMAC / decode)
    std::optional<uint64_t> ampReliableSent; ///< reliable packets sent (first sends)
    std::optional<uint64_t> ampRetransmits;
    std::optional<uint64_t> ampReliableLost; ///< given up after the retransmit cap
    std::optional<uint64_t> ampRttSamples;   ///< round trips measured, and their sum
    std::optional<uint64_t> ampRttSumMs;

    /** A run-loop turn longer than this counts in loopTurnsSlow. */
    static constexpr int64_t kSlowTurnMs = 1000;

    /** The server thread is reporting. */
    bool live() const { return reportAgeMs >= 0 && reportAgeMs < kStaleAfterMs; }
    /** Ready to serve, as reported by a live server thread. */
    bool readyNow() const { return live() && ready; }

    Meta ltsToMeta() const;
    Roe<bool> ltsFromMeta(const Meta& meta);
  };

  struct TxGetByWalletRequest {
    uint64_t walletId{0};
    uint64_t beforeBlockId{0};

    template <typename Archive>
    void serialize(Archive& ar) {
      ar & walletId & beforeBlockId;
    }
  };

  struct TxGetByWalletResponse {
    std::vector<Ledger::Record> transactions;
    uint64_t nextBlockId{0};

    template <typename Archive>
    void serialize(Archive& ar) {
      ar & transactions & nextBlockId;
    }

    Meta ltsToMeta() const;
  };

  /**
   * An account's leaf in block `blockId`'s state root (AccountStateTree, depth 64): the account's
   * wallet, the block of its last whole rewrite (`lastWriteBlockId`: registration, renewal, self-update, or a
   * config update for genesis; a program call, miner state, a domain or an account recovery leaves it) and
   * attachment hash (what the leaf hashes), or its absence; and the path's
   * siblings — those of the empty subtree left out (`siblingMask` bit h set: `siblings` carries
   * height h's, leaf level first).
   */
  struct AccountProof {
    uint64_t accountId{0};
    uint64_t blockId{0};
    std::string stateRoot;
    bool present{false};
    Wallet wallet;
    uint64_t lastWriteBlockId{0};
    std::string attachmentHash;
    uint64_t siblingMask{0};
    std::vector<std::string> siblings;

    template <typename Archive>
    void serialize(Archive& ar) {
      ar & accountId & blockId & stateRoot & present & wallet & lastWriteBlockId & attachmentHash & siblingMask &
          siblings;
    }
  };

  /**
   * A domain's leaf in block `blockId`'s state root (projects/domains): the account it is bound to, or
   * its absence (nobody has it); the path as AccountProof's.
   */
  struct DomainProof {
    std::string domain;
    uint64_t blockId{0};
    std::string stateRoot;
    bool present{false};
    uint64_t accountId{0};
    uint64_t siblingMask{0};
    std::vector<std::string> siblings;

    template <typename Archive>
    void serialize(Archive& ar) {
      ar & domain & blockId & stateRoot & present & accountId & siblingMask & siblings;
    }
  };

  /** Blocks [fromBlockId, toBlockId) (block 0 is not counted). */
  struct ProducerStatsRequest {
    uint64_t fromBlockId{0};
    uint64_t toBlockId{0};

    template <typename Archive>
    void serialize(Archive& ar) {
      ar & fromBlockId & toBlockId;
    }
  };

  /** One account's part in a range of blocks. */
  struct ProducerStats {
    uint64_t accountId{0};
    uint64_t blocks{0};        ///< blocks it produced (its slotLeader)
    uint64_t fees{0};          ///< fees of the transactions in those blocks
    uint64_t missesCharged{0}; ///< slots it led while due and skipped (miner liveness)

    template <typename Archive>
    void serialize(Archive& ar) {
      ar & accountId & blocks & fees & missesCharged;
    }
  };

  struct ProducerStatsResponse {
    uint64_t fromBlockId{0};
    /** Where the reply stops: toBlockId, the node's tip, or earlier when capped (ask again from here). */
    uint64_t nextBlockId{0};
    uint64_t blocks{0};
    uint64_t fees{0};
    /** Slots of the first and last block counted (0 when none). */
    uint64_t firstSlot{0};
    uint64_t lastSlot{0};
    /** By account id. */
    std::vector<ProducerStats> producers;

    template <typename Archive>
    void serialize(Archive& ar) {
      ar & fromBlockId & nextBlockId & blocks & fees & firstSlot & lastSlot & producers;
    }
  };

  /**
   * T_REQ_TX_TO_ACCOUNT (account-watch AW001). Version 2 (AW004) adds `throughTip`, version 3 (AW005)
   * `alsoFrom`; a node answers in the request's version, and fetchTransfersTo sends the lowest version
   * that carries what is asked, so a reader still reads from a node built before the version it does
   * not need.
   */
  struct TransfersToRequest {
    static constexpr const uint32_t VERSION = 3;

    uint32_t version{VERSION};
    uint64_t accountId{0};
    /** The first block to read. */
    uint64_t fromHeight{0};
    /**
     * The hash (32 raw bytes) of block fromHeight - 1 as the reader holds it, so a node whose chain
     * differs there says so (`rewound`); empty: no check (a first read).
     */
    std::string afterHash;
    /**
     * Version 2: read past the final height up to the tip; each transfer carries its block's `finalAt`.
     * Blocks above the final height may still be dropped by a rewind (AW004).
     */
    bool throughTip{false};
    /**
     * Version 3: list the transfers from the account too (`TransfersToResponse::transfersFrom`), for a
     * reader that shows an account's own history (AW005).
     */
    bool alsoFrom{false};

    template <typename Archive>
    void serialize(Archive& ar) {
      ar & version & accountId & fromHeight & afterHash;
      if (version >= 2) {
        ar & throughTip;
      }
      if (version >= 3) {
        ar & alsoFrom;
      }
    }
  };

  /** One transfer to the account: a T_DEFAULT, or the T_NEW_USER that opened it. */
  struct TransferTo {
    /** Its block, and its record's position in the block: together they name it. */
    uint64_t height{0};
    uint64_t index{0};
    /** Ledger::T_DEFAULT or Ledger::T_NEW_USER. */
    uint16_t type{0};
    uint64_t tokenId{0};
    uint64_t fromAccountId{0};
    uint64_t amount{0};
    uint64_t fee{0};
    /** The transfer's `meta`, as signed. */
    std::string meta;
    /**
     * Version 2: Unix seconds from which its block is final (the header's `finalAt`); final now when
     * `height` is at or below the reply's finalizedHeight. 0 in a version 1 reply. On the wire it
     * follows the rows (TransfersToResponse), so a row is the same in both versions.
     */
    int64_t finalAt{0};

    template <typename Archive>
    void serialize(Archive& ar) {
      ar & height & index & type & tokenId & fromAccountId & amount & fee & meta;
    }
  };

  /**
   * One transfer from the account (version 3, AW005): a T_DEFAULT it paid another account, or a
   * T_NEW_USER it opened and funded. A transfer from the account to itself is listed among the
   * transfers to it only. What it pays into a program (a T_PROGRAM_CREATE's funding, a
   * T_PROGRAM_CALL's amount) is not listed.
   */
  struct TransferFrom {
    /** Its block, and its record's position in the block: together they name it. */
    uint64_t height{0};
    uint64_t index{0};
    /** Ledger::T_DEFAULT or Ledger::T_NEW_USER. */
    uint16_t type{0};
    uint64_t tokenId{0};
    /** The account paid, or the one opened. */
    uint64_t toAccountId{0};
    uint64_t amount{0};
    /** Paid by the account, in the native token. */
    uint64_t fee{0};
    /** The transfer's `meta`, as signed. */
    std::string meta;
    /** Unix seconds from which its block is final (the header's `finalAt`). */
    int64_t finalAt{0};

    template <typename Archive>
    void serialize(Archive& ar) {
      ar & height & index & type & tokenId & toAccountId & amount & fee & meta & finalAt;
    }
  };

  struct TransfersToResponse {
    static constexpr const uint32_t VERSION = 3;

    uint32_t version{VERSION};
    /** The chain the node follows: its network id and block 0's hash (32 raw bytes; empty when not held). */
    std::string networkId;
    std::string genesisHash;
    /** The highest final block here; none when none is (then nothing is read). */
    bool hasFinalized{false};
    uint64_t finalizedHeight{0};
    /** The node's block fromHeight - 1 is not the one `afterHash` names: nothing read; go back. */
    bool rewound{false};
    /** In block order, then record order. */
    std::vector<TransferTo> transfers;
    /**
     * Version 3, asked with `alsoFrom`: the transfers from the account in the same blocks, in block
     * order, then record order (empty when not asked). On the wire after the final times.
     */
    std::vector<TransferFrom> transfersFrom;
    /** The next block to read: past the last one read (fromHeight when none was). */
    uint64_t nextHeight{0};
    /** The hash of block nextHeight - 1 (empty when nextHeight is 0): the next request's afterHash. */
    std::string lastHash;

    template <typename Archive>
    void serialize(Archive& ar) {
      ar & version & networkId & genesisHash & hasFinalized & finalizedHeight & rewound & transfers & nextHeight &
          lastHash;
      if (version >= 2) {
        // Each transfer's finalAt, in their order: a list as long as `transfers` (fetchTransfersTo checks).
        std::vector<int64_t> finalAts;
        finalAts.reserve(transfers.size());
        for (const auto& t : transfers) {
          finalAts.push_back(t.finalAt);
        }
        ar & finalAts;
        if (finalAts.size() == transfers.size()) {
          for (size_t i = 0; i < transfers.size(); ++i) {
            transfers[i].finalAt = finalAts[i];
          }
        } else {
          finalAtsMismatch = true;
        }
      }
      if (version >= 3) {
        ar & transfersFrom;
      }
    }
    /** Not on the wire: a version 2 reply whose finalAt list is not one per transfer (malformed). */
    bool finalAtsMismatch{false};

    /** For printing: hashes and each `meta` in hex, heights and amounts as numbers for JSON. */
    Meta ltsToMeta() const;
  };

  struct TxGetByIndexRequest {
    uint64_t txIndex{0};

    template <typename Archive>
    void serialize(Archive& ar) {
      ar & txIndex;
    }
  };

  struct CalibrationResponse {
    int64_t msTimestamp{0};
    uint64_t nextBlockId{0};

    template <typename Archive>
    void serialize(Archive& ar) {
      ar & msTimestamp & nextBlockId;
    }

    Meta ltsToMeta() const;
  };

  Client();
  ~Client() override;

  Roe<void> setAmpPeer(const std::string& peer_key, const std::string& multiaddr);

  /** Attach AMP transport driven by `runtime`'s pump thread (servers / CLI / pp-http). */
  void attachAmpTransport(network::AmpHost& runtime, std::string default_peer_key = "remote");

  /** Replace the transport (e.g. in-process for embedded UI). */
  void setTransport(std::unique_ptr<ILedgerTransport> transport);

  /**
   * Wait for a light reply (status, calibration, registration); requests that
   * carry blocks, transactions or accounts wait twice this. Servers set it from
   * NetworkTuning::rpcTimeout.
   */
  void setRequestTimeout(std::chrono::milliseconds timeout) { requestTimeout_ = timeout; }

  ILedgerTransport* transport() { return transport_.get(); }
  const ILedgerTransport* transport() const { return transport_.get(); }

  Roe<BeaconState> fetchBeaconState();
  /**
   * The network id the node's chain has (from STATUS, any role): what a transaction must be signed
   * for. An error when the node does not say — signed for an empty id, every node would refuse it.
   */
  Roe<std::string> fetchNetworkId();
  /** HEALTH of the node this client talks to (any role). */
  Roe<NodeHealth> fetchHealth();
  /** Fetch server's current time in milliseconds since Unix epoch (for calibration). */
  Roe<CalibrationResponse> fetchCalibration();
  Roe<BeaconState> registerMinerServer(const MinerInfo& minerInfo);
  Roe<std::vector<MinerInfo>> fetchMinerList();
  Roe<MinerStatus> fetchMinerStatus();
  Roe<Ledger::ChainNode> fetchBlock(uint64_t blockId);
  /** AUTHORITY_PROOF up to `upToBlockId`. */
  Roe<AuthorityProof> fetchAuthorityProof(uint64_t upToBlockId);
  /** CONFIG_GET: the genesis meta in force at the node's tip (Chain::genesisMetaInForce). */
  Roe<GenesisAccountMeta> fetchGenesisMeta();
  /** E_ACCOUNT_NOT_FOUND when the node holds no such account; any other error is a failed call. */
  Roe<UserAccount> fetchUserAccount(const uint64_t accountId);
  Roe<TxGetByWalletResponse> fetchTransactionsByWallet(const TxGetByWalletRequest& request);
  /** T_REQ_ACCOUNT_PROOF: account `accountId` in the node's tip state, with its Merkle path. */
  Roe<AccountProof> fetchAccountProof(uint64_t accountId);
  /** T_REQ_DOMAIN_GET: `domain` (as stored: capital letters) in the node's tip state, with its path. */
  Roe<DomainProof> fetchDomainProof(const std::string& domain);
  /** T_REQ_PRODUCER_STATS: one page (capped at kMaxProducerStatsBlocks). */
  Roe<ProducerStatsResponse> fetchProducerStats(const ProducerStatsRequest& request);
  /**
   * T_REQ_TX_TO_ACCOUNT: one page of transfers to an account in final blocks (account-watch AW001), or
   * up to the tip with `request.throughTip` (AW004; a node before version 2 refuses that), with the
   * transfers from it too with `request.alsoFrom` (AW005; a node before version 3 refuses that). Sent
   * as version 3 with `alsoFrom`, else 2 with `throughTip`, else 1.
   */
  Roe<TransfersToResponse> fetchTransfersTo(const TransfersToRequest& request);
  Roe<Ledger::Record> fetchTransactionByIndex(const TxGetByIndexRequest& request);

  Roe<void> addTransaction(const Ledger::Record& record);
  Roe<TipReply> addBlock(const Ledger::ChainNode& block);

  /**
   * Async variants: start the call and return; `done` runs once with the
   * result, possibly on a transport thread (AMP io lane) — hop to your own
   * thread before touching state.
   */
  template <typename T>
  using Done = std::function<void(Roe<T>)>;
  // `timeout` 0: the default for the request; else the budget a forwarding node has left (LR006).
  void registerMinerServerAsync(const MinerInfo& minerInfo, Done<BeaconState> done,
                                std::chrono::milliseconds timeout = std::chrono::milliseconds(0));
  void fetchMinerListAsync(Done<std::vector<MinerInfo>> done,
                           std::chrono::milliseconds timeout = std::chrono::milliseconds(0));
  void addTransactionAsync(const Ledger::Record& record, Done<void> done,
                           std::chrono::milliseconds timeout = std::chrono::milliseconds(0));
  /** EQUIVOCATION_ADD: push equivocation evidence up (beacon-authority ba6). Returns the reply text. */
  Roe<std::string> addEquivocation(const Equivocation& evidence);
  void addEquivocationAsync(const Equivocation& evidence, Done<std::string> done,
                            std::chrono::milliseconds timeout = std::chrono::milliseconds(0));
  /** BLOCK_ADD: the reply carries the beacon's signed tip once it has committed the block. */
  void addBlockAsync(const Ledger::ChainNode& block, Done<TipReply> done,
                     std::chrono::milliseconds timeout = std::chrono::milliseconds(0));
  /** TX_PULL: pending transactions for the leader of `slot`. */
  void pullTransactionsAsync(uint64_t slot, Done<std::vector<Ledger::Record>> done,
                             std::chrono::milliseconds timeout = std::chrono::milliseconds(0));
  void fetchCalibrationAsync(Done<CalibrationResponse> done);
  void fetchBlockAsync(uint64_t blockId, Done<Ledger::ChainNode> done);
  void fetchBeaconStateAsync(Done<BeaconState> done);
  /** BLOCK_WAIT: `done` gets the upstream's next block id once it passes `knownNextBlockId` (or unchanged after a hold). */
  void waitForBlockAsync(uint64_t knownNextBlockId, Done<TipReply> done);

  /**
   * Any request, async: `done` gets the reply payload, or the server's error message (E_SERVER_ERROR)
   * or the transport's (E_REQUEST_FAILED). For tools that look at every reply (pp-client load).
   */
  void requestAsync(uint32_t type, const std::string& payload, Done<std::string> done,
                    std::chrono::milliseconds timeout = std::chrono::milliseconds(0));

  /**
   * TX_ADD with the one retry policy (load-resilience LR007): the same signed bytes are sent again
   * after an overload code, a deadline or a transport failure — honouring retryAfterMs, else
   * backing off (0.5 s doubling to 10 s), with jitter — until the node takes it, refuses it for good,
   * or `maxWait` (and the transaction's validity window) ends. The reply text, or the last error.
   * Never re-sign to retry: a new signature is a new transaction.
   */
  Roe<std::string> submitTransaction(const Ledger::Record& record,
                                     std::chrono::milliseconds maxWait = std::chrono::minutes(2));
  /** Whether `error` says the same request may be sent again. */
  static bool isRetryable(const Error& error) { return isOverloadCode(error.code) || isTransportError(error.code); }

  /** True when the call failed before a server answered (worth retrying later). */
  static bool isTransportError(int32_t code) { return code == E_NOT_CONNECTED || code == E_REQUEST_FAILED; }
  /**
   * A transport error after the request was written (RequestDelivery::TimedOut or CutOff): no reply in
   * time, or the channel or link ended first — the peer may have taken it. Else it never left.
   */
  static bool maybeSent(const Error& error) {
    return isTransportError(error.code) && error.delivery != RequestDelivery::NotSent;
  }
  /** A transport error for a request written and not answered in time (RequestDelivery::TimedOut). */
  static bool timedOut(const Error& error) {
    return isTransportError(error.code) && error.delivery == RequestDelivery::TimedOut;
  }

private:
  std::string packRequest(uint32_t type, const std::string& payload, std::chrono::milliseconds timeout);
  void sendRequestAsync(uint32_t type, const std::string& payload, std::chrono::milliseconds timeout,
                        Done<std::string> done);
  /** `timeout` when set, else `fallback`. */
  static std::chrono::milliseconds orDefault(std::chrono::milliseconds timeout, std::chrono::milliseconds fallback) {
    return timeout.count() > 0 ? timeout : fallback;
  }
  Roe<std::string> sendRequest(uint32_t type, const std::string& payload, std::chrono::milliseconds timeout);
  std::chrono::milliseconds fastTimeout() const { return requestTimeout_; }
  std::chrono::milliseconds dataTimeout() const { return network::NetworkTuning::dataTimeoutFor(requestTimeout_); }

  std::string amp_default_peer_key_{"remote"};
  std::unique_ptr<ILedgerTransport> transport_;
  std::chrono::milliseconds requestTimeout_{network::NetworkTuning::kDefaultRpcTimeout};
};

std::ostream& operator<<(std::ostream& os, const Client::Request& req);

} // namespace pp::ledger

#endif // PP_LEDGER_CLIENT_H
