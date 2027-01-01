#include "ledger/ledger/Ledger.h"
#include "common/FileSync.h"
#include "ledger/common/BinaryPack.hpp"
#include "common/Serialize.hpp"
#include "ledger/common/Utilities.h"
#include <filesystem>
#include <iterator>
#include <variant>
#include <fstream>
#include <algorithm>
#include <chrono>
#include <sstream>
#include <string>

namespace pp::ledger {

namespace {

std::string transactionTypeToHumanString(uint16_t type) {
  switch (type) {
    case Ledger::T_DEFAULT:
      return "default";
    case Ledger::T_GENESIS:
      return "genesis";
    case Ledger::T_NEW_USER:
      return "new_user";
    case Ledger::T_CONFIG:
      return "config";
    case Ledger::T_USER_UPDATE:
      return "user_update";
    case Ledger::T_RENEWAL:
      return "renewal";
    case Ledger::T_END_USER:
      return "end_user";
    case Ledger::T_MINER_REGISTER:
      return "miner_register";
    case Ledger::T_MINER_REVOKE:
      return "miner_revoke";
    case Ledger::T_BEACON_CERT:
      return "beacon_cert";
    case Ledger::T_RECOVERY:
      return "recovery";
    case Ledger::T_IMPORT:
      return "import";
    case Ledger::T_ACCOUNT_RECOVERY:
      return "account_recovery";
    case Ledger::T_DOMAIN_ASSIGN:
      return "domain_assign";
    case Ledger::T_BEACON_SEED:
      return "beacon_seed";
    case Ledger::T_MINER_PRODUCER_KEY:
      return "miner_producer_key";
    case Ledger::T_PROGRAM_CREATE:
      return "program_create";
    case Ledger::T_PROGRAM_CALL:
      return "program_call";
    default:
      return "unknown_" + std::to_string(type);
  }
}

} // namespace

std::string Ledger::Block::producerSigningMessage(const std::string& networkId, const std::string& blockHash) {
  return std::string("pp-ledger/block-producer/v1") + utl::binaryPack(networkId) + utl::binaryPack(blockHash);
}

uint64_t Ledger::Block::boundedBytes() const {
  const uint64_t all = ltsToString().size();
  const uint64_t signatures =
      utl::binaryPack(producerSignatures).size() - utl::binaryPack(std::vector<std::string>{}).size();
  return all - signatures;
}

std::string Ledger::Block::headerToString() const {
  std::ostringstream oss(std::ios::binary);
  OutputArchive ar(oss);
  uint16_t version = CURRENT_VERSION;
  ar & version & index & timestamp & previousHash & slot & slotLeader & epoch & txIndex & txRoot & stateRoot &
      stakeSnapshotHash & epochSeed & finalAt;
  return oss.str();
}

std::string Ledger::Block::ltsToString() const {
  std::ostringstream oss(std::ios::binary);
  OutputArchive ar(oss);

  // Serialize version and block fields (always write CURRENT_VERSION with all fields)
  uint16_t version = CURRENT_VERSION;
  ar & version & *this;

  return oss.str();
}

bool Ledger::Block::ltsFromString(const std::string& str) {
  std::istringstream iss(str, std::ios::binary);
  InputArchive ar(iss);

  // Read version (uint16_t) - validate compatibility
  uint16_t version = 0;
  ar & version;
  if (ar.failed()) {
    return false;
  }

  // One format: blocks are not migrated (a new chain starts from a new genesis).
  if (version != CURRENT_VERSION) {
    return false;
  }

  // Deserialize block fields
  ar&* this;

  if (ar.failed()) {
    return false;
  }

  return true;
}

pp::ledger::Meta Ledger::TxCommon::ltsToMeta() const {
  pp::ledger::Meta m;
  m.setUIntForJson("fee", fee);
  m.set("meta", utl::toJsonSafeString(meta));
  return m;
}

namespace {
template <typename TxT>
void appendIdempotencyMeta(pp::ledger::Meta& m, const TxT& tx) {
  m.setUIntForJson("idempotentId", tx.idempotentId);
  m.set("validationTsMin", tx.validationTsMin);
  m.set("validationTsMax", tx.validationTsMax);
}

/** Amounts by token as an object: token id → amount, as `deltas` is. */
pp::ledger::Meta tokenAmountsMeta(const TokenAmounts& amounts) {
  pp::ledger::Meta m;
  for (const auto& [tokenId, amount] : amounts) {
    m.setUIntForJson(std::to_string(tokenId), amount);
  }
  return m;
}
} // namespace

pp::ledger::Meta Ledger::TxIdempotencyWindow::ltsToMeta() const {
  pp::ledger::Meta m;
  m.setUIntForJson("idempotentId", idempotentId);
  m.set("validationTsMin", validationTsMin);
  m.set("validationTsMax", validationTsMax);
  return m;
}

pp::ledger::Meta Ledger::TxDefault::ltsToMeta() const {
  pp::ledger::Meta m = static_cast<const Ledger::TxCommon&>(*this).ltsToMeta();
  appendIdempotencyMeta(m, *this);
  m.setUIntForJson("tokenId", tokenId);
  m.setUIntForJson("amount", amount);
  m.setUIntForJson("fromWalletId", fromWalletId);
  m.setUIntForJson("toWalletId", toWalletId);
  return m;
}

pp::ledger::Meta Ledger::TxGenesis::ltsToMeta() const {
  return static_cast<const Ledger::TxCommon&>(*this).ltsToMeta();
}

pp::ledger::Meta Ledger::TxNewUser::ltsToMeta() const {
  pp::ledger::Meta m = static_cast<const Ledger::TxCommon&>(*this).ltsToMeta();
  appendIdempotencyMeta(m, *this);
  m.setUIntForJson("amount", amount);
  m.setUIntForJson("fromWalletId", fromWalletId);
  m.setUIntForJson("toWalletId", toWalletId);
  return m;
}

pp::ledger::Meta Ledger::TxConfig::ltsToMeta() const {
  pp::ledger::Meta m = static_cast<const Ledger::TxCommon&>(*this).ltsToMeta();
  appendIdempotencyMeta(m, *this);
  return m;
}

pp::ledger::Meta Ledger::TxBeaconCert::ltsToMeta() const {
  pp::ledger::Meta m = static_cast<const Ledger::TxCommon&>(*this).ltsToMeta();
  appendIdempotencyMeta(m, *this);
  return m;
}

pp::ledger::Meta Ledger::TxImport::ltsToMeta() const {
  pp::ledger::Meta m = TxCommon::ltsToMeta();
  m.setUIntForJson("walletId", walletId);
  return m;
}

pp::ledger::Meta Ledger::TxAccountRecovery::ltsToMeta() const {
  pp::ledger::Meta m = static_cast<const Ledger::TxCommon&>(*this).ltsToMeta();
  appendIdempotencyMeta(m, *this);
  m.setUIntForJson("walletId", walletId);
  return m;
}

pp::ledger::Meta Ledger::TxDomainAssign::ltsToMeta() const {
  pp::ledger::Meta m = static_cast<const Ledger::TxCommon&>(*this).ltsToMeta();
  appendIdempotencyMeta(m, *this);
  m.setUIntForJson("walletId", walletId);
  m.set("domain", domain);
  return m;
}

pp::ledger::Meta Ledger::TxBeaconSeed::ltsToMeta() const {
  pp::ledger::Meta m;
  m.setUIntForJson("epoch", epoch);
  m.set("reveal", utl::toJsonSafeString(reveal));
  return m;
}

pp::ledger::Meta Ledger::TxRecovery::ltsToMeta() const {
  pp::ledger::Meta m = static_cast<const Ledger::TxCommon&>(*this).ltsToMeta();
  appendIdempotencyMeta(m, *this);
  return m;
}

pp::ledger::Meta Ledger::TxUserUpdate::ltsToMeta() const {
  pp::ledger::Meta m = static_cast<const Ledger::TxCommon&>(*this).ltsToMeta();
  appendIdempotencyMeta(m, *this);
  m.setUIntForJson("walletId", walletId);
  return m;
}

pp::ledger::Meta Ledger::TxRenewal::ltsToMeta() const {
  pp::ledger::Meta m = static_cast<const Ledger::TxCommon&>(*this).ltsToMeta();
  m.setUIntForJson("walletId", walletId);
  return m;
}

pp::ledger::Meta Ledger::TxEndUser::ltsToMeta() const {
  pp::ledger::Meta m = static_cast<const Ledger::TxCommon&>(*this).ltsToMeta();
  m.setUIntForJson("walletId", walletId);
  return m;
}

pp::ledger::Meta Ledger::TxMiner::ltsToMeta() const {
  pp::ledger::Meta m = static_cast<const Ledger::TxCommon&>(*this).ltsToMeta();
  appendIdempotencyMeta(m, *this);
  m.setUIntForJson("walletId", walletId);
  return m;
}

pp::ledger::Meta Ledger::TxMinerProducerKey::ltsToMeta() const {
  pp::ledger::Meta m = static_cast<const Ledger::TxMiner&>(*this).ltsToMeta();
  m.set("producerKey", utl::toJsonSafeString(producerKey));
  return m;
}

pp::ledger::Meta Ledger::TxProgramCreate::ltsToMeta() const {
  pp::ledger::Meta m = static_cast<const Ledger::TxCommon&>(*this).ltsToMeta();
  appendIdempotencyMeta(m, *this);
  m.setUIntForJson("fromWalletId", fromWalletId);
  m.setUIntForJson("toWalletId", toWalletId);
  m.setUIntForJson("program", program);
  m.setUIntForJson("onEnd", onEnd);
  m.setUIntForJson("capacity", capacity);
  m.set("amounts", tokenAmountsMeta(amounts));
  m.set("held", tokenAmountsMeta(held));
  return m;
}

pp::ledger::Meta Ledger::ProgramEffects::ltsToMeta() const {
  std::vector<pp::ledger::Meta::Value> list;
  list.reserve(accounts.size());
  for (const auto& account : accounts) {
    pp::ledger::Meta a;
    a.setUIntForJson("id", account.id);
    if (!account.created.empty()) {
      a.set("created", utl::toJsonSafeString(account.created));
    }
    if (!account.deltas.empty()) {
      pp::ledger::Meta deltas;
      for (const auto& [tokenId, delta] : account.deltas) {
        deltas.set(std::to_string(tokenId), static_cast<int64_t>(delta));
      }
      a.set("deltas", deltas);
    }
    if (account.held) {
      a.set("held", tokenAmountsMeta(*account.held));
    }
    if (!account.writes.empty()) {
      std::vector<pp::ledger::Meta::Value> writes;
      writes.reserve(account.writes.size());
      for (const auto& write : account.writes) {
        pp::ledger::Meta w;
        w.set("key", utl::toJsonSafeString(write.key));
        w.setUIntForJson("offset", write.offset);
        w.set("bytes", utl::toJsonSafeString(write.bytes));
        writes.push_back(std::make_shared<pp::ledger::Meta>(std::move(w)));
      }
      a.set("writes", pp::ledger::Meta::array(std::move(writes)));
    }
    list.push_back(std::make_shared<pp::ledger::Meta>(std::move(a)));
  }
  pp::ledger::Meta m;
  m.set("accounts", pp::ledger::Meta::array(std::move(list)));
  return m;
}

pp::ledger::Meta Ledger::TxProgramCall::ltsToMeta() const {
  pp::ledger::Meta m = static_cast<const Ledger::TxCommon&>(*this).ltsToMeta();
  appendIdempotencyMeta(m, *this);
  m.setUIntForJson("fromWalletId", fromWalletId);
  m.setUIntForJson("toWalletId", toWalletId);
  m.setUIntForJson("method", method);
  m.set("amounts", tokenAmountsMeta(amounts));
  std::vector<pp::ledger::Meta::Value> ids;
  ids.reserve(newAccountIds.size());
  for (uint64_t id : newAccountIds) {
    ids.emplace_back(std::to_string(id));
  }
  m.set("newAccountIds", pp::ledger::Meta::array(std::move(ids)));
  m.setUIntForJson("outcome", outcome);
  if (auto decoded = utl::binaryUnpack<ProgramEffects>(effects); decoded && !effects.empty()) {
    m.set("effects", decoded.value().ltsToMeta());
  } else {
    m.set("effects", utl::toJsonSafeString(effects));
  }
  return m;
}

uint16_t Ledger::typeOf(const TypedTx& tx) {
  static constexpr uint16_t kTypeByIndex[] = {T_DEFAULT,          T_GENESIS,       T_NEW_USER,    T_CONFIG,
                                              T_USER_UPDATE,      T_RENEWAL,       T_END_USER,    T_MINER_REGISTER,
                                              T_MINER_REVOKE,     T_BEACON_CERT,   T_RECOVERY,    T_IMPORT,
                                              T_ACCOUNT_RECOVERY, T_DOMAIN_ASSIGN, T_BEACON_SEED, T_MINER_PRODUCER_KEY,
                                              T_PROGRAM_CREATE,   T_PROGRAM_CALL};
  static_assert(std::size(kTypeByIndex) == std::variant_size_v<TypedTx>);
  return kTypeByIndex[tx.index()];
}

pp::ledger::Meta Ledger::Record::ltsToMeta() const {
  pp::ledger::Meta j;
  j.set("type", std::string(transactionTypeToHumanString(type)));
  j.setJsonUInt("typeId", type);

  auto txRoe = decode();
  if (txRoe) {
    const pp::ledger::Meta dataMeta =
        std::visit([](const auto& tx) -> pp::ledger::Meta { return tx.ltsToMeta(); }, txRoe.value());
    j.set("data", dataMeta);
  } else {
    j.set("data", utl::toJsonSafeString(data));
  }

  std::vector<pp::ledger::Meta::Value> sigVals;
  sigVals.reserve(signatures.size());
  for (const auto& sig : signatures) {
    // Named local avoids GCC -Wmaybe-uninitialized false positive on
    // std::variant move into vector from a converting temporary.
    std::string safe = utl::toJsonSafeString(sig);
    sigVals.emplace_back(std::move(safe));
  }
  j.set("signatures", pp::ledger::Meta::array(std::move(sigVals)));
  return j;
}

std::string Ledger::Record::makeSigningMessage(uint16_t type, const std::string& networkId,
                                               const std::string& payload) {
  std::ostringstream oss(std::ios::binary);
  OutputArchive ar(oss);
  ar & type & networkId & payload;
  return oss.str();
}

std::string Ledger::Record::signingMessage(const std::string& networkId) const {
  if (type == T_PROGRAM_CALL) {
    if (auto call = utl::binaryUnpack<TxProgramCall>(data)) {
      return makeSigningMessage(type, networkId, utl::binaryPack(call.value().asSigned()));
    }
  }
  return makeSigningMessage(type, networkId, data);
}

Ledger::Roe<Ledger::TypedTx> Ledger::Record::decode() const {
  switch (type) {
    case Ledger::T_DEFAULT: {
      auto txRoe = utl::binaryUnpack<Ledger::TxDefault>(data);
      if (!txRoe) {
        return Ledger::Error(1, "Invalid packed TxDefault payload: " + txRoe.error().message);
      }
      return Ledger::TypedTx(txRoe.value());
    }
    case Ledger::T_GENESIS: {
      auto txRoe = utl::binaryUnpack<Ledger::TxGenesis>(data);
      if (!txRoe) {
        return Ledger::Error(1, "Invalid packed TxGenesis payload: " + txRoe.error().message);
      }
      return Ledger::TypedTx(txRoe.value());
    }
    case Ledger::T_NEW_USER: {
      auto txRoe = utl::binaryUnpack<Ledger::TxNewUser>(data);
      if (!txRoe) {
        return Ledger::Error(1, "Invalid packed TxNewUser payload: " + txRoe.error().message);
      }
      return Ledger::TypedTx(txRoe.value());
    }
    case Ledger::T_CONFIG: {
      auto txRoe = utl::binaryUnpack<Ledger::TxConfig>(data);
      if (!txRoe) {
        return Ledger::Error(1, "Invalid packed TxConfig payload: " + txRoe.error().message);
      }
      return Ledger::TypedTx(txRoe.value());
    }
    case Ledger::T_USER_UPDATE: {
      auto txRoe = utl::binaryUnpack<Ledger::TxUserUpdate>(data);
      if (!txRoe) {
        return Ledger::Error(1, "Invalid packed TxUserUpdate payload: " + txRoe.error().message);
      }
      return Ledger::TypedTx(txRoe.value());
    }
    case Ledger::T_RENEWAL: {
      auto txRoe = utl::binaryUnpack<Ledger::TxRenewal>(data);
      if (!txRoe) {
        return Ledger::Error(1, "Invalid packed TxRenewal payload: " + txRoe.error().message);
      }
      return Ledger::TypedTx(txRoe.value());
    }
    case Ledger::T_END_USER: {
      auto txRoe = utl::binaryUnpack<Ledger::TxEndUser>(data);
      if (!txRoe) {
        return Ledger::Error(1, "Invalid packed TxEndUser payload: " + txRoe.error().message);
      }
      return Ledger::TypedTx(txRoe.value());
    }
    case Ledger::T_MINER_REGISTER: {
      auto txRoe = utl::binaryUnpack<Ledger::TxMinerRegister>(data);
      if (!txRoe) {
        return Ledger::Error(1, "Invalid packed TxMinerRegister payload: " + txRoe.error().message);
      }
      return Ledger::TypedTx(txRoe.value());
    }
    case Ledger::T_MINER_REVOKE: {
      auto txRoe = utl::binaryUnpack<Ledger::TxMinerRevoke>(data);
      if (!txRoe) {
        return Ledger::Error(1, "Invalid packed TxMinerRevoke payload: " + txRoe.error().message);
      }
      return Ledger::TypedTx(txRoe.value());
    }
    case Ledger::T_BEACON_CERT: {
      auto txRoe = utl::binaryUnpack<Ledger::TxBeaconCert>(data);
      if (!txRoe) {
        return Ledger::Error(1, "Invalid packed TxBeaconCert payload: " + txRoe.error().message);
      }
      return Ledger::TypedTx(txRoe.value());
    }
    case Ledger::T_RECOVERY: {
      auto txRoe = utl::binaryUnpack<Ledger::TxRecovery>(data);
      if (!txRoe) {
        return Ledger::Error(1, "Invalid packed TxRecovery payload: " + txRoe.error().message);
      }
      return Ledger::TypedTx(txRoe.value());
    }
    case Ledger::T_IMPORT: {
      auto txRoe = utl::binaryUnpack<Ledger::TxImport>(data);
      if (!txRoe) {
        return Ledger::Error(1, "Invalid packed TxImport payload: " + txRoe.error().message);
      }
      return Ledger::TypedTx(txRoe.value());
    }
    case Ledger::T_ACCOUNT_RECOVERY: {
      auto txRoe = utl::binaryUnpack<Ledger::TxAccountRecovery>(data);
      if (!txRoe) {
        return Ledger::Error(1, "Invalid packed TxAccountRecovery payload: " + txRoe.error().message);
      }
      return Ledger::TypedTx(txRoe.value());
    }
    case Ledger::T_DOMAIN_ASSIGN: {
      auto txRoe = utl::binaryUnpack<Ledger::TxDomainAssign>(data);
      if (!txRoe) {
        return Ledger::Error(1, "Invalid packed TxDomainAssign payload: " + txRoe.error().message);
      }
      return Ledger::TypedTx(txRoe.value());
    }
    case Ledger::T_BEACON_SEED: {
      auto txRoe = utl::binaryUnpack<Ledger::TxBeaconSeed>(data);
      if (!txRoe) {
        return Ledger::Error(1, "Invalid packed TxBeaconSeed payload: " + txRoe.error().message);
      }
      return Ledger::TypedTx(txRoe.value());
    }
    case Ledger::T_PROGRAM_CREATE: {
      // One encoding only: the bytes must be the ones the transaction packs to.
      auto txRoe = utl::binaryUnpack<Ledger::TxProgramCreate>(data);
      if (!txRoe || utl::binaryPack(txRoe.value()) != data || !token_amounts::wellFormed(txRoe.value().amounts) ||
          !token_amounts::wellFormed(txRoe.value().held)) {
        return Ledger::Error(1, "Invalid packed TxProgramCreate payload");
      }
      return Ledger::TypedTx(txRoe.value());
    }
    case Ledger::T_PROGRAM_CALL: {
      auto txRoe = utl::binaryUnpack<Ledger::TxProgramCall>(data);
      if (!txRoe || utl::binaryPack(txRoe.value()) != data || !token_amounts::wellFormed(txRoe.value().amounts)) {
        return Ledger::Error(1, "Invalid packed TxProgramCall payload");
      }
      return Ledger::TypedTx(txRoe.value());
    }
    case Ledger::T_MINER_PRODUCER_KEY: {
      auto txRoe = utl::binaryUnpack<Ledger::TxMinerProducerKey>(data);
      if (!txRoe) {
        return Ledger::Error(1, "Invalid packed TxMinerProducerKey payload: " + txRoe.error().message);
      }
      return Ledger::TypedTx(txRoe.value());
    }
    default:
      return Ledger::Error(1, "Unknown transaction type: " + std::to_string(type));
  }
}

pp::ledger::Meta Ledger::Block::ltsToMeta() const {
  pp::ledger::Meta j;
  j.setUIntForJson("index", index);
  j.set("timestamp", utl::formatTimestampLocal(timestamp));
  j.set("previousHash", utl::toJsonSafeString(previousHash));
  j.setUIntForJson("slot", slot);
  j.setUIntForJson("slotLeader", slotLeader);
  j.setUIntForJson("epoch", epoch);
  j.setUIntForJson("startingTxIndex", txIndex);
  j.set("txRoot", utl::toJsonSafeString(txRoot));
  j.set("stateRoot", utl::toJsonSafeString(stateRoot));
  j.set("stakeSnapshotHash", utl::toJsonSafeString(stakeSnapshotHash));
  j.set("epochSeed", utl::toJsonSafeString(epochSeed));
  j.set("finalAt", finalAt);

  std::vector<pp::ledger::Meta::Value> recVals;
  recVals.reserve(records.size());
  for (const auto& rec : records) {
    recVals.push_back(std::make_shared<pp::ledger::Meta>(rec.ltsToMeta()));
  }
  j.set("records", pp::ledger::Meta::array(std::move(recVals)));
  if (!committee.empty()) {
    std::vector<pp::ledger::Meta::Value> members;
    members.reserve(committee.size());
    for (const auto& member : committee) {
      auto m = std::make_shared<pp::ledger::Meta>();
      m->setUIntForJson("id", member.id);
      m->setUIntForJson("stake", member.stake);
      members.push_back(m);
    }
    j.set("committee", pp::ledger::Meta::array(std::move(members)));
  }
  return j;
}

pp::ledger::Meta Ledger::ChainNode::ltsToMeta() const {
  pp::ledger::Meta j;
  j.set("hash", utl::toJsonSafeString(hash));
  j.set("block", block.ltsToMeta());
  return j;
}

Ledger::Ledger() {
  redirectLogger("Ledger");
  store_.redirectLogger(log().getFullName() + ".Store");
}

uint64_t Ledger::getNextBlockId() const {
  uint64_t blockCount = store_.getBlockCount();
  // Next block ID = startingBlockId + blockCount
  // This handles both cases:
  // - No blocks: returns startingBlockId (the first block to be added)
  // - Has blocks: returns startingBlockId + blockCount (the next block after the last one)
  return meta_.startingBlockId + blockCount;
}

uint64_t Ledger::getStartingBlockId() const {
  return meta_.startingBlockId;
}

Ledger::Roe<void> Ledger::init(const InitConfig& config) {
  ++revision_;
  workDir_ = config.workDir;
  volumesDir_ = workDir_ + "/volumes";
  indexFilePath_ = workDir_ + "/ledger_index.dat";

  // Verify work directory does NOT exist (fresh initialization)
  std::error_code ec;
  if (std::filesystem::exists(workDir_, ec)) {
    return Error("Work directory already exists: " + workDir_ + ". Use mount() to load existing ledger.");
  }

  // Create work directory
  if (!std::filesystem::create_directories(workDir_, ec)) {
    return Error("Failed to create work directory: " + workDir_);
  }

  log().info << "Ledger work directory created: " << workDir_;

  VolumeStore::InitConfig storeConfig;
  storeConfig.volumesDir = volumesDir_;
  storeConfig.maxFileCount = 64;
  storeConfig.maxFileSize = static_cast<size_t>(128) * 1024 * 1024; // 128 MiB
  storeConfig.maxVolumes = 10000;

  auto initResult = store_.init(storeConfig);
  if (!initResult.isOk()) {
    return Error("Failed to initialize VolumeStore: " + initResult.error().message);
  }

  // Set starting block ID for fresh initialization
  meta_.startingBlockId = config.startingBlockId;

  // Save initial index with startingBlockId and checkpoints
  if (!saveIndex()) {
    return Error("Failed to save initial index");
  }

  log().info << "Ledger initialized at " << workDir_ << " with startingBlockId=" << meta_.startingBlockId
             << ", nextBlockId=" << getNextBlockId();

  return {};
}

Ledger::Roe<void> Ledger::mount(const std::string& workDir) {
  ++revision_;
  workDir_ = workDir;
  volumesDir_ = workDir_ + "/volumes";
  indexFilePath_ = workDir_ + "/ledger_index.dat";

  // Verify work directory exists (loading existing ledger)
  std::error_code ec;
  if (!std::filesystem::exists(workDir_, ec)) {
    return Error("Work directory does not exist: " + workDir_ + ". Use init() to create new ledger.");
  }

  log().info << "Mounting ledger at: " << workDir_;

  if (!std::filesystem::exists(volumesDir_, ec)) {
    return Error("Ledger volumes directory not found: " + volumesDir_ +
                 ". Re-init required (legacy data/ layout is unsupported).");
  }

  // Load existing index to get current state
  if (!loadIndex()) {
    return Error("Failed to load ledger index from: " + indexFilePath_);
  }

  log().info << "Loaded existing ledger with startingBlockId=" << meta_.startingBlockId;

  VolumeStore::MountConfig storeConfig;
  storeConfig.volumesDir = volumesDir_;

  auto mountResult = store_.mount(storeConfig);
  if (!mountResult.isOk()) {
    return Error("Failed to mount VolumeStore: " + mountResult.error().message);
  }

  // Before anything reads blocks as this build's format: data of another format is refused whole, untouched.
  if (auto format = checkBlockFormat(); !format) {
    store_.close();
    return format;
  }

  log().info << "Ledger mounted successfully at " << workDir_ << " with startingBlockId=" << meta_.startingBlockId
             << ", nextBlockId=" << getNextBlockId();

  if (store_.getBlockCount() > 0) {
    auto result = readBlock(getNextBlockId() - 1);
    if (result.isOk()) {
      latestBlockCache_ = result.value();
    }
  }

  return {};
}

Ledger::Roe<void> Ledger::checkBlockFormat() const {
  if (store_.getBlockCount() == 0) {
    return {};
  }
  // Every block of a ledger is of one format (blocks are not migrated): the first one tells.
  auto bytes = store_.readBlock(0);
  if (!bytes) {
    return Error("Failed to read the first stored block of " + workDir_ + ": " + bytes.error().message);
  }
  auto rawBlock = utl::binaryUnpack<Ledger::RawBlock>(bytes.value());
  if (!rawBlock) {
    return Error("Failed to deserialize the first stored block of " + workDir_ + ": " + rawBlock.error().message);
  }
  std::istringstream iss(rawBlock.value().data, std::ios::binary);
  InputArchive ar(iss);
  uint16_t version = 0;
  ar & version;
  if (ar.failed()) {
    return Error("Failed to read the block format of " + workDir_);
  }
  if (version != Block::CURRENT_VERSION) {
    return Error(E_BLOCK_FORMAT, "The ledger at " + workDir_ + " holds blocks of format " + std::to_string(version) +
                                     "; this build reads format " + std::to_string(Block::CURRENT_VERSION) +
                                     " only. Its files are left as they are: a network moves to a new block format "
                                     "only by a new genesis (docs/ops/RELEASE.md § Formats by library version)");
  }
  return {};
}

Ledger::Roe<void> Ledger::addBlock(const Ledger::ChainNode& block) {
  // Storage is append-only and indexes blocks by physical append order
  // (startingBlockId + position). The block's own index field must match
  // the next slot exactly, or the store's implicit indexing and the
  // block's declared index would silently diverge.
  const uint64_t expectedIndex = getNextBlockId();
  if (block.block.index != expectedIndex) {
    return Error("Block index mismatch: expected " + std::to_string(expectedIndex) + ", got " +
                 std::to_string(block.block.index));
  }

  // Serialize Block using Block::ltsToString()
  std::string blockData = block.block.ltsToString();

  // Create RawBlock with serialized block data and hash
  RawBlock rawBlock;
  rawBlock.data = blockData;
  rawBlock.hash = block.hash;

  // Append block to store
  auto appendResult = store_.appendBlock(utl::binaryPack(rawBlock));
  if (!appendResult.isOk()) {
    return Error("Failed to append block: " + appendResult.error().message);
  }

  latestBlockCache_ = block;
  const auto now = std::chrono::steady_clock::now();
  if (uncommittedBlocks_++ == 0) {
    oldestUncommittedAt_ = now;
  }
  if (uncommittedBlocks_ >= commitPolicy_.maxUncommittedBlocks ||
      now - oldestUncommittedAt_ >= commitPolicy_.maxUncommittedAge) {
    // An I/O failure here leaves the block in the store but not durable; the caller must stop.
    return commit();
  }
  return {};
}

Ledger::Roe<void> Ledger::rewindTo(uint64_t nextBlockId) {
  const uint64_t next = getNextBlockId();
  if (nextBlockId > next) {
    return Error("Cannot rewind forward to block " + std::to_string(nextBlockId) + " (next is " + std::to_string(next) +
                 ")");
  }
  if (nextBlockId < meta_.startingBlockId) {
    return Error("Cannot rewind below the ledger's first block " + std::to_string(meta_.startingBlockId));
  }
  if (nextBlockId == next) {
    return {};
  }
  if (auto committed = commit(); !committed) {
    return committed;
  }
  ++revision_; // from here blocks may be gone, even if the rest fails
  if (auto rewound = store_.rewindTo(nextBlockId - meta_.startingBlockId); !rewound) {
    return Error("Failed to rewind the block store: " + rewound.error().message);
  }
  auto& checkpoints = meta_.checkpointIds;
  checkpoints.erase(
      std::remove_if(checkpoints.begin(), checkpoints.end(), [nextBlockId](uint64_t id) { return id >= nextBlockId; }),
      checkpoints.end());
  if (!saveIndex()) {
    return Error("Failed to save the index after rewinding");
  }
  latestBlockCache_.reset();
  uncommittedBlocks_ = 0;
  log().warning << "Rewound the ledger: next block " << next << " -> " << nextBlockId;
  return {};
}

Ledger::Roe<void> Ledger::commit() {
  if (auto committed = store_.commit(); !committed) {
    return Error("Failed to commit blocks: " + committed.error().message);
  }
  uncommittedBlocks_ = 0;
  return {};
}

Ledger::Roe<void> Ledger::updateCheckpoints(const std::vector<uint64_t>& blockIds) {
  // Verify input is sorted in ascending order
  if (!std::is_sorted(blockIds.begin(), blockIds.end())) {
    return Error("Checkpoint IDs must be sorted in ascending order");
  }

  // Check for duplicates
  for (size_t i = 1; i < blockIds.size(); ++i) {
    if (blockIds[i] == blockIds[i - 1]) {
      return Error("Checkpoint IDs must not contain duplicates");
    }
  }

  // Verify existing checkpoint IDs match the input sequence if there's overlap
  size_t minSize = std::min(meta_.checkpointIds.size(), blockIds.size());
  for (size_t i = 0; i < minSize; ++i) {
    if (meta_.checkpointIds[i] != blockIds[i]) {
      return Error("Checkpoint ID mismatch at index " + std::to_string(i) +
                   ": existing=" + std::to_string(meta_.checkpointIds[i]) + ", new=" + std::to_string(blockIds[i]));
    }
  }

  // Verify all checkpoint IDs are within valid range
  // Checkpoints must be less than the next block ID (i.e., <= last block ID)
  uint64_t nextBlockId = getNextBlockId();
  for (uint64_t checkpointId : blockIds) {
    if (checkpointId >= nextBlockId) {
      return Error("Checkpoint ID " + std::to_string(checkpointId) + " exceeds or equals next block ID " +
                   std::to_string(nextBlockId));
    }
  }

  // Update checkpoint IDs
  meta_.checkpointIds = blockIds;

  // Save index with updated checkpoints
  if (!saveIndex()) {
    return Error("Failed to save index after updating checkpoints");
  }

  log().info << "Updated checkpoints: count=" << meta_.checkpointIds.size();

  return {};
}

Ledger::Roe<Ledger::ChainNode> Ledger::readBlock(uint64_t blockId) const {
  blockReads_.fetch_add(1, std::memory_order_relaxed);
  // Check if block ID is within valid range
  uint64_t nextBlockId = getNextBlockId();
  uint64_t blockCount = store_.getBlockCount();

  // If ledger is empty, any read should fail
  if (blockCount == 0) {
    return Error("Block ID " + std::to_string(blockId) + " exceeds last block ID (ledger is empty)");
  }

  // Block ID must be less than nextBlockId (i.e., <= last block ID)
  if (blockId >= nextBlockId) {
    return Error("Block ID " + std::to_string(blockId) + " exceeds or equals next block ID " +
                 std::to_string(nextBlockId));
  }

  uint64_t lastBlockId = nextBlockId - 1;
  if (blockId == lastBlockId && latestBlockCache_.has_value()) {
    return *latestBlockCache_;
  }

  // Convert blockId to store index: index = blockId - startingBlockId
  if (blockId < meta_.startingBlockId) {
    return Error("Block ID " + std::to_string(blockId) + " is less than starting block ID " +
                 std::to_string(meta_.startingBlockId));
  }
  uint64_t index = blockId - meta_.startingBlockId;

  // Read block data from store
  auto readResult = store_.readBlock(index);
  if (!readResult.isOk()) {
    return Error("Failed to read block " + std::to_string(blockId) + ": " + readResult.error().message);
  }

  // Deserialize RawBlock from binary string
  auto rawBlockResult = utl::binaryUnpack<Ledger::RawBlock>(readResult.value());
  if (!rawBlockResult.isOk()) {
    return Error("Failed to deserialize block " + std::to_string(blockId) + ": " + rawBlockResult.error().message);
  }
  Ledger::RawBlock rawBlock = rawBlockResult.value();

  // Deserialize Block from RawBlock's data string
  Ledger::Block block;
  if (!block.ltsFromString(rawBlock.data)) {
    return Error("Failed to deserialize block data " + std::to_string(blockId));
  }
  // The store returns what sits at a position; addBlock only ever stored block `blockId` there.
  if (block.index != blockId) {
    return Error("Block " + std::to_string(blockId) + " is stored as block index " + std::to_string(block.index) +
                 ": the ledger's store is numbered wrongly");
  }

  // Create ChainNode from deserialized Block and hash
  Ledger::ChainNode node;
  node.block = block;
  node.hash = rawBlock.hash;

  if (blockId == lastBlockId) {
    latestBlockCache_ = node;
  }
  return node;
}

std::string Ledger::ChainNode::ltsToString() const {
  RawBlock rawBlock;
  rawBlock.data = block.ltsToString();
  rawBlock.hash = hash;
  return utl::binaryPack(rawBlock);
}

bool Ledger::ChainNode::ltsFromString(const std::string& str) {
  auto rawBlockResult = utl::binaryUnpack<RawBlock>(str);
  if (!rawBlockResult.isOk()) {
    return false;
  }
  RawBlock rawBlock = rawBlockResult.value();
  if (!block.ltsFromString(rawBlock.data)) {
    return false;
  }
  hash = rawBlock.hash;
  return true;
}

bool Ledger::loadIndex() {
  std::ifstream file(indexFilePath_, std::ios::binary);
  if (!file) {
    return false;
  }

  try {
    InputArchive ar(file);

    // Read header
    IndexFileHeader header;
    ar & header;

    if (ar.failed()) {
      log().error << "Failed to deserialize index header";
      return false;
    }

    // Verify magic and version
    if (header.magic != IndexFileHeader::MAGIC) {
      log().error << "Invalid index file magic: " << std::hex << header.magic;
      return false;
    }

    if (header.version != IndexFileHeader::CURRENT_VERSION) {
      log().error << "Unsupported index file version: " << header.version;
      return false;
    }

    // Read metadata body
    ar & meta_;

    if (ar.failed()) {
      log().error << "Failed to deserialize metadata";
      return false;
    }

    log().info << "Loaded index: startingBlockId=" << meta_.startingBlockId
               << ", checkpoints=" << meta_.checkpointIds.size();

    return true;
  } catch (const std::exception& e) {
    log().error << "Exception loading index: " << e.what();
    return false;
  }
}

bool Ledger::saveIndex() {
  std::ostringstream bytes(std::ios::binary);
  {
    OutputArchive ar(bytes);
    IndexFileHeader header;
    ar & header;
    ar & meta_;
  }
  if (!bytes.good()) {
    log().error << "Failed to write index file";
    return false;
  }
  if (auto replaced = utl::replaceFile(indexFilePath_, bytes.str()); !replaced) {
    log().error << "Failed to save index: " << replaced.error().message;
    return false;
  }
  return true;
}

uint64_t Ledger::countSizeFromBlockId(uint64_t blockId) const {
  return store_.countSizeFromBlockId(blockId);
}

Ledger::Roe<Ledger::ChainNode> Ledger::readLastBlock() const {
  uint64_t nextBlockId = getNextBlockId();
  if (nextBlockId <= getStartingBlockId()) {
    return Error("No blocks in ledger");
  }
  if (latestBlockCache_.has_value()) {
    return *latestBlockCache_;
  }
  return readBlock(nextBlockId - 1);
}

Ledger::Roe<Ledger::ChainNode> Ledger::findBlockByTimestamp(int64_t timestamp) const {
  const uint64_t start = meta_.startingBlockId;
  const uint64_t nextBlockId = getNextBlockId();
  if (start >= nextBlockId) {
    return Error("No blocks in ledger");
  }
  uint64_t low = start;
  uint64_t high = nextBlockId;
  while (low < high) {
    uint64_t mid = low + (high - low) / 2;
    auto result = readBlock(mid);
    if (!result) {
      return Error("Failed to read block " + std::to_string(mid) +
                   " during findBlockByTimestamp: " + result.error().message);
    }
    if (result.value().block.timestamp >= timestamp) {
      high = mid;
    } else {
      low = mid + 1;
    }
  }
  if (low >= nextBlockId) {
    return Error("No block with timestamp >= " + std::to_string(timestamp));
  }
  return readBlock(low);
}

Ledger::Roe<void> Ledger::cleanupData() {
  std::error_code ec;

  if (std::filesystem::exists(volumesDir_, ec)) {
    std::filesystem::remove_all(volumesDir_, ec);
    if (ec) {
      return Error("Failed to remove volumes directory: " + ec.message());
    }
  }

  // Remove index file
  if (std::filesystem::exists(indexFilePath_, ec)) {
    std::filesystem::remove(indexFilePath_, ec);
    if (ec) {
      return Error("Failed to remove index file: " + ec.message());
    }
  }

  log().info << "Cleaned up ledger data at " << workDir_;

  return {};
}

} // namespace pp::ledger
