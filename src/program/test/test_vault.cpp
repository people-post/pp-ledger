#include "TestWorld.h"

#include "ledger/common/Utilities.h"
#include "ledger/program/Bond.h"
#include "ledger/program/BuiltIn.h"
#include "ledger/program/Challenge.h"
#include "ledger/program/Series.h"
#include "ledger/program/Vault.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <string>

namespace pp::ledger::program {
namespace {

constexpr uint64_t kOwner = AccountIds::ID_FIRST_USER + 1;
constexpr uint64_t kStranger = AccountIds::ID_FIRST_USER + 2;
constexpr uint64_t kSeries = AccountIds::ID_FIRST_USER + 100;
constexpr uint64_t kBond = AccountIds::ID_FIRST_USER + 101;
constexpr uint64_t kVault = AccountIds::ID_FIRST_USER + 102;
constexpr uint64_t kStake = 10'000;
/** What each account is funded with above what it holds: rent of 3 a day, a month ahead. */
constexpr uint64_t kRent = 90;

bool has(const std::string& text, const std::string& part) {
  return text.find(part) != std::string::npos;
}

std::string missed() {
  bond::Slash slash;
  slash.fault = bond::Fault::Missed;
  return slash.encode();
}

/** A series with a vault and a bond, made in order: series, vault, bond (PG047). */
struct Scene {
  test::World w;
  series::Terms seriesTerms;
  vault::Terms vaultTerms;
  bond::Terms bondTerms;

  Scene() {
    w.network.slotDuration = 5;
    w.network.maxPledges = 4;
    w.network.params[BuiltIn::SERIES] = series::Params{30, 3600, 86'400, 100}.encode();
    w.network.params[BuiltIn::BOND] = bond::Params{3600, 1, 3600, 1'000}.encode();
    w.network.params[BuiltIn::VAULT] = vault::Params{50}.encode();
    w.network.params[BuiltIn::CHALLENGE] = challenge::Params{100, 3600}.encode(); // an answer window of 720 slots
    w.network.renewalSeconds = 86'400;
    w.network.networkId = "test-net";
    w.now.slot = 50;
    w.user(kOwner, 100'000);
    w.user(kStranger, 100'000);
    w.user(AccountIds::ID_RECYCLE, 0);

    seriesTerms.owner = kOwner;
    seriesTerms.startSlot = 100;
    seriesTerms.periodSlots = 100;
    seriesTerms.deadlineSlots = 10;
    seriesTerms.graceSlots = 720;
    seriesTerms.kept = 3;
    seriesTerms.domain = "example:balance";
    seriesTerms.bond = kBond;
    seriesTerms.lateFee = 100;
    seriesTerms.vault = kVault;

    vaultTerms.owner = kOwner;
    vaultTerms.series = kSeries;
    vaultTerms.bond = kBond;
    vaultTerms.seriesTerms = series::termsHash(seriesTerms.encode());
    vaultTerms.depositsKept = 8;
    vaultTerms.payoutsKept = 4;
    vaultTerms.minDeposit = 50;

    bondTerms.owner = kOwner;
    bondTerms.series = kSeries;
    bondTerms.keys = {std::string(utl::kMlDsaPublicKeyBytes, 'k')};
    bondTerms.faults = bond::Terms::ALL_FAULTS;
    bondTerms.proverShare = 1'000;
    bondTerms.releaseDelaySlots = 720;
    bondTerms.rentPeriods = 1;
    bondTerms.checkWindowSlots = 720;
    bondTerms.seriesTerms = vaultTerms.seriesTerms;
    bondTerms.vault = kVault;
    bondTerms.timelyPeriods = 22; // ⌊(10 + 720 + 720 + 720) / 100⌋ + 1
  }

  std::string makeSeries(uint64_t by = kOwner) {
    return w.make(by, kSeries,
                  NewAccount{BuiltIn::SERIES, seriesTerms.encode(), AccountIds::ID_RECYCLE,
                             seriesTerms.capacityNeeded(w.network.maxPledges), kRent, 0});
  }
  std::string makeVault(uint64_t by = kOwner, uint64_t amount = kRent) {
    return w.make(by, kVault,
                  NewAccount{BuiltIn::VAULT, vaultTerms.encode(), AccountIds::ID_RECYCLE,
                             vault::capacityNeeded(vaultTerms), amount, 0});
  }
  std::string makeBond() {
    return w.make(kOwner, kBond,
                  NewAccount{BuiltIn::BOND, bondTerms.encode(), AccountIds::ID_RECYCLE, bond::capacityNeeded(bondTerms),
                             kStake + kRent, kStake});
  }
};

TEST(VaultTest, TermsAndRecordsReadBackExactly) {
  Scene s;
  const vault::Terms& t = s.vaultTerms;
  auto read = vault::Terms::decode(t.encode());
  ASSERT_TRUE(read.isOk()) << read.error().message;
  EXPECT_EQ(read.value().encode(), t.encode());
  std::string other = t.encode();
  other[0] = 2;
  EXPECT_TRUE(has(vault::Terms::decode(other).error().message, "update needed"));
  EXPECT_FALSE(vault::Terms::decode(t.encode() + "x").isOk());
  EXPECT_EQ(vault::capacityNeeded(t), (16u + 5 + 17) + (16 + 8 + 8 * 64) + (16 + 7 + 4 * 73));

  vault::Deposit d{kStranger, 70, 20, 123, std::string(32, 'r')};
  ASSERT_EQ(d.encode().size(), vault::Deposit::BYTES);
  EXPECT_EQ(vault::Deposit::decode(d.encode()).value(), d);
  d.returning = 71;
  EXPECT_FALSE(vault::Deposit::decode(d.encode()).isOk()) << "never returning more than is left";

  ProgramAccount account;
  EXPECT_EQ(vault::State::read(account).value().deposits, 0u) << "nothing recorded yet";
  vault::State st{3, 1, vault::Phase::Drained};
  account.storage["state"] = st.encode();
  EXPECT_EQ(vault::State::read(account).value().phase, vault::Phase::Drained);
  account.storage["state"][16] = 3;
  EXPECT_FALSE(vault::State::read(account).isOk());

  EXPECT_TRUE(vault::Params{}.check().isOk());
  EXPECT_FALSE(vault::Params{0}.check().isOk());
  EXPECT_EQ(vault::Params::decode(vault::Params{77}.encode()).value().minDeposit, 77u);
}

TEST(VaultTest, ASeriesWithAVaultHasABondAndNoCoverRatio) {
  Scene s;
  series::Terms& t = s.seriesTerms;
  t.coverRatio = 2;
  EXPECT_TRUE(has(s.makeSeries(), "no cover ratio"));
  t.coverRatio = 0;
  t.vault = kBond;
  EXPECT_TRUE(has(s.makeSeries(), "of its own"));
  t.vault = kVault;
  t.bond = 0;
  t.lateFee = 0;
  EXPECT_TRUE(has(s.makeSeries(), "a bond's"));
}

TEST(VaultTest, TheStakeGoesLastSeriesVaultBond) {
  Scene s;
  // Nothing before its series.
  EXPECT_TRUE(has(s.makeVault(), "is not there"));
  ASSERT_EQ(s.makeSeries(), "");
  // The bond waits for the vault: a stranger taking the vault's id costs the owner a remade account,
  // never a stake.
  EXPECT_TRUE(has(s.makeBond(), "vault " + std::to_string(kVault) + " is not there"));
  EXPECT_TRUE(has(s.makeVault(kStranger), "made by its owner"));
  ASSERT_EQ(s.makeVault(), "");
  ASSERT_EQ(s.makeBond(), "");
  EXPECT_EQ(s.w.state(kBond).program, BuiltIn::BOND);
}

TEST(VaultTest, TheVaultIsTheSeriesOwnersAndBindsItsTerms) {
  Scene s;
  ASSERT_EQ(s.makeSeries(), "");
  const vault::Terms good = s.vaultTerms;

  s.vaultTerms.owner = kStranger;
  EXPECT_TRUE(has(s.makeVault(kStranger), "another owner"));
  s.vaultTerms = good;
  s.vaultTerms.bond = kBond + 7;
  EXPECT_TRUE(has(s.makeVault(), "names another vault or bond"));
  s.vaultTerms = good;
  s.vaultTerms.seriesTerms = std::string(32, 'x');
  EXPECT_TRUE(has(s.makeVault(), "not the one the vault was made for"));
  s.vaultTerms = good;
  s.vaultTerms.minDeposit = 49;
  EXPECT_TRUE(has(s.makeVault(), "least deposit is at least 50"));
  s.vaultTerms = good;
  s.vaultTerms.depositsKept = 0;
  EXPECT_TRUE(has(s.makeVault(), "1 to"));
  s.vaultTerms = good;
  EXPECT_TRUE(has(s.w.make(kOwner, kVault,
                           NewAccount{BuiltIn::VAULT, good.encode(), AccountIds::ID_RECYCLE,
                                      vault::capacityNeeded(good), kRent, 1}),
                  "holding nothing"));
  EXPECT_TRUE(has(s.w.make(kOwner, kVault,
                           NewAccount{BuiltIn::VAULT, good.encode(), kOwner, vault::capacityNeeded(good), kRent, 0}),
                  "recycle"));
  EXPECT_TRUE(has(s.w.make(kOwner, kVault,
                           NewAccount{BuiltIn::VAULT, good.encode(), AccountIds::ID_RECYCLE,
                                      vault::capacityNeeded(good) - 1, kRent, 0}),
                  "capacity"));
  ASSERT_EQ(s.makeVault(), "");
}

TEST(VaultTest, ABondWithAVaultSlashesForEverythingIntoDistributions) {
  Scene s;
  ASSERT_EQ(s.makeSeries(), "");
  ASSERT_EQ(s.makeVault(), "");
  const bond::Terms good = s.bondTerms;
  s.bondTerms.faults = bond::Terms::ALL_FAULTS & ~uint8_t{1};
  EXPECT_TRUE(has(s.makeBond(), "all three faults"));
  s.bondTerms = good;
  s.bondTerms.payTo = kOwner;
  EXPECT_TRUE(has(s.makeBond(), "all three faults"));
  s.bondTerms = good;
  s.bondTerms.vault = 0;
  s.bondTerms.timelyPeriods = 0;
  EXPECT_TRUE(has(s.makeBond(), "names another bond or vault")) << "the series' vault, not none";
  // Its timely challenges counted by period over every period that can have one answerable (PG047).
  s.bondTerms = good;
  EXPECT_EQ(bond::timelyPeriodsNeeded(s.seriesTerms, good.checkWindowSlots, s.w.network), 22u);
  s.bondTerms.timelyPeriods = 21;
  EXPECT_TRUE(has(s.makeBond(), "over 22 to"));
  s.bondTerms = good;
  ASSERT_EQ(s.makeBond(), "");
}

TEST(VaultTest, TheBondsCreationChecksTheRentOfAllThree) {
  // PG047 (6): the series, the bond and the vault each pay their rent through period 0's windows.
  Scene s;
  ASSERT_EQ(s.makeSeries(), "");
  ASSERT_EQ(s.makeVault(kOwner, 2), "");
  EXPECT_TRUE(has(s.makeBond(), "The vault needs 3 for its rent through slot 1650, and has 2"));
  s.w.accounts.at(kVault).balance = 3;
  ASSERT_EQ(s.makeBond(), "");
  s.w.accounts.erase(kBond);
  s.w.accounts.at(kSeries).balance = 2;
  EXPECT_TRUE(has(s.makeBond(), "The series needs 3"));
  s.w.accounts.at(kSeries).balance = 3;
  ASSERT_EQ(s.w.make(kOwner, kBond,
                     NewAccount{BuiltIn::BOND, s.bondTerms.encode(), AccountIds::ID_RECYCLE,
                                bond::capacityNeeded(s.bondTerms), kStake + 2, kStake}),
            "The bond needs 3 for its rent through slot 1650, and has 2");
}

TEST(VaultTest, TheBondCountsTimelyChallengesByPeriodExactly) {
  // PG047 (8): a ring of (period, count) and a stuck period for counts that left it unanswered.
  bond::Timely t;
  t.ring.assign(4, {0, 0});
  EXPECT_FALSE(t.lowest());
  t.open(5);
  t.open(6);
  t.open(5);
  EXPECT_EQ(t.lowest(), 5u);
  ASSERT_TRUE(t.close(5));
  EXPECT_EQ(t.lowest(), 5u) << "one of period 5 is still open";
  ASSERT_TRUE(t.close(5));
  EXPECT_EQ(t.lowest(), 6u) << "exact: no stale lowest";
  EXPECT_FALSE(t.close(5)) << "none counted";

  // Period 10 takes 6's place in the ring: 6's challenge is past answering, and holds as stuck.
  t.open(10);
  EXPECT_EQ(t.stuckCount, 1u);
  EXPECT_EQ(t.lowest(), 6u);
  ASSERT_TRUE(t.close(6)) << "its slash ends it";
  EXPECT_EQ(t.stuckCount, 0u);
  EXPECT_EQ(t.lowest(), 10u);

  ProgramAccount account;
  account.storage["timely"] = t.encode();
  auto read = bond::Timely::read(account, 4);
  ASSERT_TRUE(read.isOk());
  EXPECT_EQ(read.value().lowest(), 10u);
  EXPECT_FALSE(bond::Timely::read(account, 5).isOk()) << "a ring of another size";
}

TEST(VaultTest, ASeriesCommitsOnlyWithItsVaultAliveAndNamingItBack) {
  Scene s;
  ASSERT_EQ(s.makeSeries(), "");
  ASSERT_EQ(s.makeVault(), "");
  ASSERT_EQ(s.makeBond(), "");
  series::Commit c{std::string(32, 'a'), 0, 0, 1, false, 0};
  s.w.now.slot = *s.seriesTerms.endOf(0);
  // The vault's rent through the next period's windows, as the series' own and the bond's (PG047).
  s.w.accounts.at(kVault).balance = 2;
  EXPECT_TRUE(has(s.w.call(kOwner, kSeries, series::M_COMMIT, c.encode()), "The vault needs 3"));
  s.w.accounts.at(kVault).balance = kRent;
  s.w.accounts.at(kBond).balance = kStake + 2;
  EXPECT_TRUE(has(s.w.call(kOwner, kSeries, series::M_COMMIT, c.encode()), "The bond needs 3"));
  s.w.accounts.at(kBond).balance = kStake + kRent;
  const auto vault = s.w.accounts.at(kVault);
  s.w.accounts.erase(kVault);
  EXPECT_TRUE(has(s.w.call(kOwner, kSeries, series::M_COMMIT, c.encode()), "vault " + std::to_string(kVault)));
  s.w.accounts.emplace(kVault, vault);
  ASSERT_EQ(s.w.call(kOwner, kSeries, series::M_COMMIT, c.encode()), "");
}

TEST(VaultTest, ASlashKeepsTheRentThroughSettleFromTheStake) {
  // PG047 (6): before the prover's share, the stake pays what the bond and its vault lack for rent
  // through the slot `settle` may be needed by, plus a check window to call it in.
  Scene s;
  ASSERT_EQ(s.makeSeries(), "");
  ASSERT_EQ(s.makeVault(), "");
  ASSERT_EQ(s.makeBond(), "");
  s.w.accounts.at(kBond).balance = kStake; // nothing above its stake
  s.w.accounts.at(kVault).balance = 1;     // 2 short of a renewal
  const uint64_t graceEnd = *s.seriesTerms.graceEndOf(0);
  s.w.now.slot = graceEnd + 10;
  s.w.finalized = graceEnd + 1;
  ASSERT_EQ(s.w.call(kStranger, kBond, bond::M_SLASH, missed()), "");
  // Kept: 3 for the bond, 2 for the vault; the share is 10 % of the rest, 9 995.
  EXPECT_EQ(s.w.balance(kStranger), 100'000 + 999);
  EXPECT_EQ(s.w.balance(kVault), 3);
  EXPECT_EQ(s.w.state(kBond).held, kStake - 5 - 999);
  EXPECT_EQ(s.w.balance(kBond), static_cast<int64_t>(kStake - 2 - 999)) << "its own rent stays in it, above held";
}

TEST(VaultTest, ReleaseWaitsForTheVaultToClose) {
  Scene s;
  ASSERT_EQ(s.makeSeries(), "");
  ASSERT_EQ(s.makeVault(), "");
  ASSERT_EQ(s.makeBond(), "");
  s.w.now.slot = *s.seriesTerms.endOf(0);
  // A final commitment holds the series, its bond and its vault through the release delay and a check
  // window: 200 + 720 + 720.
  s.w.accounts.at(kSeries).balance = 2;
  EXPECT_TRUE(
      has(s.w.call(kOwner, kSeries, series::M_COMMIT, series::Commit{std::string(32, 'a'), 0, 0, 1, true, 0}.encode()),
          "The series needs 3 for its rent through slot 1640"));
  s.w.accounts.at(kSeries).balance = kRent;
  ASSERT_EQ(
      s.w.call(kOwner, kSeries, series::M_COMMIT, series::Commit{std::string(32, 'a'), 0, 0, 1, true, 0}.encode()), "");
  s.w.now.slot += s.bondTerms.releaseDelaySlots;
  EXPECT_TRUE(has(s.w.call(kOwner, kBond, bond::M_RELEASE, {}), "not closed yet"));
  s.w.accounts.at(kVault).program->storage["state"] = vault::State{0, 0, vault::Phase::Closed}.encode();
  ASSERT_EQ(s.w.call(kOwner, kBond, bond::M_RELEASE, {}), "");
}

std::string depositArgs(char who) {
  vault::DepositArgs a;
  a.reference = vault::depositReference(std::string(32, who), std::string(32, 'n'));
  return a.encode();
}

/** A scene with all three made: series, vault, bond. */
struct Made : Scene {
  Made() {
    EXPECT_EQ(makeSeries(), "");
    EXPECT_EQ(makeVault(), "");
    EXPECT_EQ(makeBond(), "");
  }
  /** Commits the next period at its end, counting `deposits`, for `total`. */
  std::string commit(uint64_t deposits, uint64_t total = 0, uint64_t lastSequence = 1, bool final = false) {
    const auto read = series::State::read(seriesTerms, w.state(kSeries));
    w.now.slot = std::max(w.now.slot, *seriesTerms.endOf(read.value().next));
    return w.call(kOwner, kSeries, series::M_COMMIT,
                  series::Commit{std::string(32, 'a'), total, 0, lastSequence, final, deposits}.encode());
  }
  vault::State vaultState() const { return vault::State::read(w.state(kVault)).value(); }
};

TEST(VaultTest, ADepositIsRecordedAndHeldOnceTheBondIsThere) {
  Scene s;
  ASSERT_EQ(s.makeSeries(), "");
  ASSERT_EQ(s.makeVault(), "");
  EXPECT_TRUE(has(s.w.call(kStranger, kVault, vault::M_DEPOSIT, depositArgs('a'), 100), "bond")) << "not yet";
  ASSERT_EQ(s.makeBond(), "");
  EXPECT_TRUE(has(s.w.call(kStranger, kVault, vault::M_DEPOSIT, depositArgs('a'), 49), "at least 50"));
  s.w.now.slot = 60;
  ASSERT_EQ(s.w.call(kStranger, kVault, vault::M_DEPOSIT, depositArgs('a'), 100), "");
  EXPECT_EQ(s.w.state(kVault).held, 100u);
  EXPECT_EQ(s.w.balance(kVault), static_cast<int64_t>(kRent + 100));
  EXPECT_EQ(s.w.balance(kStranger), 100'000 - 100);
  const vault::Terms t = s.vaultTerms;
  const vault::State st = vault::State::read(s.w.state(kVault)).value();
  EXPECT_EQ(st.deposits, 1u);
  const auto d = vault::depositAt(s.w.state(kVault), t, st, 0);
  ASSERT_TRUE(d.isOk());
  EXPECT_EQ(d.value().sender, kStranger);
  EXPECT_EQ(d.value().left, 100u);
  EXPECT_EQ(d.value().slot, 60u);
  EXPECT_EQ(d.value().reference, vault::DepositArgs::decode(depositArgs('a')).value().reference);
  EXPECT_FALSE(vault::depositAt(s.w.state(kVault), t, st, 1).isOk());
}

TEST(VaultTest, ACommitmentCountsTheDepositsDueAndIsCoveredByTheVault) {
  Made s;
  s.w.now.slot = 60;
  ASSERT_EQ(s.w.call(kStranger, kVault, vault::M_DEPOSIT, depositArgs('a'), 100), "");
  // Final at once (no finality lag here): due in period 0, which starts at slot 100.
  EXPECT_TRUE(has(s.commit(0), "1 at least"));
  EXPECT_TRUE(has(s.commit(2), "has recorded 1"));
  EXPECT_TRUE(has(s.commit(1, 101), "passes the 100 the vault holds"));
  ASSERT_EQ(s.commit(1, 100), "");
  EXPECT_TRUE(has(s.commit(0), "never go back"));

  // With a finality lag a deposit is due only in the first period that starts after it is final.
  s.w.network.finalitySeconds = 1'000; // 200 slots
  s.w.now.slot = 250;
  ASSERT_EQ(s.w.call(kStranger, kVault, vault::M_DEPOSIT, depositArgs('b'), 100), "");
  // Recorded at 250, final at 450: periods 1 to 3 (starting 200, 300, 400) may count it, period 4 must.
  ASSERT_EQ(s.commit(1, 100, 2), "");
  ASSERT_EQ(s.commit(1, 100, 3), "");
  ASSERT_EQ(s.commit(1, 100, 4), "");
  EXPECT_TRUE(has(s.commit(1, 200, 5), "2 at least"));
  ASSERT_EQ(s.commit(2, 200, 5), "");
}

TEST(VaultTest, AFullRingDropsARecordOnlyOnceNothingCanNameIt) {
  Made s;
  s.w.now.slot = 60;
  for (int i = 0; i < 8; ++i) {
    ASSERT_EQ(s.w.call(kStranger, kVault, vault::M_DEPOSIT, depositArgs('a'), 100), "") << i;
  }
  EXPECT_TRUE(has(s.w.call(kStranger, kVault, vault::M_DEPOSIT, depositArgs('a'), 100), "not counted yet"));
  ASSERT_EQ(s.commit(8, 800), "");
  const uint64_t committed = s.w.now.slot;
  EXPECT_TRUE(has(s.w.call(kStranger, kVault, vault::M_DEPOSIT, depositArgs('a'), 100), "check window"));
  s.w.now.slot = committed + 721;
  ASSERT_EQ(s.w.call(kStranger, kVault, vault::M_DEPOSIT, depositArgs('a'), 100), "");
  EXPECT_EQ(s.vaultState().deposits, 9u);
  EXPECT_FALSE(vault::depositAt(s.w.state(kVault), s.vaultTerms, s.vaultState(), 0).isOk()) << "dropped";
}

TEST(VaultTest, NoDepositOnceTheBondIsSlashed) {
  Made s;
  const uint64_t graceEnd = *s.seriesTerms.graceEndOf(0);
  s.w.now.slot = graceEnd + 10;
  s.w.finalized = graceEnd + 1;
  EXPECT_TRUE(has(s.w.call(kStranger, kVault, vault::M_DEPOSIT, depositArgs('a'), 100), "commits no more"))
      << "a missed series credits nothing";
  ASSERT_EQ(s.w.call(kStranger, kBond, bond::M_SLASH, missed()), "");
  EXPECT_TRUE(has(s.w.call(kStranger, kVault, vault::M_DEPOSIT, depositArgs('a'), 100), "slashed"));
}

} // namespace
} // namespace pp::ledger::program
