#include "ClientProgram.h"
#include "ProgramFiles.h"

#include "ledger/chain/TxFees.h"
#include "ledger/chain/Types.h"
#include "ledger/client/Client.h"
#include "ledger/common/Utilities.h"
#include "ledger/ledger/AccountIds.h"
#include "ledger/ledger/ProgramAccount.h"
#include "ledger/operation/Operation.h"
#include "ledger/program/Bond.h"
#include "ledger/program/BuiltIn.h"
#include "ledger/program/Challenge.h"
#include "ledger/program/Distribution.h"
#include "ledger/program/Owner.h"
#include "ledger/program/Program.h"
#include "ledger/program/Series.h"
#include "ledger/program/Statement.h"
#include "ledger/program/Tree.h"
#include "ledger/program/Vault.h"
#include "common/io/Json.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <fstream>
#include <iostream>
#include <random>
#include <sstream>

namespace op = pp::ledger::operation;
namespace prog = pp::ledger::program;
namespace utl = pp::ledger::utl;
using pp::common::Object;
using pp::common::Value;
using pp::ledger::AccountIds;
using namespace program_files;

namespace {

int fail(const std::string& message) {
  std::cerr << "Error: " << message << "\n";
  return 1;
}

int64_t nowSeconds() {
  return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

uint64_t randomUserId() {
  std::random_device rd;
  std::mt19937_64 gen(rd());
  std::uniform_int_distribution<uint64_t> dist(AccountIds::ID_FIRST_USER, AccountIds::ID_LIMIT - 1);
  return dist(gen);
}

void printLines(const prog::Lines& lines) {
  for (const auto& [label, value] : lines) {
    std::cout << "  " << label << ": " << value << "\n";
  }
}

/** The program account `id` and its attachment, as the node has it. */
struct Account {
  pp::ledger::Client::UserAccount user;
  pp::ledger::ProgramAccount program;
};

pp::Roe<Account> readProgramAccount(pp::ledger::Client& client, uint64_t id) {
  auto user = client.fetchUserAccount(id);
  if (!user) {
    return pp::Error("reading account " + std::to_string(id) + ": " + user.error().message);
  }
  Account account;
  account.user = user.value();
  if (!pp::ledger::ProgramAccount::isAttachment(account.user.meta) ||
      !account.program.ltsFromString(account.user.meta)) {
    return pp::Error("account " + std::to_string(id) + " runs no program");
  }
  return account;
}

template <typename Terms>
pp::Roe<Terms> termsOf(const Account& account, uint64_t program, const char* name) {
  if (account.program.program != program) {
    return pp::Error(std::string("the account is not a ") + name);
  }
  auto terms = Terms::decode(account.program.terms);
  if (!terms) {
    return pp::Error(std::string("its terms do not read: ") + terms.error().message);
  }
  return terms.value();
}

/** A program's parameters from the config in force. */
template <typename P>
pp::Roe<P> paramsIn(const pp::ledger::BlockChainConfig& config, uint64_t program) {
  const std::string* bytes = config.programs.paramsOf(program);
  if (!bytes) {
    return pp::Error("the network sets no parameters for program " + std::to_string(program));
  }
  auto read = prog::readParams<P>(*bytes);
  if (!read) {
    return pp::Error(read.error().message);
  }
  return read.value();
}

uint64_t slotsOf(uint64_t seconds, uint64_t slotDuration) {
  return slotDuration == 0 ? 0 : (seconds + slotDuration - 1) / slotDuration;
}

/** One renewal period of rent for an account like `spec`. */
pp::Roe<uint64_t> rentOf(const pp::ledger::BlockChainConfig& config, const op::ProgramAccountSpec& spec) {
  pp::ledger::ProgramAccount account;
  account.program = spec.program;
  account.terms = spec.terms;
  account.onEnd = spec.onEnd;
  account.capacity = spec.capacity;
  auto rent = pp::ledger::chain_tx::programRentFee(config, account);
  if (!rent) {
    return pp::Error(rent.error().message);
  }
  return rent.value();
}

} // namespace

ProgramCommands::ProgramCommands(CLI::App& app) {
  program_ = app.add_subcommand("program", "The built-in programs: series, bonds, challenges, distributions, vaults");
  program_->require_subcommand(1);

  show_ = program_->add_subcommand("show", "A program account: its program, terms and state, as the node says");
  show_->add_option("account", account_, "Account id")->required();

  statement_ = program_->add_subcommand("statement", "Sign a statement (written as hex) with a key");
  statement_->add_option("-k,--key", statementKey_, "The signing key (file or hex)")->required();
  statement_->add_option("--domain", domain_, "The statements' domain (1-128 bytes)")->required();
  statement_->add_option("--sequence", sequence_, "Its number in the domain")->required();
  statement_->add_option("--content-hash", contentHash_, "What it says: 32 bytes in hex");
  statement_->add_option("--names-leaf", namesLeaf_, "Or: the leaf it names (its key in hex), holding --amount");
  statement_->add_option("--amount", leafAmount_, "With --names-leaf: what the leaf holds");
  statement_->add_option("--debited", leafDebited_, "With --names-leaf: what its owner lowered it by in all");
  statement_->add_option("--last-auth", leafLastAuth_,
                         "With --names-leaf: the id of the owner's authorization it applies (hex; default zeros)");
  statement_->add_option("--other", leafOther_, "With --names-leaf: the service's 32 bytes (hex; default zeros)");
  statement_->add_option("-o,--output", out_, "Statement file to write")->required();

  tree_ = program_->add_subcommand(
      "tree",
      "Build a tree from a leaves file (statement,FILE | claim,SALT,ID,AMOUNT[,CONTENT] | owned,FILE | "
      "leaf,KEY,CONTENT,AMOUNT)");
  tree_->add_option("leaves", leavesFile_, "Leaves file, a line each (# comments)")->required();
  tree_->add_option("-o,--output", out_, "Tree file to write")->required();

  // The owner's tools: what an owned leaf's owner, or the service holding it, works out offline.
  owner_ = program_->add_subcommand("owner", "An owned leaf's keys, its file, and its owner's say (no node)");
  owner_->require_subcommand(1);
  const std::string idsHelp = "The leaf's ids: claim:ACCOUNT_ID (or a public key) or hold:PAYER:PAYEE:EXPIRY_SLOT";
  ownerKey_ = owner_->add_subcommand("key", "An owned leaf's key and salt in each period, from its chain state");
  ownerKey_->add_option("--ids", ids_, idsHelp)->required();
  ownerKey_->add_option("--state", state_, "Its chain state in the first period (32 bytes, hex)")->required();
  ownerKey_->add_option("--periods", count_, "How many periods on from that one")->default_val(1);

  ownerLeaf_ = owner_->add_subcommand("leaf", "Write an owned-leaf file: one owned leaf of one period, opened");
  ownerLeaf_->add_option("--ids", ids_, idsHelp)->required();
  ownerLeaf_->add_option("--state", state_, "Its chain state in this period (32 bytes, hex)");
  ownerLeaf_->add_option("--salt", ownedSalt_, "Or: its salt in this period (32 bytes, hex)");
  ownerLeaf_->add_option("--amount", ownedAmount_, "What it holds")->required();
  ownerLeaf_->add_option("--debited", debited_, "What its owner lowered it by in all");
  ownerLeaf_->add_option("--last-auth", lastAuth_, "The last authorization applied (its id, hex; default zeros)");
  ownerLeaf_->add_option("--credit", credits_,
                         "A credit of this period: ID:AMOUNT, ID 33 bytes in hex or auth:AUTHORIZATION_ID (repeat)");
  ownerLeaf_->add_option("--credited-before", creditedBefore_,
                         "amount + debited before this period's credits (default: what the sum rule gives)");
  ownerLeaf_->add_option("--content", content_, "The service's 32 bytes (hex; default zeros)");
  ownerLeaf_->add_option("-o,--output", out_, "Owned-leaf file to write")->required();

  ownerAuthorize_ = owner_->add_subcommand("authorize", "Sign an owner's authorization to lower a leaf (PG033)");
  ownerAuthorize_->add_option("-k,--key", signingKey_, "The owner's key file")->required();
  ownerAuthorize_->add_option("--pub", pub_, "Its public key (default: the .pub beside a .key file)");
  ownerAuthorize_->add_option("--series", series_, "The series account")->required();
  ownerAuthorize_->add_option("--domain", ownerDomain_, "The series' domain")->required();
  ownerAuthorize_->add_option("--ids", ids_, idsHelp)->required();
  ownerAuthorize_->add_option("--state", state_, "The leaf's chain state in the period it is lowered in");
  ownerAuthorize_->add_option("--salt", ownedSalt_, "Or: its salt in that period");
  ownerAuthorize_->add_option("--prev-debited", prevDebited_, "What the leaf was lowered by so far");
  ownerAuthorize_->add_option("--decrease", decrease_, "What it is lowered by now")->required();
  ownerAuthorize_->add_option("--purpose", purpose_, "What for: the service's 32 bytes (hex)");
  ownerAuthorize_->add_option("--payout", payout_, "Or: a withdrawal through a vault, VAULT,AMOUNT,DESTINATION");
  ownerAuthorize_->add_option("--credit-to", creditTo_, "Or: a credit to another owned leaf, its ids");
  ownerAuthorize_->add_option("--credited", creditAmount_, "With --credit-to: what that leaf gains");
  ownerAuthorize_->add_option("--nonce", nonce_, "With --credit-to: 32 bytes (hex; default random)");
  ownerAuthorize_->add_option("--purpose-out", purposeOut_, "With --credit-to: the purpose, opened, to this file");
  ownerAuthorize_->add_option("-o,--output", out_, "Owner's-say file to write")->required();

  ownerDelegate_ = owner_->add_subcommand("delegate", "Let a delegate's key consent to credited challenges (PG039)");
  ownerDelegate_->add_option("-k,--key", signingKey_, "The party's key file")->required();
  ownerDelegate_->add_option("--pub", pub_, "Its public key (default: the .pub beside a .key file)");
  ownerDelegate_->add_option("--series", series_, "The series account")->required();
  ownerDelegate_->add_option("--delegate", delegatePub_, "The delegate's public key (hex or .pub)")->required();
  ownerDelegate_->add_option("--expiry-slot", expirySlot_, "Until this slot")->required();
  ownerDelegate_->add_option("-o,--output", out_, "Delegation file to write")->required();

  ownerConsent_ = owner_->add_subcommand("consent", "Consent to a credited challenge of one credit (PG039)");
  ownerConsent_->add_option("-k,--key", signingKey_, "The party's key file, or with --delegation the delegate's")
      ->required();
  ownerConsent_->add_option("--pub", pub_, "Its public key (default: the .pub beside a .key file)");
  ownerConsent_->add_option("--series", series_, "The series account")->required();
  ownerConsent_
      ->add_option("--credit-id", creditId_,
                   "The credit: 33 bytes (hex), auth:AUTHORIZATION_ID or deposit:VAULT:NUMBER")
      ->required();
  ownerConsent_->add_option("--delegation", delegation_, "A delegation file the party signed");
  ownerConsent_->add_option("-o,--output", out_, "Consent file to write")->required();

  auto* series = program_->add_subcommand("series", "A series of commitments");
  series->require_subcommand(1);
  seriesCreate_.cmd = series->add_subcommand("create", "Make a series account");
  addSendOptions(seriesCreate_, "Its owner, who commits");
  seriesCreate_.cmd->add_option("--id", newId_, "Its account id (default: a random one)");
  seriesCreate_.cmd->add_option("--domain", domain_, "The domain of the statements it commits")->required();
  seriesCreate_.cmd->add_option("--start-slot", startSlot_, "Period 0's first slot (default: two slots from now)");
  seriesCreate_.cmd->add_option("--period-seconds", periodSeconds_, "Each period's length")->required();
  seriesCreate_.cmd->add_option("--deadline-seconds", deadlineSeconds_, "After a period: on time until then")
      ->required();
  seriesCreate_.cmd->add_option("--grace-seconds", graceSeconds_, "After the deadline: late, for a fee (a bond's)")
      ->required();
  seriesCreate_.cmd->add_option("--kept", kept_, "Commitments it keeps")->required();
  seriesCreate_.cmd->add_option("--bond", bond_, "The bond that answers for it (it names this series)");
  seriesCreate_.cmd->add_option("--late-fee", lateFee_, "With a bond: a day late, parts in 10 000 of its stake");
  seriesCreate_.cmd->add_option("--vault", vault_,
                                "With a bond: the vault that holds what it owes, its cover (made next, then the bond)");
  seriesCreate_.cmd->add_option("--amount", amount_, "Native tokens it starts with: its rent")->required();

  seriesCommit_.cmd = series->add_subcommand("commit", "Commit a period's tree");
  addSendOptions(seriesCommit_, "The series' owner");
  seriesCommit_.cmd->add_option("--series", series_, "The series account")->required();
  seriesCommit_.cmd->add_option("--tree", treeFile_, "The period's tree file")->required();
  seriesCommit_.cmd->add_option("--last-sequence", lastSequence_, "The last statement the period covers")->required();
  seriesCommit_.cmd->add_option("--period", commitPeriod_,
                                "The period it commits (default: the one the series has due, read from the node); "
                                "refused unless that one is due");
  seriesCommit_.cmd->add_flag("--final", final_, "The series' last commitment");
  seriesCommit_.cmd->add_option("--deposits", deposits_,
                                "With a vault: how many of its deposits the commitments have credited so far");
  seriesCommit_.cmd->add_option("--pay", pay_, "Paid in: a late commitment's fee (the rest comes back)");

  auto* bond = program_->add_subcommand("bond", "A bond answering for a series");
  bond->require_subcommand(1);
  bondCreate_.cmd = bond->add_subcommand("create", "Make a bond account");
  addSendOptions(bondCreate_, "Its owner");
  bondCreate_.cmd->add_option("--id", newId_, "Its account id (default: the one its series names)");
  bondCreate_.cmd
      ->add_option("--series", series_, "The series it answers for: made first, by the same owner, naming the bond")
      ->required();
  bondCreate_.cmd
      ->add_option("--statement-key", statementKeys_, "A key the series' statements are signed with (repeat)")
      ->required();
  bondCreate_.cmd->add_option("--stake", stake_, "What it stakes: held until released or slashed")->required();
  bondCreate_.cmd->add_option("--faults", faults_,
                              "What it is slashed for: equivocation, missed, unanswered (default all)");
  bondCreate_.cmd->add_option("--prover-share", proverShare_, "A prover's share, parts in 10 000");
  bondCreate_.cmd->add_option("--pay-to", payTo_, "Where a slash's rest goes (default: distributions to holders)");
  bondCreate_.cmd->add_option("--release-delay-seconds", releaseDelaySeconds_,
                              "After the final commitment, before release (default: the network's least)");
  bondCreate_.cmd->add_option("--rent-periods", rentPeriods_, "Rent periods each distribution it makes gets");
  bondCreate_.cmd->add_option("--check-window-seconds", checkWindowSeconds_,
                              "How long holders have to check a commitment (default: the network's least)");
  bondCreate_.cmd->add_option("--amount", amount_, "Beside the stake: its rent (default: 4 periods)");

  bondRelease_.cmd = bond->add_subcommand("release", "Release a bond's stake to its owner");
  addSendOptions(bondRelease_, "The bond's owner");
  bondRelease_.cmd->add_option("--bond", bond_, "The bond account")->required();

  bondSlash_.cmd =
      bond->add_subcommand("slash", "Slash a bond for a fault, as its prover; or settle an unanswered challenge");
  addSendOptions(bondSlash_, "The prover, who gets its share (an unanswered challenge's: its opener)");
  bondSlash_.cmd->add_option("--bond", bond_, "The bond account")->required();
  bondSlash_.cmd->add_option("--equivocation", equivocation_, "Two statement files: one key, domain and number")
      ->expected(2);
  bondSlash_.cmd
      ->add_option("--debited", debitedSlash_,
                   "Two statement files naming one owned leaf, the later with the lower debited")
      ->expected(2);
  bondSlash_.cmd->add_option("--names", names_,
                             "With --debited, twice: what each names, KEY,AMOUNT,DEBITED,LAST_AUTH,OTHER");
  bondSlash_.cmd->add_option("--link-state", linkState_,
                             "With --debited across periods: the first leaf's chain state (hex)");
  bondSlash_.cmd->add_option("--link-ids", linkIds_, "With --link-state: the leaf's ids");
  bondSlash_.cmd->add_option("--sum-rule", sumRuleLeaf_, "An owned-leaf file breaking the sum rule");
  bondSlash_.cmd
      ->add_option("--chain", chainLeaves_,
                   "Two owned-leaf files of one chain (the first with its state): debited or floor broken")
      ->expected(2);
  bondSlash_.cmd->add_option("--tree", treeFiles_, "With --sum-rule or --chain: each leaf's period's tree file");
  bondSlash_.cmd->add_option("--period", periods_, "With --sum-rule or --chain: each leaf's period");
  bondSlash_.cmd->add_flag("--missed", missed_, "A commitment missed past its grace");
  bondSlash_.cmd->add_option("--unanswered", unanswered_,
                             "A challenge left unanswered past its deadline (the deposit goes back)");

  bondSettle_.cmd =
      bond->add_subcommand("settle", "Pay a slashed bond's rest out, once every commitment stood its check window");
  addSendOptions(bondSettle_, "Anyone");
  bondSettle_.cmd->add_option("--bond", bond_, "The bond account")->required();
  bondSettle_.cmd->add_option("--tree", treeFile_, "The last good commitment's tree, when it is split into shards");

  auto* challenge = program_->add_subcommand("challenge", "A challenge to a bond's series");
  challenge->require_subcommand(1);
  challengeOpen_.cmd = challenge->add_subcommand("open",
                                                 "Challenge a bond: a statement it signed is not committed, a leaf "
                                                 "does not hold what it names, or a credit is missing");
  addSendOptions(challengeOpen_, "The challenger, who pays the deposit");
  challengeOpen_.cmd->add_option("--bond", bond_, "The bond account")->required();
  challengeOpen_.cmd->add_option("--statement", statementFile_,
                                 "The statement file (with --credited and no --payer-leaf: the debit's statement)");
  challengeOpen_.cmd->add_option("--holds", holdsKey_, "Claim the leaf (key in hex) holds --amount, as it names");
  challengeOpen_.cmd->add_option("--amount", holdsAmount_, "With --holds: the amount the statement names");
  challengeOpen_.cmd->add_option("--debited", holdsDebited_, "With --holds: the debited the statement names");
  challengeOpen_.cmd->add_option("--last-auth", holdsLastAuth_, "With --holds: the authorization id it names (hex)");
  challengeOpen_.cmd->add_option("--other", holdsOther_, "With --holds: the service's 32 bytes it names (hex)");
  challengeOpen_.cmd->add_option("--target-period", targetPeriod_,
                                 "With --holds of an owned leaf: hold it to its leaf in this later period (PG036)");
  challengeOpen_.cmd->add_option("--state", state_, "With --target-period: the leaf's chain state in the statement's");
  challengeOpen_.cmd->add_option("--ids", ids_, "With --target-period: the leaf's ids");
  challengeOpen_.cmd->add_flag("--credited", credited_, "A credit is in the payee's leaf (PG039)");
  challengeOpen_.cmd->add_option("--payer-say", payerSay_, "With --credited: the payer's owner's-say file");
  challengeOpen_.cmd->add_option("--purpose", purposeFile_, "With --credited: the purpose file, opened");
  challengeOpen_.cmd->add_option("--consent", consentFile_, "With --credited: the payee's consent file");
  challengeOpen_.cmd->add_option("--payer-leaf", payerLeaf_,
                                 "With --credited, for a credit applied by a leaf: the payer's owned-leaf file");
  challengeOpen_.cmd->add_option("--period", period_, "With --payer-leaf: its period");
  challengeOpen_.cmd->add_option("--tree", treeFile_, "With --payer-leaf: its period's tree file");
  challengeOpen_.cmd->add_option("--vault-deposit", vaultDepositNumber_,
                                 "A deposit of the bond's vault is in its payee's leaf: its number (PG039)");
  challengeOpen_.cmd->add_option("--for", payeeFor_,
                                 "With --vault-deposit: the payee's Account ID (hex) or public key, as referenced");
  challengeOpen_.cmd->add_option("--ref-nonce", refNonce_, "With --vault-deposit: the reference's nonce (hex)");
  challengeOpen_.cmd->add_option("--deposit", deposit_, "Paid in (default: the least, with its rent)");
  challengeOpen_.cmd->add_option("--id", newId_, "The challenge's account id (default: a random one)");

  challengeAnswer_.cmd =
      challenge->add_subcommand("answer", "Answer a challenge with a path, an owned leaf, or a later statement");
  addSendOptions(challengeAnswer_, "Whoever answers: gets the deposit");
  challengeAnswer_.cmd->add_option("--challenge", challenge_, "The challenge account")->required();
  challengeAnswer_.cmd->add_option("--tree", treeFile_, "The challenged commitment's tree");
  challengeAnswer_.cmd->add_option("--later", laterFile_, "Or: a later statement naming the leaf (with --amount)");
  challengeAnswer_.cmd->add_option("--later-key", holdsKey_,
                                   "With --later: the leaf it names, if not the challenged one (hex; PG036)");
  challengeAnswer_.cmd->add_option("--amount", holdsAmount_, "With --later: the amount it names");
  challengeAnswer_.cmd->add_option("--debited", holdsDebited_, "With --later: the debited it names");
  challengeAnswer_.cmd->add_option("--last-auth", holdsLastAuth_, "With --later: the authorization id it names (hex)");
  challengeAnswer_.cmd->add_option("--other", holdsOther_, "With --later: the 32 bytes it names (hex)");
  challengeAnswer_.cmd->add_option("--owned", ownedFile_,
                                   "An owned leaf: its owned-leaf file (with --tree), for holds or credited");
  challengeAnswer_.cmd->add_option("--owner-say", ownerSay_,
                                   "With --owned or --later: the owner's say for a debited that grew");

  auto* distribution = program_->add_subcommand("distribution", "A pot paid out over a tree");
  distribution->require_subcommand(1);
  distributionCreate_.cmd = distribution->add_subcommand("create", "Fund a pot over a tree's amounts");
  addSendOptions(distributionCreate_, "Who funds it");
  distributionCreate_.cmd->add_option("--id", newId_, "Its account id (default: a random one)");
  distributionCreate_.cmd->add_option("--tree", treeFile_, "The tree it pays against")->required();
  distributionCreate_.cmd->add_option("--pot", pot_, "What it pays out in all")->required();
  distributionCreate_.cmd->add_option("--amount", amount_, "Beside the pot: its rent (default: 4 periods)");

  claim_.cmd = program_->add_subcommand("claim", "Claim a leaf's share of a distribution");
  addSendOptions(claim_, "The signer: paid when claiming with one of its keys");
  claim_.cmd->add_option("--distribution", distribution_, "The distribution account")->required();
  claim_.cmd->add_option("--tree", treeFile_, "Its tree file")->required();
  claim_.cmd->add_option("--salt", salt_, "The leaf's salt (32 bytes, hex)")->required();
  claim_.cmd->add_option("--key-index", keyIndex_, "Claim with this key of the signer's (it signs: -k)");
  claim_.cmd->add_option("--claim-key", claimKey_, "Or: claim with this key file, paid to --to");
  claim_.cmd->add_option("--claim-pub", claimPub_, "With --claim-key: its public key (default: the .pub beside it)");
  claim_.cmd->add_option("--to", to_, "With --claim-key: the account paid");
  claim_.cmd->add_option("--hold-payee", holdPayee_, "A hold, claimed by its payer: the payee's Account ID (hex)");
  claim_.cmd->add_option("--hold-expiry", holdExpiry_, "With --hold-payee: the hold's expiry slot");

  auto* vault = program_->add_subcommand("vault", "A vault: money held for a series' leaves, out only as owners sign");
  vault->require_subcommand(1);
  vaultCreate_.cmd = vault->add_subcommand("create", "Make a vault account: after its series, before its bond");
  addSendOptions(vaultCreate_, "Its owner, the series'");
  vaultCreate_.cmd->add_option("--id", newId_, "Its account id (default: the one its series names)");
  vaultCreate_.cmd->add_option("--series", series_, "The series it backs: made first, naming it and a bond")
      ->required();
  vaultCreate_.cmd->add_option("--deposits-kept", depositsKept_, "Deposit records it keeps")->required();
  vaultCreate_.cmd->add_option("--payouts-kept", payoutsKept_, "Payouts it keeps")->required();
  vaultCreate_.cmd->add_option("--min-deposit", minDeposit_, "The least deposit (default: the network's)");
  vaultCreate_.cmd->add_option("--amount", amount_, "Its rent, with its rings (default: 4 periods)");

  vaultDeposit_.cmd = vault->add_subcommand("deposit", "Pay into a vault for a leaf owner");
  addSendOptions(vaultDeposit_, "Who pays it in: a return or a refund goes back here");
  vaultDeposit_.cmd->add_option("--vault", vault_, "The vault account")->required();
  vaultDeposit_.cmd->add_option("--amount", amount_, "What it pays in")->required();
  vaultDeposit_.cmd->add_option("--for", payeeFor_, "The leaf owner's Account ID (hex) or public key");
  vaultDeposit_.cmd->add_option("--ref-nonce", refNonce_, "With --for: the nonce the holder gave (hex, 32 bytes)");
  vaultDeposit_.cmd->add_option("--reference", reference_, "Or: the reference itself (hex, 32 bytes)");

  vaultWithdraw_.cmd = vault->add_subcommand("withdraw", "Record a payout a leaf's owner signed for");
  addSendOptions(vaultWithdraw_, "Anyone: the holder, or the leaf's owner");
  vaultWithdraw_.cmd->add_option("--vault", vault_, "The vault account")->required();
  vaultWithdraw_.cmd->add_option("--owner-say", ownerSay_, "The owner's-say file (owner authorize --payout)")
      ->required();
  vaultWithdraw_.cmd->add_option("--amount", amount_, "The payout")->required();
  vaultWithdraw_.cmd->add_option("--to", to_, "Its destination")->required();
  vaultWithdraw_.cmd->add_option("--statement", statementFile_, "The holder's debit statement file");
  vaultWithdraw_.cmd->add_option("--leaf-amount", holdsAmount_, "With --statement: the amount it names");
  vaultWithdraw_.cmd->add_option("--other", holdsOther_, "With --statement: the 32 bytes it names (hex)");
  vaultWithdraw_.cmd->add_option("--owned", ownedFile_, "Or: the lowered leaf's owned-leaf file");
  vaultWithdraw_.cmd->add_option("--tree", treeFile_, "With --owned: its period's tree file");
  vaultWithdraw_.cmd->add_option("--period", period_, "With --owned: its period");

  vaultReturn_.cmd = vault->add_subcommand("return", "Queue a deposit's return to its sender");
  addSendOptions(vaultReturn_, "The vault's owner");
  vaultReturn_.cmd->add_option("--vault", vault_, "The vault account")->required();
  vaultReturn_.cmd->add_option("--deposit", depositNumber_, "The deposit's number")->required();
  auto* keep = vaultReturn_.cmd->add_option(
      "--keep", returnKeep_, "What stays of the deposit's amount not returned; refused unless it is less");
  vaultReturn_.cmd
      ->add_option("--amount", returnAmount_, "Or: what goes back, from what the node has not returned of it")
      ->excludes(keep);

  vaultPay_.cmd = vault->add_subcommand("pay", "Pay a payout that has come due");
  addSendOptions(vaultPay_, "Anyone");
  vaultPay_.cmd->add_option("--vault", vault_, "The vault account")->required();
  vaultPay_.cmd->add_option("--payout", payoutNumber_, "The payout's number")->required();

  vaultRedirect_.cmd = vault->add_subcommand("redirect", "Re-point an owed withdrawal, as its leaf's owner");
  addSendOptions(vaultRedirect_, "Anyone");
  vaultRedirect_.cmd->add_option("--vault", vault_, "The vault account")->required();
  vaultRedirect_.cmd->add_option("--payout", payoutNumber_, "The payout's number")->required();
  vaultRedirect_.cmd->add_option("--to", to_, "Its new destination")->required();
  vaultRedirect_.cmd->add_option("--owner-say", ownerSay_, "The owner's-say file of the withdrawal")->required();
  vaultRedirect_.cmd->add_option("--owner-key", redirectKey_, "The leaf owner's key file")->required();
  vaultRedirect_.cmd->add_option("--owner-pub", redirectPub_, "Its public key (default: the .pub beside it)");

  vaultRefund_.cmd =
      vault->add_subcommand("refund", "Refund a deposit no good commitment counts, after a drain or a close");
  addSendOptions(vaultRefund_, "Anyone: it goes to the deposit's sender");
  vaultRefund_.cmd->add_option("--vault", vault_, "The vault account")->required();
  vaultRefund_.cmd->add_option("--deposit", depositNumber_, "The deposit's number")->required();

  vaultClose_.cmd = vault->add_subcommand(
      "close", "Close a vault after its series' final commitment: distributions over the final tree");
  addSendOptions(vaultClose_, "Anyone");
  vaultClose_.cmd->add_option("--vault", vault_, "The vault account")->required();
  vaultClose_.cmd->add_option("--tree", treeFile_, "The final tree, when it is split into shards");
}

void ProgramCommands::addSendOptions(Send& send, const std::string& fromHelp) {
  send.cmd->add_option("--from", send.from, fromHelp + ": the account that signs and pays the fee")->required();
  send.cmd->add_option("-f,--fee", send.fee, "Fee")->required();
  send.cmd->add_option("-k,--key", send.key, "Sign with this key and send it");
  send.cmd->add_option("-o,--output", send.output, "Or: write an operation file for the account's signers");
  send.cmd->add_option("--valid-for", send.validFor, "Seconds it stays valid")->default_val(3600);
  send.cmd->add_option("--notes", send.notes, "With -o: free text for the signers");
}

bool ProgramCommands::parsed() const {
  return program_->parsed();
}

bool ProgramCommands::needsNode() const {
  return !statement_->parsed() && !tree_->parsed() && !owner_->parsed();
}

const ProgramCommands::Send* ProgramCommands::parsedSend() const {
  for (const Send* send :
       {&seriesCreate_, &seriesCommit_, &bondCreate_, &bondRelease_, &bondSlash_, &bondSettle_, &challengeOpen_,
        &challengeAnswer_, &distributionCreate_, &claim_, &vaultCreate_, &vaultDeposit_, &vaultWithdraw_, &vaultReturn_,
        &vaultPay_, &vaultRedirect_, &vaultRefund_, &vaultClose_}) {
    if (send->cmd->parsed()) {
      return send;
    }
  }
  return nullptr;
}

int ProgramCommands::run(pp::ledger::Client* client) {
  if (statement_->parsed()) {
    auto key = utl::readPrivateKey(statementKey_, "");
    if (!key) {
      return fail("--key: " + key.error().message);
    }
    prog::Statement s;
    s.domain = domain_;
    s.sequence = sequence_;
    if (!namesLeaf_.empty()) {
      auto leafKey = hexArg(namesLeaf_, 0, "--names-leaf");
      auto other = hexArg(leafOther_.empty() ? std::string(64, '0') : leafOther_, 32, "--other");
      auto lastAuth = hexArg(leafLastAuth_.empty() ? std::string(64, '0') : leafLastAuth_, 32, "--last-auth");
      if (!leafKey || !other || !lastAuth) {
        return fail(!leafKey ? leafKey.error().message : (!other ? other.error().message : lastAuth.error().message));
      }
      s.contentHash =
          prog::Leaf::leafStatementHash(leafKey.value(), leafAmount_, leafDebited_, lastAuth.value(), other.value());
    } else {
      auto hash = hexArg(contentHash_, 32, "--content-hash");
      if (!hash) {
        return fail(hash.error().message + " (or give --names-leaf)");
      }
      s.contentHash = hash.value();
    }
    if (auto ok = s.checkShape(); !ok) {
      return fail(ok.error().message);
    }
    if (auto ok = s.sign(key.value()); !ok) {
      return fail(ok.error().message);
    }
    if (auto ok = writeText(out_, utl::hexEncode(s.encode()) + "\n"); !ok) {
      return fail(ok.error().message);
    }
    std::cout << "Statement " << domain_ << " #" << sequence_ << " written to " << out_ << "\n";
    return 0;
  }

  if (tree_->parsed()) {
    auto text = readText(leavesFile_);
    if (!text) {
      return fail(text.error().message);
    }
    std::vector<prog::Leaf> leaves;
    std::stringstream lines(text.value());
    size_t n = 0;
    for (std::string line; std::getline(lines, line);) {
      ++n;
      if (trimmed(line).empty() || trimmed(line).front() == '#') {
        continue;
      }
      auto leaf = leafOf(line);
      if (!leaf) {
        return fail(leavesFile_ + " line " + std::to_string(n) + ": " + leaf.error().message);
      }
      leaves.push_back(leaf.value());
    }
    std::sort(leaves.begin(), leaves.end(), [](const auto& a, const auto& b) { return a.key < b.key; });
    auto tree = prog::Tree::build(std::move(leaves));
    if (!tree) {
      return fail(tree.error().message);
    }
    if (auto ok = writeText(out_, treeJson(tree.value())); !ok) {
      return fail(ok.error().message);
    }
    std::cout << "Tree of " << tree.value().leaves().size() << " leaves written to " << out_ << "\n"
              << "  Root: " << utl::hexEncode(tree.value().root().hash) << "\n"
              << "  Total: " << tree.value().root().sum << "\n"
              << "  Depth: " << static_cast<int>(tree.value().depth()) << "\n";
    return 0;
  }

  if (owner_->parsed()) {
    return runOwner();
  }
  if (!client) {
    return fail("this command reads the chain: give --host");
  }

  if (show_->parsed()) {
    auto account = readProgramAccount(*client, account_);
    if (!account) {
      return fail(account.error().message);
    }
    const auto& a = account.value();
    const prog::Program* program = prog::Registry::builtIn().find(a.program.program);
    const auto it = a.user.wallet.mBalances.find(0);
    std::cout << "Account " << account_ << ": program " << a.program.program
              << (program ? ", " + program->name() : std::string(" (not one this tool knows)")) << "\n"
              << "  Balance: " << (it == a.user.wallet.mBalances.end() ? 0 : it->second) << ", of it held "
              << a.program.nativeHeld() << "\n";
    for (const auto& [tokenId, held] : a.program.held) {
      if (tokenId != 0) {
        const auto balance = a.user.wallet.mBalances.find(tokenId);
        std::cout << "  Token " << tokenId << ": " << (balance == a.user.wallet.mBalances.end() ? 0 : balance->second)
                  << ", of it held " << held << "\n";
      }
    }
    std::cout << "  If it ends, its balances go to: " << a.program.onEnd << "\n"
              << "  Capacity: " << a.program.capacity << " bytes, " << a.program.stateBytes() << " used\n";
    if (program) {
      std::cout << "Terms:\n";
      printLines(program->describeTerms(a.program.terms, op::baseUnitsText));
      std::cout << "State:\n";
      printLines(program->describeState(a.program, op::baseUnitsText));
    }
    return 0;
  }

  const Send* send = parsedSend();
  if (!send) {
    return fail("no program command");
  }
  return runSend(*send, *client);
}

namespace {

std::string randomBytes(size_t size) {
  std::random_device rd;
  std::string bytes(size, '\0');
  for (char& c : bytes) {
    c = static_cast<char>(rd() & 0xFF);
  }
  return bytes;
}

/** A credit id: 33 bytes in hex, `auth:AUTHORIZATION_ID` or `deposit:VAULT:NUMBER` (PG039). */
pp::Roe<std::string> creditIdArg(const std::string& id, const std::string& option) {
  if (id.rfind("auth:", 0) == 0) {
    auto auth = hexArg(id.substr(5), 32, option);
    if (!auth) {
      return auth.error();
    }
    return prog::owned::authCreditId(auth.value());
  }
  if (id.rfind("deposit:", 0) == 0) {
    const std::string rest = id.substr(8);
    const size_t colon = rest.find(':');
    try {
      if (colon == std::string::npos) {
        throw std::invalid_argument(rest);
      }
      return prog::owned::depositCreditId(std::stoull(rest.substr(0, colon)), std::stoull(rest.substr(colon + 1)));
    } catch (const std::exception&) {
      return pp::Error(option + ": a deposit's credit id is deposit:VAULT:NUMBER, not " + id);
    }
  }
  return hexArg(id, 33, option);
}

/**
 * A credit of a leaf's period: `ID:AMOUNT`, the id 33 bytes in hex, `auth:AUTHORIZATION_ID` or
 * `deposit:VAULT:NUMBER`.
 */
pp::Roe<std::pair<std::string, uint64_t>> creditArg(const std::string& spec) {
  const size_t at = spec.rfind(':');
  if (at == std::string::npos) {
    return pp::Error("a credit is ID:AMOUNT, auth:AUTHORIZATION_ID:AMOUNT or deposit:VAULT:NUMBER:AMOUNT, not " + spec);
  }
  uint64_t amount = 0;
  try {
    amount = std::stoull(spec.substr(at + 1));
  } catch (const std::exception&) {
    return pp::Error("a credit's amount is a number: " + spec);
  }
  auto id = creditIdArg(spec.substr(0, at), "--credit");
  if (!id) {
    return id.error();
  }
  return std::make_pair(id.value(), amount);
}

/** A deposit's reference: `--reference`, or the one `--for` and `--ref-nonce` make. */
pp::Roe<std::string> referenceArg(const std::string& reference, const std::string& payee, const std::string& nonce) {
  if (!reference.empty()) {
    return hexArg(reference, 32, "--reference");
  }
  if (payee.empty() || nonce.empty()) {
    return pp::Error("give --for and --ref-nonce (or --reference)");
  }
  auto id = accountIdArg(payee, "--for");
  auto n = hexArg(nonce, 32, "--ref-nonce");
  if (!id || !n) {
    return !id ? id.error() : n.error();
  }
  return prog::vault::depositReference(id.value(), n.value());
}

/** The salt: `--salt`, or the one `--state` gives. */
pp::Roe<std::string> saltArg(const std::string& state, const std::string& salt) {
  if (!state.empty()) {
    auto bytes = hexArg(state, 32, "--state");
    if (!bytes) {
      return bytes.error();
    }
    return prog::owned::saltOf(bytes.value());
  }
  if (salt.empty()) {
    return pp::Error("give the leaf's --state or --salt");
  }
  return hexArg(salt, 32, "--salt");
}

constexpr const char* kDelegationFormat = "pp-ledger-delegation";

} // namespace

int ProgramCommands::runOwner() {
  if (ownerKey_->parsed()) {
    auto ids = idsArg(ids_);
    auto state = hexArg(state_, 32, "--state");
    if (!ids || !state) {
      return fail(!ids ? ids.error().message : state.error().message);
    }
    std::string at = state.value();
    for (uint64_t i = 0; i < std::max<uint64_t>(count_, 1); ++i) {
      std::cout << "Period +" << i << ": key " << utl::hexEncode(ids.value().keyFor(prog::owned::saltOf(at)))
                << "\n  salt " << utl::hexEncode(prog::owned::saltOf(at)) << "\n  state " << utl::hexEncode(at) << "\n";
      at = prog::owned::nextState(at);
    }
    return 0;
  }
  if (ownerLeaf_->parsed()) {
    OwnedLeafFile f;
    auto ids = idsArg(ids_);
    auto salt = saltArg(state_, ownedSalt_);
    auto lastAuth = hexArg(lastAuth_.empty() ? std::string(64, '0') : lastAuth_, 32, "--last-auth");
    auto content = hexArg(content_.empty() ? std::string(64, '0') : content_, 32, "--content");
    if (!ids || !salt || !lastAuth || !content) {
      return fail(
          !ids ? ids.error().message
               : (!salt ? salt.error().message : (!lastAuth ? lastAuth.error().message : content.error().message)));
    }
    f.ids = ids.value();
    f.state = state_.empty() ? std::string() : utl::hexDecode(trimmed(state_));
    f.salt = salt.value();
    f.amount = ownedAmount_;
    f.debited = debited_;
    f.lastAuth = lastAuth.value();
    f.content = content.value();
    uint64_t credited = 0;
    for (const std::string& spec : credits_) {
      auto credit = creditArg(spec);
      if (!credit) {
        return fail(credit.error().message);
      }
      if (prog::owned::wideSum(credited, credit.value().second).high != 0) {
        return fail("its credits add up to more than a u64");
      }
      credited += credit.value().second;
      f.credits.push_back(credit.value());
    }
    if (creditedBefore_ >= 0) {
      f.creditedBefore = static_cast<uint64_t>(creditedBefore_);
    } else if (auto before = prog::owned::creditedBeforeFor(f.amount, f.debited, credited)) {
      f.creditedBefore = *before; // the sum rule (PG039)
    } else {
      return fail("no creditedBefore keeps the sum rule with these credits: give --credited-before");
    }
    auto leaf = f.leaf();
    if (!leaf) {
      return fail(leaf.error().message);
    }
    if (auto ok = writeText(out_, f.json()); !ok) {
      return fail(ok.error().message);
    }
    std::cout << "Owned leaf " << utl::hexEncode(leaf.value().key) << ", content hash "
              << utl::hexEncode(leaf.value().contentHash) << ", amount " << f.amount << ": " << out_ << "\n";
    return 0;
  }
  if (ownerAuthorize_->parsed()) {
    auto pair = keyPairArg(signingKey_, pub_, "-k");
    auto ids = idsArg(ids_);
    auto salt = saltArg(state_, ownedSalt_);
    if (!pair || !ids || !salt) {
      return fail(!pair ? pair.error().message : (!ids ? ids.error().message : salt.error().message));
    }
    prog::Authorization a;
    a.series = series_;
    a.domain = ownerDomain_;
    a.key = ids.value().keyFor(salt.value());
    a.prevDebited = prevDebited_;
    a.decrease = decrease_;
    if (!creditTo_.empty()) {
      auto payee = idsArg(creditTo_);
      auto nonce = nonce_.empty() ? pp::Roe<std::string>(randomBytes(32)) : hexArg(nonce_, 32, "--nonce");
      if (!payee || !nonce) {
        return fail(!payee ? payee.error().message : nonce.error().message);
      }
      prog::owned::PurposeOpening opened;
      opened.payee = payee.value();
      opened.credited = creditAmount_;
      opened.nonce = nonce.value();
      a.purpose = opened.purpose();
      if (!purposeOut_.empty()) {
        if (auto ok = writeText(purposeOut_, utl::hexEncode(opened.encode()) + "\n"); !ok) {
          return fail(ok.error().message);
        }
      }
    } else if (!payout_.empty()) {
      // A withdrawal through a vault (§ 9.6): the payout's amount comes out of the decrease.
      uint64_t vault = 0;
      uint64_t amount = 0;
      uint64_t to = 0;
      char c1 = 0;
      char c2 = 0;
      std::istringstream in(payout_);
      if (!(in >> vault >> c1 >> amount >> c2 >> to) || c1 != ',' || c2 != ',' || !in.eof()) {
        return fail("--payout is VAULT,AMOUNT,DESTINATION, not " + payout_);
      }
      if (amount == 0 || amount > decrease_) {
        return fail("--payout: the amount is 1 to the --decrease");
      }
      a.purpose = prog::vault::payoutPurpose(vault, amount, to);
    } else {
      auto purpose = hexArg(purpose_, 32, "--purpose");
      if (!purpose) {
        return fail("give --purpose (32 bytes, hex), --credit-to or --payout");
      }
      a.purpose = purpose.value();
    }
    if (auto shape = a.checkShape(); !shape) {
      return fail(shape.error().message);
    }
    if (auto signed_ = a.sign(pair.value().secret); !signed_) {
      return fail(signed_.error().message);
    }
    if (auto ok = a.verify(pair.value().publicKey); !ok) {
      return fail("-k and its public key are not a pair: " + ok.error().message);
    }
    if (!ids.value().ownedBy(pair.value().publicKey, 0) && !ids.value().ownedBy(pair.value().publicKey, UINT64_MAX)) {
      std::cerr << "Warning: this key is not the leaf's owner: the ledger will not take it\n";
    }
    prog::challenge::OwnerProof say{a, pair.value().publicKey, salt.value(), ids.value()};
    if (auto ok = writeText(out_, ownerSayJson(say)); !ok) {
      return fail(ok.error().message);
    }
    std::cout << "Authorization " << utl::hexEncode(a.id()) << " (the leaf's lastAuth once applied), credit id "
              << utl::hexEncode(prog::owned::authCreditId(a.id())) << ", debited after " << a.debitedAfter() << ": "
              << out_ << "\n";
    return 0;
  }
  if (ownerDelegate_->parsed()) {
    auto pair = keyPairArg(signingKey_, pub_, "-k");
    auto delegate = publicKeyArg(delegatePub_, "--delegate");
    if (!pair || !delegate) {
      return fail(!pair ? pair.error().message : delegate.error().message);
    }
    auto signature = prog::owned::signTyped(pair.value().secret,
                                            prog::owned::delegationBytes(series_, delegate.value(), expirySlot_));
    if (!signature) {
      return fail(signature.error().message);
    }
    Object root;
    root.set("format", kDelegationFormat);
    root.setJsonUInt("version", 1);
    root.setJsonUInt("series", series_);
    root.set("publicKey", utl::hexEncode(pair.value().publicKey));
    root.set("signature", utl::hexEncode(signature.value()));
    root.set("delegate", utl::hexEncode(delegate.value()));
    root.setJsonUInt("expirySlot", expirySlot_);
    if (auto ok = writeText(out_, pp::common::io::objectToJsonString(root, 2) + "\n"); !ok) {
      return fail(ok.error().message);
    }
    std::cout << "Delegation until slot " << expirySlot_ << ": " << out_ << "\n";
    return 0;
  }
  if (ownerConsent_->parsed()) {
    auto pair = keyPairArg(signingKey_, pub_, "-k");
    auto creditId = creditIdArg(creditId_, "--credit-id");
    if (!pair || !creditId) {
      return fail(!pair ? pair.error().message : creditId.error().message);
    }
    auto signature = prog::owned::signTyped(pair.value().secret, prog::owned::consentBytes(series_, creditId.value()));
    if (!signature) {
      return fail(signature.error().message);
    }
    prog::owned::Consent consent;
    if (delegation_.empty()) {
      consent.publicKey = pair.value().publicKey;
      consent.signature = signature.value();
    } else {
      auto text = readText(delegation_);
      Object root;
      if (!text || !pp::common::io::objectFromJsonString(root, text.value()) ||
          root.getString("format").value_or("") != kDelegationFormat ||
          static_cast<uint64_t>(root.getNonNegInt("series").value_or(0)) != series_) {
        return fail(delegation_ + ": not a delegation for series " + std::to_string(series_));
      }
      if (utl::hexDecode(root.getString("delegate").value_or("")) != pair.value().publicKey) {
        return fail(delegation_ + ": it delegates to another key than -k");
      }
      consent.publicKey = utl::hexDecode(root.getString("publicKey").value_or(""));
      consent.signature = utl::hexDecode(root.getString("signature").value_or(""));
      consent.delegate = prog::owned::Consent::Delegate{
          pair.value().publicKey, static_cast<uint64_t>(root.getNonNegInt("expirySlot").value_or(0)),
          signature.value()};
    }
    if (auto ok = writeText(out_, utl::hexEncode(consent.encode()) + "\n"); !ok) {
      return fail(ok.error().message);
    }
    std::cout << "Consent for credit " << utl::hexEncode(creditId.value()) << ": " << out_ << "\n";
    return 0;
  }
  return fail("give an owner command");
}

int ProgramCommands::runSend(const Send& send, pp::ledger::Client& client) {
  if (send.key.empty() == send.output.empty()) {
    return fail("give -k KEY to sign and send it, or -o FILE to write an operation file");
  }
  auto meta = client.fetchGenesisMeta();
  if (!meta) {
    return fail("reading the config: " + meta.error().message);
  }
  const pp::ledger::BlockChainConfig& config = meta.value().config;
  auto genesis = client.fetchBlock(0);
  if (!genesis) {
    return fail("reading block 0: " + genesis.error().message);
  }
  auto signer = client.fetchUserAccount(send.from);
  if (!signer) {
    return fail("reading account " + std::to_string(send.from) + ": " + signer.error().message);
  }
  op::Common common;
  common.networkId = config.networkId;
  common.genesisHash = genesis.value().hash;
  common.signers.account = send.from;
  common.signers.publicKeys = signer.value().wallet.publicKeys;
  common.signers.minSignatures = signer.value().wallet.minSignatures;
  common.window = op::windowFrom(nowSeconds(), send.validFor);
  common.notes = send.notes;
  common.createdAt = nowSeconds();

  // What the command builds: an account to make, or a call.
  pp::Roe<op::Operation> built = pp::Error("unknown program command");
  auto create = [&](op::ProgramAccountSpec spec) {
    built = op::programCreate(common, spec, send.fee);
    if (built) {
      std::cout << "Account " << spec.id << "\n";
    }
  };
  auto call = [&](uint64_t account, uint64_t program, uint16_t method, const std::string& args, uint64_t value,
                  const std::vector<uint64_t>& newIds) {
    built = op::programCall(common, account, program, method, args, pp::ledger::token_amounts::nativeOnly(value),
                            newIds, send.fee);
  };
  const uint64_t newId = newId_ != 0 ? newId_ : randomUserId();

  if (&send == &seriesCreate_) {
    prog::series::Terms t;
    t.owner = send.from;
    if (startSlot_ >= 0) {
      t.startSlot = static_cast<uint64_t>(startSlot_);
    } else {
      auto state = client.fetchBeaconState();
      if (!state) {
        return fail("reading the current slot: " + state.error().message);
      }
      t.startSlot = state.value().currentSlot + 2;
    }
    t.periodSlots = slotsOf(periodSeconds_, config.slotDuration);
    t.deadlineSlots = slotsOf(deadlineSeconds_, config.slotDuration);
    t.graceSlots = slotsOf(graceSeconds_, config.slotDuration);
    t.kept = kept_;
    t.domain = domain_;
    t.bond = bond_;
    t.lateFee = lateFee_;
    t.vault = vault_;
    op::ProgramAccountSpec spec;
    spec.id = newId;
    spec.program = prog::BuiltIn::SERIES;
    spec.terms = t.encode();
    spec.capacity = t.capacityNeeded();
    spec.amounts = pp::ledger::token_amounts::nativeOnly(amount_);
    create(spec);
  } else if (&send == &seriesCommit_) {
    auto tree = readTree(treeFile_);
    if (!tree) {
      return fail(tree.error().message);
    }
    prog::series::Commit c;
    if (commitPeriod_) {
      c.period = *commitPeriod_;
    } else {
      auto seriesAccount = readProgramAccount(client, series_);
      if (!seriesAccount) {
        return fail(seriesAccount.error().message);
      }
      auto seriesTerms = termsOf<prog::series::Terms>(seriesAccount.value(), prog::BuiltIn::SERIES, "series");
      if (!seriesTerms) {
        return fail("series " + std::to_string(series_) + ": " + seriesTerms.error().message);
      }
      auto state = prog::series::State::read(seriesTerms.value(), seriesAccount.value().program);
      if (!state) {
        return fail("series " + std::to_string(series_) + ": " + state.error().message);
      }
      c.period = state.value().next;
    }
    c.root = tree.value().root().hash;
    c.total = tree.value().root().sum;
    c.depth = tree.value().depth();
    c.lastSequence = lastSequence_;
    c.final = final_;
    c.deposits = deposits_;
    call(series_, prog::BuiltIn::SERIES, prog::series::M_COMMIT, c.encode(), pay_, {});
  } else if (&send == &bondCreate_) {
    // The series first, by the same owner, naming the bond: a bond whose series is somebody else's
    // answers for nothing, and its stake can't come back (PG045).
    auto seriesAccount = readProgramAccount(client, series_);
    if (!seriesAccount) {
      return fail(seriesAccount.error().message + ": make the series first, naming the bond");
    }
    auto seriesTerms = termsOf<prog::series::Terms>(seriesAccount.value(), prog::BuiltIn::SERIES, "series");
    if (!seriesTerms) {
      return fail("series " + std::to_string(series_) + ": " + seriesTerms.error().message);
    }
    auto bondId = bondIdFor(seriesTerms.value(), send.from, newId_);
    if (!bondId) {
      return fail("series " + std::to_string(series_) + ": " + bondId.error().message);
    }
    prog::bond::Terms t;
    t.owner = send.from;
    t.series = series_;
    t.seriesTerms = prog::series::termsHash(seriesAccount.value().program.terms); // the series it binds (PG046)
    for (const auto& arg : statementKeys_) {
      auto key = publicKeyArg(arg, "--statement-key");
      if (!key) {
        return fail(key.error().message);
      }
      t.keys.push_back(key.value());
    }
    if (!faults_.empty()) {
      t.faults = 0;
      for (const auto& f : faults_) {
        const int bit = f == "equivocation" ? 1 : f == "missed" ? 2 : f == "unanswered" ? 4 : 0;
        if (bit == 0) {
          return fail("--faults: equivocation, missed or unanswered, not " + f);
        }
        t.faults |= static_cast<uint8_t>(bit);
      }
    }
    auto params = paramsIn<prog::bond::Params>(config, prog::BuiltIn::BOND);
    if (!params) {
      return fail(params.error().message);
    }
    t.proverShare = proverShare_;
    t.payTo = payTo_;
    t.releaseDelaySlots = slotsOf(
        releaseDelaySeconds_ != 0 ? releaseDelaySeconds_ : params.value().releaseDelayMinSeconds, config.slotDuration);
    t.rentPeriods = rentPeriods_;
    t.checkWindowSlots = slotsOf(checkWindowSeconds_ != 0 ? checkWindowSeconds_ : params.value().checkWindowMinSeconds,
                                 config.slotDuration);
    if (seriesTerms.value().vault != 0) {
      // Its series' vault, made before it; it counts timely challenges by period for the vault (PG047).
      t.vault = seriesTerms.value().vault;
      prog::Network net;
      net.slotDuration = config.slotDuration;
      if (const std::string* cp = config.programs.paramsOf(prog::BuiltIn::CHALLENGE)) {
        net.params[prog::BuiltIn::CHALLENGE] = *cp;
      }
      const auto needed = prog::bond::timelyPeriodsNeeded(seriesTerms.value(), t.checkWindowSlots, net);
      if (!needed || *needed > prog::bond::Timely::MAX_PERIODS) {
        return fail("series " + std::to_string(series_) + ": its periods are too short for its windows");
      }
      t.timelyPeriods = static_cast<uint32_t>(*needed);
    }
    op::ProgramAccountSpec spec;
    spec.id = bondId.value();
    spec.program = prog::BuiltIn::BOND;
    spec.terms = t.encode();
    spec.capacity = prog::bond::capacityNeeded(t);
    spec.held = pp::ledger::token_amounts::nativeOnly(stake_);
    uint64_t rent = amount_;
    if (rent == 0) {
      // Its rent comes from what it holds above its stake: run out, and it ends into the recycle account (PG029).
      auto period = rentOf(config, spec);
      if (!period) {
        return fail(period.error().message);
      }
      rent = 4 * period.value();
    }
    spec.amounts = pp::ledger::token_amounts::nativeOnly(stake_ + rent);
    create(spec);
  } else if (&send == &bondRelease_) {
    call(bond_, prog::BuiltIn::BOND, prog::bond::M_RELEASE, "", 0, {});
  } else if (&send == &bondSlash_) {
    prog::bond::Slash s;
    if (!equivocation_.empty()) {
      auto first = readStatement(equivocation_[0]);
      auto second = readStatement(equivocation_[1]);
      if (!first || !second) {
        return fail(!first ? first.error().message : second.error().message);
      }
      s.fault = prog::bond::Fault::Equivocation;
      s.first = first.value();
      s.second = second.value();
    } else if (!debitedSlash_.empty()) {
      // Two statements naming one owned leaf, the later with the lower debited (PG033).
      auto first = readStatement(debitedSlash_[0]);
      auto second = readStatement(debitedSlash_[1]);
      if (!first || !second) {
        return fail(!first ? first.error().message : second.error().message);
      }
      if (names_.size() != 2) {
        return fail("--debited needs --names twice: what each statement names");
      }
      auto a = namedArg(names_[0]);
      auto b = namedArg(names_[1]);
      if (!a || !b) {
        return fail(!a ? a.error().message : b.error().message);
      }
      s.fault = prog::bond::Fault::Equivocation;
      s.form = prog::bond::Equivocation::Debited;
      s.first = first.value();
      s.firstNames = a.value();
      s.second = second.value();
      s.secondNames = b.value();
      if (!linkState_.empty()) {
        auto state = hexArg(linkState_, 32, "--link-state");
        auto ids = idsArg(linkIds_);
        if (!state || !ids) {
          return fail(!state ? state.error().message : ids.error().message);
        }
        s.link = prog::bond::Link{state.value(), ids.value()};
      }
    } else if (!sumRuleLeaf_.empty() || !chainLeaves_.empty()) {
      // Owned leaves opened, each with its period's tree (PG039).
      const std::vector<std::string> files =
          sumRuleLeaf_.empty() ? chainLeaves_ : std::vector<std::string>{sumRuleLeaf_};
      if (treeFiles_.size() != files.size() || periods_.size() != files.size()) {
        return fail("give a --tree and a --period for each leaf");
      }
      std::vector<prog::bond::OpenedLeaf> opened;
      std::optional<OwnedLeafFile> firstFile;
      for (size_t i = 0; i < files.size(); ++i) {
        auto file = OwnedLeafFile::read(files[i]);
        if (!file) {
          return fail(file.error().message);
        }
        auto tree = readTree(treeFiles_[i]);
        if (!tree) {
          return fail(tree.error().message);
        }
        auto leaf = file.value().opened(tree.value(), periods_[i]);
        if (!leaf) {
          return fail(files[i] + ": " + leaf.error().message);
        }
        opened.push_back(leaf.value());
        if (i == 0) {
          firstFile = file.value();
        }
      }
      s.fault = prog::bond::Fault::Equivocation;
      s.leaf = opened[0];
      if (sumRuleLeaf_.empty()) {
        if (firstFile->state.empty()) {
          return fail(chainLeaves_[0] + ": the first leaf's file needs its chain state to link the two");
        }
        s.form = prog::bond::Equivocation::Chain;
        s.laterLeaf = opened[1];
        s.link = prog::bond::Link{firstFile->state, firstFile->ids};
      } else {
        s.form = prog::bond::Equivocation::SumRule;
      }
    } else if (missed_) {
      s.fault = prog::bond::Fault::Missed;
    } else if (unanswered_ != 0) {
      s.fault = prog::bond::Fault::Unanswered;
      s.challenge = unanswered_;
    } else {
      return fail(
          "give the fault: --equivocation A B, --debited A B, --sum-rule LEAF, --chain A B, --missed or "
          "--unanswered CHALLENGE");
    }
    call(bond_, prog::BuiltIn::BOND, prog::bond::M_SLASH, s.encode(), 0, {});
  } else if (&send == &bondSettle_) {
    auto account = readProgramAccount(client, bond_);
    if (!account) {
      return fail(account.error().message);
    }
    auto t = termsOf<prog::bond::Terms>(account.value(), prog::BuiltIn::BOND, "bond");
    if (!t) {
      return fail(t.error().message);
    }
    prog::bond::Settlement s;
    // The distributions it makes: one, or one per non-empty shard node of the tree given.
    std::vector<uint64_t> ids;
    if (t.value().payTo == 0) {
      if (!treeFile_.empty()) {
        auto tree = readTree(treeFile_);
        if (!tree) {
          return fail(tree.error().message);
        }
        auto dp = paramsIn<prog::distribution::Params>(config, prog::BuiltIn::DISTRIBUTION);
        if (!dp) {
          return fail(dp.error().message);
        }
        const uint8_t shardDepth = dp.value().shardDepth();
        const prog::Tree& tr = tree.value();
        s.shards = shardNodes(tr, shardDepth);
        for (const auto& node : s.shards) {
          if (node.sum != 0) {
            ids.push_back(randomUserId());
          }
        }
      }
      if (ids.empty()) {
        ids.push_back(randomUserId());
      }
    }
    call(bond_, prog::BuiltIn::BOND, prog::bond::M_SETTLE, s.encode(), 0, ids);
    for (uint64_t id : ids) {
      std::cout << "Distribution account, if one is made: " << id << "\n";
    }
  } else if (&send == &challengeOpen_ && vaultDepositNumber_ >= 0) {
    // A deposit of the bond's vault is in its payee's leaf (PG039, PG047): the payee and the nonce
    // that open its reference, and the payee's consent.
    auto bondAccount = readProgramAccount(client, bond_);
    if (!bondAccount) {
      return fail(bondAccount.error().message);
    }
    auto bt = termsOf<prog::bond::Terms>(bondAccount.value(), prog::BuiltIn::BOND, "bond");
    if (!bt || bt.value().vault == 0) {
      return fail(!bt ? bt.error().message : "the bond has no vault");
    }
    auto id = accountIdArg(payeeFor_, "--for");
    auto nonce = hexArg(refNonce_, 32, "--ref-nonce");
    auto consentBytes = readHexFile(consentFile_);
    if (!id || !nonce || !consentBytes) {
      return fail(!id ? id.error().message : (!nonce ? nonce.error().message : consentBytes.error().message));
    }
    auto consent = prog::owned::Consent::decode(consentBytes.value());
    if (!consent) {
      return fail(consentFile_ + ": " + consent.error().message);
    }
    prog::challenge::Opening o;
    o.kind = prog::challenge::Kind::Deposit;
    o.amount = holdsAmount_;
    prog::challenge::Opening::DepositCredit d;
    d.vault = bt.value().vault;
    d.number = static_cast<uint64_t>(vaultDepositNumber_);
    d.accountId = id.value();
    d.refNonce = nonce.value();
    d.consent = consent.value();
    o.deposit = d;
    if (o.amount == 0) {
      return fail("--amount: what the payee's leaf lists at least, at most what the deposit has left");
    }
    if (deposit_ == 0) {
      return fail("--deposit: what the challenge pays in, its deposit and its rent");
    }
    call(bond_, prog::BuiltIn::BOND, prog::bond::M_CHALLENGE, o.encode(), deposit_, {newId});
    std::cout << "Challenge account " << newId << ", deposit " << deposit_ << "\n";
  } else if (&send == &challengeOpen_) {
    prog::challenge::Opening o;
    if (!statementFile_.empty()) {
      auto statement = readStatement(statementFile_);
      if (!statement) {
        return fail(statement.error().message);
      }
      o.statement = statement.value();
    } else if (!credited_ || payerLeaf_.empty()) {
      return fail("give --statement (for a credit applied by a leaf, --payer-leaf instead)");
    }
    if (credited_) {
      // A credit is in the payee's leaf (PG039): the payer's say, the purpose opened, the payee's consent.
      if (payerSay_.empty() || purposeFile_.empty() || consentFile_.empty()) {
        return fail("--credited needs --payer-say, --purpose and --consent");
      }
      auto say = readOwnerSay(payerSay_);
      auto purposeBytes = readHexFile(purposeFile_);
      auto consentBytes = readHexFile(consentFile_);
      if (!say || !purposeBytes || !consentBytes) {
        return fail(!say ? say.error().message
                         : (!purposeBytes ? purposeBytes.error().message : consentBytes.error().message));
      }
      auto purpose = prog::owned::PurposeOpening::decode(purposeBytes.value());
      auto consent = prog::owned::Consent::decode(consentBytes.value());
      if (!purpose || !consent) {
        return fail(!purpose ? purposeFile_ + ": " + purpose.error().message
                             : consentFile_ + ": " + consent.error().message);
      }
      o.kind = prog::challenge::Kind::Credited;
      o.key = say.value().authorization.key;
      o.lastAuth = say.value().authorization.id();
      prog::challenge::Opening::Credit c;
      c.payer = say.value();
      c.purpose = purpose.value();
      c.consent = consent.value();
      if (!payerLeaf_.empty()) {
        auto file = OwnedLeafFile::read(payerLeaf_);
        auto tree = readTree(treeFile_);
        if (!file || !tree || period_ < 0) {
          return fail(!file ? file.error().message
                            : (!tree ? tree.error().message : "--payer-leaf needs --tree and --period"));
        }
        auto leaf = file.value().opened(tree.value(), static_cast<uint64_t>(period_));
        if (!leaf) {
          return fail(payerLeaf_ + ": " + leaf.error().message);
        }
        c.byLeaf = true;
        c.period = leaf.value().period;
        c.creditedBefore = leaf.value().creditedBefore;
        c.credits = leaf.value().credits;
        c.content = leaf.value().content;
        c.path = leaf.value().path;
        o.amount = leaf.value().amount;
        o.debited = leaf.value().debited;
      } else {
        // The debit statement names the payer's leaf: its amount, debited and the service's 32 bytes.
        auto other = hexArg(holdsOther_.empty() ? std::string(64, '0') : holdsOther_, 32, "--other");
        if (!other) {
          return fail(other.error().message);
        }
        o.amount = holdsAmount_;
        o.debited = holdsDebited_;
        o.other = other.value();
      }
      o.credit = c;
    } else if (!holdsKey_.empty()) {
      auto key = hexArg(holdsKey_, 0, "--holds");
      auto other = hexArg(holdsOther_.empty() ? std::string(64, '0') : holdsOther_, 32, "--other");
      auto lastAuth = hexArg(holdsLastAuth_.empty() ? std::string(64, '0') : holdsLastAuth_, 32, "--last-auth");
      if (!key || !other || !lastAuth) {
        return fail(!key ? key.error().message : (!other ? other.error().message : lastAuth.error().message));
      }
      o.kind = prog::challenge::Kind::Holds;
      o.key = key.value();
      o.amount = holdsAmount_;
      o.debited = holdsDebited_;
      o.lastAuth = lastAuth.value();
      o.other = other.value();
      if (targetPeriod_ >= 0) {
        // Held to the leaf in a later period (PG036): its chain state in the statement's and its ids.
        auto state = hexArg(state_, 32, "--state");
        auto ids = idsArg(ids_);
        if (!state || !ids) {
          return fail(!state ? state.error().message : ids.error().message);
        }
        o.target = prog::challenge::Opening::Target{static_cast<uint64_t>(targetPeriod_), state.value(), ids.value()};
      }
    }
    uint64_t deposit = deposit_;
    if (deposit == 0) {
      // The least: the network's deposit and the challenge's rent for every renewal its window meets.
      auto cp = paramsIn<prog::challenge::Params>(config, prog::BuiltIn::CHALLENGE);
      if (!cp) {
        return fail(cp.error().message);
      }
      op::ProgramAccountSpec like;
      like.program = prog::BuiltIn::CHALLENGE;
      prog::challenge::Terms probe;
      probe.opening = o;
      probe.commitment.root = std::string(32, '\0');
      probe.before = probe.commitment;
      like.terms = probe.encode();
      like.capacity = prog::challenge::capacityNeeded();
      auto rent = rentOf(config, like);
      if (!rent) {
        return fail(rent.error().message);
      }
      const uint64_t renewal = std::max<uint64_t>(config.checkpoint.minAgeSeconds, 1);
      deposit = cp.value().minDeposit + rent.value() * ((cp.value().answerWindowSeconds + renewal - 1) / renewal + 1);
    }
    call(bond_, prog::BuiltIn::BOND, prog::bond::M_CHALLENGE, o.encode(), deposit, {newId});
    std::cout << "Challenge account " << newId << ", deposit " << deposit << "\n";
  } else if (&send == &challengeAnswer_) {
    auto account = readProgramAccount(client, challenge_);
    if (!account) {
      return fail(account.error().message);
    }
    auto t = termsOf<prog::challenge::Terms>(account.value(), prog::BuiltIn::CHALLENGE, "challenge");
    if (!t) {
      return fail(t.error().message);
    }
    const prog::challenge::Opening& o = t.value().opening;
    prog::challenge::Answer a;
    std::optional<prog::challenge::OwnerProof> say;
    if (!ownerSay_.empty()) {
      auto read = readOwnerSay(ownerSay_);
      if (!read) {
        return fail(read.error().message);
      }
      say = read.value();
    }
    if (!ownedFile_.empty()) {
      // An owned leaf, opened, in the challenged commitment (PG033, PG039).
      auto file = OwnedLeafFile::read(ownedFile_);
      auto tree = treeFile_.empty() ? pp::Roe<prog::Tree>(pp::Error("--owned needs --tree, the commitment's"))
                                    : readTree(treeFile_);
      if (!file || !tree) {
        return fail(!file ? file.error().message : tree.error().message);
      }
      auto leaf = file.value().opened(tree.value(), t.value().commitment.period);
      if (!leaf) {
        return fail(ownedFile_ + ": " + leaf.error().message);
      }
      const prog::bond::OpenedLeaf& l = leaf.value();
      a.amount = l.amount;
      a.debited = l.debited;
      a.lastAuth = l.lastAuth;
      a.creditedBefore = l.creditedBefore;
      a.content = l.content;
      a.path = l.path;
      if (o.kind == prog::challenge::Kind::Credited || o.kind == prog::challenge::Kind::Deposit) {
        // The credit in the payee's list: its id is the payer's authorization's, or the deposit's.
        const std::string id = o.deposit ? prog::owned::depositCreditId(o.deposit->vault, o.deposit->number)
                                         : prog::owned::authCreditId(o.lastAuth);
        auto credits = file.value().creditTree();
        if (!credits) {
          return fail(credits.error().message);
        }
        const auto at = indexOf(credits.value(), id);
        if (!at) {
          return fail(ownedFile_ + ": its credits do not list " + utl::hexEncode(id) + ": the challenge stands");
        }
        a.form = prog::challenge::Answer::Form::Credited;
        a.salt = file.value().salt;
        a.creditAmount = credits.value().leaves()[*at].amount;
        a.creditPath = credits.value().path(*at);
      } else {
        a.form = prog::challenge::Answer::Form::Owned;
        a.credits = l.credits;
        a.owner = say;
      }
    } else if (!laterFile_.empty()) {
      auto later = readStatement(laterFile_);
      auto other = hexArg(holdsOther_.empty() ? std::string(64, '0') : holdsOther_, 32, "--other");
      auto lastAuth = hexArg(holdsLastAuth_.empty() ? std::string(64, '0') : holdsLastAuth_, 32, "--last-auth");
      if (!later || !other || !lastAuth) {
        return fail(!later ? later.error().message : (!other ? other.error().message : lastAuth.error().message));
      }
      a.form = prog::challenge::Answer::Form::Later;
      a.later = later.value();
      a.laterKey = o.key;
      if (!holdsKey_.empty()) {
        auto key = hexArg(holdsKey_, 0, "--later-key");
        if (!key) {
          return fail(key.error().message);
        }
        a.laterKey = key.value();
      }
      a.laterAmount = holdsAmount_;
      a.laterDebited = holdsDebited_;
      a.laterLastAuth = lastAuth.value();
      a.laterOther = other.value();
      a.owner = say;
    } else {
      if (treeFile_.empty()) {
        return fail("give --tree (the challenged commitment's) or --later");
      }
      auto tree = readTree(treeFile_);
      if (!tree) {
        return fail(tree.error().message);
      }
      const std::string key = o.kind == prog::challenge::Kind::Included
                                  ? prog::Leaf::statementKey(o.statement.domain, o.statement.sequence)
                                  : o.key;
      const auto index = indexOf(tree.value(), key);
      if (!index) {
        return fail("the tree has no such leaf: the challenge stands");
      }
      const prog::Leaf& leaf = tree.value().leaves()[*index];
      a.form = prog::challenge::Answer::Form::Path;
      a.contentHash = leaf.contentHash;
      a.amount = leaf.amount;
      a.path = tree.value().path(*index);
    }
    call(challenge_, prog::BuiltIn::CHALLENGE, prog::challenge::M_ANSWER, a.encode(), 0, {});
  } else if (&send == &distributionCreate_) {
    auto tree = readTree(treeFile_);
    if (!tree) {
      return fail(tree.error().message);
    }
    prog::distribution::Terms t;
    t.root = tree.value().root().hash;
    t.total = tree.value().root().sum;
    t.depth = tree.value().depth();
    t.pot = pot_;
    op::ProgramAccountSpec spec;
    spec.id = newId;
    spec.program = prog::BuiltIn::DISTRIBUTION;
    spec.terms = t.encode();
    spec.capacity = t.capacityNeeded();
    spec.held = pp::ledger::token_amounts::nativeOnly(pot_);
    uint64_t rent = amount_;
    if (rent == 0) {
      auto period = rentOf(config, spec);
      if (!period) {
        return fail(period.error().message);
      }
      rent = 4 * period.value();
    }
    spec.amounts = pp::ledger::token_amounts::nativeOnly(pot_ + rent);
    create(spec);
  } else if (&send == &claim_) {
    auto tree = readTree(treeFile_);
    auto salt = hexArg(salt_, 32, "--salt");
    if (!tree || !salt) {
      return fail(!tree ? tree.error().message : salt.error().message);
    }
    prog::distribution::Claim c;
    c.salt = salt.value();
    std::string publicKey;
    std::string claimSecret;
    if (keyIndex_ >= 0) {
      const auto& keys = signer.value().wallet.publicKeys;
      if (static_cast<size_t>(keyIndex_) >= keys.size()) {
        return fail("account " + std::to_string(send.from) + " has " + std::to_string(keys.size()) + " key(s)");
      }
      c.form = prog::distribution::ClaimForm::Account;
      c.keyIndex = static_cast<uint32_t>(keyIndex_);
      publicKey = keys[c.keyIndex];
    } else if (!claimKey_.empty()) {
      auto secret = utl::readPrivateKey(claimKey_, "");
      if (!secret) {
        return fail("--claim-key: " + secret.error().message);
      }
      // Its public key: --claim-pub, or the .pub beside a .key file (keygen writes both).
      std::string pubArg = claimPub_;
      if (pubArg.empty() && claimKey_.size() > 4 && claimKey_.substr(claimKey_.size() - 4) == ".key") {
        pubArg = claimKey_.substr(0, claimKey_.size() - 4) + ".pub";
      }
      auto pub = publicKeyArg(pubArg, "--claim-pub");
      if (!pub) {
        return fail(pub.error().message);
      }
      c.form = prog::distribution::ClaimForm::Key;
      publicKey = pub.value();
      claimSecret = secret.value();
      c.publicKey = publicKey;
      c.destination = to_ != 0 ? to_ : send.from;
    } else {
      return fail("give --key-index N (one of the signer's keys) or --claim-key FILE");
    }
    if (!holdPayee_.empty()) {
      auto payee = hexArg(holdPayee_, 32, "--hold-payee");
      if (!payee) {
        return fail(payee.error().message);
      }
      c.kind = prog::Leaf::KIND_HOLD;
      c.payeeId = payee.value();
      c.expirySlot = holdExpiry_;
    }
    const std::string claimant = utl::accountIdOf(publicKey);
    const auto index = indexOf(tree.value(), c.kind == prog::Leaf::KIND_HOLD
                                                 ? prog::Leaf::holdKey(c.salt, claimant, c.payeeId, c.expirySlot)
                                                 : prog::Leaf::claimKey(c.salt, claimant));
    if (!index) {
      return fail("the tree has no leaf for that key and salt");
    }
    const prog::Leaf& leaf = tree.value().leaves()[*index];
    c.contentHash = leaf.contentHash;
    c.amount = leaf.amount;
    c.path = tree.value().path(*index);
    if (c.form == prog::distribution::ClaimForm::Key) {
      auto sig = utl::mlDsaSign(claimSecret, prog::distribution::Claim::signedBytes(config.networkId, distribution_,
                                                                                    c.path.index, c.destination));
      if (!sig) {
        return fail(sig.error().message);
      }
      if (!utl::mlDsaVerify(
              publicKey,
              prog::distribution::Claim::signedBytes(config.networkId, distribution_, c.path.index, c.destination),
              sig.value())) {
        return fail("--claim-key and --claim-pub are not one key pair");
      }
      c.signature = std::string(1, static_cast<char>(prog::Statement::ALG_ML_DSA_65)) + sig.value();
    }
    call(distribution_, prog::BuiltIn::DISTRIBUTION, prog::distribution::M_CLAIM, c.encode(), 0, {});
  } else if (&send == &vaultCreate_) {
    // After its series, which names it and a bond; before that bond, which stakes last (PG047).
    auto seriesAccount = readProgramAccount(client, series_);
    if (!seriesAccount) {
      return fail(seriesAccount.error().message + ": make the series first, naming the vault and its bond");
    }
    auto seriesTerms = termsOf<prog::series::Terms>(seriesAccount.value(), prog::BuiltIn::SERIES, "series");
    if (!seriesTerms) {
      return fail("series " + std::to_string(series_) + ": " + seriesTerms.error().message);
    }
    const prog::series::Terms& st = seriesTerms.value();
    if (st.vault == 0 || st.bond == 0 || st.owner != send.from) {
      return fail("series " + std::to_string(series_) + " is not --from's with a vault and a bond");
    }
    if (newId_ != 0 && newId_ != st.vault) {
      return fail("series " + std::to_string(series_) + " names vault " + std::to_string(st.vault));
    }
    auto params = paramsIn<prog::vault::Params>(config, prog::BuiltIn::VAULT);
    if (!params) {
      return fail(params.error().message);
    }
    prog::vault::Terms t;
    t.owner = send.from;
    t.series = series_;
    t.bond = st.bond;
    t.seriesTerms = prog::series::termsHash(seriesAccount.value().program.terms);
    t.depositsKept = depositsKept_;
    t.payoutsKept = payoutsKept_;
    t.minDeposit = minDeposit_ != 0 ? minDeposit_ : params.value().minDeposit;
    op::ProgramAccountSpec spec;
    spec.id = st.vault;
    spec.program = prog::BuiltIn::VAULT;
    spec.terms = t.encode();
    spec.capacity = prog::vault::capacityNeeded(t);
    uint64_t rent = amount_;
    if (rent == 0) {
      auto period = rentOf(config, spec);
      if (!period) {
        return fail(period.error().message);
      }
      rent = 4 * period.value();
    }
    spec.amounts = pp::ledger::token_amounts::nativeOnly(rent);
    create(spec);
  } else if (&send == &vaultDeposit_) {
    auto reference = referenceArg(reference_, payeeFor_, refNonce_);
    if (!reference) {
      return fail(reference.error().message);
    }
    prog::vault::DepositArgs a;
    a.reference = reference.value();
    call(vault_, prog::BuiltIn::VAULT, prog::vault::M_DEPOSIT, a.encode(), amount_, {});
  } else if (&send == &vaultWithdraw_) {
    auto say = readOwnerSay(ownerSay_);
    if (!say) {
      return fail(say.error().message);
    }
    prog::vault::WithdrawArgs a;
    a.owner = say.value();
    a.amount = amount_;
    a.destination = to_;
    if (a.owner.authorization.purpose != prog::vault::payoutPurpose(vault_, amount_, to_)) {
      return fail(ownerSay_ + ": its authorization is not for this payout (owner authorize --payout " +
                  std::to_string(vault_) + "," + std::to_string(amount_) + "," + std::to_string(to_) + ")");
    }
    if (!statementFile_.empty()) {
      auto statement = readStatement(statementFile_);
      auto other = hexArg(holdsOther_.empty() ? std::string(64, '0') : holdsOther_, 32, "--other");
      if (!statement || !other) {
        return fail(!statement ? statement.error().message : other.error().message);
      }
      a.proof = prog::vault::WithdrawArgs::Proof::Statement;
      a.statement = statement.value();
      a.leafAmount = holdsAmount_;
      a.other = other.value();
    } else if (!ownedFile_.empty()) {
      auto file = OwnedLeafFile::read(ownedFile_);
      auto tree = readTree(treeFile_);
      if (!file || !tree || period_ < 0) {
        return fail(!file ? file.error().message
                          : (!tree ? tree.error().message : "--owned needs --tree and --period"));
      }
      auto leaf = file.value().opened(tree.value(), static_cast<uint64_t>(period_));
      if (!leaf) {
        return fail(ownedFile_ + ": " + leaf.error().message);
      }
      a.proof = prog::vault::WithdrawArgs::Proof::Leaf;
      a.period = leaf.value().period;
      a.leafAmount = leaf.value().amount;
      a.creditedBefore = leaf.value().creditedBefore;
      a.credits = leaf.value().credits;
      a.content = leaf.value().content;
      a.path = leaf.value().path;
    } else {
      return fail("give the proof the leaf was lowered: --statement, or --owned with --tree and --period");
    }
    call(vault_, prog::BuiltIn::VAULT, prog::vault::M_WITHDRAW, a.encode(), 0, {});
  } else if (&send == &vaultReturn_) {
    prog::vault::ReturnArgs a{depositNumber_, 0};
    if (returnKeep_) {
      a.keep = *returnKeep_;
    } else if (!returnAmount_) {
      return fail("name what stays (--keep) or what goes back (--amount)");
    } else {
      auto account = readProgramAccount(client, vault_);
      if (!account) {
        return fail(account.error().message);
      }
      auto t = termsOf<prog::vault::Terms>(account.value(), prog::BuiltIn::VAULT, "vault");
      auto st = prog::vault::State::read(account.value().program);
      if (!t || !st) {
        return fail(!t ? t.error().message : st.error().message);
      }
      auto deposit = prog::vault::depositAt(account.value().program, t.value(), st.value(), depositNumber_);
      if (!deposit) {
        return fail(deposit.error().message);
      }
      const uint64_t open = deposit.value().left - deposit.value().returning;
      if (*returnAmount_ == 0 || *returnAmount_ > open) {
        return fail("deposit " + std::to_string(depositNumber_) + " has " + std::to_string(open) + " not returned");
      }
      a.keep = open - *returnAmount_;
    }
    call(vault_, prog::BuiltIn::VAULT, prog::vault::M_RETURN, a.encode(), 0, {});
  } else if (&send == &vaultPay_) {
    call(vault_, prog::BuiltIn::VAULT, prog::vault::M_PAY, prog::vault::PayArgs{payoutNumber_}.encode(), 0, {});
  } else if (&send == &vaultRedirect_) {
    auto say = readOwnerSay(ownerSay_);
    auto pair = keyPairArg(redirectKey_, redirectPub_, "--owner-key");
    auto account = readProgramAccount(client, vault_);
    if (!say || !pair || !account) {
      return fail(!say ? say.error().message : (!pair ? pair.error().message : account.error().message));
    }
    auto t = termsOf<prog::vault::Terms>(account.value(), prog::BuiltIn::VAULT, "vault");
    auto st = prog::vault::State::read(account.value().program);
    if (!t || !st) {
      return fail(!t ? t.error().message : st.error().message);
    }
    auto payout = prog::vault::payoutAt(account.value().program, t.value(), st.value(), payoutNumber_);
    if (!payout) {
      return fail(payout.error().message);
    }
    const prog::Authorization& auth = say.value().authorization;
    prog::vault::RedirectArgs a;
    a.payout = payoutNumber_;
    a.destination = to_;
    a.key = auth.key;
    a.prevDebited = auth.prevDebited;
    a.publicKey = pair.value().publicKey;
    a.salt = say.value().salt;
    a.ids = say.value().ids;
    auto signature = prog::owned::signTyped(
        pair.value().secret,
        prog::vault::redirectBytes(vault_, auth.key, auth.prevDebited, payout.value().destination, to_));
    if (!signature) {
      return fail(signature.error().message);
    }
    a.signature = signature.value();
    call(vault_, prog::BuiltIn::VAULT, prog::vault::M_REDIRECT, a.encode(), 0, {});
  } else if (&send == &vaultRefund_) {
    call(vault_, prog::BuiltIn::VAULT, prog::vault::M_REFUND, prog::vault::RefundArgs{depositNumber_}.encode(), 0, {});
  } else if (&send == &vaultClose_) {
    // As a bond's settlement: one distribution, or one per non-empty shard node of the final tree.
    prog::bond::Settlement s;
    std::vector<uint64_t> ids;
    if (!treeFile_.empty()) {
      auto tree = readTree(treeFile_);
      auto dp = paramsIn<prog::distribution::Params>(config, prog::BuiltIn::DISTRIBUTION);
      if (!tree || !dp) {
        return fail(!tree ? tree.error().message : dp.error().message);
      }
      const uint8_t shardDepth = dp.value().shardDepth();
      s.shards = shardNodes(tree.value(), shardDepth);
      for (const auto& node : s.shards) {
        if (node.sum != 0) {
          ids.push_back(randomUserId());
        }
      }
    }
    if (ids.empty()) {
      ids.push_back(randomUserId());
    }
    call(vault_, prog::BuiltIn::VAULT, prog::vault::M_CLOSE, s.encode(), 0, ids);
    for (uint64_t id : ids) {
      std::cout << "Distribution account, if one is made: " << id << "\n";
    }
  }

  if (!built) {
    return fail(built.error().message);
  }
  op::Operation operation = built.value();
  if (!send.output.empty()) {
    if (auto saved = op::save(operation, send.output); !saved) {
      return fail(saved.error().message);
    }
    std::cout << "Operation written to " << send.output << ": " << operation.signers.minSignatures
              << " signature(s) of account " << send.from << " needed\n";
    return 0;
  }
  auto key = utl::readPrivateKey(send.key, "");
  if (!key) {
    return fail("--key: " + key.error().message);
  }
  if (auto signedBy = op::sign(operation, key.value()); !signedBy) {
    return fail(signedBy.error().message);
  }
  auto record = op::signedRecord(operation);
  if (!record) {
    return fail(record.error().message + " (an account of several keys: write it with -o and sign it with op sign)");
  }
  auto submitted = client.submitTransaction(record.value());
  if (!submitted) {
    return fail(submitted.error().message);
  }
  std::cout << "Sent\n";
  return 0;
}
