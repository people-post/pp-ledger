#include "ClientOp.h"

#include "ledger/ledger/ProgramAccount.h"
#include "ClientCards.h"

#include "ledger/client/AccountAttachment.h"
#include "ledger/ledger/AccountIds.h"
#include "ledger/client/Client.h"
#include "ledger/chain/Domains.h"
#include "ledger/operation/Operation.h"
#include "ledger/program/Program.h"
#include "ledger/chain/AccountBuffer.h"
#include "ledger/chain/AuthorityTrail.h"
#include "ledger/chain/ClientVerify.h"
#include "ledger/chain/ConfigPolicy.h"
#include "ledger/common/Crypto.h"
#include "ledger/common/Utilities.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <fstream>
#include <iostream>
#include <sstream>

namespace op = pp::ledger::operation;

namespace {

int64_t nowSeconds() {
  return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

int fail(const std::string& message) {
  std::cerr << "Error: " << message << "\n";
  return 1;
}

/**
 * The genesis meta a config update starts from, read under a tip checked from block 0 (`genesisHash`), never on
 * the node's word: the config in force, the admin keys and the authority from the authority trail; the genesis
 * account's balances from its proof under the tip; its attachment as the node has it, held to the proof's hash. A
 * node that served anything else would have the admin keys sign a change they did not ask for.
 */
pp::Roe<pp::ledger::GenesisAccountMeta> checkedConfigBase(pp::ledger::Client& client, const std::string& genesisHash) {
  namespace verify = pp::ledger::verify;
  using pp::ledger::AccountIds;
  auto genesis = client.fetchBlock(0);
  if (!genesis) {
    return pp::Error("block 0: " + genesis.error().message);
  }
  auto state = client.fetchBeaconState();
  if (!state) {
    return pp::Error("the node's status: " + state.error().message);
  }
  if (!state.value().signedTip) {
    return pp::Error("the node shows no signed tip");
  }
  const auto tip = *state.value().signedTip;
  auto proof = client.fetchAccountProof(AccountIds::ID_GENESIS);
  if (!proof) {
    return pp::Error("the genesis account's proof: " + proof.error().message);
  }
  if (proof.value().blockId > tip.height) {
    return pp::Error("the genesis account's proof is above the signed tip: ask again");
  }
  // A node's proof is of its tip state; one far below the tip would have this command fetch every block between.
  constexpr uint64_t kMostBlocksBelowTip = 64;
  if (tip.height - proof.value().blockId > kMostBlocksBelowTip) {
    return pp::Error("the genesis account's proof is of block " + std::to_string(proof.value().blockId) +
                     ", more than " + std::to_string(kMostBlocksBelowTip) + " below the signed tip: ask again");
  }
  std::vector<pp::ledger::Ledger::ChainNode> blocks; // the tip's block down to the proof's
  for (uint64_t id = tip.height + 1; id-- > proof.value().blockId;) {
    auto block = client.fetchBlock(id);
    if (!block) {
      return pp::Error("block " + std::to_string(id) + ": " + block.error().message);
    }
    blocks.push_back(std::move(block.value()));
  }
  auto authority = client.fetchAuthorityProof(tip.height);
  if (!authority) {
    return pp::Error("the authority proof: " + authority.error().message);
  }
  auto trail =
      verify::authorityAt(genesis.value(), genesisHash, authority.value(), tip.height, blocks.front().block.epoch);
  if (!trail) {
    return pp::Error(trail.error().message);
  }
  if (auto ok = trail.value().verifyTip(tip); !ok) {
    return pp::Error("the signed tip: " + ok.error().message);
  }
  if (auto ok = verify::checkBlocksUnderTip(tip, blocks); !ok) {
    return pp::Error(ok.error().message);
  }
  if (trail.value().pending()) {
    return pp::Error("a config update is pending (in force from epoch " +
                     std::to_string(trail.value().pending()->activationEpoch) + "): one at a time");
  }
  auto proven = verify::checkAccountProof(blocks.back().block, proof.value(), AccountIds::ID_GENESIS);
  if (!proven) {
    return pp::Error("the genesis account's proof: " + proven.error().message);
  }
  if (!proven.value().wallet) {
    return pp::Error("the genesis account's proof shows no account");
  }
  const auto& admin = trail.value().admin();
  if (proven.value().wallet->publicKeys != admin.publicKeys ||
      proven.value().wallet->minSignatures != admin.minSignatures) {
    return pp::Error("the genesis account's keys are not the admin keys the authority trail shows");
  }
  auto served = client.fetchGenesisMeta();
  if (!served) {
    return pp::Error("the genesis meta: " + served.error().message);
  }
  if (pp::ledger::AccountBuffer::attachmentHashOf(served.value().genesis.meta) != proven.value().attachmentHash) {
    return pp::Error("the genesis account's attachment is not the one its proof shows");
  }
  pp::ledger::GenesisAccountMeta base;
  base.config = trail.value().config();
  base.authority = trail.value().authority();
  base.genesis.wallet = *proven.value().wallet;
  base.genesis.meta = served.value().genesis.meta;
  return base;
}

/** An ML-DSA-65 public key given as hex or as a .pub file; empty when it is neither. */
std::string readPublicKey(const std::string& arg) {
  std::string hex = arg;
  if (std::ifstream file(arg); file) {
    std::ostringstream text;
    text << file.rdbuf();
    hex = text.str();
  }
  hex.erase(std::remove_if(hex.begin(), hex.end(), [](unsigned char c) { return std::isspace(c); }), hex.end());
  if (hex.rfind("0x", 0) == 0) {
    hex = hex.substr(2);
  }
  std::string key = pp::ledger::utl::hexDecode(hex);
  return key.size() == pp::ledger::utl::kMlDsaPublicKeyBytes ? key : std::string{};
}

pp::Roe<std::vector<std::string>> readPublicKeys(const std::vector<std::string>& args, const std::string& option) {
  std::vector<std::string> keys;
  for (const auto& arg : args) {
    std::string key = readPublicKey(arg);
    if (key.empty()) {
      return pp::Error(option + " " + arg + ": not an ML-DSA-65 public key (hex or a .pub file)");
    }
    keys.push_back(std::move(key));
  }
  return keys;
}

std::string shortHex(const std::string& raw) {
  const std::string hex = pp::ledger::utl::hexEncode(raw);
  return hex.size() > 16 ? hex.substr(0, 16) + "…" : hex;
}

void print(const op::Operation& operation, const std::optional<op::ConfigBaseline>& against = std::nullopt) {
  auto summary = op::summarize(operation, against);
  if (summary) {
    std::cout << summary.value().title << "\n";
    if (!summary.value().headline.empty()) {
      std::cout << "  " << summary.value().headline << "\n";
    }
    for (const auto& [label, value] : summary.value().lines) {
      std::cout << "  " << label << ": " << value << "\n";
    }
  } else {
    std::cout << "(cannot summarize: " << summary.error().message << ")\n";
  }
  std::cout << "Chain: network " << operation.networkId << ", genesis "
            << (operation.genesisHash.empty() ? std::string("not named") : shortHex(operation.genesisHash)) << "\n";
  if (summary && summary.value().validUntil != 0) {
    const int64_t now = nowSeconds();
    std::cout << "Valid: " << pp::ledger::utl::formatTimestampLocal(summary.value().validFrom) << " until "
              << pp::ledger::utl::formatTimestampLocal(summary.value().validUntil);
    if (now > summary.value().validUntil) {
      std::cout << " — EXPIRED: make the operation again";
    } else if (now < summary.value().validFrom) {
      std::cout << " — not valid yet";
    }
    std::cout << "\n";
  }
  const auto check = op::check(operation);
  std::cout << "Signers: " << operation.signers.minSignatures << " of " << operation.signers.publicKeys.size();
  if (operation.signers.account) {
    std::cout << " (account " << *operation.signers.account << ")";
  } else {
    std::cout << " (a key set)";
  }
  std::cout << "\n";
  for (const auto& key : operation.signers.publicKeys) {
    const bool signedIt = std::find(check.signedBy.begin(), check.signedBy.end(), key) != check.signedBy.end();
    std::cout << "  " << (signedIt ? "[signed] " : "[ ]      ") << op::fingerprint(key) << "\n";
  }
  if (check.invalid > 0) {
    std::cout << "Invalid signatures: " << check.invalid << " (by no signer, or a repeat)\n";
  }
  std::cout << "Signatures: " << check.signedBy.size() << " of " << check.needed << " needed — "
            << (check.complete() ? "complete, ready to submit" : "incomplete") << "\n";
  if (!operation.notes.empty()) {
    std::cout << "Notes (the creator's own words): " << operation.notes << "\n";
  }
}

/** A batch's payments: a CSV of `to,amount[,token]` lines ('#' starts a comment). */
pp::Roe<std::vector<op::Payment>> readPayments(const std::string& path) {
  std::ifstream in(path);
  if (!in) {
    return pp::Error("cannot open " + path);
  }
  std::vector<op::Payment> payments;
  std::string line;
  for (size_t number = 1; std::getline(in, line); ++number) {
    line = line.substr(0, line.find('#'));
    line.erase(std::remove_if(line.begin(), line.end(), [](unsigned char c) { return std::isspace(c); }), line.end());
    if (line.empty()) {
      continue;
    }
    std::vector<uint64_t> fields;
    std::istringstream cells(line);
    for (std::string cell; std::getline(cells, cell, ',');) {
      if (cell.empty() || !std::all_of(cell.begin(), cell.end(), [](unsigned char c) { return std::isdigit(c); }) ||
          cell.size() > 19) {
        return pp::Error(path + " line " + std::to_string(number) + ": not to,amount[,token]");
      }
      fields.push_back(std::stoull(cell));
    }
    if (fields.size() < 2 || fields.size() > 3) {
      return pp::Error(path + " line " + std::to_string(number) + ": not to,amount[,token]");
    }
    payments.push_back({fields[0], fields[1], fields.size() == 3 ? fields[2] : 0});
  }
  return payments;
}

/** An operation file (`.ppop`, or `.json` saved before it), read after the shared files' checks (never a secret). */
pp::Roe<op::Operation> loadChecked(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return pp::Error(path + ": cannot read it");
  }
  std::ostringstream text;
  text << in.rdbuf();
  if (auto shared = pp::ledger::cards::checkSharedFile(text.str()); !shared) {
    return pp::Error(path + ": " + shared.error().message);
  }
  auto operation = op::fromJson(text.str());
  if (!operation) {
    return pp::Error(path + ": " + operation.error().message);
  }
  return operation;
}

} // namespace

OpCommands::OpCommands(CLI::App& app) {
  op_ = app.add_subcommand("op", "Operation files: transactions several people sign, passed around as files");
  op_->require_subcommand(1);

  show_ = op_->add_subcommand("show", "Show what an operation does, who signed it, and whether it is complete");
  show_->add_option("file", file_, "Operation file")->required();
  show_->add_option("--genesis-hash", showGenesisHash_,
                    "A config update: show it against the config in force, read from a node (-b/--host) under a tip "
                    "checked from this block 0 hash (hex)");

  sign_ = op_->add_subcommand("sign", "Sign an operation (with one of its signers' keys)");
  sign_->add_option("file", file_, "Operation file")->required();
  sign_->add_option("-k,--key", key_, "Private key (hex or file)")->required();
  sign_->add_option("-o,--output", output_, "Write the signed copy here (default: replace the file)");

  merge_ = op_->add_subcommand("merge", "Merge copies of one operation signed apart");
  merge_->add_option("files", files_, "Signed copies")->required()->expected(2, -1);
  merge_->add_option("-o,--output", output_, "Merged operation file")->required();
  merge_->add_flag("--force", force_, "Replace the output file if it exists");

  submit_ = op_->add_subcommand("submit", "Submit a complete operation (to a relay or the beacon, -b)");
  submit_->add_option("file", file_, "Operation file, signed by its quorum")->required();

  transfer_.cmd = op_->add_subcommand("transfer", "Create a transfer from a (multi-signature) account");
  transfer_.cmd->add_option("--from", from_, "Paying account (its keys sign)")->required();
  transfer_.cmd->add_option("--to", to_, "Receiving account")->required();
  transfer_.cmd->add_option("--amount", amount_, "Amount")->required();
  transfer_.cmd->add_option("--token", tokenId_, "Token id (0: the native token)");
  transfer_.cmd->add_option("--meta", meta_, "Text the transfer carries (e.g. a payment's reference), as given");
  addCreateOptions(transfer_, true);

  batch_.cmd = op_->add_subcommand("batch", "Create a batch: several transfers from one account, signed together");
  batch_.cmd->add_option("--from", from_, "Paying account (its keys sign)")->required();
  batch_.cmd->add_option("--payments", paymentsFile_, "CSV of to,amount[,token] lines")->required();
  batch_.cmd->add_option("--meta", meta_, "Text every transfer carries (e.g. what the batch is for)");
  addCreateOptions(batch_, true);

  mint_.cmd = op_->add_subcommand("mint", "Create a mint: new native tokens to the reserve (the admin keys sign)");
  mint_.cmd->add_option("--amount", amount_, "Amount")->required();
  addCreateOptions(mint_, true);

  programsOn_.cmd = op_->add_subcommand(
      "programs-on", "Create a config update switching programs on, from the next epoch (the admin keys sign)");
  programsOn_.cmd
      ->add_option("--program", programsOn_names_,
                   "A program to switch on: series, bond, challenge, distribution, or its id (repeat)")
      ->required();
  addCreateOptions(programsOn_, false);

  configSet_.cmd = op_->add_subcommand(
      "config-set", "Create a config update changing the named settings, from the next epoch (the admin keys sign)");
  configSet_.cmd->add_option("--heartbeat-slots", configSet_heartbeatSlots_,
                             "Slots of lag before an empty block is due (0: none; at most an epoch)");
  addCreateOptions(configSet_, false);

  newAccount_.cmd = op_->add_subcommand("new-account", "Create a new account, funded by a (multi-signature) account");
  newAccount_.cmd->add_option("--from", from_, "Funding account (its keys sign; the registrar for issued ids)")
      ->required();
  newAccount_.cmd->add_option("--id", accountId_, "The new account's id")->required();
  newAccount_.cmd->add_option("--account-key", accountKeys_, "The new account's public key (hex or .pub; repeat)")
      ->required();
  newAccount_.cmd->add_option("--account-min-signatures", accountMinSignatures_, "Signatures the new account needs")
      ->default_val(1);
  newAccount_.cmd->add_option("--amount", amount_, "Initial balance, paid by --from")->required();
  newAccount_.cmd->add_option("--domain", domain_,
                              "Its domain, an issued account's (4-7 letters; the registrar gives it)");
  addCreateOptions(newAccount_, true);

  updateKeys_.cmd = op_->add_subcommand(
      "update-keys", "Replace an account's keys (signed by the keys in force; reads the account from the node)");
  updateKeys_.cmd->add_option("--account", from_, "The account")->required();
  updateKeys_.cmd->add_option("--new-key", newKeys_, "A key of the new set (hex or .pub; repeat)")->required();
  updateKeys_.cmd->add_option("--new-min-signatures", newMinSignatures_, "Signatures the new set needs")
      ->default_val(1);
  addCreateOptions(updateKeys_, true);

  setRecovery_.cmd =
      op_->add_subcommand("set-recovery",
                          "Set an account's recovery set and delay: its keys name the first, then only the set changes "
                          "itself (reads the account from the node)");
  setRecovery_.cmd->add_option("--account", from_, "The account")->required();
  auto* recoveryKey =
      setRecovery_.cmd->add_option("--recovery-key", recoveryKeys_, "A key of the recovery set (hex or .pub; repeat)");
  setRecovery_.cmd
      ->add_option("--recovery-min-signatures", recoveryMinSignatures_, "Signatures of the set it takes to act")
      ->default_val(1);
  setRecovery_.cmd->add_option("--delay-seconds", recoveryDelaySeconds_,
                               "From an announcement to the earliest its keys take over (at least half an epoch)");
  auto* none = setRecovery_.cmd->add_flag("--none", noRecovery_, "Remove the recovery set (signed by the set)");
  recoveryKey->excludes(none);
  addCreateOptions(setRecovery_, true);

  recover_.cmd = op_->add_subcommand(
      "recover",
      "Announce an account's new keys, signed by its recovery set: the account is frozen until they "
      "take over at the first epoch start after its delay");
  recover_.cmd->add_option("--account", from_, "The account to recover (pays the fee)")->required();
  recover_.cmd->add_option("--new-key", newKeys_, "A key of the new set (hex or .pub; repeat)")->required();
  recover_.cmd->add_option("--new-min-signatures", newMinSignatures_, "Signatures the new set needs")->default_val(1);
  addCreateOptions(recover_, true);

  withdrawRecovery_.cmd = op_->add_subcommand(
      "withdraw-recovery", "Withdraw the recovery announced for an account, signed by its recovery set");
  withdrawRecovery_.cmd->add_option("--account", from_, "The account (pays the fee)")->required();
  addCreateOptions(withdrawRecovery_, true);

  assignDomain_.cmd = op_->add_subcommand(
      "assign-domain", "Give an issued account its domain (4-7 letters, once; signed by the registrar)");
  assignDomain_.cmd->add_option("--account", from_, "The issued account")->required();
  assignDomain_.cmd->add_option("--domain", domain_, "The domain (a symbol: ACME)")->required();
  addCreateOptions(assignDomain_, true);

  minerProducerKey_.cmd = op_->add_subcommand(
      "miner-producer-key",
      "Certify a miner's producer key: the one key its host signs blocks and sign-ins with (signed by the "
      "account's keys; reads them from the node)");
  minerProducerKey_.cmd->add_option("--account", from_, "The miner account")->required();
  auto* producerKey =
      minerProducerKey_.cmd->add_option("--producer-key", producerKey_, "The producer key's public key (hex or .pub)");
  auto* clearProducerKey =
      minerProducerKey_.cmd->add_flag("--clear", clearProducerKey_, "Clear it: the account's own keys sign again");
  producerKey->excludes(clearProducerKey);
  addCreateOptions(minerProducerKey_, true);

  wrap_.cmd =
      op_->add_subcommand("wrap", "Make an operation of a transaction file (mk-beacon-cert, mk-recovery, mk-tx …)");
  wrap_.cmd->add_option("file", file_, "Transaction file (its signatures are dropped)")->required();
  addCreateOptions(wrap_, false);
}

void OpCommands::addCreateOptions(Create& create, bool withFee) {
  create.cmd->add_option("-o,--output", create.output, "Operation file to write")->required();
  create.cmd->add_option("--valid-for", create.validFor, "Seconds the transaction stays valid (the chain caps it)")
      ->default_val(86400);
  create.cmd->add_option("--notes", create.notes, "Free text for the signers (shown as yours)");
  create.cmd->add_option("--network-id", create.networkId, "Network id (default: the node's)");
  create.cmd->add_option("--genesis-hash", create.genesisHash, "Block 0 hash, hex (default: the node's)");
  create.cmd->add_option("--signer-key", create.signerKeys,
                         "A signer's public key (hex or .pub; repeat; default: the account's keys on chain, "
                         "its recovery set's for recover)");
  create.cmd->add_option("--min-signatures", create.minSignatures,
                         "Signatures needed (with --signer-key; default: all of them)");
  if (withFee) {
    create.cmd->add_option("-f,--fee", create.fee, "Fee, paid by the signers' account (a batch: each transfer's)")
        ->required();
  }
}

bool OpCommands::parsed() const {
  return op_->parsed();
}

bool OpCommands::signedByRecoverySet(const Create& create, bool hasRecoverySet) const {
  return &create == &recover_ || &create == &withdrawRecovery_ || (&create == &setRecovery_ && hasRecoverySet);
}

const OpCommands::Create* OpCommands::parsedCreate() const {
  for (const Create* create :
       {&transfer_, &batch_, &mint_, &programsOn_, &configSet_, &newAccount_, &updateKeys_, &setRecovery_,
        &withdrawRecovery_, &recover_, &assignDomain_, &minerProducerKey_, &wrap_}) {
    if (create->cmd->parsed()) {
      return create;
    }
  }
  return nullptr;
}

bool OpCommands::isSubmit() const {
  return submit_->parsed();
}

bool OpCommands::needsNode() const {
  if (submit_->parsed() || (show_->parsed() && !showGenesisHash_.empty())) {
    return true;
  }
  const Create* create = parsedCreate();
  // An account's update carries its balances as they are: always read from the node.
  const bool update =
      create == &updateKeys_ || create == &setRecovery_ || create == &programsOn_ || create == &configSet_;
  return create && (update || create->networkId.empty() || create->signerKeys.empty());
}

int OpCommands::run(pp::ledger::Client* client) {
  if (show_->parsed()) {
    auto operation = loadChecked(file_);
    if (!operation) {
      return fail(operation.error().message);
    }
    if (showGenesisHash_.empty()) {
      print(operation.value());
      return 0;
    }
    // The signer's own check: the config in force as this command reads it, never the file's word.
    if (operation.value().kind != op::Kind::ConfigUpdate) {
      return fail("--genesis-hash compares a config update; this is " + op::kindName(operation.value().kind));
    }
    const std::string genesisHash = pp::ledger::utl::hexDecode(showGenesisHash_);
    if (genesisHash.size() != 32) {
      return fail("--genesis-hash: not a 32-byte hex hash");
    }
    if (!operation.value().genesisHash.empty() && operation.value().genesisHash != genesisHash) {
      return fail("the operation names another genesis (" + shortHex(operation.value().genesisHash) + ")");
    }
    auto inForce = checkedConfigBase(*client, genesisHash);
    if (!inForce) {
      return fail("the config in force: " + inForce.error().message);
    }
    print(operation.value(), op::ConfigBaseline{inForce.value(), true,
                                                "the config, admin keys and attachment in force, read by this command "
                                                "under a tip checked from block 0"});
    return 0;
  }

  if (sign_->parsed()) {
    auto operation = loadChecked(file_);
    if (!operation) {
      return fail(operation.error().message);
    }
    auto privateKey = pp::ledger::utl::readPrivateKey(key_, "");
    if (!privateKey) {
      return fail("--key: " + privateKey.error().message);
    }
    auto signedBy = op::sign(operation.value(), privateKey.value());
    if (!signedBy) {
      return fail(signedBy.error().message);
    }
    const std::string out = output_.empty() ? file_ : output_;
    if (auto saved = op::save(operation.value(), out, output_.empty()); !saved) {
      return fail(saved.error().message);
    }
    const auto check = op::check(operation.value());
    std::cout << "Signed with " << op::fingerprint(signedBy.value()) << " into " << out << ": " << check.signedBy.size()
              << " of " << check.needed << " signatures" << (check.complete() ? " — complete" : "") << "\n";
    return 0;
  }

  if (merge_->parsed()) {
    std::vector<op::Operation> copies;
    for (const auto& file : files_) {
      auto operation = loadChecked(file);
      if (!operation) {
        return fail(operation.error().message);
      }
      copies.push_back(std::move(operation.value()));
    }
    auto merged = op::merge(copies);
    if (!merged) {
      return fail(merged.error().message);
    }
    if (auto saved = op::save(merged.value(), output_, force_); !saved) {
      return fail(saved.error().message);
    }
    const auto check = op::check(merged.value());
    std::cout << "Merged " << copies.size() << " copies into " << output_ << ": " << check.signedBy.size() << " of "
              << check.needed << " signatures" << (check.complete() ? " — complete" : "") << "\n";
    return 0;
  }

  if (submit_->parsed()) {
    auto operation = loadChecked(file_);
    if (!operation) {
      return fail(operation.error().message);
    }
    if (operation.value().kind == op::Kind::Genesis) {
      return fail("a genesis is not submitted: it starts a beacon (pp-beacon --init --genesis-op " + file_ + ")");
    }
    if (const uint64_t program = operation.value().program; program != 0) {
      // A call shows its arguments as the program its creator names: the node must agree.
      auto tx = pp::ledger::utl::binaryUnpack<pp::ledger::Ledger::TxProgramCall>(operation.value().record.data);
      if (!tx) {
        return fail("the call does not decode");
      }
      auto callee = client->fetchUserAccount(tx.value().toWalletId);
      pp::ledger::ProgramAccount attached;
      if (!callee || !attached.ltsFromString(callee.value().meta) || attached.program != program) {
        return fail("the file shows this call as program " + std::to_string(program) +
                    "'s, and the node does not say the account runs it: not sent");
      }
    }
    auto records = op::signedRecords(operation.value());
    if (!records) {
      return fail(records.error().message);
    }
    auto networkId = client->fetchNetworkId();
    if (!networkId) {
      return fail("reading the network id: " + networkId.error().message);
    }
    if (networkId.value() != operation.value().networkId) {
      return fail("the operation is for network " + operation.value().networkId + ", the node serves " +
                  networkId.value());
    }
    if (!operation.value().genesisHash.empty()) {
      auto genesis = client->fetchBlock(0);
      if (!genesis) {
        return fail("reading block 0: " + genesis.error().message);
      }
      if (genesis.value().hash != operation.value().genesisHash) {
        return fail("the operation is for another chain of network " + networkId.value() +
                    " (its genesis hash differs from the node's)");
      }
    }
    // A batch's transfers go one by one: each stands alone (sending one again is harmless).
    size_t refused = 0;
    for (size_t i = 0; i < records.value().size(); ++i) {
      if (auto reply = client->submitTransaction(records.value()[i]); !reply) {
        if (records.value().size() == 1) {
          return fail(reply.error().message);
        }
        ++refused;
        std::cerr << "Transfer " << (i + 1) << " refused: " << reply.error().message << "\n";
      }
    }
    if (refused > 0) {
      return fail(std::to_string(refused) + " of " + std::to_string(records.value().size()) +
                  " transfers refused (the others were submitted)");
    }
    std::cout << "Submitted: " << op::kindName(operation.value().kind)
              << (records.value().size() > 1 ? " of " + std::to_string(records.value().size()) + " transfers" : "")
              << "\n";
    return 0;
  }

  if (const Create* create = parsedCreate()) {
    return runCreate(*create, client);
  }
  return fail("unknown op command");
}

int OpCommands::runCreate(const Create& create, pp::ledger::Client* client) {
  // The transaction a wrap carries decides its signers' account; the others are built from options.
  pp::ledger::Ledger::Record wrapped;
  std::optional<uint64_t> account;
  if (&create == &wrap_) {
    std::ifstream in(file_, std::ios::binary);
    if (!in) {
      return fail("cannot open " + file_);
    }
    std::ostringstream content;
    content << in.rdbuf();
    auto record = pp::ledger::utl::binaryUnpack<pp::ledger::Ledger::Record>(content.str());
    if (!record) {
      return fail(file_ + ": not a transaction file: " + record.error().message);
    }
    wrapped = record.value();
    account = op::signerAccountOf(wrapped);
  } else if (&create == &mint_ || &create == &programsOn_ || &create == &configSet_) {
    account = pp::ledger::AccountIds::ID_GENESIS;
  } else if (&create == &assignDomain_) {
    account = pp::ledger::AccountIds::ID_REGISTRAR;
  } else {
    account = from_;
  }

  op::Common common;
  common.networkId = create.networkId;
  common.signers.account = account;
  common.window = op::windowFrom(nowSeconds(), create.validFor);
  common.notes = create.notes;
  common.createdAt = nowSeconds();
  if (!create.genesisHash.empty()) {
    common.genesisHash = pp::ledger::utl::hexDecode(create.genesisHash);
    if (common.genesisHash.size() != 32) {
      return fail("--genesis-hash: not a 32-byte hash in hex");
    }
  }
  if (!create.signerKeys.empty()) {
    auto keys = readPublicKeys(create.signerKeys, "--signer-key");
    if (!keys) {
      return fail(keys.error().message);
    }
    common.signers.publicKeys = keys.value();
    common.signers.minSignatures =
        create.minSignatures != 0 ? create.minSignatures : static_cast<uint32_t>(keys.value().size());
  }

  if (client) {
    auto networkId = client->fetchNetworkId();
    if (!networkId) {
      return fail("reading the network id: " + networkId.error().message);
    }
    if (!common.networkId.empty() && common.networkId != networkId.value()) {
      return fail("--network-id " + common.networkId + ", the node serves " + networkId.value());
    }
    common.networkId = networkId.value();
    auto genesis = client->fetchBlock(0);
    if (!genesis) {
      return fail("reading block 0: " + genesis.error().message);
    }
    if (!common.genesisHash.empty() && common.genesisHash != genesis.value().hash) {
      return fail("--genesis-hash is not the node's block 0");
    }
    common.genesisHash = genesis.value().hash;
    if (common.signers.publicKeys.empty()) {
      if (!account) {
        return fail("a " + op::kindName(op::kindOf(wrapped)) +
                    " is signed by a key set, not an account: give --signer-key and --min-signatures");
      }
      auto onChain = client->fetchUserAccount(*account);
      if (!onChain) {
        return fail("reading account " + std::to_string(*account) + ": " + onChain.error().message);
      }
      common.signers.publicKeys = onChain.value().wallet.publicKeys;
      common.signers.minSignatures = onChain.value().wallet.minSignatures;
      if (signedByRecoverySet(create, onChain.value().wallet.recovery.hasSet())) {
        // Signed by the account's recovery set, not its keys.
        const auto& recovery = onChain.value().wallet.recovery;
        if (!recovery.hasSet()) {
          return fail("account " + std::to_string(*account) + " has no recovery set");
        }
        common.signers.publicKeys = recovery.publicKeys;
        common.signers.minSignatures = recovery.minSignatures;
      }
      if (create.minSignatures != 0 && create.minSignatures != common.signers.minSignatures) {
        return fail("account " + std::to_string(*account) + " needs " + std::to_string(common.signers.minSignatures) +
                    " signatures, not " + std::to_string(create.minSignatures));
      }
    }
  }

  pp::Roe<op::Operation> built = pp::Error("unknown op command");
  if (&create == &transfer_) {
    built = op::transfer(common, to_, amount_, create.fee, tokenId_, meta_);
  } else if (&create == &batch_) {
    auto payments = readPayments(paymentsFile_);
    if (!payments) {
      return fail("--payments: " + payments.error().message);
    }
    built = op::transfers(common, payments.value(), create.fee, meta_);
  } else if (&create == &mint_) {
    built = op::mint(common, amount_, create.fee);
  } else if (&create == &programsOn_) {
    // The config in force, with these programs on: the rest as it is.
    if (create.genesisHash.empty()) {
      return fail("give --genesis-hash: the config in force is read under a tip checked from block 0");
    }
    auto meta = checkedConfigBase(*client, common.genesisHash);
    if (!meta) {
      return fail("reading the config in force: " + meta.error().message);
    }
    if (create.signerKeys.empty()) { // the admin keys as checked, not as the node lists them
      common.signers.publicKeys = meta.value().genesis.wallet.publicKeys;
      common.signers.minSignatures = meta.value().genesis.wallet.minSignatures;
    }
    pp::ledger::GenesisAccountMeta next = meta.value();
    auto& enabled = next.config.programs.enabled;
    const auto& registry = pp::ledger::program::Registry::builtIn();
    for (const auto& name : programsOn_names_) {
      uint64_t id = 0;
      for (uint64_t known : registry.ids()) {
        if (registry.find(known)->name() == name || std::to_string(known) == name) {
          id = known;
        }
      }
      if (id == 0) {
        return fail("--program " + name + ": not a built-in program this tool knows");
      }
      if (std::find(enabled.begin(), enabled.end(), id) == enabled.end()) {
        enabled.push_back(id);
      }
    }
    std::sort(enabled.begin(), enabled.end());
    if (next.config.programs == meta.value().config.programs) {
      return fail("those programs are on already");
    }
    if (auto ok = pp::ledger::chain_tx::validatePrograms(next.config.programs); !ok) {
      return fail(ok.error().message);
    }
    built = op::configUpdate(common, next, meta.value().config);
  } else if (&create == &configSet_) {
    // The config in force, with the named settings changed: the rest as it is.
    if (create.genesisHash.empty()) {
      return fail("give --genesis-hash: the config in force is read under a tip checked from block 0");
    }
    auto meta = checkedConfigBase(*client, common.genesisHash);
    if (!meta) {
      return fail("reading the config in force: " + meta.error().message);
    }
    if (create.signerKeys.empty()) { // the admin keys as checked, not as the node lists them
      common.signers.publicKeys = meta.value().genesis.wallet.publicKeys;
      common.signers.minSignatures = meta.value().genesis.wallet.minSignatures;
    }
    pp::ledger::GenesisAccountMeta next = meta.value();
    if (configSet_heartbeatSlots_) {
      next.config.heartbeatSlots = *configSet_heartbeatSlots_;
    }
    if (next.config.heartbeatSlots == meta.value().config.heartbeatSlots) {
      return fail("nothing to change: give a setting that differs from the config in force");
    }
    if (auto ok = pp::ledger::chain_tx::validateLivenessSettings(next.config); !ok) {
      return fail(ok.error().message);
    }
    built = op::configUpdate(common, next, meta.value().config);
  } else if (&create == &updateKeys_) {
    auto keys = readPublicKeys(newKeys_, "--new-key");
    if (!keys) {
      return fail(keys.error().message);
    }
    auto current = client->fetchUserAccount(from_);
    if (!current) {
      return fail("reading account " + std::to_string(from_) + ": " + current.error().message);
    }
    built = op::replaceKeys(common, current.value(), keys.value(), newMinSignatures_, create.fee);
  } else if (&create == &setRecovery_) {
    auto current = client->fetchUserAccount(from_);
    if (!current) {
      return fail("reading account " + std::to_string(from_) + ": " + current.error().message);
    }
    std::vector<std::string> keys;
    if (!noRecovery_) {
      if (recoveryKeys_.empty()) {
        return fail("give --recovery-key (repeat) and --delay-seconds, or --none");
      }
      auto read = readPublicKeys(recoveryKeys_, "--recovery-key");
      if (!read) {
        return fail(read.error().message);
      }
      keys = read.value();
    }
    if (signedByRecoverySet(create, current.value().wallet.recovery.hasSet())) {
      built = op::changeRecovery(common, from_, keys, noRecovery_ ? 0 : recoveryMinSignatures_,
                                 noRecovery_ ? 0 : recoveryDelaySeconds_, create.fee);
    } else if (noRecovery_) {
      return fail("account " + std::to_string(from_) + " has no recovery set");
    } else {
      built = op::setRecovery(common, current.value(), keys, recoveryMinSignatures_, recoveryDelaySeconds_, create.fee);
    }
  } else if (&create == &recover_) {
    auto keys = readPublicKeys(newKeys_, "--new-key");
    if (!keys) {
      return fail(keys.error().message);
    }
    built = op::announceRecovery(common, from_, keys.value(), newMinSignatures_, create.fee);
  } else if (&create == &withdrawRecovery_) {
    built = op::withdrawRecovery(common, from_, create.fee);
  } else if (&create == &assignDomain_) {
    auto name = pp::ledger::chain_domain::normalize(domain_);
    if (!name) {
      return fail("--domain: 1 to 7 letters A-Z");
    }
    built = op::assignDomain(common, from_, *name, create.fee);
  } else if (&create == &minerProducerKey_) {
    std::string key;
    if (!clearProducerKey_) {
      key = readPublicKey(producerKey_);
      if (key.empty()) {
        return fail("give --producer-key (hex or a .pub file) or --clear");
      }
    }
    built = op::minerProducerKey(common, key, create.fee);
  } else if (&create == &newAccount_) {
    auto keys = readPublicKeys(accountKeys_, "--account-key");
    if (!keys) {
      return fail(keys.error().message);
    }
    if (accountMinSignatures_ == 0 || accountMinSignatures_ > keys.value().size() || accountMinSignatures_ > 255) {
      return fail("--account-min-signatures must be between 1 and the number of --account-key");
    }
    pp::ledger::UserAccount newAccount;
    newAccount.wallet.publicKeys = keys.value();
    newAccount.wallet.minSignatures = static_cast<uint8_t>(accountMinSignatures_);
    newAccount.wallet.keyType = pp::ledger::Crypto::TK_ML_DSA_65;
    newAccount.wallet.mBalances[pp::ledger::AccountIds::ID_GENESIS] = static_cast<int64_t>(amount_);
    newAccount.meta = pp::ledger::AccountAttachment::emptySerialized();
    if (!domain_.empty()) {
      auto name = pp::ledger::chain_domain::normalize(domain_);
      if (!name) {
        return fail("--domain: 1 to 7 letters A-Z");
      }
      newAccount.wallet.domain = *name;
    }
    built = op::newAccount(common, accountId_, newAccount, amount_, create.fee);
  } else {
    built = op::wrap(common, wrapped);
  }
  if (!built) {
    return fail(built.error().message);
  }
  if (auto saved = op::save(built.value(), create.output); !saved) {
    return fail(saved.error().message);
  }
  print(built.value());
  std::cout << "Written to " << create.output << ": hand a copy to each signer (pp-client op sign), merge the "
            << "signed copies (op merge) and submit (op submit).\n";
  return 0;
}
