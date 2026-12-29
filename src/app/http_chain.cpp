#include "http_chain.h"

#include "ledger/chain/Types.h"
#include "ledger/common/BinaryPack.hpp"
#include "ledger/common/Utilities.h"
#include "common/io/Json.h"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

using pp::common::Object;
using pp::common::Value;

namespace {

// 64-bit amounts and account ids do not survive a JSON number: decimal strings.
std::string dec(uint64_t v) {
  return std::to_string(v);
}
std::string dec(int64_t v) {
  return std::to_string(v);
}

constexpr uint64_t kDefaultBlocks = 20;
constexpr uint64_t kMaxBlocks = 100;

void sendJson(httplib::Response& res, const Object& o, int status = 200) {
  auto json = pp::common::io::valueToJsonString(Value(std::make_shared<Object>(o)), -1);
  res.status = status;
  res.set_content(json ? json.value() : std::string("{\"error\":\"unprintable\"}"), "application/json");
}

void sendError(httplib::Response& res, int status, const std::string& message) {
  Object o;
  o.set("error", message);
  sendJson(res, o, status);
}

/**
 * A node call that failed: 404 only when the node answered that it holds no such account, 503 when it
 * was busy (with Retry-After when it said when), 502 when it did not answer (SERVICE_API § Routes).
 */
void sendCallError(httplib::Response& res, const pp::ledger::Client::Error& error, const std::string& prefix = "") {
  using pp::ledger::Client;
  if (error.code == Client::E_ACCOUNT_NOT_FOUND) {
    return sendError(res, 404, prefix + error.message);
  }
  if (Client::isOverloadCode(error.code)) {
    if (error.retryAfterMs > 0) {
      res.set_header("Retry-After", std::to_string((error.retryAfterMs + 999) / 1000));
    }
    return sendError(res, 503, prefix + error.message);
  }
  sendError(res, 502, prefix + error.message);
}

std::optional<uint64_t> parseU64(const std::string& s) {
  uint64_t v = 0;
  auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
  if (ec != std::errc() || end != s.data() + s.size() || s.empty()) {
    return std::nullopt;
  }
  return v;
}

std::string hex(const std::string& raw) {
  return pp::ledger::utl::hexEncode(raw);
}

/** The node's state as a service follows it. */
Object statusJson(const pp::ledger::Client::BeaconState& state) {
  Object o;
  o.set("networkId", state.networkId);
  o.set("nextBlockId", dec(state.nextBlockId));
  o.set("finalizedHeight", state.finalizedHeight ? Value(dec(*state.finalizedHeight)) : Value(pp::common::Null{}));
  o.set("finalitySeconds", dec(state.finalitySeconds));
  if (state.signedTip) {
    o.set("tipHeight", dec(state.signedTip->height));
    o.set("generation", dec(state.signedTip->generation));
  }
  // A later generation certified (a takeover under way: blocks above its cutover go) — or not.
  if (state.certificate) {
    if (auto tx = pp::ledger::utl::binaryUnpack<pp::ledger::Ledger::TxBeaconCert>(state.certificate->data)) {
      pp::ledger::BeaconCertificate cert;
      if (cert.ltsFromString(tx.value().meta)) {
        Object c;
        c.set("generation", dec(cert.generation));
        c.set("cutoverHeight", cert.hasCutover() ? Value(dec(cert.cutoverHeight)) : Value(pp::common::Null{}));
        o.set("certificate", c);
      }
    }
  }
  // The beacon key signed two blocks at one height: the node halts above it.
  if (state.equivocation) {
    Object e;
    e.set("generation", dec(state.equivocation->generation()));
    e.set("height", dec(state.equivocation->height()));
    o.set("equivocation", e);
  }
  return o;
}

/**
 * A block as what moves balances: transfers (T_DEFAULT, and the native funding of a new account,
 * T_NEW_USER) and accounts ended (T_END_USER: their balances go to the recycle account). Renewals
 * and fees move only the native token's balance by fees; other records move no balance.
 */
Object blockJson(const pp::ledger::Ledger::ChainNode& node) {
  const auto& b = node.block;
  Object o;
  o.set("height", dec(b.index));
  o.set("hash", hex(node.hash));
  o.set("previousHash", hex(b.previousHash));
  o.set("slot", dec(b.slot));
  o.set("timestamp", dec(b.timestamp));
  o.set("finalAt", dec(b.finalAt));
  std::vector<Value> transfers;
  std::vector<Value> ended;
  for (size_t i = 0; i < b.records.size(); ++i) {
    const auto& record = b.records[i];
    auto transfer = [&](const char* type, uint64_t tokenId, uint64_t from, uint64_t to, uint64_t amount, uint64_t fee) {
      Object t;
      t.set("index", dec(static_cast<uint64_t>(i)));
      t.set("type", std::string(type));
      t.set("tokenId", dec(tokenId));
      t.set("from", dec(from));
      t.set("to", dec(to));
      t.set("amount", dec(amount));
      t.set("fee", dec(fee));
      transfers.emplace_back(std::make_shared<Object>(t));
    };
    if (record.type == pp::ledger::Ledger::T_DEFAULT) {
      if (auto tx = pp::ledger::utl::binaryUnpack<pp::ledger::Ledger::TxDefault>(record.data)) {
        const auto& d = tx.value();
        transfer("transfer", d.tokenId, d.fromWalletId, d.toWalletId, d.amount, d.fee);
      }
    } else if (record.type == pp::ledger::Ledger::T_NEW_USER) {
      if (auto tx = pp::ledger::utl::binaryUnpack<pp::ledger::Ledger::TxNewUser>(record.data)) {
        const auto& d = tx.value();
        transfer("new-account", 0, d.fromWalletId, d.toWalletId, d.amount, d.fee);
      }
    } else if (record.type == pp::ledger::Ledger::T_END_USER) {
      if (auto tx = pp::ledger::utl::binaryUnpack<pp::ledger::Ledger::TxEndUser>(record.data)) {
        Object e;
        e.set("index", dec(static_cast<uint64_t>(i)));
        e.set("account", dec(tx.value().walletId));
        ended.emplace_back(std::make_shared<Object>(e));
      }
    }
  }
  o.set("transfers", pp::common::makeArray(std::move(transfers)));
  o.set("ended", pp::common::makeArray(std::move(ended)));
  return o;
}

} // namespace

void registerChainRoutes(httplib::Server& svr, pp::ledger::Client& node) {
  // The routes run on the server's worker threads; the client takes one call at a time.
  static std::mutex calls;
  svr.Get("/api/chain/status", [&node](const httplib::Request&, httplib::Response& res) {
    std::lock_guard lock(calls);
    auto state = node.fetchBeaconState();
    if (!state) {
      return sendCallError(res, state.error());
    }
    sendJson(res, statusJson(state.value()));
  });

  // Blocks [from, from + limit) the node holds, oldest first, with its state when asked.
  svr.Get("/api/chain/blocks", [&node](const httplib::Request& req, httplib::Response& res) {
    auto from = parseU64(req.get_param_value("from"));
    const std::string limitParam = req.get_param_value("limit");
    auto limit = limitParam.empty() ? std::optional<uint64_t>(kDefaultBlocks) : parseU64(limitParam);
    if (!from || !limit || *limit == 0 || *limit > kMaxBlocks) {
      return sendError(res, 400, "from: a height; limit: 1 to " + std::to_string(kMaxBlocks));
    }
    std::lock_guard lock(calls);
    auto state = node.fetchBeaconState();
    if (!state) {
      return sendCallError(res, state.error());
    }
    const uint64_t next = state.value().nextBlockId;
    const uint64_t end = *from >= next ? *from : std::min(next, *from + *limit);
    std::vector<Value> blocks;
    for (uint64_t height = *from; height < end; ++height) {
      auto block = node.fetchBlock(height);
      if (!block) {
        return sendCallError(res, block.error(), "Block " + std::to_string(height) + ": ");
      }
      blocks.emplace_back(std::make_shared<Object>(blockJson(block.value())));
    }
    Object o;
    o.set("status", statusJson(state.value()));
    o.set("blocks", pp::common::makeArray(std::move(blocks)));
    sendJson(res, o);
  });

  // Transfers to an account in final blocks from a height on (projects/account-watch AW002), or up to the tip with
  // throughTip=1 (AW004), with the transfers from it too with alsoFrom=1 (AW005): one page.
  svr.Get(R"(/api/chain/accounts/(\d+)/transfers)", [&node](const httplib::Request& req, httplib::Response& res) {
    auto id = parseU64(req.matches[1]);
    auto from = parseU64(req.get_param_value("from"));
    const std::string after = req.get_param_value("after");
    const std::string tip = req.get_param_value("throughTip");
    if (!tip.empty() && tip != "0" && tip != "1") {
      return sendError(res, 400, "throughTip: 0 or 1");
    }
    const std::string alsoFrom = req.get_param_value("alsoFrom");
    if (!alsoFrom.empty() && alsoFrom != "0" && alsoFrom != "1") {
      return sendError(res, 400, "alsoFrom: 0 or 1");
    }
    std::string afterRaw;
    if (!after.empty()) {
      auto decoded = pp::ledger::utl::hexDecode(after);
      if (decoded.size() != 32) {
        return sendError(res, 400, "after: the hex of a block hash");
      }
      afterRaw = decoded;
    }
    if (!id || !from) {
      return sendError(res, 400, "An account id; from: a height");
    }
    pp::ledger::Client::TransfersToRequest request;
    request.accountId = *id;
    request.fromHeight = *from;
    request.afterHash = afterRaw;
    request.throughTip = tip == "1";
    request.alsoFrom = alsoFrom == "1";
    std::lock_guard lock(calls);
    auto page = node.fetchTransfersTo(request);
    if (!page) {
      return sendCallError(res, page.error());
    }
    const auto& p = page.value();
    std::vector<Value> transfers;
    for (const auto& t : p.transfers) {
      Object o;
      o.set("height", dec(t.height));
      o.set("index", dec(t.index));
      o.set("type", std::string(t.type == pp::ledger::Ledger::T_NEW_USER ? "new-account" : "transfer"));
      o.set("tokenId", dec(t.tokenId));
      o.set("from", dec(t.fromAccountId));
      o.set("amount", dec(t.amount));
      o.set("fee", dec(t.fee));
      o.set("meta", hex(t.meta));
      if (request.throughTip) {
        o.set("finalAt", dec(t.finalAt));
        o.set("final", p.hasFinalized && t.height <= p.finalizedHeight);
      }
      transfers.emplace_back(std::make_shared<Object>(o));
    }
    Object o;
    o.set("networkId", p.networkId);
    o.set("genesisHash", p.genesisHash.empty() ? Value(pp::common::Null{}) : Value(hex(p.genesisHash)));
    o.set("finalizedHeight", p.hasFinalized ? Value(dec(p.finalizedHeight)) : Value(pp::common::Null{}));
    o.set("rewound", p.rewound);
    o.set("transfers", pp::common::makeArray(std::move(transfers)));
    if (request.alsoFrom) {
      std::vector<Value> paid;
      for (const auto& t : p.transfersFrom) {
        Object f;
        f.set("height", dec(t.height));
        f.set("index", dec(t.index));
        f.set("type", std::string(t.type == pp::ledger::Ledger::T_NEW_USER ? "new-account" : "transfer"));
        f.set("tokenId", dec(t.tokenId));
        f.set("to", dec(t.toAccountId));
        f.set("amount", dec(t.amount));
        f.set("fee", dec(t.fee));
        f.set("meta", hex(t.meta));
        f.set("finalAt", dec(t.finalAt));
        f.set("final", p.hasFinalized && t.height <= p.finalizedHeight);
        paid.emplace_back(std::make_shared<Object>(f));
      }
      o.set("transfersFrom", pp::common::makeArray(std::move(paid)));
    }
    o.set("nextHeight", dec(p.nextHeight));
    o.set("lastHash", p.lastHash.empty() ? Value(pp::common::Null{}) : Value(hex(p.lastHash)));
    sendJson(res, o);
  });

  // An account's balances in the node's tip state.
  svr.Get(R"(/api/chain/accounts/(\d+))", [&node](const httplib::Request& req, httplib::Response& res) {
    auto id = parseU64(req.matches[1]);
    if (!id) {
      return sendError(res, 400, "Not an account id");
    }
    std::lock_guard lock(calls);
    auto account = node.fetchUserAccount(*id);
    if (!account) {
      return sendCallError(res, account.error());
    }
    Object balances;
    for (const auto& [token, amount] : account.value().wallet.mBalances) {
      balances.set(dec(token), dec(amount));
    }
    Object o;
    o.set("id", dec(*id));
    o.set("balances", balances);
    sendJson(res, o);
  });
}
