// Seeds of the request and equivocation targets: a request of each type a node serves, with the payload its handler
// reads, and equivocation evidence (testing/FuzzSeeds.h).

#include "ledger/client/Client.h"
#include "testing/FuzzSeeds.h"

#include <gtest/gtest.h>

#include <string>
#include <utility>
#include <vector>

namespace {

using pp::ledger::Client;
using pp::ledger::Ledger;
namespace utl = pp::ledger::utl;

const std::filesystem::path kSeeds = PP_LEDGER_FUZZ_SEEDS;

Client::SignedTip tip(char block) {
  Client::SignedTip t;
  t.networkId = "fuzz-net";
  t.generation = 2;
  t.height = 42;
  t.blockHash = std::string(32, block);
  t.signature = std::string(64, 's');
  return t;
}

Client::Equivocation evidence() {
  return *Client::Equivocation::of(tip('a'), tip('b'));
}

std::string request(uint32_t type, std::string payload, uint32_t version = Client::Request::VERSION) {
  Client::Request r;
  r.version = version;
  r.type = type;
  r.payload = std::move(payload);
  r.deadlineMs = version >= 2 ? 5000 : 0;
  return utl::binaryPack(r);
}

TEST(FuzzSeeds, Request) {
  Client::MinerInfo miner;
  miner.id = 7;
  miner.issuedAt = 1766400000;
  miner.peerId = "peer";

  Ledger::Record record;
  record.type = Ledger::T_DEFAULT;
  record.data = utl::binaryPack(Ledger::TxDefault{});
  record.signatures = {std::string(64, 's')};

  Ledger::ChainNode node;
  node.block.index = 42;
  node.block.records = {record};
  node.hash = std::string(32, 'h');

  Client::TransfersToRequest transfers;
  transfers.accountId = 7;
  transfers.fromHeight = 40;
  transfers.afterHash = std::string(32, 'a');

  const std::vector<std::pair<std::string, std::string>> seeds = {
      {"status", request(Client::T_REQ_STATUS, "")},
      {"status_v1", request(Client::T_REQ_STATUS, "", 1)},
      {"register", request(Client::T_REQ_REGISTER, utl::binaryPack(miner.ltsToMeta()))},
      {"miner_list", request(Client::T_REQ_MINER_LIST, "")},
      {"block_get", request(Client::T_REQ_BLOCK_GET, utl::binaryPack(uint64_t{42}))},
      {"block_add", request(Client::T_REQ_BLOCK_ADD, node.ltsToString())},
      {"block_wait", request(Client::T_REQ_BLOCK_WAIT, utl::binaryPack(uint64_t{43}))},
      {"authority_proof", request(Client::T_REQ_AUTHORITY_PROOF, utl::binaryPack(uint64_t{42}))},
      {"equivocation_add", request(Client::T_REQ_EQUIVOCATION_ADD, evidence().ltsToString())},
      {"producer_stats", request(Client::T_REQ_PRODUCER_STATS, utl::binaryPack(Client::ProducerStatsRequest{1, 42}))},
      {"account_get", request(Client::T_REQ_ACCOUNT_GET, utl::binaryPack(uint64_t{7}))},
      {"account_proof", request(Client::T_REQ_ACCOUNT_PROOF, utl::binaryPack(uint64_t{7}))},
      {"domain_get", request(Client::T_REQ_DOMAIN_GET, utl::binaryPack(std::string("example")))},
      {"tx_get_by_wallet",
       request(Client::T_REQ_TX_GET_BY_WALLET, utl::binaryPack(Client::TxGetByWalletRequest{7, 42}))},
      {"tx_add", request(Client::T_REQ_TX_ADD, utl::binaryPack(record))},
      {"tx_get_by_index", request(Client::T_REQ_TX_GET_BY_INDEX, utl::binaryPack(Client::TxGetByIndexRequest{1000}))},
      {"tx_pull", request(Client::T_REQ_TX_PULL, utl::binaryPack(uint64_t{420}))},
      {"tx_to_account", request(Client::T_REQ_TX_TO_ACCOUNT, utl::binaryPack(transfers))},
  };
  for (const auto& [name, bytes] : seeds) {
    ASSERT_TRUE(utl::binaryUnpack<Client::Request>(bytes)) << name;
    pp::ledger::fuzz::seed(kSeeds / "request", name, bytes);
  }
}

TEST(FuzzSeeds, Equivocation) {
  pp::ledger::fuzz::seed(kSeeds / "equivocation", "two_tips", evidence().ltsToString());
}

} // namespace
