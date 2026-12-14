// The slot leader and program calls (projects/programs pg1): a call is signed without its effects,
// the leader runs it and its block carries what it did, and a validator recomputes the same. With a
// program that exists only in tests.

#include "chain/test/ChainFixtures.h"
#include "chain/test/ProbeProgram.h"
#include "server/Miner.h"

#include <gtest/gtest.h>

#include <chrono>
#include <ctime>
#include <filesystem>
#include <memory>
#include <optional>
#include <thread>

using namespace pp::ledger;
using namespace pp::ledger::chain_test;

namespace {

namespace fs = std::filesystem;

constexpr uint64_t kAccount = AccountIds::ID_FIRST_USER + 100;

class MinerProgramTest : public ::testing::Test {
protected:
  void SetUp() override {
    root_ = pp::ledger::test::uniqueTempPath("pp-ledger-miner-program-test");
    std::error_code ec;
    fs::remove_all(root_, ec);
    registry_.add(kProbe, std::make_shared<Probe>());

    // One-second slots from now, the probe on, the genesis miner the whole committee.
    config_ = makeChainConfig(static_cast<int64_t>(std::time(nullptr)) - 1);
    config_.slotDuration = 1;
    config_.slotsPerEpoch = 1000;
    config_.heartbeatSlots = 1000;
    config_.checkpoint.minBlocks = 1000;
    config_.newAccountFee = 5;
    config_.programs.enabled = {kProbe};
    consensus::SlotCommittee::Config consensusConfig;
    consensusConfig.genesisTime = config_.genesisTime;
    consensusConfig.slotDuration = config_.slotDuration;
    consensusConfig.slotsPerEpoch = config_.slotsPerEpoch;
    validator_.initConsensus(consensusConfig);
    Ledger::InitConfig ledger;
    ledger.workDir = (root_ / "validator").string();
    ASSERT_TRUE(validator_.initLedger(ledger).isOk());
    validator_.setPrograms(registry_);

    reserveKey_ = makeKeyPair();
    const auto minerKey = makeKeyPair();
    const auto genesis =
        makeGenesisBlock(validator_, config_, makeKeyPair(), makeKeyPair(), reserveKey_, makeKeyPair(), &minerKey);
    ASSERT_TRUE(validator_.addBlock(genesis).isOk());

    miner_ = std::make_unique<Miner>();
    Miner::InitConfig init;
    init.workDir = (root_ / "miner").string();
    init.minerId = kTestMinerId;
    init.privateKeys.push_back(minerKey.privateKey);
    ASSERT_TRUE(miner_->init(init).isOk());
    miner_->setPrograms(registry_);
    ASSERT_TRUE(miner_->addBlock(genesis).isOk());
    miner_->refresh();
  }

  void TearDown() override {
    miner_.reset();
    std::error_code ec;
    fs::remove_all(root_, ec);
  }

  /** A slot after `after` the miner leads and collects for now. */
  std::optional<uint64_t> leaderSlotAfter(int64_t after) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (std::chrono::steady_clock::now() < until) {
      miner_->refresh();
      const uint64_t slot = miner_->getProductionSlot();
      if (static_cast<int64_t>(slot) > after && miner_->isSlotLeader()) {
        return slot;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return std::nullopt;
  }

  /** The miner's next block, sealed once its slot ended, then taken by the validator and the miner. */
  void produce(Ledger::ChainNode& block) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    bool sealed = false;
    while (!sealed && std::chrono::steady_clock::now() < until) {
      miner_->refresh();
      auto produced = miner_->produceBlock(block);
      ASSERT_TRUE(produced.isOk()) << produced.error().message;
      sealed = produced.value();
      if (!sealed) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
      }
    }
    ASSERT_TRUE(sealed) << "no block sealed";
    auto checked = validator_.addBlock(block);
    ASSERT_TRUE(checked.isOk()) << checked.error().message;
    miner_->markBlockProduction(block);
    auto added = miner_->addBlock(block);
    ASSERT_TRUE(added.isOk()) << added.error().message;
  }

  /** Signed by the reserve account, valid for a minute from `slot`. */
  template <typename Tx>
  Ledger::Record signedFrom(uint64_t slot, uint16_t type, Tx tx) {
    tx.fromWalletId = AccountBuffer::ID_RESERVE;
    tx.idempotentId = nextIdempotentId_++;
    tx.validationTsMin = miner_->getSlotStartTime(slot);
    tx.validationTsMax = tx.validationTsMin + 60;
    return makeRecord(type, tx, reserveKey_, miner_->getNetworkId());
  }

  Ledger::TxProgramCall calling(uint16_t method, std::string args = {}) {
    Ledger::TxProgramCall tx;
    tx.toWalletId = kAccount;
    tx.method = method;
    tx.fee = 20;
    tx.meta = std::move(args);
    return tx;
  }

  ProgramAccount state() {
    ProgramAccount state;
    auto account = validator_.getAccount(kAccount);
    EXPECT_TRUE(account.isOk());
    if (account) {
      EXPECT_TRUE(state.ltsFromString(account.value().meta));
    }
    return state;
  }

  fs::path root_;
  program::Registry registry_;
  Chain::BlockChainConfig config_;
  Chain validator_;
  utl::MlDsaKeyPair reserveKey_;
  std::unique_ptr<Miner> miner_;
  uint64_t nextIdempotentId_{1};
};

TEST_F(MinerProgramTest, TheLeadersBlockCarriesWhatACallDid) {
  auto slot = leaderSlotAfter(-1);
  ASSERT_TRUE(slot.has_value());
  Ledger::TxProgramCreate create;
  create.toWalletId = kAccount;
  create.program = kProbe;
  create.onEnd = AccountIds::ID_RECYCLE;
  create.capacity = 200;
  create.fee = 6;
  auto added = miner_->addTransaction(signedFrom(*slot, Ledger::T_PROGRAM_CREATE, create));
  ASSERT_TRUE(added.isOk()) << added.error().message;
  Ledger::ChainNode block;
  ASSERT_NO_FATAL_FAILURE(produce(block));

  // The signer sends the call without its effects; the block carries them.
  slot = leaderSlotAfter(static_cast<int64_t>(block.block.slot));
  ASSERT_TRUE(slot.has_value());
  const Ledger::Record submitted =
      signedFrom(*slot, Ledger::T_PROGRAM_CALL, calling(M_PUT, utl::binaryPack(PutArgs{"k", 0, "v"})));
  added = miner_->addTransaction(submitted);
  ASSERT_TRUE(added.isOk()) << added.error().message;
  ASSERT_NO_FATAL_FAILURE(produce(block));
  ASSERT_EQ(block.block.records.size(), 1u);
  const Ledger::Record& recorded = block.block.records[0];
  EXPECT_EQ(recorded.signatures, submitted.signatures);
  auto call = utl::binaryUnpack<Ledger::TxProgramCall>(recorded.data);
  ASSERT_TRUE(call.isOk());
  EXPECT_EQ(call.value().outcome, Ledger::TxProgramCall::OUTCOME_OK);
  EXPECT_FALSE(call.value().effects.empty());
  EXPECT_EQ(state().storage.at("k"), "v");

  // A call that waits for a later slot runs again there: its effects are that block's. This one
  // writes the slot it runs in, which the validator recomputes from the block.
  slot = leaderSlotAfter(static_cast<int64_t>(block.block.slot));
  ASSERT_TRUE(slot.has_value());
  added = miner_->addTransaction(signedFrom(*slot, Ledger::T_PROGRAM_CALL, calling(M_CLOCK)));
  ASSERT_TRUE(added.isOk()) << added.error().message;
  ASSERT_TRUE(leaderSlotAfter(static_cast<int64_t>(*slot)).has_value()); // the slot passes unsealed
  ASSERT_NO_FATAL_FAILURE(produce(block));
  ASSERT_EQ(block.block.records.size(), 1u);
  EXPECT_GT(block.block.slot, *slot);
  auto now = utl::binaryUnpack<Clock>(state().storage.at("now"));
  ASSERT_TRUE(now.isOk());
  EXPECT_EQ(now.value().slot, block.block.slot);
  EXPECT_EQ(now.value().height, block.block.index);
}

} // namespace
