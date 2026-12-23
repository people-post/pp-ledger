#pragma once

#include "ledger/client/Client.h"
#include "ledger/client/ILedgerTransport.h"
#include "ledger/ledger/Ledger.h"
#include "common/ResultOrError.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace pp::ledger {

/**
 * A ledger in the caller's process, for tests (projects/test-chain): the beacon's request handlers and
 * a miner producing and checking blocks, as the network runs them, on a clock the test moves. Only
 * step(), advance() and finalize() make blocks or move time: nothing runs by itself, so a test does the
 * same on every run. The chain's rules hold as on any network: a block is final `finalitySeconds` (at
 * least an hour) after its slot; the test moves the clock past it instead of waiting.
 *
 * What it shows: requests and replies, transactions taken or refused, blocks, signed tips, proofs and
 * finality, as one beacon and one miner give them. What it does not: the transport, several miners,
 * sync and relays — a network run covers those.
 *
 * Its network id is its own (Options::networkId): what it signs is good for this chain only, and the
 * keys it gives out are a test's.
 *
 * Built with PP_LEDGER_BUILD_TEST_CHAIN (target pp::ledger_test_chain); never in a product.
 */
class TestChain {
public:
  struct Options {
    /** No network's: signatures bind to it (WIRE_SCHEMA § Signing message). */
    std::string networkId{"pp-test-chain"};
    /** Seconds; every config bound applies (ConfigPolicy). */
    uint64_t slotDuration{7};
    uint64_t slotsPerEpoch{86400};
    uint64_t finalitySeconds{3600};
    /**
     * Slots of lag before an empty block is due (0: none). Unset: an epoch, so an idle chain seals nothing but what
     * a test pools; set to `chain_genesis::defaults::heartbeatSlots` for a new network's default (FN011).
     */
    std::optional<uint64_t> heartbeatSlots;
    /**
     * Every built-in program in force once create() returns: a config update the admin keys sign, as an
     * operator does, and the clock moved to the next epoch, where it applies.
     */
    bool programsOn{true};
    /**
     * User accounts made at the start, each funded with `balance` native tokens by the reserve (which
     * holds the supply, 2^30, less the miner's tenth).
     */
    size_t accounts{2};
    uint64_t balance{10'000'000};
    /** Where its files go; empty: a fresh temporary directory, removed with the chain. */
    std::string workDir;
  };

  /** A user account and its one key (raw ML-DSA-65), 1-of-1. */
  struct Account {
    uint64_t id{0};
    std::string publicKey;
    std::string privateKey;
  };

  /** A beacon generation's signing key (raw ML-DSA-65), as its certificate names it. */
  struct BeaconKey {
    uint64_t generation{0};
    std::string publicKey;
    std::string privateKey;
  };

  /** A certificate for a later beacon generation, the admin set's signatures on it, and the key it names. */
  struct NextBeacon {
    BeaconKey key;
    /** The signed `T_BEACON_CERT` record, as a node hands it on (`STATUS.certificate` carries it packed). */
    Ledger::Record certificate;
  };

  /** step()'s error code when the miner has nothing to seal; every other error is a failure (code -1). */
  static constexpr int32_t E_NOTHING_TO_SEAL = 1;

  /** A chain from genesis, its accounts made and its programs in force. */
  static pp::Roe<std::unique_ptr<TestChain>> create(const Options& options);
  static pp::Roe<std::unique_ptr<TestChain>> create() { return create(Options{}); }
  ~TestChain();
  TestChain(const TestChain&) = delete;
  TestChain& operator=(const TestChain&) = delete;

  /**
   * For a Client (Client::setTransport): each request is served at once, on the caller's thread, by the
   * beacon's handlers. Valid while the chain lives. A call that waits for the next block (BLOCK_WAIT)
   * does not wait here: make the block with step(), then read.
   */
  std::unique_ptr<ILedgerTransport> transport();

  const std::string& networkId() const;
  /** Block 0's hash, raw 32 bytes. */
  const std::string& genesisHash() const;
  const std::vector<Account>& accounts() const;

  /**
   * The chain's clock, Unix seconds. It starts at genesis time (the wall clock when create() ran) and
   * runs ahead of the wall clock once moved: a test signs its transactions' windows from it, never from
   * the wall clock. Everything counted from genesis (heights, slots, epochs) is the same on every run.
   */
  int64_t now() const;
  /**
   * Move the clock `seconds` on. On a long move the miner takes its turn every half epoch on the way, as
   * on a live chain (the beacon's seed reveal in each epoch, a heartbeat when due); none at the end.
   */
  pp::Roe<void> advance(uint64_t seconds);
  /**
   * The next block, in the next slot the miner leads: what the beacon holds pooled (and its seed reveal,
   * when due). The clock ends at that slot's end. An error when there is nothing to seal: as on a
   * network, no empty block before a heartbeat is due. That error alone carries E_NOTHING_TO_SEAL; any
   * other is a failure.
   */
  pp::Roe<Ledger::ChainNode> step();
  /** Every block so far final: the clock moved to the newest block's finalAt (its header, FN007). */
  pp::Roe<void> finalize();

  /**
   * The beacon generations the chain has committed, each with its key: generation 1 (genesis) first, the one in force
   * last (BEACON_AUTHORITY § Later generations).
   */
  const std::vector<BeaconKey>& beaconKeys() const;
  /**
   * A certificate for the generation after the one in force, with a fresh key, signed by the admin set; sent nowhere.
   * The test holds it out of band (BEACON_AUTHORITY § Certificates out of band): it hands it to a reader, or keeps it
   * from one. Without `cutoverHeight`, a rotation's (no cutover); with it, a takeover's, vouching for that block (one
   * the chain holds): the generation in force signs nothing above it once a node holds the certificate, while this
   * chain's beacon, which never sees it, goes on signing.
   */
  pp::Roe<NextBeacon> certifyNextBeacon(std::optional<uint64_t> cutoverHeight = std::nullopt);
  /**
   * A beacon key change committed in a block, as an operator rotates the key: the next generation's certificate (no
   * cutover), its key staged at the beacon (which restarts with it, dropping what it pooled), the certificate sent,
   * and the next block, which commits it, made. From that block on the beacon signs with the new key. Returns the
   * block. After an error the chain is half changed (the key staged, the beacon restarted): a test makes a new one.
   */
  pp::Roe<Ledger::ChainNode> rotateBeacon();
  /**
   * Block `height`'s tip signed by `key` for its generation, whatever is in force: as a superseded or stolen key signs
   * one. Nothing checks it; a reader must (AuthorityTrail::verifyTip). With `blockHash` (raw bytes), that hash at
   * `height` in place of the chain's block, which need not exist: a second tip at one height, as an equivocation is
   * made of (Client::Equivocation::of).
   */
  pp::Roe<Client::SignedTip> signTip(const BeaconKey& key, uint64_t height,
                                     const std::optional<std::string>& blockHash = std::nullopt) const;
  /**
   * An admin set change committed in a block, as the admins replace their keys: a config update signed by the set in
   * force, naming a fresh set of as many keys with the same threshold. The next block commits it; from there the
   * helpers that sign as the admins (certifyNextBeacon, rotateBeacon, sendConfigUpdate) sign with the new keys, and a
   * reader takes the new set from that block (AuthorityTrail, AUTHORITY_PROOF). Refused while another config update
   * is pending (one at a time). Returns the block.
   */
  pp::Roe<Ledger::ChainNode> changeAdminSet();
  /**
   * A config update the admin set signs, sent to the beacon as is: `change` edits the config in force. Nothing here
   * checks what it changes, so the test sees the chain's own answer; step() seals it.
   */
  pp::Roe<void> sendConfigUpdate(const std::function<void(GenesisAccountMeta&)>& change);
  /**
   * `statement` signed by `key` (its signature replaced), whatever it names: as a beacon that signs wrongly would sign
   * one (BEACON_AUTHORITY § Signed final block), for a reader to refuse. Its fields are the test's to set.
   */
  pp::Roe<Client::SignedFinal> signFinal(const BeaconKey& key, Client::SignedFinal statement) const;
  /**
   * From now on `STATUS` serves `statement` as the beacon's final statement, in place of the one the beacon signed
   * (BEACON_AUTHORITY § Signed final block): as a beacon that signs wrongly would serve it. None: the beacon's own
   * again. Only `STATUS` changes; the beacon's tip, blocks and files do not.
   */
  void serveFinal(std::optional<Client::SignedFinal> statement);

private:
  struct Impl;
  explicit TestChain(std::unique_ptr<Impl> impl);
  std::unique_ptr<Impl> impl_;
};

} // namespace pp::ledger
