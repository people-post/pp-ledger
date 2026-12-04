// pp-client's shared files (pp-specs contracts/sharing): key cards, the beacon certificate file, operation files' checks.
#include "app/ClientCards.h"

#include "ledger/chain/Types.h"
#include "ledger/common/BinaryPack.hpp"
#include "ledger/common/Utilities.h"
#include "ledger/operation/Operation.h"

#include "core/people/card/Card.h"

#include <gtest/gtest.h>

#include <variant>

namespace {

using pp::ledger::Ledger;
namespace cards = pp::ledger::cards;
namespace utl = pp::ledger::utl;

constexpr int64_t kNowMs = 1796342400000;

Ledger::Record beaconCertificateRecord(std::vector<std::string> signatures) {
  pp::ledger::BeaconCertificate certificate;
  certificate.networkId = "pp-testnet-1";
  certificate.generation = 2;
  certificate.publicKey = utl::mlDsaGenerate().value().publicKey;
  Ledger::TxBeaconCert tx;
  tx.meta = certificate.ltsToString();
  Ledger::Record record;
  record.type = Ledger::T_BEACON_CERT;
  record.data = utl::binaryPack(tx);
  record.signatures = std::move(signatures);
  return record;
}

} // namespace

TEST(ClientCardsTest, AKeyCardIsSignedByItsKeyAndShowsTheLedgersFingerprint) {
  const auto pair = utl::mlDsaGenerate().value();
  auto json = cards::keyCardJson("Kim, producer", "producer", pair.privateKey, pair.publicKey, kNowMs);
  ASSERT_TRUE(json) << json.error().message;

  auto read = pp::core::ReadCardFile(json.value(), kNowMs);
  ASSERT_TRUE(read) << read.error().message;
  const auto& key = std::get<pp::core::CardLedgerKey>(read.value().card.entries.at(0));
  EXPECT_EQ(key.role, "producer");
  EXPECT_TRUE(key.SignedByHolder());
  // One fingerprint everywhere (cards SC004): the card's is the ledger's.
  EXPECT_EQ(pp::core::TypedKeyFingerprint(key.public_key).value(), pp::ledger::operation::fingerprint(pair.publicKey));

  auto shown = cards::describeCardFile(json.value(), kNowMs);
  ASSERT_TRUE(shown) << shown.error().message;
  EXPECT_NE(shown.value().find("Card: Kim, producer"), std::string::npos);
  EXPECT_NE(shown.value().find(pp::ledger::operation::fingerprint(pair.publicKey) + ", signed by its key"),
            std::string::npos);
}

TEST(ClientCardsTest, AKeyCardIsRefusedForAnotherKeysPrivateKeyABadNameOrRole) {
  const auto pair = utl::mlDsaGenerate().value();
  const auto other = utl::mlDsaGenerate().value();
  EXPECT_FALSE(cards::keyCardJson("Kim", "owner", other.privateKey, pair.publicKey, kNowMs));
  EXPECT_FALSE(cards::keyCardJson("", "owner", pair.privateKey, pair.publicKey, kNowMs));
  EXPECT_FALSE(cards::keyCardJson("Kim\nowner", "owner", pair.privateKey, pair.publicKey, kNowMs));
  EXPECT_FALSE(cards::keyCardJson("Kim", "auditor", pair.privateKey, pair.publicKey, kNowMs));
  EXPECT_TRUE(cards::isRole("beacon"));
  EXPECT_FALSE(cards::isRole("auditor"));
}

TEST(ClientCardsTest, ARenamedCardIsShownAsRefusedWithWhy) {
  const auto pair = utl::mlDsaGenerate().value();
  std::string json = cards::keyCardJson("Kim", "owner", pair.privateKey, pair.publicKey, kNowMs).value();
  json.replace(json.find("\"Kim\""), 5, "\"Kit\"");
  auto shown = cards::describeCardFile(json, kNowMs);
  ASSERT_FALSE(shown);
  EXPECT_NE(shown.error().message.find("the signature does not verify"), std::string::npos) << shown.error().message;
}

TEST(ClientCardsTest, ASignedBeaconCertificateRoundTripsAsAPpcert) {
  const Ledger::Record record = beaconCertificateRecord({"signature-1", "signature-2"});
  auto file = cards::beaconCertificateFile(record);
  ASSERT_TRUE(file) << file.error().message;
  EXPECT_NE(file.value().find("\"kind\": \"beacon-certificate\""), std::string::npos);
  EXPECT_NE(file.value().find("generation 2"), std::string::npos);

  auto back = cards::beaconCertificateFromFile(file.value());
  ASSERT_TRUE(back.has_value());
  ASSERT_TRUE(back.value()) << back.value().error().message;
  EXPECT_EQ(back.value().value().type, record.type);
  EXPECT_EQ(back.value().value().data, record.data);
  EXPECT_EQ(back.value().value().signatures, record.signatures);
}

TEST(ClientCardsTest, OnlyASignedBeaconCertificateIsWrittenOrSubmittedAsOne) {
  EXPECT_FALSE(cards::beaconCertificateFile(beaconCertificateRecord({})));
  Ledger::Record transfer = beaconCertificateRecord({"signature"});
  transfer.type = Ledger::T_DEFAULT;
  EXPECT_FALSE(cards::beaconCertificateFile(transfer));

  // A packed record (sign-tx's) is not a certificate file: submit-tx reads it as before.
  EXPECT_FALSE(cards::beaconCertificateFromFile(utl::binaryPack(beaconCertificateRecord({"s"}))).has_value());
  // A relay's certificate file is one, but not one pp-client submits.
  const std::string relay =
      R"({"format": "pp-certificate", "version": 1, "kind": "relay-certificate", "certificate_b64": "AQID"})";
  auto refused = cards::beaconCertificateFromFile(relay);
  ASSERT_TRUE(refused.has_value());
  EXPECT_FALSE(refused.value());
}

TEST(ClientCardsTest, AnOperationFileHoldingASecretIsRefused) {
  EXPECT_TRUE(cards::checkSharedFile(R"({"format": "pp-ledger-operation", "version": 1, "notes": "x"})"));
  EXPECT_FALSE(cards::checkSharedFile(R"({"format": "pp-ledger-operation", "version": 1, "x": {"seed_b64": "A"}})"));
  EXPECT_FALSE(cards::checkSharedFile(R"({"version": 1})"));
  EXPECT_FALSE(cards::checkSharedFile("not json"));
}
