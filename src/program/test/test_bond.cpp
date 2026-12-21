#include "TestWorld.h"

#include "ledger/common/Utilities.h"
#include "ledger/program/Bond.h"
#include "ledger/program/BuiltIn.h"
#include "ledger/program/Bytes.h"
#include "ledger/program/Challenge.h"
#include "ledger/program/Distribution.h"
#include "ledger/program/Owner.h"
#include "ledger/program/Series.h"
#include "ledger/program/Statement.h"
#include "ledger/program/Tree.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace pp::ledger::program {
namespace {

using test::World;

constexpr uint64_t kOwner = AccountIds::ID_FIRST_USER + 1;
constexpr uint64_t kProver = AccountIds::ID_FIRST_USER + 2;
constexpr uint64_t kClaimant = AccountIds::ID_FIRST_USER + 3;
constexpr uint64_t kElsewhere = AccountIds::ID_FIRST_USER + 4;
constexpr uint64_t kSeries = AccountIds::ID_FIRST_USER + 100;
constexpr uint64_t kBond = AccountIds::ID_FIRST_USER + 101;
constexpr uint64_t kNew = AccountIds::ID_FIRST_USER + 200;
constexpr uint64_t kStake = 10'000;
/** What a series is funded with: rent of 3 a day, a month ahead (PG046). */
constexpr uint64_t kSeriesRent = 90; // and a bond's, above its stake (PG047)
constexpr std::string_view kDomain = "example:balance";

bool has(const std::string& text, const std::string& part) {
  return text.find(part) != std::string::npos;
}

std::string bytes32(char fill) {
  return std::string(32, fill);
}

utl::MlDsaKeyPair keyPair() {
  auto keys = utl::mlDsaGenerate();
  EXPECT_TRUE(keys.isOk());
  return keys.value();
}

/**
 * An owner with a series and its bond, a claimant, and a prover: the series commits a tree of two
 * claimable leaves (600 and 400) and one statement leaf.
 */
struct Scene {
  World w;
  utl::MlDsaKeyPair ownerKey = keyPair();
  utl::MlDsaKeyPair claimantKey = keyPair();
  utl::MlDsaKeyPair otherKey = keyPair();
  series::Terms seriesTerms;
  bond::Terms bondTerms;
  std::string salt = bytes32('s');
  Statement first = statement(1, bytes32('1'));

  explicit Scene(uint64_t shardLeaves = 4) {
    w.network.slotDuration = 5;
    w.network.maxPledges = 4;
    w.network.params[BuiltIn::SERIES] = series::Params{30, 3600, 86'400, 100}.encode();
    w.network.params[BuiltIn::BOND] = bond::Params{3600, 1, 3600, 1'000}.encode();
    w.network.params[BuiltIn::CHALLENGE] = challenge::Params{100, 3600}.encode();
    w.network.params[BuiltIn::DISTRIBUTION] = distribution::Params{shardLeaves}.encode();
    w.network.renewalSeconds = 86'400;
    w.network.networkId = "test-net";
    w.now.slot = 50;
    w.user(kOwner, 100'000, {ownerKey.publicKey});
    w.user(kProver, 1'000);
    w.user(kClaimant, 0, {claimantKey.publicKey});
    w.user(kElsewhere, 0);
    w.user(AccountIds::ID_RECYCLE, 0);
    w.user(AccountIds::ID_FEE, 0);

    // The series first, then the bond that binds its terms (PG045, PG046).
    seriesTerms.owner = kOwner;
    seriesTerms.startSlot = 100;
    seriesTerms.periodSlots = 100;
    seriesTerms.deadlineSlots = 10;
    seriesTerms.graceSlots = 720;
    seriesTerms.kept = 3;
    seriesTerms.domain = std::string(kDomain);
    seriesTerms.bond = kBond;
    seriesTerms.lateFee = 100;
    NewAccount series{BuiltIn::SERIES,
                      seriesTerms.encode(),
                      AccountIds::ID_RECYCLE,
                      seriesTerms.capacityNeeded(w.network.maxPledges),
                      kSeriesRent, // its rent through every window (PG046)
                      0};
    EXPECT_EQ(w.make(kOwner, kSeries, series), "");

    bondTerms.owner = kOwner;
    bondTerms.series = kSeries;
    bondTerms.keys = {ownerKey.publicKey};
    bondTerms.proverShare = 1'000; // 10 %
    bondTerms.releaseDelaySlots = 720;
    bondTerms.rentPeriods = 1;
    bondTerms.checkWindowSlots = 720;
    bondTerms.seriesTerms = series::termsHash(seriesTerms.encode());
    NewAccount bond{BuiltIn::BOND,          bondTerms.encode(),
                    AccountIds::ID_RECYCLE, bond::capacityNeeded(bondTerms),
                    kStake + kSeriesRent,   kStake};
    EXPECT_EQ(w.make(kOwner, kBond, bond), "");
  }

  Statement statement(uint64_t sequence, const std::string& contentHash) const {
    Statement s;
    s.domain = std::string(kDomain);
    s.sequence = sequence;
    s.contentHash = contentHash;
    EXPECT_TRUE(s.sign(ownerKey.privateKey).isOk());
    return s;
  }
  Leaf claimLeaf(const std::string& publicKey, uint64_t amount) const {
    return Leaf{Leaf::claimKey(salt, utl::accountIdOf(publicKey)), bytes32('c'), amount};
  }
  Leaf statementLeaf(const Statement& s) const {
    return Leaf{Leaf::statementKey(s.domain, s.sequence), s.contentHash, 0};
  }
  static Tree tree(std::vector<Leaf> leaves) {
    std::sort(leaves.begin(), leaves.end(), [](const Leaf& a, const Leaf& b) { return a.key < b.key; });
    auto built = Tree::build(leaves);
    EXPECT_TRUE(built.isOk()) << built.error().message;
    return built.value();
  }
  static size_t indexOf(const Tree& tree, const Leaf& leaf) {
    for (size_t i = 0; i < tree.leaves().size(); ++i) {
      if (tree.leaves()[i].key == leaf.key) {
        return i;
      }
    }
    ADD_FAILURE() << "no such leaf";
    return 0;
  }
  /** The standard tree: the claimant's 600, another key's 400, and statement 1. */
  Tree standard() const {
    return tree({claimLeaf(claimantKey.publicKey, 600), claimLeaf(otherKey.publicKey, 400), statementLeaf(first)});
  }
  /** Commits `tree` for the next period, at its end. */
  std::string commit(const Tree& t, uint64_t lastSequence, bool final = false) {
    const auto read = series::State::read(seriesTerms, w.state(kSeries));
    w.now.slot = *seriesTerms.endOf(read.value().next);
    series::Commit c{t.root().hash, t.root().sum, t.depth(), lastSequence, final};
    return w.call(kOwner, kSeries, series::M_COMMIT, c.encode());
  }
  bond::State bondState() const { return bond::State::read(w.state(kBond)).value(); }
  /** The newest kept commitment's slot, or none. */
  uint64_t newestSlot() const {
    const auto read = series::State::read(seriesTerms, w.state(kSeries));
    return read.value().kept.empty() ? 0 : read.value().kept.back().slot;
  }
  /** Settles the bond as anyone, once the newest commitment stood the window. */
  std::string settle(std::vector<Node> shards = {}, uint64_t caller = kElsewhere) {
    w.now.slot = std::max(w.now.slot, newestSlot() + bondTerms.checkWindowSlots + 1);
    bond::Settlement settlement;
    settlement.shards = std::move(shards);
    return w.call(caller, kBond, bond::M_SETTLE, settlement.encode());
  }
};

std::string slashFor(bond::Fault fault, uint64_t challenge = 0) {
  bond::Slash s;
  s.fault = fault;
  s.challenge = challenge;
  return s.encode();
}

std::string settlementOf(std::vector<Node> shards = {}) {
  bond::Settlement s;
  s.shards = std::move(shards);
  return s.encode();
}

// --- the bond ---

TEST(BondTest, CreationKeepsToTheNetworksBounds) {
  Scene s;
  auto check = [&](const std::function<void(bond::Terms&, NewAccount&)>& change, uint64_t creator = kOwner) {
    bond::Terms t = s.bondTerms;
    NewAccount account{BuiltIn::BOND,    {}, AccountIds::ID_RECYCLE, bond::capacityNeeded(s.bondTerms),
                       10 + kSeriesRent, 10};
    change(t, account);
    if (account.terms.empty()) {
      account.terms = t.encode();
    }
    test::Frame reader(s.w, creator, creator, true, 0);
    auto done = bond::Program().checkCreate(Creation{
        account, kBond, creator, true, s.w.now, s.w.network, [&reader](uint64_t id) { return reader.readAccount(id); },
        [&reader](const NewAccount& asked) { return reader.rentOf(asked); }});
    return done ? std::string() : done.error().message;
  };
  EXPECT_EQ(check([](bond::Terms&, NewAccount&) {}), "");
  EXPECT_NE(check([](bond::Terms&, NewAccount&) {}, kProver), "") << "made by its owner";
  EXPECT_NE(check([](bond::Terms&, NewAccount& a) { a.held = 0; }), "") << "stakes nothing";
  EXPECT_TRUE(has(check([](bond::Terms&, NewAccount& a) { a.onEnd = kOwner; }), "recycle"))
      << "an owner who stopped paying rent would get the stake back";
  EXPECT_NE(check([](bond::Terms& t, NewAccount&) { t.keys.clear(); }), "");
  EXPECT_NE(check([](bond::Terms& t, NewAccount&) { t.keys = {"short"}; }), "");
  EXPECT_NE(check([](bond::Terms& t, NewAccount&) { t.faults = 0; }), "");
  EXPECT_NE(check([](bond::Terms& t, NewAccount&) { t.faults = 0x08; }), "");
  EXPECT_TRUE(has(check([](bond::Terms& t, NewAccount&) { t.proverShare = 1'001; }), "at most 1000"))
      << "a holder naming a full share and slashing itself would get its stake back (PG038)";
  EXPECT_TRUE(has(check([](bond::Terms& t, NewAccount&) { t.checkWindowSlots = 719; }), "check window"));
  EXPECT_TRUE(has(check([](bond::Terms& t, NewAccount&) { t.releaseDelaySlots = 719; }), "720"));
  EXPECT_NE(check([](bond::Terms& t, NewAccount&) { t.rentPeriods = 0; }), "");
  EXPECT_NE(check([](bond::Terms&, NewAccount& a) { a.capacity -= 1; }), "");
  EXPECT_NE(check([](bond::Terms&, NewAccount& a) { a.terms = "x"; }), "");
}

TEST(BondTest, EquivocationPaysTheProverAndTheRestIntoADistribution) {
  Scene s;
  const Tree t = s.standard();
  ASSERT_EQ(s.commit(t, 1), "");

  const Statement a = s.statement(2, bytes32('a'));
  const Statement b = s.statement(2, bytes32('b'));
  bond::Slash slash;
  slash.fault = bond::Fault::Equivocation;
  slash.first = a;
  slash.second = a;
  EXPECT_TRUE(has(s.w.call(kProver, kBond, bond::M_SLASH, slash.encode()), "two contents")) << "the same statement";
  slash.second = s.statement(3, bytes32('b'));
  EXPECT_NE(s.w.call(kProver, kBond, bond::M_SLASH, slash.encode()), "") << "another sequence";
  Statement foreign = b;
  ASSERT_TRUE(foreign.sign(s.otherKey.privateKey).isOk());
  slash.second = foreign;
  EXPECT_TRUE(has(s.w.call(kProver, kBond, bond::M_SLASH, slash.encode()), "one of the bond's keys"));

  slash.second = b;
  ASSERT_EQ(s.w.call(kProver, kBond, bond::M_SLASH, slash.encode()), "");
  EXPECT_EQ(s.w.balance(kProver), 1'000 + 1'000) << "10 % of the stake, at once";
  EXPECT_EQ(s.bondState().status, bond::Status::Slashed);
  EXPECT_EQ(s.w.state(kBond).held, 9'000u) << "the rest waits for settle";
  EXPECT_TRUE(has(s.w.call(kProver, kBond, bond::M_SLASH, slash.encode()), "slashed")) << "once";

  // The rest, once every kept commitment stood the check window: anyone settles.
  const uint64_t windowEnd = s.newestSlot() + 720;
  s.w.now.slot = windowEnd;
  EXPECT_TRUE(has(s.w.call(kElsewhere, kBond, bond::M_SETTLE, settlementOf()), "check window runs to slot"));
  s.w.newIds = {kNew};
  ASSERT_EQ(s.settle(), "");
  EXPECT_EQ(s.bondState().status, bond::Status::Settled);
  ASSERT_EQ(s.w.created.size(), 1u);
  const auto made = distribution::Terms::decode(s.w.state(kNew).terms).value();
  EXPECT_EQ(made.root, t.root().hash) << "the last good commitment";
  EXPECT_EQ(made.total, 1'000u);
  EXPECT_EQ(made.pot, 9'000u - 3) << "the rest, less a period's rent";
  EXPECT_EQ(s.w.state(kNew).held, made.pot);
  EXPECT_EQ(s.w.balance(kNew), 9'000);
  EXPECT_EQ(s.w.state(kNew).onEnd, AccountIds::ID_RECYCLE) << "what holders leave unclaimed is recycled";
  EXPECT_EQ(s.w.balance(kBond), static_cast<int64_t>(kSeriesRent)) << "nothing slashed stays in the bond: its rent";

  s.w.newIds = {kNew + 1};
  EXPECT_TRUE(has(s.settle(), "settled")) << "once";
}

TEST(BondTest, ASlashedBondsSeriesCommitsNoMore) {
  Scene s;
  ASSERT_EQ(s.commit(s.standard(), 1), "");
  bond::Slash slash;
  slash.fault = bond::Fault::Equivocation;
  slash.first = s.statement(5, bytes32('a'));
  slash.second = s.statement(5, bytes32('b'));
  ASSERT_EQ(s.w.call(kProver, kBond, bond::M_SLASH, slash.encode()), "");
  EXPECT_TRUE(has(s.commit(s.standard(), 1), "slashed")) << "committing on would put the settlement off";
}

TEST(BondTest, AClaimIsPaidOnceFromAnAccountOrWithTheKey) {
  Scene s;
  const Tree t = s.standard();
  ASSERT_EQ(s.commit(t, 1), "");
  bond::Slash slash;
  slash.fault = bond::Fault::Equivocation;
  slash.first = s.statement(5, bytes32('a'));
  slash.second = s.statement(5, bytes32('b'));
  ASSERT_EQ(s.w.call(kProver, kBond, bond::M_SLASH, slash.encode()), "");
  s.w.newIds = {kNew};
  ASSERT_EQ(s.settle(), "");
  const uint64_t pot = 8'997;

  // From the claimant's own account: the transaction's signature is the proof.
  const Leaf mine = s.claimLeaf(s.claimantKey.publicKey, 600);
  distribution::Claim claim;
  claim.form = distribution::ClaimForm::Account;
  claim.salt = s.salt;
  claim.contentHash = mine.contentHash;
  claim.amount = 600;
  claim.path = t.path(Scene::indexOf(t, mine));
  EXPECT_TRUE(has(s.w.call(kClaimant, kNew, distribution::M_CLAIM, claim.encode()), "did not sign"));
  s.w.signedKeys = {s.claimantKey.publicKey};
  distribution::Claim more = claim;
  more.amount = 601;
  EXPECT_TRUE(has(s.w.call(kClaimant, kNew, distribution::M_CLAIM, more.encode()), "not in"));
  ASSERT_EQ(s.w.call(kClaimant, kNew, distribution::M_CLAIM, claim.encode()), "");
  EXPECT_EQ(s.w.balance(kClaimant), static_cast<int64_t>(pot * 600 / 1'000));
  EXPECT_TRUE(has(s.w.call(kClaimant, kNew, distribution::M_CLAIM, claim.encode()), "was claimed"));
  // Another account holding no such key can't take it.
  s.w.signedKeys.clear();
  EXPECT_NE(s.w.call(kProver, kNew, distribution::M_CLAIM, claim.encode()), "");

  // With the key: anyone sends it, the key's signature names where it goes.
  const Leaf theirs = s.claimLeaf(s.otherKey.publicKey, 400);
  distribution::Claim keyed;
  keyed.form = distribution::ClaimForm::Key;
  keyed.salt = s.salt;
  keyed.contentHash = theirs.contentHash;
  keyed.amount = 400;
  keyed.path = t.path(Scene::indexOf(t, theirs));
  keyed.publicKey = s.otherKey.publicKey;
  keyed.destination = kElsewhere;
  auto sign = [&](uint64_t destination) {
    auto sig = utl::mlDsaSign(s.otherKey.privateKey,
                              distribution::Claim::signedBytes("test-net", kNew, keyed.path.index, destination));
    return std::string(1, '\x01') + sig.value();
  };
  keyed.signature = sign(kProver);
  EXPECT_TRUE(has(s.w.call(kProver, kNew, distribution::M_CLAIM, keyed.encode()), "signature"))
      << "signed for another destination";
  keyed.signature = sign(kElsewhere);
  auto read = distribution::Claim::decode(keyed.encode());
  ASSERT_TRUE(read.isOk()) << read.error().message;
  ASSERT_EQ(s.w.call(kProver, kNew, distribution::M_CLAIM, keyed.encode()), "");
  EXPECT_EQ(s.w.balance(kElsewhere), static_cast<int64_t>(pot * 400 / 1'000));
  EXPECT_EQ(s.w.state(kNew).held, pot - pot * 600 / 1'000 - pot * 400 / 1'000) << "rounding stays in the pot";
  EXPECT_EQ(s.w.state(kNew).storage.at("claimed").size(), 1u) << "a bit a leaf";
}

TEST(BondTest, AHoldIsClaimedByItsPayer) {
  Scene s;
  // A hold the claimant paid into for the other key's account, beside the standard leaves (PG034).
  const std::string payer = utl::accountIdOf(s.claimantKey.publicKey);
  const std::string payee = utl::accountIdOf(s.otherKey.publicKey);
  const Leaf hold{Leaf::holdKey(s.salt, payer, payee, 5'000), bytes32('h'), 500};
  const Tree t = Scene::tree({s.claimLeaf(s.otherKey.publicKey, 500), hold, s.statementLeaf(s.first)});
  ASSERT_EQ(s.commit(t, 1), "");
  bond::Slash slash;
  slash.fault = bond::Fault::Equivocation;
  slash.first = s.statement(5, bytes32('a'));
  slash.second = s.statement(5, bytes32('b'));
  ASSERT_EQ(s.w.call(kProver, kBond, bond::M_SLASH, slash.encode()), "");
  s.w.newIds = {kNew};
  ASSERT_EQ(s.settle(), "");
  const uint64_t pot = 8'997;

  distribution::Claim claim;
  claim.form = distribution::ClaimForm::Account;
  claim.salt = s.salt;
  claim.kind = Leaf::KIND_HOLD;
  claim.payeeId = payee;
  claim.expirySlot = 5'000;
  claim.contentHash = hold.contentHash;
  claim.amount = 500;
  claim.path = t.path(Scene::indexOf(t, hold));
  auto read = distribution::Claim::decode(claim.encode());
  ASSERT_TRUE(read.isOk()) << read.error().message;
  EXPECT_EQ(read.value().payeeId, payee);
  EXPECT_EQ(read.value().expirySlot, 5'000u);

  // The payee's key rebuilds another key: the hold isn't theirs to claim.
  distribution::Claim byPayee = claim;
  byPayee.form = distribution::ClaimForm::Key;
  byPayee.publicKey = s.otherKey.publicKey;
  byPayee.destination = kElsewhere;
  byPayee.signature = std::string(1, '\x01') +
                      utl::mlDsaSign(s.otherKey.privateKey,
                                     distribution::Claim::signedBytes("test-net", kNew, byPayee.path.index, kElsewhere))
                          .value();
  EXPECT_TRUE(has(s.w.call(kProver, kNew, distribution::M_CLAIM, byPayee.encode()), "not in"));
  // Another expiry rebuilds another key.
  s.w.signedKeys = {s.claimantKey.publicKey};
  distribution::Claim later = claim;
  later.expirySlot = 5'001;
  EXPECT_TRUE(has(s.w.call(kClaimant, kNew, distribution::M_CLAIM, later.encode()), "not in"));
  // As a plain claim, the payer's key names no leaf.
  distribution::Claim plain = claim;
  plain.kind = Leaf::KIND_CLAIM;
  EXPECT_TRUE(has(s.w.call(kClaimant, kNew, distribution::M_CLAIM, plain.encode()), "not in"));
  ASSERT_EQ(s.w.call(kClaimant, kNew, distribution::M_CLAIM, claim.encode()), "");
  EXPECT_EQ(s.w.balance(kClaimant), static_cast<int64_t>(pot * 500 / 1'000));
  EXPECT_TRUE(has(s.w.call(kClaimant, kNew, distribution::M_CLAIM, claim.encode()), "was claimed"));

  // A claim of another kind doesn't read.
  std::string bytes = claim.encode();
  bytes[2 + 32] = 0x01;
  EXPECT_FALSE(distribution::Claim::decode(bytes).isOk());
}

TEST(BondTest, AMissedCommitmentIsSlashedOnceItsGraceIsFinal) {
  Scene s;
  ASSERT_EQ(s.commit(s.standard(), 1), "");
  const uint64_t graceEnd = *s.seriesTerms.graceEndOf(1);
  s.w.now.slot = graceEnd + 900;
  s.w.finalized = graceEnd;
  EXPECT_TRUE(has(s.w.call(kProver, kBond, bond::M_SLASH, slashFor(bond::Fault::Missed)), "not missed"))
      << "a commitment could still be in a block that isn't final";
  s.w.finalized = graceEnd + 1;
  ASSERT_EQ(s.w.call(kProver, kBond, bond::M_SLASH, slashFor(bond::Fault::Missed)), "");
  EXPECT_EQ(s.w.balance(kProver), 2'000);
}

TEST(BondTest, WithNothingCommittedOrAnAccountNamedTheRestGoesThere) {
  Scene s;
  const uint64_t graceEnd = *s.seriesTerms.graceEndOf(0);
  s.w.finalized = graceEnd + 1;
  ASSERT_EQ(s.w.call(kProver, kBond, bond::M_SLASH, slashFor(bond::Fault::Missed)), "");
  ASSERT_EQ(s.settle(), "") << "nothing committed: no window to wait for";
  EXPECT_EQ(s.w.balance(AccountIds::ID_RECYCLE), 9'000) << "no tree: recycled";

  Scene p;
  bond::Terms terms = p.bondTerms;
  terms.payTo = kElsewhere;
  terms.faults = 0x02; // missed only
  NewAccount account{BuiltIn::BOND,        terms.encode(), AccountIds::ID_RECYCLE, bond::capacityNeeded(terms),
                     kStake + kSeriesRent, kStake};
  p.w.accounts.erase(kBond);
  ASSERT_EQ(p.w.make(kOwner, kBond, account), "");
  bond::Slash slash;
  slash.fault = bond::Fault::Equivocation;
  slash.first = p.statement(5, bytes32('a'));
  slash.second = p.statement(5, bytes32('b'));
  EXPECT_TRUE(has(p.w.call(kProver, kBond, bond::M_SLASH, slash.encode()), "not slashed for fault 1"));
  p.w.finalized = graceEnd + 1;
  ASSERT_EQ(p.w.call(kProver, kBond, bond::M_SLASH, slashFor(bond::Fault::Missed)), "");
  ASSERT_EQ(p.settle(), "");
  EXPECT_EQ(p.w.balance(kElsewhere), 9'000);
}

TEST(BondTest, ADeepTreeIsSplitIntoShardsByItsNodes) {
  Scene s(2); // a shard is 2 leaves deep: depth 1
  std::vector<Leaf> leaves;
  for (char c : std::string("abcde")) {
    leaves.push_back(Leaf{std::string{'\x80', c}, bytes32(c), 100});
  }
  const Tree t = Scene::tree(leaves); // 5 leaves: depth 3, 4 nodes at depth 1 (the last is padding)
  ASSERT_EQ(s.commit(t, 1), "");
  bond::Slash slash;
  slash.fault = bond::Fault::Equivocation;
  slash.first = s.statement(5, bytes32('a'));
  slash.second = s.statement(5, bytes32('b'));
  ASSERT_EQ(s.w.call(kProver, kBond, bond::M_SLASH, slash.encode()), "");

  s.w.newIds = {kNew, kNew + 1, kNew + 2};
  EXPECT_TRUE(has(s.settle(), "shard nodes")) << "none given";
  ASSERT_EQ(t.level(2).size(), 2u);
  s.w.newIds = {kNew, kNew + 1, kNew + 2};
  EXPECT_TRUE(has(s.settle(t.level(2)), "shard nodes")) << "the wrong level";
  const std::vector<Node> shards = t.level(1);
  ASSERT_EQ(shards.size(), 4u);
  std::vector<Node> forged = shards;
  forged[0].sum += 1;
  s.w.newIds = {kNew, kNew + 1, kNew + 2};
  EXPECT_NE(s.settle(forged), "");

  s.w.newIds = {kNew, kNew + 1, kNew + 2};
  ASSERT_EQ(s.settle(shards), "");
  ASSERT_EQ(s.w.created.size(), 3u) << "the padding node makes none";
  const uint64_t pots = 9'000 - 3 * 3;
  uint64_t paid = 0;
  for (size_t i = 0; i < 3; ++i) {
    const auto terms = distribution::Terms::decode(s.w.state(kNew + i).terms).value();
    EXPECT_EQ(terms.root, shards[i].hash);
    EXPECT_EQ(terms.depth, 1u);
    EXPECT_EQ(terms.pot, pots * shards[i].sum / 500);
    paid += terms.pot;
  }
  EXPECT_LE(paid, pots);
}

TEST(BondTest, ACommitmentIsNoDeeperThanASettlementCanSplit) {
  Scene s(2); // a shard is 2 leaves deep: depth 1
  const uint8_t deepest = 1 + distribution::Params::MAX_SHARD_LEVELS;
  // An owner states the depth, and the ledger can't check it against the root: a tree too deep to
  // split in one call would be a bond no settlement could pay out, whatever its owner signed.
  series::Commit c{bytes32('r'), 1'000, static_cast<uint8_t>(deepest + 1), 1, false};
  s.w.now.slot = *s.seriesTerms.endOf(0);
  EXPECT_TRUE(has(s.w.call(kOwner, kSeries, series::M_COMMIT, c.encode()), "deeper"));
  c.depth = Path::MAX_DEPTH;
  EXPECT_TRUE(has(s.w.call(kOwner, kSeries, series::M_COMMIT, c.encode()), "deeper"));
  c.depth = deepest;
  EXPECT_EQ(s.w.call(kOwner, kSeries, series::M_COMMIT, c.encode()), "");

  bond::Settlement settlement;
  settlement.shards.assign((size_t{1} << distribution::Params::MAX_SHARD_LEVELS) + 1, Node{bytes32('n'), 1});
  EXPECT_FALSE(bond::Settlement::decode(settlement.encode()).isOk()) << "more nodes than the deepest tree has shards";
  settlement.shards.pop_back();
  EXPECT_TRUE(bond::Settlement::decode(settlement.encode()).isOk());
}

TEST(BondTest, ARestOwedToAnAccountThatIsGoneIsRecycled) {
  Scene s;
  bond::Terms terms = s.bondTerms;
  terms.payTo = kElsewhere;
  NewAccount account{BuiltIn::BOND,        terms.encode(), AccountIds::ID_RECYCLE, bond::capacityNeeded(terms),
                     kStake + kSeriesRent, kStake};
  s.w.accounts.erase(kBond);
  ASSERT_EQ(s.w.make(kOwner, kBond, account), "");
  // The account the terms pay ended since (its rent, or it never was): the settlement still goes through.
  s.w.accounts.erase(kElsewhere);
  s.w.finalized = *s.seriesTerms.graceEndOf(0) + 1;
  ASSERT_EQ(s.w.call(kProver, kBond, bond::M_SLASH, slashFor(bond::Fault::Missed)), "");
  EXPECT_EQ(s.w.balance(kProver), 1'000 + 1'000) << "the share at once";
  ASSERT_EQ(s.settle({}, kProver), "");
  EXPECT_EQ(s.bondState().status, bond::Status::Settled);
  EXPECT_EQ(s.w.balance(AccountIds::ID_RECYCLE), 9'000);
  EXPECT_EQ(s.w.balance(kBond), static_cast<int64_t>(kSeriesRent)) << "its rent";
}

TEST(BondTest, ReleaseWaitsForTheFinalCommitmentAndItsDelay) {
  Scene s;
  ASSERT_EQ(s.commit(s.standard(), 1), "");
  EXPECT_TRUE(has(s.w.call(kOwner, kBond, bond::M_RELEASE, {}), "final"));
  ASSERT_EQ(s.commit(s.standard(), 1, /*final=*/true), "");
  const uint64_t finalSlot = s.w.now.slot;
  s.w.now.slot = finalSlot + 719;
  EXPECT_TRUE(has(s.w.call(kOwner, kBond, bond::M_RELEASE, {}), "release delay"));
  s.w.now.slot = finalSlot + 720;
  EXPECT_TRUE(has(s.w.call(kProver, kBond, bond::M_RELEASE, {}), "owner"));
  const int64_t before = s.w.balance(kOwner);
  ASSERT_EQ(s.w.call(kOwner, kBond, bond::M_RELEASE, {}), "");
  EXPECT_EQ(s.w.balance(kOwner), before + static_cast<int64_t>(kStake + kSeriesRent)) << "its whole balance";
  EXPECT_EQ(s.bondState().status, bond::Status::Released);
  EXPECT_TRUE(has(s.w.call(kProver, kBond, bond::M_SLASH, slashFor(bond::Fault::Missed)), "released"));
}

TEST(BondTest, TheSeriesAndTheBondNameEachOther) {
  Scene s;
  // A series late with a bond that answers for another series is refused.
  bond::Terms other = s.bondTerms;
  other.series = kSeries + 7;
  s.w.accounts.at(kBond).program->terms = other.encode();
  s.w.now.slot = *s.seriesTerms.deadlineOf(0) + 1;
  series::Commit c{s.standard().root().hash, 1'000, s.standard().depth(), 1, false};
  EXPECT_TRUE(has(s.w.call(kOwner, kSeries, series::M_COMMIT, c.encode(), 100), "another series"));
  EXPECT_TRUE(has(s.w.call(kProver, kBond, bond::M_SLASH, slashFor(bond::Fault::Missed)), "is not there"))
      << "and the bond can't read its series either";
}

TEST(BondTest, ASeriesOfAnotherOwnerDoesNotAnswerForTheBond) {
  // An account id is its creator's choice, and free again once its account ends: the id a bond names
  // can come to hold a series somebody else made, naming the bond back. Whoever commits to that
  // series would choose the tree a slash pays against, and when a commitment is missed (PG045).
  Scene s;
  s.w.accounts.erase(kSeries); // taken before the owner made its own, or after its rent ran out
  series::Terms theirs = s.seriesTerms;
  theirs.owner = kProver;
  NewAccount account{
      BuiltIn::SERIES, theirs.encode(), AccountIds::ID_RECYCLE, theirs.capacityNeeded(s.w.network.maxPledges), 0, 0};
  ASSERT_EQ(s.w.make(kProver, kSeries, account), "");

  // The stranger's series can't commit with the owner's bond: the series reads its bond on every
  // commitment and refuses one of another owner.
  const Tree own = Scene::tree({Leaf{std::string{'\x80', 'x'}, bytes32('x'), 1'000}});
  s.w.now.slot = *theirs.endOf(0);
  series::Commit c{own.root().hash, own.root().sum, own.depth(), 1, false};
  EXPECT_TRUE(has(s.w.call(kProver, kSeries, series::M_COMMIT, c.encode()), "another owner"));

  // So it lets period 0 go by and slashes for the miss: the bond refuses its series too.
  const uint64_t graceEnd = *theirs.graceEndOf(0);
  s.w.now.slot = graceEnd + 900;
  s.w.finalized = graceEnd + 1;
  s.w.newIds = {kNew};
  EXPECT_TRUE(has(s.w.call(kProver, kBond, bond::M_SLASH, slashFor(bond::Fault::Missed)), "another owner"));
  EXPECT_EQ(s.w.balance(kProver), 1'000) << "no share";
  EXPECT_EQ(s.w.state(kBond).held, kStake);
  EXPECT_EQ(s.bondState().status, bond::Status::Open);
  EXPECT_FALSE(s.w.accounts.count(kNew)) << "and no distribution over the stranger's tree";

  // Nothing else of the bond's goes through that series either: the owner's own statements are not
  // judged against it, and its final commitment releases nothing.
  bond::Slash slash;
  slash.fault = bond::Fault::Equivocation;
  slash.first = s.statement(5, bytes32('a'));
  slash.second = s.statement(5, bytes32('b'));
  s.w.newIds = {kNew};
  EXPECT_TRUE(has(s.w.call(kProver, kBond, bond::M_SLASH, slash.encode()), "another owner"));
  EXPECT_TRUE(has(s.w.call(kOwner, kBond, bond::M_RELEASE, {}), "another owner"));
}

TEST(BondTest, ItAnswersOnlyForTheSeriesTermsItWasMadeFor) {
  Scene s;
  const auto remakeBond = [&](const std::string& seriesTermsHash) {
    bond::Terms t = s.bondTerms;
    t.seriesTerms = seriesTermsHash;
    s.w.accounts.erase(kBond);
    return s.w.make(kOwner, kBond,
                    NewAccount{BuiltIn::BOND, t.encode(), AccountIds::ID_RECYCLE, bond::capacityNeeded(t),
                               kStake + kSeriesRent, kStake});
  };
  EXPECT_TRUE(has(remakeBond(std::string(32, 'x')), "is not the one the bond was made for"));
  ASSERT_EQ(remakeBond(series::termsHash(s.seriesTerms.encode())), "");

  // The series ends and its owner makes it again at the id, later, empty: its start slot is never
  // before its creation, so its terms are other ones, and the bond refuses it (PG046).
  ASSERT_EQ(s.commit(s.standard(), 1), "");
  s.w.accounts.erase(kSeries);
  series::Terms again = s.seriesTerms;
  again.startSlot = s.w.now.slot + 1;
  ASSERT_EQ(s.w.make(kOwner, kSeries,
                     NewAccount{BuiltIn::SERIES, again.encode(), AccountIds::ID_RECYCLE,
                                again.capacityNeeded(s.w.network.maxPledges), kSeriesRent, 0}),
            "");
  s.w.now.slot = *again.endOf(0);
  series::Commit last{s.standard().root().hash, s.standard().root().sum, s.standard().depth(), 1, true};
  ASSERT_EQ(s.w.call(kOwner, kSeries, series::M_COMMIT, last.encode()), "") << "the series reads no terms hash";
  s.w.now.slot += s.bondTerms.releaseDelaySlots + 1;
  EXPECT_TRUE(has(s.w.call(kOwner, kBond, bond::M_RELEASE, {}), "is not the one the bond was made for"))
      << "its final commitment releases nothing";
  bond::Slash slash;
  slash.fault = bond::Fault::Equivocation;
  slash.first = s.statement(5, bytes32('a'));
  slash.second = s.statement(5, bytes32('b'));
  EXPECT_TRUE(has(s.w.call(kProver, kBond, bond::M_SLASH, slash.encode()), "is not the one the bond was made for"));
}

TEST(BondTest, ItsSeriesPaysItsRentThroughEveryWindow) {
  // PG046: renewals of a day at 3 each. A bond is made as after a commitment of period −1: its
  // series' rent through period 0's grace end (slot 930), the finality bound and the check window.
  Scene s;
  const NewAccount bond{BuiltIn::BOND,          s.bondTerms.encode(),
                        AccountIds::ID_RECYCLE, bond::capacityNeeded(s.bondTerms),
                        kStake + kSeriesRent,   kStake};
  auto remake = [&]() {
    s.w.accounts.erase(kBond);
    return s.w.make(kOwner, kBond, bond);
  };
  s.w.accounts.at(kSeries).balance = 2;
  EXPECT_TRUE(has(remake(), "needs 3 for its rent through slot 1650, and has 2"));
  s.w.network.finalitySeconds = 86'400; // a day more: a second renewal
  EXPECT_TRUE(has(remake(), "needs 6 for its rent through slot 18930"));
  s.w.accounts.at(kSeries).balance = 6;
  ASSERT_EQ(remake(), "");
  s.w.network.finalitySeconds = 0;

  // A commitment of period 0 asks for it through period 1's grace end and the window: slot 1750.
  s.w.accounts.at(kSeries).balance = 2;
  EXPECT_TRUE(has(s.commit(s.standard(), 1), "needs 3 for its rent through slot 1750"));
  s.w.accounts.at(kSeries).balance = 3;
  ASSERT_EQ(s.commit(s.standard(), 1), "");

  // A final one through its bond's release delay and a check window to close a vault in (PG047).
  // Renewing every slot, the next period's grace is the difference: 1 130 + 720 against 300 + 720 + 720.
  // The bond's rent is checked as far: it has its own month and more.
  s.w.network.renewalSeconds = 5;
  s.w.accounts.at(kSeries).balance = 1440 * 3;
  s.w.accounts.at(kBond).balance += 1550 * 3;
  EXPECT_TRUE(has(s.commit(s.standard(), 2), "needs 4650 for its rent through slot 1850"));
  ASSERT_EQ(s.commit(s.standard(), 2, /*final=*/true), "");
}

TEST(BondTest, ASlashKeepsWhatSettleNeedsSoTheSeriesMayGo) {
  Scene s;
  const Tree t = s.standard();
  ASSERT_EQ(s.commit(t, 1), "");
  const uint64_t committed = s.newestSlot();
  bond::Slash slash;
  slash.fault = bond::Fault::Equivocation;
  slash.first = s.statement(5, bytes32('a'));
  slash.second = s.statement(5, bytes32('b'));
  ASSERT_EQ(s.w.call(kProver, kBond, bond::M_SLASH, slash.encode()), "");
  ASSERT_TRUE(s.bondState().newestAtSlash);
  EXPECT_EQ(s.bondState().newestAtSlash->root, t.root().hash) << "the series' newest, copied";

  s.w.accounts.erase(kSeries); // its rent ran out after the slash
  s.w.now.slot = committed + 720;
  EXPECT_TRUE(has(s.w.call(kElsewhere, kBond, bond::M_SETTLE, settlementOf()), "check window runs to slot"))
      << "the window runs from the copy";
  s.w.now.slot = committed + 721;
  s.w.newIds = {kNew};
  ASSERT_EQ(s.w.call(kElsewhere, kBond, bond::M_SETTLE, settlementOf()), "");
  EXPECT_EQ(distribution::Terms::decode(s.w.state(kNew).terms).value().root, t.root().hash)
      << "the holders are paid with the series gone";
}

// --- the challenge ---

std::string opening(const Statement& s, challenge::Kind kind = challenge::Kind::Included, std::string key = {},
                    uint64_t amount = 0, std::string other = {}) {
  challenge::Opening o;
  o.kind = kind;
  o.statement = s;
  o.key = std::move(key);
  o.amount = amount;
  o.lastAuth = owned::zeros();
  o.other = std::move(other);
  return o.encode();
}

TEST(ChallengeTest, AnIncludedStatementIsShownByItsPath) {
  Scene s;
  const Tree t = s.standard();
  ASSERT_EQ(s.commit(t, 1), "");
  const uint64_t opened = s.w.now.slot;

  s.w.newIds = {kNew};
  EXPECT_TRUE(has(s.w.call(kProver, kBond, bond::M_CHALLENGE, opening(s.first), 105), "deposit"))
      << "100 and two periods of rent at 3";
  s.w.newIds = {kNew};
  EXPECT_TRUE(has(s.w.call(kProver, kBond, bond::M_CHALLENGE, opening(s.statement(2, bytes32('2'))), 106), "no period"))
      << "not committed yet";
  s.w.newIds = {kNew};
  ASSERT_EQ(s.w.call(kProver, kBond, bond::M_CHALLENGE, opening(s.first), 106), "");
  EXPECT_EQ(s.bondState().openChallenges, 1u);
  EXPECT_EQ(s.w.state(kNew).held, 100u);
  const auto terms = challenge::Terms::decode(s.w.state(kNew).terms).value();
  EXPECT_EQ(terms.deadlineSlot, opened + 720);
  EXPECT_EQ(terms.commitment.root, t.root().hash);
  EXPECT_FALSE(terms.before) << "period 0 has none before it";

  challenge::Answer wrong;
  wrong.form = challenge::Answer::Form::Path;
  wrong.contentHash = bytes32('c');
  wrong.path = t.path(1); // a claim leaf's: the statement's leaf sorts first
  EXPECT_NE(s.w.call(kOwner, kNew, challenge::M_ANSWER, wrong.encode()), "");
  challenge::Answer right = wrong;
  right.path = t.path(Scene::indexOf(t, s.statementLeaf(s.first)));
  s.w.now.slot = terms.deadlineSlot + 1;
  EXPECT_TRUE(has(s.w.call(kOwner, kNew, challenge::M_ANSWER, right.encode()), "has passed")) << "no late answer";
  s.w.now.slot = terms.deadlineSlot;
  const int64_t owner = s.w.balance(kOwner);
  ASSERT_EQ(s.w.call(kOwner, kNew, challenge::M_ANSWER, right.encode()), "");
  EXPECT_EQ(s.w.balance(kOwner), owner + 106) << "the deposit and what rent was left";
  EXPECT_EQ(s.bondState().openChallenges, 0u);
  EXPECT_EQ(challenge::statusOf(s.w.state(kNew)), challenge::Status::Answered);
  EXPECT_NE(s.w.call(kOwner, kNew, challenge::M_ANSWER, right.encode()), "") << "once";
  EXPECT_TRUE(has(s.w.call(kOwner, kBond, bond::M_ANSWERED, {}), "Only a challenge"));
}

TEST(ChallengeTest, UnansweredItSlashesTheBondAndSettlesAgainstTheCommitmentBefore) {
  Scene s;
  const Tree before = s.standard();
  ASSERT_EQ(s.commit(before, 1), "");
  const Statement second = s.statement(2, bytes32('2'));
  ASSERT_EQ(s.commit(Scene::tree({s.claimLeaf(s.claimantKey.publicKey, 5)}), 2), "") << "leaves statement 2 out";
  s.w.newIds = {kNew};
  ASSERT_EQ(s.w.call(kProver, kBond, bond::M_CHALLENGE, opening(second), 200), "");
  const auto terms = challenge::Terms::decode(s.w.state(kNew).terms).value();
  ASSERT_TRUE(terms.before);
  EXPECT_EQ(terms.before->root, before.root().hash);
  EXPECT_TRUE(terms.timely) << "opened right after the commitment";
  EXPECT_EQ(s.bondState().openTimely, 1u);

  s.w.finalized = terms.deadlineSlot;
  EXPECT_TRUE(has(s.w.call(kProver, kBond, bond::M_SLASH, slashFor(bond::Fault::Unanswered, kNew)), "not past"));
  EXPECT_NE(s.w.call(kProver, kBond, bond::M_RELEASE, {}), "");
  EXPECT_TRUE(has(s.w.call(kProver, kNew, challenge::M_SETTLE, {}), "through its bond"))
      << "settled past the bond, the bond would count it open";
  s.w.finalized = terms.deadlineSlot + 1;
  const int64_t prover = s.w.balance(kProver);
  // Whoever calls, the share goes to the challenge's opener: nobody takes it by calling first.
  ASSERT_EQ(s.w.call(kElsewhere, kBond, bond::M_SLASH, slashFor(bond::Fault::Unanswered, kNew)), "");
  EXPECT_EQ(s.w.balance(kProver), prover + 1'000 + 200) << "the share and the deposit back";
  EXPECT_EQ(s.w.balance(kElsewhere), 0);
  EXPECT_EQ(challenge::statusOf(s.w.state(kNew)), challenge::Status::Settled);
  const bond::State st = s.bondState();
  EXPECT_EQ(st.openChallenges, 0u);
  EXPECT_EQ(st.openTimely, 0u);
  ASSERT_TRUE(st.badPeriod);
  EXPECT_EQ(*st.badPeriod, 1u);

  s.w.newIds = {kNew + 1};
  ASSERT_EQ(s.settle(), "");
  EXPECT_EQ(distribution::Terms::decode(s.w.state(kNew + 1).terms).value().root, before.root().hash)
      << "paid against the commitment before the challenged one";
}

TEST(ChallengeTest, OnceSlashedAnUnansweredChallengeGetsItsDepositBackAndNoShare) {
  Scene s;
  ASSERT_EQ(s.commit(s.standard(), 1), "");
  s.w.newIds = {kNew};
  ASSERT_EQ(s.w.call(kProver, kBond, bond::M_CHALLENGE, opening(s.first), 200), "");
  s.w.newIds = {kNew + 1};
  ASSERT_EQ(s.w.call(kOwner, kBond, bond::M_CHALLENGE, opening(s.first), 200), "");
  const uint64_t deadline = challenge::Terms::decode(s.w.state(kNew).terms).value().deadlineSlot;
  s.w.finalized = deadline + 1;
  ASSERT_EQ(s.w.call(kProver, kBond, bond::M_SLASH, slashFor(bond::Fault::Unanswered, kNew)), "");
  EXPECT_TRUE(has(s.w.call(kProver, kBond, bond::M_SLASH, slashFor(bond::Fault::Unanswered, kNew)), "was settled"));
  EXPECT_TRUE(has(s.settle(), "1 timely challenge(s) open")) << "settle waits for the timely ones";
  const int64_t opener = s.w.balance(kOwner);
  ASSERT_EQ(s.w.call(kElsewhere, kBond, bond::M_SLASH, slashFor(bond::Fault::Unanswered, kNew + 1)), "");
  EXPECT_EQ(s.w.balance(kOwner), opener + 200) << "the deposit, and no second share";
  EXPECT_EQ(s.w.state(kBond).held, 9'000u);
  EXPECT_EQ(s.bondState().openChallenges, 0u);
  ASSERT_EQ(s.settle(), "");
  EXPECT_EQ(s.w.balance(AccountIds::ID_RECYCLE), 9'000) << "period 0 left unanswered: nothing good before it";
}

TEST(ChallengeTest, ALateChallengeNeverMovesTheLastGoodCommitmentBack) {
  Scene s;
  ASSERT_EQ(s.commit(s.standard(), 1), "");
  const Tree newest = Scene::tree({s.claimLeaf(s.claimantKey.publicKey, 5)});
  ASSERT_EQ(s.commit(newest, 2), "");
  s.w.now.slot = s.newestSlot() + 721; // period 1 stood the window, and so did period 0
  s.w.newIds = {kNew};
  ASSERT_EQ(s.w.call(kProver, kBond, bond::M_CHALLENGE, opening(s.statement(2, bytes32('2'))), 200), "");
  const auto terms = challenge::Terms::decode(s.w.state(kNew).terms).value();
  EXPECT_FALSE(terms.timely);
  EXPECT_EQ(s.bondState().openTimely, 0u);
  s.w.finalized = terms.deadlineSlot + 1;
  const int64_t prover = s.w.balance(kProver);
  ASSERT_EQ(s.w.call(kElsewhere, kBond, bond::M_SLASH, slashFor(bond::Fault::Unanswered, kNew)), "");
  EXPECT_EQ(s.w.balance(kProver), prover + 1'000 + 200) << "it slashes: the share to its opener";
  EXPECT_FALSE(s.bondState().badPeriod);
  s.w.newIds = {kNew + 1};
  ASSERT_EQ(s.settle(), "");
  EXPECT_EQ(distribution::Terms::decode(s.w.state(kNew + 1).terms).value().root, newest.root().hash)
      << "the newest commitment, which every owner had time to check";
}

TEST(ChallengeTest, AnUnansweredFirstSlashGoesThroughWithItsSeriesGone) {
  // A challenge carries its own copies: its slash reads no series (PG046). Timely, settle pays over
  // the commitment before the challenged one.
  {
    Scene s;
    const Tree before = s.standard();
    ASSERT_EQ(s.commit(before, 1), "");
    ASSERT_EQ(s.commit(Scene::tree({s.claimLeaf(s.claimantKey.publicKey, 5)}), 2), "");
    s.w.newIds = {kNew};
    ASSERT_EQ(s.w.call(kProver, kBond, bond::M_CHALLENGE, opening(s.statement(2, bytes32('2'))), 200), "");
    const auto terms = challenge::Terms::decode(s.w.state(kNew).terms).value();
    ASSERT_TRUE(terms.timely);
    s.w.accounts.erase(kSeries);
    s.w.finalized = terms.deadlineSlot + 1;
    const int64_t prover = s.w.balance(kProver);
    ASSERT_EQ(s.w.call(kElsewhere, kBond, bond::M_SLASH, slashFor(bond::Fault::Unanswered, kNew)), "");
    EXPECT_EQ(s.w.balance(kProver), prover + 1'000 + 200) << "the share and the deposit back";
    EXPECT_FALSE(s.bondState().newestAtSlash) << "nothing to copy";
    s.w.newIds = {kNew + 1};
    ASSERT_EQ(s.w.call(kElsewhere, kBond, bond::M_SETTLE, settlementOf()), "");
    EXPECT_EQ(distribution::Terms::decode(s.w.state(kNew + 1).terms).value().root, before.root().hash);
  }
  // Late, there is no base left to pay over: the rest is recycled.
  {
    Scene s;
    ASSERT_EQ(s.commit(s.standard(), 1), "");
    s.w.now.slot = s.newestSlot() + 721;
    s.w.newIds = {kNew};
    ASSERT_EQ(s.w.call(kProver, kBond, bond::M_CHALLENGE, opening(s.first), 200), "");
    const auto terms = challenge::Terms::decode(s.w.state(kNew).terms).value();
    ASSERT_FALSE(terms.timely);
    s.w.accounts.erase(kSeries);
    s.w.finalized = terms.deadlineSlot + 1;
    ASSERT_EQ(s.w.call(kElsewhere, kBond, bond::M_SLASH, slashFor(bond::Fault::Unanswered, kNew)), "");
    const int64_t recycled = s.w.balance(AccountIds::ID_RECYCLE);
    ASSERT_EQ(s.w.call(kElsewhere, kBond, bond::M_SETTLE, settlementOf()), "");
    EXPECT_EQ(s.w.balance(AccountIds::ID_RECYCLE), recycled + 9'000);
  }
}

TEST(ChallengeTest, TheEarliestTimelyPeriodLeftUnansweredDecides) {
  Scene s;
  const Tree first = s.standard();
  ASSERT_EQ(s.commit(first, 1), "");
  ASSERT_EQ(s.commit(Scene::tree({s.claimLeaf(s.claimantKey.publicKey, 5)}), 2), "");
  ASSERT_EQ(s.commit(Scene::tree({s.claimLeaf(s.claimantKey.publicKey, 7)}), 3), "");
  s.w.newIds = {kNew};
  ASSERT_EQ(s.w.call(kProver, kBond, bond::M_CHALLENGE, opening(s.statement(3, bytes32('3'))), 200), "");
  s.w.newIds = {kNew + 1};
  ASSERT_EQ(s.w.call(kProver, kBond, bond::M_CHALLENGE, opening(s.statement(2, bytes32('2'))), 200), "");
  s.w.finalized = s.w.now.slot + 721;
  ASSERT_EQ(s.w.call(kProver, kBond, bond::M_SLASH, slashFor(bond::Fault::Unanswered, kNew)), "");
  EXPECT_EQ(*s.bondState().badPeriod, 2u);
  // Opened after the slash, while period 2 is still in its window: timely too.
  s.w.newIds = {kNew + 2};
  ASSERT_EQ(s.w.call(kOwner, kBond, bond::M_CHALLENGE, opening(s.statement(3, bytes32('x'))), 200), "")
      << "a slashed bond takes challenges until it settles";
  ASSERT_EQ(s.w.call(kProver, kBond, bond::M_SLASH, slashFor(bond::Fault::Unanswered, kNew + 1)), "");
  EXPECT_EQ(*s.bondState().badPeriod, 1u);
  s.w.finalized = challenge::Terms::decode(s.w.state(kNew + 2).terms).value().deadlineSlot + 1;
  EXPECT_TRUE(has(s.settle(), "timely")) << "the third is still open";
  // Period 2's, unanswered too: later than the earliest, it changes nothing.
  ASSERT_EQ(s.w.call(kElsewhere, kBond, bond::M_SLASH, slashFor(bond::Fault::Unanswered, kNew + 2)), "");
  EXPECT_EQ(*s.bondState().badPeriod, 1u);
  s.w.newIds = {kNew + 3};
  ASSERT_EQ(s.settle(), "");
  EXPECT_EQ(distribution::Terms::decode(s.w.state(kNew + 3).terms).value().root, first.root().hash);
  s.w.newIds = {kNew + 4};
  EXPECT_TRUE(has(s.w.call(kProver, kBond, bond::M_CHALLENGE, opening(s.first), 200), "settled"));
}

TEST(ChallengeTest, AServicesOwnLeafIsAnsweredByItsPathOrALaterStatement) {
  Scene s;
  const std::string own{'\x80', 'm'};
  const Leaf mine{own, bytes32('c'), 600};
  const std::string other = bytes32('o');
  const Statement says = s.statement(1, Leaf::leafStatementHash(own, 600, 0, owned::zeros(), other));
  const Tree t = Scene::tree({mine, s.claimLeaf(s.otherKey.publicKey, 400)});
  ASSERT_EQ(s.commit(t, 3), "");
  s.w.newIds = {kNew};
  EXPECT_TRUE(
      has(s.w.call(kProver, kBond, bond::M_CHALLENGE, opening(says, challenge::Kind::Holds, own, 601, other), 200),
          "name that leaf"));
  s.w.newIds = {kNew};
  ASSERT_EQ(s.w.call(kProver, kBond, bond::M_CHALLENGE, opening(says, challenge::Kind::Holds, own, 600, other), 200),
            "");

  challenge::Answer byLeaf;
  byLeaf.form = challenge::Answer::Form::Path;
  byLeaf.contentHash = mine.contentHash;
  byLeaf.amount = 599;
  byLeaf.path = t.path(Scene::indexOf(t, mine));
  EXPECT_TRUE(has(s.w.call(kOwner, kNew, challenge::M_ANSWER, byLeaf.encode()), "less"));

  // A later statement in the same period lowers it with no authorization: the service's own.
  challenge::Answer later;
  later.form = challenge::Answer::Form::Later;
  later.laterKey = own;
  later.laterAmount = 100;
  later.laterLastAuth = owned::zeros();
  later.laterOther = bytes32('p');
  later.later = s.statement(4, Leaf::leafStatementHash(own, 100, 0, owned::zeros(), later.laterOther));
  EXPECT_TRUE(has(s.w.call(kOwner, kNew, challenge::M_ANSWER, later.encode()), "later one of the same period"))
      << "past the period's last sequence";
  later.laterKey = std::string{'\x80', 'x'};
  later.later = s.statement(2, Leaf::leafStatementHash(later.laterKey, 100, 0, owned::zeros(), later.laterOther));
  EXPECT_TRUE(has(s.w.call(kOwner, kNew, challenge::M_ANSWER, later.encode()), "same leaf"));
  later.laterKey = own;
  later.later = s.statement(2, Leaf::leafStatementHash(own, 100, 0, owned::zeros(), later.laterOther));
  ASSERT_EQ(s.w.call(kOwner, kNew, challenge::M_ANSWER, later.encode()), "");
  EXPECT_EQ(s.bondState().openChallenges, 0u);
}

/** An owned leaf as a tree holds it: its content opened (design § 8). */
struct Owned {
  Owned(std::string key_, uint64_t amount_, uint64_t debited_, std::string lastAuth_ = owned::zeros(),
        uint64_t creditedBefore_ = 0)
      : key(std::move(key_)),
        amount(amount_),
        debited(debited_),
        lastAuth(std::move(lastAuth_)),
        creditedBefore(creditedBefore_) {}

  std::string key;
  uint64_t amount{0};
  uint64_t debited{0};
  std::string lastAuth;
  uint64_t creditedBefore{0};
  owned::ListOpening credits;
  std::string content = bytes32('c');

  Leaf leaf() const {
    return Leaf{key, owned::contentHash(debited, lastAuth, creditedBefore, credits.root().value().hash, content),
                amount};
  }
  challenge::Answer answer(const Tree& t) const {
    challenge::Answer a;
    a.form = challenge::Answer::Form::Owned;
    a.amount = amount;
    a.debited = debited;
    a.lastAuth = lastAuth;
    a.creditedBefore = creditedBefore;
    a.credits = credits;
    a.content = content;
    a.path = t.path(Scene::indexOf(t, leaf()));
    return a;
  }
};

owned::ListOpening oneCredit(uint64_t amount) {
  owned::ListOpening list;
  list.form = owned::ListOpening::Form::One;
  list.entry = owned::creditEntry(owned::authCreditId(bytes32('a')), amount);
  return list;
}

std::string holdsOpening(const Statement& s, const std::string& key, uint64_t amount, uint64_t debited,
                         std::optional<challenge::Opening::Target> target = std::nullopt) {
  challenge::Opening o;
  o.kind = challenge::Kind::Holds;
  o.statement = s;
  o.key = key;
  o.amount = amount;
  o.debited = debited;
  o.lastAuth = owned::zeros();
  o.other = bytes32('o');
  o.target = std::move(target);
  return o.encode();
}

/** The owner's say for lowering `key` from `prev` by `decrease`, signed by `signer`, the leaf opened by `ids`. */
challenge::OwnerProof ownerProof(const std::string& key, uint64_t prev, uint64_t decrease,
                                 const utl::MlDsaKeyPair& signer, const std::string& salt, const owned::Ids& ids) {
  challenge::OwnerProof p;
  p.authorization.series = kSeries;
  p.authorization.domain = std::string(kDomain);
  p.authorization.key = key;
  p.authorization.prevDebited = prev;
  p.authorization.decrease = decrease;
  p.authorization.purpose = bytes32('u');
  EXPECT_TRUE(p.authorization.sign(signer.privateKey).isOk());
  p.publicKey = signer.publicKey;
  p.salt = salt;
  p.ids = ids;
  return p;
}

TEST(ChallengeTest, AnOwnedLeafIsLoweredOnlyAsItsOwnerSigned) {
  Scene s;
  owned::Ids ids;
  ids.accountId = utl::accountIdOf(s.claimantKey.publicKey);
  const std::string key = ids.keyFor(s.salt);
  const Statement says = s.statement(1, Leaf::leafStatementHash(key, 600, 0, owned::zeros(), bytes32('o')));
  // Lowered by 100 since, as the leaf shows.
  Owned leaf(key, 500, 100);
  leaf.creditedBefore = 600;
  const challenge::OwnerProof proof = ownerProof(key, 0, 100, s.claimantKey, s.salt, ids);
  leaf.lastAuth = proof.authorization.id();
  const Tree t = Scene::tree({leaf.leaf(), s.claimLeaf(s.otherKey.publicKey, 400)});
  ASSERT_EQ(s.commit(t, 3), "");
  s.w.newIds = {kNew};
  ASSERT_EQ(s.w.call(kProver, kBond, bond::M_CHALLENGE, holdsOpening(says, key, 600, 0), 200), "");

  challenge::Answer a = leaf.answer(t);
  EXPECT_TRUE(has(s.w.call(kOwner, kNew, challenge::M_ANSWER, a.encode()), "owner's authorization"))
      << "a holder can't lower a leaf by itself";
  a.owner = ownerProof(key, 0, 100, s.otherKey, s.salt, ids);
  a.owner->authorization = proof.authorization;
  EXPECT_TRUE(has(s.w.call(kOwner, kNew, challenge::M_ANSWER, a.encode()), "does not own")) << "another key";
  a.owner = proof;
  a.owner->authorization.purpose = bytes32('v');
  ASSERT_TRUE(a.owner->authorization.sign(s.claimantKey.privateKey).isOk());
  EXPECT_TRUE(has(s.w.call(kOwner, kNew, challenge::M_ANSWER, a.encode()), "not the one")) << "not the leaf's lastAuth";
  a.owner = ownerProof(key, 0, 90, s.claimantKey, s.salt, ids);
  EXPECT_TRUE(has(s.w.call(kOwner, kNew, challenge::M_ANSWER, a.encode()), "not the one")) << "signed for less";
  challenge::Answer path;
  path.form = challenge::Answer::Form::Path;
  path.contentHash = leaf.leaf().contentHash;
  path.amount = 500;
  path.path = a.path;
  EXPECT_TRUE(has(s.w.call(kOwner, kNew, challenge::M_ANSWER, path.encode()), "content opened"));
  a.owner = proof;
  ASSERT_EQ(s.w.call(kOwner, kNew, challenge::M_ANSWER, a.encode()), "");
}

TEST(ChallengeTest, AnOwnedLeafKeepsTheSumRuleAndNeverGoesBack) {
  Scene s;
  owned::Ids ids;
  ids.accountId = utl::accountIdOf(s.claimantKey.publicKey);
  const std::string key = ids.keyFor(s.salt);
  const Statement says = s.statement(1, Leaf::leafStatementHash(key, 600, 30, owned::zeros(), bytes32('o')));
  Owned leaf(key, 650, 0); // debited 0, below the statement's 30
  leaf.creditedBefore = 600;
  leaf.credits = oneCredit(50);
  const Tree t = Scene::tree({leaf.leaf(), s.claimLeaf(s.otherKey.publicKey, 400)});
  ASSERT_EQ(s.commit(t, 3), "");
  s.w.newIds = {kNew};
  ASSERT_EQ(s.w.call(kProver, kBond, bond::M_CHALLENGE, holdsOpening(says, key, 600, 30), 200), "");
  EXPECT_TRUE(has(s.w.call(kOwner, kNew, challenge::M_ANSWER, leaf.answer(t).encode()), "never goes back"));

  // The sum rule: amount and debited are creditedBefore and the list's total.
  Scene p;
  const Statement plain = p.statement(1, Leaf::leafStatementHash(key, 600, 0, owned::zeros(), bytes32('o')));
  Owned off(key, 650, 0);
  off.creditedBefore = 610; // 610 + 50 is not 650
  off.credits = oneCredit(50);
  const Tree u = Scene::tree({off.leaf(), p.claimLeaf(p.otherKey.publicKey, 400)});
  ASSERT_EQ(p.commit(u, 3), "");
  p.w.newIds = {kNew};
  ASSERT_EQ(p.w.call(kProver, kBond, bond::M_CHALLENGE, holdsOpening(plain, key, 600, 0), 200), "");
  EXPECT_TRUE(has(p.w.call(kOwner, kNew, challenge::M_ANSWER, off.answer(u).encode()), "sum rule"));
}

TEST(ChallengeTest, ATargetHoldsTheLeafInALaterPeriodByItsChain) {
  Scene s;
  owned::Ids ids;
  ids.accountId = utl::accountIdOf(s.claimantKey.publicKey);
  const std::string state0 = bytes32('z');
  const std::vector<std::string> keys = owned::chainKeys(ids, state0, 3);
  const Statement says = s.statement(1, Leaf::leafStatementHash(keys[0], 600, 0, owned::zeros(), bytes32('o')));
  ASSERT_EQ(s.commit(Scene::tree({Owned(keys[0], 600, 0, owned::zeros(), 600).leaf()}), 1), "");
  ASSERT_EQ(s.commit(Scene::tree({Owned(keys[1], 600, 0, owned::zeros(), 600).leaf()}), 2), "");
  Owned two(keys[2], 640, 0);
  two.creditedBefore = 590; // below the statement's 600: the floor
  two.credits = oneCredit(50);
  const Tree t = Scene::tree({two.leaf(), s.claimLeaf(s.otherKey.publicKey, 1)});
  ASSERT_EQ(s.commit(t, 3), "");

  challenge::Opening::Target target{2, state0, ids};
  challenge::Opening::Target wrong = target;
  wrong.state = bytes32('y');
  s.w.newIds = {kNew};
  EXPECT_TRUE(has(s.w.call(kProver, kBond, bond::M_CHALLENGE, holdsOpening(says, keys[0], 600, 0, wrong), 200),
                  "do not rebuild"))
      << "a state that isn't the leaf's";
  challenge::Opening::Target early = target;
  early.period = 0;
  s.w.newIds = {kNew};
  EXPECT_TRUE(has(s.w.call(kProver, kBond, bond::M_CHALLENGE, holdsOpening(says, keys[0], 600, 0, early), 200),
                  "not a later one"));
  s.w.newIds = {kNew};
  ASSERT_EQ(s.w.call(kProver, kBond, bond::M_CHALLENGE, holdsOpening(says, keys[0], 600, 0, target), 200), "");
  const auto terms = challenge::Terms::decode(s.w.state(kNew).terms).value();
  EXPECT_EQ(terms.commitment.root, t.root().hash) << "the target's commitment";
  EXPECT_EQ(terms.statementPeriod, 0u);
  ASSERT_TRUE(terms.before);
  EXPECT_EQ(terms.before->period, 1u);

  EXPECT_TRUE(has(s.w.call(kOwner, kNew, challenge::M_ANSWER, two.answer(t).encode()), "floor"));
  // An earlier statement of the chain, the leaf emptied by its owner, answers for a leaf left out.
  const challenge::OwnerProof proof =
      ownerProof(keys[1], 0, 600, s.claimantKey, owned::saltOf(owned::nextState(state0)), ids);
  challenge::Answer later;
  later.form = challenge::Answer::Form::Later;
  later.laterKey = keys[1];
  later.laterAmount = 0;
  later.laterDebited = 600;
  later.laterLastAuth = proof.authorization.id();
  later.laterOther = bytes32('p');
  later.later = s.statement(2, Leaf::leafStatementHash(keys[1], 0, 600, later.laterLastAuth, later.laterOther));
  later.owner = proof;
  ASSERT_EQ(s.w.call(kOwner, kNew, challenge::M_ANSWER, later.encode()), "");
}

/** An owned leaf of `t`, committed as `period`, opened for a slash. */
bond::OpenedLeaf opened(const Owned& o, const Tree& t, uint64_t period) {
  bond::OpenedLeaf l;
  l.period = period;
  l.key = o.key;
  l.amount = o.amount;
  l.debited = o.debited;
  l.lastAuth = o.lastAuth;
  l.creditedBefore = o.creditedBefore;
  l.credits = o.credits;
  l.content = o.content;
  l.path = t.path(Scene::indexOf(t, o.leaf()));
  return l;
}

/** A statement naming `key` with `debited`, and what it names. */
std::pair<Statement, bond::Named> naming(Scene& s, uint64_t sequence, const std::string& key, uint64_t debited) {
  bond::Named n{key, 600, debited, owned::zeros(), bytes32('o')};
  return {s.statement(sequence, Leaf::leafStatementHash(n.key, n.amount, n.debited, n.lastAuth, n.other)), n};
}

TEST(BondTest, DebitedGoingDownIsEquivocationInOnePeriodOrAcrossTheChain) {
  owned::Ids ids;
  {
    Scene s;
    ids.accountId = utl::accountIdOf(s.claimantKey.publicKey);
    const auto keys = owned::chainKeys(ids, bytes32('z'), 2);
    bond::Slash slash;
    slash.fault = bond::Fault::Equivocation;
    slash.form = bond::Equivocation::Debited;
    std::tie(slash.first, slash.firstNames) = naming(s, 1, keys[0], 50);
    std::tie(slash.second, slash.secondNames) = naming(s, 2, keys[0], 50);
    EXPECT_TRUE(has(s.w.call(kProver, kBond, bond::M_SLASH, slash.encode()), "not below")) << "debited held";
    std::tie(slash.second, slash.secondNames) = naming(s, 1, keys[0], 20);
    EXPECT_TRUE(has(s.w.call(kProver, kBond, bond::M_SLASH, slash.encode()), "earlier in sequence"));
    std::tie(slash.second, slash.secondNames) = naming(s, 2, keys[0], 20);
    slash.secondNames.amount = 601;
    EXPECT_TRUE(has(s.w.call(kProver, kBond, bond::M_SLASH, slash.encode()), "does not name"));
    slash.secondNames.amount = 600;
    const std::string own{'\x80', 'm'};
    bond::Slash service = slash;
    std::tie(service.first, service.firstNames) = naming(s, 1, own, 50);
    std::tie(service.second, service.secondNames) = naming(s, 2, own, 20);
    EXPECT_TRUE(has(s.w.call(kProver, kBond, bond::M_SLASH, service.encode()), "service's own"));
    std::tie(slash.second, slash.secondNames) = naming(s, 2, keys[1], 20);
    EXPECT_TRUE(has(s.w.call(kProver, kBond, bond::M_SLASH, slash.encode()), "two leaves"))
        << "another key: only the chain links it";
    std::tie(slash.second, slash.secondNames) = naming(s, 2, keys[0], 20);
    ASSERT_EQ(bond::Slash::decode(slash.encode()).value().secondNames.debited, 20u);
    ASSERT_EQ(s.w.call(kProver, kBond, bond::M_SLASH, slash.encode()), "");
    EXPECT_EQ(s.bondState().status, bond::Status::Slashed);
  }
  {
    // Across periods: statement 1 in period 0, statement 2 in period 1, linked by the chain.
    Scene s;
    const std::string state0 = bytes32('z');
    const auto keys = owned::chainKeys(ids, state0, 2);
    ASSERT_EQ(s.commit(Scene::tree({Owned(keys[0], 600, 50, owned::zeros(), 650).leaf()}), 1), "");
    ASSERT_EQ(s.commit(Scene::tree({Owned(keys[1], 600, 20, owned::zeros(), 620).leaf()}), 2), "");
    bond::Slash slash;
    slash.fault = bond::Fault::Equivocation;
    slash.form = bond::Equivocation::Debited;
    std::tie(slash.first, slash.firstNames) = naming(s, 1, keys[0], 50);
    std::tie(slash.second, slash.secondNames) = naming(s, 2, keys[1], 20);
    slash.link = bond::Link{bytes32('y'), ids};
    EXPECT_TRUE(has(s.w.call(kProver, kBond, bond::M_SLASH, slash.encode()), "does not link"));
    slash.link = bond::Link{state0, ids};
    ASSERT_EQ(s.w.call(kProver, kBond, bond::M_SLASH, slash.encode()), "");
    EXPECT_EQ(s.bondState().status, bond::Status::Slashed);
  }
}

TEST(BondTest, AVersionOneSlashStillReadsAsTwoContents) {
  Scene s;
  Writer out;
  out.u8(1).u8(1).lenBytes(s.statement(5, bytes32('a')).encode()).lenBytes(s.statement(5, bytes32('b')).encode());
  auto read = bond::Slash::decode(out.take());
  ASSERT_TRUE(read.isOk());
  EXPECT_EQ(read.value().fault, bond::Fault::Equivocation);
  EXPECT_EQ(read.value().form, bond::Equivocation::Contents);
  EXPECT_EQ(s.w.call(kProver, kBond, bond::M_SLASH, read.value().encode()), "");
}

TEST(BondTest, ALeafBreakingTheSumRuleIsEquivocation) {
  Scene s;
  owned::Ids ids;
  ids.accountId = utl::accountIdOf(s.claimantKey.publicKey);
  const auto keys = owned::chainKeys(ids, bytes32('z'), 2);
  Owned keeps(keys[0], 640, 0, owned::zeros(), 590);
  keeps.credits = oneCredit(50);
  Owned breaks(keys[1], 640, 0, owned::zeros(), 590);
  breaks.credits = oneCredit(40); // 590 + 40 is not 640
  const Tree t = Scene::tree({keeps.leaf(), breaks.leaf()});
  ASSERT_EQ(s.commit(t, 1), "");
  bond::Slash slash;
  slash.fault = bond::Fault::Equivocation;
  slash.form = bond::Equivocation::SumRule;
  slash.leaf = opened(keeps, t, 0);
  EXPECT_TRUE(has(s.w.call(kProver, kBond, bond::M_SLASH, slash.encode()), "keeps the sum rule"));
  slash.leaf = opened(breaks, t, 1);
  EXPECT_TRUE(has(s.w.call(kProver, kBond, bond::M_SLASH, slash.encode()), "not one the series keeps"));
  slash.leaf.period = 0;
  slash.leaf.amount = 641;
  EXPECT_TRUE(has(s.w.call(kProver, kBond, bond::M_SLASH, slash.encode()), "not in period 0"));
  slash.leaf = opened(breaks, t, 0);
  ASSERT_EQ(s.w.call(kProver, kBond, bond::M_SLASH, slash.encode()), "");
  EXPECT_EQ(s.bondState().status, bond::Status::Slashed);
}

TEST(BondTest, ALaterLeafOfTheChainBelowTheEarliersFloorOrDebitedIsEquivocation) {
  Scene s;
  owned::Ids ids;
  ids.accountId = utl::accountIdOf(s.claimantKey.publicKey);
  const std::string state0 = bytes32('z');
  const auto keys = owned::chainKeys(ids, state0, 2);
  const Owned first(keys[0], 600, 30, owned::zeros(), 630);
  const Tree t0 = Scene::tree({first.leaf()});
  ASSERT_EQ(s.commit(t0, 1), "");
  Owned below(keys[1], 640, 30, owned::zeros(), 620); // its floor is 630
  below.credits = oneCredit(50);
  const Tree t1 = Scene::tree({below.leaf()});
  ASSERT_EQ(s.commit(t1, 2), "");

  bond::Slash slash;
  slash.fault = bond::Fault::Equivocation;
  slash.form = bond::Equivocation::Chain;
  slash.leaf = opened(first, t0, 0);
  slash.laterLeaf = opened(below, t1, 1);
  slash.link = bond::Link{bytes32('y'), ids};
  EXPECT_TRUE(has(s.w.call(kProver, kBond, bond::M_SLASH, slash.encode()), "does not link"));
  slash.link = bond::Link{state0, ids};
  bond::Slash backwards = slash;
  std::swap(backwards.leaf, backwards.laterLeaf);
  EXPECT_TRUE(has(s.w.call(kProver, kBond, bond::M_SLASH, backwards.encode()), "earlier period"));
  ASSERT_EQ(s.w.call(kProver, kBond, bond::M_SLASH, slash.encode()), "");
  EXPECT_EQ(s.bondState().status, bond::Status::Slashed);

  // A later leaf that keeps both is no fault: debited held and the floor met.
  Scene k;
  const Tree k0 = Scene::tree({first.leaf()});
  ASSERT_EQ(k.commit(k0, 1), "");
  Owned keeps(keys[1], 680, 30, owned::zeros(), 630);
  keeps.credits = oneCredit(80);
  const Tree k1 = Scene::tree({keeps.leaf()});
  ASSERT_EQ(k.commit(k1, 2), "");
  slash.leaf = opened(first, k0, 0);
  slash.laterLeaf = opened(keeps, k1, 1);
  EXPECT_TRUE(has(k.w.call(kProver, kBond, bond::M_SLASH, slash.encode()), "keeps the earlier one's"));
  Owned lowered = keeps;
  lowered.debited = 10;
  lowered.amount = 700;
  lowered.creditedBefore = 630;
  lowered.credits = oneCredit(80); // 630 + 80 = 710 = 700 + 10
  Scene d;
  ASSERT_EQ(d.commit(k0, 1), "");
  const Tree d1 = Scene::tree({lowered.leaf()});
  ASSERT_EQ(d.commit(d1, 2), "");
  slash.laterLeaf = opened(lowered, d1, 1);
  EXPECT_EQ(d.w.call(kProver, kBond, bond::M_SLASH, slash.encode()), "") << "debited went down";
}

TEST(ChallengeTest, AHoldsPayerLowersItOnlyAfterItExpires) {
  Scene s;
  owned::Ids ids;
  ids.kind = Leaf::KIND_HOLD;
  ids.accountId = utl::accountIdOf(s.claimantKey.publicKey); // the payee
  ids.payerId = utl::accountIdOf(s.otherKey.publicKey);
  ids.expirySlot = 150; // within period 0 (slots 100 to 199)
  const std::string key = ids.keyFor(s.salt);
  const Statement says = s.statement(1, Leaf::leafStatementHash(key, 600, 0, owned::zeros(), bytes32('o')));
  const challenge::OwnerProof byPayer = ownerProof(key, 0, 600, s.otherKey, s.salt, ids);
  Owned released(key, 0, 600, byPayer.authorization.id(), 600);
  const Tree t = Scene::tree({released.leaf(), s.claimLeaf(s.claimantKey.publicKey, 1)});
  ASSERT_EQ(s.commit(t, 3), "");
  s.w.newIds = {kNew};
  ASSERT_EQ(s.w.call(kProver, kBond, bond::M_CHALLENGE, holdsOpening(says, key, 600, 0), 200), "");
  challenge::Answer a = released.answer(t);
  a.owner = byPayer;
  EXPECT_TRUE(has(s.w.call(kOwner, kNew, challenge::M_ANSWER, a.encode()), "does not own"))
      << "period 0 starts before the hold expires: the payer can't release it then";
  Scene p;
  owned::Ids pids = ids;
  pids.accountId = utl::accountIdOf(p.claimantKey.publicKey);
  pids.payerId = utl::accountIdOf(p.otherKey.publicKey);
  const std::string pkey = pids.keyFor(p.salt);
  const challenge::OwnerProof byPayee = ownerProof(pkey, 0, 600, p.claimantKey, p.salt, pids);
  Owned captured(pkey, 0, 600, byPayee.authorization.id(), 600);
  const Tree u = Scene::tree({captured.leaf(), p.claimLeaf(p.claimantKey.publicKey, 1)});
  ASSERT_EQ(p.commit(u, 3), "");
  const Statement psays = p.statement(1, Leaf::leafStatementHash(pkey, 600, 0, owned::zeros(), bytes32('o')));
  p.w.newIds = {kNew};
  ASSERT_EQ(p.w.call(kProver, kBond, bond::M_CHALLENGE, holdsOpening(psays, pkey, 600, 0), 200), "");
  challenge::Answer b = captured.answer(u);
  b.owner = byPayee;
  ASSERT_EQ(p.w.call(kOwner, kNew, challenge::M_ANSWER, b.encode()), "") << "the payee captures it at any time";
}

owned::Ids claimIdsOf(const utl::MlDsaKeyPair& key) {
  owned::Ids ids;
  ids.accountId = utl::accountIdOf(key.publicKey);
  return ids;
}

/** A payer's debit of 100 crediting 90 to a payee's claimable leaf, and the leaves a period commits. */
struct Payment {
  utl::MlDsaKeyPair payer;
  utl::MlDsaKeyPair payee;
  std::string payerSalt = bytes32('p');
  std::string payeeSalt = bytes32('q');
  owned::Ids payerIds;
  owned::PurposeOpening purpose;
  challenge::OwnerProof proof;
  Tree credits; // the payee's list: this credit and another
  Owned payeeLeaf;

  Payment(const utl::MlDsaKeyPair& from, const utl::MlDsaKeyPair& to, uint64_t creditedInList = 90)
      : payer(from),
        payee(to),
        payerIds(claimIdsOf(from)),
        purpose{claimIdsOf(to), 90, bytes32('n')},
        proof(signedProof(from, payerSalt, payerIds, purpose)),
        credits(Scene::tree({owned::creditEntry(owned::authCreditId(proof.authorization.id()), creditedInList),
                             owned::creditEntry(owned::authCreditId(bytes32('w')), 10)})),
        payeeLeaf(purpose.payee.keyFor(payeeSalt), 300 + creditedInList + 10, 0, owned::zeros(), 300) {
    payeeLeaf.credits.form = owned::ListOpening::Form::Two;
    payeeLeaf.credits.left = credits.level(credits.depth() - 1)[0]; // the root's children
    payeeLeaf.credits.right = credits.level(credits.depth() - 1)[1];
  }
  static challenge::OwnerProof signedProof(const utl::MlDsaKeyPair& from, const std::string& salt,
                                           const owned::Ids& ids, const owned::PurposeOpening& purpose) {
    challenge::OwnerProof p = ownerProof(ids.keyFor(salt), 0, 100, from, salt, ids);
    p.authorization.purpose = purpose.purpose();
    EXPECT_TRUE(p.authorization.sign(from.privateKey).isOk());
    return p;
  }
  std::string creditId() const { return owned::authCreditId(proof.authorization.id()); }
  /** The payer's leaf after the debit: 500 left, 100 debited by this authorization. */
  Owned payerLeaf() const { return Owned(proof.authorization.key, 500, 100, proof.authorization.id(), 600); }
  owned::Consent consent(uint64_t series = kSeries) const {
    owned::Consent c;
    c.publicKey = payee.publicKey;
    c.signature = owned::signTyped(payee.privateKey, owned::consentBytes(series, creditId())).value();
    return c;
  }
  challenge::Answer answer(const Tree& t, uint64_t creditAmount = 90) const {
    challenge::Answer a;
    a.form = challenge::Answer::Form::Credited;
    a.salt = payeeSalt;
    a.amount = payeeLeaf.amount;
    a.debited = payeeLeaf.debited;
    a.lastAuth = payeeLeaf.lastAuth;
    a.creditedBefore = payeeLeaf.creditedBefore;
    a.content = payeeLeaf.content;
    a.path = t.path(Scene::indexOf(t, payeeLeaf.leaf()));
    a.creditAmount = creditAmount;
    a.creditPath = credits.path(Scene::indexOf(credits, owned::creditEntry(creditId(), creditAmount)));
    return a;
  }
};

challenge::Opening creditOpening(const Payment& p, const Statement& debit) {
  challenge::Opening o;
  o.kind = challenge::Kind::Credited;
  o.statement = debit;
  o.key = p.proof.authorization.key;
  o.amount = 500;
  o.debited = 100;
  o.lastAuth = p.proof.authorization.id();
  o.other = bytes32('o');
  challenge::Opening::Credit c;
  c.payer = p.proof;
  c.purpose = p.purpose;
  c.consent = p.consent();
  o.credit = c;
  return o;
}

TEST(ChallengeTest, ACreditIsInThePayeesLeafOfTheDebitsPeriod) {
  Scene s;
  const Payment pay(s.claimantKey, s.otherKey);
  const Statement debit = s.statement(
      1, Leaf::leafStatementHash(pay.proof.authorization.key, 500, 100, pay.proof.authorization.id(), bytes32('o')));
  const Tree t = Scene::tree({pay.payerLeaf().leaf(), pay.payeeLeaf.leaf()});
  ASSERT_EQ(s.commit(t, 1), "");

  challenge::Opening o = creditOpening(pay, debit);
  // Only the payee, or a party it consents for, may ask: the answer shows its leaf.
  o.credit->consent.publicKey = s.claimantKey.publicKey;
  s.w.newIds = {kNew};
  EXPECT_TRUE(has(s.w.call(kProver, kBond, bond::M_CHALLENGE, o.encode(), 200), "not the payee's"));
  o.credit->consent = pay.consent(kSeries + 1);
  s.w.newIds = {kNew};
  EXPECT_TRUE(has(s.w.call(kProver, kBond, bond::M_CHALLENGE, o.encode(), 200), "consent does not verify"))
      << "a consent for another series";
  // An authorization the payer never signed would let anyone slash an honest holder.
  o = creditOpening(pay, debit);
  ASSERT_TRUE(o.credit->payer.authorization.sign(s.otherKey.privateKey).isOk());
  s.w.newIds = {kNew};
  EXPECT_TRUE(has(s.w.call(kProver, kBond, bond::M_CHALLENGE, o.encode(), 200), "signature"));
  o = creditOpening(pay, debit);
  o.credit->purpose.credited = 91;
  s.w.newIds = {kNew};
  EXPECT_TRUE(has(s.w.call(kProver, kBond, bond::M_CHALLENGE, o.encode(), 200), "not the authorization's"));

  s.w.newIds = {kNew};
  ASSERT_EQ(s.w.call(kProver, kBond, bond::M_CHALLENGE, creditOpening(pay, debit).encode(), 200), "");
  const auto terms = challenge::Terms::decode(s.w.state(kNew).terms).value();
  EXPECT_EQ(terms.commitment.root, t.root().hash) << "the debit's period";
  EXPECT_TRUE(terms.timely);

  challenge::Answer a = pay.answer(t);
  challenge::Answer wrongSalt = a;
  wrongSalt.salt = bytes32('x');
  EXPECT_TRUE(has(s.w.call(kOwner, kNew, challenge::M_ANSWER, wrongSalt.encode()), "payee's leaf"));
  challenge::Answer broken = a;
  broken.creditedBefore = 301;
  EXPECT_NE(s.w.call(kOwner, kNew, challenge::M_ANSWER, broken.encode()), "")
      << "another content: the path no longer reaches";
  ASSERT_EQ(s.w.call(kOwner, kNew, challenge::M_ANSWER, a.encode()), "");
  EXPECT_EQ(s.bondState().openChallenges, 0u);
}

TEST(ChallengeTest, ACreditTooSmallOrMissingLeavesTheChallengeStanding) {
  Scene s;
  const Payment pay(s.claimantKey, s.otherKey, 80); // the holder lists 80 of the 90
  const Statement debit = s.statement(
      1, Leaf::leafStatementHash(pay.proof.authorization.key, 500, 100, pay.proof.authorization.id(), bytes32('o')));
  const Tree t = Scene::tree({pay.payerLeaf().leaf(), pay.payeeLeaf.leaf()});
  ASSERT_EQ(s.commit(t, 1), "");
  s.w.newIds = {kNew};
  ASSERT_EQ(s.w.call(kProver, kBond, bond::M_CHALLENGE, creditOpening(pay, debit).encode(), 200), "");
  EXPECT_TRUE(has(s.w.call(kOwner, kNew, challenge::M_ANSWER, pay.answer(t, 80).encode()), "less than the purpose"));
  challenge::Answer claimed = pay.answer(t, 80);
  claimed.creditAmount = 90; // the path is 80's
  EXPECT_TRUE(has(s.w.call(kOwner, kNew, challenge::M_ANSWER, claimed.encode()), "payee's leaf"));
}

TEST(ChallengeTest, ADelegateConsentsAndTheDebitShowsInThePayersLeaf) {
  Scene s;
  const Payment pay(s.claimantKey, s.otherKey);
  const Tree t = Scene::tree({pay.payerLeaf().leaf(), pay.payeeLeaf.leaf()});
  ASSERT_EQ(s.commit(t, 1), "");
  const utl::MlDsaKeyPair watcher = keyPair();

  challenge::Opening o = creditOpening(pay, Statement{});
  o.statement = Statement{};
  o.amount = 500;
  o.debited = 100;
  o.credit->byLeaf = true;
  o.credit->period = 0;
  const Owned payerLeaf = pay.payerLeaf();
  o.credit->creditedBefore = payerLeaf.creditedBefore;
  o.credit->credits = payerLeaf.credits;
  o.credit->content = payerLeaf.content;
  o.credit->path = t.path(Scene::indexOf(t, payerLeaf.leaf()));
  owned::Consent::Delegate d;
  d.publicKey = watcher.publicKey;
  d.expirySlot = s.w.now.slot - 1;
  d.signature = owned::signTyped(watcher.privateKey, owned::consentBytes(kSeries, pay.creditId())).value();
  o.credit->consent.signature =
      owned::signTyped(s.otherKey.privateKey, owned::delegationBytes(kSeries, watcher.publicKey, d.expirySlot)).value();
  o.credit->consent.delegate = d;
  s.w.newIds = {kNew};
  EXPECT_TRUE(has(s.w.call(kProver, kBond, bond::M_CHALLENGE, o.encode(), 200), "expired")) << "needs no revoking";
  d.expirySlot = s.w.now.slot + 100;
  o.credit->consent.signature =
      owned::signTyped(s.otherKey.privateKey, owned::delegationBytes(kSeries, watcher.publicKey, d.expirySlot)).value();
  o.credit->consent.delegate = d;
  challenge::Opening wrongPeriod = o;
  wrongPeriod.debited = 99;
  s.w.newIds = {kNew};
  EXPECT_TRUE(has(s.w.call(kProver, kBond, bond::M_CHALLENGE, wrongPeriod.encode(), 200), "is not in period"));
  s.w.newIds = {kNew};
  ASSERT_EQ(s.w.call(kProver, kBond, bond::M_CHALLENGE, o.encode(), 200), "");
  const auto read = challenge::Opening::decode(o.encode());
  ASSERT_TRUE(read.isOk()) << read.error().message;
  EXPECT_FALSE(read.value().hasStatement());
  ASSERT_EQ(s.w.call(kOwner, kNew, challenge::M_ANSWER, pay.answer(t).encode()), "");
}

TEST(ChallengeTest, OnlyABondOpensOne) {
  Scene s;
  ASSERT_EQ(s.commit(s.standard(), 1), "");
  challenge::Terms t;
  t.bond = kBond;
  t.challenger = kProver;
  t.opening = challenge::Opening::decode(opening(s.first)).value();
  t.commitment.root = bytes32('r');
  NewAccount account{BuiltIn::CHALLENGE, t.encode(), kProver, challenge::capacityNeeded(), 200, 100};
  EXPECT_TRUE(has(s.w.make(kProver, kNew, account), "through its bond"))
      << "a challenge made by hand could tell the bond it was answered";
}

} // namespace
} // namespace pp::ledger::program
