#include "ClientCards.h"

#include "ledger/chain/Types.h"
#include "ledger/common/BinaryPack.hpp"
#include "ledger/common/Utilities.h"
#include "ledger/operation/Operation.h"

#include "core/crypto/TypedBlob.h"
#include "core/people/card/Card.h"
#include "core/people/card/SharedFile.h"

#include <limits>
#include <sstream>
#include <variant>

namespace pp::ledger::cards {

namespace {

pp::core::ByteVector bytesOf(const std::string& s) {
  return pp::core::ByteVector(s.begin(), s.end());
}

std::string textOf(const pp::core::ByteVector& bytes) {
  return std::string(bytes.begin(), bytes.end());
}

/** A typed key's fingerprint, or why it has none. */
std::string fingerprintOf(const pp::core::ByteVector& typedKey) {
  auto fingerprint = pp::core::TypedKeyFingerprint(typedKey);
  return fingerprint ? fingerprint.value() : "(" + fingerprint.error().message + ")";
}

std::string describeEntry(const pp::core::CardEntry& entry) {
  if (const auto* key = std::get_if<pp::core::CardLedgerKey>(&entry)) {
    return "ledger key, role " + key->role + ", fingerprint " + fingerprintOf(key->public_key) +
           (key->SignedByHolder() ? ", signed by its key" : ", NOT signed by its holder (an earlier key card)");
  }
  if (const auto* host = std::get_if<pp::core::CardRelayHost>(&entry)) {
    std::string bindings;
    for (const auto& binding : host->bindings) {
      bindings += (bindings.empty() ? "" : ", ") + binding;
    }
    return "relay host " + host->peer_id + " (" + bindings + "), signing key fingerprint " +
           fingerprintOf(host->signing_key) +
           (host->SignedByHolder() ? ", signed by it" : ", NOT signed by its host (an earlier request file)");
  }
  if (const auto* account = std::get_if<pp::core::CardLedgerAccount>(&entry)) {
    return "ledger account " + std::to_string(account->account) + " on " + account->network_id;
  }
  if (const auto* messaging = std::get_if<pp::core::CardMessaging>(&entry)) {
    auto fingerprint = pp::core::AccountIdFingerprint(messaging->account_id);
    return "messaging " + messaging->account_id + ", fingerprint " +
           (fingerprint ? fingerprint.value() : std::string("?")) + ", " + std::to_string(messaging->reach.size()) +
           " reach hint(s)";
  }
  const auto& other = std::get<pp::core::CardOtherEntry>(entry);
  return pp::core::CardEntryType(entry) + ": skipped, " + other.why;
}

} // namespace

bool isRole(const std::string& role) {
  return pp::core::IsKnownCardLedgerKeyRole(role);
}

pp::Roe<std::string> keyCardJson(const std::string& name, const std::string& role, const std::string& privateKey,
                                 const std::string& publicKey, int64_t nowMs) {
  if (!pp::core::IsCardName(name)) {
    return pp::Error("A card's name is 1 to 64 characters, with no line break");
  }
  if (!isRole(role)) {
    return pp::Error("No key role " + role +
                     " (admin, recovery, reserve, registrar, fee, recycle, beacon, miner, "
                     "producer, owner, operator)");
  }
  auto typed = pp::core::TypedSigningPublicKey(bytesOf(publicKey));
  if (!typed) {
    return typed.error();
  }
  pp::core::CardLedgerKey key;
  key.role = role;
  key.public_key = std::move(typed.value());
  key.issued_at = nowMs;
  const auto sign = [&privateKey](const pp::core::ByteVector& bytes) -> pp::Roe<pp::core::ByteVector> {
    auto signature = utl::mlDsaSign(privateKey, textOf(bytes));
    if (!signature) {
      return signature.error();
    }
    return bytesOf(signature.value());
  };
  auto signedKey = pp::core::SignCardLedgerKey(name, std::move(key), sign);
  if (!signedKey) {
    return signedKey.error();
  }
  // CardFileJson checks the signature is over the name, so a private key that is not the public key's pair is
  // refused here rather than written for every reader to drop.
  return pp::core::CardFileJson(pp::core::Card{.name = name, .entries = {std::move(signedKey.value())}});
}

pp::Roe<std::string> describeCardFile(const std::string& text, int64_t nowMs) {
  auto read = pp::core::ReadCardFile(text, nowMs);
  if (!read) {
    return read.error();
  }
  std::ostringstream out;
  out << "Card: " << (read.value().card.name.empty() ? "(no name: an earlier file)" : read.value().card.name) << "\n";
  for (const auto& entry : read.value().card.entries) {
    out << "  " << describeEntry(entry) << "\n";
  }
  if (!read.value().dropped.empty()) {
    out << "Dropped: " << pp::core::DescribeCardDropped(read.value().dropped) << "\n";
  }
  out << "Compare each fingerprint with its holder (by phone or in person) before using the key.\n";
  return out.str();
}

pp::Roe<std::string> beaconCertificateFile(const Ledger::Record& record) {
  if (record.type != Ledger::T_BEACON_CERT) {
    return pp::Error("not a beacon certificate (T_BEACON_CERT) record");
  }
  if (record.signatures.empty()) {
    return pp::Error("the beacon certificate holds no signature: sign it with the admin keys first (sign-tx)");
  }
  auto tx = utl::binaryUnpack<Ledger::TxBeaconCert>(record.data);
  BeaconCertificate certificate;
  if (!tx || !certificate.ltsFromString(tx.value().meta)) {
    return pp::Error("the beacon certificate does not read");
  }
  pp::core::CertificateFile file{.kind = pp::core::kCertificateKindBeacon,
                                 .note = "beacon certificate, network " + certificate.networkId + ", generation " +
                                         std::to_string(certificate.generation) + ", key " +
                                         operation::fingerprint(certificate.publicKey) + ", " +
                                         std::to_string(record.signatures.size()) + " signature(s)",
                                 .certificate = bytesOf(utl::binaryPack(record))};
  return pp::core::CertificateFileJson(file);
}

std::optional<pp::Roe<Ledger::Record>> beaconCertificateFromFile(const std::string& text) {
  auto envelope = pp::core::ReadSharedFile(text, std::numeric_limits<size_t>::max());
  if (!envelope || envelope.value().format != pp::core::kCertificateFileFormat) {
    return std::nullopt;
  }
  auto file = pp::core::ReadCertificateFile(text);
  if (!file) {
    return pp::Roe<Ledger::Record>(file.error());
  }
  if (file.value().kind != pp::core::kCertificateKindBeacon) {
    return pp::Roe<Ledger::Record>(
        pp::Error("a " + file.value().kind + " file: only a beacon-certificate is submitted"));
  }
  auto record = utl::binaryUnpack<Ledger::Record>(textOf(file.value().certificate));
  if (!record || record.value().type != Ledger::T_BEACON_CERT) {
    return pp::Roe<Ledger::Record>(pp::Error("the certificate file holds no beacon certificate record"));
  }
  return pp::Roe<Ledger::Record>(std::move(record.value()));
}

pp::Roe<void> checkSharedFile(const std::string& text) {
  // FILES.md bounds a card and a certificate file (their readers check it), not an operation: no bound here.
  auto envelope = pp::core::ReadSharedFile(text, std::numeric_limits<size_t>::max());
  if (!envelope) {
    return envelope.error();
  }
  return {};
}

} // namespace pp::ledger::cards
