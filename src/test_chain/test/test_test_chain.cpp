// The in-process test chain (projects/test-chain): a client reads and writes it as it would a network's,
// and the test moves its clock instead of waiting for it.
#include "ledger/test_chain/TestChain.h"

#include "ledger/client/Client.h"
#include "ledger/ledger/AccountIds.h"
#include "ledger/operation/Operation.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <memory>
#include <thread>
#include <utility>
#include <vector>

using namespace pp;
using namespace pp::ledger;

namespace {

namespace op = operation;

constexpr uint64_t kFee = 10'000;

std::unique_ptr<TestChain> makeChain(TestChain::Options options = {}) {
  auto chain = TestChain::create(options);
  EXPECT_TRUE(chain) << (chain ? "" : chain.error().message);
  return chain ? std::move(chain.value()) : nullptr;
}

/** `amount` from `from` to `to`, its window opening at `now` (the chain's clock, or another). */
Ledger::Record transfer(const TestChain& chain, const TestChain::Account& from, uint64_t to, uint64_t amount,
                        int64_t now, const std::string& networkId) {
  op::Common common;
  common.networkId = networkId;
  common.genesisHash = chain.genesisHash();
  common.signers.account = from.id;
  common.signers.publicKeys = {from.publicKey};
  common.window = op::windowFrom(now, 600);
  common.createdAt = now;
  auto built = op::transfer(common, to, amount, kFee);
  EXPECT_TRUE(built) << (built ? "" : built.error().message);
  EXPECT_TRUE(op::sign(built.value(), from.privateKey));
  auto record = op::signedRecord(built.value());
  EXPECT_TRUE(record) << (record ? "" : record.error().message);
  return record.value();
}

int64_t balanceOf(Client& client, uint64_t id) {
  auto account = client.fetchUserAccount(id);
  EXPECT_TRUE(account) << (account ? "" : account.error().message);
  return account ? account.value().wallet.mBalances[AccountIds::ID_GENESIS] : -1;
}

size_t finalTransfersTo(Client& client, uint64_t id) {
  Client::TransfersToRequest request;
  request.accountId = id;
  auto page = client.fetchTransfersTo(request);
  EXPECT_TRUE(page) << (page ? "" : page.error().message);
  return page ? page.value().transfers.size() : 0;
}

TEST(TestChainTest, StartsWithItsAccountsFundedAndEveryBuiltInProgramOn) {
  TestChain::Options options;
  options.accounts = 3;
  options.balance = 5'000'000;
  auto chain = makeChain(options);
  ASSERT_TRUE(chain);
  Client client;
  client.setTransport(chain->transport());

  ASSERT_EQ(chain->accounts().size(), 3u);
  for (const auto& account : chain->accounts()) {
    EXPECT_EQ(balanceOf(client, account.id), 5'000'000);
  }
  auto meta = client.fetchGenesisMeta();
  ASSERT_TRUE(meta) << meta.error().message;
  EXPECT_FALSE(meta.value().config.programs.enabled.empty()) << "in force: the epoch it was set for has come";
  EXPECT_EQ(meta.value().config.networkId, "pp-test-chain");
  EXPECT_EQ(meta.value().config.finalitySeconds, 3600u) << "the bound every network keeps";
  auto block0 = client.fetchBlock(0);
  ASSERT_TRUE(block0);
  EXPECT_EQ(block0.value().hash, chain->genesisHash());
}

TEST(TestChainTest, ATransferIsTakenInTheNextBlockAndFinalOnceTheClockPassesTheBound) {
  auto chain = makeChain();
  ASSERT_TRUE(chain);
  Client client;
  client.setTransport(chain->transport());
  const auto& from = chain->accounts().at(0);
  const uint64_t to = chain->accounts().at(1).id;
  const int64_t before = balanceOf(client, to);
  const size_t finalBefore = finalTransfersTo(client, to);

  const int64_t sentAt = chain->now();
  const auto sent = client.submitTransaction(transfer(*chain, from, to, 700, chain->now(), chain->networkId()),
                                             std::chrono::seconds(5));
  ASSERT_TRUE(sent) << sent.error().message;
  auto block = chain->step();
  ASSERT_TRUE(block) << block.error().message;
  EXPECT_TRUE(std::any_of(block.value().block.records.begin(), block.value().block.records.end(),
                          [](const Ledger::Record& r) { return r.type == Ledger::T_DEFAULT; }))
      << "the transfer, beside what the chain adds itself (the beacon's seed reveal)";
  EXPECT_EQ(balanceOf(client, to), before + 700);
  EXPECT_EQ(finalTransfersTo(client, to), finalBefore) << "in a block, not final: an hour has not passed";

  auto final = chain->finalize();
  ASSERT_TRUE(final) << final.error().message;
  EXPECT_GE(chain->now(), block.value().block.finalAt);
  EXPECT_GE(chain->now(), sentAt + 3600 - 7) << "an hour after the block's slot began, a 7 s slot at most before";
  EXPECT_EQ(finalTransfersTo(client, to), finalBefore + 1) << "final once the clock passed its bound";
}

TEST(TestChainTest, NothingMovesByItself) {
  auto chain = makeChain();
  ASSERT_TRUE(chain);
  Client client;
  client.setTransport(chain->transport());
  const int64_t now = chain->now();
  auto tip = client.fetchBeaconState();
  ASSERT_TRUE(tip) << tip.error().message;
  std::this_thread::sleep_for(std::chrono::milliseconds(1500));
  EXPECT_EQ(chain->now(), now);
  auto later = client.fetchBeaconState();
  ASSERT_TRUE(later);
  EXPECT_EQ(later.value().nextBlockId, tip.value().nextBlockId);

  ASSERT_TRUE(chain->advance(600));
  EXPECT_EQ(chain->now(), now + 600);
  later = client.fetchBeaconState();
  ASSERT_TRUE(later);
  EXPECT_EQ(later.value().nextBlockId, tip.value().nextBlockId) << "a short move makes no block";

  // What the chain owes itself sealed (the beacon's seed reveal once due), then nothing: an error told apart from a
  // failure by its code.
  auto none = chain->step();
  for (int i = 0; none && i < 3; ++i) {
    none = chain->step();
  }
  ASSERT_FALSE(none) << "nothing pooled, no heartbeat due";
  EXPECT_EQ(none.error().code, TestChain::E_NOTHING_TO_SEAL) << none.error().message;
}

TEST(TestChainTest, ATransactionGoesByTheChainsClockAndItsNetworkIdOnly) {
  auto chain = makeChain();
  ASSERT_TRUE(chain);
  Client client;
  client.setTransport(chain->transport());
  const auto& from = chain->accounts().at(0);
  const uint64_t to = chain->accounts().at(1).id;
  ASSERT_TRUE(chain->advance(2 * 3600));

  // Signed on the wall clock, two hours behind the chain's: its window has ended there.
  const int64_t wall =
      std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
  const auto started = std::chrono::steady_clock::now();
  auto late =
      client.submitTransaction(transfer(*chain, from, to, 1, wall, chain->networkId()), std::chrono::seconds(5));
  ASSERT_FALSE(late);
  EXPECT_NE(late.error().message.find("validity window ended"), std::string::npos)
      << "the beacon goes by the chain's clock: " << late.error().message;
  EXPECT_LT(std::chrono::steady_clock::now() - started, std::chrono::seconds(5)) << "refused for good, not retried";

  // Signed for another network: no signature of it holds here.
  auto elsewhere =
      client.submitTransaction(transfer(*chain, from, to, 1, chain->now(), "another-network"), std::chrono::seconds(5));
  ASSERT_FALSE(elsewhere);
  EXPECT_NE(elsewhere.error().message.find("ignature"), std::string::npos) << elsewhere.error().message;

  auto taken = client.submitTransaction(transfer(*chain, from, to, 1, chain->now(), chain->networkId()),
                                        std::chrono::seconds(5));
  EXPECT_TRUE(taken) << taken.error().message;
}

// A TX_ADD refused by the beacon says why by its code: bytes the node never admits (E_TX_INVALID), refused
// by the chain's rules at its state (E_TX_REFUSED), done already (E_DUPLICATE_ID). A window not open
// yet keeps an unnamed refusal: it may open.
TEST(TestChainTest, ARefusedTransactionIsNamedByWhatItMeans) {
  auto chain = makeChain();
  ASSERT_TRUE(chain);
  Client client;
  client.setTransport(chain->transport());
  const auto& from = chain->accounts().at(0);
  const uint64_t to = chain->accounts().at(1).id;
  ASSERT_TRUE(chain->advance(2 * 3600));
  auto codeOf = [&client](const Ledger::Record& record) -> int32_t {
    auto sent = client.submitTransaction(record, std::chrono::seconds(5));
    EXPECT_FALSE(sent) << "taken";
    return sent ? 0 : sent.error().code;
  };

  Ledger::Record unreadable = transfer(*chain, from, to, 1, chain->now(), chain->networkId());
  unreadable.data = "not a transfer";
  EXPECT_EQ(codeOf(unreadable), Client::E_TX_INVALID);
  EXPECT_EQ(codeOf(transfer(*chain, from, to, 1, chain->now() - 3600, chain->networkId())), Client::E_TX_INVALID)
      << "its window ended";

  EXPECT_EQ(codeOf(transfer(*chain, from, to, 1, chain->now(), "another-network")), Client::E_TX_REFUSED)
      << "no signature of it holds here";
  EXPECT_EQ(codeOf(transfer(*chain, from, to, 1'000'000'000'000, chain->now(), chain->networkId())),
            Client::E_TX_REFUSED)
      << "more than it holds";

  EXPECT_EQ(codeOf(transfer(*chain, from, to, 1, chain->now() + 3600, chain->networkId())), Client::E_SERVER_ERROR)
      << "a window not open yet is not named";

  const Ledger::Record once = transfer(*chain, from, to, 1, chain->now(), chain->networkId());
  auto taken = client.submitTransaction(once, std::chrono::seconds(5));
  ASSERT_TRUE(taken) << taken.error().message;
  ASSERT_TRUE(chain->step());
  ASSERT_TRUE(chain->advance(7)); // a slot on: the block's slot is behind the next one's
  EXPECT_EQ(codeOf(once), Client::E_DUPLICATE_ID) << "the beacon names it, as a relay does";
}

TEST(TestChainTest, AConfigUpdateKeepsTheNetworkId) {
  TestChain::Options options;
  options.programsOn = false; // no update pending: one at a time
  auto chain = makeChain(options);
  ASSERT_TRUE(chain);
  auto renamed = chain->sendConfigUpdate([](GenesisAccountMeta& meta) { meta.config.networkId += "-other"; });
  ASSERT_FALSE(renamed) << "a config update naming another network is taken";
  EXPECT_NE(renamed.error().message.find("The network id is fixed at genesis"), std::string::npos)
      << renamed.error().message;

  auto kept = chain->sendConfigUpdate([](GenesisAccountMeta& meta) { meta.config.heartbeatSlots -= 1; });
  ASSERT_TRUE(kept) << kept.error().message;
  auto made = chain->step();
  ASSERT_TRUE(made) << made.error().message;
  EXPECT_TRUE(std::any_of(made.value().block.records.begin(), made.value().block.records.end(),
                          [](const Ledger::Record& record) { return record.type == Ledger::T_CONFIG; }));
}

/** What a run counts from genesis: each block's height and slot, the clock's slot. */
std::vector<std::pair<uint64_t, uint64_t>> countedFromGenesis(TestChain& chain, Client& client) {
  std::vector<std::pair<uint64_t, uint64_t>> out;
  auto meta = client.fetchGenesisMeta();
  EXPECT_TRUE(meta);
  auto state = client.fetchBeaconState();
  EXPECT_TRUE(state);
  for (uint64_t id = 0; state && meta && id < state.value().nextBlockId; ++id) {
    auto block = client.fetchBlock(id);
    EXPECT_TRUE(block);
    out.emplace_back(id, block ? block.value().block.slot : 0);
  }
  if (meta) {
    out.emplace_back(UINT64_MAX, static_cast<uint64_t>(chain.now() - meta.value().config.genesisTime));
  }
  return out;
}

// Two runs of the same test count the same from genesis (heights, slots, the blocks a long move makes):
// only the absolute times and what the keys sign differ.
TEST(TestChainTest, TwoRunsCountTheSameFromGenesis) {
  TestChain::Options options;
  options.slotsPerEpoch = 1000;
  std::vector<std::vector<std::pair<uint64_t, uint64_t>>> runs;
  for (int run = 0; run < 2; ++run) {
    auto chain = makeChain(options);
    ASSERT_TRUE(chain);
    Client client;
    client.setTransport(chain->transport());
    const auto sent = client.submitTransaction(
        transfer(*chain, chain->accounts().at(0), chain->accounts().at(1).id, 5, chain->now(), chain->networkId()),
        std::chrono::seconds(5));
    ASSERT_TRUE(sent) << sent.error().message;
    ASSERT_TRUE(chain->step());
    ASSERT_TRUE(chain->advance(3 * 7000 + 123));
    ASSERT_TRUE(chain->finalize());
    runs.push_back(countedFromGenesis(*chain, client));
    if (run == 0) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1100)); // the second starts at another wall time
    }
  }
  EXPECT_EQ(runs[0], runs[1]);
}

TEST(TestChainTest, ALongMoveKeepsTheChainLiveAcrossEpochs) {
  TestChain::Options options;
  options.slotsPerEpoch = 1000; // 7000 s epochs
  options.programsOn = false;
  auto chain = makeChain(options);
  ASSERT_TRUE(chain);
  Client client;
  client.setTransport(chain->transport());
  auto before = client.fetchBeaconState();
  ASSERT_TRUE(before);

  ASSERT_TRUE(chain->advance(3 * 7000));
  auto block = chain->step();
  ASSERT_TRUE(block) << block.error().message;
  EXPECT_GE(block.value().block.slot / 1000, 3u);
  auto after = client.fetchBeaconState();
  ASSERT_TRUE(after);
  EXPECT_GE(after.value().nextBlockId, before.value().nextBlockId + 3) << "the beacon's reveal in each epoch";
}

} // namespace
