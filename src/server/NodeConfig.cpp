#include "server/NodeConfig.h"
#include "ledger/network/amp/AmpIdentity.h"
#include "common/Logger.h"

#include <algorithm>
#include <chrono>
#include <string>
#include <type_traits>

namespace pp::ledger {

using pp::common::Array;
using pp::common::asString;
using pp::common::Object;
using pp::common::Value;

namespace {

constexpr uint64_t kMaxBudget = 1u << 30;
constexpr uint64_t kMaxRekeyIntervalMs = 3600 * 1000;

/** `ampBudgets` over `budgets`: each key present replaces its value. */
pp::Roe<void> readAmpBudgets(const Object& jd, pp::amp::PeerLinkBudgets& budgets) {
  if (!jd.contains("ampBudgets")) {
    return {};
  }
  const Object* json = jd.getObject("ampBudgets");
  if (!json) {
    return pp::Error("Field 'ampBudgets' must be an object");
  }
  auto read = [json](const char* key, const uint64_t max, auto& out) -> pp::Roe<void> {
    if (!json->contains(key)) {
      return {};
    }
    auto value = json->getNonNegInt(key);
    if (!value || *value > max) {
      return pp::Error(std::string("Field 'ampBudgets.") + key + "' must be between 0 and " + std::to_string(max));
    }
    out = static_cast<std::remove_reference_t<decltype(out)>>(*value);
    return {};
  };
  uint64_t rekeyMs = static_cast<uint64_t>(budgets.min_rekey_interval.count());
  for (auto result : {read("perSource", kMaxBudget, budgets.pre_session.per_source),
                      read("maxSources", kMaxBudget, budgets.pre_session.max_sources),
                      read("perAssociation", kMaxBudget, budgets.pre_session.per_association),
                      read("opens", kMaxBudget, budgets.opens.per_window),
                      read("minRekeyIntervalMs", kMaxRekeyIntervalMs, rekeyMs)}) {
    if (!result) {
      return result;
    }
  }
  budgets.min_rekey_interval = std::chrono::milliseconds(rekeyMs);
  if (budgets.pre_session.per_source > 0 && budgets.pre_session.max_sources == 0) {
    return pp::Error("Field 'ampBudgets.maxSources' must be at least 1 while 'perSource' is on");
  }
  return {};
}

} // namespace

NodeConfig::NodeConfig(uint16_t defaultPort) : port(defaultPort), ampBudgets(network::ServingNodeLinkBudgets()) {}

pp::Roe<void> NodeConfig::fromJson(const Object& jd) {
  if (jd.contains("port")) {
    auto value = jd.getNonNegInt("port");
    if (!value || *value == 0 || *value > 65535) {
      return pp::Error("Field 'port' must be between 1 and 65535");
    }
    port = static_cast<uint16_t>(*value);
  }
  auto allowed = parseAllowedPeers(jd);
  if (!allowed) {
    return allowed.error();
  }
  allowedPeers = std::move(allowed.value());
  if (jd.contains("whitelist")) {
    // The TCP transport's IP list: nothing reads it, so a config that kept it would filter no one without saying so.
    pp::logging::getLogger("NodeConfig").warning
        << "Config field 'whitelist' is no longer read (an IP list from the TCP transport): list the PeerIds to serve "
           "in 'allowedPeers' (or PP_LEDGER_ALLOWED_PEERS); without it this node serves any peer";
  }
  if (jd.contains("maxLinks")) {
    auto value = jd.getNonNegInt("maxLinks");
    if (!value || *value == 0 || *value > 65535) {
      return pp::Error("Field 'maxLinks' must be between 1 and 65535");
    }
    maxLinks = static_cast<uint32_t>(*value);
  }
  if (jd.contains("handshakeBacklog")) {
    auto value = jd.getNonNegInt("handshakeBacklog");
    if (!value || *value == 0 || *value > 65535) {
      return pp::Error("Field 'handshakeBacklog' must be between 1 and 65535");
    }
    handshakeBacklog = static_cast<uint32_t>(*value);
  }
  if (jd.contains("udpBufferBytes")) {
    auto value = jd.getNonNegInt("udpBufferBytes");
    if (!value || *value > kMaxUdpBufferBytes) {
      return pp::Error("Field 'udpBufferBytes' must be between 0 and " + std::to_string(kMaxUdpBufferBytes));
    }
    udpBufferBytes = static_cast<uint32_t>(*value);
  }
  if (handshakeBacklog > maxLinks) {
    return pp::Error("Field 'handshakeBacklog' may not exceed 'maxLinks'");
  }
  return readAmpBudgets(jd, ampBudgets);
}

void NodeConfig::toJson(Object& j) const {
  j.setJsonUInt("port", port);
  if (allowedPeers) {
    std::vector<Value> peers(allowedPeers->begin(), allowedPeers->end());
    j.set("allowedPeers", Object::array(std::move(peers)));
  }
  if (maxLinks != kDefaultMaxLinks) {
    j.setJsonUInt("maxLinks", maxLinks);
  }
  if (handshakeBacklog != kDefaultHandshakeBacklog) {
    j.setJsonUInt("handshakeBacklog", handshakeBacklog);
  }
  if (udpBufferBytes != kDefaultUdpBufferBytes) {
    j.setJsonUInt("udpBufferBytes", udpBufferBytes);
  }
  // Only the budgets that differ from the serving node's.
  const auto serving = network::ServingNodeLinkBudgets();
  Object budgets;
  auto put = [&budgets](const char* key, const uint64_t value, const uint64_t standard) {
    if (value != standard) {
      budgets.setJsonUInt(key, value);
    }
  };
  put("perSource", ampBudgets.pre_session.per_source, serving.pre_session.per_source);
  put("maxSources", ampBudgets.pre_session.max_sources, serving.pre_session.max_sources);
  put("perAssociation", ampBudgets.pre_session.per_association, serving.pre_session.per_association);
  put("opens", ampBudgets.opens.per_window, serving.opens.per_window);
  put("minRekeyIntervalMs", static_cast<uint64_t>(ampBudgets.min_rekey_interval.count()),
      static_cast<uint64_t>(serving.min_rekey_interval.count()));
  if (!budgets.empty()) {
    j.set("ampBudgets", budgets);
  }
}

pp::Roe<std::optional<std::set<std::string>>> NodeConfig::parseAllowedPeers(const Object& jd) {
  if (!jd.contains("allowedPeers")) {
    return std::optional<std::set<std::string>>{};
  }
  const Array* list = jd.getArray("allowedPeers");
  if (!list) {
    return pp::Error("Field 'allowedPeers' must be an array of peer ids");
  }
  std::set<std::string> peers;
  for (const auto& value : list->elements) {
    auto id = asString(value);
    if (!id || id->empty()) {
      return pp::Error("Field 'allowedPeers' entries must be peer id strings");
    }
    peers.insert(*id);
  }
  return std::optional<std::set<std::string>>(std::move(peers));
}

pp::Roe<void> FollowerConfig::fromJson(const Object& jd) {
  if (auto common = NodeConfig::fromJson(jd); !common) {
    return common;
  }
  upstreams.clear();
  auto add = [this](const std::string& value, const std::string& field) -> pp::Roe<void> {
    auto multiaddr = network::ParseBeaconMultiaddrString(value);
    if (!multiaddr) {
      return pp::Error("Field '" + field + "': " + multiaddr.error().message);
    }
    if (std::find(upstreams.begin(), upstreams.end(), *multiaddr) == upstreams.end()) {
      upstreams.push_back(std::move(*multiaddr));
    }
    return {};
  };
  if (jd.contains("beacon")) {
    auto value = jd.getString("beacon");
    if (!value) {
      return pp::Error("Field 'beacon' must be an upstream multiaddr string");
    }
    if (auto added = add(*value, "beacon"); !added) {
      return added;
    }
  }
  if (jd.contains("beacons")) {
    const Array* list = jd.getArray("beacons");
    if (!list) {
      return pp::Error("Field 'beacons' must be an array of upstream multiaddrs");
    }
    for (size_t i = 0; i < list->elements.size(); ++i) {
      const std::string field = "beacons[" + std::to_string(i) + "]";
      auto value = asString(list->elements[i]);
      if (!value) {
        return pp::Error(field + " must be an upstream multiaddr string");
      }
      if (auto added = add(*value, field); !added) {
        return added;
      }
    }
  }
  if (upstreams.empty()) {
    return pp::Error("Field 'beacon' (or 'beacons'), the upstream multiaddr, is required");
  }
  anchor = {};
  if (const Object* anchorJson = jd.getObject("networkAnchor")) {
    auto parsed = NetworkAnchor::fromJson(*anchorJson);
    if (!parsed) {
      return parsed.error();
    }
    anchor = parsed.value();
  }
  return {};
}

void FollowerConfig::toJson(Object& j, const std::string& placeholder) const {
  NodeConfig::toJson(j);
  std::vector<Value> values(upstreams.begin(), upstreams.end());
  if (values.empty()) {
    values.push_back(placeholder);
  }
  j.set("beacons", Object::array(std::move(values)));
}

std::vector<env_config::Field> FollowerConfig::envFields() {
  std::vector<env_config::Field> fields{{"PP_LEDGER_UPSTREAMS", "beacons", env_config::Kind::List, "", false}};
  for (auto& field : env_config::anchorFields()) {
    fields.push_back(std::move(field));
  }
  return fields;
}

} // namespace pp::ledger
