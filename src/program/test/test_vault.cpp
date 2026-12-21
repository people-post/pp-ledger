#include "TestWorld.h"

#include "ledger/common/Utilities.h"
#include "ledger/program/Bond.h"
#include "ledger/program/BuiltIn.h"
#include "ledger/program/Series.h"
#include "ledger/program/Vault.h"

#include <gtest/gtest.h>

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
                  NewAccount{BuiltIn::BOND, bondTerms.encode(), AccountIds::ID_RECYCLE, bond::capacityNeeded(),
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
  EXPECT_TRUE(has(s.makeBond(), "names another bond or vault")) << "the series' vault, not none";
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
                     NewAccount{BuiltIn::BOND, s.bondTerms.encode(), AccountIds::ID_RECYCLE, bond::capacityNeeded(),
                                kStake + 2, kStake}),
            "The bond needs 3 for its rent through slot 1650, and has 2");
}

} // namespace
} // namespace pp::ledger::program
