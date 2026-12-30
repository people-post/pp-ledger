#include "client/AmpLedgerTransport.h"
#include "client/Replies.h"
#include "ledger/client/Client.h"
#include <algorithm>
#include <variant>
#include <thread>
#include <random>
#include "common/Logger.h"
#include "ledger/common/BinaryPack.hpp"
#include "common/Serialize.hpp"
#include "ledger/common/Utilities.h"

#include <sstream>

namespace pp::ledger {

std::ostream& operator<<(std::ostream& os, const Client::Request& req) {
  os << "Request{version=" << req.version << ", type=" << req.type << ", payload=" << req.payload.size() << " bytes}";
  return os;
}

std::string Client::SignedTip::signingMessage() const {
  return std::string("pp-ledger/signed-tip/v1") + utl::binaryPack(networkId) + utl::binaryPack(generation) +
         utl::binaryPack(height) + utl::binaryPack(blockHash);
}

bool Client::SignedTip::verify(const std::string& publicKey) const {
  return utl::mlDsaVerify(publicKey, signingMessage(), signature);
}

std::string Client::SignedTip::ltsToString() const {
  std::ostringstream oss(std::ios::binary);
  OutputArchive ar(oss);
  ar & VERSION & *this;
  return oss.str();
}

bool Client::SignedTip::ltsFromString(const std::string& str) {
  std::istringstream iss(str, std::ios::binary);
  InputArchive ar(iss);
  uint32_t version = 0;
  ar & version;
  if (version != VERSION) {
    return false;
  }
  ar&* this;
  return !ar.failed();
}

std::string Client::SignedFinal::signingMessage() const {
  return std::string("pp-ledger/signed-final/v1") + utl::binaryPack(networkId) + utl::binaryPack(generation) +
         utl::binaryPack(tipHeight) + utl::binaryPack(tipHash) + utl::binaryPack(hasFinal) +
         utl::binaryPack(finalHeight) + utl::binaryPack(finalHash) + utl::binaryPack(finalSlot);
}

bool Client::SignedFinal::verify(const std::string& publicKey) const {
  return utl::mlDsaVerify(publicKey, signingMessage(), signature);
}

bool Client::SignedFinal::names(const SignedTip& tip) const {
  return networkId == tip.networkId && generation == tip.generation && tipHeight == tip.height &&
         tipHash == tip.blockHash;
}

bool Client::SignedFinal::sameNaming(const SignedFinal& other) const {
  return networkId == other.networkId && generation == other.generation && tipHeight == other.tipHeight &&
         tipHash == other.tipHash && hasFinal == other.hasFinal && finalHeight == other.finalHeight &&
         finalHash == other.finalHash && finalSlot == other.finalSlot;
}

std::string Client::SignedFinal::ltsToString() const {
  std::ostringstream oss(std::ios::binary);
  OutputArchive ar(oss);
  ar & VERSION & *this;
  return oss.str();
}

std::optional<uint32_t> Client::SignedFinal::versionOf(const std::string& str) {
  std::istringstream iss(str, std::ios::binary);
  InputArchive ar(iss);
  uint32_t version = 0;
  ar & version;
  if (ar.failed()) {
    return std::nullopt;
  }
  return version;
}

bool Client::SignedFinal::ltsFromString(const std::string& str) {
  std::istringstream iss(str, std::ios::binary);
  InputArchive ar(iss);
  uint32_t version = 0;
  ar & version;
  if (version != VERSION) {
    return false;
  }
  ar&* this;
  return !ar.failed();
}

std::string Client::RewindReport::ltsToString() const {
  std::ostringstream oss(std::ios::binary);
  OutputArchive ar(oss);
  ar & VERSION & *this;
  return oss.str();
}

bool Client::RewindReport::ltsFromString(const std::string& str) {
  std::istringstream iss(str, std::ios::binary);
  InputArchive ar(iss);
  uint32_t version = 0;
  ar & version;
  if (version != VERSION) {
    return false;
  }
  ar&* this;
  return !ar.failed();
}

std::optional<Client::Equivocation> Client::Equivocation::of(const SignedTip& a, const SignedTip& b) {
  if (a.networkId != b.networkId || a.generation != b.generation || a.height != b.height ||
      a.blockHash == b.blockHash) {
    return std::nullopt;
  }
  Equivocation evidence;
  evidence.first = a.blockHash < b.blockHash ? a : b;
  evidence.second = a.blockHash < b.blockHash ? b : a;
  return evidence;
}

bool Client::Equivocation::verify(const std::string& publicKey) const {
  auto shaped = of(first, second);
  return shaped && *shaped == *this && first.verify(publicKey) && second.verify(publicKey);
}

std::string Client::Equivocation::ltsToString() const {
  std::ostringstream oss(std::ios::binary);
  OutputArchive ar(oss);
  ar & VERSION & *this;
  return oss.str();
}

bool Client::Equivocation::ltsFromString(const std::string& str) {
  std::istringstream iss(str, std::ios::binary);
  InputArchive ar(iss);
  uint32_t version = 0;
  ar & version;
  if (version != VERSION) {
    return false;
  }
  ar&* this;
  return !ar.failed();
}

std::string Client::MinerInfo::signingMessage(const std::string& networkId) const {
  return std::string("pp-ledger/miner-register/v3") + utl::binaryPack(networkId) + utl::binaryPack(id) +
         utl::binaryPack(issuedAt) + utl::binaryPack(peerId);
}

Meta Client::MinerInfo::ltsToMeta() const {
  Meta m;
  m.setUIntForJson("id", id);
  m.set("tLastMessage", tLastMessage);
  m.set("issuedAt", issuedAt);
  if (!peerId.empty()) {
    m.set("peerId", peerId);
  }
  m.set("signatures", utl::binaryPack(signatures));
  return m;
}

Client::Roe<bool> Client::MinerInfo::ltsFromMeta(const Meta& meta) {
  id = meta.getNonNegInt("id").value_or(0);
  tLastMessage = meta.getOrDefault("tLastMessage", int64_t{0});
  issuedAt = meta.getOrDefault("issuedAt", int64_t{0});
  peerId = meta.getOrDefault("peerId", std::string{});
  signatures.clear();
  if (auto packed = meta.getOrDefault("signatures", std::string{}); !packed.empty()) {
    auto unpacked = utl::binaryUnpack<std::vector<std::string>>(packed);
    if (!unpacked) {
      return Error(E_PARSE_ERROR, "Invalid miner signatures: " + unpacked.error().message);
    }
    signatures = std::move(unpacked.value());
  }
  return true;
}

Meta Client::MinerStatus::ltsToMeta() const {
  Meta m;
  m.setUIntForJson("minerId", minerId);
  m.setUIntForJson("stake", stake);
  m.setUIntForJson("nextBlockId", nextBlockId);
  m.setUIntForJson("currentSlot", currentSlot);
  m.setUIntForJson("currentEpoch", currentEpoch);
  m.setUIntForJson("pendingTransactions", pendingTransactions);
  m.setUIntForJson("nStakeholders", nStakeholders);
  m.set("isSlotLeader", isSlotLeader);
  m.set("networkId", networkId);
  return m;
}

Client::Roe<bool> Client::MinerStatus::ltsFromMeta(const Meta& meta) {
  minerId = meta.getNonNegInt("minerId").value_or(0);
  stake = meta.getNonNegInt("stake").value_or(0);
  nextBlockId = meta.getNonNegInt("nextBlockId").value_or(0);
  currentSlot = meta.getNonNegInt("currentSlot").value_or(0);
  currentEpoch = meta.getNonNegInt("currentEpoch").value_or(0);
  pendingTransactions = meta.getNonNegInt("pendingTransactions").value_or(0);
  nStakeholders = meta.getNonNegInt("nStakeholders").value_or(0);
  isSlotLeader = meta.getOrDefault("isSlotLeader", false);
  networkId = meta.getOrDefault("networkId", std::string{});
  return true;
}

Meta Client::BeaconState::ltsToMeta() const {
  Meta m;
  m.set("currentTimestamp", currentTimestamp);
  m.setUIntForJson("checkpointId", checkpointId);
  m.setUIntForJson("nextBlockId", nextBlockId);
  m.setUIntForJson("currentSlot", currentSlot);
  m.setUIntForJson("currentEpoch", currentEpoch);
  m.setUIntForJson("nStakeholders", nStakeholders);
  if (finalizedHeight) {
    m.setUIntForJson("finalizedHeight", *finalizedHeight);
  }
  if (finalitySeconds > 0) {
    m.setUIntForJson("finalitySeconds", finalitySeconds);
  }
  if (!networkId.empty()) {
    m.set("networkId", networkId);
  }
  if (!headHash.empty()) {
    m.set("headHash", headHash);
  }
  if (registryVersion != 0) {
    m.setUIntForJson("registryVersion", registryVersion);
  }
  if (signedTip) {
    m.set("signedTip", signedTip->ltsToString());
  }
  if (generationTip) {
    m.set("generationTip", generationTip->ltsToString());
  }
  if (signedFinal) {
    m.set("signedFinal", signedFinal->ltsToString());
  }
  if (finalFault) {
    m.setUIntForJson("finalFault", *finalFault);
  }
  if (certificate) {
    m.set("certificate", utl::binaryPack(*certificate));
  }
  if (equivocation) {
    m.set("equivocation", equivocation->ltsToString());
  }
  if (rewound) {
    m.set("rewound", rewound->ltsToString());
  }
  if (recovery) {
    m.set("recovery", utl::binaryPack(*recovery));
  }
  return m;
}

Meta Client::BeaconState::toJsonMeta() const {
  Meta m = ltsToMeta();
  for (const char* key : {"headHash", "signedTip", "generationTip", "signedFinal", "certificate", "equivocation",
                          "rewound", "recovery"}) {
    if (auto raw = m.getString(key)) {
      m.set(key, "0x" + utl::hexEncode(*raw));
    }
  }
  return m;
}

Client::Roe<bool> Client::BeaconState::ltsFromMeta(const Meta& meta) {
  currentTimestamp = meta.getOrDefault("currentTimestamp", int64_t{0});
  checkpointId = meta.getNonNegInt("checkpointId").value_or(0);
  nextBlockId = meta.getNonNegInt("nextBlockId").value_or(0);
  currentSlot = meta.getNonNegInt("currentSlot").value_or(0);
  currentEpoch = meta.getNonNegInt("currentEpoch").value_or(0);
  nStakeholders = meta.getNonNegInt("nStakeholders").value_or(0);
  networkId = meta.getOrDefault("networkId", std::string{});
  headHash = meta.getOrDefault("headHash", std::string{});
  registryVersion = meta.getNonNegInt("registryVersion").value_or(0);
  signedTip.reset();
  if (auto packed = meta.getOrDefault("signedTip", std::string{}); !packed.empty()) {
    SignedTip tip;
    if (!tip.ltsFromString(packed)) {
      return Error(E_INVALID_RESPONSE, "Invalid signed tip in beacon state");
    }
    signedTip = std::move(tip);
  }
  generationTip.reset();
  if (auto packed = meta.getOrDefault("generationTip", std::string{}); !packed.empty()) {
    SignedTip tip;
    if (tip.ltsFromString(packed)) {
      generationTip = std::move(tip); // a hint: one this reader cannot read counts as none served
    }
  }
  signedFinal.reset();
  if (auto packed = meta.getOrDefault("signedFinal", std::string{}); !packed.empty()) {
    SignedFinal statement;
    if (statement.ltsFromString(packed)) {
      signedFinal = std::move(statement);
    } else if (SignedFinal::versionOf(packed) == SignedFinal::VERSION) {
      return Error(E_INVALID_RESPONSE, "Invalid signed final block in beacon state");
    }
    // Another version: a later format this reader does not know reads as none served, never as a failed STATUS
    // (the caller falls back to FN009, or counts nothing final).
  }
  finalFault = meta.getNonNegInt("finalFault");
  certificate.reset();
  if (auto packed = meta.getOrDefault("certificate", std::string{}); !packed.empty()) {
    auto record = utl::binaryUnpack<Ledger::Record>(packed);
    if (!record || record.value().type != Ledger::T_BEACON_CERT) {
      return Error(E_INVALID_RESPONSE, "Invalid beacon certificate in beacon state");
    }
    certificate = std::move(record.value());
  }
  equivocation.reset();
  if (auto packed = meta.getOrDefault("equivocation", std::string{}); !packed.empty()) {
    Equivocation evidence;
    if (!evidence.ltsFromString(packed)) {
      return Error(E_INVALID_RESPONSE, "Invalid equivocation evidence in beacon state");
    }
    equivocation = std::move(evidence);
  }
  recovery.reset();
  if (auto packed = meta.getOrDefault("recovery", std::string{}); !packed.empty()) {
    auto status = utl::binaryUnpack<RecoveryStatus>(packed);
    if (!status) {
      return Error(E_INVALID_RESPONSE, "Invalid recovery status in beacon state");
    }
    recovery = std::move(status.value());
  }
  rewound.reset();
  if (auto packed = meta.getOrDefault("rewound", std::string{}); !packed.empty()) {
    RewindReport report;
    if (!report.ltsFromString(packed)) {
      return Error(E_INVALID_RESPONSE, "Invalid rewind report in beacon state");
    }
    rewound = report;
  }
  finalizedHeight.reset();
  if (auto finalized = meta.getNonNegInt("finalizedHeight")) {
    finalizedHeight = *finalized;
  }
  finalitySeconds = meta.getNonNegInt("finalitySeconds").value_or(0);
  return true;
}

std::string Client::requestTypeName(uint32_t type) {
  switch (type) {
    case T_REQ_STATUS:
      return "status";
    case T_REQ_REGISTER:
      return "register";
    case T_REQ_MINER_LIST:
      return "miner_list";
    case T_REQ_CALIBRATION:
      return "calibration";
    case T_REQ_HEALTH:
      return "health";
    case T_REQ_BLOCK_GET:
      return "block_get";
    case T_REQ_BLOCK_ADD:
      return "block_add";
    case T_REQ_BLOCK_WAIT:
      return "block_wait";
    case T_REQ_AUTHORITY_PROOF:
      return "authority_proof";
    case T_REQ_EQUIVOCATION_ADD:
      return "equivocation_add";
    case T_REQ_PRODUCER_STATS:
      return "producer_stats";
    case T_REQ_ACCOUNT_PROOF:
      return "account_proof";
    case T_REQ_ACCOUNT_GET:
      return "account_get";
    case T_REQ_CONFIG_GET:
      return "config_get";
    case T_REQ_DOMAIN_GET:
      return "domain_get";
    case T_REQ_NAME_GET:
      return "name_get";
    case T_REQ_NAME_GET_BY_WALLET:
      return "name_get_by_wallet";
    case T_REQ_TX_GET_BY_WALLET:
      return "tx_get_by_wallet";
    case T_REQ_TX_ADD:
      return "tx_add";
    case T_REQ_TX_GET_BY_INDEX:
      return "tx_get_by_index";
    case T_REQ_TX_PULL:
      return "tx_pull";
    case T_REQ_TX_TO_ACCOUNT:
      return "tx_to_account";
    default:
      return "type_" + std::to_string(type);
  }
}

Meta Client::NodeHealth::ltsToMeta() const {
  Meta m;
  m.set("role", role);
  m.set("peerId", peerId);
  m.set("networkId", networkId);
  m.set("ready", ready);
  if (!notReady.empty()) {
    m.set("notReady", notReady);
  }
  m.setUIntForJson("nextBlockId", nextBlockId);
  if (upstreamNextBlockId) {
    m.setUIntForJson("upstreamNextBlockId", *upstreamNextBlockId);
  }
  if (lastSyncAgeSeconds) {
    m.set("lastSyncAgeSeconds", *lastSyncAgeSeconds);
  }
  if (signedTipHeight) {
    m.setUIntForJson("signedTipHeight", *signedTipHeight);
  }
  m.setUIntForJson("generation", generation);
  m.set("halted", halted);
  if (finalFault) {
    m.setUIntForJson("finalFault", *finalFault);
  }
  m.set("recoveryPending", recoveryPending);
  m.set("standingDown", standingDown);
  m.setUIntForJson("requestQueueDepth", requestQueueDepth);
  m.set("reportAgeMs", reportAgeMs);
  std::vector<Meta::Value> counts;
  counts.reserve(requests.size());
  for (const auto& count : requests) {
    auto c = std::make_shared<Meta>();
    c->setUIntForJson("type", count.type);
    c->setUIntForJson("served", count.served);
    c->setUIntForJson("waitMs", count.waitMs);
    c->setUIntForJson("serviceMs", count.serviceMs);
    counts.push_back(std::move(c));
  }
  m.set("requests", Meta::array(std::move(counts)));
  m.setUIntForJson("requestsBusy", requestsBusy);
  m.setUIntForJson("requestsRefused", requestsRefused);
  m.setUIntForJson("requestsExpired", requestsExpired);
  m.setUIntForJson("loopTurnsSlow", loopTurnsSlow);
  m.setUIntForJson("loopTurnMaxMs", loopTurnMaxMs);
  const auto setOptional = [&m](const char* key, const std::optional<uint64_t>& value) {
    if (value) {
      m.setUIntForJson(key, *value);
    }
  };
  setOptional("rssBytes", rssBytes);
  setOptional("udpReceiveBufferBytes", udpReceiveBufferBytes);
  setOptional("udpReceiveDrops", udpReceiveDrops);
  m.setUIntForJson("minerPeers", minerPeers);
  setOptional("links", links);
  setOptional("blocksSealed", blocksSealed);
  setOptional("blocksCommitted", blocksCommitted);
  setOptional("blocksAbandoned", blocksAbandoned);
  if (lastSealDelayMs) {
    m.set("lastSealDelayMs", *lastSealDelayMs);
  }
  setOptional("txPoolRecords", txPoolRecords);
  setOptional("txPoolBytes", txPoolBytes);
  if (txPoolOldestAgeSeconds) {
    m.set("txPoolOldestAgeSeconds", *txPoolOldestAgeSeconds);
  }
  setOptional("txPoolAdded", txPoolAdded);
  setOptional("txPoolDuplicates", txPoolDuplicates);
  setOptional("txPoolFull", txPoolFull);
  setOptional("txPoolExpired", txPoolExpired);
  setOptional("txPoolIncluded", txPoolIncluded);
  setOptional("txPoolSenderFull", txPoolSenderFull);
  setOptional("txPoolDropped", txPoolDropped);
  if (!version.empty()) {
    m.set("version", version);
  }
  if (!commit.empty()) {
    m.set("commit", commit);
  }
  if (!tag.empty()) {
    m.set("tag", tag);
  }
  if (startTimeSeconds) {
    m.set("startTimeSeconds", *startTimeSeconds);
  }
  setOptional("cpuMs", cpuMs);
  setOptional("threads", threads);
  setOptional("openFds", openFds);
  setOptional("ampTxDatagrams", ampTxDatagrams);
  setOptional("ampTxBytes", ampTxBytes);
  setOptional("ampRxDatagrams", ampRxDatagrams);
  setOptional("ampRxBytes", ampRxBytes);
  setOptional("ampRxRejected", ampRxRejected);
  setOptional("ampReliableSent", ampReliableSent);
  setOptional("ampRetransmits", ampRetransmits);
  setOptional("ampReliableLost", ampReliableLost);
  setOptional("ampRttSamples", ampRttSamples);
  setOptional("ampRttSumMs", ampRttSumMs);
  return m;
}

Client::Roe<bool> Client::NodeHealth::ltsFromMeta(const Meta& meta) {
  role = meta.getOrDefault("role", std::string{});
  peerId = meta.getOrDefault("peerId", std::string{});
  networkId = meta.getOrDefault("networkId", std::string{});
  ready = meta.getOrDefault("ready", false);
  notReady = meta.getOrDefault("notReady", std::string{});
  nextBlockId = meta.getNonNegInt("nextBlockId").value_or(0);
  upstreamNextBlockId = meta.getNonNegInt("upstreamNextBlockId");
  lastSyncAgeSeconds.reset();
  if (meta.contains("lastSyncAgeSeconds")) {
    lastSyncAgeSeconds = meta.getOrDefault("lastSyncAgeSeconds", int64_t{0});
  }
  signedTipHeight = meta.getNonNegInt("signedTipHeight");
  generation = meta.getNonNegInt("generation").value_or(0);
  halted = meta.getOrDefault("halted", false);
  finalFault = meta.getNonNegInt("finalFault");
  recoveryPending = meta.getOrDefault("recoveryPending", false);
  standingDown = meta.getOrDefault("standingDown", false);
  requestQueueDepth = meta.getNonNegInt("requestQueueDepth").value_or(0);
  reportAgeMs = meta.getOrDefault("reportAgeMs", int64_t{-1});
  requests.clear();
  if (const auto* counts = meta.getArray("requests")) {
    for (const auto& value : counts->elements) {
      const auto* c = pp::common::asObject(value);
      if (!c) {
        continue;
      }
      RequestCount count;
      count.type = static_cast<uint32_t>(c->getNonNegInt("type").value_or(0));
      count.served = c->getNonNegInt("served").value_or(0);
      count.waitMs = c->getNonNegInt("waitMs").value_or(0);
      count.serviceMs = c->getNonNegInt("serviceMs").value_or(0);
      requests.push_back(count);
    }
  }
  requestsBusy = meta.getNonNegInt("requestsBusy").value_or(0);
  requestsRefused = meta.getNonNegInt("requestsRefused").value_or(0);
  requestsExpired = meta.getNonNegInt("requestsExpired").value_or(0);
  loopTurnsSlow = meta.getNonNegInt("loopTurnsSlow").value_or(0);
  loopTurnMaxMs = meta.getNonNegInt("loopTurnMaxMs").value_or(0);
  rssBytes = meta.getNonNegInt("rssBytes");
  udpReceiveBufferBytes = meta.getNonNegInt("udpReceiveBufferBytes");
  udpReceiveDrops = meta.getNonNegInt("udpReceiveDrops");
  minerPeers = meta.getNonNegInt("minerPeers").value_or(0);
  links = meta.getNonNegInt("links");
  blocksSealed = meta.getNonNegInt("blocksSealed");
  blocksCommitted = meta.getNonNegInt("blocksCommitted");
  blocksAbandoned = meta.getNonNegInt("blocksAbandoned");
  lastSealDelayMs.reset();
  if (meta.contains("lastSealDelayMs")) {
    lastSealDelayMs = meta.getOrDefault("lastSealDelayMs", int64_t{0});
  }
  txPoolRecords = meta.getNonNegInt("txPoolRecords");
  txPoolBytes = meta.getNonNegInt("txPoolBytes");
  txPoolOldestAgeSeconds.reset();
  if (meta.contains("txPoolOldestAgeSeconds")) {
    txPoolOldestAgeSeconds = meta.getOrDefault("txPoolOldestAgeSeconds", int64_t{0});
  }
  txPoolAdded = meta.getNonNegInt("txPoolAdded");
  txPoolDuplicates = meta.getNonNegInt("txPoolDuplicates");
  txPoolFull = meta.getNonNegInt("txPoolFull");
  txPoolExpired = meta.getNonNegInt("txPoolExpired");
  txPoolIncluded = meta.getNonNegInt("txPoolIncluded");
  txPoolSenderFull = meta.getNonNegInt("txPoolSenderFull");
  txPoolDropped = meta.getNonNegInt("txPoolDropped");
  version = meta.getOrDefault("version", std::string{});
  commit = meta.getOrDefault("commit", std::string{});
  tag = meta.getOrDefault("tag", std::string{});
  startTimeSeconds.reset();
  if (meta.contains("startTimeSeconds")) {
    startTimeSeconds = meta.getOrDefault("startTimeSeconds", int64_t{0});
  }
  cpuMs = meta.getNonNegInt("cpuMs");
  threads = meta.getNonNegInt("threads");
  openFds = meta.getNonNegInt("openFds");
  ampTxDatagrams = meta.getNonNegInt("ampTxDatagrams");
  ampTxBytes = meta.getNonNegInt("ampTxBytes");
  ampRxDatagrams = meta.getNonNegInt("ampRxDatagrams");
  ampRxBytes = meta.getNonNegInt("ampRxBytes");
  ampRxRejected = meta.getNonNegInt("ampRxRejected");
  ampReliableSent = meta.getNonNegInt("ampReliableSent");
  ampRetransmits = meta.getNonNegInt("ampRetransmits");
  ampReliableLost = meta.getNonNegInt("ampReliableLost");
  ampRttSamples = meta.getNonNegInt("ampRttSamples");
  ampRttSumMs = meta.getNonNegInt("ampRttSumMs");
  if (role.empty()) {
    return Error(E_INVALID_RESPONSE, "Health without a role");
  }
  return true;
}

Meta Client::TxGetByWalletResponse::ltsToMeta() const {
  std::vector<Meta::Value> txs;
  txs.reserve(transactions.size());
  for (const auto& tx : transactions) {
    txs.push_back(std::make_shared<Meta>(tx.ltsToMeta()));
  }
  Meta j;
  j.set("transactions", Meta::array(std::move(txs)));
  j.setUIntForJson("nextBlockId", nextBlockId);
  return j;
}

Meta Client::TransfersToResponse::ltsToMeta() const {
  std::vector<Meta::Value> list;
  list.reserve(transfers.size());
  for (const auto& t : transfers) {
    Meta m;
    m.setUIntForJson("height", t.height);
    m.setUIntForJson("index", t.index);
    m.set("type", std::string(t.type == Ledger::T_NEW_USER ? "new-account" : "transfer"));
    m.setUIntForJson("tokenId", t.tokenId);
    m.setUIntForJson("from", t.fromAccountId);
    m.setUIntForJson("amount", t.amount);
    m.setUIntForJson("fee", t.fee);
    m.set("meta", utl::hexEncode(t.meta));
    if (version >= 2) {
      m.set("finalAt", t.finalAt);
      m.set("final", hasFinalized && t.height <= finalizedHeight);
    }
    list.push_back(std::make_shared<Meta>(std::move(m)));
  }
  Meta j;
  j.set("networkId", networkId);
  j.set("genesisHash", utl::hexEncode(genesisHash));
  if (hasFinalized) {
    j.setUIntForJson("finalizedHeight", finalizedHeight);
  }
  j.set("rewound", rewound);
  j.set("transfers", Meta::array(std::move(list)));
  if (version >= 3) {
    std::vector<Meta::Value> from;
    from.reserve(transfersFrom.size());
    for (const auto& t : transfersFrom) {
      Meta m;
      m.setUIntForJson("height", t.height);
      m.setUIntForJson("index", t.index);
      m.set("type", std::string(t.type == Ledger::T_NEW_USER ? "new-account" : "transfer"));
      m.setUIntForJson("tokenId", t.tokenId);
      m.setUIntForJson("to", t.toAccountId);
      m.setUIntForJson("amount", t.amount);
      m.setUIntForJson("fee", t.fee);
      m.set("meta", utl::hexEncode(t.meta));
      m.set("finalAt", t.finalAt);
      m.set("final", hasFinalized && t.height <= finalizedHeight);
      from.push_back(std::make_shared<Meta>(std::move(m)));
    }
    j.set("transfersFrom", Meta::array(std::move(from)));
  }
  j.setUIntForJson("nextHeight", nextHeight);
  j.set("lastHash", utl::hexEncode(lastHash));
  return j;
}

Meta Client::CalibrationResponse::ltsToMeta() const {
  Meta j;
  j.set("msTimestamp", msTimestamp);
  j.setUIntForJson("nextBlockId", nextBlockId);
  return j;
}

Client::Client() = default;

Client::~Client() = default;

void Client::attachAmpTransport(network::AmpHost& runtime, std::string default_peer_key) {
  amp_default_peer_key_ = std::move(default_peer_key);
  transport_ = std::make_unique<AmpLedgerTransport>(runtime, amp_default_peer_key_);
  if (auto* amp = dynamic_cast<AmpLedgerTransport*>(transport_.get())) {
    amp->redirectLogger(log().getFullName() + ".AmpLedgerTransport");
  }
}

Client::Roe<void> Client::setAmpPeer(const std::string& peer_key, const std::string& multiaddr) {
  auto* amp = dynamic_cast<AmpLedgerTransport*>(transport_.get());
  if (!amp) {
    return Error(E_NOT_CONNECTED, "AMP transport not configured");
  }
  if (!amp->registerEndpoint(peer_key, multiaddr)) {
    return Error(E_NOT_CONNECTED, "Failed to register peer endpoint: " + multiaddr);
  }
  amp->setPeerKey(peer_key);
  return {};
}

void Client::setTransport(std::unique_ptr<ILedgerTransport> transport) {
  transport_ = std::move(transport);
}

std::string Client::getErrorMessage(uint16_t errorCode) {
  switch (errorCode) {
    case E_NOT_CONNECTED:
      return "Not connected to server";
    case E_INVALID_RESPONSE:
      return "Invalid response from server";
    case E_SERVER_ERROR:
      return "Server error";
    case E_PARSE_ERROR:
      return "Failed to parse response";
    case E_REQUEST_FAILED:
      return "Request failed";
    case E_ACCOUNT_NOT_FOUND:
      return "No such account";
    default:
      return "Unknown error";
  }
}

std::string Client::packRequest(uint32_t type, const std::string& payload, std::chrono::milliseconds timeout) {
  Request req;
  req.version = Request::VERSION;
  req.type = type;
  req.payload = payload;
  req.deadlineMs = static_cast<uint32_t>(std::clamp<int64_t>(timeout.count(), 0, UINT32_MAX));
  log().debug << "Sending binary request: " << req;
  return utl::binaryPack(req);
}

Client::Roe<std::string> Client::sendRequest(uint32_t type, const std::string& payload,
                                             std::chrono::milliseconds timeout) {
  if (!transport_) {
    return Error(E_NOT_CONNECTED, getErrorMessage(E_NOT_CONNECTED));
  }
  return replies::parseResponse(transport_->roundTrip(packRequest(type, payload, timeout), timeout));
}

void Client::sendRequestAsync(uint32_t type, const std::string& payload, std::chrono::milliseconds timeout,
                              Done<std::string> done) {
  if (!transport_) {
    done(Error(E_NOT_CONNECTED, getErrorMessage(E_NOT_CONNECTED)));
    return;
  }
  transport_->roundTripAsync(
      packRequest(type, payload, timeout), timeout,
      [done = std::move(done)](ILedgerTransport::Roe<std::string> result) { done(replies::parseResponse(result)); });
}

void Client::requestAsync(uint32_t type, const std::string& payload, Done<std::string> done,
                          std::chrono::milliseconds timeout) {
  const bool carriesData =
      type == T_REQ_TX_ADD || type == T_REQ_BLOCK_ADD || type == T_REQ_BLOCK_GET || type == T_REQ_TX_GET_BY_WALLET;
  sendRequestAsync(type, payload, orDefault(timeout, carriesData ? dataTimeout() : fastTimeout()), std::move(done));
}

// BeaconServer API - Block operations (binary T_REQ_BLOCK_GET)

Client::Roe<Ledger::ChainNode> Client::fetchBlock(uint64_t blockId) {
  log().debug << "Requesting block " << blockId;

  std::string payload = utl::binaryPack(blockId);
  auto result = sendRequest(T_REQ_BLOCK_GET, payload, dataTimeout());
  if (!result) {
    return result.error();
  }
  return replies::parseBlock(result.value());
}

Client::Roe<Client::AuthorityProof> Client::fetchAuthorityProof(uint64_t upToBlockId) {
  auto result = sendRequest(T_REQ_AUTHORITY_PROOF, utl::binaryPack(upToBlockId), dataTimeout());
  if (!result) {
    return result.error();
  }
  auto proof = utl::binaryUnpack<AuthorityProof>(result.value());
  if (!proof) {
    return Error(E_INVALID_RESPONSE, "Invalid authority proof: " + proof.error().message);
  }
  return proof.value();
}

void Client::fetchBlockAsync(uint64_t blockId, Done<Ledger::ChainNode> done) {
  sendRequestAsync(T_REQ_BLOCK_GET, utl::binaryPack(blockId), dataTimeout(),
                   [done = std::move(done)](Roe<std::string> result) {
                     done(result ? replies::parseBlock(result.value()) : Roe<Ledger::ChainNode>(result.error()));
                   });
}

void Client::waitForBlockAsync(uint64_t knownNextBlockId, Done<TipReply> done) {
  sendRequestAsync(T_REQ_BLOCK_WAIT, utl::binaryPack(knownNextBlockId), fastTimeout(),
                   [done = std::move(done)](Roe<std::string> result) {
                     done(result ? replies::parseTipReply(result.value()) : Roe<TipReply>(result.error()));
                   });
}

Client::Roe<Client::UserAccount> Client::fetchUserAccount(const uint64_t accountId) {
  log().debug << "Requesting user account: " << accountId;

  std::string payload = utl::binaryPack(accountId);
  auto result = sendRequest(T_REQ_ACCOUNT_GET, payload, dataTimeout());
  if (!result) {
    return result.error();
  }

  UserAccount account;
  if (!account.ltsFromString(result.value())) {
    return Error(E_INVALID_RESPONSE, "Failed to deserialize user account");
  }
  return account;
}

Client::Roe<GenesisAccountMeta> Client::fetchGenesisMeta() {
  auto result = sendRequest(T_REQ_CONFIG_GET, "", dataTimeout());
  if (!result) {
    return result.error();
  }
  GenesisAccountMeta meta;
  if (!meta.ltsFromString(result.value())) {
    return Error(E_INVALID_RESPONSE, "Failed to deserialize the genesis meta");
  }
  return meta;
}

Client::Roe<Client::NodeHealth> Client::fetchHealth() {
  auto result = sendRequest(T_REQ_HEALTH, "", fastTimeout());
  if (!result) {
    return result.error();
  }
  auto meta = utl::binaryUnpack<Meta>(result.value());
  if (!meta) {
    return Error(E_INVALID_RESPONSE, "Failed to unpack health Meta: " + meta.error().message);
  }
  NodeHealth health;
  if (auto parsed = health.ltsFromMeta(meta.value()); !parsed) {
    return Error(parsed.error().code, parsed.error().message);
  }
  return health;
}

Client::Roe<Client::BeaconState> Client::registerMinerServer(const MinerInfo& minerInfo) {
  log().debug << "Registering miner server: " << minerInfo.id;

  std::string payload = utl::binaryPack(minerInfo.ltsToMeta());
  auto result = sendRequest(T_REQ_REGISTER, payload, fastTimeout());
  if (!result) {
    return result.error();
  }
  return replies::parseBeaconState(result.value());
}

void Client::registerMinerServerAsync(const MinerInfo& minerInfo, Done<BeaconState> done,
                                      std::chrono::milliseconds timeout) {
  sendRequestAsync(T_REQ_REGISTER, utl::binaryPack(minerInfo.ltsToMeta()), orDefault(timeout, fastTimeout()),
                   [done = std::move(done)](Roe<std::string> result) {
                     done(result ? replies::parseBeaconState(result.value()) : Roe<BeaconState>(result.error()));
                   });
}

Client::Roe<Client::BeaconState> Client::fetchBeaconState() {
  log().debug << "Requesting beacon state (checkpoint, block)";

  auto result = sendRequest(T_REQ_STATUS, "", fastTimeout());
  if (!result) {
    return result.error();
  }
  return replies::parseBeaconState(result.value());
}

std::string Client::withRemainingDeadline(const std::string& body, uint32_t remainingMs) {
  auto request = utl::binaryUnpack<Request>(body);
  if (!request || request.value().version < 2 || request.value().deadlineMs == 0 ||
      request.value().deadlineMs <= remainingMs || utl::binaryPack(request.value()) != body) {
    return body;
  }
  request.value().deadlineMs = remainingMs;
  return utl::binaryPack(request.value());
}

Client::Roe<std::string> Client::fetchNetworkId() {
  auto state = fetchBeaconState();
  if (!state) {
    return Error(state.error().code, "Cannot read the node's network id: " + state.error().message);
  }
  if (state.value().networkId.empty()) {
    return Error(E_INVALID_RESPONSE, "The node did not say which network it is on (no networkId in its STATUS)");
  }
  return state.value().networkId;
}

void Client::fetchBeaconStateAsync(Done<BeaconState> done) {
  sendRequestAsync(T_REQ_STATUS, "", fastTimeout(), [done = std::move(done)](Roe<std::string> result) {
    done(result ? replies::parseBeaconState(result.value()) : Roe<BeaconState>(result.error()));
  });
}

Client::Roe<Client::CalibrationResponse> Client::fetchCalibration() {
  log().debug << "Requesting precise timestamp for calibration";

  auto result = sendRequest(T_REQ_CALIBRATION, "", fastTimeout());
  if (!result) {
    return result.error();
  }
  return replies::parseCalibration(result.value());
}

void Client::fetchCalibrationAsync(Done<CalibrationResponse> done) {
  sendRequestAsync(T_REQ_CALIBRATION, "", fastTimeout(), [done = std::move(done)](Roe<std::string> result) {
    done(result ? replies::parseCalibration(result.value()) : Roe<CalibrationResponse>(result.error()));
  });
}

Client::Roe<std::vector<Client::MinerInfo>> Client::fetchMinerList() {
  log().debug << "Requesting miner list";

  auto result = sendRequest(T_REQ_MINER_LIST, "", fastTimeout());
  if (!result) {
    return result.error();
  }
  return replies::parseMinerList(result.value());
}

void Client::fetchMinerListAsync(Done<std::vector<MinerInfo>> done, std::chrono::milliseconds timeout) {
  sendRequestAsync(
      T_REQ_MINER_LIST, "", orDefault(timeout, fastTimeout()), [done = std::move(done)](Roe<std::string> result) {
        done(result ? replies::parseMinerList(result.value()) : Roe<std::vector<MinerInfo>>(result.error()));
      });
}

Client::Roe<Client::DomainProof> Client::fetchDomainProof(const std::string& domain) {
  log().debug << "Requesting the proof of domain " << domain;
  auto result = sendRequest(T_REQ_DOMAIN_GET, utl::binaryPack(domain), dataTimeout());
  if (!result) {
    return result.error();
  }
  auto proof = utl::binaryUnpack<DomainProof>(result.value());
  if (!proof) {
    return Error(E_INVALID_RESPONSE, "Failed to unpack the domain proof: " + proof.error().message);
  }
  return proof.value();
}

Client::Roe<Client::AccountProof> Client::fetchAccountProof(uint64_t accountId) {
  log().debug << "Requesting the proof of account " << accountId;
  auto result = sendRequest(T_REQ_ACCOUNT_PROOF, utl::binaryPack(accountId), dataTimeout());
  if (!result) {
    return result.error();
  }
  auto proof = utl::binaryUnpack<AccountProof>(result.value());
  if (!proof) {
    return Error(E_INVALID_RESPONSE, "Failed to unpack the account proof: " + proof.error().message);
  }
  return proof.value();
}

Client::Roe<Client::ProducerStatsResponse> Client::fetchProducerStats(const ProducerStatsRequest& request) {
  log().debug << "Requesting producer stats: blocks " << request.fromBlockId << " to " << request.toBlockId;
  auto result = sendRequest(T_REQ_PRODUCER_STATS, utl::binaryPack(request), dataTimeout());
  if (!result) {
    return result.error();
  }
  auto response = utl::binaryUnpack<ProducerStatsResponse>(result.value());
  if (!response) {
    return Error(E_INVALID_RESPONSE, "Failed to unpack producer stats: " + response.error().message);
  }
  return response.value();
}

Client::Roe<Client::TransfersToResponse> Client::fetchTransfersTo(const TransfersToRequest& request) {
  log().debug << "Requesting transfers to " << request.accountId << " from block " << request.fromHeight
              << (request.throughTip ? " through the tip" : "");
  // The lowest version that carries what is asked: a reader still reads from a node before the one it does not need.
  TransfersToRequest sent = request;
  sent.version = request.alsoFrom ? 3 : request.throughTip ? 2 : 1;
  auto result = sendRequest(T_REQ_TX_TO_ACCOUNT, utl::binaryPack(sent), dataTimeout());
  if (!result) {
    return result.error();
  }
  auto response = utl::binaryUnpack<TransfersToResponse>(result.value());
  if (!response) {
    return Error(E_INVALID_RESPONSE, "Failed to unpack transfers to an account: " + response.error().message);
  }
  if (response.value().version != sent.version) {
    return Error(E_INVALID_RESPONSE, "Transfers to an account: a reply of version " +
                                         std::to_string(response.value().version) + " to a request of version " +
                                         std::to_string(sent.version));
  }
  if (response.value().finalAtsMismatch ||
      std::any_of(response.value().transfers.begin(), response.value().transfers.end(),
                  [&sent](const TransferTo& t) { return sent.version >= 2 && t.finalAt <= 0; }) ||
      std::any_of(response.value().transfersFrom.begin(), response.value().transfersFrom.end(),
                  [](const TransferFrom& t) { return t.finalAt <= 0; })) {
    return Error(E_INVALID_RESPONSE, "Transfers to an account: a transfer without its block's final time");
  }
  if (!sent.alsoFrom && !response.value().transfersFrom.empty()) {
    return Error(E_INVALID_RESPONSE, "Transfers to an account: transfers from it, not asked for");
  }
  return response.value();
}

Client::Roe<Client::TxGetByWalletResponse> Client::fetchTransactionsByWallet(const TxGetByWalletRequest& request) {
  log().debug << "Requesting transactions by wallet: " << request.walletId << " " << request.beforeBlockId;

  std::string payload = utl::binaryPack(request);
  auto result = sendRequest(T_REQ_TX_GET_BY_WALLET, payload, dataTimeout());

  if (!result) {
    return result.error();
  }

  auto responseResult = utl::binaryUnpack<TxGetByWalletResponse>(result.value());
  if (!responseResult) {
    return Error(E_INVALID_RESPONSE,
                 "Failed to unpack transactions by wallet response: " + responseResult.error().message);
  }
  return responseResult.value();
}

Client::Roe<Ledger::Record> Client::fetchTransactionByIndex(const TxGetByIndexRequest& request) {
  log().debug << "Requesting transaction by index: " << request.txIndex;

  std::string payload = utl::binaryPack(request);
  auto result = sendRequest(T_REQ_TX_GET_BY_INDEX, payload, dataTimeout());

  if (!result) {
    return result.error();
  }

  auto responseResult = utl::binaryUnpack<Ledger::Record>(result.value());
  if (!responseResult) {
    return Error(E_INVALID_RESPONSE,
                 "Failed to unpack transaction by index response: " + responseResult.error().message);
  }
  return responseResult.value();
}

Client::Roe<Client::TipReply> Client::addBlock(const Ledger::ChainNode& block) {
  log().debug << "Adding block " << block.block.index;

  std::string payload = block.ltsToString();
  auto result = sendRequest(T_REQ_BLOCK_ADD, payload, dataTimeout());
  if (!result) {
    return result.error();
  }
  return replies::parseTipReply(result.value());
}

void Client::addBlockAsync(const Ledger::ChainNode& block, Done<TipReply> done, std::chrono::milliseconds timeout) {
  log().debug << "Adding block " << block.block.index;
  sendRequestAsync(T_REQ_BLOCK_ADD, block.ltsToString(), orDefault(timeout, dataTimeout()),
                   [done = std::move(done)](Roe<std::string> result) {
                     done(result ? replies::parseTipReply(result.value()) : Roe<TipReply>(result.error()));
                   });
}

// MinerServer API - Transaction operations

Client::Roe<std::string> Client::submitTransaction(const Ledger::Record& record, std::chrono::milliseconds maxWait) {
  using Clock = std::chrono::steady_clock;
  auto deadline = Clock::now() + maxWait;
  // The transaction's own window bounds it too: past it, no node would take it.
  if (auto typed = record.decode()) {
    std::visit(
        [&](const auto& tx) {
          using T = std::decay_t<decltype(tx)>;
          if constexpr (std::is_base_of_v<Ledger::TxIdempotencyWindow, T>) {
            if (tx.validationTsMax > 0) {
              const auto left =
                  std::chrono::seconds(tx.validationTsMax) -
                  std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch());
              deadline = std::min(deadline, Clock::now() + std::max(left, std::chrono::seconds(0)));
            }
          }
        },
        typed.value());
  }
  const std::string body = utl::binaryPack(record);
  std::mt19937 rng{std::random_device{}()};
  auto backoff = std::chrono::milliseconds(500);
  for (;;) {
    auto result = sendRequest(T_REQ_TX_ADD, body, dataTimeout());
    if (result || !isRetryable(result.error())) {
      return result;
    }
    auto wait = result.error().retryAfterMs > 0 ? std::chrono::milliseconds(result.error().retryAfterMs) : backoff;
    backoff = std::min(backoff * 2, std::chrono::milliseconds(10000));
    wait = std::chrono::milliseconds(static_cast<int64_t>(static_cast<double>(wait.count()) *
                                                          std::uniform_real_distribution<double>(0.8, 1.2)(rng)));
    if (Clock::now() + wait >= deadline) {
      return result;
    }
    log().info << "Transaction not taken yet (" << result.error().message << "): sending it again in " << wait.count()
               << " ms";
    std::this_thread::sleep_for(wait);
  }
}

Client::Roe<void> Client::addTransaction(const Ledger::Record& record) {
  log().debug << "Adding transaction";

  std::string payload = utl::binaryPack(record);
  auto result = sendRequest(T_REQ_TX_ADD, payload, dataTimeout());
  if (!result) {
    return result.error();
  }

  return {};
}

void Client::pullTransactionsAsync(uint64_t slot, Done<std::vector<Ledger::Record>> done,
                                   std::chrono::milliseconds timeout) {
  sendRequestAsync(
      T_REQ_TX_PULL, utl::binaryPack(slot), orDefault(timeout, dataTimeout()),
      [done = std::move(done)](Roe<std::string> result) {
        if (!result) {
          done(Roe<std::vector<Ledger::Record>>(result.error()));
          return;
        }
        auto records = utl::binaryUnpack<std::vector<Ledger::Record>>(result.value());
        done(records ? Roe<std::vector<Ledger::Record>>(std::move(records.value()))
                     : Roe<std::vector<Ledger::Record>>(Error(E_INVALID_RESPONSE, "Invalid transaction pull reply")));
      });
}

Client::Roe<std::string> Client::addEquivocation(const Equivocation& evidence) {
  return sendRequest(T_REQ_EQUIVOCATION_ADD, evidence.ltsToString(), dataTimeout());
}

void Client::addEquivocationAsync(const Equivocation& evidence, Done<std::string> done,
                                  std::chrono::milliseconds timeout) {
  sendRequestAsync(T_REQ_EQUIVOCATION_ADD, evidence.ltsToString(), orDefault(timeout, dataTimeout()), std::move(done));
}

void Client::addTransactionAsync(const Ledger::Record& record, Done<void> done, std::chrono::milliseconds timeout) {
  sendRequestAsync(
      T_REQ_TX_ADD, utl::binaryPack(record), orDefault(timeout, dataTimeout()),
      [done = std::move(done)](Roe<std::string> result) { done(result ? Roe<void>() : Roe<void>(result.error())); });
}

// MinerServer API - Status

Client::Roe<Client::MinerStatus> Client::fetchMinerStatus() {
  log().debug << "Requesting miner status";

  auto result = sendRequest(T_REQ_STATUS, "", fastTimeout());
  if (!result) {
    return result.error();
  }

  auto metaResult = utl::binaryUnpack<Meta>(result.value());
  if (!metaResult) {
    return Error(E_INVALID_RESPONSE, "Failed to unpack miner status Meta: " + metaResult.error().message);
  }
  MinerStatus status;
  auto parseResult = status.ltsFromMeta(metaResult.value());
  if (!parseResult) {
    return Error(parseResult.error().code, parseResult.error().message);
  }
  return status;
}

} // namespace pp::ledger
