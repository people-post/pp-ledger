#include "ledger/common/Utilities.h"
#include "ledger/program/Bond.h"
#include "ledger/program/BuiltIn.h"
#include "ledger/program/Distribution.h"
#include "ledger/program/Series.h"
#include "ledger/program/Tree.h"

#include <gtest/gtest.h>

#include <functional>
#include <memory>

#include <string>
#include <vector>

namespace pp::ledger::program::series {
namespace {

constexpr uint64_t kOwner = AccountIds::ID_FIRST_USER + 1;
constexpr uint64_t kOther = AccountIds::ID_FIRST_USER + 2;
constexpr uint64_t kSeries = AccountIds::ID_FIRST_USER + 100;
constexpr uint64_t kBond = AccountIds::ID_FIRST_USER + 101;
constexpr uint64_t kSlotDuration = 5;

Network testNetwork() {
  Network n;
  n.slotDuration = kSlotDuration;
  n.maxPledges = 4;
  n.params[BuiltIn::SERIES] = series::Params{}.encode(); // K 30, grace a day to a week, late fee 1 %
  return n;
}

/** One day of 5 s slots. */
constexpr uint64_t kDay = 17'280;

Terms terms(uint64_t bond = 0) {
  Terms t;
  t.owner = kOwner;
  t.startSlot = 1'000;
  t.periodSlots = kDay;
  t.deadlineSlots = 720; // an hour
  t.graceSlots = 3 * kDay;
  t.kept = 2;
  t.domain = "example:balance";
  t.bond = bond;
  t.lateFee = bond != 0 ? 100 : 0;
  return t;
}

/** A host with one series account, a bond, and what a call moved. */
struct FakeHost : Host {
  ProgramAccount account;
  ProgramAccount bondAccount;
  Network network_ = testNetwork();
  Now now_;
  uint64_t caller_ = kOwner;
  uint64_t value_ = 0;
  std::vector<Pledge> pledges_;
  std::map<uint64_t, uint64_t> paid; // to → amount
  /** The series' own balance: rent of 1 a slot, ahead of every window by default (PG046). */
  int64_t balance_ = 10'000'000;

  explicit FakeHost(const Terms& t) {
    account.program = BuiltIn::SERIES;
    account.terms = t.encode();
    account.capacity = t.capacityNeeded(network_.maxPledges);
    bondAccount.program = BuiltIn::BOND;
    bondAccount.held = 1'000'000;
    bond::Terms named; // the bond names this series back
    named.owner = kOwner;
    named.series = kSeries;
    named.keys = {std::string(utl::kMlDsaPublicKeyBytes, 'k')};
    named.seriesTerms = std::string(32, 't'); // the series doesn't check what the bond binds
    bondAccount.terms = named.encode();
  }

  uint64_t self() const override { return kSeries; }
  uint64_t caller() const override { return caller_; }
  bool callerIsSigner() const override { return true; }
  uint64_t value() const override { return value_; }
  Now now() const override { return now_; }
  const Network& network() const override { return network_; }
  Roe<uint64_t> finalizedSlot() override { return uint64_t{0}; }
  Roe<std::string> signerKey(uint32_t) override { return Error("no keys here"); }
  Roe<uint64_t> rentOf(const NewAccount&) override { return uint64_t{1}; }
  const ProgramAccount& state() const override { return account; }
  Roe<AccountView> readAccount(uint64_t accountId) override {
    if (accountId == kSeries) {
      AccountView view;
      view.wallet.mBalances[AccountIds::ID_GENESIS] = balance_;
      view.program = std::make_shared<const ProgramAccount>(account);
      return view;
    }
    if (accountId != kBond || bondAccount.program == 0) {
      return Error("no account " + std::to_string(accountId));
    }
    AccountView view;
    view.wallet.mBalances[AccountIds::ID_GENESIS] = static_cast<int64_t>(bondAccount.held) + balance_;
    view.program = std::make_shared<const ProgramAccount>(bondAccount);
    return view;
  }
  Roe<std::vector<Pledge>> pledges() override { return pledges_; }
  Roe<void> transfer(uint64_t to, uint64_t, uint64_t amount) override {
    paid[to] += amount;
    return {};
  }
  Roe<void> setHeld(uint64_t) override { return Error("unused"); }
  Roe<void> writeStorage(std::string_view key, uint64_t offset, std::string_view bytes) override {
    return account.write(key, offset, bytes) ? Roe<void>{} : Roe<void>(Error("past the capacity"));
  }
  Roe<uint64_t> create(const NewAccount&) override { return Error("unused"); }
  Roe<void> call(uint64_t, uint16_t, std::string_view, uint64_t) override { return Error("unused"); }
  /** What the series asked of the host's pledge check, which the engine runs (PG021). */
  std::vector<bool> pledgesSet;
  Roe<void> setPledge(bool pledged) override {
    pledgesSet.push_back(pledged);
    return {};
  }

  State read() {
    auto s = State::read(*Terms::decode(account.terms), account);
    EXPECT_TRUE(s.isOk()) << s.error().message;
    return s ? s.value() : State{};
  }
  /** "" or why the commitment was refused. */
  std::string commit(uint64_t slot, Commit c, uint64_t value = 0) {
    now_.slot = slot;
    now_.height = slot / 2;
    value_ = value;
    paid.clear();
    auto done = Program().call(*this, M_COMMIT, c.encode());
    return done ? std::string() : done.error().message;
  }
};

Commit commitment(uint64_t lastSequence, uint64_t total = 0, bool final = false) {
  Commit c;
  c.root = std::string(32, static_cast<char>('a' + lastSequence % 26));
  c.total = total;
  c.depth = 3;
  c.lastSequence = lastSequence;
  c.final = final;
  return c;
}

bool has(const std::string& text, const std::string& part) {
  return text.find(part) != std::string::npos;
}

TEST(SeriesTest, TermsReadBackExactly) {
  const Terms t = terms(kBond);
  auto read = Terms::decode(t.encode());
  ASSERT_TRUE(read.isOk());
  EXPECT_EQ(read.value().encode(), t.encode());
  EXPECT_FALSE(Terms::decode(t.encode() + "x").isOk());
  std::string other = t.encode();
  other[0] = 2;
  EXPECT_TRUE(has(Terms::decode(other).error().message, "update needed"));

  EXPECT_EQ(*t.endOf(0), 1'000 + kDay);
  EXPECT_EQ(*t.deadlineOf(1), 1'000 + 2 * kDay + 720);
  EXPECT_EQ(*t.graceEndOf(1), 1'000 + 5 * kDay + 720);
  EXPECT_EQ(t.capacityNeeded(4), (16u + 5 + 17) + (16 + 4 + 2 * 81));
  Terms covered = t;
  covered.coverRatio = 3;
  EXPECT_EQ(covered.capacityNeeded(4), t.capacityNeeded(4) + 4 * 8) << "room for the pledges it counts";

  auto c = Commit::decode(commitment(9, 40, true).encode());
  ASSERT_TRUE(c.isOk());
  EXPECT_EQ(c.value().lastSequence, 9u);
  EXPECT_TRUE(c.value().final);
  std::string badFinal = commitment(9).encode();
  badFinal[badFinal.size() - 9] = 2; // the final flag, before the deposits credited
  EXPECT_FALSE(Commit::decode(badFinal).isOk());
  EXPECT_FALSE(Commit::decode(commitment(9, uint64_t{1} << 63).encode()).isOk());
}

TEST(SeriesTest, CreationKeepsToTheNetworksBounds) {
  auto check = [](const Terms& t, uint64_t creator = kOwner, uint64_t slot = 900) {
    NewAccount account;
    account.program = BuiltIn::SERIES;
    account.terms = t.encode();
    account.capacity = t.capacityNeeded(testNetwork().maxPledges);
    Now now;
    now.slot = slot;
    auto done = Program().checkCreate(Creation{account, kSeries, creator, true, now, testNetwork(), {}, {}});
    return done ? std::string() : done.error().message;
  };
  EXPECT_EQ(check(terms()), "");
  EXPECT_EQ(check(terms(kBond)), "");
  EXPECT_NE(check(terms(), kOther), "") << "made by its owner";
  EXPECT_NE(check(terms(), kOwner, 1'001), "") << "starts in the past";

  auto changed = [&](const std::function<void(Terms&)>& change) {
    Terms t = terms(kBond);
    change(t);
    return check(t);
  };
  EXPECT_NE(changed([](Terms& t) { t.periodSlots = 0; }), "");
  EXPECT_NE(changed([](Terms& t) { t.periodSlots = (uint64_t{1} << 40) + 1; }), "");
  EXPECT_TRUE(has(changed([](Terms& t) { t.graceSlots = kDay - 1; }), "grace")) << "below a day";
  EXPECT_EQ(changed([](Terms& t) { t.graceSlots = 7 * kDay; }), "") << "a week";
  EXPECT_TRUE(has(changed([](Terms& t) { t.graceSlots = 7 * kDay + 1; }), "grace"));
  EXPECT_NE(changed([](Terms& t) { t.kept = 0; }), "");
  EXPECT_NE(changed([](Terms& t) { t.kept = 31; }), "");
  EXPECT_NE(changed([](Terms& t) { t.domain.clear(); }), "");
  EXPECT_NE(changed([](Terms& t) { t.lateFee = 99; }), "") << "below 1 % a day";
  EXPECT_NE(changed([](Terms& t) { t.lateFee = 10'001; }), "");
  EXPECT_NE(changed([](Terms& t) { t.bond = AccountIds::ID_FEE; }), "") << "a system account is no bond";
  EXPECT_NE(changed([](Terms& t) {
              t.bond = 0;
              t.lateFee = 100;
            }),
            "")
      << "a late fee without a bond";
  EXPECT_NE(changed([](Terms& t) {
              t.bond = 0;
              t.lateFee = 0;
              t.coverRatio = 2;
            }),
            "")
      << "cover without a bond";

  NewAccount small;
  small.program = BuiltIn::SERIES;
  small.terms = terms().encode();
  small.capacity = terms().capacityNeeded(testNetwork().maxPledges) - 1;
  EXPECT_FALSE(Program().checkCreate(Creation{small, kSeries, kOwner, true, {}, testNetwork(), {}, {}}).isOk());
}

TEST(SeriesTest, TheLateFeeIsByTimeLate) {
  const Terms daily = terms(kBond);
  // 1 % a day of 1 000 000, a quarter of a day late: 2 500.
  EXPECT_EQ(lateFee(daily, 1'000'000, kDay / 4, kSlotDuration), 2'500u);
  EXPECT_EQ(lateFee(daily, 1'000'000, 0, kSlotDuration), 0u);
  EXPECT_EQ(lateFee(daily, 1'000'000, 1, kSlotDuration), 1u) << "rounded up";
  EXPECT_EQ(lateFee(daily, 1'000'000, 3 * kDay, kSlotDuration), 10'000u) << "never more than one period's worth";
  Terms weekly = daily;
  weekly.periodSlots = 7 * kDay;
  EXPECT_EQ(lateFee(weekly, 1'000'000, 720, kSlotDuration), 417u) << "an hour late";
  EXPECT_EQ(lateFee(weekly, 1'000'000, 3 * kDay, kSlotDuration), 30'000u);

  Terms most = daily;
  most.lateFee = 10'000;
  most.periodSlots = uint64_t{1} << 40;
  const uint64_t maxAmount = (uint64_t{1} << 63) - 1;
  EXPECT_EQ(lateFee(most, maxAmount, uint64_t{1} << 40, kSlotDuration), maxAmount) << "capped, not wrapped";
}

TEST(SeriesTest, StandingFollowsTheNextPeriodsDeadlineAndGrace) {
  const Terms t = terms();
  State s;
  const uint64_t deadline = *t.deadlineOf(0);
  EXPECT_EQ(standing(t, s, 0), Standing::Current);
  EXPECT_EQ(standing(t, s, deadline), Standing::Current);
  EXPECT_EQ(standing(t, s, deadline + 1), Standing::Late);
  EXPECT_EQ(standing(t, s, deadline + t.graceSlots), Standing::Late);
  EXPECT_EQ(standing(t, s, deadline + t.graceSlots + 1), Standing::Missed);
  s.next = 1;
  EXPECT_EQ(standing(t, s, deadline + 1), Standing::Current) << "period 1's deadline is a period later";
  EXPECT_EQ(standing(t, s, deadline + t.periodSlots + 1), Standing::Late);
  s.ended = true;
  EXPECT_EQ(standing(t, s, uint64_t{1} << 62), Standing::Closed);
  EXPECT_EQ(toString(Standing::Missed), "missed");
}

TEST(SeriesTest, CommitmentsComeInOrderAfterEachPeriod) {
  const Terms t = terms();
  FakeHost host(t);
  const uint64_t end0 = *t.endOf(0);
  EXPECT_TRUE(has(host.commit(end0 - 1, commitment(5)), "has not ended"));
  host.caller_ = kOther;
  EXPECT_TRUE(has(host.commit(end0, commitment(5)), "owner"));
  host.caller_ = kOwner;
  ASSERT_EQ(host.commit(end0, commitment(5), 7), "");
  EXPECT_EQ(host.paid[kOwner], 7u) << "on time: the value goes back";
  EXPECT_EQ(host.paid.count(AccountIds::ID_FEE), 0u);

  State s = host.read();
  ASSERT_EQ(s.next, 1u);
  ASSERT_EQ(s.kept.size(), 1u);
  EXPECT_EQ(s.kept[0].period, 0u);
  EXPECT_EQ(s.kept[0].lastSequence, 5u);
  EXPECT_EQ(s.kept[0].height, end0 / 2);
  EXPECT_EQ(s.kept[0].root, commitment(5).root);

  EXPECT_TRUE(has(host.commit(*t.endOf(1), commitment(4)), "never goes back"));
  ASSERT_EQ(host.commit(*t.endOf(1), commitment(5)), "") << "an empty period keeps the sequence";
  ASSERT_EQ(host.commit(*t.endOf(2), commitment(9)), "");
  s = host.read();
  ASSERT_EQ(s.next, 3u);
  ASSERT_EQ(s.kept.size(), 2u) << "K = 2: period 0 is dropped";
  EXPECT_EQ(s.kept[0].period, 1u);
  EXPECT_EQ(s.kept[1].period, 2u);
  EXPECT_EQ(s.floor, 5u);
  EXPECT_EQ(host.account.storage.at("ring").size(), 2 * Kept::BYTES);

  // PG018: the oldest kept commitment at or above a sequence holds it.
  EXPECT_FALSE(s.periodOf(3)) << "covered by period 0, no longer kept";
  EXPECT_FALSE(s.periodOf(5)) << "period 1 repeats 5, but period 0 committed it first";
  EXPECT_EQ(s.periodOf(6)->period, 2u);
  EXPECT_EQ(s.periodOf(9)->period, 2u);
  EXPECT_FALSE(s.periodOf(10)) << "not committed yet";
}

TEST(SeriesTest, ALateCommitmentPaysTheFeeAndAMissedOneNeverComes) {
  const Terms t = terms(kBond);
  FakeHost host(t);
  const uint64_t deadline = *t.deadlineOf(0);
  EXPECT_TRUE(has(host.commit(deadline + kDay / 4, commitment(1), 2'499), "late fee of 2500"));
  ASSERT_EQ(host.commit(deadline + kDay / 4, commitment(1), 3'000), "");
  EXPECT_EQ(host.paid[AccountIds::ID_FEE], 2'500u);
  EXPECT_EQ(host.paid[kOwner], 500u);

  // Without a bond a late commitment is free.
  FakeHost free(terms());
  ASSERT_EQ(free.commit(deadline + kDay / 4, commitment(1), 0), "");
  EXPECT_TRUE(free.paid.empty());

  const uint64_t graceEnd = *t.graceEndOf(1);
  EXPECT_TRUE(has(host.commit(graceEnd + 1, commitment(2), 1'000'000), "missed"));
  EXPECT_EQ(host.read().next, 1u);

  host.bondAccount.program = 0;
  EXPECT_TRUE(has(host.commit(*t.deadlineOf(1) + 1, commitment(2), 1'000'000), "bond"));
}

TEST(SeriesTest, AFinalCommitmentEndsTheSeries) {
  const Terms t = terms();
  FakeHost host(t);
  ASSERT_EQ(host.commit(*t.endOf(0), commitment(4, 0, true)), "");
  State s = host.read();
  EXPECT_TRUE(s.ended);
  EXPECT_EQ(standing(t, s, uint64_t{1} << 50), Standing::Closed) << "never missed after it";
  EXPECT_EQ(s.periodOf(99)->period, 0u) << "nothing later will cover it";
  EXPECT_TRUE(has(host.commit(*t.endOf(1), commitment(5)), "ended"));
}

TEST(SeriesTest, CoverBoundsATotalByTheBondAndThePledges) {
  Terms t = terms(kBond);
  t.coverRatio = 3;
  FakeHost host(t);
  host.bondAccount.held = 100;
  host.pledges_ = {{kOwner, 250}, {kOther, 60}, {kOther + 1, -40}};
  const uint64_t end0 = *t.endOf(0);
  EXPECT_TRUE(has(host.commit(end0, commitment(1, 301)), "3 times the bond's 100"));
  EXPECT_EQ(host.commit(end0, commitment(1, 300)), "");
  host.pledges_ = {{kOwner, 250}, {kOther, 40}};
  EXPECT_TRUE(has(host.commit(*t.endOf(1), commitment(2, 291)), "290 pledged"));
  EXPECT_EQ(host.commit(*t.endOf(1), commitment(2, 290)), "");
}

TEST(SeriesTest, AnAccountPledgesToASeriesWithCoverByItsOwnCall) {
  // The engine checks the pledger (its own call, an ordinary account, one pledge, room): the series
  // asks it only when it counts pledges (PG021).
  const auto why = [](const Roe<void>& r) { return r ? std::string() : r.error().message; };
  Terms t = terms(kBond);
  t.coverRatio = 3;
  FakeHost host(t);
  ASSERT_TRUE(Program{}.call(host, M_PLEDGE, "").isOk());
  ASSERT_TRUE(Program{}.call(host, M_UNPLEDGE, "").isOk());
  EXPECT_EQ(host.pledgesSet, (std::vector<bool>{true, false}));
  EXPECT_TRUE(has(why(Program{}.call(host, M_PLEDGE, "x")), "no arguments"));

  FakeHost uncovered(terms(kBond));
  EXPECT_TRUE(has(why(Program{}.call(uncovered, M_PLEDGE, "")), "no cover"));
  EXPECT_TRUE(Program{}.call(uncovered, M_UNPLEDGE, "").isOk()) << "lifting a pledge is always the pledger's";
  EXPECT_EQ(uncovered.pledgesSet, std::vector<bool>{false});
}

TEST(SeriesTest, ABondOfAnotherOwnerDoesNotBackTheSeries) {
  // The id a series names can hold a bond somebody else made, naming the series back: its stake is
  // not this owner's to lose, so the series commits with no such bond (PG045).
  Terms t = terms(kBond);
  t.coverRatio = 3;
  FakeHost host(t);
  host.pledges_ = {{kOwner, 250}};
  bond::Terms theirs = bond::Terms::decode(host.bondAccount.terms).value();
  theirs.owner = kOther;
  host.bondAccount.terms = theirs.encode();
  EXPECT_TRUE(has(host.commit(*t.endOf(0), commitment(1, 100)), "another owner"));
  EXPECT_EQ(host.read().next, 0u);
  theirs.owner = kOwner;
  host.bondAccount.terms = theirs.encode();
  EXPECT_EQ(host.commit(*t.endOf(0), commitment(1, 100)), "");
}

TEST(SeriesTest, WithABondATreeIsNoDeeperThanASettlementCanSplit) {
  // The owner states the depth, and nothing in the root contradicts it. A settlement splits the tree into
  // shards in one call, so a series that a bond answers for commits no tree deeper than that.
  const uint8_t deepest = distribution::Params{}.maxTreeDepth(); // this network sets no shard: the default's
  EXPECT_EQ(deepest, 30u);
  Terms t = terms(kBond);
  FakeHost host(t);
  Commit c = commitment(1);
  c.depth = static_cast<uint8_t>(deepest + 1);
  EXPECT_TRUE(has(host.commit(*t.endOf(0), c), "deeper than a settlement can split"));
  c.depth = deepest;
  EXPECT_EQ(host.commit(*t.endOf(0), c), "");

  host.network_.params[BuiltIn::DISTRIBUTION] = distribution::Params{uint64_t{1} << 10}.encode();
  c = commitment(2);
  c.depth = 21;
  EXPECT_TRUE(has(host.commit(*t.endOf(1), c), "20 at most")) << "the network's shard, 10 deep";
  c.depth = 20;
  EXPECT_EQ(host.commit(*t.endOf(1), c), "");

  // No bond, no settlement: a series that only anchors keeps the tree format's own limit.
  FakeHost plain(terms());
  c = commitment(1);
  c.depth = Path::MAX_DEPTH;
  EXPECT_EQ(plain.commit(*t.endOf(0), c), "");
}

} // namespace
} // namespace pp::ledger::program::series
