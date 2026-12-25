#include "server/BeaconServer.h"
#include "ledger/chain/Genesis.h"
#include "ledger/operation/Operation.h"
#include "ledger/chain/ConfigPolicy.h"
#include "server/BlockAddPolicy.h"
#include "ledger/client/Client.h"
#include "ledger/ledger/Ledger.h"
#include "ledger/common/BinaryPack.hpp"
#include "common/Logger.h"
#include "common/FileSync.h"
#include "ledger/common/Utilities.h"
#include "ledger/consensus/EpochSeed.h"
#include <sodium.h>
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <set>
#include "common/io/Json.h"

namespace pp::ledger {
namespace {
using pp::common::Array;
using pp::common::ArrayPtr;
using pp::common::asNonNegInt;
using pp::common::asObject;
using pp::common::asString;
using pp::common::Object;
using pp::common::ObjectPtr;
using pp::common::Value;
using pp::common::io::valueToJsonString;

pp::Roe<std::string> encodeObjectPretty(const Object& o) {
  auto r = valueToJsonString(Value(std::make_shared<Object>(o)), 2);
  if (!r.isOk()) {
    return pp::Error(r.error().message);
  }
  return r.value();
}
} // namespace

namespace {

/**
 * The beacon signing key pair under `workDir` (beacon-authority B006): both files must exist and
 * belong together.
 */
BeaconServer::Roe<utl::MlDsaKeyPair> loadBeaconSigningKey(const std::string& workDir, const std::string& keyName,
                                                          const std::string& pubName) {
  const std::filesystem::path keyPath = std::filesystem::path(workDir) / keyName;
  const std::filesystem::path pubPath = std::filesystem::path(workDir) / pubName;
  if (!std::filesystem::exists(keyPath) || !std::filesystem::exists(pubPath)) {
    return BeaconServer::Error(BeaconServer::E_CONFIG, "Beacon signing key needs both " + keyName + " and " + pubName);
  }
  auto privateKey = utl::readPrivateKey(keyName, workDir);
  if (!privateKey) {
    return BeaconServer::Error(BeaconServer::E_CONFIG,
                               "Failed to read beacon signing key: " + privateKey.error().message);
  }
  std::ifstream pubFile(pubPath);
  std::string pubHex((std::istreambuf_iterator<char>(pubFile)), std::istreambuf_iterator<char>());
  pubHex.erase(std::remove_if(pubHex.begin(), pubHex.end(), [](unsigned char c) { return std::isspace(c); }),
               pubHex.end());
  const std::string publicKey = utl::hexDecode(pubHex);
  if (publicKey.size() != utl::kMlDsaPublicKeyBytes) {
    return BeaconServer::Error(BeaconServer::E_CONFIG, pubPath.string() + " is not a hex ML-DSA-65 public key");
  }
  const std::string probe = "pp-ledger/beacon-signing-key-probe/v1";
  auto sig = utl::mlDsaSign(privateKey.value(), probe);
  if (!sig || !utl::mlDsaVerify(publicKey, probe, sig.value())) {
    return BeaconServer::Error(BeaconServer::E_CONFIG, keyName + " and " + pubName + " do not match");
  }
  utl::MlDsaKeyPair pair;
  pair.publicKey = publicKey;
  pair.privateKey = privateKey.value();
  return pair;
}

/**
 * A beacon signing key from the environment (`variable` or `variable`_FILE: the hex private key);
 * its public key is derived. None when unset.
 */
BeaconServer::Roe<std::optional<utl::MlDsaKeyPair>> beaconSigningKeyFromEnv(const std::string& variable) {
  auto secret = env_config::secret(variable);
  if (!secret) {
    return BeaconServer::Error(BeaconServer::E_CONFIG, secret.error().message);
  }
  if (!secret.value()) {
    return std::optional<utl::MlDsaKeyPair>{};
  }
  utl::MlDsaKeyPair pair;
  pair.privateKey = utl::hexDecode(*secret.value());
  auto publicKey = network::PublicKeyFromPrivateKey(pair.privateKey);
  if (!publicKey) {
    return BeaconServer::Error(BeaconServer::E_CONFIG, variable + ": " + publicKey.error().message);
  }
  pair.publicKey = publicKey.value();
  return std::optional<utl::MlDsaKeyPair>(std::move(pair));
}

/**
 * Every start: the beacon signing key, and the next one when an operator staged it for a rotation
 * (beacon-authority ba5). The beacon signs with whichever the certificate in force names. Each
 * comes from the environment (PP_BEACON_SIGNING_KEY, PP_BEACON_SIGNING_NEXT_KEY) or its files.
 */
BeaconServer::Roe<std::vector<utl::MlDsaKeyPair>> loadBeaconSigningKeys(const std::string& workDir) {
  std::vector<utl::MlDsaKeyPair> keys;
  auto fromEnv = beaconSigningKeyFromEnv("PP_BEACON_SIGNING_KEY");
  if (!fromEnv) {
    return fromEnv.error();
  }
  if (fromEnv.value()) {
    keys.push_back(*fromEnv.value());
  } else {
    auto current =
        loadBeaconSigningKey(workDir, BeaconServer::FILE_BEACON_SIGNING_KEY, BeaconServer::FILE_BEACON_SIGNING_PUB);
    if (!current) {
      return current.error();
    }
    keys.push_back(current.value());
  }
  auto nextFromEnv = beaconSigningKeyFromEnv("PP_BEACON_SIGNING_NEXT_KEY");
  if (!nextFromEnv) {
    return nextFromEnv.error();
  }
  if (nextFromEnv.value()) {
    keys.push_back(*nextFromEnv.value());
    return keys;
  }
  const auto root = std::filesystem::path(workDir);
  if (std::filesystem::exists(root / BeaconServer::FILE_BEACON_SIGNING_NEXT_KEY) ||
      std::filesystem::exists(root / BeaconServer::FILE_BEACON_SIGNING_NEXT_PUB)) {
    auto next = loadBeaconSigningKey(workDir, BeaconServer::FILE_BEACON_SIGNING_NEXT_KEY,
                                     BeaconServer::FILE_BEACON_SIGNING_NEXT_PUB);
    if (!next) {
      return next.error();
    }
    keys.push_back(next.value());
  }
  return keys;
}

/**
 * --init: the beacon signing key pair, created when neither file exists (an operator may
 * pre-generate them with `pp-client keygen -o keys/beacon-signing`). Returns the raw public key.
 */
BeaconServer::Roe<std::string> loadOrCreateBeaconSigningKey(const std::string& workDir) {
  // Held outside the work directory (PP_BEACON_SIGNING_KEY): nothing is written.
  auto fromEnv = beaconSigningKeyFromEnv("PP_BEACON_SIGNING_KEY");
  if (!fromEnv) {
    return fromEnv.error();
  }
  if (fromEnv.value()) {
    return fromEnv.value()->publicKey;
  }
  const std::filesystem::path keyPath = std::filesystem::path(workDir) / BeaconServer::FILE_BEACON_SIGNING_KEY;
  const std::filesystem::path pubPath = std::filesystem::path(workDir) / BeaconServer::FILE_BEACON_SIGNING_PUB;
  if (!std::filesystem::exists(keyPath) && !std::filesystem::exists(pubPath)) {
    std::error_code ec;
    std::filesystem::create_directories(keyPath.parent_path(), ec);
    auto pair = utl::mlDsaGenerate();
    if (!pair) {
      return BeaconServer::Error(BeaconServer::E_CONFIG,
                                 "Failed to generate beacon signing key: " + pair.error().message);
    }
    if (auto w = utl::writeToNewFile(keyPath.string(), utl::hexEncode(pair->privateKey) + "\n"); !w) {
      return BeaconServer::Error(BeaconServer::E_CONFIG,
                                 "Failed to write " + keyPath.string() + ": " + w.error().message);
    }
    if (auto w = utl::writeToNewFile(pubPath.string(), utl::hexEncode(pair->publicKey) + "\n"); !w) {
      return BeaconServer::Error(BeaconServer::E_CONFIG,
                                 "Failed to write " + pubPath.string() + ": " + w.error().message);
    }
    return pair->publicKey;
  }
  auto pair =
      loadBeaconSigningKey(workDir, BeaconServer::FILE_BEACON_SIGNING_KEY, BeaconServer::FILE_BEACON_SIGNING_PUB);
  if (!pair) {
    return pair.error();
  }
  return pair.value().publicKey;
}

/** A seed chain secret file under `workDir` (hex, 32 bytes); none when it does not exist. */
BeaconServer::Roe<std::optional<std::string>> loadBeaconSeedSecret(const std::string& workDir,
                                                                   const std::string& name) {
  const std::filesystem::path path = std::filesystem::path(workDir) / name;
  if (!std::filesystem::exists(path)) {
    return std::optional<std::string>{};
  }
  std::ifstream in(path);
  std::string hex((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  hex.erase(std::remove_if(hex.begin(), hex.end(), [](unsigned char c) { return std::isspace(c); }), hex.end());
  const std::string secret = utl::hexDecode(hex);
  if (secret.size() != 32) {
    return BeaconServer::Error(BeaconServer::E_CONFIG, path.string() + " is not a hex 32-byte seed secret");
  }
  return std::optional<std::string>(secret);
}

/** Every start: the seed chain secret and the staged next one, each when its file exists. */
BeaconServer::Roe<std::vector<std::string>> loadBeaconSeedSecrets(const std::string& workDir) {
  std::vector<std::string> secrets;
  for (const char* name : {BeaconServer::FILE_BEACON_SEED_SECRET, BeaconServer::FILE_BEACON_SEED_NEXT_SECRET}) {
    auto secret = loadBeaconSeedSecret(workDir, name);
    if (!secret) {
      return secret.error();
    }
    if (secret.value()) {
      secrets.push_back(*secret.value());
    }
  }
  return secrets;
}

/** --init: the seed chain secret, created (0600) when its file does not exist. */
BeaconServer::Roe<std::string> loadOrCreateBeaconSeedSecret(const std::string& workDir) {
  auto existing = loadBeaconSeedSecret(workDir, BeaconServer::FILE_BEACON_SEED_SECRET);
  if (!existing) {
    return existing.error();
  }
  if (existing.value()) {
    return *existing.value();
  }
  std::string secret(32, '\0');
  randombytes_buf(secret.data(), secret.size());
  const std::filesystem::path path = std::filesystem::path(workDir) / BeaconServer::FILE_BEACON_SEED_SECRET;
  if (auto w = utl::writeToNewFile(path.string(), utl::hexEncode(secret) + "\n"); !w) {
    return BeaconServer::Error(BeaconServer::E_CONFIG, "Failed to write " + path.string() + ": " + w.error().message);
  }
  return secret;
}

/** `entry.publicKeys` (hex ML-DSA-65) and optional `minSignatures` (1..count; default all). */
BeaconServer::Roe<Beacon::AccountKeys> parseAccountKeys(const Object& entry, const std::string& where) {
  const Array* keys = entry.getArray("publicKeys");
  if (!keys || keys->elements.empty()) {
    return BeaconServer::Error(BeaconServer::E_CONFIG, where + ".publicKeys must be a non-empty array of hex keys");
  }
  Beacon::AccountKeys out;
  for (const auto& keyValue : keys->elements) {
    auto hex = pp::common::asString(keyValue);
    std::string text = hex ? *hex : std::string{};
    if (text.rfind("0x", 0) == 0) {
      text = text.substr(2);
    }
    std::string key = utl::hexDecode(text);
    if (key.size() != utl::kMlDsaPublicKeyBytes) {
      return BeaconServer::Error(BeaconServer::E_CONFIG,
                                 where + ".publicKeys entries must be hex ML-DSA-65 public keys");
    }
    out.publicKeys.push_back(std::move(key));
  }
  const uint64_t minSignatures = entry.getNonNegInt("minSignatures").value_or(out.publicKeys.size());
  if (minSignatures == 0 || minSignatures > out.publicKeys.size()) {
    return BeaconServer::Error(BeaconServer::E_CONFIG, where + ".minSignatures must be 1..number of keys");
  }
  out.minSignatures = static_cast<uint8_t>(minSignatures);
  return out;
}

} // namespace

// ============ InitFileConfig methods ============

Object BeaconServer::InitFileConfig::ltsToJson() {
  Object j;
  j.set("networkId", networkId);
  {
    // Placeholders: each holder creates its key pair (pp-client keygen -o <name>)
    // and fills in the public key; the beacon never sees their private keys.
    Object accounts;
    for (const char* name : {"genesis", "reserve", "registrar", "fee", "recycle"}) {
      Object entry;
      std::vector<Value> keys{Value(std::string("<hex public key from ") + name + ".pub>")};
      entry.set("publicKeys", Object::array(std::move(keys)));
      accounts.set(name, entry);
    }
    j.set("systemAccounts", accounts);
    // The system accounts' domains (projects/domains): 1-3 capital letters; the genesis account's is
    // the native token's symbol.
    const chain_genesis::SystemNames names = chain_genesis::defaultSystemNames();
    Object systemNames;
    systemNames.set("genesis", names.genesis);
    systemNames.set("reserve", names.reserve);
    systemNames.set("registrar", names.registrar);
    systemNames.set("fee", names.fee);
    systemNames.set("recycle", names.recycle);
    j.set("systemNames", systemNames);
    // The recovery set: held apart from the admin (genesis) keys, used almost never.
    Object recoveryEntry;
    std::vector<Value> recoveryKeys{Value(std::string("<hex public key from recovery1.pub>"))};
    recoveryEntry.set("publicKeys", Object::array(std::move(recoveryKeys)));
    j.set("recovery", recoveryEntry);
  }
  j.setJsonUInt("slotDuration", slotDuration);
  j.setJsonUInt("slotsPerEpoch", slotsPerEpoch);
  j.setJsonUInt("maxCustomMetaSize", maxCustomMetaSize);
  j.setJsonUInt("maxTransactionsPerBlock", maxTransactionsPerBlock);
  j.setJsonUInt("maxBlockBytes", maxBlockBytes);
  {
    std::vector<Value> coeffs;
    for (uint16_t c : minFeeCoefficients) {
      coeffs.push_back(static_cast<int64_t>(c));
    }
    j.set("minFeeCoefficients", Object::array(std::move(coeffs)));
  }
  j.setJsonUInt("freeCustomMetaSize", freeCustomMetaSize);
  j.setJsonUInt("checkpointMinBlocks", checkpointMinBlocks);
  j.setJsonUInt("checkpointMinAgeSeconds", checkpointMinAgeSeconds);
  j.setJsonUInt("maxValidationTimespanSeconds", maxValidationTimespanSeconds);
  j.setJsonUInt("heartbeatSlots", heartbeatSlots);
  j.setJsonUInt("maxIssuancePerEpoch", maxIssuancePerEpoch);
  j.setJsonUInt("newAccountFee", newAccountFee);
  j.setJsonUInt("minerMinStake", minerMinStake);
  j.setJsonUInt("minerRegistrationFee", minerRegistrationFee);
  j.setJsonUInt("minerDueAfterSlots", minerDueAfterSlots);
  j.setJsonUInt("minerMaxMissedSlots", minerMaxMissedSlots);
  j.setJsonUInt("minerReregisterCooldownEpochs", minerReregisterCooldownEpochs);
  j.setJsonUInt("finalitySeconds", finalitySeconds);
  return j;
}

BeaconServer::Roe<void> BeaconServer::InitFileConfig::ltsFromJson(const Object& jd) {
  auto readU64 = [&](const char* field, uint64_t& out, bool required, bool allowZero) -> Roe<void> {
    if (!jd.contains(field)) {
      if (required) {
        return Error(E_CONFIG, std::string("Field '") + field + "' is required");
      }
      return {};
    }
    auto v = jd.getNonNegInt(field);
    if (!v) {
      return Error(E_CONFIG, std::string("Field '") + field + "' must be a non-negative integer");
    }
    if (!allowZero && *v == 0) {
      return Error(E_CONFIG, std::string("Field '") + field + "' must be greater than 0");
    }
    out = *v;
    return {};
  };

  auto id = jd.getString("networkId");
  if (!id || id->empty()) {
    return Error(E_CONFIG, "Field 'networkId' (this chain's name, part of genesis) is required");
  }
  networkId = *id;

  if (jd.contains("slotDuration")) {
    if (auto r = readU64("slotDuration", slotDuration, true, false); !r)
      return r;
  } else {
    slotDuration = DEFAULT_SLOT_DURATION;
  }

  if (jd.contains("slotsPerEpoch")) {
    if (auto r = readU64("slotsPerEpoch", slotsPerEpoch, true, false); !r)
      return r;
  } else {
    slotsPerEpoch = DEFAULT_SLOTS_PER_EPOCH;
  }

  if (jd.contains("maxCustomMetaSize")) {
    if (auto r = readU64("maxCustomMetaSize", maxCustomMetaSize, true, false); !r)
      return r;
  } else {
    maxCustomMetaSize = DEFAULT_MAX_CUSTOM_META_SIZE;
  }

  if (jd.contains("maxTransactionsPerBlock")) {
    if (auto r = readU64("maxTransactionsPerBlock", maxTransactionsPerBlock, true, false); !r)
      return r;
  } else {
    maxTransactionsPerBlock = DEFAULT_MAX_TRANSACTIONS_PER_BLOCK;
  }

  if (jd.contains("maxBlockBytes")) {
    if (auto r = readU64("maxBlockBytes", maxBlockBytes, true, false); !r)
      return r;
  } else {
    maxBlockBytes = DEFAULT_MAX_BLOCK_BYTES;
  }

  if (jd.contains("minFeeCoefficients")) {
    const Array* arr = jd.getArray("minFeeCoefficients");
    if (!arr) {
      return Error(E_CONFIG, "Field 'minFeeCoefficients' must be an array");
    }
    minFeeCoefficients.clear();
    for (const auto& value : arr->elements) {
      auto coefficient = asNonNegInt(value);
      if (!coefficient) {
        return Error(E_CONFIG, "Field 'minFeeCoefficients' values must be non-negative integers");
      }
      if (*coefficient > std::numeric_limits<uint16_t>::max()) {
        return Error(E_CONFIG, "Field 'minFeeCoefficients' values must be <= 65535");
      }
      minFeeCoefficients.push_back(static_cast<uint16_t>(*coefficient));
    }
    if (minFeeCoefficients.empty()) {
      return Error(E_CONFIG, "Field 'minFeeCoefficients' must not be empty");
    }
  }

  if (jd.contains("freeCustomMetaSize")) {
    if (auto r = readU64("freeCustomMetaSize", freeCustomMetaSize, true, true); !r)
      return r;
    if (freeCustomMetaSize > maxCustomMetaSize) {
      return Error(E_CONFIG,
                   "Field 'freeCustomMetaSize' must be less than or equal to "
                   "'maxCustomMetaSize'");
    }
  } else {
    freeCustomMetaSize = DEFAULT_FREE_CUSTOM_META_SIZE;
    if (freeCustomMetaSize > maxCustomMetaSize) {
      freeCustomMetaSize = maxCustomMetaSize;
    }
  }

  if (jd.contains("checkpointMinBlocks")) {
    if (auto r = readU64("checkpointMinBlocks", checkpointMinBlocks, true, true); !r)
      return r;
  } else {
    checkpointMinBlocks = DEFAULT_CHECKPOINT_MIN_BLOCKS;
  }

  if (jd.contains("checkpointMinAgeSeconds")) {
    if (auto r = readU64("checkpointMinAgeSeconds", checkpointMinAgeSeconds, true, true); !r)
      return r;
  } else {
    checkpointMinAgeSeconds = DEFAULT_CHECKPOINT_MIN_AGE_SECONDS;
  }

  if (jd.contains("maxValidationTimespanSeconds")) {
    if (auto r = readU64("maxValidationTimespanSeconds", maxValidationTimespanSeconds, true, false); !r)
      return r;
  } else {
    maxValidationTimespanSeconds = DEFAULT_MAX_VALIDATION_TIMESPAN_SECONDS;
  }

  if (jd.contains("heartbeatSlots")) {
    // Zero allowed: disables empty heartbeats.
    if (auto r = readU64("heartbeatSlots", heartbeatSlots, true, true); !r)
      return r;
  } else {
    // Default: about 5 minutes of slots (projects/finality FN011).
    heartbeatSlots = chain_genesis::defaults::heartbeatSlots(slotDuration, slotsPerEpoch);
  }

  if (auto r = readU64("maxIssuancePerEpoch", maxIssuancePerEpoch, false, true); !r) {
    return r;
  }
  if (auto r = readU64("newAccountFee", newAccountFee, false, true); !r) {
    return r;
  }
  // Omitted: a day (FN001); the range is checked with the rest of the chain config.
  if (auto r = readU64("finalitySeconds", finalitySeconds, false, false); !r) {
    return r;
  }
  if (jd.contains("minerDueAfterSlots")) {
    // Zero allowed: miners are never due.
    if (auto r = readU64("minerDueAfterSlots", minerDueAfterSlots, true, true); !r)
      return r;
  } else {
    minerDueAfterSlots = (DEFAULT_MINER_DUE_SECONDS + slotDuration - 1) / slotDuration;
  }
  for (const auto& [name, field] : {std::pair<const char*, uint64_t*>{"minerMinStake", &minerMinStake},
                                    {"minerRegistrationFee", &minerRegistrationFee},
                                    {"minerMaxMissedSlots", &minerMaxMissedSlots},
                                    {"minerReregisterCooldownEpochs", &minerReregisterCooldownEpochs}}) {
    if (auto r = readU64(name, *field, false, true); !r) {
      return r;
    }
  }

  if (auto accounts = parseSystemAccounts(jd); !accounts) {
    return accounts;
  }
  if (auto recoveryParsed = parseRecovery(jd); !recoveryParsed) {
    return recoveryParsed;
  }
  return parseGenesisMiners(jd);
}

BeaconServer::Roe<void> BeaconServer::InitFileConfig::parseRecovery(const Object& jd) {
  const Object* entry = jd.getObject("recovery");
  if (!entry) {
    return Error(E_CONFIG,
                 "Field 'recovery' {publicKeys, minSignatures, delayEpochs} is required: the key set "
                 "that can replace the admin (genesis) keys");
  }
  auto keys = parseAccountKeys(*entry, "recovery");
  if (!keys) {
    return keys.error();
  }
  recovery = keys.value();
  if (entry->contains("delayEpochs")) {
    auto delay = entry->getNonNegInt("delayEpochs");
    if (!delay || *delay == 0) {
      return Error(E_CONFIG, "recovery.delayEpochs must be a positive integer");
    }
    recoveryDelayEpochs = *delay;
  } else {
    const uint64_t epochSeconds = slotDuration * slotsPerEpoch;
    recoveryDelayEpochs = std::max<uint64_t>(1, (DEFAULT_RECOVERY_DELAY_SECONDS + epochSeconds - 1) / epochSeconds);
  }
  return {};
}

BeaconServer::Roe<void> BeaconServer::InitFileConfig::parseSystemAccounts(const Object& jd) {
  const Object* accounts = jd.getObject("systemAccounts");
  if (!accounts) {
    return Error(E_CONFIG,
                 "Field 'systemAccounts' {genesis, reserve, registrar, fee, recycle} with public keys is required");
  }
  const std::pair<const char*, Beacon::AccountKeys*> slots[] = {{"genesis", &systemAccounts.genesis},
                                                                {"reserve", &systemAccounts.reserve},
                                                                {"registrar", &systemAccounts.registrar},
                                                                {"fee", &systemAccounts.fee},
                                                                {"recycle", &systemAccounts.recycle}};
  for (const auto& [name, slot] : slots) {
    const Object* entry = accounts->getObject(name);
    if (!entry) {
      return Error(E_CONFIG, std::string("systemAccounts.") + name + " is required");
    }
    auto keys = parseAccountKeys(*entry, std::string("systemAccounts.") + name);
    if (!keys) {
      return keys.error();
    }
    *slot = std::move(keys.value());
  }
  // Optional: the system accounts' domains (projects/domains); each omitted one keeps its default, an
  // empty one is none.
  if (jd.contains("systemNames")) {
    const Object* names = jd.getObject("systemNames");
    if (!names) {
      return Error(E_CONFIG, "Field 'systemNames' must be an object {genesis, reserve, registrar, fee, recycle}");
    }
    chain_genesis::SystemNames& out = systemAccounts.names;
    for (const auto& [name, field] : {std::pair<const char*, std::string*>{"genesis", &out.genesis},
                                      {"reserve", &out.reserve},
                                      {"registrar", &out.registrar},
                                      {"fee", &out.fee},
                                      {"recycle", &out.recycle}}) {
      if (names->contains(name)) {
        auto value = names->getString(name);
        if (!value) {
          return Error(E_CONFIG, std::string("systemNames.") + name + " must be a string");
        }
        *field = *value;
      }
    }
    if (auto valid = chain_genesis::checkNames(out); !valid) {
      return Error(E_CONFIG, valid.error().message);
    }
  }
  return {};
}

BeaconServer::Roe<void> BeaconServer::InitFileConfig::parseGenesisMiners(const Object& jd) {
  genesisMiners.clear();
  if (!jd.contains("genesisMiners")) {
    return {};
  }
  const Array* list = jd.getArray("genesisMiners");
  if (!list) {
    return Error(E_CONFIG, "Field 'genesisMiners' must be an array");
  }
  size_t withoutStake = 0;
  for (size_t i = 0; i < list->elements.size(); ++i) {
    const std::string where = "genesisMiners[" + std::to_string(i) + "]";
    const Object* entry = asObject(list->elements[i]);
    if (!entry) {
      return Error(E_CONFIG, where + " must be an object");
    }
    Beacon::GenesisMiner miner;
    auto id = entry->getNonNegInt("id");
    if (!id) {
      return Error(E_CONFIG, where + ".id is required");
    }
    miner.id = *id;
    auto keys = parseAccountKeys(*entry, where);
    if (!keys) {
      return keys.error();
    }
    miner.publicKeys = std::move(keys.value().publicKeys);
    miner.minSignatures = keys.value().minSignatures;
    if (entry->contains("producerKey")) {
      // The miner host's key (WIRE_SCHEMA § Miner producer keys): hex ML-DSA-65, none of its publicKeys.
      auto hex = entry->getString("producerKey");
      std::string text = hex ? *hex : std::string{};
      if (text.rfind("0x", 0) == 0) {
        text = text.substr(2);
      }
      miner.producerKey = utl::hexDecode(text);
      if (miner.producerKey.size() != utl::kMlDsaPublicKeyBytes) {
        return Error(E_CONFIG, where + ".producerKey must be a hex ML-DSA-65 public key");
      }
    }
    if (entry->contains("stake")) {
      auto stake = entry->getNonNegInt("stake");
      if (!stake || *stake == 0) {
        return Error(E_CONFIG, where + ".stake must be a positive integer");
      }
      miner.stake = *stake;
    } else {
      ++withoutStake;
    }
    genesisMiners.push_back(std::move(miner));
  }
  if (withoutStake > 0) {
    const uint64_t share = AccountBuffer::INITIAL_TOKEN_SUPPLY / GENESIS_MINER_STAKE_SHARE / withoutStake;
    for (auto& miner : genesisMiners) {
      if (miner.stake == 0) {
        miner.stake = share;
      }
    }
  }
  return {};
}

// ============ BeaconServer methods ============

BeaconServer::BeaconServer() {
  bindCore(beacon_);
  redirectLogger("BeaconServer");
  beacon_.redirectLogger(log().getFullName() + ".Beacon");
  client_.redirectLogger(log().getFullName() + ".Client");
}

namespace {

/** Config fields `init-config.json` may override on a re-genesis (B032), by their JSON names. */
const std::vector<std::pair<const char*, void (*)(Chain::BlockChainConfig&, const Chain::BlockChainConfig&)>>
    kConfigOverrides = {
        {"slotDuration", [](auto& to, const auto& from) { to.slotDuration = from.slotDuration; }},
        {"slotsPerEpoch", [](auto& to, const auto& from) { to.slotsPerEpoch = from.slotsPerEpoch; }},
        {"maxCustomMetaSize", [](auto& to, const auto& from) { to.maxCustomMetaSize = from.maxCustomMetaSize; }},
        {"maxTransactionsPerBlock",
         [](auto& to, const auto& from) { to.maxTransactionsPerBlock = from.maxTransactionsPerBlock; }},
        {"maxBlockBytes", [](auto& to, const auto& from) { to.maxBlockBytes = from.maxBlockBytes; }},
        {"minFeeCoefficients", [](auto& to, const auto& from) { to.minFeeCoefficients = from.minFeeCoefficients; }},
        {"freeCustomMetaSize", [](auto& to, const auto& from) { to.freeCustomMetaSize = from.freeCustomMetaSize; }},
        {"checkpointMinBlocks",
         [](auto& to, const auto& from) { to.checkpoint.minBlocks = from.checkpoint.minBlocks; }},
        {"checkpointMinAgeSeconds",
         [](auto& to, const auto& from) { to.checkpoint.minAgeSeconds = from.checkpoint.minAgeSeconds; }},
        {"maxValidationTimespanSeconds",
         [](auto& to, const auto& from) { to.maxValidationTimespanSeconds = from.maxValidationTimespanSeconds; }},
        {"heartbeatSlots", [](auto& to, const auto& from) { to.heartbeatSlots = from.heartbeatSlots; }},
        {"maxIssuancePerEpoch", [](auto& to, const auto& from) { to.maxIssuancePerEpoch = from.maxIssuancePerEpoch; }},
        {"newAccountFee", [](auto& to, const auto& from) { to.newAccountFee = from.newAccountFee; }},
        {"minerMinStake", [](auto& to, const auto& from) { to.minerMinStake = from.minerMinStake; }},
        {"minerRegistrationFee",
         [](auto& to, const auto& from) { to.minerRegistrationFee = from.minerRegistrationFee; }},
        {"minerDueAfterSlots", [](auto& to, const auto& from) { to.minerDueAfterSlots = from.minerDueAfterSlots; }},
        {"minerMaxMissedSlots", [](auto& to, const auto& from) { to.minerMaxMissedSlots = from.minerMaxMissedSlots; }},
        {"minerReregisterCooldownEpochs",
         [](auto& to, const auto& from) { to.minerReregisterCooldownEpochs = from.minerReregisterCooldownEpochs; }},
        {"finalitySeconds", [](auto& to, const auto& from) { to.finalitySeconds = from.finalitySeconds; }},
};

/** A re-genesis's snapshot (pp-client export-state), checked against its own root. */
BeaconServer::Roe<StateSnapshot> loadSnapshot(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return BeaconServer::Error("Cannot read state snapshot " + path);
  }
  const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  StateSnapshot snapshot;
  if (!snapshot.ltsFromString(bytes)) {
    return BeaconServer::Error(path + " is not a state snapshot (version " + std::to_string(StateSnapshot::VERSION) +
                               ")");
  }
  if (auto bound = chain_block::validatePredecessorHeader(snapshot.predecessor); !bound) {
    return BeaconServer::Error(path + ": " + bound.error().message);
  }
  if (snapshot.accountsRoot() != snapshot.predecessor.stateRoot) {
    return BeaconServer::Error(path + ": the accounts do not hash to the state root it names");
  }
  return snapshot;
}

} // namespace

BeaconServer::Roe<Beacon::InitConfig> BeaconServer::prepareInit(const std::string& workDir,
                                                                const std::string& importStatePath) {
  log().info << "Initializing new beacon with work directory: " << workDir;

  std::filesystem::path workDirPath(workDir);
  std::filesystem::path initConfigPath = workDirPath / FILE_INIT_CONFIG;

  auto ensured = ensureWorkDirectory(workDir, FILE_SIGNATURE);
  if (!ensured) {
    return Error(ensured.error().code, ensured.error().message);
  }
  if (!std::filesystem::exists(workDirPath / FILE_INIT_CONFIG) && !std::filesystem::exists(workDirPath / FILE_CONFIG)) {
    log().info << "Created work directory: " << workDir;
  }

  // Create or load FILE_INIT_CONFIG using InitFileConfig
  InitFileConfig initFileConfig;

  if (!std::filesystem::exists(initConfigPath)) {
    log().info << "Creating " << FILE_INIT_CONFIG << " with default parameters";

    // Use default values from InitFileConfig struct
    auto encoded = encodeObjectPretty(initFileConfig.ltsToJson());
    if (!encoded) {
      return Error("Failed to encode " + std::string(FILE_INIT_CONFIG) + ": " + encoded.error().message);
    }
    auto result = utl::writeToNewFile(initConfigPath.string(), encoded.value());
    if (!result) {
      return Error("Failed to create " + std::string(FILE_INIT_CONFIG) + ": " + result.error().message);
    }

    return Error("Created " + initConfigPath.string() +
                 ": set networkId and the system accounts' public keys (pp-client keygen -o <name>), then run "
                 "--init again with --genesis-key (or plan an offline-signed genesis: --plan-genesis)");
  } else {
    log().info << "Found existing " << FILE_INIT_CONFIG;
  }

  // Load configuration from FILE_INIT_CONFIG
  log().info << "Loading configuration from: " << initConfigPath.string();

  auto jsonResult = utl::loadJsonFile(initConfigPath.string());
  if (!jsonResult) {
    return Error("Failed to load init config file: " + jsonResult.error().message);
  }

  auto parseResult = initFileConfig.ltsFromJson(jsonResult.value());
  if (!parseResult) {
    return Error("Failed to parse init config file: " + parseResult.error().message);
  }

  log().info << "Configuration:";
  log().info << "  Slot duration: " << initFileConfig.slotDuration << " seconds";
  log().info << "  Slots per epoch: " << initFileConfig.slotsPerEpoch;
  log().info << "  Max custom meta size: " << initFileConfig.maxCustomMetaSize;
  log().info << "  Max transactions per block: " << initFileConfig.maxTransactionsPerBlock;
  log().info << "  Heartbeat slots: " << initFileConfig.heartbeatSlots;
  log().info << "  Max issuance per epoch: " << initFileConfig.maxIssuancePerEpoch;
  log().info << "  New account fee: " << initFileConfig.newAccountFee;
  log().info << "  Finality (seconds): " << initFileConfig.finalitySeconds;

  // Prepare init configuration
  Beacon::InitConfig initConfig;
  initConfig.workDir = workDir + "/" + DIR_DATA;
  initConfig.chain.slotDuration = initFileConfig.slotDuration;
  initConfig.chain.slotsPerEpoch = initFileConfig.slotsPerEpoch;
  initConfig.chain.maxCustomMetaSize = initFileConfig.maxCustomMetaSize;
  initConfig.chain.maxTransactionsPerBlock = initFileConfig.maxTransactionsPerBlock;
  initConfig.chain.maxBlockBytes = initFileConfig.maxBlockBytes;
  initConfig.chain.minFeeCoefficients = initFileConfig.minFeeCoefficients;
  if (initFileConfig.freeCustomMetaSize > std::numeric_limits<uint32_t>::max()) {
    return Error("freeCustomMetaSize exceeds uint32_t range");
  }
  initConfig.chain.freeCustomMetaSize = static_cast<uint32_t>(initFileConfig.freeCustomMetaSize);
  initConfig.chain.checkpoint.minBlocks = initFileConfig.checkpointMinBlocks;
  initConfig.chain.checkpoint.minAgeSeconds = initFileConfig.checkpointMinAgeSeconds;
  initConfig.chain.maxValidationTimespanSeconds = initFileConfig.maxValidationTimespanSeconds;
  initConfig.chain.heartbeatSlots = initFileConfig.heartbeatSlots;
  initConfig.chain.maxIssuancePerEpoch = initFileConfig.maxIssuancePerEpoch;
  initConfig.chain.newAccountFee = initFileConfig.newAccountFee;
  initConfig.chain.minerMinStake = initFileConfig.minerMinStake;
  initConfig.chain.minerRegistrationFee = initFileConfig.minerRegistrationFee;
  initConfig.chain.minerDueAfterSlots = initFileConfig.minerDueAfterSlots;
  initConfig.chain.minerMaxMissedSlots = initFileConfig.minerMaxMissedSlots;
  initConfig.chain.minerReregisterCooldownEpochs = initFileConfig.minerReregisterCooldownEpochs;
  initConfig.chain.finalitySeconds = initFileConfig.finalitySeconds;
  // Programs start off, with the default limits; a T_CONFIG switches one on (projects/programs).
  initConfig.chain.programs = chain_genesis::defaultPrograms();
  initConfig.chain.networkId = initFileConfig.networkId;
  if (!importStatePath.empty()) {
    // A re-genesis (B032): the old network's config, but for what init-config.json sets.
    auto snapshot = loadSnapshot(importStatePath);
    if (!snapshot) {
      return snapshot.error();
    }
    if (snapshot.value().predecessor.networkId == initFileConfig.networkId) {
      return Error("A re-genesis needs a new networkId: '" + initFileConfig.networkId + "' is the old network's");
    }
    if (!initFileConfig.genesisMiners.empty()) {
      return Error("A re-genesis imports its miners: remove genesisMiners from " + std::string(FILE_INIT_CONFIG));
    }
    Chain::BlockChainConfig chain = snapshot.value().config;
    for (const auto& [key, take] : kConfigOverrides) {
      if (jsonResult.value().contains(key)) {
        take(chain, initConfig.chain);
      }
    }
    chain.networkId = initFileConfig.networkId;
    initConfig.chain = chain;
    log().info << "  Re-genesis: " << snapshot.value().accounts.size() << " accounts of network '"
               << snapshot.value().predecessor.networkId << "' at block " << snapshot.value().predecessor.height << " ("
               << importStatePath << ")";
    initConfig.import = std::move(snapshot.value());
  }
  if (auto liveness = chain_tx::validateLivenessSettings(initConfig.chain); !liveness) {
    return Error("Invalid init config: " + liveness.error().message);
  }
  if (auto limits = chain_tx::validateBlockLimits(initConfig.chain); !limits) {
    return Error("Invalid init config: " + limits.error().message);
  }
  if (auto finality = chain_tx::validateFinality(initConfig.chain); !finality) {
    return Error("Invalid init config: " + finality.error().message);
  }
  if (auto programs = chain_tx::validatePrograms(initConfig.chain.programs); !programs) {
    return Error("Invalid init config: " + programs.error().message);
  }
  initConfig.miners = initFileConfig.genesisMiners;
  log().info << "  Genesis miners: " << initConfig.miners.size();

  auto signingKey = loadOrCreateBeaconSigningKey(workDir);
  if (!signingKey) {
    return signingKey.error();
  }
  initConfig.authority.recovery.publicKeys = initFileConfig.recovery.publicKeys;
  initConfig.authority.recovery.minSignatures = initFileConfig.recovery.minSignatures;
  initConfig.authority.recovery.delayEpochs = initFileConfig.recoveryDelayEpochs;
  initConfig.authority.beacon.generation = 1;
  initConfig.authority.beacon.publicKey = signingKey.value();
  initConfig.authority.beacon.cutoverHeight = 0;
  auto seedSecret = loadOrCreateBeaconSeedSecret(workDir);
  if (!seedSecret) {
    return seedSecret.error();
  }
  initConfig.authority.beacon.seedAnchor =
      consensus::beaconSeedValue(seedSecret.value(), consensus::kDefaultBeaconSeedChainLength);
  initConfig.authority.beacon.seedAnchorEpoch = 0;
  initConfig.authority.beacon.seedChainLength = consensus::kDefaultBeaconSeedChainLength;
  log().info << "  Recovery set: " << initConfig.authority.recovery.publicKeys.size() << " key(s), "
             << static_cast<int>(initConfig.authority.recovery.minSignatures) << " to sign, delay "
             << initConfig.authority.recovery.delayEpochs << " epoch(s)";
  log().info << "  Beacon signing key: " << FILE_BEACON_SIGNING_KEY << " (generation 1)";
  log().info << "  Beacon seed chain: " << FILE_BEACON_SEED_SECRET << " (" << consensus::kDefaultBeaconSeedChainLength
             << " epochs from epoch 0)";

  static_cast<chain_genesis::SystemKeys&>(initConfig.key) = initFileConfig.systemAccounts;
  initConfig.key.names = initFileConfig.systemAccounts.names;
  return initConfig;
}

BeaconServer::Roe<void> BeaconServer::init(const std::string& workDir, const std::vector<std::string>& genesisKeyFiles,
                                           bool force, const std::string& importStatePath) {
  auto prepared = prepareInit(workDir, importStatePath);
  if (!prepared) {
    return prepared.error();
  }
  Beacon::InitConfig initConfig = std::move(prepared.value());
  for (const auto& keyFile : genesisKeyFiles) {
    auto privateKey = utl::readPrivateKey(keyFile, ".");
    if (!privateKey) {
      return Error("Failed to read genesis key '" + keyFile + "': " + privateKey.error().message);
    }
    initConfig.key.genesisSigners.push_back(privateKey.value());
  }

  // A re-genesis writes blocks past genesis: the beacon signs its tip now (B029 refuses a ledger
  // past genesis with no signed tip).
  std::optional<std::vector<utl::MlDsaKeyPair>> tipKeys;
  if (initConfig.import.has_value()) {
    auto keys = loadBeaconSigningKeys(workDir);
    if (!keys) {
      return keys.error();
    }
    tipKeys = std::move(keys.value());
  }
  auto result = initFromWorkDir(initConfig, force, tipKeys ? &*tipKeys : nullptr);
  if (!result) {
    return Error("Failed to initialize beacon: " + result.error().message);
  }

  log().info << "Beacon initialized successfully";
  return {};
}

BeaconServer::Roe<void> BeaconServer::planGenesis(const std::string& workDir, const std::string& outputPath,
                                                  int64_t startTime, const std::string& notes) {
  auto prepared = prepareInit(workDir, "");
  if (!prepared) {
    return prepared.error();
  }
  const Beacon::InitConfig& initConfig = prepared.value();
  chain_genesis::Plan plan;
  plan.config = initConfig.chain;
  plan.config.genesisTime = startTime;
  plan.keys = initConfig.key;
  plan.names = initConfig.key.names;
  plan.miners = initConfig.miners;
  plan.authority = initConfig.authority;
  auto records = chain_genesis::records(plan);
  if (!records) {
    return Error(records.error().message);
  }
  auto op = operation::genesis(records.value(), notes, utl::getCurrentTime());
  if (!op) {
    return Error(op.error().message);
  }
  if (auto saved = operation::save(op.value(), outputPath); !saved) {
    return Error(saved.error().message);
  }
  log().info << "Genesis plan written to " << outputPath << " (" << records.value().size() << " records)";
  return {};
}

BeaconServer::Roe<void> BeaconServer::initSigned(const std::string& workDir, const std::string& operationPath,
                                                 bool force) {
  log().info << "Initializing new beacon from a signed genesis: " << operationPath;
  auto op = operation::load(operationPath);
  if (!op) {
    return Error(op.error().message);
  }
  if (op.value().kind != operation::Kind::Genesis) {
    return Error(operationPath + " is a " + operation::kindName(op.value().kind) + ", not a genesis");
  }
  auto records = operation::signedRecords(op.value());
  if (!records) {
    return Error(operationPath + ": " + records.error().message);
  }
  auto gm = chain_genesis::metaOf(records.value().front());
  if (!gm) {
    return Error(gm.error().message);
  }
  // The genesis certifies one beacon key: this beacon must hold it, or it could sign nothing.
  if (auto ensured = ensureWorkDirectory(workDir, FILE_SIGNATURE); !ensured) {
    return Error(ensured.error().code, ensured.error().message);
  }
  auto signingKey = loadOrCreateBeaconSigningKey(workDir);
  if (!signingKey) {
    return signingKey.error();
  }
  if (signingKey.value() != gm.value().authority.beacon.publicKey) {
    return Error("The genesis certifies beacon key " + operation::fingerprint(gm.value().authority.beacon.publicKey) +
                 ", this beacon holds " + operation::fingerprint(signingKey.value()) +
                 ": plan the genesis with this beacon's key (" + FILE_BEACON_SIGNING_PUB + ")");
  }
  Beacon::InitConfig initConfig;
  initConfig.workDir = workDir + "/" + DIR_DATA;
  initConfig.chain = gm.value().config;
  initConfig.signedGenesis = std::move(records.value());
  if (auto result = initFromWorkDir(initConfig, force); !result) {
    return result;
  }
  log().info << "Beacon initialized from the signed genesis; the network starts at "
             << utl::formatTimestampLocal(gm.value().config.genesisTime);
  return {};
}

BeaconServer::Roe<void> BeaconServer::initFromWorkDir(const Beacon::InitConfig& config, bool force,
                                                      const std::vector<utl::MlDsaKeyPair>* tipKeys) {
  log().info << "Initializing BeaconServer";

  // A chain is there already: genesis again would destroy it. Only on request.
  if (std::filesystem::exists(config.workDir) && !std::filesystem::is_empty(config.workDir) && !force) {
    return Error("Refusing to initialize: " + config.workDir +
                 " already holds a chain. Remove it first, or pass --force to replace it");
  }
  if (std::filesystem::exists(config.workDir)) {
    log().info << "  Removing existing work directory: " << config.workDir;
    std::error_code ec;
    std::filesystem::remove_all(config.workDir, ec);
    if (ec) {
      return Error("Failed to remove existing work directory: " + ec.message());
    }
  }

  // Genesis in a beacon of its own: its files are closed once it goes, so a failed attempt can be
  // removed (a corrected --init then finds no chain; Windows cannot remove open files).
  Beacon::Roe<void> result;
  {
    Beacon genesis;
    genesis.redirectLogger(log().getFullName() + ".Beacon");
    result = genesis.init(config);
    if (result && tipKeys != nullptr) {
      result = genesis.openTipSigning(*tipKeys, /*acceptLedgerTip=*/true); // its own blocks, just written
    }
  }
  if (!result) {
    std::error_code ec;
    std::filesystem::remove_all(config.workDir, ec);
    return Error("Failed to initialize beacon: " + result.error().message);
  }

  log().info << "BeaconServer initialization complete";
  return {};
}

Service::Roe<void> BeaconServer::onStart() {
  // Construct config file path
  std::filesystem::path configPath = std::filesystem::path(getWorkDir()) / FILE_CONFIG;
  std::string configPathStr = configPath.string();

  // Create default FILE_CONFIG if it doesn't exist using RunFileConfig
  RunFileConfig runFileConfig;
  std::vector<std::string> clockReferences;

  if (promote_) {
    auto promotion = readRelayConfig();
    if (!promotion) {
      return Service::Error(E_CONFIG, promotion.error().message);
    }
    runFileConfig = promotion.value().config;
    clockReferences = promotion.value().clockReferences;
  } else {
    auto loaded = env_config::loadConfig(configPathStr, env_config::commonFields());
    if (!loaded) {
      return Service::Error(E_CONFIG, loaded.error().message);
    }
    if (!loaded.value()) {
      // No file and no environment: the defaults (nothing is written; the directory may be read-only).
      log().info << "No " << FILE_CONFIG << " and no PP_LEDGER_* settings: using defaults";
    } else if (auto parseResult = runFileConfig.fromJson(*loaded.value()); !parseResult) {
      return Service::Error(E_CONFIG, "Failed to parse config (" + configPathStr +
                                          " and PP_LEDGER_* variables): " + parseResult.error().message);
    }
  }

  // Apply configuration from RunFileConfig
  config_.network.udp_port = runFileConfig.port;

  log().info << "Configuration loaded";
  log().info << "  UDP port: " << config_.network.udp_port;

  auto signingKeys = openBeacon(getWorkDir());
  if (!signingKeys) {
    return Service::Error(signingKeys.error().code, signingKeys.error().message);
  }
  if (promote_) {
    if (auto promotable = checkPromotion(signingKeys.value()); !promotable) {
      return Service::Error(E_CONFIG, "Cannot promote: " + promotable.error().message);
    }
  }
  if (auto signing = beacon_.openTipSigning(signingKeys.value(), acceptLedgerTip_); !signing) {
    return Service::Error(-4, "Failed to open tip signing: " + signing.error().message);
  }
  if (const auto by = beacon_.supersededBy()) {
    log().error << "Beacon generation " << *by << " certifies none of this beacon's keys: it serves reads only";
  } else if (const auto generation = beacon_.takingOver()) {
    log().warning << "Taking over as beacon generation " << *generation << " at block "
                  << beacon_.getSeenCertificate()->cutoverHeight + 1;
  }

  setAllowedPeers(runFileConfig.allowedPeers);
  setTransportLimits(runFileConfig);
  auto serverStarted = startAmpServer(config_.network.udp_port, [this]() { return loadOrCreateIdentityKey(); });
  if (!serverStarted) {
    return Service::Error(-5, "Failed to start AMP server: " + serverStarted.error().message);
  }

  if (promote_) {
    client_.attachAmpTransport(*ampRuntime(), "clock:0");
    auto references = clockReferences;
    for (const auto& hint : beacon_.getDialHints()) {
      references.push_back(hint);
    }
    if (auto clock = checkClockForTakeover(std::move(references)); !clock) {
      return Service::Error(E_CONFIG, "Cannot promote: " + clock.error().message);
    }
    if (auto written = writeBeaconConfig(runFileConfig); !written) {
      return Service::Error(E_CONFIG, "Cannot promote: " + written.error().message);
    }
    log().warning << "Promoted: this relay's work directory now runs the beacon (its relay config is kept in "
                  << FILE_RELAY_CONFIG << ")";
  }

  initHandlers();
  return {};
}

BeaconServer::Roe<std::vector<utl::MlDsaKeyPair>> BeaconServer::openBeacon(const std::string& workDir) {
  Beacon::MountConfig mountConfig;
  mountConfig.workDir = workDir + "/" + DIR_DATA;
  if (auto mounted = beacon_.mount(mountConfig); !mounted) {
    return Error(-4, "Failed to mount Beacon: " + mounted.error().message);
  }
  log().info << "Beacon core initialized";
  auto secrets = loadBeaconSeedSecrets(workDir);
  if (!secrets) {
    return secrets.error();
  }
  seedSecrets_ = std::move(secrets.value());
  return loadBeaconSigningKeys(workDir);
}

BeaconServer::Roe<void> BeaconServer::openForTest(const std::string& workDir, std::optional<int64_t> clockSeconds) {
  auto keys = openBeacon(workDir);
  if (!keys) {
    return keys.error();
  }
  if (auto signing = beacon_.openTipSigning(keys.value()); !signing) {
    return Error(-4, "Failed to open tip signing: " + signing.error().message);
  }
  beacon_.setClockOverride(clockSeconds);
  beacon_.refresh();
  initHandlers();
  return {};
}

BeaconServer::Roe<BeaconServer::Promotion> BeaconServer::readRelayConfig() const {
  const std::string path = (std::filesystem::path(getWorkDir()) / FILE_CONFIG).string();
  auto json = utl::loadJsonFile(path);
  if (!json) {
    return Error(E_CONFIG, "Failed to load " + path + ": " + json.error().message);
  }
  const Object& jd = json.value();
  if (!jd.contains("beacon") && !jd.contains("beacons")) {
    return Error(E_CONFIG, std::string(FILE_CONFIG) +
                               " is not a relay's (no `beacon` or `beacons`): --promote turns a relay's work "
                               "directory into the beacon");
  }
  FollowerConfig relay(Client::DEFAULT_RELAY_PORT); // the port the relay listened on, unless it set one
  if (auto parsed = relay.fromJson(jd); !parsed) {
    return Error(E_CONFIG, path + ": " + parsed.error().message);
  }
  Promotion promotion;
  promotion.config.port = relay.port;
  promotion.config.allowedPeers = relay.allowedPeers;
  promotion.clockReferences = relay.upstreams;
  return promotion;
}

BeaconServer::Roe<void> BeaconServer::checkPromotion(const std::vector<utl::MlDsaKeyPair>& keys) const {
  if (std::filesystem::exists(std::filesystem::path(getWorkDir()) / DIR_DATA / Beacon::FILE_SIGNED_TIP)) {
    return Error(E_CONFIG, std::string(DIR_DATA) + "/" + Beacon::FILE_SIGNED_TIP +
                               " exists: this directory was a beacon's, and --promote takes a relay's");
  }
  const auto held = beacon_.getSeenCertificate();
  if (!held) {
    return Error(E_CONFIG, "no beacon certificate above generation " + std::to_string(beacon_.getGeneration()) +
                               " is held here: hand this relay the admins' certificate (pp-client -b --host "
                               "<relay> submit-tx <file>) and promote again");
  }
  const std::string generation = "the certificate held (beacon generation " + std::to_string(held->generation) + ")";
  if (!beacon_.takeoverWith(keys)) {
    const bool namesOurs = std::any_of(
        keys.begin(), keys.end(), [&held](const utl::MlDsaKeyPair& key) { return key.publicKey == held->publicKey; });
    return Error(E_CONFIG, namesOurs ? std::string("this directory holds the key in force: it is a beacon's already")
                                     : generation + " names another key than " + FILE_BEACON_SIGNING_PUB);
  }
  if (!held->hasCutover()) {
    return Error(E_CONFIG, generation + " has no cutover: a beacon takes over at one (mk-beacon-cert --cutover)");
  }
  if (beacon_.cutoverForked()) {
    return Error(E_CONFIG, "block " + std::to_string(held->cutoverHeight) + " here is not the one " + generation +
                               " vouches for: promote another relay");
  }
  if (beacon_.getNextBlockId() <= held->cutoverHeight) {
    return Error(E_CONFIG, "the chain here ends at block " + std::to_string(beacon_.getNextBlockId() - 1) +
                               ", below the cutover (block " + std::to_string(held->cutoverHeight) +
                               "): run it as a relay until it holds that block, then promote");
  }
  return {};
}

BeaconServer::Roe<void> BeaconServer::checkClockForTakeover(std::vector<std::string> references) {
  std::vector<int64_t> offsets;
  std::set<std::string> asked;
  for (const auto& reference : references) {
    if (isSelf(reference) || !asked.insert(reference).second) {
      continue;
    }
    const std::string key = "clock:" + std::to_string(asked.size());
    auto estimated = calibrateBlocking(calibrationFetch(client_, key, reference));
    if (!estimated) {
      log().warning << "Clock check: " << reference << " did not answer: " << estimated.error().message;
      continue;
    }
    log().info << "Clock check: " << reference << " is " << estimated.value().offsetMs << " ms off this host";
    offsets.push_back(estimated.value().offsetMs);
  }
  if (offsets.empty()) {
    log().warning << "Clock check: no node answered; this host's clock is not checked against the network "
                  << "(keep it on NTP)";
    return {};
  }
  std::sort(offsets.begin(), offsets.end());
  const int64_t median = offsets[offsets.size() / 2];
  const int64_t bound = consensus::SlotCommittee::deliveryWindowMs(beacon_.getSlotDuration());
  if (std::llabs(median) > bound) {
    return Error(E_CONFIG, "this host's clock is " + std::to_string(median) + " ms off the network's (" +
                               std::to_string(offsets.size()) + " node(s) asked), beyond the delivery window (" +
                               std::to_string(bound) + " ms): set its time (NTP) and promote again");
  }
  log().info << "Clock check: " << median << " ms off the network (" << offsets.size() << " node(s); bound " << bound
             << " ms)";
  return {};
}

BeaconServer::Roe<void> BeaconServer::writeBeaconConfig(RunFileConfig config) const {
  const auto dir = std::filesystem::path(getWorkDir());
  std::ifstream in(dir / FILE_CONFIG, std::ios::binary);
  const std::string relayConfig((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  if (!in.good() && !in.eof()) {
    return Error(E_CONFIG, "Failed to read " + std::string(FILE_CONFIG));
  }
  if (auto kept = utl::replaceFile((dir / FILE_RELAY_CONFIG).string(), relayConfig); !kept) {
    return Error(E_CONFIG, "Failed to keep the relay config: " + kept.error().message);
  }
  Object json;
  config.toJson(json);
  auto encoded = encodeObjectPretty(json);
  if (!encoded) {
    return Error(E_CONFIG, "Failed to encode " + std::string(FILE_CONFIG) + ": " + encoded.error().message);
  }
  if (auto written = utl::replaceFile((dir / FILE_CONFIG).string(), encoded.value() + "\n"); !written) {
    return Error(E_CONFIG, "Failed to write " + std::string(FILE_CONFIG) + ": " + written.error().message);
  }
  return {};
}

void BeaconServer::onStop() {
  Server::onStop();
  log().info << "BeaconServer resources cleaned up";
}

void BeaconServer::initHandlers() {
  // The chain reads and CALIBRATION are the base's (bindCore).
  handle(Client::T_REQ_STATUS, [this](const Client::Request& request) { return hStatus(request); });
  handle(Client::T_REQ_BLOCK_ADD, [this](const Client::Request& request) { return hBlockAdd(request); });
  handle(Client::T_REQ_REGISTER, [this](const Client::Request& request) { return hRegister(request); });
  handle(Client::T_REQ_MINER_LIST, [this](const Client::Request& request) { return hMinerList(request); });
  handleLater(Client::T_REQ_TX_ADD,
              [this](const Client::Request& request, const RequestQueue::Reply& reply) { dTxAdd(request, reply); });
  handle(Client::T_REQ_EQUIVOCATION_ADD, [this](const Client::Request& request) { return hEquivocationAdd(request); });
  handle(Client::T_REQ_TX_PULL, [this](const Client::Request& request) { return hTxPull(request); });
}

int64_t BeaconServer::nowSeconds() const {
  return beacon_.getConsensusTimestamp();
}

void BeaconServer::registerServer(const Client::MinerInfo& minerInfo) {
  miners_.upsert(minerInfo, nowSeconds());
  log().debug << "Miner record: " << minerInfo.id;
  expireMinerRecords();
}

void BeaconServer::expireMinerRecords() {
  const int64_t ttl = std::chrono::duration_cast<std::chrono::seconds>(MINER_RECORD_TTL).count();
  if (const size_t removed = miners_.expire(nowSeconds(), ttl); removed > 0) {
    log().info << "Dropped " << removed << " miner record(s) not renewed in " << ttl << " s";
  }
}

Client::BeaconState BeaconServer::buildStateResponse() const {
  int64_t currentTimestamp =
      std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();

  Client::BeaconState state;
  state.currentTimestamp = currentTimestamp;
  const auto checkpoint = beacon_.getCheckpoint();
  state.checkpointId = checkpoint.lastId; // Use lastId so that miners can replay blocks to current checkpoint
  state.nextBlockId = beacon_.getNextBlockId();
  state.currentSlot = beacon_.getCurrentSlot();
  state.currentEpoch = beacon_.getCurrentEpoch();
  state.nStakeholders = beacon_.getStakeholders().size();
  state.networkId = beacon_.getNetworkId(); // from genesis
  state.registryVersion = miners_.version();
  state.signedTip = beacon_.getSignedTip();
  state.generationTip = beacon_.getGenerationTip();
  state.signedFinal = beacon_.getSignedFinal();
  state.certificate = beacon_.getCurrentCertificate();
  state.equivocation = beacon_.getEquivocation();
  state.recovery = beacon_.getRecoveryStatus();
  state.rewound = beacon_.getLastRewind();
  state.finalizedHeight = beacon_.getFinalizedHeight();
  state.finalitySeconds = beacon_.getFinalitySeconds();
  if (state.nextBlockId > 0) {
    if (auto tip = beacon_.readBlock(state.nextBlockId - 1)) {
      state.headHash = tip.value().hash;
    }
  }

  return state;
}

void BeaconServer::runLoop() {
  log().info << "Run loop started";

  while (!isStopSet()) {
    try {
      orderRewindIfDue();
      beacon_.refresh();
      submitBeaconSeedIfDue();
      serveRequestsFor(std::chrono::milliseconds(100));
    } catch (const std::exception& e) {
      log().error << "Exception in the run loop: " << e.what();
      serveRequestsFor(std::chrono::seconds(1));
    }
  }

  log().info << "Run loop stopped";
}

namespace {
/**
 * Requests that make the beacon act as the terminal: refused once it stood down. TX_ADD is checked
 * in its handler, which still takes a beacon certificate (ba5c).
 */
bool isTerminalWrite(uint32_t type) {
  return type == Client::T_REQ_BLOCK_ADD || type == Client::T_REQ_TX_PULL || type == Client::T_REQ_REGISTER;
}
} // namespace

BeaconServer::Roe<void> BeaconServer::admit(const Client::Request& request) const {
  if (!isTerminalWrite(request.type)) {
    return {};
  }
  if (const auto by = beacon_.supersededBy()) {
    return Error(E_REQUEST,
                 "This beacon stood down: beacon generation " + std::to_string(*by) + " certifies another key");
  }
  if (const auto above = beacon_.haltedAbove()) {
    return Error(E_REQUEST, haltedMessage(*above));
  }
  return {};
}

void BeaconServer::dropStalePoolRecords(const std::vector<Ledger::Record>& committed) {
  // A record whose idempotent id a block just used, or that no longer applies on the new state
  // (its payer spent the funds, its window ended), would be pulled and refused by every leader.
  // Signatures were checked on the way in.
  std::set<std::pair<uint64_t, uint64_t>> used;
  for (const auto& record : committed) {
    if (auto key = beacon_.idempotencyKeyOf(record)) {
      used.insert(*key);
    }
  }
  const int64_t now = nowSeconds();
  const size_t dropped = txPool_.removeIf([&](const Ledger::Record& record) {
    const auto key = beacon_.idempotencyKeyOf(record);
    return (key && used.contains(*key)) || !beacon_.checkAdmission(record, now, /*verifySignatures=*/false);
  });
  if (dropped > 0) {
    log().info << "Dropped " << dropped << " pooled transaction(s) that can no longer apply";
  }
}

BeaconServer::Roe<std::string> BeaconServer::hBlockAdd(const Client::Request& request) {
  Ledger::ChainNode block;
  if (!block.ltsFromString(request.payload)) {
    return Error(E_REQUEST, "Failed to deserialize block: " + request.payload);
  }
  switch (checkBlockAdd(beacon_, block)) {
    case BlockAddCheck::AlreadyHave:
      return tipReply(); // a leader retrying: the signed tip covers its block
    case BlockAddCheck::Conflicts:
      return Error(E_REQUEST, "Block " + std::to_string(block.block.index) + " conflicts with the stored block");
    case BlockAddCheck::New:
      break;
  }
  // The beacon decides missed slots: a leader seals once its slot ends and must deliver within
  // the delivery window — not before its slot ends either, or it would skip the leaders of the
  // slots before it while they run. Checked on live admission only (the beacon's clock), never on
  // replay or by relays, so every node follows the beacon's chain.
  if (!beacon_.isInDeliveryWindow(block.block.slot)) {
    return Error(E_REQUEST,
                 "Block for slot " + std::to_string(block.block.slot) + " arrived outside its delivery window");
  }
  auto result = beacon_.addBlock(block);
  if (!result) {
    return Error(E_REQUEST, "Failed to add block: " + result.error().message);
  }
  txPool_.removeIncluded(block.block.records);
  dropStalePoolRecords(block.block.records);
  return tipReply();
}

std::string BeaconServer::haltedMessage(uint64_t above) const {
  return "This beacon is halted: beacon generation " + std::to_string(beacon_.getEquivocation()->generation()) +
         " signed two blocks at height " + std::to_string(above) +
         " (equivocation); nothing above it is committed until a later generation is certified";
}

std::string BeaconServer::tipReply() const {
  Client::TipReply reply;
  reply.nextBlockId = beacon_.getNextBlockId();
  reply.setTip(beacon_.getSignedTip());
  return utl::binaryPack(reply);
}

void BeaconServer::dTxAdd(const Client::Request& request, const RequestQueue::Reply& reply) {
  auto refuse = [&reply](const std::string& message) { replyWith(reply, Roe<std::string>(Error(E_REQUEST, message))); };
  auto invalid = [&reply](const std::string& message) {
    replyWith(reply, Roe<std::string>(Error(E_TX_INVALID, "Transaction refused: " + message)));
  };
  auto record = utl::binaryUnpack<Ledger::Record>(request.payload);
  if (!record) {
    invalid("Failed to deserialize transaction: " + record.error().message);
    return;
  }
  if (!record.value().decode()) {
    invalid("Unknown or malformed transaction payload");
    return;
  }
  const bool certificate = record.value().type == Ledger::T_BEACON_CERT;
  if (certificate) {
    if (auto kept = offerCertificate(record.value()); !kept) {
      refuse(kept.error().message);
      return;
    }
  }
  if (const auto by = beacon_.supersededBy()) {
    const std::string why = "beacon generation " + std::to_string(*by) + " certifies another key";
    if (certificate) {
      reply(packResponse("Beacon certificate kept; this beacon stood down: " + why));
    } else {
      refuse("This beacon stood down: " + why);
    }
    return;
  }
  // Halted (ba6): only a certificate — the way out — is still taken.
  if (const auto above = beacon_.haltedAbove(); above && !certificate) {
    refuse(haltedMessage(*above));
    return;
  }
  auto admitted = admitToPool(record.value());
  if (!admitted) {
    replyWith(reply, Roe<std::string>(admitted.error())); // its code as admissionRefusal named it
    return;
  }
  switch (admitted.value()) {
    case TxPool::Add::Added:
      reply(packResponse("Transaction submitted"));
      return;
    case TxPool::Add::Duplicate:
      reply(packResponse("Transaction already submitted"));
      return;
    case TxPool::Add::Full:
      reply(packError(Client::E_POOL_FULL, "Transaction pool full, please retry later", poolRetryAfterMs()));
      return;
    case TxPool::Add::SenderFull: {
      const auto key = beacon_.idempotencyKeyOf(record.value());
      const uint64_t sender = key ? key->first : AccountBuffer::ID_GENESIS;
      reply(packError(Client::E_POOL_FULL,
                      "Too many transactions of account " + std::to_string(sender) + " pooled, please retry later",
                      poolRetryAfterMs()));
      return;
    }
  }
  refuse("Transaction not accepted");
}

BeaconServer::Roe<TxPool::Add> BeaconServer::admitToPool(const Ledger::Record& record) {
  const int64_t now = nowSeconds();
  // Only what could apply takes a place in the pool (load-resilience lr4): a badly signed or unfunded
  // record would be pulled by every leader and refused by each, ahead of valid ones, until it expires.
  if (auto admitted = beacon_.checkAdmission(record, now, /*verifySignatures=*/true); !admitted) {
    return admissionRefusal(admitted.error().code, admitted.error().message);
  }
  txPool_.expire(now);
  const auto key = beacon_.idempotencyKeyOf(record);
  // Every record counts against a payer's share. Admission refuses keyless records but the admins'
  // (a config with no id, a certificate) and the beacon's reveals: those count against the genesis
  // account.
  const uint64_t sender = key ? key->first : AccountBuffer::ID_GENESIS;
  return txPool_.add(record, now, sender);
}

void BeaconServer::submitBeaconSeedIfDue() {
  // Taking over: the key in force is the old beacon's, so this one cannot sign a reveal yet.
  if (beacon_.supersededBy() || beacon_.haltedAbove() || beacon_.takingOver()) {
    return;
  }
  const auto authority = beacon_.getAuthority();
  if (!authority || !authority->beacon.hasSeedChain()) {
    return;
  }
  const BeaconCertificate& cert = authority->beacon;
  const uint64_t target = beacon_.getCurrentEpoch() + 1;
  if (target <= cert.seedAnchorEpoch || target - cert.seedAnchorEpoch > cert.seedChainLength ||
      beacon_.getBeaconReveal(target)) {
    return;
  }
  const uint64_t slot = beacon_.getCurrentSlot();
  const bool recordCurrent = seedRecord_ && seedRecordEpoch_ == target && seedRecordGeneration_ == cert.generation &&
                             seedRecordAnchor_ == cert.seedAnchor;
  if (recordCurrent && seedPooledSlot_ == slot) {
    return; // tried this slot already
  }
  if (seedMatchedAnchor_ != cert.seedAnchor || seedMatchedLength_ != cert.seedChainLength) {
    // Up to seedChainLength hashes per secret: once per (anchor, length).
    seedMatchedAnchor_ = cert.seedAnchor;
    seedMatchedLength_ = cert.seedChainLength;
    seedMatchedSecret_.reset();
    for (const auto& secret : seedSecrets_) {
      if (consensus::beaconSeedValue(secret, cert.seedChainLength) == cert.seedAnchor) {
        seedMatchedSecret_ = secret;
        break;
      }
    }
    if (!seedMatchedSecret_) {
      log().warning << "Beacon generation " << cert.generation << " commits to a seed chain no secret here matches ("
                    << FILE_BEACON_SEED_SECRET << ", " << FILE_BEACON_SEED_NEXT_SECRET
                    << "): this beacon reveals no epoch seed";
    }
  }
  if (!seedMatchedSecret_) {
    return;
  }
  if (!recordCurrent) {
    Ledger::TxBeaconSeed tx;
    tx.epoch = target;
    tx.reveal = consensus::beaconSeedValue(*seedMatchedSecret_, cert.seedChainLength - (target - cert.seedAnchorEpoch));
    Ledger::Record record;
    record.type = Ledger::T_BEACON_SEED;
    record.data = utl::binaryPack(tx);
    auto signature = beacon_.signAsCertified(record.signingMessage(beacon_.getNetworkId()));
    if (!signature) {
      log().debug << "Seed reveal for epoch " << target << " not signed: " << signature.error().message;
      return;
    }
    record.signatures = {signature.value()};
    seedRecord_ = std::move(record);
    seedRecordGeneration_ = cert.generation;
    seedRecordAnchor_ = cert.seedAnchor;
    seedRecordEpoch_ = target;
    seedPooledSlot_.reset();
  }
  // Once a slot: a refusal (the pool full, the slot judged still the epoch before) is retried at the next.
  seedPooledSlot_ = slot;
  auto pooled = admitToPool(*seedRecord_);
  if (!pooled) {
    log().debug << "Seed reveal for epoch " << target << " not pooled: " << pooled.error().message;
  } else if (pooled.value() == TxPool::Add::Added) {
    log().info << "Pooled the beacon's seed reveal for epoch " << target;
  }
}

uint32_t BeaconServer::poolRetryAfterMs() const {
  // About when the blocks ahead will have taken what is pooled now: a slot per block's worth.
  const uint64_t slotMs = std::max<uint64_t>(beacon_.getSlotDuration(), 1) * 1000;
  const uint64_t perBlock = std::max<uint64_t>(beacon_.getMaxTransactionsPerBlock(), 1);
  const uint64_t blocks = (txPool_.size() + perBlock - 1) / perBlock;
  return static_cast<uint32_t>(std::clamp<uint64_t>(blocks * slotMs, slotMs, 60000));
}

BeaconServer::Roe<std::string> BeaconServer::hEquivocationAdd(const Client::Request& request) {
  Client::Equivocation evidence;
  if (!evidence.ltsFromString(request.payload)) {
    return Error(E_REQUEST, "Invalid equivocation evidence");
  }
  auto offered = beacon_.offerEquivocation(evidence);
  if (!offered) {
    return Error(E_REQUEST, "Equivocation evidence refused: " + offered.error().message);
  }
  switch (offered.value()) {
    case Chain::EquivocationOffer::Newer:
    case Chain::EquivocationOffer::Same:
      return {"Equivocation evidence kept: halted above block " + std::to_string(evidence.height())};
    case Chain::EquivocationOffer::Ignored:
      return {"Equivocation evidence ignored: its generation is superseded, or evidence is already held"};
  }
  return {"Equivocation evidence ignored"};
}

BeaconServer::Roe<void> BeaconServer::offerCertificate(const Ledger::Record& record) {
  auto offered = beacon_.offerCertificate(record);
  if (!offered) {
    return Error(E_REQUEST, "Beacon certificate refused: " + offered.error().message);
  }
  switch (offered.value()) {
    case Chain::CertificateOffer::Newer:
    case Chain::CertificateOffer::Same:
      return {};
    case Chain::CertificateOffer::Older:
      return Error(E_REQUEST, "Beacon certificate refused: its generation is not above the one in force or held");
    case Chain::CertificateOffer::Conflict:
      return Error(E_REQUEST, "Beacon certificate refused: another certificate for its generation is held");
  }
  return {};
}

BeaconServer::Roe<std::string> BeaconServer::hTxPull(const Client::Request& /*request*/) {
  txPool_.expire(nowSeconds());
  // No more than a leader can put in a block (B034, load-resilience lr5): the config's records and
  // bytes, so the reply always travels and the pull never sets the drain rate below the block's.
  const uint64_t maxRecords = beacon_.getMaxTransactionsPerBlock();
  const uint64_t maxBytes = beacon_.getMaxBlockBytes();
  return utl::binaryPack(txPool_.pending(maxRecords > 0 ? maxRecords : SIZE_MAX,
                                         maxBytes > 0 ? maxBytes : chain_tx::kMaxBlockBytesCeiling));
}

BeaconServer::Roe<std::string> BeaconServer::hRegister(const Client::Request& request) {
  auto unpacked = utl::binaryUnpack<Meta>(request.payload);
  if (!unpacked) {
    return Error(E_REQUEST, "Failed to unpack miner info Meta: " + unpacked.error().message);
  }
  Client::MinerInfo minerInfo;
  auto parsed = minerInfo.ltsFromMeta(unpacked.value());
  if (!parsed) {
    return Error(E_REQUEST, parsed.error().message);
  }
  if (AccountIds::isSystemAccount(minerInfo.id)) {
    // System accounts hold protocol funds and never lead slots.
    return Error(E_REQUEST, "System account " + std::to_string(minerInfo.id) + " cannot register as a miner");
  }
  // Cheap checks first; signature verification (ML-DSA) last.
  const int64_t skew = std::chrono::duration_cast<std::chrono::seconds>(Client::MinerInfo::kMaxIssuedSkew).count();
  if (std::llabs(nowSeconds() - minerInfo.issuedAt) > skew) {
    return Error(E_REQUEST, "Registration timestamp is too far from the beacon's clock");
  }
  if (!miners_.isNewer(minerInfo)) {
    return Error(E_REQUEST, "Registration is not newer than the recorded one");
  }
  if (auto verified = beacon_.verifyMinerRegistration(minerInfo, buildStateResponse().networkId); !verified) {
    return Error(E_REQUEST, verified.error().message);
  }
  registerServer(minerInfo);
  // Its sync and blocks now go first (LR009) — from the peer it signed, when that peer sent it (through
  // a relay, the relay trusts it).
  if (minerInfo.peerId == request.from) {
    noteMinerPeer(minerInfo.id, request.from);
  }
  return utl::binaryPack(buildStateResponse().ltsToMeta());
}

BeaconServer::Roe<std::string> BeaconServer::hStatus(const Client::Request& /*request*/) {
  return utl::binaryPack(buildStateResponse().ltsToMeta());
}

BeaconServer::Roe<std::string> BeaconServer::hMinerList(const Client::Request& /*request*/) {
  expireMinerRecords();
  std::vector<Meta> list;
  list.reserve(miners_.miners().size());
  for (const auto& [id, info] : miners_.miners()) {
    Client::MinerInfo listed = info;
    listed.peerId.clear(); // ids only, no addresses or peers
    list.push_back(listed.ltsToMeta());
  }
  return utl::binaryPack(list);
}

void BeaconServer::fillHealth(Client::NodeHealth& health) const {
  Server::fillHealth(health);
  health.role = "beacon";
  health.standingDown = beacon_.isSuperseded();
  health.txPoolRecords = txPool_.size();
  health.txPoolBytes = txPool_.bytes();
  health.txPoolOldestAgeSeconds = txPool_.oldestAgeSeconds(nowSeconds());
  const auto& pool = txPool_.counters();
  health.txPoolAdded = pool.added;
  health.txPoolDuplicates = pool.duplicates;
  health.txPoolFull = pool.full;
  health.txPoolExpired = pool.expired;
  health.txPoolIncluded = pool.included;
  health.txPoolSenderFull = pool.senderFull;
  health.txPoolDropped = pool.dropped;
  if (!isServing()) {
    return;
  }
  if (health.standingDown) {
    health.setReadiness("stood down: another beacon key is certified");
  } else if (health.halted) {
    health.setReadiness("halted on equivocation evidence");
  } else {
    health.setReadiness({});
  }
}

} // namespace pp::ledger
