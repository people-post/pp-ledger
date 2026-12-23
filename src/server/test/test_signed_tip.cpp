#include "server/FinalStatementCheck.h"
#include "server/TipSigner.h"
#include "server/UpstreamSignedTip.h"
#include "ledger/common/BinaryPack.hpp"
#include "ledger/common/Utilities.h"
#include "testing/TestTempPath.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>

using namespace pp;
using namespace pp::ledger;

// beacon-authority ba3: the beacon signs each committed block and keeps only the latest signed
// tip; relays hold the newest one they hear and pass it on unchanged.

namespace {

class TipSignerTest : public ::testing::Test {
protected:
  void SetUp() override {
    dir_ = pp::ledger::test::uniqueTempPath(
        "pp-ledger-tip-signer-" + std::string(::testing::UnitTest::GetInstance()->current_test_info()->name()));
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
    std::filesystem::create_directories(dir_);
    key_ = utl::mlDsaGenerate().value();
    cert_.networkId = "test-net";
    cert_.generation = 1;
    cert_.publicKey = key_.publicKey;
  }
  void TearDown() override {
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
  }
  std::string path() const { return (dir_ / "signed-tip.dat").string(); }

  std::filesystem::path dir_;
  utl::MlDsaKeyPair key_;
  BeaconCertificate cert_;
};

Client::SignedTip tipAt(uint64_t height, uint64_t generation = 1, const std::string& hash = "") {
  Client::SignedTip tip;
  tip.networkId = "test-net";
  tip.generation = generation;
  tip.height = height;
  tip.blockHash = hash.empty() ? "hash-" + std::to_string(height) : hash;
  tip.signature = "sig";
  return tip;
}

} // namespace

TEST_F(TipSignerTest, SignsWithTheCertifiedKeyAndPersistsTheLatest) {
  TipSigner signer(path(), {key_});
  ASSERT_TRUE(signer.load().isOk());
  EXPECT_FALSE(signer.latest().has_value()) << "a fresh beacon has signed nothing";

  ASSERT_TRUE(signer.sign(cert_, 0, "hash-0").isOk());
  ASSERT_TRUE(signer.sign(cert_, 1, "hash-1").isOk());
  const auto tip = signer.latest().value();
  EXPECT_EQ(tip.networkId, "test-net");
  EXPECT_EQ(tip.generation, 1u);
  EXPECT_EQ(tip.height, 1u);
  EXPECT_EQ(tip.blockHash, "hash-1");
  EXPECT_TRUE(tip.verify(cert_.publicKey));
  EXPECT_FALSE(tip.verify(utl::mlDsaGenerate().value().publicKey));

  auto forged = tip;
  forged.height = 2; // a signature covers its height, hash, generation and network
  EXPECT_FALSE(forged.verify(cert_.publicKey));

  TipSigner reopened(path(), {key_});
  ASSERT_TRUE(reopened.load().isOk());
  EXPECT_EQ(reopened.latest(), tip) << "only the latest tip is kept, and it survives a restart";
}

TEST_F(TipSignerTest, NeverSignsASecondBlockAtOrBelowTheLastSignedHeight) {
  TipSigner signer(path(), {key_});
  ASSERT_TRUE(signer.load().isOk());
  ASSERT_TRUE(signer.sign(cert_, 5, "hash-5").isOk());
  const auto signedTip = signer.latest().value();

  EXPECT_TRUE(signer.sign(cert_, 5, "hash-5").isOk()) << "the same block again is a no-op";
  EXPECT_EQ(signer.latest(), signedTip) << "not signed again";

  auto beside = signer.sign(cert_, 5, "other-hash");
  ASSERT_FALSE(beside.isOk());
  EXPECT_EQ(beside.error().code, TipSigner::E_CONFLICT);
  auto below = signer.sign(cert_, 4, "hash-4");
  ASSERT_FALSE(below.isOk());
  EXPECT_EQ(below.error().code, TipSigner::E_CONFLICT);
  EXPECT_EQ(signer.latest(), signedTip);

  TipSigner restarted(path(), {key_}); // the rule holds across a restart
  ASSERT_TRUE(restarted.load().isOk());
  EXPECT_EQ(restarted.sign(cert_, 5, "other-hash").error().code, TipSigner::E_CONFLICT);
}

TEST_F(TipSignerTest, DoesNotSignWhenTheCertificateNamesAnotherKey) {
  TipSigner signer(path(), {key_});
  ASSERT_TRUE(signer.load().isOk());
  BeaconCertificate other = cert_;
  other.generation = 2;
  other.publicKey = utl::mlDsaGenerate().value().publicKey;
  auto refused = signer.sign(other, 0, "hash-0");
  ASSERT_FALSE(refused.isOk());
  EXPECT_EQ(refused.error().code, TipSigner::E_NOT_CERTIFIED);
  EXPECT_FALSE(signer.latest().has_value());
  EXPECT_FALSE(std::filesystem::exists(path()));
}

// beacon-authority ba5: a beacon holding the next key switches to it once a certificate names it.
TEST_F(TipSignerTest, SignsWithWhicheverHeldKeyTheCertificateNames) {
  const auto next = utl::mlDsaGenerate().value();
  TipSigner signer(path(), {key_, next});
  ASSERT_TRUE(signer.load().isOk());
  EXPECT_TRUE(signer.holdsKey(next.publicKey));
  ASSERT_TRUE(signer.sign(cert_, 3, "hash-3").isOk());
  EXPECT_TRUE(signer.latest()->verify(key_.publicKey));

  BeaconCertificate rotated = cert_;
  rotated.generation = 2;
  rotated.publicKey = next.publicKey;
  ASSERT_TRUE(signer.sign(rotated, 4, "hash-4").isOk());
  EXPECT_EQ(signer.latest()->generation, 2u);
  EXPECT_TRUE(signer.latest()->verify(next.publicKey));
  EXPECT_FALSE(signer.holdsKey(utl::mlDsaGenerate().value().publicKey));
}

TEST_F(TipSignerTest, AFileThatIsNotASignedTipIsRefused) {
  std::ofstream(path()) << "garbage";
  TipSigner signer(path(), {key_});
  EXPECT_FALSE(signer.load().isOk());
}

// What people and JSON see: the binary fields as hex, never raw bytes; the wire keeps them raw.
TEST(SignedTipWireTest, StatusJsonShowsBinaryFieldsAsHex) {
  Client::BeaconState state;
  state.networkId = "pp-test";
  state.headHash = std::string("\x1d\xef\x00\x0a", 4);
  state.signedTip = tipAt(7);
  auto json = state.toJsonMeta();
  EXPECT_EQ(json.getString("headHash"), "0x1def000a");
  EXPECT_EQ(json.getString("networkId"), "pp-test");
  EXPECT_EQ(json.getString("signedTip"), "0x" + utl::hexEncode(state.signedTip->ltsToString()));
  EXPECT_EQ(state.ltsToMeta().getString("headHash"), state.headHash);
}

// beacon-authority B038: STATUS `generationTip` holds the SignedTip versioned bytes; a node of an older build serves
// none, and one this reader cannot read counts as none, never as a failed STATUS.
TEST(SignedTipWireTest, TheGenerationTipTravelsInStatus) {
  Client::BeaconState state;
  state.signedTip = tipAt(7);
  state.generationTip = tipAt(3);
  const Meta meta = state.ltsToMeta();
  EXPECT_EQ(meta.getString("generationTip"), state.generationTip->ltsToString());
  EXPECT_EQ(state.toJsonMeta().getString("generationTip"), "0x" + utl::hexEncode(state.generationTip->ltsToString()));
  Client::BeaconState parsed;
  ASSERT_TRUE(parsed.ltsFromMeta(meta).isOk());
  EXPECT_EQ(parsed.generationTip, state.generationTip);

  state.generationTip.reset();
  ASSERT_TRUE(parsed.ltsFromMeta(state.ltsToMeta()).isOk());
  EXPECT_FALSE(parsed.generationTip.has_value()) << "an older build serves none";
  EXPECT_FALSE(state.ltsToMeta().getString("generationTip").has_value()) << "no key when there is none";

  Meta unreadable = state.ltsToMeta();
  unreadable.set("generationTip", std::string("not a tip"));
  ASSERT_TRUE(parsed.ltsFromMeta(unreadable).isOk());
  EXPECT_FALSE(parsed.generationTip.has_value());
  EXPECT_EQ(parsed.signedTip, state.signedTip);
}

TEST(SignedTipWireTest, TravelsInStatusAndTipReplies) {
  Client::BeaconState state;
  state.nextBlockId = 8;
  state.signedTip = tipAt(7);
  Client::BeaconState parsed;
  ASSERT_TRUE(parsed.ltsFromMeta(state.ltsToMeta()).isOk());
  EXPECT_EQ(parsed.signedTip, state.signedTip);

  state.signedTip.reset();
  ASSERT_TRUE(parsed.ltsFromMeta(state.ltsToMeta()).isOk());
  EXPECT_FALSE(parsed.signedTip.has_value());
  EXPECT_FALSE(parsed.certificate.has_value());

  // beacon-authority ba5c: the current certificate rides STATUS as its record.
  Ledger::Record cert;
  cert.type = Ledger::T_BEACON_CERT;
  cert.data = "certificate";
  cert.signatures = {"admin"};
  state.certificate = cert;
  ASSERT_TRUE(parsed.ltsFromMeta(state.ltsToMeta()).isOk());
  ASSERT_TRUE(parsed.certificate.has_value());
  EXPECT_EQ(parsed.certificate->data, "certificate");
  EXPECT_EQ(parsed.certificate->signatures, cert.signatures);
  state.certificate->type = Ledger::T_DEFAULT;
  EXPECT_FALSE(parsed.ltsFromMeta(state.ltsToMeta()).isOk()) << "only a beacon certificate";
  state.certificate.reset();

  // beacon-authority ba6: equivocation evidence rides STATUS too.
  EXPECT_FALSE(parsed.equivocation.has_value());
  state.equivocation = Client::Equivocation::of(tipAt(7), tipAt(7, 1, "another block"));
  ASSERT_TRUE(state.equivocation.has_value());
  ASSERT_TRUE(parsed.ltsFromMeta(state.ltsToMeta()).isOk());
  EXPECT_EQ(parsed.equivocation, state.equivocation);

  // beacon-authority ba7: a pending recovery rides STATUS too.
  EXPECT_FALSE(parsed.recovery.has_value());
  state.recovery = Client::RecoveryStatus{12, 40, {"key-a", "key-b", "key-c"}, 2};
  ASSERT_TRUE(parsed.ltsFromMeta(state.ltsToMeta()).isOk());
  EXPECT_EQ(parsed.recovery, state.recovery);

  Client::TipReply reply;
  reply.nextBlockId = 8;
  reply.setTip(tipAt(7));
  auto unpacked = utl::binaryUnpack<Client::TipReply>(utl::binaryPack(reply));
  ASSERT_TRUE(unpacked.isOk());
  EXPECT_EQ(unpacked.value().nextBlockId, 8u);
  EXPECT_EQ(unpacked.value().tip(), tipAt(7));
}

TEST(UpstreamSignedTipTest, KeepsTheNewestAndIgnoresOlderOrConflicting) {
  UpstreamSignedTip held;
  EXPECT_FALSE(held.latest().has_value());
  EXPECT_EQ(held.offer(tipAt(5)), UpstreamSignedTip::Offer::Newer);
  EXPECT_EQ(held.offer(tipAt(5)), UpstreamSignedTip::Offer::Same);
  EXPECT_EQ(held.offer(tipAt(4)), UpstreamSignedTip::Offer::Older);
  EXPECT_EQ(held.offer(tipAt(5, 1, "other")), UpstreamSignedTip::Offer::Conflict) << "another block";
  auto resigned = tipAt(5);
  resigned.signature = "another signature";
  EXPECT_EQ(held.offer(resigned), UpstreamSignedTip::Offer::Same) << "one block signed twice is no conflict";
  EXPECT_EQ(held.latest(), tipAt(5));

  EXPECT_EQ(held.offer(tipAt(5, 2, "other")), UpstreamSignedTip::Offer::Newer) << "a higher generation at one height";
  EXPECT_EQ(held.offer(tipAt(5, 1)), UpstreamSignedTip::Offer::Older);
  EXPECT_EQ(held.offer(tipAt(6, 2)), UpstreamSignedTip::Offer::Newer);
  EXPECT_EQ(held.latest(), tipAt(6, 2));
}

// projects/finality FN010: with each tip the beacon signs a statement of the final block under it; one tip has one.
namespace {

Client::SignedFinal statementFor(const Client::SignedTip& tip, std::optional<uint64_t> finalHeight) {
  Client::SignedFinal statement;
  statement.networkId = tip.networkId;
  statement.generation = tip.generation;
  statement.tipHeight = tip.height;
  statement.tipHash = tip.blockHash;
  if (finalHeight) {
    statement.hasFinal = true;
    statement.finalHeight = *finalHeight;
    statement.finalHash = "hash-" + std::to_string(*finalHeight);
    statement.finalSlot = *finalHeight * 2;
  }
  return statement;
}

} // namespace

TEST_F(TipSignerTest, SignsOneFinalStatementPerTipAndKeepsItBesideIt) {
  const std::string finalPath = (dir_ / "signed-final.dat").string();
  TipSigner signer(path(), {key_}, finalPath);
  ASSERT_TRUE(signer.load().isOk());
  EXPECT_FALSE(signer.signFinal(cert_, statementFor(tipAt(5), 2)).isOk()) << "no tip signed yet";

  ASSERT_TRUE(signer.sign(cert_, 5, "hash-5").isOk());
  const Client::SignedTip tip = *signer.latest();
  ASSERT_TRUE(signer.signFinal(cert_, statementFor(tip, 2)).isOk());
  const Client::SignedFinal statement = *signer.latestFinal();
  EXPECT_TRUE(statement.names(tip));
  EXPECT_TRUE(statement.verify(key_.publicKey));
  Client::SignedFinal changed = statement;
  changed.finalSlot += 1;
  EXPECT_FALSE(changed.verify(key_.publicKey)) << "the signature covers every field";

  EXPECT_TRUE(signer.signFinal(cert_, statementFor(tip, 2)).isOk()) << "the same one again is a no-op";
  EXPECT_EQ(signer.latestFinal(), statement) << "not signed again";
  auto second = signer.signFinal(cert_, statementFor(tip, 3));
  ASSERT_FALSE(second.isOk()) << "a second final block for one tip";
  EXPECT_EQ(second.error().code, TipSigner::E_CONFLICT);
  EXPECT_EQ(signer.signFinal(cert_, statementFor(tipAt(4), 2)).error().code, TipSigner::E_CONFLICT)
      << "for another tip than the latest";

  TipSigner restarted(path(), {key_}, finalPath);
  ASSERT_TRUE(restarted.load().isOk());
  EXPECT_EQ(restarted.latestFinal(), statement) << "kept across a restart";
  EXPECT_EQ(restarted.signFinal(cert_, statementFor(tip, 3)).error().code, TipSigner::E_CONFLICT);

  // A new tip: the old statement is not its; one is signed for it.
  ASSERT_TRUE(restarted.sign(cert_, 6, "hash-6").isOk());
  ASSERT_TRUE(restarted.signFinal(cert_, statementFor(*restarted.latest(), 3)).isOk());
  TipSigner again(path(), {key_}, finalPath);
  ASSERT_TRUE(again.load().isOk());
  EXPECT_EQ(again.latestFinal()->tipHeight, 6u);

  // A tip file newer than the statement (a crash between the two writes): none is read for it.
  ASSERT_TRUE(again.sign(cert_, 7, "hash-7").isOk());
  TipSigner crashed(path(), {key_}, finalPath);
  ASSERT_TRUE(crashed.load().isOk());
  EXPECT_FALSE(crashed.latestFinal().has_value());
}

class FinalStatementCheckTest : public TipSignerTest {
protected:
  /** A tip and its statement signed by `key_`, generation 1. */
  Client::SignedFinal signedFor(const Client::SignedTip& tip, std::optional<uint64_t> finalHeight) const {
    Client::SignedFinal statement = statementFor(tip, finalHeight);
    statement.signature = utl::mlDsaSign(key_.privateKey, statement.signingMessage()).value();
    return statement;
  }
  /** This node's own headers name `finalHeight` under any tip. */
  static FinalStatementCheck::Mine mineNames(std::optional<uint64_t> finalHeight) {
    return [finalHeight](const Client::SignedTip& tip) -> std::optional<Client::SignedFinal> {
      return statementFor(tip, finalHeight);
    };
  }
};

TEST_F(FinalStatementCheckTest, PassesOnAStatementOnlyOnceItsTipsBlockIsHeldAndMatches) {
  FinalStatementCheck check;
  const auto tip = tipAt(9);
  const auto statement = signedFor(tip, 4);
  EXPECT_EQ(check.hear(tip, statement, key_.publicKey, 1, false, mineNames(4)), FinalStatementCheck::Outcome::Waiting)
      << "lag is not a mismatch";
  EXPECT_FALSE(check.served(tip)) << "not served before it is checked";
  EXPECT_EQ(check.check(tip, mineNames(4)), FinalStatementCheck::Outcome::Passed);
  EXPECT_EQ(check.served(tip), statement);
  EXPECT_FALSE(check.served(tipAt(10))) << "served only beside the tip it names";
  EXPECT_FALSE(check.faultInForce(tip));

  // Not signed by the generation in force here, or for another tip: ignored, no fault.
  auto other = utl::mlDsaGenerate().value();
  EXPECT_EQ(check.hear(tipAt(10), signedFor(tipAt(10), 5), other.publicKey, 1, true, mineNames(5)),
            FinalStatementCheck::Outcome::Ignored);
  EXPECT_EQ(check.hear(tipAt(10), signedFor(tipAt(11), 5), key_.publicKey, 1, true, mineNames(5)),
            FinalStatementCheck::Outcome::Ignored);
  Client::SignedFinal forged = signedFor(tipAt(10), 5);
  forged.finalHeight = 6;
  EXPECT_EQ(check.hear(tipAt(10), forged, key_.publicKey, 1, true, mineNames(6)), FinalStatementCheck::Outcome::Ignored)
      << "a field changed after signing";
  EXPECT_FALSE(check.fault());
}

TEST_F(FinalStatementCheckTest, AMismatchIsRefusedAndReportedAndWithdrawsTheGeneration) {
  FinalStatementCheck check;
  const auto tip = tipAt(9);
  const auto statement = signedFor(tip, 4);
  EXPECT_EQ(check.hear(tip, statement, key_.publicKey, 1, true, mineNames(3)), FinalStatementCheck::Outcome::Fault)
      << "it names block 4, the headers block 3";
  ASSERT_TRUE(check.fault());
  EXPECT_FALSE(check.fault()->equivocation);
  EXPECT_EQ(check.fault()->statement, statement);
  EXPECT_EQ(check.fault()->tip, tip);
  EXPECT_EQ(check.faultInForce(tip), std::optional<uint64_t>(1));
  EXPECT_FALSE(check.served(tip));

  // Afterwards no statement of that generation passes, even a right one; a later generation's tip ends the flag.
  EXPECT_EQ(check.hear(tipAt(10), signedFor(tipAt(10), 5), key_.publicKey, 1, true, mineNames(5)),
            FinalStatementCheck::Outcome::Ignored);
  EXPECT_FALSE(check.served(tipAt(10)));
  EXPECT_FALSE(check.faultInForce(tipAt(11, 2)));

  // The evidence reads back as it was written.
  FinalFault back;
  ASSERT_TRUE(back.ltsFromString(check.fault()->ltsToString()));
  EXPECT_EQ(back.statement, statement);
  EXPECT_EQ(back.tip, tip);

  // A restart keeps the withdrawal.
  FinalStatementCheck restarted;
  restarted.restore(1);
  EXPECT_EQ(restarted.faultInForce(tip), std::optional<uint64_t>(1));
  EXPECT_EQ(restarted.hear(tip, statement, key_.publicKey, 1, true, mineNames(4)),
            FinalStatementCheck::Outcome::Ignored);
}

TEST_F(FinalStatementCheckTest, TwoStatementsForOneTipNamingDifferentBlocksAreAFinalEquivocation) {
  FinalStatementCheck check;
  const auto tip = tipAt(9);
  const auto first = signedFor(tip, 4);
  ASSERT_EQ(check.hear(tip, first, key_.publicKey, 1, false, mineNames(4)), FinalStatementCheck::Outcome::Waiting);
  // The same naming signed again (ML-DSA's fresh randomness, a beacon restart) is no fault.
  const auto resigned = signedFor(tip, 4);
  ASSERT_NE(resigned.signature, first.signature);
  EXPECT_EQ(check.hear(tip, resigned, key_.publicKey, 1, false, mineNames(4)), FinalStatementCheck::Outcome::Waiting);
  const auto second = signedFor(tip, 5);
  EXPECT_EQ(check.hear(tip, second, key_.publicKey, 1, false, mineNames(4)), FinalStatementCheck::Outcome::Fault)
      << "no header needed to see it";
  ASSERT_TRUE(check.fault());
  EXPECT_TRUE(check.fault()->equivocation);
  EXPECT_EQ(check.fault()->other, second);
  EXPECT_EQ(check.faultInForce(tip), std::optional<uint64_t>(1));
}

namespace {

// Fixed inputs for the known-answer tests below: one statement naming a final block, one naming none.
Client::SignedFinal fixedStatement(bool hasFinal) {
  Client::SignedFinal s;
  s.networkId = "kat";
  s.generation = 2;
  s.tipHeight = 0x0102;
  s.tipHash = std::string(32, '\x11');
  s.hasFinal = hasFinal;
  if (hasFinal) {
    s.finalHeight = 0xff;
    s.finalHash = std::string(32, '\x22');
    s.finalSlot = 0x0a0b;
  }
  s.signature = "sig";
  return s;
}

} // namespace

// The signed bytes and the wire bytes, pinned: a change to either breaks every signature and every reader.
// Big-endian integers, a u64 length before each string, one byte for the bool.
TEST(SignedFinalWireTest, SigningAndWireBytesAreFixed) {
  const std::string tip =
      "00000000000000036b6174" // networkId "kat"
      "0000000000000002"       // generation
      "0000000000000102"       // tipHeight
      "0000000000000020" +
      std::string(64, '1'); // tipHash, 32 bytes
  const std::string named =
      "01"               // hasFinal
      "00000000000000ff" // finalHeight
      "0000000000000020" +
      std::string(64, '2') + // finalHash, 32 bytes
      "0000000000000a0b";    // finalSlot
  const std::string none =
      "00"
      "0000000000000000"
      "0000000000000000" // empty finalHash
      "0000000000000000";
  const std::string domain = "70702d6c65646765722f7369676e65642d66696e616c2f7631"; // "pp-ledger/signed-final/v1"
  const std::string version = "00000001";
  const std::string signature = "0000000000000003736967"; // "sig"

  auto withFinal = fixedStatement(true);
  EXPECT_EQ(utl::hexEncode(withFinal.signingMessage()), domain + tip + named);
  EXPECT_EQ(utl::hexEncode(withFinal.ltsToString()), version + tip + named + signature);

  auto noFinal = fixedStatement(false);
  EXPECT_EQ(utl::hexEncode(noFinal.signingMessage()), domain + tip + none);
  EXPECT_EQ(utl::hexEncode(noFinal.ltsToString()), version + tip + none + signature);

  // And the literal, once in full, so a change to the pieces above cannot hide one here.
  EXPECT_EQ(utl::hexEncode(noFinal.ltsToString()),
            "0000000100000000000000036b61740000000000000002000000000000010200000000000000201111111111111111111111"
            "111111111111111111111111111111111111111111000000000000000000000000000000000000000000000000000000000000"
            "000003736967");
}

TEST(SignedFinalWireTest, AVersionThisReaderDoesNotKnowReadsAsNoStatement) {
  Client::BeaconState state;
  state.signedTip = tipAt(7);
  state.signedFinal = fixedStatement(true);
  Client::BeaconState parsed;
  ASSERT_TRUE(parsed.ltsFromMeta(state.ltsToMeta()).isOk());
  EXPECT_EQ(parsed.signedFinal, state.signedFinal);

  auto later = state.signedFinal->ltsToString();
  later[3] = '\x02'; // a version 2 this reader does not know, its body anything
  later += "more fields";
  auto meta = state.ltsToMeta();
  meta.set("signedFinal", later);
  ASSERT_TRUE(parsed.ltsFromMeta(meta).isOk()) << "the STATUS still reads";
  EXPECT_FALSE(parsed.signedFinal.has_value());
  EXPECT_EQ(parsed.signedTip, state.signedTip);

  // Version 1 bytes that do not parse are a broken reply, not a later format.
  meta.set("signedFinal", state.signedFinal->ltsToString().substr(0, 20));
  EXPECT_FALSE(parsed.ltsFromMeta(meta).isOk());
}
