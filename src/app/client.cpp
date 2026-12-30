#include "ledger/client/Client.h"
#include "ClientCards.h"
#include "ClientOp.h"
#include "ClientProgram.h"
#include "ledger/operation/KeyBackup.h"
#include "ledger/operation/Operation.h"
#include "ledger/client/AccountAttachment.h"
#include "ledger/ledger/AccountIds.h"
#include "client/LoadGenerator.h"
#include "ledger/ledger/Ledger.h"
#include "chain/BlockValidation.h"
#include "ledger/chain/ClientVerify.h"
#include "ledger/chain/Domains.h"
#include "chain/PredecessorCheck.h"
#include "chain/StateSnapshot.h"
#include "ledger/chain/Types.h"
#include "ledger/consensus/EpochSeed.h"
#include "ledger/consensus/Types.hpp"
#include "ledger/network/LedgerAmpRuntime.h"
#include "ledger/network/amp/AmpIdentity.h"
#include "ledger/common/BinaryPack.hpp"
#include "ledger/common/Crypto.h"
#include "common/Logger.h"
#include "ledger/common/Utilities.h"
#include "common/io/Json.h"

#include <cli11.hpp>
#include <sodium.h>

#include <algorithm>
#include <map>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <random>
#include <sstream>
#include <string>
#include <vector>

static constexpr uint64_t ID_GENESIS = pp::ledger::AccountIds::ID_GENESIS;
static constexpr uint64_t ID_FIRST_USER = pp::ledger::AccountIds::ID_FIRST_USER;

static pp::ledger::Client::UserAccount makeNewUserAccountMeta(const std::string& pubkeyHex, uint64_t amount,
                                                              const std::string& metaDesc, uint8_t minSignatures) {
  pp::ledger::Client::UserAccount account;
  std::string pk = pubkeyHex;
  if (pk.size() >= 2 && (pk[0] == '0' && (pk[1] == 'x' || pk[1] == 'X')))
    pk = pk.substr(2);
  std::string decoded = pp::ledger::utl::hexDecode(pk);
  if (decoded.size() != pp::ledger::utl::kMlDsaPublicKeyBytes) {
    return account; // Caller should validate
  }
  account.wallet.publicKeys.push_back(decoded);
  account.wallet.minSignatures = minSignatures;
  account.wallet.keyType = pp::ledger::Crypto::TK_ML_DSA_65;
  account.wallet.mBalances[ID_GENESIS] = static_cast<int64_t>(amount);
  // Hard-cut: UserAccount.meta is AccountAttachment envelope (ignore free-text).
  (void)metaDesc;
  account.meta = pp::ledger::AccountAttachment::emptySerialized();
  return account;
}

static uint64_t randomAccountId() {
  std::random_device rd;
  std::mt19937_64 gen(rd());
  std::uniform_int_distribution<uint64_t> dist(ID_FIRST_USER, UINT64_MAX);
  return dist(gen);
}

/** Set idempotency and validation window on a user transaction (T_DEFAULT, T_NEW_USER, etc.). */
static void setValidationWindow(uint64_t& idempotentId, int64_t& validationTsMin, int64_t& validationTsMax) {
  const int64_t now = static_cast<int64_t>(
      std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count());
  idempotentId = static_cast<uint64_t>(now) ^ (randomAccountId() & 0xFFFFULL);
  if (idempotentId == 0)
    idempotentId = 1;
  validationTsMin = now - 60;
  validationTsMax = now + 3600;
}

void printBeaconStatus(const pp::ledger::Client::BeaconState& status) {
  std::cout << "Current Timestamp: " << pp::ledger::utl::formatTimestampLocal(status.currentTimestamp) << "\n";
  if (status.signedTip) {
    std::cout << "Signed tip: block " << status.signedTip->height << ", generation " << status.signedTip->generation
              << "\n";
  } else {
    std::cout << "Signed tip: none\n";
  }
  if (status.certificate) {
    auto tx = pp::ledger::utl::binaryUnpack<pp::ledger::Ledger::TxBeaconCert>(status.certificate->data);
    pp::ledger::BeaconCertificate cert;
    if (tx && cert.ltsFromString(tx.value().meta)) {
      std::cout << "Certificate: generation " << cert.generation << ", cutover "
                << (cert.cutoverHeight == UINT64_MAX ? std::string("none") : std::to_string(cert.cutoverHeight))
                << "\n";
      for (const auto& hint : cert.dialHints) {
        std::cout << "Certificate dial hint: " << hint << "\n";
      }
    } else {
      std::cout << "Certificate: unreadable\n";
    }
  }
  if (status.recovery) {
    std::cout << "Recovery: pending, applies at epoch " << status.recovery->applyEpoch << " (announced at block "
              << status.recovery->announcedAt << "; new admin set: " << status.recovery->adminPublicKeys.size()
              << " keys, " << static_cast<int>(status.recovery->adminMinSignatures)
              << " signatures; the admin set is frozen until then)\n";
  }
  if (status.rewound) {
    std::cout << "Rewound: kept blocks up to " << status.rewound->keptUpTo << ", dropped "
              << status.rewound->keptUpTo + 1 << " to " << status.rewound->droppedUpTo << " (beacon generation "
              << status.rewound->generation << " cutover"
              << (status.rewound->crossedFinality ? "; approved past finality: final blocks undone" : "") << ")\n";
  }
  if (status.finalizedHeight) {
    std::cout << "Finalized: up to block " << *status.finalizedHeight << " (finality " << status.finalitySeconds
              << " s of slot time)\n";
  }
  if (status.equivocation) {
    std::cout << "Equivocation: generation " << status.equivocation->generation() << " at block "
              << status.equivocation->height() << " (halted above it)\n";
  }
  std::cout << pp::common::io::metaToJsonString(status.toJsonMeta(), 2) << "\n";
}

/** Sign `payload` as a record of `type` with `key` (hex or file) and submit it. */
static int signAndSubmit(pp::ledger::Client& client, uint16_t type, std::string payload, const std::string& key) {
  auto keyResult = pp::ledger::utl::readPrivateKey(key, "");
  if (!keyResult) {
    std::cerr << "Error: --key: " << keyResult.error().message << "\n";
    return 1;
  }
  const std::string privateKey = keyResult.value();
  pp::ledger::Ledger::Record rec;
  rec.type = type;
  rec.data = std::move(payload);
  auto networkId = client.fetchNetworkId();
  if (!networkId) {
    std::cerr << "Error: " << networkId.error().message << "\n";
    return 1;
  }
  auto sigResult = pp::ledger::utl::mlDsaSign(privateKey, rec.signingMessage(networkId.value()));
  if (!sigResult) {
    std::cerr << "Error: " << sigResult.error().message << "\n";
    return 1;
  }
  rec.signatures = {*sigResult};
  auto result = client.submitTransaction(rec); // the same bytes again on overload (never re-signed)
  if (!result) {
    std::cerr << "Error: " << result.error().message << "\n";
    return 1;
  }
  std::cout << "Transaction submitted successfully\n";
  return 0;
}

static int runAddTx(pp::ledger::Client& client, uint64_t fromWalletId, uint64_t toWalletId, uint64_t amount,
                    uint64_t fee, const std::string& key, uint64_t idempotentId) {
  pp::ledger::Ledger::TxDefault tx;
  tx.fromWalletId = fromWalletId;
  tx.toWalletId = toWalletId;
  tx.amount = amount;
  tx.fee = fee;
  setValidationWindow(tx.idempotentId, tx.validationTsMin, tx.validationTsMax);
  if (idempotentId != 0) {
    tx.idempotentId = idempotentId; // run again with the same id, the chain takes it once
  }
  std::cout << "Idempotent id: " << tx.idempotentId << " (to run this again safely, pass --idempotent-id "
            << tx.idempotentId << ")\n";
  return signAndSubmit(client, pp::ledger::Ledger::T_DEFAULT, pp::ledger::utl::binaryPack(tx), key);
}

/** T_MINER_REGISTER / T_MINER_REVOKE, signed by the account itself. */
static int runMinerTx(pp::ledger::Client& client, uint16_t type, uint64_t walletId, uint64_t fee,
                      const std::string& key) {
  pp::ledger::Ledger::TxMiner tx;
  tx.walletId = walletId;
  tx.fee = fee;
  setValidationWindow(tx.idempotentId, tx.validationTsMin, tx.validationTsMax);
  return signAndSubmit(client, type, pp::ledger::utl::binaryPack(tx), key);
}

using TxRecord = pp::ledger::Ledger::Record;

static pp::Roe<std::string> readFileContent(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  if (!f)
    return pp::Error(1, "Cannot open file: " + path);
  std::ostringstream oss;
  oss << f.rdbuf();
  if (!f)
    return pp::Error(2, "Failed to read file: " + path);
  return oss.str();
}

static int64_t nowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
      .count();
}

/** A key card (`.ppcard`, pp-specs contracts/sharing/CARD.md) for the key pair, signed by it, written to a new file. */
static int writeKeyCard(const std::string& name, const std::string& role, const std::string& privateKey,
                        const std::string& publicKey, const std::string& outputPath) {
  auto json = pp::ledger::cards::keyCardJson(name, role, privateKey, publicKey, nowMs());
  if (!json) {
    std::cerr << "Error: " << json.error().message << "\n";
    return 1;
  }
  if (auto written = pp::ledger::utl::writeToNewFile(outputPath, json.value()); !written) {
    std::cerr << "Error: " << outputPath << ": " << written.error().message << "\n";
    return 1;
  }
  std::cout << "Key card written: " << outputPath << " (" << role << ", fingerprint "
            << pp::ledger::operation::fingerprint(publicKey) << "). Hand it to whoever coordinates your role; "
            << "they compare its fingerprint with you.\n";
  return 0;
}

/** card make: a key card for a key made before (a beacon's signing key, a miner's producer key). */
static int runCardMake(const std::string& keyPath, const std::string& name, const std::string& role,
                       const std::string& outputPath) {
  auto privateKey = pp::ledger::utl::readPrivateKey(keyPath, "");
  auto publicKey = privateKey ? pp::ledger::network::PublicKeyFromPrivateKey(privateKey.value())
                              : pp::Roe<std::string>(pp::Error("not read"));
  if (!privateKey || !publicKey) {
    std::cerr << "Error: " << keyPath << ": not an ML-DSA-65 private key file\n";
    return 1;
  }
  return writeKeyCard(name, role, privateKey.value(), publicKey.value(), outputPath);
}

/** card show: what a card file says, for a person to check before using its keys. */
static int runCardShow(const std::string& path) {
  auto content = readFileContent(path);
  if (!content) {
    std::cerr << "Error: " << content.error().message << "\n";
    return 1;
  }
  auto shown = pp::ledger::cards::describeCardFile(content.value(), nowMs());
  if (!shown) {
    std::cerr << "Error: " << path << ": " << shown.error().message << "\n";
    return 1;
  }
  std::cout << shown.value();
  return 0;
}

/**
 * beacon-cert-file: a signed beacon certificate as a `.ppcert` (FILES.md § The certificate file), to hand to nodes out
 * of band (submit-tx takes it). From mk-beacon-cert's record signed with sign-tx, or a complete operation file.
 */
static int runBeaconCertFile(const std::string& inputPath, const std::string& outputPath) {
  auto content = readFileContent(inputPath);
  if (!content) {
    std::cerr << "Error: " << content.error().message << "\n";
    return 1;
  }
  pp::Roe<TxRecord> record = pp::Error("not read");
  if (pp::ledger::cards::checkSharedFile(content.value())) {
    auto operation = pp::ledger::operation::fromJson(content.value());
    if (!operation) {
      std::cerr << "Error: " << inputPath << ": " << operation.error().message << "\n";
      return 1;
    }
    record = pp::ledger::operation::signedRecord(operation.value());
  } else {
    record = pp::ledger::utl::binaryUnpack<TxRecord>(content.value());
  }
  if (!record) {
    std::cerr << "Error: " << inputPath << ": " << record.error().message << "\n";
    return 1;
  }
  auto file = pp::ledger::cards::beaconCertificateFile(record.value());
  if (!file) {
    std::cerr << "Error: " << inputPath << ": " << file.error().message << "\n";
    return 1;
  }
  if (auto written = pp::ledger::utl::writeToNewFile(outputPath, file.value()); !written) {
    std::cerr << "Error: " << outputPath << ": " << written.error().message << "\n";
    return 1;
  }
  std::cout << "Beacon certificate written: " << outputPath << " (hand it to a node with submit-tx)\n";
  return 0;
}

static int runMkTx(uint64_t fromWalletId, uint64_t toWalletId, uint64_t amount, const std::string& outputPath) {
  pp::ledger::Ledger::TxDefault tx;
  tx.fromWalletId = fromWalletId;
  tx.toWalletId = toWalletId;
  tx.amount = amount;
  setValidationWindow(tx.idempotentId, tx.validationTsMin, tx.validationTsMax);
  TxRecord rec;
  rec.type = pp::ledger::Ledger::T_DEFAULT;
  rec.data = pp::ledger::utl::binaryPack(tx);
  rec.signatures = {};
  std::string packed = pp::ledger::utl::binaryPack(rec);
  auto result = pp::ledger::utl::writeToNewFile(outputPath, packed);
  if (!result) {
    std::cerr << "Error: " << result.error().message << "\n";
    return 1;
  }
  std::cout << "Transaction written to " << outputPath << "\n";
  return 0;
}

/**
 * mk-equivocation (beacon-authority ba6): equivocation evidence signed with a beacon key — two tips
 * at one height for two made-up blocks. For drills and tests: it halts every node that takes it
 * until the admins certify a later generation. Submit with add-equivocation.
 */
static int runMkEquivocation(const std::string& networkId, uint64_t generation, uint64_t height, const std::string& key,
                             const std::string& outputPath) {
  auto keyResult = pp::ledger::utl::readPrivateKey(key, "");
  if (!keyResult) {
    std::cerr << "Error: --key: " << keyResult.error().message << "\n";
    return 1;
  }
  auto tipFor = [&](const std::string& label) -> std::optional<pp::ledger::Client::SignedTip> {
    pp::ledger::Client::SignedTip tip;
    tip.networkId = networkId;
    tip.generation = generation;
    tip.height = height;
    tip.blockHash =
        pp::ledger::utl::sha256Raw("pp-ledger/equivocation-drill/" + label + std::to_string(randomAccountId()));
    auto signature = pp::ledger::utl::mlDsaSign(keyResult.value(), tip.signingMessage());
    if (!signature) {
      std::cerr << "Error: " << signature.error().message << "\n";
      return std::nullopt;
    }
    tip.signature = signature.value();
    return tip;
  };
  const auto a = tipFor("a");
  const auto b = tipFor("b");
  if (!a || !b) {
    return 1;
  }
  auto result =
      pp::ledger::utl::writeToNewFile(outputPath, pp::ledger::Client::Equivocation::of(*a, *b)->ltsToString());
  if (!result) {
    std::cerr << "Error: " << result.error().message << "\n";
    return 1;
  }
  std::cout << "Equivocation evidence (generation " << generation << ", block " << height << ") written to "
            << outputPath << "\n";
  return 0;
}

/** add-equivocation (ba6): push evidence from a file to a node, which keeps it and passes it up. */
static int runAddEquivocation(pp::ledger::Client& client, const std::string& filePath) {
  auto content = readFileContent(filePath);
  if (!content) {
    std::cerr << "Error: " << content.error().message << "\n";
    return 1;
  }
  pp::ledger::Client::Equivocation evidence;
  if (!evidence.ltsFromString(content.value())) {
    std::cerr << "Error: " << filePath << " is not equivocation evidence\n";
    return 1;
  }
  auto result = client.addEquivocation(evidence);
  if (!result) {
    std::cerr << "Error: " << result.error().message << "\n";
    return 1;
  }
  std::cout << result.value() << "\n";
  return 0;
}

/** An ML-DSA-65 public key given as hex or as a .pub file; empty if it is not one. */
static std::string readPublicKeyArg(const std::string& arg) {
  std::string hex = arg;
  if (std::ifstream pubFile(arg); pubFile) {
    std::ostringstream text;
    text << pubFile.rdbuf();
    hex = text.str();
  }
  hex.erase(std::remove_if(hex.begin(), hex.end(), [](unsigned char c) { return std::isspace(c); }), hex.end());
  if (hex.rfind("0x", 0) == 0) {
    hex = hex.substr(2);
  }
  std::string key = pp::ledger::utl::hexDecode(hex);
  return key.size() == pp::ledger::utl::kMlDsaPublicKeyBytes ? key : std::string{};
}

/** T_MINER_PRODUCER_KEY, signed by the account itself (one key; a multi-signature account: op miner-producer-key). */
static int runMinerProducerKey(pp::ledger::Client& client, uint64_t walletId, const std::string& producerKeyArg,
                               bool clear, uint64_t fee, const std::string& key) {
  pp::ledger::Ledger::TxMinerProducerKey tx;
  tx.walletId = walletId;
  tx.fee = fee;
  if (!clear) {
    tx.producerKey = readPublicKeyArg(producerKeyArg);
    if (tx.producerKey.empty()) {
      std::cerr << "Error: --producer-key: not an ML-DSA-65 public key (hex or a .pub file); or give --clear\n";
      return 1;
    }
  }
  setValidationWindow(tx.idempotentId, tx.validationTsMin, tx.validationTsMax);
  return signAndSubmit(client, pp::ledger::Ledger::T_MINER_PRODUCER_KEY, pp::ledger::utl::binaryPack(tx), key);
}

/**
 * mk-recovery (beacon-authority ba7): an unsigned T_RECOVERY announcing a new admin set. The
 * recovery key holders add their signatures with sign-tx (--network-id) and submit with submit-tx;
 * it applies `delayEpochs` after it commits, and freezes the admin set until then.
 */
static int runMkRecovery(const std::string& networkId, const std::vector<std::string>& adminKeyArgs,
                         unsigned minSignatures, const std::string& outputPath) {
  pp::ledger::RecoveryAnnouncement announcement;
  announcement.networkId = networkId;
  for (const auto& arg : adminKeyArgs) {
    std::string key = readPublicKeyArg(arg);
    if (key.empty()) {
      std::cerr << "Error: --admin-pubkey " << arg << " is not an ML-DSA-65 public key (hex or a .pub file)\n";
      return 1;
    }
    announcement.adminPublicKeys.push_back(std::move(key));
  }
  if (minSignatures < 2 || minSignatures > announcement.adminPublicKeys.size() || minSignatures > 255) {
    std::cerr << "Error: --min-signatures must be between 2 and the number of admin keys\n";
    return 1;
  }
  announcement.adminMinSignatures = static_cast<uint8_t>(minSignatures);
  pp::ledger::Ledger::TxRecovery tx;
  tx.fee = 0;
  tx.meta = announcement.ltsToString();
  setValidationWindow(tx.idempotentId, tx.validationTsMin, tx.validationTsMax);
  TxRecord rec;
  rec.type = pp::ledger::Ledger::T_RECOVERY;
  rec.data = pp::ledger::utl::binaryPack(tx);
  auto result = pp::ledger::utl::writeToNewFile(outputPath, pp::ledger::utl::binaryPack(rec));
  if (!result) {
    std::cerr << "Error: " << result.error().message << "\n";
    return 1;
  }
  std::cout << "Recovery announcement (" << announcement.adminPublicKeys.size() << " admin keys, " << minSignatures
            << " signatures) written to " << outputPath << ": sign with the recovery keys (sign-tx), then submit-tx\n";
  return 0;
}

/**
 * With --cutover (beacon-authority bp2): read block `cutover` from the node the client is connected
 * to, return its hash — computed from the block, not taken from the node — and print how much the
 * cut drops, so the admins see it before they sign.
 */
static pp::Roe<std::string> describeCutover(pp::ledger::Client& client, uint64_t cutover) {
  auto status = client.fetchBeaconState();
  if (!status) {
    return pp::Error(1, "Failed to read the node's status: " + status.error().message);
  }
  const uint64_t next = status.value().nextBlockId;
  if (cutover >= next) {
    return pp::Error(1, "Block " + std::to_string(cutover) + " does not exist on this node (next block " +
                            std::to_string(next) +
                            "): a cutover names a block the old key already signed. An "
                            "honest rotation needs no cutover");
  }
  auto block = client.fetchBlock(cutover);
  auto last = client.fetchBlock(next - 1);
  if (!block || !last) {
    return pp::Error(1, "Failed to read blocks " + std::to_string(cutover) + " and " + std::to_string(next - 1));
  }
  const std::string hash = pp::ledger::chain_block::calculateBlockHash(block.value().block);
  const int64_t seconds = last.value().block.timestamp - block.value().block.timestamp;
  std::cout << "Cutover at block " << cutover << " (hash 0x" << pp::ledger::utl::hexEncode(hash) << ").\n"
            << "Every node holding them drops blocks " << cutover + 1 << " to " << next - 1 << ": "
            << next - 1 - cutover << " blocks, about " << seconds / 3600 << " h of chain time on this node.\n"
            << "Nodes rewind on their own up to 7 days of slots back; deeper, each operator must approve "
            << "(--approve-rewind).\n";
  return hash;
}

/**
 * mk-beacon-cert (beacon-authority ba2): an unsigned T_BEACON_CERT record for the next beacon
 * generation. Admins add their signatures with sign-tx (--network-id) and submit with submit-tx.
 */
static int runMkBeaconCert(const std::string& networkId, uint64_t generation, const std::string& pubkeyArg,
                           uint64_t cutoverHeight, const std::string& cutoverHash,
                           const std::vector<std::string>& dialHints, const std::string& seedAnchorArg,
                           uint64_t seedAnchorEpoch, uint64_t seedChainLength, const std::string& outputPath) {
  pp::ledger::BeaconCertificate cert;
  cert.networkId = networkId;
  cert.generation = generation;
  cert.publicKey = readPublicKeyArg(pubkeyArg);
  cert.cutoverHeight = cutoverHeight;
  cert.cutoverHash = cutoverHash;
  cert.dialHints = dialHints;
  if (cert.publicKey.empty()) {
    std::cerr << "Error: --pubkey must be an ML-DSA-65 public key (hex or a .pub file)\n";
    return 1;
  }
  if (!seedAnchorArg.empty()) {
    std::string hex = seedAnchorArg.rfind("0x", 0) == 0 ? seedAnchorArg.substr(2) : seedAnchorArg;
    cert.seedAnchor = pp::ledger::utl::hexDecode(hex);
    if (cert.seedAnchor.size() != 32) {
      std::cerr << "Error: --seed-anchor must be 32 bytes (64 hex chars), as beacon-seed-keygen prints it\n";
      return 1;
    }
    if (seedChainLength < 1 || seedChainLength > pp::ledger::consensus::kMaxBeaconSeedChainLength) {
      std::cerr << "Error: --seed-chain-length must be 1 to " << pp::ledger::consensus::kMaxBeaconSeedChainLength
                << "\n";
      return 1;
    }
    cert.seedAnchorEpoch = seedAnchorEpoch;
    cert.seedChainLength = seedChainLength;
  }
  pp::ledger::Ledger::TxBeaconCert tx;
  tx.fee = 0;
  tx.meta = cert.ltsToString();
  setValidationWindow(tx.idempotentId, tx.validationTsMin, tx.validationTsMax);
  TxRecord rec;
  rec.type = pp::ledger::Ledger::T_BEACON_CERT;
  rec.data = pp::ledger::utl::binaryPack(tx);
  auto result = pp::ledger::utl::writeToNewFile(outputPath, pp::ledger::utl::binaryPack(rec));
  if (!result) {
    std::cerr << "Error: " << result.error().message << "\n";
    return 1;
  }
  std::cout << "Beacon certificate (generation " << generation << ") written to " << outputPath
            << "; sign it with the admin keys (sign-tx --network-id " << networkId << ") and submit-tx\n";
  if (!cert.hasSeedChain()) {
    std::cout << "Note: no --seed-anchor, so this beacon will contribute no seed (every epoch uses the absent seed)\n";
  }
  return 0;
}

/** beacon-seed-keygen: a seed chain secret, written like the beacon's own (hex, 0600, never overwritten). */
static int runBeaconSeedKeygen(const std::string& outputPath, uint64_t length) {
  if (length < 1 || length > pp::ledger::consensus::kMaxBeaconSeedChainLength) {
    std::cerr << "Error: --length must be 1 to " << pp::ledger::consensus::kMaxBeaconSeedChainLength << "\n";
    return 1;
  }
  std::string secret(32, '\0');
  randombytes_buf(secret.data(), secret.size());
  auto written = pp::ledger::utl::writeToNewFile(outputPath, pp::ledger::utl::hexEncode(secret) + "\n");
  if (!written) {
    std::cerr << "Error: " << outputPath << ": " << written.error().message << "\n";
    return 1;
  }
  std::cout << "Seed secret written to " << outputPath
            << " (keep secret; the beacon reads it as keys/beacon-seed.next.secret "
            << "until promoted)\n"
            << "Seed anchor (hex):  "
            << pp::ledger::utl::hexEncode(pp::ledger::consensus::beaconSeedValue(secret, length)) << "\n"
            << "Chain length:       " << length << " epochs\n"
            << "Certify with: mk-beacon-cert --seed-anchor <anchor> --seed-anchor-epoch <an epoch at or before the one "
               "the certificate commits in> "
            << "--seed-chain-length " << length << "\n";
  return 0;
}

static int runMkAccount(uint64_t fromWalletId, uint64_t toWalletId, uint64_t amount, uint64_t fee,
                        const std::string& newPubkeyHex, const std::string& metaDesc, uint8_t minSignatures,
                        const std::string& outputPath, bool toWasGenerated) {
  std::string pubkeyToUse;
  std::string privateKeyToPrint; // Non-empty when key was auto-generated
  if (!newPubkeyHex.empty()) {
    auto userAccount = makeNewUserAccountMeta(newPubkeyHex, amount, metaDesc, minSignatures);
    if (userAccount.wallet.publicKeys.empty()) {
      std::cerr << "Error: --new-pubkey must be ML-DSA-65 public key (1952 bytes / 3904 hex chars).\n";
      return 1;
    }
    pubkeyToUse = userAccount.wallet.publicKeys[0];
  } else {
    auto pair = pp::ledger::utl::mlDsaGenerate();
    if (!pair.isOk()) {
      std::cerr << "Error: " << pair.error().message << "\n";
      return 1;
    }
    pubkeyToUse = pair->publicKey;
    privateKeyToPrint = pp::ledger::utl::hexEncode(pair->privateKey);
  }
  pp::ledger::Client::UserAccount userAccount;
  userAccount.wallet.publicKeys.push_back(pubkeyToUse);
  userAccount.wallet.minSignatures = minSignatures;
  userAccount.wallet.keyType = pp::ledger::Crypto::TK_ML_DSA_65;
  userAccount.wallet.mBalances[ID_GENESIS] = static_cast<int64_t>(amount);
  (void)metaDesc;
  userAccount.meta = pp::ledger::AccountAttachment::emptySerialized();
  pp::ledger::Ledger::TxNewUser tx;
  tx.fromWalletId = fromWalletId;
  tx.toWalletId = toWalletId;
  tx.amount = amount;
  tx.fee = fee;
  tx.meta = userAccount.ltsToString();
  setValidationWindow(tx.idempotentId, tx.validationTsMin, tx.validationTsMax);
  TxRecord rec;
  rec.type = pp::ledger::Ledger::T_NEW_USER;
  rec.data = pp::ledger::utl::binaryPack(tx);
  rec.signatures = {};
  std::string packed = pp::ledger::utl::binaryPack(rec);
  auto result = pp::ledger::utl::writeToNewFile(outputPath, packed);
  if (!result) {
    std::cerr << "Error: " << result.error().message << "\n";
    return 1;
  }
  std::cout << "T_NEW_USER transaction written to " << outputPath << "\n";
  std::cout << "  New account ID:    " << toWalletId;
  if (toWasGenerated)
    std::cout << " (randomly generated - save this ID)";
  std::cout << "\n";
  if (!privateKeyToPrint.empty()) {
    std::cout << "\nGenerated new key pair. Save the private key securely:\n";
    std::cout << "  Private key (hex): " << privateKeyToPrint << "\n";
    std::cout << "  Public key (hex):  " << pp::ledger::utl::hexEncode(pubkeyToUse) << "\n";
  }
  return 0;
}

static int runAddAccount(pp::ledger::Client& client, uint64_t fromWalletId, uint64_t toWalletId, uint64_t amount,
                         uint64_t fee, const std::string& newPubkeyHex, const std::string& metaDesc,
                         uint8_t minSignatures, const std::string& key, bool toWasGenerated) {
  std::string pubkeyToUse;
  std::string privateKeyToPrint; // Non-empty when key was auto-generated
  if (!newPubkeyHex.empty()) {
    auto userAccount = makeNewUserAccountMeta(newPubkeyHex, amount, metaDesc, minSignatures);
    if (userAccount.wallet.publicKeys.empty()) {
      std::cerr << "Error: --new-pubkey must be ML-DSA-65 public key (1952 bytes / 3904 hex chars).\n";
      return 1;
    }
    pubkeyToUse = userAccount.wallet.publicKeys[0];
  } else {
    auto pair = pp::ledger::utl::mlDsaGenerate();
    if (!pair.isOk()) {
      std::cerr << "Error: " << pair.error().message << "\n";
      return 1;
    }
    pubkeyToUse = pair->publicKey;
    privateKeyToPrint = pp::ledger::utl::hexEncode(pair->privateKey);
  }
  pp::ledger::Client::UserAccount userAccount;
  userAccount.wallet.publicKeys.push_back(pubkeyToUse);
  userAccount.wallet.minSignatures = minSignatures;
  userAccount.wallet.keyType = pp::ledger::Crypto::TK_ML_DSA_65;
  userAccount.wallet.mBalances[ID_GENESIS] = static_cast<int64_t>(amount);
  (void)metaDesc;
  userAccount.meta = pp::ledger::AccountAttachment::emptySerialized();
  auto keyResult = pp::ledger::utl::readPrivateKey(key, "");
  if (!keyResult) {
    std::cerr << "Error: --key: " << keyResult.error().message << "\n";
    return 1;
  }
  const std::string privateKey = keyResult.value();
  pp::ledger::Ledger::TxNewUser tx;
  tx.fromWalletId = fromWalletId;
  tx.toWalletId = toWalletId;
  tx.amount = amount;
  tx.fee = fee;
  tx.meta = userAccount.ltsToString();
  setValidationWindow(tx.idempotentId, tx.validationTsMin, tx.validationTsMax);
  std::string payload = pp::ledger::utl::binaryPack(tx);
  TxRecord rec;
  rec.type = pp::ledger::Ledger::T_NEW_USER;
  rec.data = std::move(payload);
  auto networkId = client.fetchNetworkId();
  if (!networkId) {
    std::cerr << "Error: " << networkId.error().message << "\n";
    return 1;
  }
  auto sigResult = pp::ledger::utl::mlDsaSign(privateKey, rec.signingMessage(networkId.value()));
  if (!sigResult) {
    std::cerr << "Error: " << sigResult.error().message << "\n";
    return 1;
  }
  rec.signatures = {*sigResult};
  auto result = client.submitTransaction(rec); // the same bytes again on overload (never re-signed)
  if (!result) {
    std::cerr << "Error: " << result.error().message << "\n";
    return 1;
  }
  std::cout << "Account creation transaction submitted successfully\n";
  std::cout << "  New account ID:    " << toWalletId;
  if (toWasGenerated)
    std::cout << " (randomly generated - save this ID)";
  std::cout << "\n";
  if (!privateKeyToPrint.empty()) {
    std::cout << "\nGenerated new key pair. Save the private key securely:\n";
    std::cout << "  Private key (hex): " << privateKeyToPrint << "\n";
    std::cout << "  Public key (hex):  " << pp::ledger::utl::hexEncode(pubkeyToUse) << "\n";
  }
  return 0;
}

static int runSignTx(const std::string& filePath, const std::string& key, const std::string& networkId) {
  auto content = readFileContent(filePath);
  if (!content) {
    std::cerr << "Error: " << content.error().message << "\n";
    return 1;
  }
  auto recResult = pp::ledger::utl::binaryUnpack<TxRecord>(*content);
  if (!recResult) {
    std::cerr << "Error: Invalid tx record file: " << recResult.error().message << "\n";
    return 1;
  }
  TxRecord rec = *recResult;
  auto keyResult = pp::ledger::utl::readPrivateKey(key, "");
  if (!keyResult) {
    std::cerr << "Error: --key: " << keyResult.error().message << "\n";
    return 1;
  }
  const std::string privateKey = keyResult.value();
  std::string message = rec.signingMessage(networkId);
  auto sigResult = pp::ledger::utl::mlDsaSign(privateKey, message);
  if (!sigResult) {
    std::cerr << "Error: " << sigResult.error().message << "\n";
    return 1;
  }
  rec.signatures.push_back(*sigResult);
  std::string packed = pp::ledger::utl::binaryPack(rec);
  std::ofstream f(filePath, std::ios::binary | std::ios::trunc);
  if (!f) {
    std::cerr << "Error: Cannot write file: " << filePath << "\n";
    return 1;
  }
  f << packed;
  if (!f) {
    std::cerr << "Error: Failed to write file: " << filePath << "\n";
    return 1;
  }
  std::cout << "Added signature (" << rec.signatures.size() << " total).\n";
  return 0;
}

/** `health`: the node's HEALTH as JSON; exit 0 when live (and ready, with --ready). */
/**
 * check-predecessor: block 0 of the network `client` talks to must be a re-genesis naming block H of
 * the old ledger in `oldDir` (beacon-authority B037) — the check relays and miners run with
 * networkAnchor.predecessorDir, by hand.
 */
static int runCheckPredecessor(pp::ledger::Client& client, const std::string& oldDir) {
  auto genesis = client.fetchBlock(0);
  if (!genesis) {
    std::cerr << "Error: cannot fetch block 0 of the new network: " << genesis.error().message << "\n";
    return 1;
  }
  // The block as served, its hash computed here: not the node's word for it.
  const std::string genesisHash = pp::ledger::chain_block::calculateBlockHash(genesis.value().block);
  if (auto checked = pp::ledger::predecessor_check::check(genesis.value(), oldDir); !checked) {
    std::cerr << "Refused: " << checked.error().message << "\n";
    return 1;
  }
  auto tx = pp::ledger::utl::binaryUnpack<pp::ledger::Ledger::TxGenesis>(genesis.value().block.records.front().data);
  pp::ledger::GenesisAccountMeta gm;
  if (!tx || !gm.ltsFromString(tx.value().meta)) {
    std::cerr << "Error: cannot read the genesis meta\n";
    return 1;
  }
  const auto& p = gm.import.predecessor;
  std::cout << "Network '" << gm.config.networkId << "', genesis " << pp::ledger::utl::hexEncode(genesisHash) << "\n"
            << "  imports " << gm.import.accountCount << " accounts of network '" << p.networkId << "' at block "
            << p.height << "\n"
            << "  block hash " << pp::ledger::utl::hexEncode(p.blockHash) << "\n"
            << "Matches block " << p.height << " of the old ledger in " << oldDir << ".\n"
            << "Compare the genesis hash with the announcement, then pin it (networkAnchor.genesisHash).\n";
  return 0;
}

static int runHealth(pp::ledger::Client& client, bool requireReady) {
  auto result = client.fetchHealth();
  if (!result) {
    std::cerr << "Error: " << result.error().message << "\n";
    return 1;
  }
  const auto& health = result.value();
  std::cout << pp::common::io::metaToJsonString(health.ltsToMeta(), 2) << "\n";
  if (!health.live()) {
    std::cerr << "Not live: the server thread has not reported for " << health.reportAgeMs << " ms\n";
    return 1;
  }
  if (requireReady && !health.ready) {
    std::cerr << "Not ready: " << health.notReady << "\n";
    return 1;
  }
  return 0;
}

/** export-state: the snapshot of `dir`'s ledger after block `height`, written to `out`. */
static int runExportState(const std::string& dir, uint64_t height, const std::string& out, const std::string& scratch) {
  if (std::filesystem::exists(out)) {
    std::cerr << "Error: " << out << " exists (a snapshot is never overwritten)\n";
    return 1;
  }
  const std::string ledgerDir = (std::filesystem::path(dir) / "data" / "ledger").string();
  auto snapshot =
      pp::ledger::state_export::exportState(ledgerDir, height, scratch.empty() ? out + ".scratch" : scratch);
  if (!snapshot) {
    std::cerr << "Error: " << snapshot.error().message << "\n";
    return 1;
  }
  const auto& s = snapshot.value();
  if (auto written = pp::ledger::utl::writeToNewFile(out, s.ltsToString()); !written) {
    std::cerr << "Error: " << out << ": " << written.error().message << "\n";
    return 1;
  }
  std::cout << "Wrote " << out << ": " << s.accounts.size() << " accounts of network '" << s.predecessor.networkId
            << "' at block " << s.predecessor.height << "\n"
            << "  block hash: " << pp::ledger::utl::hexEncode(s.predecessor.blockHash) << "\n"
            << "  state root: " << pp::ledger::utl::hexEncode(s.predecessor.stateRoot) << " (checked)\n"
            << "Announce the network id, height and block hash with the new genesis: anyone holding the old\n"
            << "chain checks them against their own block " << s.predecessor.height << ".\n";
  return 0;
}

static int runSubmitTx(pp::ledger::Client& client, const std::string& filePath) {
  auto content = readFileContent(filePath);
  if (!content) {
    std::cerr << "Error: " << content.error().message << "\n";
    return 1;
  }
  // A `.ppcert` beacon certificate (beacon-cert-file), else a packed record (mk-*, sign-tx).
  auto certificate = pp::ledger::cards::beaconCertificateFromFile(*content);
  auto recResult = certificate ? std::move(*certificate) : pp::ledger::utl::binaryUnpack<TxRecord>(*content);
  if (!recResult) {
    std::cerr << "Error: Invalid tx record file: " << recResult.error().message << "\n";
    return 1;
  }
  auto result = client.submitTransaction(*recResult);
  if (!result) {
    std::cerr << "Error: " << result.error().message << "\n";
    return 1;
  }
  std::cout << "Transaction submitted successfully\n";
  return 0;
}

static int runLoadSetup(const std::string& host, pp::ledger::load::SetupConfig cfg, uint64_t timeoutSeconds,
                        const std::string& out) {
  if (std::filesystem::exists(out)) {
    std::cerr << "Error: " << out << " exists\n";
    return 1;
  }
  cfg.host = host;
  cfg.timeout = std::chrono::seconds(timeoutSeconds);
  for (auto& key : cfg.fromKeys) {
    auto raw = pp::ledger::utl::readPrivateKey(key, "");
    if (!raw) {
      std::cerr << "Error: --key: " << raw.error().message << "\n";
      return 1;
    }
    key = raw.value();
  }
  std::string networkId;
  auto accounts = pp::ledger::load::setup(cfg, networkId);
  if (!accounts) {
    std::cerr << "Error: " << accounts.error().message << "\n";
    return 1;
  }
  if (auto written = pp::ledger::load::writeAccounts(out, networkId, accounts.value()); !written) {
    std::cerr << "Error: " << written.error().message << "\n";
    return 1;
  }
  std::cout << "Created " << accounts.value().size() << " of " << cfg.accounts << " accounts (network " << networkId
            << "): " << out << "\n";
  return accounts.value().size() == cfg.accounts ? 0 : 1;
}

static int runLoad(const std::string& host, pp::ledger::load::RunConfig cfg, const std::string& accountsFile,
                   const std::string& mix, uint64_t durationSeconds, uint64_t burstAtSeconds, uint64_t drainSeconds,
                   const std::string& jsonOut) {
  auto parsed = pp::ledger::load::parseMix(mix);
  if (!parsed) {
    std::cerr << "Error: --mix: " << parsed.error().message << "\n";
    return 1;
  }
  cfg.host = host;
  cfg.mix = parsed.value();
  cfg.duration = std::chrono::seconds(durationSeconds);
  cfg.burstAt = std::chrono::seconds(burstAtSeconds);
  cfg.drain = std::chrono::seconds(drainSeconds);
  std::vector<pp::ledger::load::Account> accounts;
  if (!accountsFile.empty()) {
    std::string networkId;
    auto read = pp::ledger::load::readAccounts(accountsFile, networkId);
    if (!read) {
      std::cerr << "Error: " << read.error().message << "\n";
      return 1;
    }
    accounts = std::move(read.value());
  }
  auto report = pp::ledger::load::run(cfg, accounts);
  if (!report) {
    std::cerr << "Error: " << report.error().message << "\n";
    return 1;
  }
  std::cout << report.value().text();
  if (!jsonOut.empty()) {
    auto text = pp::common::io::valueToJsonString(
        pp::common::Value(std::make_shared<pp::common::Object>(report.value().json())), 2);
    std::ofstream out(jsonOut, std::ios::trunc);
    out << (text.isOk() ? text.value() : std::string("{}")) << "\n";
  }
  return 0;
}

int main(int argc, char* argv[]) {
  CLI::App app{"pp-client - Command-line client for pp-ledger beacon and miner servers"};
  app.require_subcommand(1);

  // Global options
  bool debug = false;
  app.add_flag("--debug", debug, "Enable debug logging");

  std::string host = pp::ledger::Client::DEFAULT_HOST;
  app.add_option("--host", host, "Server host (or host:port)")->capture_default_str();

  std::string hostFile;
  app.add_option("--host-file", hostFile,
                 "Read the server multiaddr from a file (a node writes <work dir>/listen.multiaddr)");

  uint16_t port = 0;
  app.add_option("-p,--port", port, "Server port (overrides default)")->check(CLI::Range(1, 65535));

  bool connectToBeacon = false;
  app.add_flag("-b,--beacon", connectToBeacon, "Connect to BeaconServer (default port: 8517)");

  bool connectToMiner = false;
  app.add_flag("-m,--miner", connectToMiner, "Connect to MinerServer (default port: 8518)");

  // Local command: keygen
  auto* keygen = app.add_subcommand("keygen", "Generate a new ML-DSA-65 key pair");
  std::string keygenOut;
  keygen->add_option("-o,--out", keygenOut,
                     "Write <name>.key (private, hex, 0600) and <name>.pub (public, hex); never overwrites");
  std::string keygenCardName;
  std::string keygenRole;
  keygen->add_option("--card-name", keygenCardName,
                     "Also write <name>.ppcard, the key's card signed by it, under this name (with -o and --role)");
  keygen->add_option("--role", keygenRole,
                     "The key's role on its card: admin, recovery, reserve, registrar, fee, recycle, beacon, miner, "
                     "producer, owner, operator");

  // Local commands: key cards (pp-specs contracts/sharing/CARD.md) — a key's public key, named, with its role,
  // signed by the key itself, for whoever builds the operations or the genesis it is in.
  auto* card_cmd = app.add_subcommand("card", "Key cards (.ppcard): make one for a key, or show what one says");
  auto* card_make_cmd = card_cmd->add_subcommand("make", "Make the key card of a key file, signed by that key");
  std::string cardMakeKey;
  std::string cardMakeName;
  std::string cardMakeRole;
  std::string cardMakeOut;
  card_make_cmd->add_option("key", cardMakeKey, "Private key file (hex, as keygen writes it)")->required();
  card_make_cmd->add_option("--name", cardMakeName, "The card's name: whose key, what for (1 to 64 characters)")
      ->required();
  card_make_cmd->add_option("--role", cardMakeRole, "The key's role (admin, beacon, producer, owner, …)")->required();
  card_make_cmd->add_option("-o,--out", cardMakeOut, "The card to write (.ppcard; never overwritten)")->required();
  auto* card_show_cmd =
      card_cmd->add_subcommand("show", "Show a card's name, keys and fingerprints, and what it dropped");
  std::string cardShowFile;
  card_show_cmd->add_option("file", cardShowFile, "Card file (.ppcard)")->required();
  card_cmd->require_subcommand(1);

  // Local commands: key backups (docs/contracts/KEY_BACKUP.md) — a key file to and from the backup
  // wallets exchange.
  auto* key_export_cmd = app.add_subcommand("key-export", "Encrypt a key file into a key backup (wallets import it)");
  std::string keyExportKey;
  std::string keyExportLabel;
  std::string keyBackupOut;
  std::string keyPassphraseFile;
  key_export_cmd->add_option("key", keyExportKey, "Private key file (hex, as keygen writes it)")->required();
  key_export_cmd->add_option("--label", keyExportLabel, "A name for the key, kept inside the backup");
  key_export_cmd->add_option("-o,--out", keyBackupOut, "The key backup to write (never overwritten)")->required();
  key_export_cmd->add_option("--passphrase-file", keyPassphraseFile,
                             "Read the passphrase from this file (default: one line from standard input)");
  auto* key_import_cmd = app.add_subcommand("key-import", "Decrypt a key backup into <name>.key and <name>.pub");
  std::string keyImportIn;
  std::string keyImportOut;
  key_import_cmd->add_option("backup", keyImportIn, "The key backup")->required();
  key_import_cmd->add_option("-o,--out", keyImportOut, "Write <name>.key and <name>.pub (never overwritten)")
      ->required();
  key_import_cmd->add_option("--passphrase-file", keyPassphraseFile,
                             "Read the passphrase from this file (default: one line from standard input)");

  // Local command: export-state (re-genesis, beacon-authority B033)
  auto* export_state_cmd = app.add_subcommand(
      "export-state", "Write the account state of a node's ledger at a height, for a re-genesis to import");
  std::string exportDir;
  uint64_t exportHeight = 0;
  std::string exportOut;
  std::string exportScratch;
  export_state_cmd
      ->add_option("-d,--dir", exportDir, "A full node's work directory (a relay's: from genesis); left as it is")
      ->required();
  export_state_cmd->add_option("--height", exportHeight, "The last block whose state is exported")->required();
  export_state_cmd->add_option("-o,--out", exportOut, "Snapshot file to write (never overwritten)")->required();
  export_state_cmd->add_option(
      "--scratch", exportScratch,
      "Where to copy the ledger while exporting: a path that does not exist (default: <out>.scratch; removed after)");

  // Local command: peer-id
  auto* peer_id_cmd = app.add_subcommand(
      "peer-id", "Print the network peer id and public key of a private key (to write multiaddrs ahead of start)");
  std::string peerIdKey;
  peer_id_cmd->add_option("key", peerIdKey, "Private key: hex, or a key file (e.g. keys/amp-identity.txt)")->required();

  // Any node: health (a container health check: exit 0 when live, with --ready when ready)
  // Any node of a new network: check its re-genesis against an old ledger (beacon-authority B037)
  auto* check_predecessor_cmd = app.add_subcommand(
      "check-predecessor",
      "Check that the network --host belongs to is a re-genesis of block H of an old ledger; exit 1 if not");
  std::string predecessorDir;
  check_predecessor_cmd->add_option("-d,--dir", predecessorDir, "Your node's work directory on the old network")
      ->required();

  auto* health_cmd = app.add_subcommand("health", "Print a node's health (any role); exit 1 when not live");
  bool healthReady = false;
  health_cmd->add_flag("--ready", healthReady, "Exit 1 unless the node is also ready (synced, not halted)");

  // Beacon commands
  auto* beacon_status = app.add_subcommand("status", "Get beacon/miner status");

  auto* block_cmd = app.add_subcommand("block", "Get block by ID");
  uint64_t blockId = 0;
  block_cmd->add_option("blockId", blockId, "Block ID")->required();

  auto* config_cmd = app.add_subcommand(
      "config", "Get the config in force (and any update pending), the admin keys and the authority");

  auto* verified_cmd = app.add_subcommand(
      "verified-account",
      "An account proven from a pinned genesis hash: no node believed (use -b/--beacon or -m/--miner)");
  uint64_t verifiedId = 0;
  std::string verifiedGenesis;
  verified_cmd->add_option("accountId", verifiedId, "Account ID")->required();
  verified_cmd->add_option("--genesis-hash", verifiedGenesis, "Block 0's hash, hex (from a source you trust)")
      ->required();

  auto* verified_domain_cmd = app.add_subcommand(
      "verified-domain", "A domain proven from a pinned genesis hash, and its account: no node believed");
  std::string verifiedDomain;
  verified_domain_cmd->add_option("domain", verifiedDomain, "The domain (a symbol: ACME)")->required();
  verified_domain_cmd->add_option("--genesis-hash", verifiedGenesis, "Block 0's hash, hex (from a source you trust)")
      ->required();

  auto* domain_cmd = app.add_subcommand("domain", "Who a domain (a symbol: ACME) is bound to, as the node says");
  std::string domainName;
  domain_cmd->add_option("domain", domainName, "The domain")->required();

  auto* account_cmd = app.add_subcommand("account", "Get account info by ID");
  uint64_t accountId = 0;
  account_cmd->add_option("accountId", accountId, "Account ID")->required();

  auto* txs_cmd = app.add_subcommand("transactions", "Get transactions by wallet ID (use -b/--beacon or -m/--miner)");
  uint64_t txs_walletId = 0;
  uint64_t txs_beforeBlockId = 0;
  txs_cmd->add_option("walletId", txs_walletId, "Wallet ID to query")->required();
  txs_cmd->add_option("--before", txs_beforeBlockId, "Search backwards from before this block ID (0 = latest)")
      ->default_val(0);

  auto* producers_cmd = app.add_subcommand(
      "producers",
      "Who produced blocks [--from, --to), the fees in them, misses charged (use -b/--beacon or -m/--miner)");
  uint64_t producersFrom = 1;
  uint64_t producersTo = 0;
  producers_cmd->add_option("--from", producersFrom, "First block")->default_val(1);
  producers_cmd->add_option("--to", producersTo, "Block after the last (0: the tip)")->default_val(0);

  auto* transfers_to_cmd = app.add_subcommand(
      "transfers-to",
      "Transfers to an account in final blocks from a height on, one page (use -b/--beacon or -m/--miner); "
      "--through-tip: up to the tip, each with its block's final time; --also-from: the transfers from it too");
  uint64_t transfersToAccount = 0;
  uint64_t transfersToFrom = 0;
  std::string transfersToAfter;
  bool transfersToThroughTip = false;
  bool transfersToAlsoFrom = false;
  transfers_to_cmd->add_option("--account", transfersToAccount, "The receiving account")->required();
  transfers_to_cmd->add_option("--from", transfersToFrom, "First block to read")->default_val(0);
  transfers_to_cmd->add_option("--after", transfersToAfter,
                               "Hex hash of block --from - 1 as you hold it (the last page's lastHash)");
  transfers_to_cmd->add_flag("--through-tip", transfersToThroughTip,
                             "Read past the final height up to the tip (blocks there may still be dropped)");
  transfers_to_cmd->add_flag("--also-from", transfersToAlsoFrom,
                             "List the transfers from the account too (a node before version 3 refuses it)");

  auto* tx_cmd = app.add_subcommand("transaction", "Get transaction by chain index (use -b/--beacon or -m/--miner)");
  uint64_t tx_index = 0;
  tx_cmd->add_option("index", tx_index, "Transaction index (0-based)")->required();

  // Miner commands
  auto* add_tx_cmd = app.add_subcommand("add-tx", "Submit a transaction (to a relay or the beacon, -b)");
  uint64_t fromWalletId = 0, toWalletId = 0;
  uint64_t amount = 0;
  uint64_t fee = 0;
  std::string key;
  add_tx_cmd->add_option("from", fromWalletId, "From wallet ID")->required();
  add_tx_cmd->add_option("to", toWalletId, "To wallet ID")->required();
  add_tx_cmd->add_option("amount", amount, "Amount to transfer")->required();
  add_tx_cmd->add_option("-f,--fee", fee, "Transaction fee (default: 0)")->default_val(0);
  add_tx_cmd->add_option("-k,--key", key, "Private key (hex or file) to sign the transaction")->required();
  uint64_t addTxIdempotentId = 0;
  add_tx_cmd->add_option("--idempotent-id", addTxIdempotentId,
                         "Idempotent id (default: random). The same id again is taken once: a safe re-run");

  // miner-register / miner-revoke: the account opts in or out of mining (from the next epoch)
  auto* miner_register_cmd = app.add_subcommand(
      "miner-register", "Register an account as a miner (fee: meta fee + minerRegistrationFee; relay or beacon, -b)");
  auto* miner_revoke_cmd =
      app.add_subcommand("miner-revoke", "Revoke an account's miner registration (relay or beacon, -b)");
  uint64_t minerWalletId = 0;
  uint64_t minerFee = 0;
  std::string minerKey;
  // miner-producer-key: the one key the miner host signs blocks and sign-ins with (WIRE_SCHEMA § Miner producer keys)
  auto* miner_producer_key_cmd = app.add_subcommand(
      "miner-producer-key",
      "Certify a miner's producer key, the key its host signs with, or --clear it (relay or beacon, -b; a "
      "multi-signature account: op miner-producer-key)");
  std::string minerProducerKey;
  bool minerProducerKeyClear = false;
  for (auto* cmd : {miner_register_cmd, miner_revoke_cmd, miner_producer_key_cmd}) {
    cmd->add_option("account", minerWalletId, "Miner account ID")->required();
    cmd->add_option("-f,--fee", minerFee, "Transaction fee")->required();
    cmd->add_option("-k,--key", minerKey, "The account's private key (hex or file)")->required();
  }
  auto* producerKeyOpt = miner_producer_key_cmd->add_option("--producer-key", minerProducerKey,
                                                            "The producer key's public key (hex or .pub)");
  auto* producerClearOpt =
      miner_producer_key_cmd->add_flag("--clear", minerProducerKeyClear, "Clear it: the account's own keys sign again");
  producerKeyOpt->excludes(producerClearOpt);

  // mk-tx: create unsigned SignedData and save to file
  auto* mk_tx_cmd = app.add_subcommand("mk-tx", "Create unsigned transaction file");
  uint64_t mk_from = 0, mk_to = 0;
  uint64_t mk_amount = 0;
  std::string mk_output;
  mk_tx_cmd->add_option("from", mk_from, "From wallet ID")->required();
  mk_tx_cmd->add_option("to", mk_to, "To wallet ID")->required();
  mk_tx_cmd->add_option("amount", mk_amount, "Amount to transfer")->required();
  mk_tx_cmd->add_option("-o,--output", mk_output, "Output file (must not exist)")->required();

  // mk-beacon-cert: create an unsigned T_BEACON_CERT record file
  auto* mk_cert_cmd = app.add_subcommand(
      "mk-beacon-cert", "Create an unsigned beacon certificate (next generation) for the admin keys to sign");
  std::string mk_cert_network, mk_cert_pubkey, mk_cert_output;
  uint64_t mk_cert_generation = 0, mk_cert_cutover = pp::ledger::BeaconCertificate::kNoCutover;
  std::vector<std::string> mk_cert_hints;
  mk_cert_cmd->add_option("--network-id", mk_cert_network, "The chain's networkId")->required();
  mk_cert_cmd->add_option("--generation", mk_cert_generation, "The new generation (current + 1)")->required();
  mk_cert_cmd->add_option("--pubkey", mk_cert_pubkey, "New beacon signing public key (hex or .pub file)")->required();
  mk_cert_cmd->add_option("--cutover", mk_cert_cutover,
                          "Last block the previous generation may sign — when its key is stolen. Reads the "
                          "block from the node given with -b --host, fills its hash and shows what the cut "
                          "drops. Default: none (an honest rotation)");
  mk_cert_cmd->add_option("--dial-hint", mk_cert_hints,
                          "A relay in front of the new beacon (ADP multiaddr), where nodes may look for it; "
                          "repeat for more (at most 8)");
  std::string mk_cert_seed_anchor;
  uint64_t mk_cert_seed_anchor_epoch = 0,
           mk_cert_seed_chain_length = pp::ledger::consensus::kDefaultBeaconSeedChainLength;
  auto* mk_cert_seed_anchor_opt =
      mk_cert_cmd->add_option("--seed-anchor", mk_cert_seed_anchor,
                              "Anchor (hex) of the new beacon's seed chain, as beacon-seed-keygen prints it. "
                              "Default: none (the beacon contributes no seed)");
  // Without the anchor these would be dropped: refuse them rather than write a seedless certificate.
  mk_cert_cmd
      ->add_option("--seed-anchor-epoch", mk_cert_seed_anchor_epoch,
                   "Epoch the anchor stands for; reveals count back from it (default 0). Needs --seed-anchor")
      ->needs(mk_cert_seed_anchor_opt);
  mk_cert_cmd
      ->add_option("--seed-chain-length", mk_cert_seed_chain_length,
                   "Epochs the chain covers, 1 to 100000 (default 10000). Needs --seed-anchor")
      ->needs(mk_cert_seed_anchor_opt);
  mk_cert_cmd->add_option("-o,--output", mk_cert_output, "Output file (must not exist)")->required();

  // beacon-seed-keygen: the secret behind a certificate's seedAnchor
  auto* seed_keygen_cmd =
      app.add_subcommand("beacon-seed-keygen", "Generate a beacon seed chain secret and print its anchor");
  std::string seedKeygenOut;
  uint64_t seedKeygenLength = pp::ledger::consensus::kDefaultBeaconSeedChainLength;
  seed_keygen_cmd->add_option("-o,--out", seedKeygenOut, "Secret file (hex, 0600; never overwrites)")->required();
  seed_keygen_cmd->add_option("--length", seedKeygenLength, "Epochs the chain covers, 1 to 100000 (default 10000)");

  // mk-recovery (beacon-authority ba7)
  auto* mk_recovery_cmd = app.add_subcommand(
      "mk-recovery", "Create an unsigned recovery announcement (new admin set) for the recovery keys to sign");
  std::string mk_recovery_network, mk_recovery_output;
  std::vector<std::string> mk_recovery_admins;
  unsigned mk_recovery_min_sig = 0;
  mk_recovery_cmd->add_option("--network-id", mk_recovery_network, "The chain's networkId")->required();
  mk_recovery_cmd
      ->add_option("--admin-pubkey", mk_recovery_admins,
                   "A new admin public key (hex or .pub file); repeat for each (at least 3)")
      ->required();
  mk_recovery_cmd->add_option("--min-signatures", mk_recovery_min_sig, "Signatures the new admin set requires")
      ->required();
  mk_recovery_cmd->add_option("-o,--output", mk_recovery_output, "Output file (must not exist)")->required();

  // mk-equivocation / add-equivocation (beacon-authority ba6)
  auto* mk_equiv_cmd = app.add_subcommand(
      "mk-equivocation", "Sign equivocation evidence with a beacon key (drills: it halts the nodes that take it)");
  std::string mk_equiv_network, mk_equiv_key, mk_equiv_output;
  uint64_t mk_equiv_generation = 0, mk_equiv_height = 0;
  mk_equiv_cmd->add_option("--network-id", mk_equiv_network, "The chain's networkId")->required();
  mk_equiv_cmd->add_option("--generation", mk_equiv_generation, "The beacon generation of the key")->required();
  mk_equiv_cmd->add_option("--height", mk_equiv_height, "The block height both tips claim")->required();
  mk_equiv_cmd->add_option("-k,--key", mk_equiv_key, "Beacon signing private key (hex or file)")->required();
  mk_equiv_cmd->add_option("-o,--output", mk_equiv_output, "Output file (must not exist)")->required();
  auto* add_equiv_cmd = app.add_subcommand(
      "add-equivocation", "Submit equivocation evidence from a file (to a relay or the beacon, -b; or a miner, -m)");
  std::string add_equiv_file;
  add_equiv_cmd->add_option("file", add_equiv_file, "Evidence file (mk-equivocation, or a node's equivocation.dat)")
      ->required();

  // mk-account: create unsigned T_NEW_USER transaction file
  auto* mk_account_cmd = app.add_subcommand("mk-account", "Create unsigned T_NEW_USER transaction file");
  uint64_t mk_acc_from = 0, mk_acc_to = 0;
  uint64_t mk_acc_amount = 0;
  uint64_t mk_acc_fee = 0;
  std::string mk_acc_pubkey;
  std::string mk_acc_meta;
  uint8_t mk_acc_min_sig = 1;
  std::string mk_acc_output;
  mk_account_cmd->add_option("from", mk_acc_from, "From wallet ID (funding account)")->required();
  mk_account_cmd->add_option("amount", mk_acc_amount, "Initial balance")->required();
  mk_account_cmd->add_option("-t,--to", mk_acc_to, "New account ID; if omitted, a random ID is generated")
      ->default_val(0);
  mk_account_cmd->add_option("-f,--fee", mk_acc_fee, "Transaction fee (default: 0)")->default_val(0);
  mk_account_cmd->add_option("--new-pubkey", mk_acc_pubkey,
                             "New account public key (hex); if omitted, key pair is auto-generated");
  mk_account_cmd->add_option("-m,--meta", mk_acc_meta, "Account description")->default_val("");
  mk_account_cmd->add_option("--min-signatures", mk_acc_min_sig, "Required signatures (default: 1)")->default_val(1);
  mk_account_cmd->add_option("-o,--output", mk_acc_output, "Output file (must not exist)")->required();

  // add-account: create, sign, and submit T_NEW_USER transaction
  auto* add_account_cmd = app.add_subcommand("add-account", "Create and submit T_NEW_USER account creation");
  uint64_t add_acc_from = 0, add_acc_to = 0;
  uint64_t add_acc_amount = 0;
  uint64_t add_acc_fee = 0;
  std::string add_acc_pubkey;
  std::string add_acc_meta;
  uint8_t add_acc_min_sig = 1;
  std::string add_account_key;
  add_account_cmd->add_option("from", add_acc_from, "From wallet ID (funding account)")->required();
  add_account_cmd->add_option("amount", add_acc_amount, "Initial balance")->required();
  add_account_cmd->add_option("-t,--to", add_acc_to, "New account ID; if omitted, a random ID is generated")
      ->default_val(0);
  add_account_cmd->add_option("-f,--fee", add_acc_fee, "Transaction fee (default: 0)")->default_val(0);
  add_account_cmd->add_option("--new-pubkey", add_acc_pubkey,
                              "New account public key (hex); if omitted, key pair is auto-generated");
  add_account_cmd->add_option("-m,--meta", add_acc_meta, "Account description")->default_val("");
  add_account_cmd->add_option("--min-signatures", add_acc_min_sig, "Required signatures (default: 1)")->default_val(1);
  add_account_cmd->add_option("-k,--key", add_account_key, "Private key (hex or file) of funding account to sign")
      ->required();

  // load-setup / load: the load generator (projects/load-resilience)
  auto* load_setup_cmd = app.add_subcommand(
      "load-setup", "Create funded accounts for `load` (T_NEW_USER from a funding account); writes their keys");
  pp::ledger::load::SetupConfig loadSetup;
  uint64_t loadSetupTimeout = 300;
  std::string loadSetupOut;
  load_setup_cmd->add_option("--from", loadSetup.from, "Funding account id")->required();
  load_setup_cmd
      ->add_option("-k,--key", loadSetup.fromKeys,
                   "Funding account private key (hex or file; repeat for each signature)")
      ->required();
  load_setup_cmd->add_option("-n,--accounts", loadSetup.accounts, "Accounts to create")->default_val(100);
  load_setup_cmd->add_option("--amount", loadSetup.amount, "Balance of each")->default_val(100000);
  load_setup_cmd->add_option("-f,--fee", loadSetup.fee, "Fee of each creation")->default_val(1);
  load_setup_cmd->add_option("--timeout", loadSetupTimeout, "Seconds to wait for the accounts to exist")
      ->default_val(300);
  load_setup_cmd->add_option("-o,--output", loadSetupOut, "Accounts file to write (must not exist)")->required();

  auto* load_cmd = app.add_subcommand(
      "load", "Send requests at a fixed rate whatever the replies, classify every reply, follow transfers into blocks");
  pp::ledger::load::RunConfig loadRun;
  std::string loadAccounts, loadMix = "tx_add", loadJson;
  uint64_t loadDuration = 10, loadBurstAt = 0, loadDrain = 60;
  load_cmd->add_option("--accounts", loadAccounts, "Accounts file from load-setup (needed for transfers)");
  load_cmd
      ->add_option("--mix", loadMix,
                   "Kinds and weights: tx_add, tx_junk, status, account_get, block_get, tx_get_by_wallet, big, "
                   "block_wait, register "
                   "(e.g. tx_add=9,tx_junk=1)")
      ->default_val("tx_add");
  load_cmd->add_option("-r,--rate", loadRun.rate, "Requests per second, all kinds")->default_val(10);
  load_cmd->add_option("-d,--duration", loadDuration, "Seconds of steady load")->default_val(10);
  load_cmd->add_option("--burst", loadRun.burst, "Valid transfers sent at once, at --burst-at")->default_val(0);
  load_cmd->add_option("--burst-at", loadBurstAt, "Seconds into the run for the burst")->default_val(0);
  load_cmd->add_option("--peers", loadRun.peers, "Client identities to send from")->default_val(4);
  load_cmd->add_option("--amount", loadRun.amount, "Amount of each transfer")->default_val(1);
  load_cmd->add_option("-f,--fee", loadRun.fee, "Fee of each transfer")->default_val(1);
  load_cmd->add_option("--drain", loadDrain, "Seconds to follow blocks after the last send")->default_val(60);
  uint64_t loadQuiet = 15, loadTimeoutMs = 0;
  load_cmd->add_option("--timeout", loadTimeoutMs, "Milliseconds each request waits for its reply (0: the default)")
      ->default_val(0);
  load_cmd->add_option("--quiet", loadQuiet, "Stop following once no transfer sent was included for this many seconds")
      ->default_val(15);
  load_cmd->add_option("--json", loadJson, "Also write the report as JSON to this file");

  // sign-tx: add a signature to an existing tx file
  auto* sign_tx_cmd = app.add_subcommand("sign-tx", "Add signature to a transaction file");
  std::string sign_tx_file;
  std::string sign_key;
  std::string sign_network_id;
  sign_tx_cmd->add_option("file", sign_tx_file, "Transaction file to sign")->required();
  sign_tx_cmd->add_option("-k,--key", sign_key, "Private key (hex or file) to sign")->required();
  sign_tx_cmd->add_option("--network-id", sign_network_id,
                          "Chain networkId for the signing message (must match genesis)");

  // submit-tx: submit signed tx file (relay / beacon)
  auto* submit_tx_cmd =
      app.add_subcommand("submit-tx", "Submit a signed transaction file (to a relay or the beacon, -b)");
  std::string submit_tx_file;
  submit_tx_cmd->add_option("file", submit_tx_file, "Signed transaction file")->required();

  // beacon-cert-file: a signed beacon certificate as a .ppcert, handed to nodes out of band
  auto* beacon_cert_file_cmd = app.add_subcommand(
      "beacon-cert-file", "Write a signed beacon certificate (sign-tx's, or a complete operation) as a .ppcert file");
  std::string beaconCertIn;
  std::string beaconCertOut;
  beacon_cert_file_cmd->add_option("file", beaconCertIn, "Signed certificate (mk-beacon-cert + sign-tx) or operation")
      ->required();
  beacon_cert_file_cmd->add_option("-o,--out", beaconCertOut, "The .ppcert to write (never overwritten)")->required();

  OpCommands op_cmds(app);
  ProgramCommands program_cmds(app);

  CLI11_PARSE(app, argc, argv);

  // Handle keygen command (no server connection needed)
  if (export_state_cmd->parsed()) {
    pp::logging::getRootLogger().setLevel(debug ? pp::logging::Level::DEBUG : pp::logging::Level::WARNING);
    return runExportState(exportDir, exportHeight, exportOut, exportScratch);
  }

  if (peer_id_cmd->parsed()) {
    auto privateKey = pp::ledger::utl::readPrivateKey(peerIdKey, "");
    if (!privateKey) {
      std::cerr << "Error: " << privateKey.error().message << "\n";
      return 1;
    }
    auto amp = pp::ledger::network::LedgerAmpConfigFromPrivateKey(privateKey.value(), 0);
    auto publicKey = pp::ledger::network::PublicKeyFromPrivateKey(privateKey.value());
    if (!amp || !publicKey) {
      std::cerr << "Error: not an ML-DSA-65 private key\n";
      return 1;
    }
    std::cout << "Peer id:          " << amp.value().local_peer_id << "\n";
    std::cout << "Public key (hex): " << pp::ledger::utl::hexEncode(publicKey.value()) << "\n";
    return 0;
  }

  if (key_export_cmd->parsed() || key_import_cmd->parsed()) {
    std::string passphrase;
    if (!keyPassphraseFile.empty()) {
      std::ifstream in(keyPassphraseFile);
      std::getline(in, passphrase);
    } else {
      std::cerr << "Passphrase: ";
      std::getline(std::cin, passphrase);
    }
    if (key_export_cmd->parsed()) {
      auto privateKey = pp::ledger::utl::readPrivateKey(keyExportKey, "");
      auto publicKey = privateKey ? pp::ledger::network::PublicKeyFromPrivateKey(privateKey.value())
                                  : pp::Roe<std::string>(pp::Error("not read"));
      if (!privateKey || !publicKey) {
        std::cerr << "Error: " << keyExportKey << ": not an ML-DSA-65 private key file\n";
        return 1;
      }
      auto json =
          pp::ledger::operation::keyBackupToJson({keyExportLabel, publicKey.value(), privateKey.value()}, passphrase);
      if (!json) {
        std::cerr << "Error: " << json.error().message << "\n";
        return 1;
      }
      if (auto written = pp::ledger::utl::writeToNewFile(keyBackupOut, json.value()); !written) {
        std::cerr << "Error: " << keyBackupOut << ": " << written.error().message << "\n";
        return 1;
      }
      std::cout << "Key backup written: " << keyBackupOut << " (public key "
                << pp::ledger::operation::fingerprint(publicKey.value()) << ")\n";
      return 0;
    }
    std::ifstream in(keyImportIn, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    auto restored = pp::ledger::operation::keyBackupFromJson(text.str(), passphrase);
    if (!restored) {
      std::cerr << "Error: " << keyImportIn << ": " << restored.error().message << "\n";
      return 1;
    }
    if (auto written = pp::ledger::utl::writeToNewFile(keyImportOut + ".key",
                                                       pp::ledger::utl::hexEncode(restored.value().privateKey) + "\n");
        !written) {
      std::cerr << "Error: " << keyImportOut << ".key: " << written.error().message << "\n";
      return 1;
    }
    if (auto written = pp::ledger::utl::writeToNewFile(keyImportOut + ".pub",
                                                       pp::ledger::utl::hexEncode(restored.value().publicKey) + "\n");
        !written) {
      std::cerr << "Error: " << keyImportOut << ".pub: " << written.error().message << "\n";
      return 1;
    }
    std::cout << "Key " << (restored.value().label.empty() ? "" : "\"" + restored.value().label + "\" ")
              << pp::ledger::operation::fingerprint(restored.value().publicKey) << " written to " << keyImportOut
              << ".key/.pub\n";
    return 0;
  }

  if (keygen->parsed()) {
    if (keygenCardName.empty() != keygenRole.empty() || (!keygenCardName.empty() && keygenOut.empty())) {
      std::cerr << "Error: a key card needs -o, --card-name and --role together\n";
      return 1;
    }
    if (!keygenRole.empty() && !pp::ledger::cards::isRole(keygenRole)) {
      std::cerr << "Error: no key role " << keygenRole << "\n";
      return 1;
    }
    auto pair = pp::ledger::utl::mlDsaGenerate();
    if (!pair.isOk()) {
      std::cerr << "Error: " << pair.error().message << "\n";
      return 1;
    }
    if (!keygenOut.empty()) {
      auto keyWritten =
          pp::ledger::utl::writeToNewFile(keygenOut + ".key", pp::ledger::utl::hexEncode(pair->privateKey) + "\n");
      if (!keyWritten) {
        std::cerr << "Error: " << keygenOut << ".key: " << keyWritten.error().message << "\n";
        return 1;
      }
      auto pubWritten =
          pp::ledger::utl::writeToNewFile(keygenOut + ".pub", pp::ledger::utl::hexEncode(pair->publicKey) + "\n");
      if (!pubWritten) {
        std::cerr << "Error: " << keygenOut << ".pub: " << pubWritten.error().message << "\n";
        return 1;
      }
      std::cout << "Wrote " << keygenOut << ".key (keep secret) and " << keygenOut << ".pub\n";
      if (!keygenCardName.empty()) {
        return writeKeyCard(keygenCardName, keygenRole, pair->privateKey, pair->publicKey, keygenOut + ".ppcard");
      }
      return 0;
    }
    std::cout << "ML-DSA-65 key pair generated.\n";
    std::cout << "Public key (hex):   " << pp::ledger::utl::hexEncode(pair->publicKey) << "\n";
    std::cout << "Private key (hex):  " << pp::ledger::utl::hexEncode(pair->privateKey) << "\n";
    std::cout
        << "\nKeep the private key secret. Use the public key in init-config.json (or -o <name> to write files).\n";
    return 0;
  }

  if (seed_keygen_cmd->parsed()) {
    return runBeaconSeedKeygen(seedKeygenOut, seedKeygenLength);
  }

  if (card_make_cmd->parsed()) {
    return runCardMake(cardMakeKey, cardMakeName, cardMakeRole, cardMakeOut);
  }
  if (card_show_cmd->parsed()) {
    return runCardShow(cardShowFile);
  }
  if (beacon_cert_file_cmd->parsed()) {
    return runBeaconCertFile(beaconCertIn, beaconCertOut);
  }

  // Handle mk-tx (no server connection needed)
  if (mk_tx_cmd->parsed()) {
    return runMkTx(mk_from, mk_to, mk_amount, mk_output);
  }

  const bool mkCertNeedsNode = mk_cert_cmd->parsed() && mk_cert_cutover != pp::ledger::BeaconCertificate::kNoCutover;
  if (mk_cert_cmd->parsed() && !mkCertNeedsNode) {
    return runMkBeaconCert(mk_cert_network, mk_cert_generation, mk_cert_pubkey, mk_cert_cutover, "", mk_cert_hints,
                           mk_cert_seed_anchor, mk_cert_seed_anchor_epoch, mk_cert_seed_chain_length, mk_cert_output);
  }
  if (mkCertNeedsNode && !connectToBeacon) {
    std::cerr << "Error: --cutover reads the block from a node: give -b --host <relay or beacon multiaddr>.\n";
    return 1;
  }

  if (mk_recovery_cmd->parsed()) {
    return runMkRecovery(mk_recovery_network, mk_recovery_admins, mk_recovery_min_sig, mk_recovery_output);
  }

  if (mk_equiv_cmd->parsed()) {
    return runMkEquivocation(mk_equiv_network, mk_equiv_generation, mk_equiv_height, mk_equiv_key, mk_equiv_output);
  }

  // Handle mk-account (no server connection needed)
  if (mk_account_cmd->parsed()) {
    uint64_t mk_acc_to_resolved = mk_acc_to;
    if (mk_acc_to_resolved == 0)
      mk_acc_to_resolved = randomAccountId();
    return runMkAccount(mk_acc_from, mk_acc_to_resolved, mk_acc_amount, mk_acc_fee, mk_acc_pubkey, mk_acc_meta,
                        mk_acc_min_sig, mk_acc_output, mk_acc_to == 0);
  }

  // Handle sign-tx (no server connection needed)
  if (sign_tx_cmd->parsed()) {
    return runSignTx(sign_tx_file, sign_key, sign_network_id);
  }

  if (op_cmds.parsed() && !op_cmds.needsNode()) {
    return op_cmds.run(nullptr);
  }
  if (program_cmds.parsed() && !program_cmds.needsNode()) {
    return program_cmds.run(nullptr);
  }
  if (program_cmds.parsed() && !connectToBeacon) {
    std::cerr << "Error: this program command reads the chain: give -b --host <relay or beacon multiaddr>.\n";
    return 1;
  }
  if (op_cmds.parsed() && !connectToBeacon) {
    std::cerr << "Error: this op command reads the chain: give -b --host <relay or beacon multiaddr>"
              << (op_cmds.isSubmit() ? "" : " (or, to create offline, --network-id and --signer-key)") << ".\n";
    return 1;
  }

  if (!hostFile.empty()) {
    auto content = readFileContent(hostFile);
    if (!content) {
      std::cerr << "Error: " << content.error().message << "\n";
      return 1;
    }
    host = *content;
    while (!host.empty() && std::isspace(static_cast<unsigned char>(host.back()))) {
      host.pop_back(); // the trailing newline
    }
  }

  // For server commands, validate beacon/miner flag (health speaks to any role)
  if (!connectToBeacon && !connectToMiner && !health_cmd->parsed() && !check_predecessor_cmd->parsed()) {
    std::cerr << "Error: Must specify -b/--beacon or -m/--miner for server commands.\n";
    std::cerr << "Run '" << argv[0] << " --help' for more information.\n";
    return 1;
  }

  if (connectToBeacon && connectToMiner) {
    std::cerr << "Error: Cannot connect to both beacon and miner.\n";
    return 1;
  }

  // Parse host:port format if present
  std::string parsedHost = host;
  uint16_t parsedPort = port;
  uint16_t extractedPort = 0;
  if (pp::ledger::utl::parseHostPort(host, parsedHost, extractedPort)) {
    if (port == 0) {
      parsedPort = extractedPort;
    }
  }

  // Set default port if not specified
  if (parsedPort == 0) {
    parsedPort = connectToBeacon ? pp::ledger::Client::DEFAULT_BEACON_PORT : pp::ledger::Client::DEFAULT_MINER_PORT;
  }

  pp::logging::getRootLogger().setLevel(debug ? pp::logging::Level::DEBUG : pp::logging::Level::WARNING);

  std::string multiaddr = host;
  if (!multiaddr.empty() && multiaddr.front() != '/') {
    std::cerr << "Error: server address must be an ADP multiaddr (/ip4|dns4/.../udp/.../adp/2/p2p/...).\n";
    return 1;
  }

  if (load_setup_cmd->parsed()) {
    return runLoadSetup(multiaddr, loadSetup, loadSetupTimeout, loadSetupOut);
  }
  if (load_cmd->parsed()) {
    loadRun.quiet = std::chrono::seconds(loadQuiet);
    loadRun.timeout = std::chrono::milliseconds(loadTimeoutMs);
    return runLoad(multiaddr, loadRun, loadAccounts, loadMix, loadDuration, loadBurstAt, loadDrain, loadJson);
  }

  auto ephemeralKeys = pp::ledger::utl::mlDsaGenerate();
  if (!ephemeralKeys) {
    std::cerr << "Error: failed to generate ephemeral AMP identity: " << ephemeralKeys.error().message << "\n";
    return 1;
  }
  auto ampCfg = pp::ledger::network::LedgerAmpConfigFromPrivateKey(ephemeralKeys->privateKey, 0);
  if (!ampCfg) {
    std::cerr << "Error: failed to configure AMP client: " << ampCfg.error().message << "\n";
    return 1;
  }
  pp::ledger::network::LedgerAmpRuntime ampRuntime;
  if (auto started = ampRuntime.Start(*ampCfg); !started) {
    std::cerr << "Error: failed to start AMP runtime: " << started.error().message << "\n";
    return 1;
  }

  pp::ledger::Client client;
  client.attachAmpTransport(ampRuntime, "remote");
  if (auto dial = client.setAmpPeer("remote", multiaddr); !dial) {
    std::cerr << "Error: failed to dial server: " << dial.error().message << "\n";
    return 1;
  }

  int exitCode = 0;

  if (mkCertNeedsNode) {
    auto hash = describeCutover(client, mk_cert_cutover);
    if (!hash) {
      std::cerr << "Error: " << hash.error().message << "\n";
      return 1;
    }
    return runMkBeaconCert(mk_cert_network, mk_cert_generation, mk_cert_pubkey, mk_cert_cutover, hash.value(),
                           mk_cert_hints, mk_cert_seed_anchor, mk_cert_seed_anchor_epoch, mk_cert_seed_chain_length,
                           mk_cert_output);
  }

  if (op_cmds.parsed()) {
    return op_cmds.run(&client);
  }
  if (program_cmds.parsed()) {
    return program_cmds.run(&client);
  }

  if (check_predecessor_cmd->parsed()) {
    return runCheckPredecessor(client, predecessorDir);
  }
  if (health_cmd->parsed()) {
    return runHealth(client, healthReady);
  }

  // Handle beacon status command
  if (beacon_status->parsed() && connectToBeacon) {
    auto result = client.fetchBeaconState();
    if (result) {
      printBeaconStatus(result.value());
    } else {
      std::cerr << "Error: " << result.error().message << "\n";
      exitCode = 1;
    }
  }
  // Handle miner status command
  else if (beacon_status->parsed() && connectToMiner) {
    auto result = client.fetchMinerStatus();
    if (result) {
      std::cout << pp::common::io::metaToJsonString(result.value().ltsToMeta(), 2) << "\n";
    } else {
      std::cerr << "Error: " << result.error().message << "\n";
      exitCode = 1;
    }
  }
  // Handle block command
  else if (block_cmd->parsed()) {
    auto result = client.fetchBlock(blockId);
    if (result) {
      std::cout << pp::common::io::metaToJsonString(result.value().ltsToMeta(), 2) << "\n";
    } else {
      std::cerr << "Error: " << result.error().message << "\n";
      exitCode = 1;
    }
  }
  // Handle account command
  else if (config_cmd->parsed()) {
    auto meta = client.fetchGenesisMeta();
    if (!meta) {
      std::cerr << "Error: " << meta.error().message << "\n";
      return 1;
    }
    const auto& gm = meta.value();
    std::cout << "Config in force: " << gm.config << "\n";
    if (gm.hasPending) {
      std::cout << "Pending from epoch " << gm.pending.activationEpoch << ": " << gm.pending.config << "\n";
    }
    std::cout << "Admin keys: " << static_cast<int>(gm.genesis.wallet.minSignatures) << " of "
              << gm.genesis.wallet.publicKeys.size() << ":";
    for (const auto& adminKey : gm.genesis.wallet.publicKeys) {
      std::cout << " " << pp::ledger::operation::fingerprint(adminKey);
    }
    std::cout << "\nAuthority: " << gm.authority << "\n";
  } else if (verified_cmd->parsed() || verified_domain_cmd->parsed()) {
    exitCode = [&]() -> int {
      auto fail = [](const std::string& what) {
        std::cerr << "Not verified: " << what << "\n";
        return 1;
      };
      std::string pinned = verifiedGenesis;
      if (pinned.rfind("0x", 0) == 0) {
        pinned = pinned.substr(2);
      }
      pinned = pp::ledger::utl::hexDecode(pinned);
      auto genesis = client.fetchBlock(0);
      if (!genesis) {
        return fail("block 0: " + genesis.error().message);
      }
      // Block `blockId`, checked: the signed tip by the authority trail from block 0, the blocks under it.
      auto checkedBlock = [&](uint64_t blockId) -> pp::Roe<pp::ledger::Ledger::Block> {
        auto state = client.fetchBeaconState();
        if (!state || !state.value().signedTip) {
          return pp::Error("the node shows no signed tip");
        }
        const auto tip = *state.value().signedTip;
        if (blockId > tip.height) {
          return pp::Error("the proof is above the signed tip: ask again");
        }
        std::vector<pp::ledger::Ledger::ChainNode> blocks;
        for (uint64_t id = tip.height + 1; id-- > blockId;) {
          auto block = client.fetchBlock(id);
          if (!block) {
            return pp::Error("block " + std::to_string(id) + ": " + block.error().message);
          }
          blocks.push_back(std::move(block.value()));
        }
        auto authority = client.fetchAuthorityProof(tip.height);
        if (!authority) {
          return pp::Error("authority proof: " + authority.error().message);
        }
        auto trail = pp::ledger::verify::authorityAt(genesis.value(), pinned, authority.value(), tip.height,
                                                     blocks.front().block.epoch);
        if (!trail) {
          return pp::Error(trail.error().message);
        }
        if (auto ok = trail.value().verifyTip(tip); !ok) {
          return pp::Error("signed tip: " + ok.error().message);
        }
        if (auto ok = pp::ledger::verify::checkBlocksUnderTip(tip, blocks); !ok) {
          return pp::Error(ok.error().message);
        }
        return blocks.back().block;
      };
      // Account `id` proven: its JSON fields, or why not.
      auto provenAccount = [&](uint64_t id) -> pp::Roe<std::string> {
        auto proof = client.fetchAccountProof(id);
        if (!proof) {
          return pp::Error("account proof: " + proof.error().message);
        }
        auto block = checkedBlock(proof.value().blockId);
        if (!block) {
          return block.error();
        }
        auto proven = pp::ledger::verify::checkAccountProof(block.value(), proof.value(), id);
        if (!proven) {
          return pp::Error(proven.error().message);
        }
        std::string out = "  \"account\": " + std::to_string(id) +
                          ",\n  \"block\": " + std::to_string(proven.value().blockId) +
                          ",\n  \"exists\": " + (proven.value().wallet ? "true" : "false");
        if (proven.value().wallet) {
          out += ",\n  \"wallet\": " + pp::common::io::metaToJsonString(proven.value().wallet->ltsToMeta(), 2);
        }
        return out;
      };
      if (verified_cmd->parsed()) {
        auto account = provenAccount(verifiedId);
        if (!account) {
          return fail(account.error().message);
        }
        std::cout << "{\n  \"verified\": true,\n" << account.value() << "\n}\n";
        return 0;
      }
      auto name = pp::ledger::chain_domain::normalize(verifiedDomain);
      if (!name) {
        return fail("not a domain: 1 to 7 letters A-Z");
      }
      auto proof = client.fetchDomainProof(*name);
      if (!proof) {
        return fail("domain proof: " + proof.error().message);
      }
      auto block = checkedBlock(proof.value().blockId);
      if (!block) {
        return fail(block.error().message);
      }
      auto proven = pp::ledger::verify::checkDomainProof(block.value(), proof.value(), *name);
      if (!proven) {
        return fail(proven.error().message);
      }
      std::cout << "{\n  \"verified\": true,\n  \"domain\": \"" << *name
                << "\",\n  \"domainBlock\": " << proven.value().blockId
                << ",\n  \"bound\": " << (proven.value().accountId ? "true" : "false");
      if (proven.value().accountId) {
        std::cout << ",\n";
        auto account = provenAccount(*proven.value().accountId);
        if (!account) {
          return fail(account.error().message);
        }
        std::cout << account.value();
      }
      std::cout << "\n}\n";
      return 0;
    }();
  } else if (domain_cmd->parsed()) {
    auto name = pp::ledger::chain_domain::normalize(domainName);
    if (!name) {
      std::cerr << "Error: not a domain: 1 to 7 letters A-Z\n";
      return 1;
    }
    auto proof = client.fetchDomainProof(*name);
    if (!proof) {
      std::cerr << "Error: " << proof.error().message << "\n";
      return 1;
    }
    const auto& p = proof.value();
    std::cout << "{\n  \"domain\": \"" << p.domain << "\",\n  \"block\": " << p.blockId
              << ",\n  \"bound\": " << (p.present ? "true" : "false");
    if (p.present) {
      std::cout << ",\n  \"account\": " << p.accountId;
    }
    std::cout << "\n}\n";
  } else if (account_cmd->parsed()) {
    auto result = client.fetchUserAccount(accountId);
    if (result) {
      std::cout << pp::common::io::metaToJsonString(result.value().ltsToMeta(), 2) << "\n";
    } else {
      std::cerr << "Error: " << result.error().message << "\n";
      exitCode = 1;
    }
  }
  // Handle transactions-by-wallet command (beacon/relay/miner)
  else if (txs_cmd->parsed()) {
    pp::ledger::Client::TxGetByWalletRequest req;
    req.walletId = txs_walletId;
    req.beforeBlockId = txs_beforeBlockId;
    auto result = client.fetchTransactionsByWallet(req);
    if (result) {
      std::cout << pp::common::io::metaToJsonString(result.value().ltsToMeta(), 2) << "\n";
    } else {
      std::cerr << "Error: " << result.error().message << "\n";
      exitCode = 1;
    }
  }
  // Transfers to an account in final blocks, or up to the tip, one page, and from it with --also-from
  // (projects/account-watch AW001, AW004, AW005)
  else if (transfers_to_cmd->parsed()) {
    pp::ledger::Client::TransfersToRequest req;
    req.accountId = transfersToAccount;
    req.fromHeight = transfersToFrom;
    req.throughTip = transfersToThroughTip;
    req.alsoFrom = transfersToAlsoFrom;
    req.afterHash = transfersToAfter.empty() ? "" : pp::ledger::utl::hexDecode(transfersToAfter);
    auto result = !transfersToAfter.empty() && req.afterHash.size() != 32
                      ? pp::ledger::Client::Roe<pp::ledger::Client::TransfersToResponse>(pp::ledger::Client::Error(
                            pp::ledger::Client::E_REQUEST_FAILED, "--after is the hex of a 32-byte block hash"))
                      : client.fetchTransfersTo(req);
    if (result) {
      std::cout << pp::common::io::metaToJsonString(result.value().ltsToMeta(), 2) << "\n";
    } else {
      std::cerr << "Error: " << result.error().message << "\n";
      exitCode = 1;
    }
  }
  // Producer statistics over a block range, page by page (beacon/relay/miner)
  else if (producers_cmd->parsed()) {
    exitCode = [&]() -> int {
      uint64_t to = producersTo;
      if (to == 0) {
        auto state = client.fetchBeaconState();
        if (!state) {
          std::cerr << "Error: reading the tip: " << state.error().message << "\n";
          return 1;
        }
        to = state.value().nextBlockId;
      }
      std::map<uint64_t, pp::ledger::Client::ProducerStats> byAccount;
      pp::ledger::Client::ProducerStatsResponse total;
      uint64_t next = producersFrom;
      while (next < to) {
        auto page = client.fetchProducerStats({next, to});
        if (!page) {
          std::cerr << "Error: " << page.error().message << "\n";
          return 1;
        }
        const auto& p = page.value();
        if (p.blocks > 0 && total.blocks == 0) {
          total.firstSlot = p.firstSlot;
        }
        if (p.blocks > 0) {
          total.lastSlot = p.lastSlot;
        }
        total.blocks += p.blocks;
        total.fees += p.fees;
        for (const auto& s : p.producers) {
          auto& sum = byAccount[s.accountId];
          sum.accountId = s.accountId;
          sum.blocks += s.blocks;
          sum.fees += s.fees;
          sum.missesCharged += s.missesCharged;
        }
        if (p.nextBlockId <= next) {
          break; // the node's tip: nothing more
        }
        next = p.nextBlockId;
      }
      std::cout << "{\n  \"fromBlockId\": " << producersFrom << ",\n  \"toBlockId\": " << next
                << ",\n  \"blocks\": " << total.blocks << ",\n  \"fees\": " << total.fees
                << ",\n  \"firstSlot\": " << total.firstSlot << ",\n  \"lastSlot\": " << total.lastSlot
                << ",\n  \"producers\": [";
      bool firstEntry = true;
      for (const auto& [id, s] : byAccount) {
        std::cout << (firstEntry ? "\n" : ",\n") << "    {\"account\": " << id << ", \"blocks\": " << s.blocks
                  << ", \"fees\": " << s.fees << ", \"missesCharged\": " << s.missesCharged << "}";
        firstEntry = false;
      }
      std::cout << (firstEntry ? "]" : "\n  ]") << "\n}\n";
      return 0;
    }();
  }
  // Handle transaction-by-index command (beacon/relay/miner)
  else if (tx_cmd->parsed()) {
    pp::ledger::Client::TxGetByIndexRequest req;
    req.txIndex = tx_index;
    auto result = client.fetchTransactionByIndex(req);
    if (result) {
      std::cout << pp::common::io::metaToJsonString(result.value().ltsToMeta(), 2) << "\n";
    } else {
      std::cerr << "Error: " << result.error().message << "\n";
      exitCode = 1;
    }
  }
  // Handle add-tx command (relay / beacon: transactions go up the tree)
  else if (add_tx_cmd->parsed()) {
    if (!connectToBeacon) {
      std::cerr << "Error: add-tx submits to a relay or the beacon: use -b/--beacon.\n";
      exitCode = 1;
    } else {
      exitCode = runAddTx(client, fromWalletId, toWalletId, amount, fee, key, addTxIdempotentId);
    }
  }
  // Handle miner-register / miner-revoke (relay / beacon)
  else if (miner_register_cmd->parsed() || miner_revoke_cmd->parsed()) {
    if (!connectToBeacon) {
      std::cerr << "Error: miner-register / miner-revoke submit to a relay or the beacon: use -b/--beacon.\n";
      exitCode = 1;
    } else {
      exitCode = runMinerTx(
          client,
          miner_register_cmd->parsed() ? pp::ledger::Ledger::T_MINER_REGISTER : pp::ledger::Ledger::T_MINER_REVOKE,
          minerWalletId, minerFee, minerKey);
    }
  }
  // Handle miner-producer-key (relay / beacon)
  else if (miner_producer_key_cmd->parsed()) {
    if (!connectToBeacon) {
      std::cerr << "Error: miner-producer-key submits to a relay or the beacon: use -b/--beacon.\n";
      exitCode = 1;
    } else if (!minerProducerKeyClear && minerProducerKey.empty()) {
      std::cerr << "Error: miner-producer-key: give --producer-key or --clear.\n";
      exitCode = 1;
    } else {
      exitCode =
          runMinerProducerKey(client, minerWalletId, minerProducerKey, minerProducerKeyClear, minerFee, minerKey);
    }
  }
  // Handle add-account command (relay / beacon)
  else if (add_account_cmd->parsed()) {
    if (!connectToBeacon) {
      std::cerr << "Error: add-account submits to a relay or the beacon: use -b/--beacon.\n";
      exitCode = 1;
    } else {
      uint64_t add_acc_to_resolved = add_acc_to;
      if (add_acc_to_resolved == 0)
        add_acc_to_resolved = randomAccountId();
      exitCode = runAddAccount(client, add_acc_from, add_acc_to_resolved, add_acc_amount, add_acc_fee, add_acc_pubkey,
                               add_acc_meta, add_acc_min_sig, add_account_key, add_acc_to == 0);
    }
  }
  // Handle submit-tx command (relay / beacon)
  else if (submit_tx_cmd->parsed()) {
    if (!connectToBeacon) {
      std::cerr << "Error: submit-tx submits to a relay or the beacon: use -b/--beacon.\n";
      exitCode = 1;
    } else {
      exitCode = runSubmitTx(client, submit_tx_file);
    }
  }
  // Handle add-equivocation (any role: each keeps it and passes it up)
  else if (add_equiv_cmd->parsed()) {
    exitCode = runAddEquivocation(client, add_equiv_file);
  }

  return exitCode;
}
