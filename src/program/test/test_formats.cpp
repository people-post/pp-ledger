#include "ledger/program/Owner.h"
#include "ledger/program/Statement.h"
#include "ledger/program/Tree.h"

#include "ledger/common/Utilities.h"

#include <gtest/gtest.h>

#include <string>
#include <vector>

namespace pp::ledger::program {
namespace {

std::string hex(const std::string& bytes) {
  static const char* digits = "0123456789abcdef";
  std::string out;
  for (unsigned char b : bytes) {
    out += digits[b >> 4];
    out += digits[b & 15];
  }
  return out;
}

std::string hashOf(char fill) {
  return std::string(32, fill);
}

Statement statement(uint64_t sequence = 7) {
  Statement s;
  s.domain = "example:balance";
  s.sequence = sequence;
  s.contentHash = hashOf('c');
  return s;
}

TEST(StatementTest, SignsAndVerifiesInThePpSignedShape) {
  auto keys = utl::mlDsaGenerate();
  ASSERT_TRUE(keys.isOk());
  Statement s = statement();
  ASSERT_TRUE(s.sign(keys.value().privateKey).isOk());
  EXPECT_EQ(s.signature.size(), 1u + 3309u);
  EXPECT_EQ(static_cast<uint8_t>(s.signature[0]), Statement::ALG_ML_DSA_65);
  EXPECT_TRUE(s.verify(keys.value().publicKey).isOk());

  // "pp-ledger:statement" ‖ 00 ‖ u8 1 ‖ LenUtf8 domain ‖ u64 sequence ‖ Bytes32 contentHash ‖ ext area
  const std::string bytes = s.signedBytes();
  const std::string head = std::string("pp-ledger:statement") + '\0' + '\x01';
  EXPECT_EQ(bytes.substr(0, head.size()), head);
  EXPECT_EQ(bytes.size(), head.size() + 8 + s.domain.size() + 8 + 32 + 8);
  EXPECT_EQ(bytes.substr(head.size(), 8), std::string("\0\0\0\0\0\0\0\x0f", 8)) << "the domain's u64 length";
  EXPECT_EQ(bytes.substr(bytes.size() - 8), std::string(8, '\0')) << "an empty ext area";

  // As carried: the same fields, read back exactly.
  auto read = Statement::decode(s.encode());
  ASSERT_TRUE(read.isOk()) << read.error().message;
  EXPECT_EQ(read.value().signedBytes(), bytes);
  EXPECT_EQ(read.value().signature, s.signature);
  EXPECT_TRUE(read.value().verify(keys.value().publicKey).isOk());
  EXPECT_FALSE(Statement::decode(s.encode() + "x").isOk()) << "bytes left over";
  EXPECT_FALSE(Statement::decode(s.encode().substr(0, 40)).isOk()) << "cut short";
  std::string otherVersion = s.encode();
  otherVersion[0] = 2;
  EXPECT_NE(Statement::decode(otherVersion).error().message.find("update needed"), std::string::npos);
}

TEST(StatementTest, RefusesWhatTheKeyDidNotSign) {
  auto keys = utl::mlDsaGenerate();
  auto other = utl::mlDsaGenerate();
  ASSERT_TRUE(keys.isOk() && other.isOk());
  Statement s = statement();
  ASSERT_TRUE(s.sign(keys.value().privateKey).isOk());
  EXPECT_FALSE(s.verify(other.value().publicKey).isOk()) << "another key";
  Statement moved = s;
  moved.sequence += 1;
  EXPECT_FALSE(moved.verify(keys.value().publicKey).isOk()) << "another sequence";
  Statement renamed = s;
  renamed.domain = "example:other";
  EXPECT_FALSE(renamed.verify(keys.value().publicKey).isOk()) << "another domain";

  Statement unknownAlg = s;
  unknownAlg.signature[0] = 9;
  EXPECT_NE(unknownAlg.verify(keys.value().publicKey).error().message.find("update needed"), std::string::npos);

  // An ext entry is signed; a critical one this version doesn't know stops it after the signature checks.
  Statement critical = statement();
  critical.ext = pp::ExtArea::FromEntries({{0x8001, {1}}}).value();
  ASSERT_TRUE(critical.sign(keys.value().privateKey).isOk());
  EXPECT_NE(critical.verify(keys.value().publicKey).error().message.find("update needed"), std::string::npos);
  Statement plain = statement();
  plain.ext = pp::ExtArea::FromEntries({{0x0001, {1}}}).value();
  ASSERT_TRUE(plain.sign(keys.value().privateKey).isOk());
  EXPECT_TRUE(plain.verify(keys.value().publicKey).isOk()) << "an unknown entry that isn't critical is kept";
  EXPECT_TRUE(Statement::decode(plain.encode()).isOk());

  Statement nameless = statement();
  nameless.domain.clear();
  EXPECT_FALSE(nameless.sign(keys.value().privateKey).isOk());
  Statement long_ = statement();
  long_.domain.assign(Statement::MAX_DOMAIN_BYTES + 1, 'd');
  EXPECT_FALSE(long_.sign(keys.value().privateKey).isOk());
}

Leaf serviceLeaf(char id, uint64_t amount) {
  return Leaf{std::string{'\x80', id}, hashOf(id), amount};
}

TEST(LeafTest, TheLedgerFixesItsKindsKeys) {
  const std::string key = Leaf::statementKey("example:balance", 7);
  ASSERT_EQ(key.size(), 33u);
  EXPECT_EQ(key[0], '\x01');
  EXPECT_NE(key, Leaf::statementKey("example:balance", 8));
  EXPECT_NE(key, Leaf::statementKey("example:other", 7));
  const std::string claim = Leaf::claimKey(hashOf('s'), hashOf('a'));
  ASSERT_EQ(claim.size(), 33u);
  EXPECT_EQ(claim[0], '\x02');
  EXPECT_NE(claim, Leaf::claimKey(hashOf('t'), hashOf('a'))) << "the salt keeps an account's leaves apart";

  EXPECT_TRUE((Leaf{key, hashOf('c'), 0}.check().isOk()));
  EXPECT_TRUE((Leaf{claim, hashOf('c'), 5}.check().isOk()));
  EXPECT_TRUE(serviceLeaf('x', 5).check().isOk());
  EXPECT_FALSE((Leaf{std::string{'\x03', 'x'}, hashOf('c'), 0}.check().isOk())) << "kept for the ledger";
  EXPECT_FALSE((Leaf{std::string{'\x00', 'x'}, hashOf('c'), 0}.check().isOk()));
  EXPECT_FALSE((Leaf{key.substr(0, 32), hashOf('c'), 0}.check().isOk())) << "a statement's key is 33 bytes";
  EXPECT_FALSE((Leaf{key, hashOf('c').substr(1), 0}.check().isOk()));
  EXPECT_FALSE((Leaf{key, hashOf('c'), uint64_t{1} << 63}.check().isOk()));

  // A statement that names a leaf binds the key, the amount and the service's own hash.
  const std::string named = Leaf::leafStatementHash(claim, 40, 0, owned::zeros(), hashOf('o'));
  EXPECT_EQ(named.size(), 32u);
  EXPECT_NE(named, Leaf::leafStatementHash(claim, 41, 0, owned::zeros(), hashOf('o')));
  EXPECT_NE(named, Leaf::leafStatementHash(claim, 40, 0, owned::zeros(), hashOf('p')));
}

TEST(TreeTest, EveryLeafHasAPathToTheRootAndItsSum) {
  for (size_t count : {0u, 1u, 2u, 3u, 5u, 8u, 9u}) {
    std::vector<Leaf> leaves;
    uint64_t total = 0;
    for (size_t i = 0; i < count; ++i) {
      leaves.push_back(serviceLeaf(static_cast<char>('a' + i), i * 10));
      total += i * 10;
    }
    auto tree = Tree::build(leaves);
    ASSERT_TRUE(tree.isOk()) << tree.error().message;
    size_t depth = 0;
    while ((size_t{1} << depth) < count) {
      ++depth;
    }
    EXPECT_EQ(tree.value().depth(), depth) << count << " leaves";
    EXPECT_EQ(tree.value().root().sum, total);
    for (size_t i = 0; i < count; ++i) {
      const Path path = tree.value().path(i);
      ASSERT_EQ(path.siblings.size(), depth);
      auto reached = path.rootFrom(leaves[i]);
      ASSERT_TRUE(reached.isOk()) << reached.error().message;
      EXPECT_EQ(reached.value(), tree.value().root());
      auto carried = Path::decode(path.encode());
      ASSERT_TRUE(carried.isOk());
      EXPECT_EQ(carried.value().rootFrom(leaves[i]).value(), tree.value().root());

      Leaf more = leaves[i];
      more.amount += 1;
      EXPECT_NE(path.rootFrom(more).value(), tree.value().root()) << "an amount the tree doesn't hold";
    }
  }
  EXPECT_EQ(Tree::build({}).value().root(), Node::empty());
  const Leaf one = serviceLeaf('a', 3);
  EXPECT_EQ(Tree::build({one}).value().root(), (Node{one.hash(), 3})) << "one leaf is the root";
}

TEST(TreeTest, LeavesGoByKeyAndSumsStayInRange) {
  EXPECT_FALSE(Tree::build({serviceLeaf('b', 1), serviceLeaf('a', 1)}).isOk()) << "out of order";
  EXPECT_FALSE(Tree::build({serviceLeaf('a', 1), serviceLeaf('a', 2)}).isOk()) << "a key twice";
  const uint64_t most = (uint64_t{1} << 63) - 1;
  EXPECT_TRUE(Tree::build({serviceLeaf('a', most), serviceLeaf('b', 0)}).isOk());
  EXPECT_FALSE(Tree::build({serviceLeaf('a', most), serviceLeaf('b', 1)}).isOk()) << "a sum past 2^63 - 1";

  auto tree = Tree::build({serviceLeaf('a', 1), serviceLeaf('b', 2), serviceLeaf('c', 3)});
  ASSERT_TRUE(tree.isOk());
  Path past = tree.value().path(1);
  past.index = 4;
  EXPECT_FALSE(past.rootFrom(serviceLeaf('b', 2)).isOk()) << "an index past the tree";
  Path moved = tree.value().path(1);
  moved.index = 0;
  EXPECT_NE(moved.rootFrom(serviceLeaf('b', 2)).value(), tree.value().root()) << "the index is the leaf's place";
  // The empty slot is a node of its own, not a copy of its neighbour.
  EXPECT_EQ(tree.value().level(0).at(3), Node::empty());
}

// Known answers, computed apart from this code (SHA-256 over the bytes WIRE_SCHEMA states): another
// implementation of the formats checks itself against these.
TEST(FormatsTest, KnownAnswers) {
  EXPECT_EQ(hex(Leaf::statementKey("example:balance", 7)),
            "0145b5db6b0d97f786ab6be8a7781c2189102946f2317a018aa297885ece77cd24");
  const std::string claim = Leaf::claimKey(hashOf('s'), hashOf('a'));
  EXPECT_EQ(hex(claim), "02c2b1fb4e58f5956d98368d26949dde10cb82652738722f92fa4b104804ddf680");
  EXPECT_EQ(hex(Leaf::leafStatementHash(claim, 40, 0, owned::zeros(), hashOf('o'))),
            "725b8e0c81ba17043e79ad9b9bfd63dd480978250cf5fa1743256bbd129c7d06");
  EXPECT_EQ(hex(Node::empty().hash), "cdc584763ad39ba2a4ccb81f5881cc4be79b35a7477d942dc6a1373855a2cf77");
  auto tree = Tree::build({serviceLeaf('a', 0), serviceLeaf('b', 10), serviceLeaf('c', 20)});
  ASSERT_TRUE(tree.isOk());
  EXPECT_EQ(hex(tree.value().root().hash), "77daa51552afbf35fb6d35b147c7ec1a123c0e129ee6b7264eb38d3775a5f0f4");
  EXPECT_EQ(tree.value().root().sum, 30u);
}

} // namespace
} // namespace pp::ledger::program
