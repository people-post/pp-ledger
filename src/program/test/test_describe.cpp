// What each built-in program shows a person (PG031): every amount in its terms, call arguments, parameters and state
// is the caller's text, with the token it is in; none is left as digits.
#include "ledger/ledger/AccountIds.h"
#include "ledger/program/Bond.h"
#include "ledger/program/Bytes.h"
#include "ledger/program/BuiltIn.h"
#include "ledger/program/Challenge.h"
#include "ledger/program/Distribution.h"
#include "ledger/program/Owner.h"
#include "ledger/program/Series.h"
#include "ledger/program/Vault.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

namespace pp::ledger::program {
namespace {

constexpr uint64_t kNative = AccountIds::ID_GENESIS;

struct Amount {
  uint64_t value;
  uint64_t token;
};

std::string marker(uint64_t value, uint64_t token) {
  return "<" + std::to_string(value) + "/" + std::to_string(token) + ">";
}

std::string groupDigits(uint64_t value) {
  std::string digits = std::to_string(value);
  for (int i = static_cast<int>(digits.size()) - 3; i > 0; i -= 3) {
    digits.insert(static_cast<size_t>(i), ",");
  }
  return digits;
}

/** Each of `amounts` (distinct, each at least 1,000) is in `lines` as the marker with its token, and only so. */
void expectAmounts(const Lines& lines, const std::vector<Amount>& amounts, const std::string& what) {
  ASSERT_FALSE(lines.empty()) << what << ": no lines (the bytes do not read)";
  std::string text;
  for (const auto& [label, value] : lines) {
    text += label + ": " + value + "\n";
  }
  std::string outside = text; // the text with every marker taken out
  for (size_t at = outside.find('<'); at != std::string::npos; at = outside.find('<', at)) {
    const size_t end = outside.find('>', at);
    if (end == std::string::npos) {
      break;
    }
    outside.erase(at, end - at + 1);
  }
  for (const auto& [value, token] : amounts) {
    EXPECT_NE(text.find(marker(value, token)), std::string::npos)
        << what << ": " << value << " of token " << token << " is not the caller's text\n"
        << text;
    EXPECT_EQ(outside.find(groupDigits(value)), std::string::npos) << what << ": " << value << " grouped\n" << text;
    EXPECT_EQ(outside.find(std::to_string(value)), std::string::npos) << what << ": " << value << " as digits\n"
                                                                      << text;
  }
}

/** `lines` carry no amount in the caller's text, and `digits` as a plain number: a value whose unit is not known. */
void expectPlain(const Lines& lines, const std::string& digits, const std::string& what) {
  ASSERT_FALSE(lines.empty()) << what << ": no lines (the bytes do not read)";
  bool found = false;
  for (const auto& [label, value] : lines) {
    EXPECT_EQ(value.find('<'), std::string::npos) << what << ": " << label << " " << value << " is a token's amount";
    found = found || value == digits;
  }
  EXPECT_TRUE(found) << what << ": " << digits << " is not shown as a plain number";
}

const Program& builtIn(uint64_t id) {
  const Program* program = Registry::builtIn().find(id);
  EXPECT_NE(program, nullptr) << id;
  return *program;
}

ProgramAccount accountHolding(uint64_t program, uint64_t held) {
  ProgramAccount account;
  account.program = program;
  account.held = token_amounts::nativeOnly(held);
  return account;
}

const std::string kHash(32, '\x11');

TEST(DescribeTest, AVaultsAmountsAreTheCallersText) {
  const Program& vault = builtIn(BuiltIn::VAULT);
  vault::Params params;
  params.minDeposit = 7'100'001;
  expectAmounts(vault.describeParams(params.encode(), marker), {{7'100'001, kNative}}, "a vault's params");

  vault::Terms terms;
  terms.owner = AccountIds::ID_FIRST_USER;
  terms.series = AccountIds::ID_FIRST_USER + 1;
  terms.bond = AccountIds::ID_FIRST_USER + 2;
  terms.seriesTerms = kHash;
  terms.depositsKept = 4;
  terms.payoutsKept = 5;
  terms.minDeposit = 7'100'002;
  expectAmounts(vault.describeTerms(terms.encode(), marker), {{7'100'002, kNative}}, "a vault's terms");

  vault::WithdrawArgs withdraw; // shaped to read; nothing here checks a signature
  withdraw.owner.authorization.domain = "example:balance";
  withdraw.owner.authorization.key = Leaf::claimKey(kHash, kHash);
  withdraw.owner.authorization.purpose = kHash;
  withdraw.owner.authorization.decrease = 5;
  withdraw.statement.domain = "example:balance";
  withdraw.owner.salt = kHash;
  withdraw.owner.ids.kind = Leaf::KIND_CLAIM;
  withdraw.owner.ids.accountId = kHash;
  withdraw.statement.contentHash = kHash;
  withdraw.amount = 7'100'003;
  withdraw.destination = AccountIds::ID_FIRST_USER + 3;
  withdraw.proof = vault::WithdrawArgs::Proof::Statement;
  withdraw.other = kHash;
  auto reads = vault::WithdrawArgs::decode(withdraw.encode());
  ASSERT_TRUE(reads) << reads.error().message;
  expectAmounts(vault.describeCall(vault::M_WITHDRAW, withdraw.encode(), marker), {{7'100'003, kNative}},
                "a vault's withdraw");
  expectAmounts(vault.describeCall(vault::M_RETURN, vault::ReturnArgs{3, 7'100'004}.encode(), marker),
                {{7'100'004, kNative}}, "a vault's return");

  ProgramAccount account = accountHolding(BuiltIn::VAULT, 7'100'005);
  account.storage["state"] = vault::State{}.encode();
  expectAmounts(vault.describeState(account, marker), {{7'100'005, kNative}}, "a vault's state");
}

TEST(DescribeTest, AChallengesAmountsAreTheCallersText) {
  const Program& challenge = builtIn(BuiltIn::CHALLENGE);
  challenge::Params params;
  params.minDeposit = 7'200'001;
  expectAmounts(challenge.describeParams(params.encode(), marker), {{7'200'001, kNative}}, "a challenge's params");

  // What a challenge claims, in each kind that carries an amount: in its terms, and in a bond's challenge call. A leaf's
  // amount is in the series' statement unit, which the claim does not tie to a vault: a plain number. A vault
  // deposit's is native.
  challenge::Opening holds;
  holds.kind = challenge::Kind::Holds;
  holds.key = kHash;
  holds.amount = 7'200'002;
  expectPlain(holds.describe(marker), "7200002", "a claim that a leaf holds");
  challenge::Opening credited;
  credited.kind = challenge::Kind::Credited;
  credited.credit = challenge::Opening::Credit{};
  credited.credit->purpose.credited = 7'200'003;
  expectPlain(credited.describe(marker), "7200003", "a claim that a credit is in");
  challenge::Opening deposit;
  deposit.kind = challenge::Kind::Deposit;
  deposit.deposit = challenge::Opening::DepositCredit{};
  deposit.deposit->vault = AccountIds::ID_FIRST_USER;
  deposit.deposit->number = 3;
  deposit.amount = 7'200'004;
  expectAmounts(deposit.describe(marker), {{7'200'004, kNative}}, "a claim that a deposit is in");

  expectAmounts(challenge.describeState(accountHolding(BuiltIn::CHALLENGE, 7'200'005), marker), {{7'200'005, kNative}},
                "a challenge's state");
}

TEST(DescribeTest, ABondsAmountsAreTheCallersText) {
  const Program& bond = builtIn(BuiltIn::BOND);
  ProgramAccount account = accountHolding(BuiltIn::BOND, 7'300'001);
  account.storage["state"] = bond::State{}.encode();
  expectAmounts(bond.describeState(account, marker), {{7'300'001, kNative}}, "a bond's state");
}

TEST(DescribeTest, ASeriesAmountsAreTheCallersText) {
  const Program& series = builtIn(BuiltIn::SERIES);
  series::Commit commit;
  commit.period = 3;
  commit.root = kHash;
  commit.total = 7'400'001;
  commit.depth = 2;
  commit.lastSequence = 9;
  // A commit's arguments do not say whether a vault holds the money behind its total: a plain number.
  const Lines committed = series.describeCall(series::M_COMMIT, commit.encode(), marker);
  ASSERT_FALSE(committed.empty());
  for (const auto& [label, value] : committed) {
    EXPECT_EQ(value.find('<'), std::string::npos) << label << ": " << value << " is shown as a token's amount";
  }
  EXPECT_NE(std::find(committed.begin(), committed.end(), std::pair<std::string, std::string>{"Total", "7400001"}),
            committed.end());

  series::Terms terms;
  terms.owner = AccountIds::ID_FIRST_USER;
  terms.periodSlots = 10;
  terms.kept = 3;
  terms.domain = "example:balance";
  ProgramAccount account = accountHolding(BuiltIn::SERIES, 0);
  account.terms = terms.encode();
  series::Kept kept;
  kept.period = 0;
  kept.root = kHash;
  kept.total = 7'400'002;
  kept.lastSequence = 4;
  account.storage["ring"] = kept.encode();
  Writer head;
  head.u64(1).u8(0).u64(0);
  account.storage["state"] = head.bytes();
  // With no vault behind it, the total's unit is the statements' own: a plain number.
  const Lines alone = series.describeState(account, marker);
  ASSERT_FALSE(alone.empty());
  bool plain = false;
  for (const auto& [label, value] : alone) {
    EXPECT_EQ(value.find('<'), std::string::npos) << label << ": " << value << " is shown as a token's amount";
    plain = plain || value.find("total 7400002,") != std::string::npos;
  }
  EXPECT_TRUE(plain);
  // A vault holding the money behind it: the native token.
  terms.bond = AccountIds::ID_FIRST_USER + 1;
  terms.lateFee = 10;
  terms.vault = AccountIds::ID_FIRST_USER + 2;
  account.terms = terms.encode();
  expectAmounts(series.describeState(account, marker), {{7'400'002, kNative}}, "a series' state with a vault");
}

TEST(DescribeTest, ADistributionsAmountsAreTheCallersText) {
  const Program& distribution = builtIn(BuiltIn::DISTRIBUTION);
  distribution::Terms terms;
  terms.root = kHash;
  terms.total = 7'500'001;
  terms.depth = 2;
  terms.pot = 7'500'002;
  expectAmounts(distribution.describeTerms(terms.encode(), marker), {{7'500'001, kNative}, {7'500'002, kNative}},
                "a distribution's terms");

  distribution::Claim claim;
  claim.salt = kHash;
  claim.contentHash = kHash;
  claim.amount = 7'500'003;
  expectAmounts(distribution.describeCall(distribution::M_CLAIM, claim.encode(), marker), {{7'500'003, kNative}},
                "a distribution's claim");

  expectAmounts(distribution.describeState(accountHolding(BuiltIn::DISTRIBUTION, 7'500'004), marker),
                {{7'500'004, kNative}}, "a distribution's state");
}

} // namespace
} // namespace pp::ledger::program
