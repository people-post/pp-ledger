// verify::finalUnderTip on the test chain (projects/finality FN009): what a client that takes no node's word reads as
// final, from a beacon-signed tip and the headers under it.

#include "ledger/chain/ClientVerify.h"
#include "ledger/chain/Genesis.h"
#include "ledger/test_chain/TestChain.h"

#include "ledger/client/Client.h"
#include "ledger/operation/Operation.h"

#include <gtest/gtest.h>

#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace pp;
using namespace pp::ledger;

namespace {

namespace op = operation;

/** What a verified read brings: the authority trail, the signed tip, and every block under it down to block 0. */
struct Read {
  AuthorityTrail trail;
  Client::SignedTip tip;
  std::vector<Ledger::ChainNode> blocks;
  /** The beacon's statement of the final block under `tip` (FN010), as STATUS serves it beside the tip. */
  std::optional<Client::SignedFinal> signedFinal;
};

class ClientFinalityTest : public ::testing::Test {
protected:
  std::unique_ptr<TestChain> chain;
  Client client;
  Ledger::ChainNode genesis;

  /** The chain each test starts with: programs off, the test chain's other defaults. */
  virtual TestChain::Options options() const {
    TestChain::Options options;
    options.programsOn = false;
    return options;
  }

  void SetUp() override {
    auto made = TestChain::create(options());
    ASSERT_TRUE(made) << made.error().message;
    chain = std::move(made.value());
    client.setTransport(chain->transport());
    auto block0 = client.fetchBlock(0);
    ASSERT_TRUE(block0) << block0.error().message;
    genesis = block0.value();
  }

  /** The tip the beacon signed, the blocks under it, and the trail from the pinned block 0 to it. */
  std::optional<Read> read() {
    auto state = client.fetchBeaconState();
    EXPECT_TRUE(state && state.value().signedTip) << "a signed tip";
    if (!state || !state.value().signedTip) {
      return std::nullopt;
    }
    const Client::SignedTip tip = *state.value().signedTip;
    std::vector<Ledger::ChainNode> blocks;
    for (uint64_t id = tip.height + 1; id-- > 0;) {
      auto block = client.fetchBlock(id);
      EXPECT_TRUE(block) << (block ? "" : block.error().message);
      if (!block) {
        return std::nullopt;
      }
      blocks.push_back(std::move(block.value()));
    }
    auto proof = client.fetchAuthorityProof(tip.height);
    EXPECT_TRUE(proof) << (proof ? "" : proof.error().message);
    if (!proof) {
      return std::nullopt;
    }
    auto trail =
        verify::authorityAt(genesis, chain->genesisHash(), proof.value(), tip.height, blocks.front().block.epoch);
    EXPECT_TRUE(trail) << (trail ? "" : trail.error().message);
    if (!trail) {
      return std::nullopt;
    }
    return Read{std::move(trail.value()), tip, std::move(blocks), state.value().signedFinal};
  }

  /** One transfer between the chain's accounts, sealed into the next block. */
  Ledger::ChainNode transferSealed() {
    const auto& from = chain->accounts().at(0);
    op::Common common;
    common.networkId = chain->networkId();
    common.genesisHash = chain->genesisHash();
    common.signers.account = from.id;
    common.signers.publicKeys = {from.publicKey};
    common.window = op::windowFrom(chain->now(), 600);
    common.createdAt = chain->now();
    auto built = op::transfer(common, chain->accounts().at(1).id, 500, 10'000);
    EXPECT_TRUE(built && op::sign(built.value(), from.privateKey));
    auto record = op::signedRecord(built.value());
    EXPECT_TRUE(record);
    EXPECT_TRUE(client.submitTransaction(record.value(), std::chrono::seconds(5)));
    auto block = chain->step();
    EXPECT_TRUE(block) << (block ? "" : block.error().message);
    return block ? block.value() : Ledger::ChainNode{};
  }
};

TEST_F(ClientFinalityTest, ABlockIsFinalOnceASignedTipPastItsFinalAtVouchesNotByTheClock) {
  const Ledger::ChainNode block = transferSealed();

  auto first = read();
  ASSERT_TRUE(first);
  auto final = verify::finalUnderTip(first->trail, first->tip, first->blocks);
  ASSERT_TRUE(final) << final.error().message;
  EXPECT_TRUE(!final.value() || final.value()->height < block.block.index) << "in a block, not final yet";

  // The clock past the block's finalAt, but no tip since: a client knows nothing more.
  ASSERT_TRUE(chain->finalize());
  ASSERT_GE(chain->now(), block.block.finalAt);
  auto same = read();
  ASSERT_TRUE(same);
  final = verify::finalUnderTip(same->trail, same->tip, same->blocks);
  ASSERT_TRUE(final) << final.error().message;
  EXPECT_TRUE(!final.value() || final.value()->height < block.block.index)
      << "the tip's own slot start decides, never the clock";

  // A slot on, a block sealed: a tip whose slot starts past the block's finalAt.
  ASSERT_TRUE(chain->advance(7));
  const Ledger::ChainNode later = transferSealed();
  auto next = read();
  ASSERT_TRUE(next);
  ASSERT_EQ(next->tip.height, later.block.index);
  final = verify::finalUnderTip(next->trail, next->tip, next->blocks);
  ASSERT_TRUE(final) << final.error().message;
  ASSERT_TRUE(final.value());
  EXPECT_GE(final.value()->height, block.block.index) << "final under the later tip";
  EXPECT_LT(final.value()->height, later.block.index) << "the tip itself is not final yet";
  const auto& found = next->blocks.at(next->tip.height - final.value()->height);
  EXPECT_EQ(final.value()->hash, found.hash);
  EXPECT_EQ(final.value()->slot, found.block.slot);
  EXPECT_EQ(final.value()->finalAt, found.block.finalAt);
  const auto& above = next->blocks.at(next->tip.height - final.value()->height - 1);
  EXPECT_GT(above.block.finalAt, final.value()->finalAt) << "the one above it is not final by the tip";
}

TEST_F(ClientFinalityTest, ItReadsOnlyWhatItCheckedItself) {
  transferSealed();
  auto r = read();
  ASSERT_TRUE(r);
  ASSERT_TRUE(verify::finalUnderTip(r->trail, r->tip, r->blocks));

  // A tip the beacon did not sign: its block hash changed, the signature over it no longer holds.
  Client::SignedTip forged = r->tip;
  forged.blockHash[0] = static_cast<char>(forged.blockHash[0] ^ 1);
  EXPECT_FALSE(verify::finalUnderTip(r->trail, forged, r->blocks)) << "an unsigned tip";

  // Blocks that are not the tip's: the tip's own left out.
  std::vector<Ledger::ChainNode> below(r->blocks.begin() + 1, r->blocks.end());
  EXPECT_FALSE(verify::finalUnderTip(r->trail, r->tip, below)) << "not from the tip down";

  // A header whose finalAt a relay moved earlier: its hash no longer holds.
  std::vector<Ledger::ChainNode> moved = r->blocks;
  moved.at(1).block.finalAt = 0;
  EXPECT_FALSE(verify::finalUnderTip(r->trail, r->tip, moved)) << "a finalAt changed";

  EXPECT_FALSE(verify::finalUnderTip(r->trail, r->tip, {})) << "no blocks";
}

TEST_F(ClientFinalityTest, ABlocksRecordsAreTheOnesItsHeaderCommits) {
  const Ledger::ChainNode block = transferSealed();
  ASSERT_FALSE(block.block.records.empty());
  auto r = read();
  ASSERT_TRUE(r);
  ASSERT_TRUE(verify::checkBlocksUnderTip(r->tip, r->blocks));

  // The header true, a record left out: the hash still holds, the body no longer does.
  std::vector<Ledger::ChainNode> leftOut = r->blocks;
  auto& served = leftOut.at(r->tip.height - block.block.index).block;
  served.records.pop_back();
  auto refused = verify::checkBlocksUnderTip(r->tip, leftOut);
  ASSERT_FALSE(refused) << "a record left out";
  EXPECT_NE(refused.error().message.find("txRoot"), std::string::npos) << refused.error().message;

  // Every record left out: not taken for a block with none.
  std::vector<Ledger::ChainNode> emptied = r->blocks;
  emptied.at(r->tip.height - block.block.index).block.records.clear();
  EXPECT_FALSE(verify::checkBlocksUnderTip(r->tip, emptied)) << "every record left out";

  // A record added: one the block never held.
  std::vector<Ledger::ChainNode> added = r->blocks;
  auto& grown = added.at(r->tip.height - block.block.index).block;
  grown.records.push_back(grown.records.back());
  EXPECT_FALSE(verify::checkBlocksUnderTip(r->tip, added)) << "a record added";

  // A record changed: its payload, then only a signature. The whole record is committed.
  std::vector<Ledger::ChainNode> changed = r->blocks;
  auto& payload = changed.at(r->tip.height - block.block.index).block.records.back().data;
  ASSERT_FALSE(payload.empty());
  payload.back() = static_cast<char>(payload.back() ^ 0x01);
  EXPECT_FALSE(verify::checkBlocksUnderTip(r->tip, changed)) << "a record's payload changed";

  std::vector<Ledger::ChainNode> resigned = r->blocks;
  auto& signatures = resigned.at(r->tip.height - block.block.index).block.records.back().signatures;
  ASSERT_FALSE(signatures.empty());
  ASSERT_FALSE(signatures.front().empty());
  signatures.front().back() = static_cast<char>(signatures.front().back() ^ 0x01);
  EXPECT_FALSE(verify::checkBlocksUnderTip(r->tip, resigned)) << "a record's signature changed";

  // Finality reads headers only: their records cleared, it still answers.
  std::vector<Ledger::ChainNode> headers = r->blocks;
  for (auto& node : headers) {
    node.block.records.clear();
  }
  EXPECT_TRUE(verify::finalUnderTip(r->trail, r->tip, headers));
}

TEST_F(ClientFinalityTest, TheTransfersInACheckedBlockAreTheOnesTheNodeLists) {
  const Ledger::ChainNode block = transferSealed();
  const uint64_t to = chain->accounts().at(1).id;
  auto r = read();
  ASSERT_TRUE(r);
  ASSERT_TRUE(verify::checkBlocksUnderTip(r->tip, r->blocks));
  const auto mine = verify::transfersTo(r->blocks.at(r->tip.height - block.block.index), to);
  ASSERT_EQ(mine.size(), 1u);
  EXPECT_EQ(mine[0].amount, 500u);
  EXPECT_EQ(mine[0].fromAccountId, chain->accounts().at(0).id);
  EXPECT_EQ(mine[0].height, block.block.index);
  EXPECT_EQ(mine[0].finalAt, block.block.finalAt);
  EXPECT_TRUE(verify::transfersTo(r->blocks.at(r->tip.height - block.block.index), to + 12345).empty());

  Client::TransfersToRequest request;
  request.accountId = to;
  request.fromHeight = block.block.index;
  request.throughTip = true;
  auto listed = client.fetchTransfersTo(request);
  ASSERT_TRUE(listed) << listed.error().message;
  ASSERT_EQ(listed.value().transfers.size(), 1u);
  const auto& theirs = listed.value().transfers[0];
  EXPECT_EQ(theirs.height, mine[0].height);
  EXPECT_EQ(theirs.index, mine[0].index);
  EXPECT_EQ(theirs.amount, mine[0].amount);
  EXPECT_EQ(theirs.meta, mine[0].meta);
  EXPECT_EQ(theirs.finalAt, mine[0].finalAt);
}

/** A chain with a new network's heartbeat (projects/finality FN011), about 5 minutes. */
class QuietChainFinalityTest : public ClientFinalityTest {
protected:
  TestChain::Options options() const override {
    TestChain::Options quiet = ClientFinalityTest::options();
    quiet.heartbeatSlots = chain_genesis::defaults::heartbeatSlots(quiet.slotDuration, quiet.slotsPerEpoch);
    return quiet;
  }
};

// The case FN011 is for: a payment, then nothing more to seal. With the epoch as the heartbeat, no block comes once
// the payment's bound has passed, so a client that checks waits for the next record or the epoch.
TEST_F(ClientFinalityTest, OnAQuietChainAnEpochHeartbeatSealsNothingOnceTheBoundHasPassed) {
  const Ledger::ChainNode block = transferSealed();
  ASSERT_TRUE(chain->finalize());
  auto none = chain->step();
  ASSERT_FALSE(none) << "a block before an epoch's heartbeat is due";
  EXPECT_EQ(none.error().code, TestChain::E_NOTHING_TO_SEAL) << none.error().message;
  auto r = read();
  ASSERT_TRUE(r);
  ASSERT_EQ(r->tip.height, block.block.index);
  auto final = verify::finalUnderTip(r->trail, r->tip, r->blocks);
  ASSERT_TRUE(final) << final.error().message;
  EXPECT_TRUE(!final.value() || final.value()->height < block.block.index) << "not final for a client that checks";
}

// With about 5 minutes, the next heartbeat after the bound makes the tip that vouches for the payment.
TEST_F(QuietChainFinalityTest, APaymentTurnsFinalByTheFirstHeartbeatPastItsBound) {
  const Ledger::ChainNode block = transferSealed();
  const uint64_t heartbeatSeconds = options().heartbeatSlots.value() * options().slotDuration;
  ASSERT_LE(heartbeatSeconds, chain_genesis::defaults::kHeartbeatSeconds + options().slotDuration);

  // The clock at the payment's finalAt, then a slot on: a block sealed in the slot that holds finalAt starts before
  // it and vouches for nothing more (FN009). On a network the heartbeats come every heartbeatSlots from the payment's
  // block; the test chain's jump skips those before the bound.
  ASSERT_TRUE(chain->finalize());
  ASSERT_TRUE(chain->advance(options().slotDuration));
  auto heartbeat = chain->step();
  ASSERT_TRUE(heartbeat) << heartbeat.error().message;
  EXPECT_EQ(heartbeat.value().block.index, block.block.index + 1) << "an empty block, the payment's bound past";
  EXPECT_LE(chain->now(), block.block.finalAt + static_cast<int64_t>(heartbeatSeconds))
      << "within a heartbeat of the bound";

  auto r = read();
  ASSERT_TRUE(r);
  ASSERT_EQ(r->tip.height, heartbeat.value().block.index);
  auto final = verify::finalUnderTip(r->trail, r->tip, r->blocks);
  ASSERT_TRUE(final) << final.error().message;
  ASSERT_TRUE(final.value());
  EXPECT_EQ(final.value()->height, block.block.index) << "final for a client that checks, by the heartbeat's tip";
}

// FN010: the beacon names the final block with each tip; a client checks the statement against the tip alone and
// reads the block FN009 finds from the headers.
TEST_F(ClientFinalityTest, TheBeaconsStatementNamesTheBlockTheHeadersShowFinal) {
  const Ledger::ChainNode block = transferSealed();
  for (int round = 0; round < 2; ++round) {
    auto r = read();
    ASSERT_TRUE(r);
    ASSERT_TRUE(r->signedFinal) << "served beside the tip";
    EXPECT_TRUE(r->signedFinal->names(r->tip));
    auto named = verify::finalOfTip(r->trail, r->tip, *r->signedFinal);
    ASSERT_TRUE(named) << named.error().message;
    auto found = verify::finalUnderTip(r->trail, r->tip, r->blocks);
    ASSERT_TRUE(found) << found.error().message;
    ASSERT_EQ(named.value().has_value(), found.value().has_value()) << "round " << round;
    if (found.value()) {
      EXPECT_EQ(named.value()->height, found.value()->height);
      EXPECT_EQ(named.value()->hash, found.value()->hash);
      EXPECT_EQ(named.value()->slot, found.value()->slot);
    }
    if (round == 0) {
      // Past the payment's bound and a block sealed: now the statement names a block at or above the payment's.
      ASSERT_TRUE(chain->finalize());
      ASSERT_TRUE(chain->advance(7));
      transferSealed();
    } else {
      ASSERT_TRUE(named.value());
      EXPECT_GE(named.value()->height, block.block.index);
    }
  }
}

TEST_F(ClientFinalityTest, AStatementCountsOnlyForTheTipItNamesSignedByItsKey) {
  transferSealed();
  ASSERT_TRUE(chain->finalize());
  ASSERT_TRUE(chain->advance(7));
  transferSealed();
  auto r = read();
  ASSERT_TRUE(r && r->signedFinal);
  const Client::SignedFinal& served = *r->signedFinal;
  ASSERT_TRUE(served.hasFinal);
  ASSERT_TRUE(verify::finalOfTip(r->trail, r->tip, served));

  Client::SignedFinal lowered = served;
  lowered.finalHeight -= 1;
  EXPECT_FALSE(verify::finalOfTip(r->trail, r->tip, lowered)) << "a field changed: the signature fails";
  Client::SignedFinal unsignedOne = served;
  unsignedOne.signature.clear();
  EXPECT_FALSE(verify::finalOfTip(r->trail, r->tip, unsignedOne)) << "unsigned";
  Client::SignedTip otherTip = r->tip;
  otherTip.height -= 1;
  EXPECT_FALSE(verify::finalOfTip(r->trail, otherTip, served)) << "an unsigned tip";
  EXPECT_FALSE(served.names(otherTip));

  // As STATUS carries it: the bytes read back to the same statement, the signature included.
  Client::SignedFinal back;
  ASSERT_TRUE(back.ltsFromString(served.ltsToString()));
  EXPECT_EQ(back, served);
  Client::BeaconState state;
  state.signedTip = r->tip;
  state.signedFinal = served;
  state.finalFault = 3;
  Client::BeaconState parsed;
  ASSERT_TRUE(parsed.ltsFromMeta(state.ltsToMeta()));
  ASSERT_TRUE(parsed.signedFinal);
  EXPECT_EQ(*parsed.signedFinal, served);
  EXPECT_EQ(parsed.finalFault, std::optional<uint64_t>(3));
}

} // namespace
