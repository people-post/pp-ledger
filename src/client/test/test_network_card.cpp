// The network card (docs/contracts/NETWORK_CARD.md): what a reader pins before it reads a network.
#include "ledger/client/NetworkCard.h"
#include "common/io/Json.h"

#include <gtest/gtest.h>

using namespace pp::ledger;

namespace {

NetworkCard card() {
  NetworkCard c;
  c.networkId = "pp-main";
  c.genesisHash = std::string(32, '\x5a');
  c.nodes = {"/dns4/relay1.example/udp/8519/adp/2/p2p/QmA", "/ip4/10.0.0.2/udp/8519/adp/2/p2p/QmB"};
  c.notes = "published by the operators";
  return c;
}

} // namespace

TEST(NetworkCardTest, ACardReadsBack) {
  auto back = NetworkCard::fromJson(card().toJson());
  ASSERT_TRUE(back) << back.error().message;
  EXPECT_EQ(back.value(), card());

  auto inside = NetworkCard::fromObject(card().toObject());
  ASSERT_TRUE(inside) << inside.error().message;
  EXPECT_EQ(inside.value(), card());
}

TEST(NetworkCardTest, TheHashMayCarry0xAndNodesAndNotesMayBeLeftOut) {
  auto read = NetworkCard::fromJson(R"({"format": "pp-ledger-network-card", "version": 1, "networkId": "pp-main",
    "genesisHash": "0x)" + std::string(64, 'a') +
                                    R"("})");
  ASSERT_TRUE(read) << read.error().message;
  EXPECT_EQ(read.value().genesisHash, std::string(32, '\xaa'));
  EXPECT_TRUE(read.value().nodes.empty());
  EXPECT_TRUE(read.value().notes.empty());
}

TEST(NetworkCardTest, WhatIsNotACardIsRefusedByName) {
  EXPECT_EQ(NetworkCard::fromJson("not json").error().code, NetworkCard::E_FORMAT);
  EXPECT_EQ(NetworkCard::fromJson(R"({"format": "pp-ledger-operation"})").error().code, NetworkCard::E_FORMAT);

  pp::common::Object later = card().toObject();
  later.setJsonUInt("version", 2);
  EXPECT_EQ(NetworkCard::fromObject(later).error().code, NetworkCard::E_VERSION);

  std::string json = card().toJson();
  json.replace(json.find("5a5a"), 4, "");
  EXPECT_EQ(NetworkCard::fromJson(json).error().code, NetworkCard::E_FIELD) << "a hash of 30 bytes";
  NetworkCard noNetwork = card();
  noNetwork.networkId.clear();
  EXPECT_EQ(NetworkCard::fromJson(noNetwork.toJson()).error().code, NetworkCard::E_FIELD);
  NetworkCard badNode = card();
  badNode.nodes.push_back("relay1.example:8519");
  EXPECT_EQ(NetworkCard::fromJson(badNode.toJson()).error().code, NetworkCard::E_FIELD);
}
