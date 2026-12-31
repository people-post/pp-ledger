#include "ledger/operation/Operation.h"

#include "ledger/chain/Types.h"
#include "ledger/ledger/AccountIds.h"
#include "ledger/program/Bytes.h"
#include "ledger/program/Program.h"
#include "common/io/Json.h"
#include "ledger/common/BinaryPack.hpp"
#include "ledger/common/Utilities.h"

#include <sodium.h>

#include <algorithm>
#include <filesystem>
#include <map>
#include <fstream>
#include <sstream>
#include <type_traits>
#include <variant>

namespace pp::ledger::operation {

using pp::common::Object;
using pp::common::Value;

namespace {

const std::vector<std::pair<Kind, std::string>>& kindNames() {
  static const std::vector<std::pair<Kind, std::string>> names = {{Kind::Transfer, "transfer"},
                                                                  {Kind::Batch, "batch"},
                                                                  {Kind::Mint, "mint"},
                                                                  {Kind::NewAccount, "new-account"},
                                                                  {Kind::AccountUpdate, "account-update"},
                                                                  {Kind::AccountRecovery, "account-recovery"},
                                                                  {Kind::DomainAssign, "domain-assign"},
                                                                  {Kind::MinerProducerKey, "miner-producer-key"},
                                                                  {Kind::ProgramCreate, "program-create"},
                                                                  {Kind::ProgramCall, "program-call"},
                                                                  {Kind::ConfigUpdate, "config-update"},
                                                                  {Kind::BeaconCertificate, "beacon-certificate"},
                                                                  {Kind::Recovery, "recovery"},
                                                                  {Kind::Genesis, "genesis"},
                                                                  {Kind::Other, "record"}};
  return names;
}

std::string toBase64(const std::string& bytes) {
  std::string out(sodium_base64_encoded_len(bytes.size(), sodium_base64_VARIANT_ORIGINAL), '\0');
  sodium_bin2base64(out.data(), out.size(), reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size(),
                    sodium_base64_VARIANT_ORIGINAL);
  out.resize(out.find('\0'));
  return out;
}

std::optional<std::string> fromBase64(const std::string& text) {
  std::string out(text.size(), '\0');
  size_t length = 0;
  if (sodium_base642bin(reinterpret_cast<unsigned char*>(out.data()), out.size(), text.data(), text.size(), nullptr,
                        &length, nullptr, sodium_base64_VARIANT_ORIGINAL) != 0) {
    return std::nullopt;
  }
  out.resize(length);
  return out;
}

uint64_t randomNonZero() {
  uint64_t value = 0;
  while (value == 0) {
    randombytes_buf(&value, sizeof(value));
  }
  return value;
}

/** Each of `signatures` matched to the first of `keys` it verifies under (of `message`) not yet matched. */
std::vector<std::optional<size_t>> matchSignatures(const std::vector<std::string>& keys, const std::string& message,
                                                   const std::vector<std::string>& signatures) {
  std::vector<bool> used(keys.size(), false);
  std::vector<std::optional<size_t>> matched;
  for (const auto& signature : signatures) {
    std::optional<size_t> key;
    for (size_t i = 0; i < keys.size(); ++i) {
      if (!used[i] && utl::mlDsaVerify(keys[i], message, signature)) {
        key = i;
        used[i] = true;
        break;
      }
    }
    matched.push_back(key);
  }
  return matched;
}

/** The valid ones of `signatures`, one per key, in key order. */
std::vector<std::string> validSignatures(const std::vector<std::string>& keys, const std::string& message,
                                         const std::vector<std::string>& signatures) {
  const auto matched = matchSignatures(keys, message, signatures);
  std::vector<std::pair<size_t, std::string>> byKey;
  for (size_t i = 0; i < matched.size(); ++i) {
    if (matched[i]) {
      byKey.emplace_back(*matched[i], signatures[i]);
    }
  }
  std::sort(byKey.begin(), byKey.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  std::vector<std::string> out;
  for (auto& entry : byKey) {
    out.push_back(std::move(entry.second));
  }
  return out;
}

/** A record of an operation and the signatures collected for it. */
template <typename Signatures>
struct Part {
  const Ledger::Record* record;
  Signatures* signatures;
};

/** `record` with `signatures`, then each of `moreRecords` with its own (const as `op` is). */
template <typename Op>
auto partsOf(Op& op) {
  using Signatures = std::conditional_t<std::is_const_v<Op>, const std::vector<std::string>, std::vector<std::string>>;
  std::vector<Part<Signatures>> parts{{&op.record, &op.signatures}};
  for (auto& more : op.moreRecords) {
    parts.push_back({&more, &more.signatures});
  }
  return parts;
}

std::string accountName(uint64_t id) {
  switch (id) {
    case AccountIds::ID_GENESIS:
      return "Genesis (admin)";
    case AccountIds::ID_RESERVE:
      return "Reserve";
    case AccountIds::ID_REGISTRAR:
      return "Registrar";
    case AccountIds::ID_FEE:
      return "Fee";
    case AccountIds::ID_RECYCLE:
      return "Recycle";
    default:
      return "Account " + std::to_string(id);
  }
}

std::string keysLine(const std::vector<std::string>& keys, uint32_t minSignatures);

/** A key set in a headline: "2 of 3 keys". */
std::string keyCount(size_t keys, uint32_t minSignatures) {
  return std::to_string(minSignatures) + " of " + std::to_string(keys) + (keys == 1 ? " key" : " keys");
}

/** The last line added to `s` is detail (Summary::detail). */
void markDetail(Summary& s) {
  s.detail.push_back(s.lines.size() - 1);
}

/** A recovery set: its keys, how many act, and how long an announcement waits at least. */
std::string recoveryLine(const std::vector<std::string>& keys, uint32_t minSignatures, uint64_t delaySeconds) {
  const std::string delay = delaySeconds % 86400 == 0  ? std::to_string(delaySeconds / 86400) + " day(s)"
                            : delaySeconds % 3600 == 0 ? std::to_string(delaySeconds / 3600) + " hour(s)"
                                                       : std::to_string(delaySeconds) + " s";
  return keysLine(keys, minSignatures) + "; new keys wait at least " + delay + ", to an epoch start";
}

std::string keysLine(const std::vector<std::string>& keys, uint32_t minSignatures) {
  std::ostringstream out;
  out << minSignatures << " of " << keys.size() << ":";
  for (size_t i = 0; i < keys.size(); ++i) {
    out << (i == 0 ? " " : ", ") << fingerprint(keys[i]);
  }
  return out.str();
}

template <typename Tx>
void windowOf(const Tx& tx, Summary& summary) {
  if constexpr (std::is_base_of_v<Ledger::TxIdempotencyWindow, Tx>) {
    summary.validFrom = tx.validationTsMin;
    summary.validUntil = tx.validationTsMax;
  }
}

/** Bytes this build does not read, as people compare them: the size and a short SHA-256, so a same-size change shows. */
std::string bytesLine(const std::string& bytes) {
  return std::to_string(bytes.size()) + " bytes, sha256 " + utl::sha256(bytes).substr(0, 16) + "…";
}

/** Every field of the config, for people: "every signed setting" rests on this (OperationTest guards its count). */
void describeConfig(const BlockChainConfig& c, Summary& s, const AmountText& amount) {
  // A count, a size or a duration: digits grouped. An amount of the native token: the caller's text.
  auto line = [&s](const std::string& label, uint64_t value) { s.lines.emplace_back(label, groupDigits(value)); };
  auto money = [&s, &amount](const std::string& label, uint64_t value) {
    s.lines.emplace_back(label, amount(value, 0));
  };
  s.lines.emplace_back("Network", c.networkId);
  s.lines.emplace_back("Genesis time (Unix seconds)", std::to_string(c.genesisTime)); // a time, not a number to read
  line("Slot (seconds)", c.slotDuration);
  line("Slots per epoch", c.slotsPerEpoch);
  line("Transactions per block", c.maxTransactionsPerBlock);
  line("Block bytes", c.maxBlockBytes);
  line("Finality (seconds)", c.finalitySeconds);
  line("Transaction validity, longest (seconds)", c.maxValidationTimespanSeconds);
  money("Mint per epoch, most", c.maxIssuancePerEpoch);
  money("New account fee", c.newAccountFee);
  // Each coefficient is an amount of the native token (per its unit of size).
  std::string fees;
  for (size_t i = 0; i < c.minFeeCoefficients.size(); ++i) {
    fees += (i ? "; " : "") + amount(c.minFeeCoefficients[i], 0); // a separator no amount's text holds
  }
  s.lines.emplace_back("Fee coefficients", fees);
  line("Free meta bytes", c.freeCustomMetaSize);
  line("Meta bytes, most", c.maxCustomMetaSize);
  line("Heartbeat slots", c.heartbeatSlots);
  money("Miner stake, least", c.minerMinStake);
  money("Miner registration fee", c.minerRegistrationFee);
  line("Miner due after (slots)", c.minerDueAfterSlots);
  line("Miner missed slots, most", c.minerMaxMissedSlots);
  line("Miner re-registration cooldown (epochs)", c.minerReregisterCooldownEpochs);
  line("Checkpoint, least blocks", c.checkpoint.minBlocks);
  line("Checkpoint, least age (seconds)", c.checkpoint.minAgeSeconds);
  auto ids = [](const std::vector<uint64_t>& list) {
    std::ostringstream out;
    for (size_t i = 0; i < list.size(); ++i) {
      out << (i ? ", " : "") << list[i];
    }
    return list.empty() ? std::string("none") : out.str();
  };
  s.lines.emplace_back("Programs on", ids(c.programs.enabled));
  if (!c.programs.closed.empty()) {
    s.lines.emplace_back("Programs closed to new accounts", ids(c.programs.closed));
  }
  line("Program call depth, most", c.programs.maxCallDepth);
  line("Reserved (maxPledges, unused)", c.programs.maxPledges);
  for (const auto& entry : c.programs.params) {
    // Each program describes its own (PG030); bytes no program here reads show as their size.
    const program::Program* program = program::Registry::builtIn().find(entry.program);
    auto described =
        program ? program->describeParams(entry.bytes, amount) : std::vector<std::pair<std::string, std::string>>{};
    if (described.empty()) {
      s.lines.emplace_back("Params, program " + std::to_string(entry.program), bytesLine(entry.bytes));
    }
    for (auto& [name, value] : described) {
      s.lines.emplace_back(std::move(name), std::move(value));
    }
  }
  for (const auto& entry : c.programs.costs) {
    s.lines.emplace_back("Cost, program " + std::to_string(entry.program) + " method " + std::to_string(entry.method),
                         amount(entry.cost, 0));
  }
}

} // namespace

std::string kindName(Kind kind) {
  for (const auto& [k, name] : kindNames()) {
    if (k == kind) {
      return name;
    }
  }
  return "record";
}

std::optional<Kind> kindFromName(const std::string& name) {
  for (const auto& [k, n] : kindNames()) {
    if (n == name) {
      return k;
    }
  }
  return std::nullopt;
}

Kind kindOf(const Ledger::Record& record) {
  switch (record.type) {
    case Ledger::T_DEFAULT: {
      auto tx = utl::binaryUnpack<Ledger::TxDefault>(record.data);
      if (tx && tx.value().fromWalletId == AccountIds::ID_GENESIS && tx.value().toWalletId == AccountIds::ID_RESERVE) {
        return Kind::Mint;
      }
      return Kind::Transfer;
    }
    case Ledger::T_NEW_USER:
      return Kind::NewAccount;
    case Ledger::T_USER_UPDATE:
      return Kind::AccountUpdate;
    case Ledger::T_ACCOUNT_RECOVERY:
      return Kind::AccountRecovery;
    case Ledger::T_DOMAIN_ASSIGN:
      return Kind::DomainAssign;
    case Ledger::T_MINER_PRODUCER_KEY:
      return Kind::MinerProducerKey;
    case Ledger::T_PROGRAM_CREATE:
      return Kind::ProgramCreate;
    case Ledger::T_PROGRAM_CALL:
      return Kind::ProgramCall;
    case Ledger::T_CONFIG:
      return Kind::ConfigUpdate;
    case Ledger::T_BEACON_CERT:
      return Kind::BeaconCertificate;
    case Ledger::T_RECOVERY:
      return Kind::Recovery;
    case Ledger::T_GENESIS:
      return Kind::Genesis;
    case Ledger::T_BEACON_SEED:
      return Kind::Other; // the beacon publishes it itself, never through an operation file
    default:
      return Kind::Other;
  }
}

Kind kindOf(const Operation& op) {
  const Kind kind = kindOf(op.record);
  return kind == Kind::Transfer && !op.moreRecords.empty() ? Kind::Batch : kind;
}

std::optional<uint64_t> signerAccountOf(const Ledger::Record& record) {
  switch (record.type) {
    case Ledger::T_DEFAULT: {
      auto tx = utl::binaryUnpack<Ledger::TxDefault>(record.data);
      return tx ? std::optional<uint64_t>(tx.value().fromWalletId) : std::nullopt;
    }
    case Ledger::T_NEW_USER: {
      auto tx = utl::binaryUnpack<Ledger::TxNewUser>(record.data);
      return tx ? std::optional<uint64_t>(tx.value().fromWalletId) : std::nullopt;
    }
    case Ledger::T_USER_UPDATE: {
      auto tx = utl::binaryUnpack<Ledger::TxUserUpdate>(record.data);
      return tx ? std::optional<uint64_t>(tx.value().walletId) : std::nullopt;
    }
    case Ledger::T_DOMAIN_ASSIGN:
      return AccountIds::ID_REGISTRAR; // the registrar signs and pays
    case Ledger::T_MINER_PRODUCER_KEY: {
      auto tx = utl::binaryUnpack<Ledger::TxMinerProducerKey>(record.data);
      return tx ? std::optional<uint64_t>(tx.value().walletId) : std::nullopt;
    }
    case Ledger::T_ACCOUNT_RECOVERY: {
      // The recovered account; its recovery set signs (the signers name that set's keys).
      auto tx = utl::binaryUnpack<Ledger::TxAccountRecovery>(record.data);
      return tx ? std::optional<uint64_t>(tx.value().walletId) : std::nullopt;
    }
    case Ledger::T_PROGRAM_CREATE: {
      auto tx = utl::binaryUnpack<Ledger::TxProgramCreate>(record.data);
      return tx ? std::optional<uint64_t>(tx.value().fromWalletId) : std::nullopt;
    }
    case Ledger::T_PROGRAM_CALL: {
      auto tx = utl::binaryUnpack<Ledger::TxProgramCall>(record.data);
      return tx ? std::optional<uint64_t>(tx.value().fromWalletId) : std::nullopt;
    }
    case Ledger::T_CONFIG:
    case Ledger::T_BEACON_CERT:
    case Ledger::T_GENESIS:
      return AccountIds::ID_GENESIS;
    case Ledger::T_BEACON_SEED:
      return std::nullopt; // the beacon key signs it, not an account
    default:
      return std::nullopt;
  }
}

std::string signingMessage(const Operation& op) {
  return op.record.signingMessage(op.networkId);
}

static std::vector<Value> base64All(const std::vector<std::string>& items) {
  std::vector<Value> out;
  for (const auto& item : items) {
    out.emplace_back(toBase64(item));
  }
  return out;
}

static pp::Roe<std::vector<std::string>> fromBase64All(const pp::common::Array* array, const std::string& what) {
  std::vector<std::string> out;
  if (!array) {
    return out;
  }
  for (const auto& value : array->elements) {
    auto bytes = fromBase64(pp::common::asString(value).value_or(""));
    if (!bytes) {
      return pp::Error("Operation file has a malformed " + what);
    }
    out.push_back(std::move(*bytes));
  }
  return out;
}

std::string toJson(const Operation& op) {
  Object record;
  record.setJsonUInt("type", op.record.type);
  record.set("data", toBase64(op.record.data));
  Object signers;
  if (op.signers.account) {
    signers.setJsonUInt("account", *op.signers.account);
  }
  signers.setJsonUInt("minSignatures", op.signers.minSignatures);
  std::vector<Value> keys;
  for (const auto& key : op.signers.publicKeys) {
    keys.emplace_back(toBase64(key));
  }
  signers.set("publicKeys", Object::array(std::move(keys)));
  std::vector<Value> signatures;
  for (const auto& signature : op.signatures) {
    signatures.emplace_back(toBase64(signature));
  }
  Object root;
  root.set("format", kFormat);
  root.setJsonUInt("version", kVersion);
  root.set("networkId", op.networkId);
  root.set("genesisHash", utl::hexEncode(op.genesisHash));
  root.set("kind", kindName(kindOf(op)));
  root.set("record", record);
  root.set("signers", signers);
  root.set("signatures", Object::array(std::move(signatures)));
  if (!op.moreRecords.empty()) {
    std::vector<Value> more;
    for (const auto& extra : op.moreRecords) {
      auto entry = std::make_shared<Object>();
      entry->setJsonUInt("type", extra.type);
      entry->set("data", toBase64(extra.data));
      entry->set("signatures", Object::array(base64All(extra.signatures)));
      more.emplace_back(std::move(entry));
    }
    root.set("moreRecords", Object::array(std::move(more)));
  }
  root.set("notes", op.notes);
  root.set("createdAt", static_cast<int64_t>(op.createdAt));
  if (op.program != 0) {
    root.setJsonUInt("program", op.program);
  }
  if (!op.configBefore.empty()) {
    root.set("configBefore", toBase64(op.configBefore));
  }
  return pp::common::io::objectToJsonString(root, 2) + "\n";
}

/** The signers' account must be the one the chain checks the signatures against. */
static pp::Roe<void> checkSignerAccount(const Ledger::Record& record, const std::optional<uint64_t>& account) {
  const Kind kind = kindOf(record);
  if (kind == Kind::Other) {
    return {};
  }
  const auto expected = signerAccountOf(record);
  if (account == expected) {
    return {};
  }
  return pp::Error("a " + kindName(kind) + " is signed by " +
                   (expected ? "account " + std::to_string(*expected) : std::string("a key set, not an account")) +
                   ", the signers name " +
                   (account ? "account " + std::to_string(*account) : std::string("no account")));
}

pp::Roe<Operation> fromJson(const std::string& json) {
  Object root;
  if (!pp::common::io::objectFromJsonString(root, json)) {
    return pp::Error("Not an operation file: not JSON");
  }
  if (root.getString("format").value_or("") != kFormat) {
    return pp::Error("Not an operation file: format is not " + std::string(kFormat));
  }
  const auto version = root.getNonNegInt("version");
  if (!version || *version != kVersion) {
    return pp::Error("Operation file version " + (version ? std::to_string(*version) : std::string("?")) +
                     " is not supported (this tool reads version " + std::to_string(kVersion) + ")");
  }
  Operation op;
  op.networkId = root.getString("networkId").value_or("");
  if (op.networkId.empty()) {
    return pp::Error("Operation file names no network");
  }
  if (const auto hash = root.getString("genesisHash"); hash && !hash->empty()) {
    op.genesisHash = utl::hexDecode(*hash);
    if (op.genesisHash.size() != utl::SHA256_DIGEST_SIZE) {
      return pp::Error("Operation file genesisHash is not a 32-byte hex hash");
    }
  }
  const Object* record = root.getObject("record");
  if (!record) {
    return pp::Error("Operation file has no record");
  }
  const auto type = record->getNonNegInt("type");
  const auto data = fromBase64(record->getString("data").value_or(""));
  if (!type || *type > UINT16_MAX || !data) {
    return pp::Error("Operation file record is malformed");
  }
  op.record.type = static_cast<uint16_t>(*type);
  op.record.data = *data;
  if (!op.record.decode()) {
    return pp::Error("Operation file record does not decode as a type " + std::to_string(*type) + " transaction");
  }
  const Object* signers = root.getObject("signers");
  if (!signers) {
    return pp::Error("Operation file names no signers");
  }
  if (signers->contains("account")) {
    op.signers.account = signers->getNonNegInt("account");
    if (!op.signers.account) {
      return pp::Error("Operation file signers.account is not an account id");
    }
  }
  const auto minSignatures = signers->getNonNegInt("minSignatures");
  const auto* keys = signers->getArray("publicKeys");
  if (!minSignatures || *minSignatures == 0 || !keys) {
    return pp::Error("Operation file signers are malformed");
  }
  op.signers.minSignatures = static_cast<uint32_t>(*minSignatures);
  for (const auto& value : keys->elements) {
    auto key = fromBase64(pp::common::asString(value).value_or(""));
    if (!key || key->size() != utl::kMlDsaPublicKeyBytes) {
      return pp::Error("Operation file has a signer key that is not an ML-DSA-65 public key");
    }
    op.signers.publicKeys.push_back(*key);
  }
  if (op.signers.minSignatures > op.signers.publicKeys.size()) {
    return pp::Error("Operation file needs more signatures than it has signers");
  }
  if (auto ok = checkSignerAccount(op.record, op.signers.account); !ok) {
    return pp::Error("Operation file: " + ok.error().message);
  }
  if (const auto* signatures = root.getArray("signatures")) {
    for (const auto& value : signatures->elements) {
      auto signature = fromBase64(pp::common::asString(value).value_or(""));
      if (!signature) {
        return pp::Error("Operation file has a malformed signature");
      }
      op.signatures.push_back(*signature);
    }
  }
  const Kind recordKind = kindOf(op.record);
  if (const auto* more = root.getArray("moreRecords")) {
    if (recordKind != Kind::Genesis && recordKind != Kind::Transfer) {
      return pp::Error("Operation file: only a genesis or a batch of transfers carries more records");
    }
    if (recordKind == Kind::Transfer && (more->elements.empty() || more->elements.size() >= kMaxBatchTransfers)) {
      return pp::Error("Operation file: a batch carries 2 to " + std::to_string(kMaxBatchTransfers) + " transfers");
    }
    for (const auto& value : more->elements) {
      const Object* entry = pp::common::asObject(value);
      const auto moreType = entry ? entry->getNonNegInt("type") : std::nullopt;
      const auto moreData = entry ? fromBase64(entry->getString("data").value_or("")) : std::nullopt;
      if (!moreType || *moreType > UINT16_MAX || !moreData) {
        return pp::Error("Operation file has a malformed record in moreRecords");
      }
      Ledger::Record extra;
      extra.type = static_cast<uint16_t>(*moreType);
      extra.data = *moreData;
      if (recordKind == Kind::Genesis) {
        // Block 0 creates the system accounts and miners, each signed by the genesis account.
        if (extra.type != Ledger::T_NEW_USER || !extra.decode() || signerAccountOf(extra) != AccountIds::ID_GENESIS) {
          return pp::Error("Operation file: a genesis's more records are accounts the genesis account creates");
        }
      } else {
        // A batch: transfers from the same account, each a distinct transaction.
        if (extra.type != Ledger::T_DEFAULT || !extra.decode() || kindOf(extra) != Kind::Transfer ||
            signerAccountOf(extra) != op.signers.account) {
          return pp::Error("Operation file: a batch's more records are transfers from its account");
        }
        const bool repeated = extra.data == op.record.data ||
                              std::any_of(op.moreRecords.begin(), op.moreRecords.end(),
                                          [&extra](const Ledger::Record& r) { return r.data == extra.data; });
        if (repeated) {
          return pp::Error("Operation file: a batch carries the same transfer twice");
        }
      }
      auto signatures = fromBase64All(entry->getArray("signatures"), "signature");
      if (!signatures) {
        return signatures.error();
      }
      extra.signatures = std::move(signatures.value());
      op.moreRecords.push_back(std::move(extra));
    }
  }
  op.kind = kindOf(op);
  if (const auto claimed = root.getString("kind"); !claimed || kindFromName(*claimed) != op.kind) {
    return pp::Error("Operation file says it is a " + claimed.value_or("?") + ", its records make a " +
                     kindName(op.kind));
  }
  op.notes = root.getString("notes").value_or("");
  op.createdAt = root.getOrDefault("createdAt", int64_t{0});
  op.program = root.getNonNegInt("program").value_or(0);
  if (op.program != 0 && op.kind != Kind::ProgramCall) {
    return pp::Error("Operation file: only a program call names a program");
  }
  if (auto before = root.getString("configBefore")) {
    auto bytes = fromBase64(*before);
    if (!bytes) {
      return pp::Error("Operation file: configBefore is not base64");
    }
    if (op.kind != Kind::ConfigUpdate) {
      return pp::Error("Operation file: only a config update names the config it replaces");
    }
    if (!utl::binaryUnpack<BlockChainConfig>(bytes.value())) {
      return pp::Error("Operation file: configBefore is not a config");
    }
    op.configBefore = std::move(bytes.value());
  }
  return op;
}

pp::Roe<Operation> load(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return pp::Error("Cannot read " + path);
  }
  std::ostringstream text;
  text << in.rdbuf();
  auto op = fromJson(text.str());
  if (!op) {
    return pp::Error(path + ": " + op.error().message);
  }
  return op;
}

pp::Roe<void> save(const Operation& op, const std::string& path, bool overwrite) {
  const std::string json = toJson(op);
  if (!overwrite) {
    return utl::writeToNewFile(path, json);
  }
  const std::string temp = path + ".tmp";
  std::error_code ec;
  std::filesystem::remove(temp, ec);
  if (auto written = utl::writeToNewFile(temp, json); !written) {
    return written;
  }
  std::filesystem::rename(temp, path, ec);
  if (ec) {
    return pp::Error("Cannot replace " + path + ": " + ec.message());
  }
  return {};
}

std::string fingerprint(const std::string& publicKey) {
  return program::fingerprintOf(publicKey);
}

SignatureCheck check(const Operation& op) {
  SignatureCheck result;
  result.needed = op.signers.minSignatures;
  const auto& keys = op.signers.publicKeys;
  std::vector<bool> signedAll(keys.size(), true);
  for (const auto& part : partsOf(op)) {
    const auto matched = matchSignatures(keys, part.record->signingMessage(op.networkId), *part.signatures);
    std::vector<bool> signedThis(keys.size(), false);
    for (const auto& key : matched) {
      if (key) {
        signedThis[*key] = true;
      } else {
        ++result.invalid;
      }
    }
    for (size_t i = 0; i < keys.size(); ++i) {
      signedAll[i] = signedAll[i] && signedThis[i];
    }
  }
  for (size_t i = 0; i < keys.size(); ++i) {
    if (signedAll[i]) {
      result.signedBy.push_back(keys[i]);
    }
  }
  return result;
}

pp::Roe<std::string> sign(Operation& op, const std::string& privateKey) {
  if (auto network = checkConfigNetwork(op); !network) {
    return network.error();
  }
  const std::string message = signingMessage(op);
  auto signature = utl::mlDsaSign(privateKey, message);
  if (!signature) {
    return pp::Error("Cannot sign: " + signature.error().message);
  }
  std::optional<size_t> key;
  for (size_t i = 0; i < op.signers.publicKeys.size() && !key; ++i) {
    if (utl::mlDsaVerify(op.signers.publicKeys[i], message, signature.value())) {
      key = i;
    }
  }
  if (!key) {
    return pp::Error("This key is not one of the operation's signers");
  }
  const std::string& publicKey = op.signers.publicKeys[*key];
  const auto already = check(op);
  if (std::find(already.signedBy.begin(), already.signedBy.end(), publicKey) != already.signedBy.end()) {
    return pp::Error("This key has signed already (" + fingerprint(publicKey) + ")");
  }
  // Every record this key has not signed yet.
  for (const auto& part : partsOf(op)) {
    const std::string partMessage = part.record->signingMessage(op.networkId);
    const auto matched = matchSignatures(op.signers.publicKeys, partMessage, *part.signatures);
    if (std::find(matched.begin(), matched.end(), std::optional<size_t>(*key)) != matched.end()) {
      continue;
    }
    auto partSignature = part.record == &op.record ? signature : utl::mlDsaSign(privateKey, partMessage);
    if (!partSignature) {
      return pp::Error("Cannot sign: " + partSignature.error().message);
    }
    part.signatures->push_back(partSignature.value());
  }
  return publicKey;
}

pp::Roe<Operation> merge(const std::vector<Operation>& copies) {
  if (copies.empty()) {
    return pp::Error("Nothing to merge");
  }
  auto sameRecords = [](const Operation& a, const Operation& b) {
    if (a.record.type != b.record.type || a.record.data != b.record.data ||
        a.moreRecords.size() != b.moreRecords.size()) {
      return false;
    }
    for (size_t i = 0; i < a.moreRecords.size(); ++i) {
      if (a.moreRecords[i].type != b.moreRecords[i].type || a.moreRecords[i].data != b.moreRecords[i].data) {
        return false;
      }
    }
    return true;
  };
  Operation merged = copies.front();
  for (size_t i = 1; i < copies.size(); ++i) {
    const Operation& other = copies[i];
    const std::string copy = "Copy " + std::to_string(i + 1);
    if (other.networkId != merged.networkId || other.genesisHash != merged.genesisHash || !sameRecords(other, merged) ||
        !(other.signers == merged.signers) || other.notes != merged.notes || other.createdAt != merged.createdAt) {
      return pp::Error(copy + " is a different operation: only signatures may differ");
    }
    // Unsigned, but what a signer is shown. A copy saved by a tool that does not read the field carries none.
    for (const auto& [field, differs] : {std::pair{"program", other.program != merged.program},
                                         std::pair{"configBefore", other.configBefore != merged.configBefore}}) {
      if (differs) {
        return pp::Error(copy + "'s " + field + " differs from copy 1's: only signatures may differ. A copy saved by " +
                         "a tool that does not read " + field + " carries none: sign the original with a current tool");
      }
    }
    merged.signatures.insert(merged.signatures.end(), other.signatures.begin(), other.signatures.end());
    for (size_t r = 0; r < merged.moreRecords.size(); ++r) {
      auto& into = merged.moreRecords[r].signatures;
      const auto& from = other.moreRecords[r].signatures;
      into.insert(into.end(), from.begin(), from.end());
    }
  }
  for (const auto& part : partsOf(merged)) {
    *part.signatures =
        validSignatures(merged.signers.publicKeys, part.record->signingMessage(merged.networkId), *part.signatures);
  }
  return merged;
}

pp::Roe<void> checkConfigNetwork(const Operation& op) {
  if (op.kind != Kind::ConfigUpdate) {
    return {};
  }
  auto tx = utl::binaryUnpack<Ledger::TxConfig>(op.record.data);
  GenesisAccountMeta meta;
  if (!tx || !meta.ltsFromString(tx.value().meta)) {
    return pp::Error("The config update does not decode");
  }
  if (meta.config.networkId != op.networkId) {
    return pp::Error("This config update names network '" + meta.config.networkId + "', and the file is for '" +
                     op.networkId + "': a config update keeps the network id; not signed or sent");
  }
  return {};
}

pp::Roe<std::vector<Ledger::Record>> signedRecords(const Operation& op) {
  if (auto network = checkConfigNetwork(op); !network) {
    return network.error();
  }
  const auto checked = check(op);
  if (!checked.complete()) {
    return pp::Error("Signed by " + std::to_string(checked.signedBy.size()) + " of the " +
                     std::to_string(checked.needed) + " needed");
  }
  std::vector<Ledger::Record> out;
  for (const auto& part : partsOf(op)) {
    Ledger::Record record = *part.record;
    record.signatures =
        validSignatures(op.signers.publicKeys, part.record->signingMessage(op.networkId), *part.signatures);
    out.push_back(std::move(record));
  }
  return out;
}

pp::Roe<Ledger::Record> signedRecord(const Operation& op) {
  auto records = signedRecords(op);
  if (!records) {
    return records.error();
  }
  return records.value().front();
}

std::string groupDigits(uint64_t value) {
  std::string digits = std::to_string(value);
  for (int i = static_cast<int>(digits.size()) - 3; i > 0; i -= 3) {
    digits.insert(static_cast<size_t>(i), ",");
  }
  return digits;
}

std::string baseUnitsText(uint64_t value, uint64_t tokenId) {
  return groupDigits(value) + (tokenId ? " of token " + std::to_string(tokenId) : "");
}

pp::Roe<Summary> summarize(const Operation& op, const std::optional<ConfigBaseline>& against,
                           const AmountText& amountText) {
  const AmountText amount = amountText ? amountText : AmountText(baseUnitsText);
  auto typed = op.record.decode();
  if (!typed) {
    return pp::Error("The record does not decode: " + typed.error().message);
  }
  Summary s;
  const Kind kind = kindOf(op);
  std::visit([&s](const auto& tx) { windowOf(tx, s); }, typed.value());
  switch (kind) {
    case Kind::Transfer: {
      const auto& tx = std::get<Ledger::TxDefault>(typed.value());
      s.title = "Transfer";
      s.headline = "Send " + amount(tx.amount, tx.tokenId) + " from " + accountName(tx.fromWalletId) + " to " +
                   accountName(tx.toWalletId);
      s.lines = {{"From", accountName(tx.fromWalletId)},
                 {"To", accountName(tx.toWalletId)},
                 {"Amount", amount(tx.amount, tx.tokenId)},
                 {"Fee", amount(tx.fee, 0)}};
      break;
    }
    case Kind::Batch: {
      std::vector<Ledger::TxDefault> all{std::get<Ledger::TxDefault>(typed.value())};
      for (const auto& extra : op.moreRecords) {
        auto tx = utl::binaryUnpack<Ledger::TxDefault>(extra.data);
        if (!tx) {
          return pp::Error("A transfer of the batch does not decode");
        }
        all.push_back(tx.value());
      }
      s.title = std::to_string(all.size()) + " transfers from " + accountName(all.front().fromWalletId);
      std::map<uint64_t, uint64_t> totals;
      uint64_t fees = 0;
      for (const auto& tx : all) {
        s.lines.emplace_back("To " + accountName(tx.toWalletId), amount(tx.amount, tx.tokenId));
        totals[tx.tokenId] += tx.amount;
        fees += tx.fee;
      }
      std::string sums;
      for (const auto& [token, total] : totals) {
        s.lines.emplace_back("Total", amount(total, token));
        sums += (sums.empty() ? "" : " and ") + amount(total, token);
      }
      s.headline = "Send " + std::to_string(all.size()) + " transfers from " + accountName(all.front().fromWalletId) +
                   ", " + sums + " in all";
      s.lines.emplace_back("Fees, all", amount(fees, 0));
      if (!all.front().meta.empty()) {
        s.lines.emplace_back("Each carries", std::to_string(all.front().meta.size()) + " bytes of metadata");
        markDetail(s);
      }
      break;
    }
    case Kind::Mint: {
      const auto& tx = std::get<Ledger::TxDefault>(typed.value());
      s.title = "Mint new tokens to the reserve";
      // The record's own token: a file naming another is shown with it, never as the native one.
      s.headline = "Mint " + amount(tx.amount, tx.tokenId) + " new tokens to the Reserve";
      s.lines = {{"Amount", amount(tx.amount, tx.tokenId)}, {"Fee", amount(tx.fee, 0)}};
      break;
    }
    case Kind::NewAccount: {
      const auto& tx = std::get<Ledger::TxNewUser>(typed.value());
      s.title = "Create an account";
      s.headline = "Create " + accountName(tx.toWalletId) + ", with " + amount(tx.amount, 0) + " from " +
                   accountName(tx.fromWalletId);
      s.lines = {{"Account", accountName(tx.toWalletId)},
                 {"Funded by", accountName(tx.fromWalletId)},
                 {"Amount", amount(tx.amount, 0)},
                 {"Fee", amount(tx.fee, 0)}};
      UserAccount account;
      if (account.ltsFromString(tx.meta)) {
        s.lines.emplace_back("Its keys", keysLine(account.wallet.publicKeys, account.wallet.minSignatures));
        if (!account.wallet.domain.empty()) {
          s.lines.emplace_back("Its domain", account.wallet.domain + " (its token's symbol; never changed)");
        }
      } else {
        s.lines.emplace_back("Its keys", "(the account record does not decode)");
      }
      break;
    }
    case Kind::AccountUpdate: {
      const auto& tx = std::get<Ledger::TxUserUpdate>(typed.value());
      s.title = "Update an account: its keys, its recovery";
      UserAccount account;
      if (!account.ltsFromString(tx.meta)) {
        return pp::Error("The account update does not decode");
      }
      s.headline = "Set " + accountName(tx.walletId) + "'s keys to " +
                   keyCount(account.wallet.publicKeys.size(), account.wallet.minSignatures) +
                   (account.wallet.recovery.hasSet()
                        ? ", with a recovery set of " +
                              keyCount(account.wallet.recovery.publicKeys.size(), account.wallet.recovery.minSignatures)
                        : ", with no recovery set");
      s.lines = {{"Account", accountName(tx.walletId)},
                 {"Its keys from then on", keysLine(account.wallet.publicKeys, account.wallet.minSignatures)}};
      if (const auto& r = account.wallet.recovery; r.hasSet()) {
        s.lines.emplace_back("Its recovery set", recoveryLine(r.publicKeys, r.minSignatures, r.delaySeconds));
      }
      s.lines.emplace_back("Fee", amount(tx.fee, 0));
      break;
    }
    case Kind::ProgramCreate: {
      const auto& tx = std::get<Ledger::TxProgramCreate>(typed.value());
      const program::Program* program = program::Registry::builtIn().find(tx.program);
      const std::string name = program && !program->name().empty() ? program->name() : "";
      s.title = name.empty() ? "Make an account that runs program " + std::to_string(tx.program)
                             : "Make a " + name + " account";
      s.headline =
          (name.empty() ? "Make " + accountName(tx.toWalletId) + ", running program " + std::to_string(tx.program)
                        : "Make " + accountName(tx.toWalletId) + ", a " + name + " account") +
          ", with " + amount(tx.amount, 0) + " from " + accountName(tx.fromWalletId);
      s.lines = {{"Account", accountName(tx.toWalletId)},
                 {"Program", std::to_string(tx.program) + (name.empty() ? " (not one this tool knows)" : ", " + name)},
                 {"Made and funded by", accountName(tx.fromWalletId)},
                 {"Amount", amount(tx.amount, 0)},
                 {"Of it held", amount(tx.held, 0)},
                 {"If it ends, its balances go to", accountName(tx.onEnd)},
                 {"Capacity (bytes)", groupDigits(tx.capacity)},
                 {"Fee", amount(tx.fee, 0)}};
      const program::Lines terms = program ? program->describeTerms(tx.meta, amount) : program::Lines{};
      if (terms.empty()) {
        s.lines.emplace_back(
            "Terms", std::to_string(tx.meta.size()) + " bytes" + (program ? " that do not read as its terms" : ""));
      }
      for (const auto& [label, value] : terms) {
        s.lines.emplace_back("Terms: " + label, value);
      }
      break;
    }
    case Kind::ProgramCall: {
      const auto& tx = std::get<Ledger::TxProgramCall>(typed.value());
      const program::Program* program = op.program ? program::Registry::builtIn().find(op.program) : nullptr;
      const program::Lines call = program ? program->describeCall(tx.method, tx.meta, amount) : program::Lines{};
      s.title = "Call a program account";
      // The signed method number, always; a name only as the file's reading: the program is the creator's word,
      // unsigned, and method numbers overlap across programs.
      std::string method = "method " + std::to_string(tx.method);
      for (const auto& [label, value] : call) {
        if (label == "Method") {
          method += " (the file says: " + program->name() + " " + value + ")";
          break;
        }
      }
      s.headline = "Call " + accountName(tx.toWalletId) + " from " + accountName(tx.fromWalletId) + ": " + method +
                   ", paying " + amount(tx.amount, 0) + " into it";
      s.lines = {{"Account", accountName(tx.toWalletId)}, {"Called by", accountName(tx.fromWalletId)}};
      if (call.empty()) {
        s.lines.emplace_back("Method", std::to_string(tx.method));
        s.lines.emplace_back("Arguments", std::to_string(tx.meta.size()) + " bytes");
      } else {
        // The creator's word for the program: checked against the node on submit.
        s.lines.emplace_back("Program (as the creator says)", std::to_string(op.program) + ", " + program->name());
        for (const auto& [label, value] : call) {
          // The signed number beside the name read under the creator's program, so the line states no unsigned
          // reading as fact.
          s.lines.emplace_back(
              label, label == "Method" ? std::to_string(tx.method) + " (the file says: " + value + ")" : value);
        }
      }
      s.lines.emplace_back("Paid into it", amount(tx.amount, 0));
      if (!tx.newAccountIds.empty()) {
        std::string ids;
        for (uint64_t id : tx.newAccountIds) {
          ids += (ids.empty() ? "" : ", ") + std::to_string(id);
        }
        s.lines.emplace_back("Ids for the accounts it may make", ids);
        markDetail(s);
      }
      s.lines.emplace_back("Fee", amount(tx.fee, 0));
      break;
    }
    case Kind::DomainAssign: {
      const auto& tx = std::get<Ledger::TxDomainAssign>(typed.value());
      s.title = "Give an account its domain";
      s.headline = "Give " + accountName(tx.walletId) + " the domain " + tx.domain;
      s.lines = {{"Account", accountName(tx.walletId)},
                 {"Its domain", tx.domain + " (its token's symbol; never changed)"},
                 {"Fee (from the registrar)", amount(tx.fee, 0)}};
      break;
    }
    case Kind::MinerProducerKey: {
      const auto& tx = std::get<Ledger::TxMinerProducerKey>(typed.value());
      if (tx.producerKey.empty()) {
        s.title = "Clear a miner's producer key";
        s.headline = "Clear " + accountName(tx.walletId) + "'s producer key: its own keys sign its blocks again";
        s.lines = {{"Account", accountName(tx.walletId)},
                   {"From then on", "the account's own keys sign its blocks and sign-ins again"}};
      } else {
        s.title = "Certify a miner's producer key";
        s.headline = "Let one producer key sign " + accountName(tx.walletId) + "'s blocks and sign-ins";
        s.lines = {{"Account", accountName(tx.walletId)},
                   {"Producer key", keysLine({tx.producerKey}, 1)},
                   {"From then on",
                    "it alone signs the account's blocks and sign-ins (from the next block); it cannot move funds "
                    "or change the account"}};
      }
      s.lines.emplace_back("Fee (from the account)", amount(tx.fee, 0));
      break;
    }
    case Kind::AccountRecovery: {
      const auto& tx = std::get<Ledger::TxAccountRecovery>(typed.value());
      AccountRecoveryAction action;
      if (!action.ltsFromString(tx.meta)) {
        return pp::Error("The account recovery does not decode");
      }
      s.lines = {{"Account", accountName(tx.walletId)}};
      switch (action.kind) {
        case AccountRecoveryAction::ANNOUNCE:
          s.title = "Recover an account: new keys, the account frozen until then";
          s.headline = "Recover " + accountName(tx.walletId) + " with new keys, " +
                       keyCount(action.publicKeys.size(), action.minSignatures) + "; the account is frozen until then";
          s.lines.emplace_back("Its keys from then on", keysLine(action.publicKeys, action.minSignatures));
          s.lines.emplace_back("They take over", "at the first epoch start after the account's recovery delay");
          s.lines.emplace_back("Meanwhile",
                               "the account is frozen: its keys sign nothing; only its recovery set can "
                               "withdraw this");
          break;
        case AccountRecoveryAction::WITHDRAW:
          s.title = "Withdraw an account's recovery";
          s.headline = "Withdraw the recovery of " + accountName(tx.walletId) + ": its keys sign again";
          s.lines.emplace_back("Its keys", "as they are: they sign again");
          break;
        case AccountRecoveryAction::CHANGE:
          s.title = "Change an account's recovery set";
          s.headline = action.publicKeys.empty() ? "Remove " + accountName(tx.walletId) + "'s recovery set"
                                                 : "Set " + accountName(tx.walletId) + "'s recovery set to " +
                                                       keyCount(action.publicKeys.size(), action.minSignatures);
          s.lines.emplace_back("Its recovery set from then on",
                               action.publicKeys.empty()
                                   ? "none: if its keys are lost, so is the account"
                                   : recoveryLine(action.publicKeys, action.minSignatures, action.delaySeconds));
          break;
        default:
          return pp::Error("Unknown account recovery action " + std::to_string(action.kind));
      }
      s.lines.emplace_back("Signed by", "the account's recovery set");
      markDetail(s);
      s.lines.emplace_back("Fee (from the account)", amount(tx.fee, 0));
      break;
    }
    case Kind::ConfigUpdate: {
      const auto& tx = std::get<Ledger::TxConfig>(typed.value());
      s.title = "Change the chain's config (from the next epoch)";
      GenesisAccountMeta meta;
      if (!meta.ltsFromString(tx.meta)) {
        return pp::Error("The config update does not decode");
      }
      // Every setting it signs, always: a baseline only marks what differs from it, so nothing signed can hide.
      std::optional<ConfigBaseline> base = against;
      if (!base && !op.configBefore.empty()) {
        auto before = utl::binaryUnpack<BlockChainConfig>(op.configBefore);
        if (!before) {
          return pp::Error("The config it replaces does not decode");
        }
        base = ConfigBaseline{};
        base->meta.config = before.value();
        base->whose = "the config its creator gives in the file (configBefore): not signed, not checked here";
      }
      // Each config twice, line for line: as shown (the caller's text) and exact (base units). What changed is
      // decided on the exact lines, so a caller whose text is the same for two values hides no change.
      Summary will;
      describeConfig(meta.config, will, amount);
      Summary willExact;
      describeConfig(meta.config, willExact, baseUnitsText);
      // Only a baseline from the chain (full) may fold a setting as detail: the file's own configBefore is its
      // author's word, and a changed value copied into it must not hide the change.
      const bool fromChain = base && base->full;
      size_t changed = 0;
      if (!base) {
        s.headline =
            "Change the chain's config from the next epoch: every setting it signs is listed; "
            "the file names no config to compare them with";
        s.lines = std::move(will.lines);
        s.lines.emplace_back("Compared against",
                             "nothing: run `op show FILE --genesis-hash H` with a node of your own "
                             "to see it against the config in force");
      } else {
        Summary was;
        describeConfig(base->meta.config, was, amount);
        Summary wasExact;
        describeConfig(base->meta.config, wasExact, baseUnitsText);
        auto mark = [&changed](const std::string& old, const std::string& now) {
          ++changed;
          return old + " → " + now + "  [changed]";
        };
        auto at = [](const Summary& exact, const std::string& label) {
          const auto found =
              std::find_if(exact.lines.begin(), exact.lines.end(), [&](const auto& l) { return l.first == label; });
          return static_cast<size_t>(found - exact.lines.begin());
        };
        for (size_t i = 0; i < will.lines.size(); ++i) {
          const auto& [label, value] = will.lines[i];
          const size_t old = at(wasExact, label);
          if (old == wasExact.lines.size()) {
            s.lines.emplace_back(label, mark("(none)", value));
          } else {
            const bool same = wasExact.lines[old].second == willExact.lines[i].second;
            s.lines.emplace_back(label, same ? value : mark(was.lines[old].second, value));
            if (fromChain && same) {
              markDetail(s); // as in force: nothing to decide on
            }
          }
        }
        for (size_t i = 0; i < was.lines.size(); ++i) {
          if (at(willExact, wasExact.lines[i].first) == willExact.lines.size()) {
            s.lines.emplace_back(was.lines[i].first, mark(was.lines[i].second, "(none)"));
          }
        }
        s.lines.emplace_back("Compared against", base->whose);
        s.lines.emplace_back("Settings changed", std::to_string(changed));
      }
      bool keysChanged = false;
      bool attachmentChanged = false;
      const auto& wallet = meta.genesis.wallet;
      std::string keys = keysLine(wallet.publicKeys, wallet.minSignatures);
      std::string attachment = bytesLine(meta.genesis.meta);
      if (fromChain) {
        const auto& oldWallet = base->meta.genesis.wallet;
        if (oldWallet.publicKeys != wallet.publicKeys || oldWallet.minSignatures != wallet.minSignatures) {
          keys = keysLine(oldWallet.publicKeys, oldWallet.minSignatures) + " → " + keys + "  [changed]";
          keysChanged = true;
        }
        attachmentChanged = base->meta.genesis.meta != meta.genesis.meta;
        attachment = base->meta.genesis.meta == meta.genesis.meta
                         ? attachment + ", as in force"
                         : bytesLine(base->meta.genesis.meta) + " → " + attachment + "  [changed]";
      } else {
        keys += " (not compared)";
        attachment += " (not compared)";
      }
      // A config update replaces the admin keys and the genesis account's attachment too, not only the config.
      s.lines.emplace_back("Admin keys", keys);
      if (fromChain && !keysChanged) {
        markDetail(s);
      }
      s.lines.emplace_back("Genesis account attachment", attachment);
      if (fromChain && !attachmentChanged) {
        markDetail(s);
      }
      if (fromChain) {
        const size_t all = changed + (keysChanged ? 1 : 0) + (attachmentChanged ? 1 : 0);
        // Who controls the chain is named, not only counted.
        s.headline = "Change the chain's config from the next epoch: " + std::to_string(all) +
                     (all == 1 ? " change" : " changes") + " against the config in force" +
                     (!keysChanged ? ""
                      : all == 1   ? ", which replaces the admin keys"
                                   : ", one replaces the admin keys");
      } else if (base) {
        s.headline =
            "Change the chain's config from the next epoch: compared only against the config the file "
            "names (its creator's word, not checked); every setting it signs is listed";
      }
      break;
    }
    case Kind::BeaconCertificate: {
      const auto& tx = std::get<Ledger::TxBeaconCert>(typed.value());
      s.title = "Certify a new beacon key";
      BeaconCertificate cert;
      if (!cert.ltsFromString(tx.meta)) {
        return pp::Error("The beacon certificate does not decode");
      }
      s.lines = {{"Generation", std::to_string(cert.generation)},
                 {"Beacon key", fingerprint(cert.publicKey)},
                 {"Cutover", cert.hasCutover()
                                 ? "block " + std::to_string(cert.cutoverHeight) + " (blocks after it are dropped)"
                                 : "none"},
                 {"Dial hints", std::to_string(cert.dialHints.size())}};
      markDetail(s);
      s.lines.emplace_back("Seed anchor", cert.hasSeedChain() ? utl::hexEncode(cert.seedAnchor) + ", epoch " +
                                                                    std::to_string(cert.seedAnchorEpoch) + ", " +
                                                                    std::to_string(cert.seedChainLength) + " epochs"
                                                              : "none");
      s.headline = "Certify beacon key " + fingerprint(cert.publicKey) + " as generation " +
                   std::to_string(cert.generation) +
                   (cert.hasCutover() ? ", dropping the blocks after " + std::to_string(cert.cutoverHeight) : "");
      break;
    }
    case Kind::Recovery: {
      const auto& tx = std::get<Ledger::TxRecovery>(typed.value());
      s.title = "Replace the admin keys (recovery)";
      RecoveryAnnouncement announcement;
      if (!announcement.ltsFromString(tx.meta)) {
        return pp::Error("The recovery announcement does not decode");
      }
      s.lines = {{"New admin keys", keysLine(announcement.adminPublicKeys, announcement.adminMinSignatures)}};
      s.headline = "Replace the admin keys with " +
                   keyCount(announcement.adminPublicKeys.size(), announcement.adminMinSignatures) +
                   " (the recovery set acting)";
      break;
    }
    case Kind::Genesis: {
      const auto& tx = std::get<Ledger::TxGenesis>(typed.value());
      s.title = "Start the chain (genesis)";
      GenesisAccountMeta meta;
      if (!meta.ltsFromString(tx.meta)) {
        return pp::Error("The genesis record does not decode");
      }
      s.headline = "Start network " + meta.config.networkId + " on " +
                   utl::formatTimestampLocal(meta.config.genesisTime) + ", with " +
                   std::to_string(op.moreRecords.size()) + (op.moreRecords.size() == 1 ? " account" : " accounts") +
                   " besides its own";
      s.lines.emplace_back("Starts", utl::formatTimestampLocal(meta.config.genesisTime));
      describeConfig(meta.config, s, amount);
      s.lines.emplace_back("Admin keys", keysLine(meta.genesis.wallet.publicKeys, meta.genesis.wallet.minSignatures));
      if (!meta.genesis.wallet.domain.empty()) {
        s.lines.emplace_back("The native token's symbol",
                             meta.genesis.wallet.domain + " (the genesis account's domain)");
      }
      const auto& recovery = meta.authority.recovery;
      s.lines.emplace_back("Recovery keys", keysLine(recovery.publicKeys, recovery.minSignatures) + "; takes effect " +
                                                std::to_string(recovery.delayEpochs) + " epoch(s) after announcing");
      s.lines.emplace_back("Beacon key (generation " + std::to_string(meta.authority.beacon.generation) + ")",
                           fingerprint(meta.authority.beacon.publicKey));
      for (const auto& extra : op.moreRecords) {
        auto account = utl::binaryUnpack<Ledger::TxNewUser>(extra.data);
        UserAccount created;
        if (!account || !created.ltsFromString(account.value().meta)) {
          return pp::Error("A genesis account record does not decode");
        }
        const uint64_t id = account.value().toWalletId;
        const bool miner = created.wallet.miner.registered;
        std::string line = keysLine(created.wallet.publicKeys, created.wallet.minSignatures);
        if (account.value().amount > 0) {
          line = amount(account.value().amount, 0) + (miner ? " staked; keys " : "; keys ") + line;
        }
        if (!created.wallet.domain.empty()) {
          line = created.wallet.domain + "; " + line;
        }
        if (created.wallet.miner.hasProducerKey()) {
          line += "; producer key " + keysLine({created.wallet.miner.producerKey}, 1);
        }
        s.lines.emplace_back(miner ? "Miner " + std::to_string(id) : accountName(id), line);
      }
      break;
    }
    case Kind::Other:
      s.title = "Transaction of type " + std::to_string(op.record.type);
      s.headline = "A transaction of type " + std::to_string(op.record.type) + ", which this tool cannot read";
      break;
  }
  // The network first, said once: a genesis or a config update lists its config's network among the settings, and
  // when that is the file's own it moves up rather than being said twice. It never folds: the signature binds it.
  const auto own = std::find_if(s.lines.begin(), s.lines.end(), [&op](const auto& line) {
    return line.first == "Network" && line.second == op.networkId;
  });
  size_t above = 0;
  if (own == s.lines.end()) {
    s.lines.insert(s.lines.begin(), {"Network", op.networkId});
    above = 1;
  } else {
    const size_t at = static_cast<size_t>(own - s.lines.begin());
    std::rotate(s.lines.begin(), own, own + 1);
    s.detail.erase(std::remove(s.detail.begin(), s.detail.end(), at), s.detail.end());
    for (auto& index : s.detail) {
      index += index < at ? 1 : 0;
    }
  }
  if (auto network = checkConfigNetwork(op); !network) {
    // First, above everything: this tool neither signs nor submits it.
    s.title = "REFUSED: " + s.title;
    s.headline = "REFUSED, not for this network: " + s.headline;
    s.lines.insert(s.lines.begin(), {"NOT FOR THIS NETWORK", network.error().message});
    ++above;
  }
  for (auto& index : s.detail) {
    index += above;
  }
  return s;
}

Window windowFrom(int64_t now, int64_t validForSeconds) {
  Window window;
  window.from = now - 60;
  window.until = window.from + validForSeconds;
  return window;
}

namespace {

Operation start(const Common& common) {
  Operation op;
  op.networkId = common.networkId;
  op.genesisHash = common.genesisHash;
  op.signers = common.signers;
  op.notes = common.notes;
  op.createdAt = common.createdAt;
  return op;
}

template <typename Tx>
void stamp(Tx& tx, const Common& common) {
  tx.idempotentId = common.idempotentId ? common.idempotentId : randomNonZero();
  tx.validationTsMin = common.window.from;
  tx.validationTsMax = common.window.until;
}

pp::Roe<void> checkCommon(const Common& common, bool needsAccount) {
  if (common.networkId.empty()) {
    return pp::Error("No network id");
  }
  if (common.signers.publicKeys.empty() || common.signers.minSignatures == 0 ||
      common.signers.minSignatures > common.signers.publicKeys.size()) {
    return pp::Error("The signers need at least one key, and no more signatures than keys");
  }
  if (needsAccount && !common.signers.account) {
    return pp::Error("The signers' account is not given");
  }
  if (common.window.until <= common.window.from) {
    return pp::Error("The validity window is empty");
  }
  return {};
}

} // namespace

pp::Roe<Operation> transfer(const Common& common, uint64_t to, uint64_t amount, uint64_t fee, uint64_t tokenId,
                            const std::string& meta) {
  if (auto ok = checkCommon(common, true); !ok) {
    return ok.error();
  }
  Ledger::TxDefault tx;
  tx.tokenId = tokenId;
  tx.fromWalletId = *common.signers.account;
  tx.toWalletId = to;
  tx.amount = amount;
  tx.fee = fee;
  tx.meta = meta;
  stamp(tx, common);
  Operation op = start(common);
  op.record.type = Ledger::T_DEFAULT;
  op.record.data = utl::binaryPack(tx);
  op.kind = kindOf(op.record);
  return op;
}

pp::Roe<Operation> transfers(const Common& common, const std::vector<Payment>& payments, uint64_t feeEach,
                             const std::string& meta) {
  if (auto ok = checkCommon(common, true); !ok) {
    return ok.error();
  }
  if (payments.size() < 2 || payments.size() > kMaxBatchTransfers) {
    return pp::Error("A batch carries 2 to " + std::to_string(kMaxBatchTransfers) + " transfers");
  }
  const uint64_t from = *common.signers.account;
  Operation op = start(common);
  for (size_t i = 0; i < payments.size(); ++i) {
    const Payment& p = payments[i];
    if (p.amount == 0 || p.to == from) {
      return pp::Error("Transfer " + std::to_string(i + 1) + " of the batch: " +
                       (p.amount == 0 ? "an amount above 0" : "it cannot go to the account it comes from"));
    }
    if (from == AccountIds::ID_GENESIS && p.to == AccountIds::ID_RESERVE) {
      return pp::Error("A mint is not batched");
    }
    Ledger::TxDefault tx;
    tx.tokenId = p.tokenId;
    tx.fromWalletId = from;
    tx.toWalletId = p.to;
    tx.amount = p.amount;
    tx.fee = feeEach;
    tx.meta = meta;
    Common each = common;
    each.idempotentId = common.idempotentId ? common.idempotentId + i : 0;
    stamp(tx, each);
    Ledger::Record record;
    record.type = Ledger::T_DEFAULT;
    record.data = utl::binaryPack(tx);
    if (i == 0) {
      op.record = std::move(record);
    } else {
      op.moreRecords.push_back(std::move(record));
    }
  }
  op.kind = Kind::Batch;
  return op;
}

pp::Roe<Operation> mint(const Common& common, uint64_t amount, uint64_t fee) {
  Common genesis = common;
  genesis.signers.account = AccountIds::ID_GENESIS;
  return transfer(genesis, AccountIds::ID_RESERVE, amount, fee);
}

pp::Roe<Operation> newAccount(const Common& common, uint64_t id, const UserAccount& account, uint64_t amount,
                              uint64_t fee) {
  if (auto ok = checkCommon(common, true); !ok) {
    return ok.error();
  }
  Ledger::TxNewUser tx;
  tx.fromWalletId = *common.signers.account;
  tx.toWalletId = id;
  tx.amount = amount;
  tx.fee = fee;
  tx.meta = account.ltsToString();
  stamp(tx, common);
  Operation op = start(common);
  op.record.type = Ledger::T_NEW_USER;
  op.record.data = utl::binaryPack(tx);
  op.kind = Kind::NewAccount;
  return op;
}

pp::Roe<Operation> assignDomain(const Common& common, uint64_t account, const std::string& domain, uint64_t fee) {
  if (auto ok = checkCommon(common, true); !ok) {
    return ok.error();
  }
  if (common.signers.account != AccountIds::ID_REGISTRAR) {
    return pp::Error("The registrar gives domains: its keys sign");
  }
  if (account < AccountIds::ID_FIRST_ISSUED || account >= AccountIds::ID_FIRST_USER) {
    return pp::Error("Only issued accounts get a domain from the registrar");
  }
  if (domain.size() < 4 || domain.size() > 7 ||
      !std::all_of(domain.begin(), domain.end(), [](char c) { return c >= 'A' && c <= 'Z'; })) {
    return pp::Error("An issued account's domain is 4 to 7 capital letters A-Z");
  }
  Ledger::TxDomainAssign tx;
  tx.walletId = account;
  tx.domain = domain;
  tx.fee = fee;
  stamp(tx, common);
  Operation op = start(common);
  op.record.type = Ledger::T_DOMAIN_ASSIGN;
  op.record.data = utl::binaryPack(tx);
  op.kind = Kind::DomainAssign;
  return op;
}

pp::Roe<Operation> minerProducerKey(const Common& common, const std::string& producerKey, uint64_t fee) {
  if (auto ok = checkCommon(common, true); !ok) {
    return ok.error();
  }
  if (AccountIds::isSystemAccount(*common.signers.account)) {
    return pp::Error("System accounts cannot be miners");
  }
  if (!producerKey.empty() && producerKey.size() != utl::kMlDsaPublicKeyBytes) {
    return pp::Error("A producer key is an ML-DSA-65 public key");
  }
  Ledger::TxMinerProducerKey tx;
  tx.walletId = *common.signers.account;
  tx.producerKey = producerKey;
  tx.fee = fee;
  stamp(tx, common);
  Operation op = start(common);
  op.record.type = Ledger::T_MINER_PRODUCER_KEY;
  op.record.data = utl::binaryPack(tx);
  op.kind = Kind::MinerProducerKey;
  return op;
}

pp::Roe<Operation> configUpdate(const Common& common, const GenesisAccountMeta& next,
                                const std::optional<BlockChainConfig>& before) {
  if (auto ok = checkCommon(common, true); !ok) {
    return ok.error();
  }
  if (*common.signers.account != AccountIds::ID_GENESIS) {
    return pp::Error("A config update is signed by the genesis account");
  }
  if (next.config.networkId != common.networkId) {
    return pp::Error("The config names network '" + next.config.networkId + "', not '" + common.networkId +
                     "': a config update keeps the network id");
  }
  Ledger::TxConfig tx;
  tx.meta = next.ltsToString();
  tx.fee = 0;
  stamp(tx, common);
  Operation op = start(common);
  op.record.type = Ledger::T_CONFIG;
  op.record.data = utl::binaryPack(tx);
  op.kind = Kind::ConfigUpdate;
  if (before) {
    op.configBefore = utl::binaryPack(*before);
  }
  return op;
}

pp::Roe<Operation> programCreate(const Common& common, const ProgramAccountSpec& spec, uint64_t fee) {
  if (auto ok = checkCommon(common, true); !ok) {
    return ok.error();
  }
  if (!AccountIds::isBuiltInProgram(spec.program)) {
    return pp::Error("Program " + std::to_string(spec.program) + " is not a built-in program's id");
  }
  if (spec.held > spec.amount) {
    return pp::Error("An account holds at most what it is funded with");
  }
  Ledger::TxProgramCreate tx;
  tx.fromWalletId = *common.signers.account;
  tx.toWalletId = spec.id;
  tx.program = spec.program;
  tx.onEnd = spec.onEnd;
  tx.capacity = spec.capacity;
  tx.amount = spec.amount;
  tx.held = spec.held;
  tx.meta = spec.terms;
  tx.fee = fee;
  stamp(tx, common);
  Operation op = start(common);
  op.record.type = Ledger::T_PROGRAM_CREATE;
  op.record.data = utl::binaryPack(tx);
  op.kind = Kind::ProgramCreate;
  return op;
}

pp::Roe<Operation> programCall(const Common& common, uint64_t account, uint64_t program, uint16_t method,
                               const std::string& args, uint64_t amount, const std::vector<uint64_t>& newIds,
                               uint64_t fee) {
  if (auto ok = checkCommon(common, true); !ok) {
    return ok.error();
  }
  Ledger::TxProgramCall tx;
  tx.fromWalletId = *common.signers.account;
  tx.toWalletId = account;
  tx.method = method;
  tx.amount = amount;
  tx.newAccountIds = newIds;
  tx.meta = args;
  tx.fee = fee;
  stamp(tx, common);
  Operation op = start(common);
  op.record.type = Ledger::T_PROGRAM_CALL;
  op.record.data = utl::binaryPack(tx);
  op.kind = Kind::ProgramCall;
  op.program = program;
  return op;
}

pp::Roe<Operation> genesis(const std::vector<Ledger::Record>& records, const std::string& notes, int64_t createdAt) {
  if (records.empty() || records.front().type != Ledger::T_GENESIS) {
    return pp::Error("A genesis starts with the genesis record");
  }
  auto tx = utl::binaryUnpack<Ledger::TxGenesis>(records.front().data);
  GenesisAccountMeta meta;
  if (!tx || !meta.ltsFromString(tx.value().meta)) {
    return pp::Error("The genesis record does not decode");
  }
  Operation op;
  op.networkId = meta.config.networkId;
  op.signers.account = AccountIds::ID_GENESIS;
  op.signers.publicKeys = meta.genesis.wallet.publicKeys;
  op.signers.minSignatures = meta.genesis.wallet.minSignatures;
  op.record.type = records.front().type;
  op.record.data = records.front().data;
  op.kind = Kind::Genesis;
  for (size_t i = 1; i < records.size(); ++i) {
    const auto& extra = records[i];
    if (extra.type != Ledger::T_NEW_USER || !extra.decode() || signerAccountOf(extra) != AccountIds::ID_GENESIS) {
      return pp::Error("Record " + std::to_string(i) + " of the genesis is not an account the genesis account creates");
    }
    Ledger::Record unsigned_;
    unsigned_.type = extra.type;
    unsigned_.data = extra.data;
    op.moreRecords.push_back(std::move(unsigned_));
  }
  op.notes = notes;
  op.createdAt = createdAt;
  if (op.networkId.empty() || op.signers.publicKeys.empty() || op.signers.minSignatures == 0 ||
      op.signers.minSignatures > op.signers.publicKeys.size()) {
    return pp::Error("The genesis record names no network, or no admin keys to sign it");
  }
  return op;
}

namespace {

pp::Roe<void> checkKeySet(const std::vector<std::string>& keys, uint32_t minSignatures, const std::string& what) {
  if (keys.empty() || minSignatures == 0 || minSignatures > keys.size() || minSignatures > 255) {
    return pp::Error(what + ": at least one key, and between 1 and that many to sign");
  }
  for (const auto& key : keys) {
    if (key.size() != utl::kMlDsaPublicKeyBytes || std::count(keys.begin(), keys.end(), key) > 1) {
      return pp::Error(what + ": distinct ML-DSA-65 public keys");
    }
  }
  return {};
}

/**
 * An update of `next` (the account as it will be) paying `fee`: the update carries the balances as
 * they will be, the fee out of the native token.
 */
pp::Roe<Operation> updateOf(const Common& common, UserAccount next, uint64_t fee) {
  if (next.wallet.recovery.pending) {
    return pp::Error("The account is frozen: its recovery set announced new keys (only the set can withdraw it)");
  }
  int64_t& native = next.wallet.mBalances[AccountIds::ID_GENESIS];
  if (fee > static_cast<uint64_t>(std::max<int64_t>(native, 0))) {
    return pp::Error("The account cannot pay the fee (" + groupDigits(fee) + ")");
  }
  native -= static_cast<int64_t>(fee);
  Ledger::TxUserUpdate tx;
  tx.walletId = *common.signers.account;
  tx.fee = fee;
  tx.meta = next.ltsToString();
  stamp(tx, common);
  Operation op = start(common);
  op.record.type = Ledger::T_USER_UPDATE;
  op.record.data = utl::binaryPack(tx);
  op.kind = Kind::AccountUpdate;
  return op;
}

/** The recovery set's `action` on `account`, the account paying `fee`. */
pp::Roe<Operation> recoveryActionOf(const Common& common, uint64_t account, const AccountRecoveryAction& action,
                                    uint64_t fee) {
  if (auto ok = checkCommon(common, true); !ok) {
    return ok.error();
  }
  if (common.signers.account != account) {
    return pp::Error("The signers name the account (their keys are its recovery set's)");
  }
  Ledger::TxAccountRecovery tx;
  tx.walletId = account;
  tx.fee = fee;
  tx.meta = action.ltsToString();
  stamp(tx, common);
  Operation op = start(common);
  op.record.type = Ledger::T_ACCOUNT_RECOVERY;
  op.record.data = utl::binaryPack(tx);
  op.kind = Kind::AccountRecovery;
  return op;
}

} // namespace

pp::Roe<Operation> setRecovery(const Common& common, const UserAccount& current, const std::vector<std::string>& keys,
                               uint32_t minSignatures, uint64_t delaySeconds, uint64_t fee) {
  if (auto ok = checkCommon(common, true); !ok) {
    return ok.error();
  }
  if (current.wallet.recovery.hasSet()) {
    return pp::Error("The account has a recovery set: only that set changes it now");
  }
  if (auto ok = checkKeySet(keys, minSignatures, "The recovery set"); !ok) {
    return ok.error();
  }
  if (delaySeconds == 0) {
    return pp::Error("The recovery's delay: at least half an epoch");
  }
  UserAccount next = current;
  next.wallet.recovery.publicKeys = keys;
  next.wallet.recovery.minSignatures = static_cast<uint8_t>(minSignatures);
  next.wallet.recovery.delaySeconds = delaySeconds;
  return updateOf(common, std::move(next), fee);
}

pp::Roe<Operation> announceRecovery(const Common& common, uint64_t account, const std::vector<std::string>& keys,
                                    uint32_t minSignatures, uint64_t fee) {
  if (auto ok = checkKeySet(keys, minSignatures, "The new keys"); !ok) {
    return ok.error();
  }
  AccountRecoveryAction action;
  action.kind = AccountRecoveryAction::ANNOUNCE;
  action.publicKeys = keys;
  action.minSignatures = static_cast<uint8_t>(minSignatures);
  return recoveryActionOf(common, account, action, fee);
}

pp::Roe<Operation> withdrawRecovery(const Common& common, uint64_t account, uint64_t fee) {
  AccountRecoveryAction action;
  action.kind = AccountRecoveryAction::WITHDRAW;
  return recoveryActionOf(common, account, action, fee);
}

pp::Roe<Operation> changeRecovery(const Common& common, uint64_t account, const std::vector<std::string>& keys,
                                  uint32_t minSignatures, uint64_t delaySeconds, uint64_t fee) {
  AccountRecoveryAction action;
  action.kind = AccountRecoveryAction::CHANGE;
  if (!keys.empty()) {
    if (auto ok = checkKeySet(keys, minSignatures, "The recovery set"); !ok) {
      return ok.error();
    }
    if (delaySeconds == 0) {
      return pp::Error("The recovery's delay: at least half an epoch");
    }
    action.publicKeys = keys;
    action.minSignatures = static_cast<uint8_t>(minSignatures);
    action.delaySeconds = delaySeconds;
  }
  return recoveryActionOf(common, account, action, fee);
}

pp::Roe<Operation> replaceKeys(const Common& common, const UserAccount& current, const std::vector<std::string>& keys,
                               uint32_t minSignatures, uint64_t fee) {
  if (auto ok = checkCommon(common, true); !ok) {
    return ok.error();
  }
  if (auto ok = checkKeySet(keys, minSignatures, "The new keys"); !ok) {
    return ok.error();
  }
  UserAccount next = current;
  next.wallet.publicKeys = keys;
  next.wallet.minSignatures = static_cast<uint8_t>(minSignatures);
  return updateOf(common, std::move(next), fee);
}

pp::Roe<Operation> wrap(const Common& common, const Ledger::Record& record) {
  if (auto ok = checkCommon(common, false); !ok) {
    return ok.error();
  }
  if (!record.decode()) {
    return pp::Error("The record does not decode as a type " + std::to_string(record.type) + " transaction");
  }
  if (auto ok = checkSignerAccount(record, common.signers.account); !ok) {
    return pp::Error("Wrong signers: " + ok.error().message);
  }
  Operation op = start(common);
  op.record.type = record.type;
  op.record.data = record.data;
  op.kind = kindOf(op.record);
  return op;
}

} // namespace pp::ledger::operation
