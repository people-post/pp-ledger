#include "ClientProgram.h"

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
#include "ledger/program/Program.h"
#include "ledger/program/Series.h"
#include "ledger/program/Statement.h"
#include "ledger/program/Tree.h"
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

namespace {

constexpr const char* kTreeFormat = "pp-ledger-tree";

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

std::string trimmed(std::string text) {
  text.erase(std::remove_if(text.begin(), text.end(), [](unsigned char c) { return std::isspace(c); }), text.end());
  return text.rfind("0x", 0) == 0 ? text.substr(2) : text;
}

pp::Roe<std::string> readText(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return pp::Error("cannot read " + path);
  }
  std::ostringstream text;
  text << in.rdbuf();
  return text.str();
}

pp::Roe<void> writeText(const std::string& path, const std::string& text) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out || !(out << text)) {
    return pp::Error("cannot write " + path);
  }
  return {};
}

/** Bytes given as hex: exactly `size` of them when `size` is not 0. */
pp::Roe<std::string> hexArg(const std::string& arg, size_t size, const std::string& option) {
  const std::string bytes = utl::hexDecode(trimmed(arg));
  if ((bytes.empty() && !arg.empty()) || (size != 0 && bytes.size() != size)) {
    return pp::Error(option + ": not " + (size ? std::to_string(size) + " bytes" : std::string("bytes")) + " in hex");
  }
  return bytes;
}

/** An ML-DSA-65 public key: hex, or a .pub file. */
pp::Roe<std::string> publicKeyArg(const std::string& arg, const std::string& option) {
  std::string text = arg;
  if (auto file = readText(arg)) {
    text = file.value();
  }
  const std::string key = utl::hexDecode(trimmed(text));
  if (key.size() != utl::kMlDsaPublicKeyBytes) {
    return pp::Error(option + " " + arg + ": not an ML-DSA-65 public key (hex or a .pub file)");
  }
  return key;
}

/** A statement file: the carried bytes in hex. */
pp::Roe<prog::Statement> readStatement(const std::string& path) {
  auto text = readText(path);
  if (!text) {
    return text.error();
  }
  auto read = prog::Statement::decode(utl::hexDecode(trimmed(text.value())));
  if (!read) {
    return pp::Error(path + ": not a statement: " + read.error().message);
  }
  return read.value();
}

/** A tree file: its leaves, from which the tree, its root and every path are built again. */
std::string treeJson(const prog::Tree& tree) {
  Object root;
  root.set("format", kTreeFormat);
  root.setJsonUInt("version", 1);
  root.set("root", utl::hexEncode(tree.root().hash));
  root.setJsonUInt("total", tree.root().sum);
  root.setJsonUInt("depth", tree.depth());
  std::vector<Value> leaves;
  for (const auto& leaf : tree.leaves()) {
    auto entry = std::make_shared<Object>();
    entry->set("key", utl::hexEncode(leaf.key));
    entry->set("contentHash", utl::hexEncode(leaf.contentHash));
    entry->setJsonUInt("amount", leaf.amount);
    leaves.emplace_back(std::move(entry));
  }
  root.set("leaves", Object::array(std::move(leaves)));
  return pp::common::io::objectToJsonString(root, 2) + "\n";
}

pp::Roe<prog::Tree> readTree(const std::string& path) {
  auto text = readText(path);
  if (!text) {
    return text.error();
  }
  Object root;
  if (!pp::common::io::objectFromJsonString(root, text.value()) ||
      root.getString("format").value_or("") != kTreeFormat || root.getNonNegInt("version").value_or(0) != 1) {
    return pp::Error(path + ": not a tree file (pp-client program tree writes one)");
  }
  std::vector<prog::Leaf> leaves;
  if (const auto* array = root.getArray("leaves")) {
    for (const auto& value : array->elements) {
      const Object* entry = pp::common::asObject(value);
      if (!entry) {
        return pp::Error(path + ": a leaf is not an object");
      }
      prog::Leaf leaf;
      leaf.key = utl::hexDecode(entry->getString("key").value_or(""));
      leaf.contentHash = utl::hexDecode(entry->getString("contentHash").value_or(""));
      leaf.amount = static_cast<uint64_t>(entry->getNonNegInt("amount").value_or(0));
      leaves.push_back(std::move(leaf));
    }
  }
  auto tree = prog::Tree::build(std::move(leaves));
  if (!tree) {
    return pp::Error(path + ": " + tree.error().message);
  }
  if (utl::hexEncode(tree.value().root().hash) != root.getString("root").value_or("")) {
    return pp::Error(path + ": its leaves do not make the root it names");
  }
  return tree.value();
}

/** The index of the leaf with `key`, or none. */
std::optional<uint64_t> indexOf(const prog::Tree& tree, const std::string& key) {
  const auto& leaves = tree.leaves();
  for (size_t i = 0; i < leaves.size(); ++i) {
    if (leaves[i].key == key) {
      return i;
    }
  }
  return std::nullopt;
}

/** One line of a leaves file: `statement,FILE`, `claim,SALT,ID,AMOUNT[,CONTENT]` or `leaf,KEY,CONTENT,AMOUNT`. */
pp::Roe<prog::Leaf> leafOf(const std::string& line) {
  std::vector<std::string> f;
  std::stringstream in(line);
  for (std::string field; std::getline(in, field, ',');) {
    f.push_back(trimmed(field));
  }
  prog::Leaf leaf;
  if (f.size() == 2 && f[0] == "statement") {
    auto s = readStatement(f[1]);
    if (!s) {
      return s.error();
    }
    leaf = {prog::Leaf::statementKey(s.value().domain, s.value().sequence), s.value().contentHash, 0};
  } else if ((f.size() == 4 || f.size() == 5) && f[0] == "claim") {
    auto salt = hexArg(f[1], 32, "salt");
    if (!salt) {
      return salt.error();
    }
    // The account id: 32 bytes in hex, or a public key (hex or .pub) whose id it is.
    std::string id = utl::hexDecode(f[2]);
    if (id.size() != 32) {
      auto key = publicKeyArg(f[2], "claim");
      if (!key) {
        return key.error();
      }
      id = utl::accountIdOf(key.value());
    }
    auto content = hexArg(f.size() == 5 ? f[4] : std::string(64, '0'), 32, "content hash");
    if (!content) {
      return content.error();
    }
    leaf = {prog::Leaf::claimKey(salt.value(), id), content.value(), std::stoull(f[3])};
  } else if (f.size() == 4 && f[0] == "leaf") {
    auto key = hexArg(f[1], 0, "key");
    auto content = hexArg(f[2], 32, "content hash");
    if (!key || !content) {
      return pp::Error("a leaf line is leaf,KEY_HEX,CONTENT_HEX,AMOUNT");
    }
    leaf = {key.value(), content.value(), std::stoull(f[3])};
  } else {
    return pp::Error("a leaves line is statement,FILE | claim,SALT,ID,AMOUNT[,CONTENT] | leaf,KEY,CONTENT,AMOUNT");
  }
  if (auto ok = leaf.check(); !ok) {
    return pp::Error(ok.error().message);
  }
  return leaf;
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
  program_ = app.add_subcommand("program", "The built-in programs: series, bonds, challenges, distributions");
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
      "Build a tree from a leaves file (statement,FILE | claim,SALT,ID,AMOUNT[,CONTENT] | leaf,KEY,CONTENT,AMOUNT)");
  tree_->add_option("leaves", leavesFile_, "Leaves file, a line each (# comments)")->required();
  tree_->add_option("-o,--output", out_, "Tree file to write")->required();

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
  seriesCreate_.cmd->add_option("--cover-ratio", coverRatio_, "With a bond: a total covers at most this × its stake");
  seriesCreate_.cmd->add_option("--amount", amount_, "Native tokens it starts with: its rent")->required();

  seriesCommit_.cmd = series->add_subcommand("commit", "Commit a period's tree");
  addSendOptions(seriesCommit_, "The series' owner");
  seriesCommit_.cmd->add_option("--series", series_, "The series account")->required();
  seriesCommit_.cmd->add_option("--tree", treeFile_, "The period's tree file")->required();
  seriesCommit_.cmd->add_option("--last-sequence", lastSequence_, "The last statement the period covers")->required();
  seriesCommit_.cmd->add_flag("--final", final_, "The series' last commitment");
  seriesCommit_.cmd->add_option("--pay", pay_, "Paid in: a late commitment's fee (the rest comes back)");

  auto* bond = program_->add_subcommand("bond", "A bond answering for a series");
  bond->require_subcommand(1);
  bondCreate_.cmd = bond->add_subcommand("create", "Make a bond account");
  addSendOptions(bondCreate_, "Its owner");
  bondCreate_.cmd->add_option("--id", newId_, "Its account id (default: a random one)");
  bondCreate_.cmd->add_option("--series", series_, "The series it answers for (make it naming this bond)")->required();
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
  challengeOpen_.cmd = challenge->add_subcommand("open", "Challenge a bond: a statement it signed is not committed");
  addSendOptions(challengeOpen_, "The challenger, who pays the deposit");
  challengeOpen_.cmd->add_option("--bond", bond_, "The bond account")->required();
  challengeOpen_.cmd->add_option("--statement", statementFile_, "The statement file")->required();
  challengeOpen_.cmd->add_option("--holds", holdsKey_, "Claim the leaf (key in hex) holds --amount, as it names");
  challengeOpen_.cmd->add_option("--amount", holdsAmount_, "With --holds: the amount the statement names");
  challengeOpen_.cmd->add_option("--debited", holdsDebited_, "With --holds: the debited the statement names");
  challengeOpen_.cmd->add_option("--last-auth", holdsLastAuth_, "With --holds: the authorization id it names (hex)");
  challengeOpen_.cmd->add_option("--other", holdsOther_, "With --holds: the service's 32 bytes it names (hex)");
  challengeOpen_.cmd->add_option("--deposit", deposit_, "Paid in (default: the least, with its rent)");
  challengeOpen_.cmd->add_option("--id", newId_, "The challenge's account id (default: a random one)");

  challengeAnswer_.cmd = challenge->add_subcommand("answer", "Answer a challenge with a path, or a later statement");
  addSendOptions(challengeAnswer_, "Whoever answers: gets the deposit");
  challengeAnswer_.cmd->add_option("--challenge", challenge_, "The challenge account")->required();
  challengeAnswer_.cmd->add_option("--tree", treeFile_, "The challenged commitment's tree");
  challengeAnswer_.cmd->add_option("--later", laterFile_, "Or: a later statement naming the leaf (with --amount)");
  challengeAnswer_.cmd->add_option("--amount", holdsAmount_, "With --later: the amount it names");
  challengeAnswer_.cmd->add_option("--debited", holdsDebited_, "With --later: the debited it names");
  challengeAnswer_.cmd->add_option("--last-auth", holdsLastAuth_, "With --later: the authorization id it names (hex)");
  challengeAnswer_.cmd->add_option("--other", holdsOther_, "With --later: the 32 bytes it names (hex)");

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
  return !statement_->parsed() && !tree_->parsed();
}

const ProgramCommands::Send* ProgramCommands::parsedSend() const {
  for (const Send* send : {&seriesCreate_, &seriesCommit_, &bondCreate_, &bondRelease_, &bondSlash_, &bondSettle_,
                           &challengeOpen_, &challengeAnswer_, &distributionCreate_, &claim_}) {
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
              << a.program.held << "\n"
              << "  If it ends, its balances go to: " << a.program.onEnd << "\n"
              << "  Capacity: " << a.program.capacity << " bytes, " << a.program.stateBytes() << " used\n";
    if (!a.program.pledges.empty()) {
      std::cout << "  Pledged to it: " << a.program.pledges.size() << " account(s)\n";
    }
    if (program) {
      std::cout << "Terms:\n";
      printLines(program->describeTerms(a.program.terms));
      std::cout << "State:\n";
      printLines(program->describeState(a.program));
    }
    return 0;
  }

  const Send* send = parsedSend();
  if (!send) {
    return fail("no program command");
  }
  return runSend(*send, *client);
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
    built = op::programCall(common, account, program, method, args, value, newIds, send.fee);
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
    t.coverRatio = coverRatio_;
    op::ProgramAccountSpec spec;
    spec.id = newId;
    spec.program = prog::BuiltIn::SERIES;
    spec.terms = t.encode();
    spec.capacity = t.capacityNeeded(config.programs.maxPledges);
    spec.amount = amount_;
    create(spec);
  } else if (&send == &seriesCommit_) {
    auto tree = readTree(treeFile_);
    if (!tree) {
      return fail(tree.error().message);
    }
    prog::series::Commit c;
    c.root = tree.value().root().hash;
    c.total = tree.value().root().sum;
    c.depth = tree.value().depth();
    c.lastSequence = lastSequence_;
    c.final = final_;
    call(series_, prog::BuiltIn::SERIES, prog::series::M_COMMIT, c.encode(), pay_, {});
  } else if (&send == &bondCreate_) {
    prog::bond::Terms t;
    t.owner = send.from;
    t.series = series_;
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
    op::ProgramAccountSpec spec;
    spec.id = newId;
    spec.program = prog::BuiltIn::BOND;
    spec.terms = t.encode();
    spec.capacity = prog::bond::capacityNeeded();
    spec.held = stake_;
    uint64_t rent = amount_;
    if (rent == 0) {
      // Its rent comes from what it holds above its stake: run out, and it ends into the recycle account (PG029).
      auto period = rentOf(config, spec);
      if (!period) {
        return fail(period.error().message);
      }
      rent = 4 * period.value();
    }
    spec.amount = stake_ + rent;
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
    } else if (missed_) {
      s.fault = prog::bond::Fault::Missed;
    } else if (unanswered_ != 0) {
      s.fault = prog::bond::Fault::Unanswered;
      s.challenge = unanswered_;
    } else {
      return fail("give the fault: --equivocation A B, --missed or --unanswered CHALLENGE");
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
        if (tr.depth() > shardDepth) {
          s.shards = tr.level(tr.depth() - shardDepth);
        }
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
  } else if (&send == &challengeOpen_) {
    auto statement = readStatement(statementFile_);
    if (!statement) {
      return fail(statement.error().message);
    }
    prog::challenge::Opening o;
    o.statement = statement.value();
    if (!holdsKey_.empty()) {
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
    if (!laterFile_.empty()) {
      auto later = readStatement(laterFile_);
      auto other = hexArg(holdsOther_.empty() ? std::string(64, '0') : holdsOther_, 32, "--other");
      auto lastAuth = hexArg(holdsLastAuth_.empty() ? std::string(64, '0') : holdsLastAuth_, 32, "--last-auth");
      if (!later || !other || !lastAuth) {
        return fail(!later ? later.error().message : (!other ? other.error().message : lastAuth.error().message));
      }
      a.form = prog::challenge::Answer::Form::Later;
      a.later = later.value();
      a.laterKey = o.key;
      a.laterAmount = holdsAmount_;
      a.laterDebited = holdsDebited_;
      a.laterLastAuth = lastAuth.value();
      a.laterOther = other.value();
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
    spec.held = pot_;
    uint64_t rent = amount_;
    if (rent == 0) {
      auto period = rentOf(config, spec);
      if (!period) {
        return fail(period.error().message);
      }
      rent = 4 * period.value();
    }
    spec.amount = pot_ + rent;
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
