// TX_TO_ACCOUNT on the wire (projects/account-watch AW001, AW004, AW005): version 1 is as it was; version 2
// adds the request's throughTip and, after the rows, each transfer's finalAt; version 3 the request's alsoFrom
// and, after those, the transfers from the account.
#include "ledger/client/Client.h"
#include "ledger/client/InProcessLedgerTransport.h"
#include "ledger/common/BinaryPack.hpp"

#include <gtest/gtest.h>

#include <memory>
#include <string>
#include <vector>

using namespace pp;
using namespace pp::ledger;

namespace {

Client::TransfersToResponse page(uint32_t version) {
  Client::TransfersToResponse p;
  p.version = version;
  p.networkId = "net";
  p.genesisHash = std::string(32, 'g');
  p.hasFinalized = true;
  p.finalizedHeight = 4;
  for (uint64_t height : {4, 6}) {
    Client::TransferTo t;
    t.height = height;
    t.index = 1;
    t.type = Ledger::T_DEFAULT;
    t.amount = 10 * height;
    t.meta = "pp-pay/1:AAECAwQFBgcICQoLDA0ODw";
    t.finalAt = version >= 2 ? static_cast<int64_t>(1'800'000'000 + height) : 0;
    p.transfers.push_back(t);
  }
  if (version >= 3) {
    Client::TransferFrom f;
    f.height = 5;
    f.index = 0;
    f.type = Ledger::T_NEW_USER;
    f.toAccountId = 77;
    f.amount = 90;
    f.fee = 1;
    f.finalAt = 1'800'000'005;
    p.transfersFrom.push_back(f);
  }
  p.nextHeight = 7;
  p.lastHash = std::string(32, 'h');
  return p;
}

TEST(TransfersToWireTest, VersionOneIsAsItWasAndVersionTwoAddsTheFinalTimes) {
  const std::string v1 = utl::binaryPack(page(1));
  const std::string v2 = utl::binaryPack(page(2));
  EXPECT_EQ(v2.size(), v1.size() + 8 + 2 * 8) << "a count and one i64 a transfer, after the rows";
  EXPECT_EQ(v2.substr(4, v1.size() - 4), v1.substr(4)) << "the same bytes but the version";

  auto back1 = utl::binaryUnpack<Client::TransfersToResponse>(v1);
  ASSERT_TRUE(back1) << back1.error().message;
  EXPECT_EQ(back1.value().transfers.at(1).finalAt, 0);
  auto back2 = utl::binaryUnpack<Client::TransfersToResponse>(v2);
  ASSERT_TRUE(back2) << back2.error().message;
  EXPECT_FALSE(back2.value().finalAtsMismatch);
  EXPECT_EQ(back2.value().transfers.at(0).finalAt, 1'800'000'004);
  EXPECT_EQ(back2.value().transfers.at(1).finalAt, 1'800'000'006);

  // A list that is not one a transfer: read, and marked malformed.
  const std::string shortList = v2.substr(0, v2.size() - (8 + 2 * 8)) + utl::binaryPack(std::vector<int64_t>{5});
  auto odd = utl::binaryUnpack<Client::TransfersToResponse>(shortList);
  ASSERT_TRUE(odd);
  EXPECT_TRUE(odd.value().finalAtsMismatch);

  Client::TransfersToRequest request;
  request.accountId = 9;
  request.throughTip = true;
  request.version = 1;
  auto old = utl::binaryUnpack<Client::TransfersToRequest>(utl::binaryPack(request));
  ASSERT_TRUE(old);
  EXPECT_FALSE(old.value().throughTip) << "not on the wire in version 1";
  request.version = 2;
  auto tip = utl::binaryUnpack<Client::TransfersToRequest>(utl::binaryPack(request));
  ASSERT_TRUE(tip);
  EXPECT_TRUE(tip.value().throughTip);
}

TEST(TransfersToWireTest, VersionThreeAddsTheTransfersFromTheAccountAfterTheFinalTimes) {
  const std::string v2 = utl::binaryPack(page(2));
  auto three = page(3);
  three.transfersFrom.clear();
  const std::string v3empty = utl::binaryPack(three);
  EXPECT_EQ(v3empty.size(), v2.size() + 8) << "an empty list after the final times";
  EXPECT_EQ(v3empty.substr(4, v2.size() - 4), v2.substr(4)) << "version 2's bytes before it";

  auto back = utl::binaryUnpack<Client::TransfersToResponse>(utl::binaryPack(page(3)));
  ASSERT_TRUE(back) << back.error().message;
  ASSERT_EQ(back.value().transfersFrom.size(), 1u);
  EXPECT_EQ(back.value().transfersFrom[0].toAccountId, 77u);
  EXPECT_EQ(back.value().transfersFrom[0].finalAt, 1'800'000'005);
  EXPECT_EQ(back.value().transfers.at(1).finalAt, 1'800'000'006) << "the final times as in version 2";

  Client::TransfersToRequest request;
  request.accountId = 9;
  request.alsoFrom = true;
  request.version = 2;
  auto old = utl::binaryUnpack<Client::TransfersToRequest>(utl::binaryPack(request));
  ASSERT_TRUE(old);
  EXPECT_FALSE(old.value().alsoFrom) << "not on the wire in version 2";
  request.version = 3;
  auto from = utl::binaryUnpack<Client::TransfersToRequest>(utl::binaryPack(request));
  ASSERT_TRUE(from);
  EXPECT_TRUE(from.value().alsoFrom);
}

/** A node that answers every request with `reply`, keeping the requests' payloads. */
struct OneReplyNode {
  std::string reply;
  std::vector<std::string> payloads;

  std::unique_ptr<ILedgerTransport> transport() {
    return std::make_unique<InProcessLedgerTransport>([this](const std::string& body) {
      auto request = utl::binaryUnpack<Client::Request>(body);
      payloads.push_back(request ? request.value().payload : "");
      return reply;
    });
  }
};

std::string answer(const Client::TransfersToResponse& p) {
  Client::Response r;
  r.payload = utl::binaryPack(p);
  return utl::binaryPack(r);
}

TEST(TransfersToWireTest, AFinalOnlyReaderSendsVersionOneAndTheTailVersionTwo) {
  OneReplyNode node;
  node.reply = answer(page(1));
  Client client;
  client.setTransport(node.transport());
  Client::TransfersToRequest request;
  request.accountId = 9;
  auto finalOnly = client.fetchTransfersTo(request);
  ASSERT_TRUE(finalOnly) << finalOnly.error().message;
  EXPECT_EQ(utl::binaryUnpack<Client::TransfersToRequest>(node.payloads.at(0)).value().version, 1u)
      << "a node before version 2 still answers it";

  request.throughTip = true;
  EXPECT_FALSE(client.fetchTransfersTo(request)) << "a version 1 answer to a version 2 request";
  EXPECT_EQ(utl::binaryUnpack<Client::TransfersToRequest>(node.payloads.at(1)).value().version, 2u);

  node.reply = answer(page(2));
  auto tail = client.fetchTransfersTo(request);
  ASSERT_TRUE(tail) << tail.error().message;
  EXPECT_EQ(tail.value().transfers.at(1).finalAt, 1'800'000'006);

  auto unknown = page(2);
  unknown.transfers.at(0).finalAt = 0;
  node.reply = answer(unknown);
  EXPECT_FALSE(client.fetchTransfersTo(request)) << "a transfer without its block's final time";
}

TEST(TransfersToWireTest, OnlyAReaderOfTheTransfersFromTheAccountSendsVersionThree) {
  OneReplyNode node;
  node.reply = answer(page(2));
  Client client;
  client.setTransport(node.transport());
  Client::TransfersToRequest request;
  request.accountId = 9;
  request.throughTip = true;
  ASSERT_TRUE(client.fetchTransfersTo(request));
  EXPECT_EQ(utl::binaryUnpack<Client::TransfersToRequest>(node.payloads.at(0)).value().version, 2u)
      << "the tail alone is still version 2";

  request.alsoFrom = true;
  EXPECT_FALSE(client.fetchTransfersTo(request)) << "a version 2 answer to a version 3 request";
  EXPECT_EQ(utl::binaryUnpack<Client::TransfersToRequest>(node.payloads.at(1)).value().version, 3u);

  request.throughTip = false;
  node.reply = answer(page(3));
  auto both = client.fetchTransfersTo(request);
  ASSERT_TRUE(both) << both.error().message;
  EXPECT_EQ(utl::binaryUnpack<Client::TransfersToRequest>(node.payloads.at(2)).value().version, 3u)
      << "version 3 for the transfers from it, final blocks only";
  EXPECT_EQ(both.value().transfersFrom.size(), 1u);

  auto unknown = page(3);
  unknown.transfersFrom.at(0).finalAt = 0;
  node.reply = answer(unknown);
  EXPECT_FALSE(client.fetchTransfersTo(request)) << "a transfer from it without its block's final time";
}

} // namespace
