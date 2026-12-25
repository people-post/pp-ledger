#include "ledger/network/amp/AmpIdentity.h"

#include "amp/link/AdpMultiaddr.h"
#include "amp/link/PeerId.h"
#include "common/io/Json.h"
#include "crypto/MlDsa.h"
#include "crypto/PeerId.h"
#include "crypto/Secret.h"
#include "ledger/common/Utilities.h"

#include <mldsa_native.h>

#include <array>
#include <optional>
#include <span>
#include <sstream>

namespace pp::ledger {
namespace network {
namespace {

/** The ML-DSA-65 public key of `private_key`; nothing unless it is an ML-DSA-65 private key. */
std::optional<pp::amp::ByteVector> PublicKeyOf(const std::string& private_key) {
  if (private_key.size() != utl::kMlDsaPrivateKeyBytes) {
    return std::nullopt;
  }
  pp::amp::ByteVector public_key(utl::kMlDsaPublicKeyBytes);
  if (mldsa_pk_from_sk(public_key.data(), reinterpret_cast<const uint8_t*>(private_key.data())) != 0) {
    return std::nullopt;
  }
  return public_key;
}

} // namespace

pp::amp::PeerLinkConfig DefaultLedgerLinkConfig() {
  pp::amp::PeerLinkConfig config;
  config.peer_id_from_identity = pp::amp::PeerIdFromIdentityKey;
  return config;
}

pp::amp::PeerLinkBudgets ServingNodeLinkBudgets() {
  pp::amp::PeerLinkBudgets budgets;
  budgets.pre_session.per_source = 256;
  budgets.pre_session.max_sources = 16384;
  budgets.pre_session.window_ms = 1000;
  budgets.pre_session.per_association = 256;
  budgets.opens.per_window = 2048;
  budgets.opens.window_ms = 1000;
  budgets.min_rekey_interval = std::chrono::seconds(10);
  return budgets;
}

pp::Roe<LedgerAmpConfig> LedgerAmpConfigFromPrivateKey(const std::string& private_key_raw, uint16_t udp_port) {
  auto public_key = PublicKeyOf(private_key_raw);
  if (!public_key) {
    return pp::Error("failed to derive ML-DSA public key from secret key");
  }
  auto peer_id = pp::crypto::PeerIdFromMlDsaPublicKey(*public_key);
  if (!peer_id) {
    return peer_id.error();
  }
  // Amp signs with a signer that holds its own copy of the key, wiped when the last copy of the identity goes; the
  // caller's bytes stay the caller's.
  const auto* bytes = reinterpret_cast<const uint8_t*>(private_key_raw.data());
  auto identity = pp::amp::MshIdentity::FromSecretKey(
      pp::crypto::SecretBytes::CopyOf(std::span<const uint8_t>(bytes, private_key_raw.size())), std::move(*public_key));
  if (!identity) {
    return identity.error();
  }

  LedgerAmpConfig config;
  config.identity = std::move(identity.value());
  config.local_peer_id = std::move(*peer_id);
  config.link_config = DefaultLedgerLinkConfig();
  config.udp_port = udp_port;
  return config;
}

pp::Roe<std::string> PublicKeyFromPrivateKey(const std::string& private_key_raw) {
  auto public_key = PublicKeyOf(private_key_raw);
  if (!public_key) {
    return pp::Error("not an ML-DSA-65 private key");
  }
  return std::string(public_key->begin(), public_key->end());
}

pp::Roe<std::string> ParseBeaconMultiaddrString(const std::string& value) {
  if (value.empty()) {
    return pp::Error("beacon multiaddr cannot be empty");
  }
  if (value.front() == '/') {
    auto parsed = pp::amp::ParseAdpMultiaddr(value);
    if (!parsed) {
      return parsed.error();
    }
    return value;
  }
  return pp::Error("beacon entry must be an ADP multiaddr string");
}

} // namespace network
} // namespace pp::ledger
