#include "ledger/program/Owner.h"

#include "ledger/common/Utilities.h"
#include "ledger/program/Bytes.h"
#include "ledger/program/Tree.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <optional>
#include <string>

namespace pp::ledger::program {
namespace {

std::string hex(const std::string& bytes) {
  static const char* digits = "0123456789abcdef";
  std::string out;
  for (unsigned char b : bytes) {
    out += digits[b >> 4];
    out += digits[b & 15];
  }
  return out;
}

std::string fill(char c) {
  return std::string(32, c);
}

bool has(const std::string& text, const std::string& part) {
  return text.find(part) != std::string::npos;
}

Authorization authorization(const std::string& key) {
  Authorization a;
  a.series = 4;
  a.domain = "example:balance";
  a.key = key;
  a.prevDebited = 5;
  a.decrease = 20;
  a.purpose = fill('u');
  return a;
}

TEST(AuthorizationTest, SignsVerifiesAndReadsBack) {
  const auto owner = utl::mlDsaGenerate();
  ASSERT_TRUE(owner);
  const auto other = utl::mlDsaGenerate();
  ASSERT_TRUE(other);
  Authorization a = authorization(Leaf::claimKey(fill('s'), utl::accountIdOf(owner.value().publicKey)));
  ASSERT_TRUE(a.sign(owner.value().privateKey));
  EXPECT_TRUE(a.verify(owner.value().publicKey));
  EXPECT_FALSE(a.verify(other.value().publicKey)) << "another key's";
  auto back = Authorization::decode(a.encode());
  ASSERT_TRUE(back) << back.error().message;
  EXPECT_EQ(back.value().id(), a.id());
  EXPECT_EQ(back.value().debitedAfter(), 25u);

  // A second signature over the same fields is the same authorization; another purpose is not.
  Authorization again = a;
  ASSERT_TRUE(again.sign(owner.value().privateKey));
  EXPECT_EQ(again.id(), a.id());
  Authorization elsewhere = a;
  elsewhere.purpose = fill('v');
  EXPECT_NE(elsewhere.id(), a.id());

  Authorization changed = a;
  changed.decrease = 21;
  EXPECT_FALSE(changed.verify(owner.value().publicKey)) << "signed fields can't change";
}

TEST(AuthorizationTest, LowersOnlyAnOwnedLeafByMoreThanZero) {
  Authorization a = authorization(Leaf::statementKey("example:balance", 1));
  EXPECT_TRUE(has(a.checkShape().error().message, "owned leaf"));
  a.key = std::string{'\x80', 'x'};
  EXPECT_TRUE(has(a.checkShape().error().message, "owned leaf"));
  a.key = Leaf::holdKey(fill('s'), fill('p'), fill('q'), 1000);
  EXPECT_TRUE(a.checkShape());
  a.decrease = 0;
  EXPECT_TRUE(has(a.checkShape().error().message, "more than 0"));
  a.decrease = 1;
  a.prevDebited = kMaxAmount;
  EXPECT_TRUE(has(a.checkShape().error().message, "2^63"));
}

TEST(OwnedTest, TheStateChainGivesOneSaltAPeriod) {
  const std::string state = fill('x');
  EXPECT_EQ(owned::stateAfter(state, 0), state);
  EXPECT_EQ(owned::stateAfter(state, 2), owned::nextState(owned::nextState(state)));
  EXPECT_NE(owned::saltOf(state), owned::nextState(state)) << "a salt doesn't give the next state";
}

TEST(OwnedTest, AListOpensToItsTotal) {
  const Leaf one = owned::creditEntry(owned::authCreditId(fill('a')), 40);
  const Leaf two = owned::creditEntry(owned::depositCreditId(9, 3), 2);
  auto list = Tree::build({one, two});
  ASSERT_TRUE(list);

  owned::ListOpening opened;
  opened.form = owned::ListOpening::Form::Two;
  opened.left = list.value().level(0).at(0);
  opened.right = list.value().level(0).at(1);
  auto root = opened.root();
  ASSERT_TRUE(root);
  EXPECT_EQ(root.value(), list.value().root());
  EXPECT_EQ(root.value().sum, 42u);
  auto back = owned::ListOpening::decode(opened.encode());
  ASSERT_TRUE(back);
  EXPECT_EQ(back.value().root().value(), list.value().root());

  auto single = Tree::build({one});
  ASSERT_TRUE(single);
  owned::ListOpening entry;
  entry.form = owned::ListOpening::Form::One;
  entry.entry = one;
  EXPECT_EQ(entry.root().value(), single.value().root());
  EXPECT_EQ(owned::ListOpening{}.root().value(), Node::empty());
  EXPECT_FALSE(owned::ListOpening::decode(std::string(1, '\x03')));
}

TEST(OwnedTest, IdsRebuildTheKeyAndNameItsOwner) {
  const auto payee = utl::mlDsaGenerate().value();
  const auto payer = utl::mlDsaGenerate().value();
  owned::Ids hold;
  hold.kind = Leaf::KIND_HOLD;
  hold.accountId = utl::accountIdOf(payee.publicKey);
  hold.payerId = utl::accountIdOf(payer.publicKey);
  hold.expirySlot = 150;
  const std::string salt(32, 's');
  EXPECT_EQ(hold.keyFor(salt), Leaf::holdKey(salt, hold.payerId, hold.accountId, 150));
  auto read = owned::Ids::decode(hold.encode());
  ASSERT_TRUE(read.isOk());
  EXPECT_EQ(read.value().keyFor(salt), hold.keyFor(salt));
  EXPECT_TRUE(hold.ownedBy(payee.publicKey, 0)) << "the payee, at any time";
  EXPECT_FALSE(hold.ownedBy(payer.publicKey, 150)) << "a period starting at expiry is not after it";
  EXPECT_TRUE(hold.ownedBy(payer.publicKey, 151));

  owned::Ids claim;
  claim.accountId = hold.accountId;
  EXPECT_EQ(claim.keyFor(salt), Leaf::claimKey(salt, claim.accountId));
  EXPECT_FALSE(claim.ownedBy(payer.publicKey, 1'000'000)) << "a claimable leaf has one owner";
  EXPECT_FALSE(owned::Ids::decode(std::string(1, '\x01') + std::string(32, 'x')).isOk()) << "a statement's kind";

  const std::string state(32, 'z');
  const auto keys = owned::chainKeys(claim, state, 3);
  ASSERT_EQ(keys.size(), 3u);
  EXPECT_EQ(keys[0], claim.keyFor(owned::saltOf(state)));
  EXPECT_EQ(keys[2], claim.keyFor(owned::saltOf(owned::stateAfter(state, 2))));
}

TEST(OwnedTest, APurposeOpensAndAHoldsPartiesConsent) {
  const auto payee = utl::mlDsaGenerate().value();
  const auto payer = utl::mlDsaGenerate().value();
  const auto stranger = utl::mlDsaGenerate().value();
  owned::PurposeOpening p;
  p.payee.kind = Leaf::KIND_HOLD;
  p.payee.accountId = utl::accountIdOf(payee.publicKey);
  p.payee.payerId = utl::accountIdOf(payer.publicKey);
  p.payee.expirySlot = 1'000;
  p.credited = 70;
  p.nonce = std::string(32, 'n');
  EXPECT_EQ(p.purpose(), owned::creditPurposeToHold(p.payee.payerId, p.payee.accountId, 1'000, 70, p.nonce));
  auto read = owned::PurposeOpening::decode(p.encode());
  ASSERT_TRUE(read.isOk());
  EXPECT_EQ(read.value().purpose(), p.purpose());

  const std::string credit = owned::authCreditId(std::string(32, 'a'));
  auto own = [&](const utl::MlDsaKeyPair& key, uint64_t series = 4) {
    owned::Consent c;
    c.publicKey = key.publicKey;
    c.signature = owned::signTyped(key.privateKey, owned::consentBytes(series, credit)).value();
    return c;
  };
  EXPECT_TRUE(own(payee).check(4, credit, p.payee, 0).isOk());
  EXPECT_TRUE(own(payer).check(4, credit, p.payee, 0).isOk()) << "either party of a hold";
  EXPECT_FALSE(own(stranger).check(4, credit, p.payee, 0).isOk());
  EXPECT_FALSE(own(payee, 5).check(4, credit, p.payee, 0).isOk()) << "another series";
  auto roundTrip = owned::Consent::decode(own(payee).encode());
  ASSERT_TRUE(roundTrip.isOk());
  EXPECT_TRUE(roundTrip.value().check(4, credit, p.payee, 0).isOk());

  owned::Consent delegated;
  delegated.publicKey = payee.publicKey;
  owned::Consent::Delegate d{stranger.publicKey, 50,
                             owned::signTyped(stranger.privateKey, owned::consentBytes(4, credit)).value()};
  delegated.signature = owned::signTyped(payee.privateKey, owned::delegationBytes(4, stranger.publicKey, 50)).value();
  delegated.delegate = d;
  EXPECT_TRUE(delegated.check(4, credit, p.payee, 50).isOk());
  EXPECT_FALSE(delegated.check(4, credit, p.payee, 51).isOk()) << "past its expiry";
  auto again = owned::Consent::decode(delegated.encode());
  ASSERT_TRUE(again.isOk());
  EXPECT_TRUE(again.value().check(4, credit, p.payee, 50).isOk());
}

TEST(OwnedTest, KnownAnswers) {
  // Computed apart from the code (docs/contracts/WIRE_SCHEMA.md § Programs: owned leaves).
  const std::string claim = Leaf::claimKey(fill('s'), fill('a'));
  EXPECT_EQ(hex(Leaf::leafStatementHash(claim, 40, 5, fill('l'), fill('o'))),
            "df81ea46418061e430800e3c3ee0b79897ade6f7f495bd8a16f7187b1e0f71ea");
  EXPECT_EQ(hex(Leaf::holdKey(fill('s'), fill('p'), fill('q'), 1000)),
            "0376e909061ff399601213897c03725db09c8b0f76189c38109251bd0d26c9858b");
  EXPECT_EQ(hex(owned::contentHash(5, fill('l'), 30, fill('r'), fill('c'))),
            "a555271121d141deff9bb0df7a9df31a888937050bddd1ab3d4f3559f42fa5e9");
  EXPECT_EQ(hex(owned::nextState(fill('x'))), "71dcecae3cbabeae670b7b5d03158ec3174e4f53a63992f1fb6f855d63368de2");
  EXPECT_EQ(hex(owned::saltOf(fill('x'))), "39e5cc25fbda626cd0bb6c85c3f5a4abb1a8f795b5e4eb1dca35d12f6bcf1415");
  EXPECT_EQ(hex(owned::creditPurposeToClaim(fill('q'), 70, fill('n'))),
            "8be3061605fcf4963fdf55c528c6842fbba0c2f05e480f8f482c0d309f0f433a");
  EXPECT_EQ(hex(owned::creditPurposeToHold(fill('p'), fill('q'), 1000, 70, fill('n'))),
            "b1e35099b5f30c2f9edcbdf79a323cd01066b1b747df2b2236a76744a35b6865");
  EXPECT_EQ(hex(owned::depositCreditId(9, 3)), "02b669961c1f2d3de716a6e6a8692ae14bcd9627fb85ed06e104f59d3de027b1f6");
  EXPECT_EQ(hex(authorization(claim).id()), "a8ad8fa2eeb61c55dc9047e04788491341ad7f1842abaa7bddab576d543b1f07");

  // The vault's bytes an owner and its holder make (WIRE_SCHEMA § The vault: hashes).
  const std::string hold = Leaf::holdKey(fill('s'), fill('p'), fill('q'), 1000);
  EXPECT_EQ(hex(owned::depositReference(fill('a'), fill('n'))),
            "cb118426a3685fcd3495b8aee12a4f258cbaa61c98bf2ed38735cdf61d6dce40");
  EXPECT_EQ(hex(owned::payoutPurpose(9, 400, 7)), "b3706e985c126a097b5695591b27078f196dabec4100473771b3e10319504ed8");
  EXPECT_EQ(hex(owned::debitOf(hold, 5)), "7d9cf3e2f45b273a124fab9d9216649a51664e3574397694439fece88e840d6c");
  EXPECT_EQ(hex(utl::sha256Raw(owned::redirectBytes(9, hold, 5, 7, 8))),
            "e2f24f160198e386068cb3e28a4303fe30e40da26ac90f5fd8f55b8147dc496a");
}

TEST(OwnedTest, ACreditListOpensToItsRootAndTotal) {
  for (size_t n : {0, 1, 3}) {
    std::vector<std::pair<std::string, uint64_t>> credits;
    for (size_t i = 0; i < n; ++i) {
      credits.emplace_back(owned::authCreditId(std::string(32, static_cast<char>('a' + (n - i)))), 10 * (i + 1));
    }
    auto list = owned::creditList(credits);
    ASSERT_TRUE(list.isOk());
    const auto root = owned::openingOf(list.value()).root();
    ASSERT_TRUE(root.isOk());
    EXPECT_EQ(root.value(), list.value().root()) << n << " credits";
  }
}

TEST(OwnedTest, TheSumRuleNeverWraps) {
  constexpr uint64_t kMax = UINT64_MAX;
  EXPECT_EQ(owned::wideSum(kMax, 1), (owned::Wide{1, 0}));
  EXPECT_LT(owned::wideSum(kMax, 0), owned::wideSum(1, kMax));
  EXPECT_TRUE(owned::keepsSumRule(640, 0, 590, 50));
  EXPECT_FALSE(owned::keepsSumRule(640, 0, 590, 40));
  EXPECT_FALSE(owned::keepsSumRule(kMax, 1, 0, 0)) << "2^64 is not 0";
  EXPECT_TRUE(owned::keepsSumRule(kMax, 1, kMax, 1));
  EXPECT_EQ(owned::creditedBeforeFor(640, 0, 50), std::optional<uint64_t>(590));
  EXPECT_EQ(owned::creditedBeforeFor(kMax, 1, 1), std::optional<uint64_t>(kMax));
  EXPECT_EQ(owned::creditedBeforeFor(kMax, 2, 1), std::nullopt) << "past a u64";
  EXPECT_EQ(owned::creditedBeforeFor(5, 0, 6), std::nullopt) << "credits above the total";
}

} // namespace
} // namespace pp::ledger::program
