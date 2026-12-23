// A beacon key change on the test chain (BEACON_AUTHORITY § Later generations, § Certificates out of band): a
// certificate committed in a block, and one held out of band. What a reader that checks the tip sees in each, and what
// it sees when a node keeps the certificate from it.

#include "ledger/chain/AuthorityTrail.h"
#include "ledger/chain/ClientVerify.h"
#include "ledger/test_chain/TestChain.h"

#include "ledger/client/Client.h"
#include "ledger/operation/Operation.h"

#include <gtest/gtest.h>

#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <utility>

using namespace pp;
using namespace pp::ledger;

namespace {

namespace op = operation;

class BeaconKeyChangeTest : public ::testing::Test {
protected:
  std::unique_ptr<TestChain> chain;
  Client client;
  Ledger::ChainNode genesis;

  void SetUp() override {
    TestChain::Options options;
    options.programsOn = false;
    auto made = TestChain::create(options);
    ASSERT_TRUE(made) << made.error().message;
    chain = std::move(made.value());
    client.setTransport(chain->transport());
    auto block0 = client.fetchBlock(0);
    ASSERT_TRUE(block0) << block0.error().message;
    genesis = block0.value();
  }

  /** The tip the beacon signed. */
  Client::SignedTip signedTip() {
    auto state = client.fetchBeaconState();
    EXPECT_TRUE(state && state.value().signedTip) << "a signed tip";
    return state && state.value().signedTip ? *state.value().signedTip : Client::SignedTip{};
  }

  /** The authority as a proof up to block `height` shows it, replayed from the pinned block 0. */
  std::optional<AuthorityTrail> trailAt(uint64_t height) {
    auto proof = client.fetchAuthorityProof(height);
    EXPECT_TRUE(proof) << (proof ? "" : proof.error().message);
    auto block = client.fetchBlock(height);
    EXPECT_TRUE(block) << (block ? "" : block.error().message);
    if (!proof || !block) {
      return std::nullopt;
    }
    auto trail = verify::authorityAt(genesis, chain->genesisHash(), proof.value(), height, block.value().block.epoch);
    EXPECT_TRUE(trail) << (trail ? "" : trail.error().message);
    if (!trail) {
      return std::nullopt;
    }
    return std::move(trail.value());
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

// A rotation committed in a block: the beacon signs with the new key from that block on, and a reader whose proof
// reaches it refuses the old key above it. A proof that stops below it shows generation 1 still in force, so the old
// key's tip verifies under it: a reader bounds each tip by the highest certificate any read showed, as one node can
// serve the proof without it.
TEST_F(BeaconKeyChangeTest, ARotationInABlockMovesTheTipToTheNewKey) {
  ASSERT_EQ(chain->beaconKeys().size(), 1u);
  const TestChain::BeaconKey first = chain->beaconKeys().front();
  EXPECT_EQ(first.generation, 1u);
  EXPECT_EQ(signedTip().generation, 1u);

  auto rotated = chain->rotateBeacon();
  ASSERT_TRUE(rotated) << rotated.error().message;
  const uint64_t certified = rotated.value().block.index;
  ASSERT_EQ(chain->beaconKeys().size(), 2u);
  const TestChain::BeaconKey second = chain->beaconKeys().back();
  EXPECT_EQ(second.generation, 2u);
  EXPECT_NE(second.publicKey, first.publicKey);
  const Client::SignedTip atCertificate = signedTip();
  EXPECT_EQ(atCertificate.height, certified);
  EXPECT_EQ(atCertificate.generation, 2u) << "the new key signs the block that commits its certificate";
  EXPECT_TRUE(atCertificate.verify(second.publicKey));

  const Ledger::ChainNode after = transferSealed();
  ASSERT_GT(after.block.index, certified);
  const Client::SignedTip tip = signedTip();
  EXPECT_EQ(tip.height, after.block.index);
  EXPECT_EQ(tip.generation, 2u);
  EXPECT_TRUE(tip.verify(second.publicKey));

  auto full = trailAt(tip.height);
  ASSERT_TRUE(full);
  EXPECT_EQ(full->beacon().generation, 2u);
  EXPECT_TRUE(full->verifyTip(tip)) << "the new key's tip";
  auto old = chain->signTip(first, tip.height);
  ASSERT_TRUE(old) << old.error().message;
  EXPECT_TRUE(old.value().verify(first.publicKey));
  EXPECT_FALSE(full->verifyTip(old.value())) << "the old key, superseded above the certifying block";
  auto lastOld = chain->signTip(first, certified - 1);
  ASSERT_TRUE(lastOld) << lastOld.error().message;
  EXPECT_FALSE(full->verifyTip(lastOld.value())) << "a trail checks a tip by the generation in force at its end";

  // The proof without the certificate: generation 1 in force at its end, the old key's tip taken.
  auto hidden = trailAt(certified - 1);
  ASSERT_TRUE(hidden);
  EXPECT_EQ(hidden->beacon().generation, 1u);
  EXPECT_TRUE(hidden->verifyTip(lastOld.value())) << "the old key's last block";
  EXPECT_TRUE(hidden->verifyTip(old.value())) << "the certificate kept from it";
  EXPECT_FALSE(hidden->verifyTip(tip)) << "and the new key's tip refused";

  // A statement the new key signs naming another block than the headers show final: signed, so only a reader's own
  // check of the named block refuses it.
  Client::SignedFinal wrong;
  wrong.networkId = chain->networkId();
  wrong.generation = tip.generation;
  wrong.tipHeight = tip.height;
  wrong.tipHash = tip.blockHash;
  wrong.hasFinal = true;
  wrong.finalHeight = 1;
  wrong.finalHash = std::string(32, 'x');
  wrong.finalSlot = 1;
  auto signedWrong = chain->signFinal(second, wrong);
  ASSERT_TRUE(signedWrong) << signedWrong.error().message;
  EXPECT_TRUE(signedWrong.value().verify(second.publicKey));
  EXPECT_TRUE(signedWrong.value().names(tip));
  EXPECT_FALSE(signedWrong.value().verify(first.publicKey));
  // Served in STATUS in place of the beacon's own, as a beacon that signs wrongly would.
  chain->serveFinal(signedWrong.value());
  auto served = client.fetchBeaconState();
  ASSERT_TRUE(served && served.value().signedFinal) << "served";
  EXPECT_EQ(*served.value().signedFinal, signedWrong.value());
  EXPECT_EQ(served.value().signedTip->height, tip.height) << "the tip as the beacon signed it";
  // Well formed for finalOfTip; the named block's hash, read by the reader, refuses it.
  auto named = verify::finalOfTip(*full, tip, *served.value().signedFinal);
  ASSERT_TRUE(named) << named.error().message;
  ASSERT_TRUE(named.value());
  auto block1 = client.fetchBlock(1);
  ASSERT_TRUE(block1) << block1.error().message;
  EXPECT_NE(named.value()->hash, block1.value().hash) << "not the chain's block 1";
  chain->serveFinal(std::nullopt);
  auto own = client.fetchBeaconState();
  ASSERT_TRUE(own) << own.error().message;
  EXPECT_FALSE(own.value().signedFinal && *own.value().signedFinal == signedWrong.value()) << "the beacon's own again";

  // A second rotation goes the same way.
  auto again = chain->rotateBeacon();
  ASSERT_TRUE(again) << again.error().message;
  EXPECT_EQ(chain->beaconKeys().back().generation, 3u);
  transferSealed();
  EXPECT_EQ(signedTip().generation, 3u);
}

// A takeover's certificate held out of band: the chain's beacon never sees it and goes on signing with the key in
// force; a reader that holds it refuses that key's tips above the cutover, one kept from it takes them.
TEST_F(BeaconKeyChangeTest, ACertificateHeldOutOfBandBoundsTheKeyInForce) {
  const TestChain::BeaconKey first = chain->beaconKeys().front();
  const uint64_t cutover = transferSealed().block.index;
  auto next = chain->certifyNextBeacon(cutover);
  ASSERT_TRUE(next) << next.error().message;
  EXPECT_EQ(next.value().key.generation, 2u);
  EXPECT_EQ(chain->beaconKeys().size(), 1u) << "nothing committed";

  transferSealed();
  const Client::SignedTip tip = signedTip();
  ASSERT_GT(tip.height, cutover);
  EXPECT_EQ(tip.generation, 1u) << "the beacon goes on with the key in force";

  auto kept = trailAt(tip.height);
  ASSERT_TRUE(kept);
  EXPECT_TRUE(kept->verifyTip(tip)) << "kept from the reader, the tip verifies";

  auto holding = trailAt(tip.height);
  ASSERT_TRUE(holding);
  auto accepted = holding->acceptOutOfBand(next.value().certificate);
  ASSERT_TRUE(accepted) << accepted.error().message;
  EXPECT_EQ(accepted.value().generation, 2u);
  EXPECT_EQ(accepted.value().cutoverHeight, cutover);
  EXPECT_FALSE(holding->verifyTip(tip)) << "above the cutover, the key in force is refused";
  auto atCutover = chain->signTip(first, cutover);
  ASSERT_TRUE(atCutover) << atCutover.error().message;
  EXPECT_TRUE(holding->verifyTip(atCutover.value())) << "at the cutover it still signs";
  auto newKey = chain->signTip(next.value().key, tip.height);
  ASSERT_TRUE(newKey) << newKey.error().message;
  EXPECT_FALSE(holding->verifyTip(newKey.value())) << "no block commits generation 2 yet";

  // A certificate without a cutover (a rotation's), held out of band, bounds nothing: the old key signs until it
  // commits.
  auto rotation = chain->certifyNextBeacon();
  ASSERT_TRUE(rotation) << rotation.error().message;
  auto loose = trailAt(tip.height);
  ASSERT_TRUE(loose);
  ASSERT_TRUE(loose->acceptOutOfBand(rotation.value().certificate));
  EXPECT_TRUE(loose->verifyTip(tip));
}

} // namespace
