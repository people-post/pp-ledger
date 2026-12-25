#pragma once

#include "ledger/network/LedgerAmpRuntime.h"
#include "amp/link/Types.h"
#include "common/ResultOrError.hpp"
#include "ledger/common/Meta.h"

#include <string>

namespace pp::ledger {
namespace network {

/**
 * Build link config with fleet-compatible PeerId derivation. Amp's own budgets (v8: on, at a
 * desktop's values): what a client process (pp-client, its load generator, pp-http) runs with. A
 * node serving clients sets ServingNodeLinkBudgets() (NodeConfig `ampBudgets`).
 */
pp::amp::PeerLinkConfig DefaultLedgerLinkConfig();

/**
 * Amp's budgets for a node that serves many peers (a standalone beacon, relay or miner): a host's
 * serving-node preset, which a hosted ledger runs under, so a standalone node and a hosted one
 * take the same from a stranger or a peer. A source's datagrams before a session 256 a second
 * (16,384 sources counted a window), an association's plain datagrams before its keys 256, a peer's
 * channel opens 2,048 a second (each ledger request opens one), a peer's rekeys at most every 10 s.
 */
pp::amp::PeerLinkBudgets ServingNodeLinkBudgets();

/**
 * A node's Amp identity and peer id from a raw ML-DSA-65 secret key (4032 bytes). The identity holds the public key and
 * a signer (amp's MshIdentity::FromSecretKey) with its own copy of the key, wiped when the last copy of the identity
 * goes; its `ml_dsa_secret_key` stays empty. The caller's bytes stay the caller's.
 */
pp::Roe<LedgerAmpConfig> LedgerAmpConfigFromPrivateKey(const std::string& private_key_raw, uint16_t udp_port);

/** The raw ML-DSA-65 public key of a raw private key (mldsa-native derives it). */
pp::Roe<std::string> PublicKeyFromPrivateKey(const std::string& private_key_raw);

/** Parse beacon entry: ADP multiaddr string or legacy {host, port, peerId}. */
pp::Roe<std::string> ParseBeaconMultiaddrString(const std::string& value);

} // namespace network
} // namespace pp::ledger
