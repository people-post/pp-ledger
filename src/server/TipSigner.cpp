#include "server/TipSigner.h"
#include "server/NodeFile.h"

#include <algorithm>

namespace pp::ledger {

TipSigner::TipSigner(std::string path, std::vector<utl::MlDsaKeyPair> keys, std::string finalPath)
    : path_(std::move(path)), keys_(std::move(keys)), finalPath_(std::move(finalPath)) {
  redirectLogger("TipSigner");
}

TipSigner::Roe<void> TipSigner::load() {
  latest_.reset();
  latestFinal_.reset();
  auto read = node_file::readIfExists(path_);
  if (!read) {
    return Error(E_IO, read.error().message);
  }
  if (!read.value()) {
    return {};
  }
  const std::string bytes = *read.value();
  Client::SignedTip tip;
  if (!tip.ltsFromString(bytes)) {
    return Error(E_IO, path_ + " is not a signed tip");
  }
  latest_ = std::move(tip);
  if (finalPath_.empty()) {
    return {};
  }
  auto statement = node_file::readIfExists(finalPath_);
  if (!statement) {
    return Error(E_IO, statement.error().message);
  }
  Client::SignedFinal held;
  // One for an older tip (a crash between the two writes, or a tip dropped by a rewind) is not this tip's.
  if (statement.value() && held.ltsFromString(*statement.value()) && held.names(*latest_)) {
    latestFinal_ = std::move(held);
  }
  return {};
}

bool TipSigner::holdsKey(const std::string& publicKey) const {
  return std::any_of(keys_.begin(), keys_.end(), [&](const auto& key) { return key.publicKey == publicKey; });
}

TipSigner::Roe<void> TipSigner::sign(const BeaconCertificate& cert, uint64_t height, const std::string& blockHash) {
  if (latest_ && height <= latest_->height) {
    if (height == latest_->height && blockHash == latest_->blockHash) {
      return {};
    }
    return Error(E_CONFLICT, "Refusing to sign block " + std::to_string(height) +
                                 ": the beacon already signed a different block at or above it (height " +
                                 std::to_string(latest_->height) + ")");
  }
  auto key = certifiedKey(cert);
  if (!key) {
    return key.error();
  }
  Client::SignedTip tip;
  tip.networkId = cert.networkId;
  tip.generation = cert.generation;
  tip.height = height;
  tip.blockHash = blockHash;
  auto signature = utl::mlDsaSign(key.value()->privateKey, tip.signingMessage());
  if (!signature) {
    return Error(E_IO, "Failed to sign tip: " + signature.error().message);
  }
  tip.signature = signature.value();
  if (auto stored = persist(tip); !stored) {
    return stored.error();
  }
  latest_ = std::move(tip);
  return {};
}

TipSigner::Roe<void> TipSigner::signFinal(const BeaconCertificate& cert, Client::SignedFinal statement) {
  if (finalPath_.empty()) {
    return Error(E_IO, "No file for the final block's statement");
  }
  if (!latest_ || !statement.names(*latest_)) {
    return Error(E_CONFLICT, "The statement does not name the latest signed tip");
  }
  if (latestFinal_ && latestFinal_->names(*latest_)) {
    if (latestFinal_->sameNaming(statement)) {
      return {};
    }
    return Error(E_CONFLICT, "Refusing to sign a second final block for the tip at block " +
                                 std::to_string(latest_->height) + ": block " +
                                 std::to_string(latestFinal_->finalHeight) + " is signed for it");
  }
  auto key = certifiedKey(cert);
  if (!key) {
    return key.error();
  }
  statement.signature.clear();
  auto signature = utl::mlDsaSign(key.value()->privateKey, statement.signingMessage());
  if (!signature) {
    return Error(E_IO, "Failed to sign the final block: " + signature.error().message);
  }
  statement.signature = signature.value();
  if (auto written = node_file::replace(finalPath_, statement.ltsToString()); !written) {
    return Error(E_IO, written.error().message);
  }
  latestFinal_ = std::move(statement);
  return {};
}

TipSigner::Roe<std::string> TipSigner::signMessage(const BeaconCertificate& cert, const std::string& message) const {
  auto key = certifiedKey(cert);
  if (!key) {
    return key.error();
  }
  auto signature = utl::mlDsaSign(key.value()->privateKey, message);
  if (!signature) {
    return Error(E_IO, "Failed to sign: " + signature.error().message);
  }
  return signature.value();
}

TipSigner::Roe<const utl::MlDsaKeyPair*> TipSigner::certifiedKey(const BeaconCertificate& cert) const {
  const auto key =
      std::find_if(keys_.begin(), keys_.end(), [&](const auto& held) { return held.publicKey == cert.publicKey; });
  if (key == keys_.end()) {
    return Error(E_NOT_CERTIFIED,
                 "Beacon generation " + std::to_string(cert.generation) + " certifies a key this beacon does not hold");
  }
  return &*key;
}

TipSigner::Roe<void> TipSigner::persist(const Client::SignedTip& tip) const {
  // A crash leaves the old tip or the new one, never half of one.
  if (auto written = node_file::replace(path_, tip.ltsToString()); !written) {
    return Error(E_IO, written.error().message);
  }
  return {};
}

} // namespace pp::ledger
