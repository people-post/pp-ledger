#include "TestWorld.h"

#include "ledger/common/Utilities.h"
#include "ledger/program/Bond.h"
#include "ledger/program/BuiltIn.h"
#include "ledger/program/Challenge.h"
#include "ledger/program/Distribution.h"
#include "ledger/program/Owner.h"
#include "ledger/program/Series.h"
#include "ledger/program/Statement.h"
#include "ledger/program/Tree.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <string>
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

    bondTerms.owner = kOwner;
    bondTerms.series = kSeries;
    bondTerms.keys = {ownerKey.publicKey};
    bondTerms.proverShare = 1'000; // 10 %
    bondTerms.releaseDelaySlots = 720;
    bondTerms.rentPeriods = 1;
    bondTerms.checkWindowSlots = 720;
    NewAccount bond{BuiltIn::BOND, bondTerms.encode(), AccountIds::ID_RECYCLE, bond::capacityNeeded(), kStake, kStake};
    EXPECT_EQ(w.make(kOwner, kBond, bond), "");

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
                      0,
                      0};
    EXPECT_EQ(w.make(kOwner, kSeries, series), "");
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
    NewAccount account{BuiltIn::BOND, {}, AccountIds::ID_RECYCLE, bond::capacityNeeded(), 10, 10};
    change(t, account);
    if (account.terms.empty()) {
      account.terms = t.encode();
    }
    auto done = bond::Program().checkCreate(Creation{account, kNew, creator, true, s.w.now, s.w.network});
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
  EXPECT_EQ(s.w.balance(kBond), 0) << "nothing slashed stays in the bond";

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
  NewAccount account{BuiltIn::BOND, terms.encode(), AccountIds::ID_RECYCLE, bond::capacityNeeded(), kStake, kStake};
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

TEST(BondTest, ACommitmentIsNoDeeperThanASlashCanSplit) {
  Scene s(2); // a shard is 2 leaves deep: depth 1
  const uint8_t deepest = 1 + distribution::Params::MAX_SHARD_LEVELS;
  // An owner states the depth, and the ledger can't check it against the root: a tree too deep to
  // split in one call would be a bond no slash could pay out, whatever its owner signed.
  series::Commit c{bytes32('r'), 1'000, static_cast<uint8_t>(deepest + 1), 1, false};
  s.w.now.slot = *s.seriesTerms.endOf(0);
  EXPECT_TRUE(has(s.w.call(kOwner, kSeries, series::M_COMMIT, c.encode()), "deeper"));
  c.depth = Path::MAX_DEPTH;
  EXPECT_TRUE(has(s.w.call(kOwner, kSeries, series::M_COMMIT, c.encode()), "deeper"));
  c.depth = deepest;
  EXPECT_EQ(s.w.call(kOwner, kSeries, series::M_COMMIT, c.encode()), "");

  bond::Slash slash;
  slash.fault = bond::Fault::Equivocation;
  slash.first = s.statement(5, bytes32('a'));
  slash.second = s.statement(5, bytes32('b'));
  slash.shards.assign((size_t{1} << distribution::Params::MAX_SHARD_LEVELS) + 1, Node{bytes32('n'), 1});
  EXPECT_FALSE(bond::Slash::decode(slash.encode()).isOk()) << "more nodes than the deepest tree has shards";
}

TEST(BondTest, ARestOwedToAnAccountThatIsGoneIsRecycled) {
  Scene s;
  bond::Terms terms = s.bondTerms;
  terms.payTo = kElsewhere;
  NewAccount account{BuiltIn::BOND, terms.encode(), AccountIds::ID_RECYCLE, bond::capacityNeeded(), kStake, kStake};
  s.w.accounts.erase(kBond);
  ASSERT_EQ(s.w.make(kOwner, kBond, account), "");
  // The account the terms pay ended since (its rent, or it never was): the slash still goes through.
  s.w.accounts.erase(kElsewhere);
  s.w.finalized = *s.seriesTerms.graceEndOf(0) + 1;
  ASSERT_EQ(s.w.call(kProver, kBond, bond::M_SLASH, slashFor(bond::Fault::Missed)), "");
  EXPECT_EQ(s.bondState().status, bond::Status::Slashed);
  EXPECT_EQ(s.w.balance(kProver), 1'000 + 1'000);
  EXPECT_EQ(s.w.balance(AccountIds::ID_RECYCLE), 9'000);
  EXPECT_EQ(s.w.balance(kBond), 0);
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
  EXPECT_EQ(s.w.balance(kOwner), before + static_cast<int64_t>(kStake));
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

TEST(ChallengeTest, AHoldsChallengeIsAnsweredByTheLeafOrALaterStatement) {
  Scene s;
  const Leaf mine = s.claimLeaf(s.claimantKey.publicKey, 600);
  const std::string other = bytes32('o');
  const Statement says = s.statement(1, Leaf::leafStatementHash(mine.key, 600, 0, owned::zeros(), other));
  const Tree t = Scene::tree({mine, s.claimLeaf(s.otherKey.publicKey, 400)});
  ASSERT_EQ(s.commit(t, 3), "");
  s.w.newIds = {kNew};
  EXPECT_TRUE(
      has(s.w.call(kProver, kBond, bond::M_CHALLENGE, opening(says, challenge::Kind::Holds, mine.key, 601, other), 200),
          "name that leaf"));
  s.w.newIds = {kNew};
  ASSERT_EQ(
      s.w.call(kProver, kBond, bond::M_CHALLENGE, opening(says, challenge::Kind::Holds, mine.key, 600, other), 200),
      "");

  challenge::Answer byLeaf;
  byLeaf.form = challenge::Answer::Form::Path;
  byLeaf.contentHash = mine.contentHash;
  byLeaf.amount = 600;
  byLeaf.path = t.path(Scene::indexOf(t, mine));
  challenge::Answer less = byLeaf;
  less.amount = 599;
  EXPECT_TRUE(has(s.w.call(kOwner, kNew, challenge::M_ANSWER, less.encode()), "less"));

  // A later debit, signed in the same period, answers it as well.
  challenge::Answer later;
  later.form = challenge::Answer::Form::Later;
  later.laterAmount = 100;
  later.laterLastAuth = owned::zeros();
  later.laterOther = bytes32('p');
  later.later = s.statement(4, Leaf::leafStatementHash(mine.key, 100, 0, owned::zeros(), later.laterOther));
  EXPECT_TRUE(has(s.w.call(kOwner, kNew, challenge::M_ANSWER, later.encode()), "later one of the same period"))
      << "past the period's last sequence";
  later.later =
      s.statement(2, Leaf::leafStatementHash(std::string{'\x80', 'x'}, 100, 0, owned::zeros(), later.laterOther));
  EXPECT_TRUE(has(s.w.call(kOwner, kNew, challenge::M_ANSWER, later.encode()), "same leaf"));
  later.later = s.statement(2, Leaf::leafStatementHash(mine.key, 100, 0, owned::zeros(), later.laterOther));
  ASSERT_EQ(s.w.call(kOwner, kNew, challenge::M_ANSWER, later.encode()), "");
  EXPECT_EQ(s.bondState().openChallenges, 0u);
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
