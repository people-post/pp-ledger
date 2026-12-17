#ifndef PP_LEDGER_NETWORK_CARD_H
#define PP_LEDGER_NETWORK_CARD_H

#include "common/ResultOrError.hpp"
#include "common/Value.h"

#include <cstdint>
#include <string>
#include <vector>

namespace pp::ledger {

/**
 * A network as its operators publish it (docs/contracts/NETWORK_CARD.md): its id, block 0's hash and a few
 * nodes' addresses. What a reader pins before it reads anything from the network: every verified read goes
 * back to the genesis hash. File: UTF-8 JSON, format `pp-ledger-network-card`, version 1, the hash in hex.
 */
struct NetworkCard {
  static constexpr const char* FORMAT = "pp-ledger-network-card";
  static constexpr uint32_t VERSION = 1;

  std::string networkId;
  std::string genesisHash;        ///< raw, 32 bytes
  std::vector<std::string> nodes; ///< ADP multiaddrs (`/ip4/…`, `/dns4/…`)
  std::string notes;

  bool operator==(const NetworkCard&) const = default;

  struct Error : RoeErrorBase {
    using RoeErrorBase::RoeErrorBase;
  };
  template <typename T>
  using Roe = ResultOrError<T, Error>;

  /** Not JSON, or not a network card. */
  static constexpr int32_t E_FORMAT = 1;
  /** A network card of another version: a later reader is needed. */
  static constexpr int32_t E_VERSION = 2;
  /** A card whose fields are not what they must be (no network, a hash not 32 bytes, a node not an address). */
  static constexpr int32_t E_FIELD = 3;

  /** The card as its file holds it (indented, a trailing newline). */
  std::string toJson() const;
  static Roe<NetworkCard> fromJson(const std::string& json);
  /** The same object, for a file that keeps a card inside its own JSON. */
  pp::common::Object toObject() const;
  static Roe<NetworkCard> fromObject(const pp::common::Object& o);
};

} // namespace pp::ledger

#endif
