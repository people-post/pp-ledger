#include "ledger/client/NetworkCard.h"

#include "ledger/common/Utilities.h"
#include "common/io/Json.h"

#include <utility>

namespace pp::ledger {

using pp::common::Object;
using pp::common::Value;

Object NetworkCard::toObject() const {
  Object o;
  o.set("format", std::string(FORMAT));
  o.setJsonUInt("version", VERSION);
  o.set("networkId", networkId);
  o.set("genesisHash", utl::hexEncode(genesisHash));
  std::vector<Value> addresses;
  for (const auto& node : nodes) {
    addresses.emplace_back(node);
  }
  o.set("nodes", Object::array(std::move(addresses)));
  o.set("notes", notes);
  return o;
}

NetworkCard::Roe<NetworkCard> NetworkCard::fromObject(const Object& o) {
  if (o.getString("format").value_or("") != FORMAT) {
    return Error(E_FORMAT, "Not a network card");
  }
  if (o.getNonNegInt("version").value_or(0) != VERSION) {
    return Error(E_VERSION, "A network card of another version");
  }
  NetworkCard card;
  card.networkId = o.getString("networkId").value_or("");
  std::string hex = o.getString("genesisHash").value_or("");
  if (hex.rfind("0x", 0) == 0) {
    hex = hex.substr(2);
  }
  card.genesisHash = utl::hexDecode(hex);
  if (card.networkId.empty() || card.genesisHash.size() != 32) {
    return Error(E_FIELD, "The network card names no network, or no 32-byte genesis hash");
  }
  if (const auto* addresses = o.getArray("nodes")) {
    for (const auto& value : addresses->elements) {
      auto node = pp::common::asString(value);
      if (!node || node->empty() || node->front() != '/') {
        return Error(E_FIELD, "The network card has a node address that is not one (it starts with /ip4/ or /dns4/)");
      }
      card.nodes.push_back(*node);
    }
  }
  card.notes = o.getString("notes").value_or("");
  return card;
}

std::string NetworkCard::toJson() const {
  return pp::common::io::objectToJsonString(toObject(), 2) + "\n";
}

NetworkCard::Roe<NetworkCard> NetworkCard::fromJson(const std::string& json) {
  Object root;
  if (!pp::common::io::objectFromJsonString(root, json)) {
    return Error(E_FORMAT, "Not a network card: not JSON");
  }
  return fromObject(root);
}

} // namespace pp::ledger
