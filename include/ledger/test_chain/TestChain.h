#pragma once

#include "ledger/client/ILedgerTransport.h"
#include "ledger/ledger/Ledger.h"
#include "common/ResultOrError.hpp"

#include <cstdint>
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

private:
  struct Impl;
  explicit TestChain(std::unique_ptr<Impl> impl);
  std::unique_ptr<Impl> impl_;
};

} // namespace pp::ledger
