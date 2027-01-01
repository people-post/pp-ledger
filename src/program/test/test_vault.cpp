#include "TestWorld.h"

#include "ledger/common/Utilities.h"
#include "ledger/program/Bond.h"
#include "ledger/program/BuiltIn.h"
#include "ledger/program/Challenge.h"
#include "ledger/program/Distribution.h"
#include "ledger/program/Series.h"
#include "ledger/program/Vault.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <limits>
#include <optional>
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
    w.network.params[BuiltIn::SERIES] = series::Params{30, 3600, 86'400, 100}.encode();
    w.network.params[BuiltIn::BOND] = bond::Params{3600, 1, 3600, 1'000}.encode();
    w.network.params[BuiltIn::VAULT] = vault::Params{50}.encode();
    w.network.params[BuiltIn::CHALLENGE] = challenge::Params{100, 3600}.encode(); // an answer window of 720 slots
    w.network.params[BuiltIn::DISTRIBUTION] = distribution::Params{}.encode();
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
                             seriesTerms.capacityNeeded(), kRent, 0});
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
  other[0] = static_cast<char>(vault::Terms::VERSION + 1);
  EXPECT_TRUE(has(vault::Terms::decode(other).error().message, "update needed"));
  other[0] = 1;
  EXPECT_TRUE(has(vault::Terms::decode(other).error().message, "update needed")) << "the form before a token (PG052)";
  EXPECT_FALSE(vault::Terms::decode(t.encode() + "x").isOk());
  EXPECT_EQ(vault::capacityNeeded(t), (16u + 5 + 25) + (16 + 8 + 8 * 64) + (16 + 7 + 4 * 65));

  vault::Deposit d{kStranger, 70, 20, 123, std::string(32, 'r')};
  ASSERT_EQ(d.encode().size(), vault::Deposit::BYTES);
  EXPECT_EQ(vault::Deposit::decode(d.encode()).value(), d);
  d.returning = 71;
  EXPECT_FALSE(vault::Deposit::decode(d.encode()).isOk()) << "never returning more than is left";

  vault::Payout p{vault::PayoutStatus::Owed, 250, kStranger, std::string(32, 'd'), 7, 0};
  ASSERT_EQ(p.encode().size(), vault::Payout::BYTES);
  EXPECT_EQ(vault::Payout::decode(p.encode()).value(), p);
  std::string bad = p.encode();
  bad[0] = 4;
  EXPECT_FALSE(vault::Payout::decode(bad).isOk());

  ProgramAccount account;
  EXPECT_EQ(vault::State::read(account).value().deposits, 0u) << "nothing recorded yet";
  vault::State st{3, 1, vault::Phase::Drained, 2};
  account.storage["state"] = st.encode();
  EXPECT_EQ(vault::State::read(account).value().phase, vault::Phase::Drained);
  EXPECT_EQ(vault::State::read(account).value().refundFrom, 2u);
  account.storage["state"][16] = 3;
  EXPECT_FALSE(vault::State::read(account).isOk());

  EXPECT_TRUE(vault::Params{}.check().isOk());
  EXPECT_FALSE(vault::Params{0}.check().isOk());
  EXPECT_EQ(vault::Params::decode(vault::Params{77}.encode()).value().minDeposit, 77u);
}

TEST(VaultTest, KnownAnswers) {
  // Computed apart from the code (WIRE_SCHEMA § The vault): SHA-256 of the tag and the bytes.
  const auto fill = [](char c) { return std::string(32, c); };
  const auto hex = [](const std::string& bytes) { return utl::hexEncode(bytes); };
  EXPECT_EQ(hex(vault::depositReference(fill('a'), fill('n'))),
            "cb118426a3685fcd3495b8aee12a4f258cbaa61c98bf2ed38735cdf61d6dce40");
  EXPECT_EQ(hex(vault::payoutPurpose(9, 400, 7)), "b3706e985c126a097b5695591b27078f196dabec4100473771b3e10319504ed8");
  EXPECT_EQ(hex(vault::debitOf(Leaf::holdKey(fill('s'), fill('p'), fill('q'), 1000), 5)),
            "7d9cf3e2f45b273a124fab9d9216649a51664e3574397694439fece88e840d6c");
}

TEST(VaultTest, ASeriesWithAVaultHasABondAndAVaultOfItsOwn) {
  Scene s;
  series::Terms& t = s.seriesTerms;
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

// PG052: a set names one token. The links are checked before the rule on taken tokens, so they are tried here
// with planted instances of an issued token: no creation makes one while only the native token is taken.
// PG052: each of the four names its token in its terms: the native token or an issued one, tried at the edges of
// both ranges and at the most a u64 holds. A challenge names none: it is native.
TEST(VaultTest, TermsNameATokenAtTheEdgesOfItsRange) {
  Scene s;
  distribution::Terms pot;
  pot.root = std::string(32, 'r');
  pot.total = 10;
  pot.pot = 5;
  auto bytesOf = [&](uint64_t program, uint64_t token) {
    if (program == BuiltIn::SERIES) {
      series::Terms t = s.seriesTerms;
      t.tokenId = token;
      return t.encode();
    }
    if (program == BuiltIn::VAULT) {
      vault::Terms t = s.vaultTerms;
      t.tokenId = token;
      return t.encode();
    }
    if (program == BuiltIn::BOND) {
      bond::Terms t = s.bondTerms;
      t.tokenId = token;
      return t.encode();
    }
    distribution::Terms t = pot;
    t.tokenId = token;
    return t.encode();
  };
  for (const uint64_t program : {BuiltIn::SERIES, BuiltIn::VAULT, BuiltIn::BOND, BuiltIn::DISTRIBUTION}) {
    const Program* p = Registry::builtIn().find(program);
    ASSERT_NE(p, nullptr);
    for (const uint64_t token : {AccountIds::ID_GENESIS, AccountIds::ID_FIRST_ISSUED, AccountIds::ID_FIRST_USER - 1}) {
      EXPECT_EQ(p->tokenOf(bytesOf(program, token)), std::optional<uint64_t>(token)) << program << " " << token;
    }
    for (const uint64_t token : {uint64_t{1}, AccountIds::ID_FEE, AccountIds::ID_FIRST_ISSUED - 1,
                                 AccountIds::ID_FIRST_USER, std::numeric_limits<uint64_t>::max()}) {
      EXPECT_EQ(p->tokenOf(bytesOf(program, token)), std::nullopt) << program << " " << token;
    }
  }
  EXPECT_EQ(Registry::builtIn().find(BuiltIn::CHALLENGE)->tokenOf("any"), std::optional<uint64_t>(0));

  // Only the native token is taken under the rules in force: a series of another one is not made.
  s.seriesTerms.tokenId = AccountIds::ID_FIRST_ISSUED;
  EXPECT_TRUE(has(s.makeSeries(), "token is not taken under the rules in force"));
  s.seriesTerms.tokenId = 0;
  EXPECT_EQ(s.makeSeries(), "");
}

TEST(VaultTest, ASetNamesOneToken) {
  const uint64_t issued = AccountIds::ID_FIRST_ISSUED;
  Scene s;
  ASSERT_EQ(s.makeSeries(), "");
  // Plants the series as of `token`: its terms, and the hash its vault and bond name.
  auto plantSeries = [&s](uint64_t token) {
    s.seriesTerms.tokenId = token;
    s.w.accounts.at(kSeries).program->terms = s.seriesTerms.encode();
    s.vaultTerms.seriesTerms = series::termsHash(s.seriesTerms.encode());
    s.bondTerms.seriesTerms = s.vaultTerms.seriesTerms;
  };

  // The vault: of its series' token, and of a taken one.
  s.vaultTerms.tokenId = issued;
  EXPECT_TRUE(has(s.makeVault(), "is of another token than the vault"));
  plantSeries(issued);
  EXPECT_TRUE(has(s.makeVault(), "token is not taken under the rules in force"));
  s.vaultTerms.tokenId = 0;
  EXPECT_TRUE(has(s.makeVault(), "is of another token than the vault"));
  plantSeries(0);
  ASSERT_EQ(s.makeVault(), "");

  // The bond: of its vault's token and its series', and of a taken one.
  s.bondTerms.tokenId = issued;
  EXPECT_TRUE(has(s.makeBond(), "Vault " + std::to_string(kVault) + " is of another token than the bond"));
  vault::Terms issuedVault = s.vaultTerms;
  issuedVault.tokenId = issued;
  s.w.accounts.at(kVault).program->terms = issuedVault.encode();
  EXPECT_TRUE(has(s.makeBond(), "Series " + std::to_string(kSeries) + " is of another token than the bond"));
  plantSeries(issued);
  EXPECT_TRUE(has(s.makeBond(), "token is not taken under the rules in force"));
  plantSeries(0);
  s.w.accounts.at(kVault).program->terms = s.vaultTerms.encode();
  s.bondTerms.tokenId = 0;
  ASSERT_EQ(s.makeBond(), "");

  // A distribution a program account makes is in its maker's token; one a signer makes names its own.
  distribution::Terms pot;
  pot.root = std::string(32, 'r');
  pot.total = 10;
  pot.pot = 5;
  auto makeDistribution = [&s, &pot](uint64_t creator, bool creatorIsSigner) {
    const NewAccount account{BuiltIn::DISTRIBUTION, pot.encode(), AccountIds::ID_RECYCLE, pot.capacityNeeded(), 5, 5};
    auto done = distribution::Program().checkCreate(Creation{account,
                                                             kStranger + 50,
                                                             creator,
                                                             creatorIsSigner,
                                                             s.w.now,
                                                             s.w.network,
                                                             [&s](uint64_t id) -> Roe<AccountView> {
                                                               AccountView view;
                                                               view.program = std::make_shared<const ProgramAccount>(
                                                                   *s.w.accounts.at(id).program);
                                                               return view;
                                                             },
                                                             {}});
    return done ? std::string() : done.error().message;
  };
  EXPECT_EQ(makeDistribution(kBond, false), "");
  EXPECT_EQ(makeDistribution(kVault, false), "");
  pot.tokenId = issued;
  EXPECT_TRUE(has(makeDistribution(kBond, false), "in its maker's token"));
  EXPECT_TRUE(has(makeDistribution(kVault, false), "in its maker's token"));
  s.w.accounts.at(kVault).program->terms = issuedVault.encode();
  EXPECT_TRUE(has(makeDistribution(kVault, false), "token is not taken under the rules in force"));
  EXPECT_TRUE(has(makeDistribution(kOwner, true), "token is not taken under the rules in force"))
      << "a signer's names its own";
  pot.tokenId = 0;
  EXPECT_TRUE(has(makeDistribution(kVault, false), "in its maker's token"));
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
  series::Commit c{0, std::string(32, 'a'), 0, 0, 1, false, 0};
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
  EXPECT_EQ(s.w.state(kBond).nativeHeld(), kStake - 5 - 999);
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
  EXPECT_TRUE(has(
      s.w.call(kOwner, kSeries, series::M_COMMIT, series::Commit{0, std::string(32, 'a'), 0, 0, 1, true, 0}.encode()),
      "The series needs 3 for its rent through slot 1640"));
  s.w.accounts.at(kSeries).balance = kRent;
  ASSERT_EQ(
      s.w.call(kOwner, kSeries, series::M_COMMIT, series::Commit{0, std::string(32, 'a'), 0, 0, 1, true, 0}.encode()),
      "");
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
    return w.call(
        kOwner, kSeries, series::M_COMMIT,
        series::Commit{read.value().next, std::string(32, 'a'), total, 0, lastSequence, final, deposits}.encode());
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
  EXPECT_EQ(s.w.state(kVault).nativeHeld(), 100u);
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

constexpr uint64_t kDest = AccountIds::ID_FIRST_USER + 3;

utl::MlDsaKeyPair keyPair() {
  auto keys = utl::mlDsaGenerate();
  EXPECT_TRUE(keys.isOk());
  return keys.value();
}

/**
 * All three made, the bond's key a real one, 1 000 deposited at slot 60, and a claimant whose leaf in
 * period 0 (1 000 credited) a withdrawal to `kDest` lowers.
 */
struct Paying : Scene {
  utl::MlDsaKeyPair holder = keyPair();
  utl::MlDsaKeyPair claimant = keyPair();
  owned::Ids ids;
  std::string salt = std::string(32, 's');
  std::string content = std::string(32, 'c');
  std::string other = std::string(32, 'o');
  std::string key;
  Tree tree = Tree::build({}).value();
  /** The deposits each commitment counts. */
  uint64_t counted = 1;

  explicit Paying(uint32_t kept = 3) {
    seriesTerms.kept = kept;
    vaultTerms.seriesTerms = series::termsHash(seriesTerms.encode());
    bondTerms.seriesTerms = vaultTerms.seriesTerms;
    bondTerms.keys = {holder.publicKey};
    EXPECT_EQ(makeSeries(), "");
    EXPECT_EQ(makeVault(), "");
    EXPECT_EQ(makeBond(), "");
    w.user(kDest, 0);
    ids.accountId = utl::accountIdOf(claimant.publicKey);
    key = ids.keyFor(salt);
    w.now.slot = 60;
    EXPECT_EQ(w.call(kStranger, kVault, vault::M_DEPOSIT, depositArgs('a'), 1000), "");
  }

  /** The claimant's say: lower its leaf by `decrease` for `amount` to `kDest`, signed by `signer`. */
  challenge::OwnerProof proof(uint64_t amount, uint64_t decrease = 300, const utl::MlDsaKeyPair* signer = nullptr) {
    const utl::MlDsaKeyPair& by = signer != nullptr ? *signer : claimant;
    challenge::OwnerProof p;
    p.authorization.series = kSeries;
    p.authorization.domain = seriesTerms.domain;
    p.authorization.key = key;
    p.authorization.decrease = decrease;
    p.authorization.purpose = vault::payoutPurpose(kVault, amount, kDest);
    EXPECT_TRUE(p.authorization.sign(by.privateKey).isOk());
    p.publicKey = by.publicKey;
    p.salt = salt;
    p.ids = ids;
    return p;
  }
  /** The leaf as lowered by `auth`. */
  Leaf leaf(const Authorization& auth) const {
    return Leaf{key, owned::contentHash(auth.debitedAfter(), auth.id(), 1000, Node::empty().hash, content),
                1000 - auth.decrease};
  }
  /** Commits the next period at its end: a tree of `leaves`, counting the deposit. */
  std::string commitTree(const std::vector<Leaf>& leaves, uint64_t lastSequence = 1, bool final = false) {
    tree = Tree::build(leaves).value();
    const auto read = series::State::read(seriesTerms, w.state(kSeries));
    w.now.slot = std::max(w.now.slot, *seriesTerms.endOf(read.value().next));
    return w.call(
        kOwner, kSeries, series::M_COMMIT,
        series::Commit{read.value().next, tree.root().hash, tree.root().sum, tree.depth(), lastSequence, final, counted}
            .encode());
  }
  /** Commits every period ending by `slot` on time, each a tree of `leaves`, and moves the clock to `slot`. */
  std::string commitUntil(uint64_t slot, const std::vector<Leaf>& leaves) {
    for (;;) {
      const auto read = series::State::read(seriesTerms, w.state(kSeries));
      if (*seriesTerms.endOf(read.value().next) > slot) {
        break;
      }
      if (auto failed = commitTree(leaves); !failed.empty()) {
        return failed;
      }
    }
    w.now.slot = slot;
    return "";
  }
  /** A withdrawal of `amount` proved by the holder's statement `sequence` naming the lowered leaf. */
  std::string byStatement(const challenge::OwnerProof& p, uint64_t amount, uint64_t sequence = 1,
                          const utl::MlDsaKeyPair* signer = nullptr) {
    const Authorization& auth = p.authorization;
    vault::WithdrawArgs a;
    a.owner = p;
    a.amount = amount;
    a.destination = kDest;
    a.proof = vault::WithdrawArgs::Proof::Statement;
    a.leafAmount = 1000 - auth.decrease;
    a.other = other;
    a.statement.domain = seriesTerms.domain;
    a.statement.sequence = sequence;
    a.statement.contentHash = Leaf::leafStatementHash(key, a.leafAmount, auth.debitedAfter(), auth.id(), other);
    EXPECT_TRUE(a.statement.sign((signer != nullptr ? *signer : holder).privateKey).isOk());
    return a.encode();
  }
  /** A withdrawal of `amount` proved by the lowered leaf in period 0's commitment. */
  std::string byLeaf(const challenge::OwnerProof& p, uint64_t amount) {
    vault::WithdrawArgs a;
    a.owner = p;
    a.amount = amount;
    a.destination = kDest;
    a.proof = vault::WithdrawArgs::Proof::Leaf;
    a.leafAmount = 1000 - p.authorization.decrease;
    a.period = 0;
    a.creditedBefore = 1000;
    a.content = content;
    a.path = tree.path(0);
    return a.encode();
  }
  std::string pay(uint64_t payout) { return w.call(kStranger, kVault, vault::M_PAY, vault::PayArgs{payout}.encode()); }
  vault::State vaultState() const { return vault::State::read(w.state(kVault)).value(); }
  vault::Payout payout(uint64_t n) const {
    return vault::payoutAt(w.state(kVault), vaultTerms, vaultState(), n).value();
  }
};

TEST(VaultTest, AWithdrawalIsTheLeafOwnersAndProvedByTheHoldersStatement) {
  Paying s;
  const challenge::OwnerProof p = s.proof(250);
  EXPECT_TRUE(has(s.w.call(kStranger, kVault, vault::M_WITHDRAW, s.byStatement(p, 250)), "not committed yet"))
      << "its period pins it: withdrawn once a commitment covers it";
  ASSERT_EQ(s.commitTree({s.leaf(p.authorization)}), "");

  EXPECT_TRUE(has(s.w.call(kStranger, kVault, vault::M_WITHDRAW, s.byStatement(p, 260)), "not for this payout"));
  EXPECT_TRUE(has(s.w.call(kStranger, kVault, vault::M_WITHDRAW, s.byStatement(s.proof(301), 301)),
                  "1 to the authorization's decrease"))
      << "the payout comes out of the debit; the rest is the holder's fee";
  const utl::MlDsaKeyPair stranger = keyPair();
  EXPECT_TRUE(has(s.w.call(kStranger, kVault, vault::M_WITHDRAW, s.byStatement(p, 250, 1, &stranger)),
                  "not signed by one of the bond's keys"));
  EXPECT_TRUE(has(s.w.call(kStranger, kVault, vault::M_WITHDRAW, s.byStatement(s.proof(250, 300, &stranger), 250)),
                  "does not own"))
      << "only the leaf's owner asks";
  EXPECT_TRUE(has(s.w.call(kStranger, kVault, vault::M_WITHDRAW, s.byStatement(p, 250, 2)), "not committed yet"));
  s.w.accounts.erase(kDest);
  EXPECT_TRUE(has(s.w.call(kStranger, kVault, vault::M_WITHDRAW, s.byStatement(p, 250)), "not there"));
  s.w.user(kDest, 0);

  ASSERT_EQ(s.w.call(kStranger, kVault, vault::M_WITHDRAW, s.byStatement(p, 250)), "");
  const vault::Payout owed = s.payout(0);
  EXPECT_EQ(owed.status, vault::PayoutStatus::Owed);
  EXPECT_EQ(owed.amount, 250u);
  EXPECT_EQ(owed.destination, kDest);
  EXPECT_EQ(owed.debit, vault::debitOf(s.key, 0));
  EXPECT_EQ(owed.period, 0u);
  EXPECT_TRUE(has(s.w.call(kStranger, kVault, vault::M_WITHDRAW, s.byStatement(p, 250)), "withdrawn already"));
  EXPECT_TRUE(has(s.w.call(kStranger, kVault, vault::M_WITHDRAW, s.byLeaf(p, 250)), "withdrawn already"))
      << "one payout a debit, however it is proved";
}

TEST(VaultTest, AWithdrawalIsProvedByTheLeafInItsCommitment) {
  // The owner withdraws though the holder keeps the statement back.
  Paying s;
  const challenge::OwnerProof p = s.proof(250);
  ASSERT_EQ(s.commitTree({s.leaf(p.authorization)}), "");
  const challenge::OwnerProof other = s.proof(150, 200);
  EXPECT_TRUE(has(s.w.call(kStranger, kVault, vault::M_WITHDRAW, s.byLeaf(other, 150)), "not in period 0"))
      << "the leaf's last authorization is another";
  ASSERT_EQ(s.w.call(kStranger, kVault, vault::M_WITHDRAW, s.byLeaf(p, 250)), "");
  EXPECT_EQ(s.payout(0).period, 0u) << "covered by its period's commitment";
}

TEST(VaultTest, APayoutIsPaidOnceItsCommitmentStoodTheCheckWindow) {
  Paying s;
  const challenge::OwnerProof p = s.proof(250);
  ASSERT_EQ(s.commitTree({s.leaf(p.authorization)}), "");
  const uint64_t committed = s.w.now.slot;
  ASSERT_EQ(s.w.call(kStranger, kVault, vault::M_WITHDRAW, s.byStatement(p, 250)), "");
  EXPECT_TRUE(has(s.pay(0), "check window to slot " + std::to_string(committed + 720)));
  s.w.now.slot = committed + 721;
  // Payouts wait while the series is late.
  EXPECT_TRUE(has(s.pay(0), "late"));
  // Period 0 has left the series' ring of 3: its commitment is bounded by the ring's oldest and its own
  // grace's end (930), a fixed point the payout waits past.
  s.w.now.slot = committed; // back, to commit on time
  ASSERT_EQ(s.commitUntil(committed + 721, {s.leaf(p.authorization)}), "");
  EXPECT_TRUE(has(s.pay(0), "check window to slot 1420"));
  ASSERT_EQ(s.commitUntil(1'500, {s.leaf(p.authorization)}), "");
  EXPECT_TRUE(has(s.pay(0), "check window to slot 1650"));
  ASSERT_EQ(s.commitUntil(1'651, {s.leaf(p.authorization)}), "");
  ASSERT_EQ(s.pay(0), "");
  EXPECT_EQ(s.w.balance(kDest), 250);
  EXPECT_EQ(s.w.state(kVault).nativeHeld(), 750u);
  EXPECT_EQ(s.payout(0).status, vault::PayoutStatus::Paid);
  EXPECT_TRUE(has(s.pay(0), "not owed"));
  EXPECT_TRUE(has(s.pay(1), "not kept"));
}

TEST(VaultTest, APayoutWaitsForEveryTimelyChallengeAtOrBelowItsPeriod) {
  // PG047 (7): however old, an open timely challenge of its period or an earlier one holds it.
  Paying s;
  const challenge::OwnerProof p = s.proof(250);
  ASSERT_EQ(s.commitTree({s.leaf(p.authorization)}), "");
  ASSERT_EQ(s.w.call(kStranger, kVault, vault::M_WITHDRAW, s.byStatement(p, 250)), "");
  bond::Timely timely;
  timely.ring.assign(s.bondTerms.timelyPeriods, {0, 0});
  timely.open(1);
  s.w.accounts.at(kBond).program->storage["timely"] = timely.encode();
  ASSERT_EQ(s.commitUntil(2'000, {s.leaf(p.authorization)}), "");
  timely.open(0);
  s.w.accounts.at(kBond).program->storage["timely"] = timely.encode();
  EXPECT_TRUE(has(s.pay(0), "timely challenge of period 0"));
  ASSERT_TRUE(timely.close(0));
  s.w.accounts.at(kBond).program->storage["timely"] = timely.encode();
  ASSERT_EQ(s.pay(0), "") << "a challenge of a later period never holds it";
}

TEST(VaultTest, AReturnGoesBackOnceTheNextCommitmentCoversIt) {
  Paying s;
  const auto give = [&](uint64_t by, uint64_t deposit, uint64_t keep) {
    return s.w.call(by, kVault, vault::M_RETURN, vault::ReturnArgs{deposit, keep}.encode());
  };
  EXPECT_TRUE(has(give(kStranger, 0, 600), "Only the vault's owner"));
  EXPECT_TRUE(has(give(kOwner, 1, 600), "not kept"));
  EXPECT_TRUE(has(give(kOwner, 0, 1000), "has 1000 not returned: keeping 1000 returns nothing"));
  ASSERT_EQ(give(kOwner, 0, 600), "");
  EXPECT_TRUE(has(give(kOwner, 0, 600), "has 600 not returned")) << "sent again, it returns nothing more";
  const vault::Payout owed = s.payout(0);
  EXPECT_EQ(owed.period, 0u) << "covered by the next commitment";
  EXPECT_EQ(owed.destination, kStranger);
  EXPECT_EQ(owed.deposit, 1u);
  EXPECT_TRUE(has(s.pay(0), "waits for period 0's commitment"));

  // The commitment that covers it counts it: the vault's 1 000 less the 400 returning.
  const Leaf six00{Leaf::claimKey(std::string(32, 't'), std::string(32, 'u')), std::string(32, 'h'), 601};
  EXPECT_TRUE(has(s.commitTree({six00}), "passes"));
  const Leaf six{six00.key, six00.contentHash, 600};
  ASSERT_EQ(s.commitTree({six}), "");
  ASSERT_EQ(s.commitUntil(1'651, {six}), "");
  ASSERT_EQ(s.pay(0), "");
  EXPECT_EQ(s.w.balance(kStranger), 100'000 - 1000 + 400);
  const vault::Deposit d = vault::depositAt(s.w.state(kVault), s.vaultTerms, s.vaultState(), 0).value();
  EXPECT_EQ(d.left, 600u);
  EXPECT_EQ(d.returning, 0u);
  EXPECT_TRUE(has(give(kOwner, 0, 600), "has 600 not returned")) << "nor once it is paid (PG050)";
  EXPECT_TRUE(has(give(kOwner, 0, 700), "keeping 700 returns nothing"));
}

TEST(VaultTest, AFullPayoutRingDropsOnlyWhatNothingCanNameAgain) {
  Paying s;
  for (int i = 0; i < 4; ++i) {
    ASSERT_EQ(s.w.call(kOwner, kVault, vault::M_RETURN, vault::ReturnArgs{0, 900 - 100u * i}.encode()), "") << i;
  }
  EXPECT_TRUE(has(s.w.call(kOwner, kVault, vault::M_RETURN, vault::ReturnArgs{0, 500}.encode()), "still owed"));
  ASSERT_EQ(s.commitUntil(1'651, {}), "");
  ASSERT_EQ(s.pay(0), "");
  ASSERT_EQ(s.w.call(kOwner, kVault, vault::M_RETURN, vault::ReturnArgs{0, 500}.encode()), "")
      << "a paid return names nothing";
  ASSERT_EQ(s.pay(1), "");
  // A paid withdrawal stays while its period is in the series' ring: its proof could be shown again.
  const uint64_t oldest = series::State::read(s.seriesTerms, s.w.state(kSeries)).value().kept.front().period;
  vault::Payout paid = s.payout(1);
  paid.deposit = 0;
  paid.period = oldest;
  s.w.accounts.at(kVault).program->storage["payouts"].replace(1 * vault::Payout::BYTES, vault::Payout::BYTES,
                                                              paid.encode());
  EXPECT_TRUE(has(s.w.call(kOwner, kVault, vault::M_RETURN, vault::ReturnArgs{0, 400}.encode()),
                  "period " + std::to_string(oldest) + " is still in the series' ring"));
}

TEST(VaultTest, ARedirectIsSignedByTheLeafsOwner) {
  Paying s;
  const challenge::OwnerProof p = s.proof(250);
  ASSERT_EQ(s.commitTree({s.leaf(p.authorization)}), "");
  ASSERT_EQ(s.w.call(kStranger, kVault, vault::M_WITHDRAW, s.byStatement(p, 250)), "");
  constexpr uint64_t kElsewhere = AccountIds::ID_FIRST_USER + 4;
  s.w.user(kElsewhere, 0);
  const auto redirect = [&](const utl::MlDsaKeyPair& by, uint64_t from, uint64_t to) {
    vault::RedirectArgs a;
    a.payout = 0;
    a.destination = kElsewhere;
    a.key = s.key;
    a.publicKey = by.publicKey;
    a.salt = s.salt;
    a.ids = s.ids;
    a.signature = owned::signTyped(by.privateKey, vault::redirectBytes(kVault, s.key, 0, from, to)).value();
    return s.w.call(kStranger, kVault, vault::M_REDIRECT, a.encode());
  };
  EXPECT_TRUE(has(redirect(keyPair(), kDest, kElsewhere), "does not own"));
  EXPECT_TRUE(has(redirect(s.claimant, kStranger, kElsewhere), "does not verify")) << "signed from another";
  ASSERT_EQ(redirect(s.claimant, kDest, kElsewhere), "");
  EXPECT_EQ(s.payout(0).destination, kElsewhere);
  ASSERT_EQ(s.commitUntil(1'651, {s.leaf(p.authorization)}), "");
  ASSERT_EQ(s.pay(0), "");
  EXPECT_EQ(s.w.balance(kElsewhere), 250);
}

TEST(VaultTest, NothingMovesBetweenTheSlashAndTheDrain) {
  // PG047 (4): a payout paid before the drain could be one it cancels.
  Paying s;
  const challenge::OwnerProof p = s.proof(250);
  ASSERT_EQ(s.commitTree({s.leaf(p.authorization)}), "");
  ASSERT_EQ(s.w.call(kStranger, kVault, vault::M_WITHDRAW, s.byStatement(p, 250)), "");
  const uint64_t graceEnd = *s.seriesTerms.graceEndOf(1);
  s.w.now.slot = graceEnd + 10;
  s.w.finalized = graceEnd + 1;
  ASSERT_EQ(s.w.call(kStranger, kBond, bond::M_SLASH, missed()), "");
  EXPECT_TRUE(has(s.pay(0), "slashed"));
  EXPECT_TRUE(has(s.w.call(kOwner, kVault, vault::M_RETURN, vault::ReturnArgs{0, 900}.encode()), "slashed"));
  EXPECT_TRUE(has(s.w.call(kStranger, kVault, vault::M_WITHDRAW, s.byStatement(p, 250)), "slashed"));
  // Drained, what is still owed is paid with no series to read.
  s.w.accounts.at(kVault).program->storage["state"] = vault::State{1, 1, vault::Phase::Drained}.encode();
  s.w.accounts.erase(kSeries);
  ASSERT_EQ(s.pay(0), "");
  EXPECT_EQ(s.w.balance(kDest), 250);
}

constexpr uint64_t kShare = AccountIds::ID_FIRST_USER + 200;

std::string refundArgs(uint64_t deposit) {
  return vault::RefundArgs{deposit}.encode();
}

TEST(VaultTest, ASettlementDrainsTheVaultIntoTheDistributions) {
  Paying s;
  const challenge::OwnerProof p = s.proof(250);
  ASSERT_EQ(s.commitTree({s.leaf(p.authorization)}), ""); // period 0 counts deposit 0
  ASSERT_EQ(s.w.call(kStranger, kVault, vault::M_WITHDRAW, s.byStatement(p, 250)), "");
  s.w.now.slot = 210;
  ASSERT_EQ(s.w.call(kStranger, kVault, vault::M_DEPOSIT, depositArgs('b'), 500), "");
  ASSERT_EQ(s.w.call(kOwner, kVault, vault::M_RETURN, vault::ReturnArgs{1, 400}.encode()), "");
  EXPECT_TRUE(has(s.w.call(kStranger, kVault, vault::M_REFUND, refundArgs(1)), "drained or closed"));
  EXPECT_TRUE(
      has(s.w.call(kStranger, kVault, vault::M_DRAIN, vault::DrainArgs{true, 0, 1}.encode()), "Only the vault's bond"));

  // Period 1 is missed: the last good commitment is period 0's, which counted deposit 0.
  const uint64_t graceEnd = *s.seriesTerms.graceEndOf(1);
  s.w.now.slot = graceEnd + 10;
  s.w.finalized = graceEnd + 1;
  ASSERT_EQ(s.w.call(kStranger, kBond, bond::M_SLASH, missed()), "");
  s.w.newIds = {kShare};
  ASSERT_EQ(s.w.call(kStranger, kBond, bond::M_SETTLE, bond::Settlement{}.encode()), "");

  // It keeps the withdrawal period 0 covers (250) and deposit 1, in no good tree (500); the return
  // period 1 would have covered is cancelled. The other 750 went to the distribution over period 0.
  const vault::State st = s.vaultState();
  EXPECT_EQ(st.phase, vault::Phase::Drained);
  EXPECT_EQ(st.refundFrom, 1u);
  EXPECT_EQ(s.w.state(kVault).nativeHeld(), 750u);
  EXPECT_EQ(s.payout(0).status, vault::PayoutStatus::Owed);
  EXPECT_EQ(s.payout(1).status, vault::PayoutStatus::Cancelled);
  EXPECT_GE(s.w.state(kShare).nativeHeld(), 750u);

  // After the drain nothing reads the series.
  s.w.accounts.erase(kSeries);
  ASSERT_EQ(s.pay(0), "");
  EXPECT_EQ(s.w.balance(kDest), 250);
  EXPECT_TRUE(has(s.w.call(kStranger, kVault, vault::M_REFUND, refundArgs(0)), "was credited"));
  const int64_t before = s.w.balance(kStranger);
  ASSERT_EQ(s.w.call(kOwner, kVault, vault::M_REFUND, refundArgs(1)), "");
  EXPECT_EQ(s.w.balance(kStranger), before + 500) << "its sender's, whoever asks";
  EXPECT_TRUE(has(s.w.call(kStranger, kVault, vault::M_REFUND, refundArgs(1)), "nothing left"));
  EXPECT_EQ(s.w.state(kVault).nativeHeld(), 0u);
}

TEST(VaultTest, ACloseAfterTheFinalCommitmentDistributesItself) {
  Paying s;
  const challenge::OwnerProof p = s.proof(250);
  ASSERT_EQ(s.commitTree({s.leaf(p.authorization)}, 1, true), "");
  const uint64_t final = s.w.now.slot;
  ASSERT_EQ(s.w.call(kStranger, kVault, vault::M_WITHDRAW, s.byStatement(p, 250)), "");
  EXPECT_TRUE(has(s.w.call(kStranger, kVault, vault::M_DEPOSIT, depositArgs('b'), 500), "commits no more"));
  EXPECT_TRUE(has(s.w.call(kOwner, kVault, vault::M_RETURN, vault::ReturnArgs{0, 900}.encode()), "commits no more"));

  // The release delay (720) and the check window (720) both stood, and nothing open.
  s.w.now.slot = final + 720;
  EXPECT_TRUE(has(s.w.call(kStranger, kVault, vault::M_CLOSE, bond::Settlement{}.encode()),
                  "closes from slot " + std::to_string(final + 721)));
  EXPECT_TRUE(has(s.w.call(kOwner, kBond, bond::M_RELEASE, {}), "not closed yet"));
  s.w.now.slot = final + 721;
  s.w.newIds = {kShare};
  ASSERT_EQ(s.w.call(kStranger, kVault, vault::M_CLOSE, bond::Settlement{}.encode()), "");
  EXPECT_EQ(s.vaultState().phase, vault::Phase::Closed);
  EXPECT_EQ(s.w.state(kVault).nativeHeld(), 250u) << "the payout it owes";
  EXPECT_EQ(s.w.state(kShare).nativeHeld() + s.w.state(kVault).nativeHeld() + s.w.balance(AccountIds::ID_RECYCLE),
            1000u - 3)
      << "the rest to the distribution over the final tree, less its rent";
  ASSERT_EQ(s.pay(0), "");
  EXPECT_EQ(s.w.balance(kDest), 250);
  EXPECT_TRUE(has(s.w.call(kStranger, kVault, vault::M_CLOSE, bond::Settlement{}.encode()), "drained or closed"));
  ASSERT_EQ(s.w.call(kOwner, kBond, bond::M_RELEASE, {}), "") << "the holders' money went out first";
}

TEST(VaultTest, ACreditedChallengeHoldsTheHolderToADepositAndHoldsItsPeriodsPayouts) {
  // PG039, PG047 (9): the deposit's payee's leaf lists it, in the commitment that first counts it.
  Paying s(10);
  const std::string nonce(32, 'n');
  const std::string creditId = owned::depositCreditId(kVault, 1);
  vault::DepositArgs forClaimant;
  forClaimant.reference = vault::depositReference(s.ids.accountId, nonce);
  ASSERT_EQ(s.w.call(kStranger, kVault, vault::M_DEPOSIT, forClaimant.encode(), 500), "");
  ASSERT_EQ(s.w.call(kOwner, kVault, vault::M_RETURN, vault::ReturnArgs{0, 900}.encode()), "");

  const Tree credits = owned::creditList({{creditId, 500}}).value();
  const std::string content(32, 'c');
  const Leaf leaf{s.key, owned::contentHash(0, owned::zeros(), 0, credits.root().hash, content), 500};
  challenge::Opening o;
  o.kind = challenge::Kind::Deposit;
  o.amount = 500;
  challenge::Opening::DepositCredit d;
  d.vault = kVault;
  d.number = 1;
  d.accountId = s.ids.accountId;
  d.refNonce = nonce;
  d.consent.publicKey = s.claimant.publicKey;
  d.consent.signature = owned::signTyped(s.claimant.privateKey, owned::consentBytes(kSeries, creditId)).value();
  o.deposit = d;
  const auto open = [&](const challenge::Opening& opening) {
    return s.w.call(kStranger, kBond, bond::M_CHALLENGE, opening.encode(), 200);
  };
  EXPECT_TRUE(has(open(o), "No commitment the series keeps counts deposit 1")) << "not counted yet";

  s.counted = 2;
  ASSERT_EQ(s.commitTree({leaf}), "");
  challenge::Opening wrong = o;
  wrong.deposit->refNonce = std::string(32, 'x');
  EXPECT_TRUE(has(open(wrong), "does not open"));
  wrong = o;
  wrong.amount = 501;
  EXPECT_TRUE(has(open(wrong), "has 500 left"));
  wrong = o;
  wrong.deposit->consent.signature =
      owned::signTyped(s.holder.privateKey, owned::consentBytes(kSeries, creditId)).value();
  EXPECT_FALSE(open(wrong).empty()) << "the payee's consent, no one else's";
  constexpr uint64_t kChallenge = AccountIds::ID_FIRST_USER + 300;
  s.w.newIds = {kChallenge};
  s.w.now.slot = 210;
  ASSERT_EQ(open(o), ""); // its deadline is slot 930

  // Timely, it holds the return period 0 covers, past the check window, until it is answered.
  ASSERT_EQ(s.commitUntil(925, {leaf}), "");
  EXPECT_TRUE(has(s.pay(0), "timely challenge of period 0"));
  challenge::Answer a;
  a.form = challenge::Answer::Form::Credited;
  a.salt = s.salt;
  a.amount = 500;
  a.lastAuth = owned::zeros();
  a.content = content;
  a.path = s.tree.path(0);
  a.creditAmount = 499;
  a.creditPath = credits.path(0);
  EXPECT_TRUE(has(s.w.call(kOwner, kChallenge, challenge::M_ANSWER, a.encode()), "less than the deposit has left"));
  a.creditAmount = 500;
  ASSERT_EQ(s.w.call(kOwner, kChallenge, challenge::M_ANSWER, a.encode()), "");
  ASSERT_EQ(s.pay(0), "");
  EXPECT_EQ(s.w.balance(kStranger), 100'000 - 1000 - 500 - 200 + 100);
}

} // namespace
} // namespace pp::ledger::program
