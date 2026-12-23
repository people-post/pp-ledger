// pp-client program's files: owned-leaf and owner's-say files, the leaves file's lines, ids and named-leaf arguments.
#include "app/ProgramFiles.h"

#include "ledger/common/Utilities.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <string>

namespace {

namespace pf = program_files;
namespace prog = pp::ledger::program;
namespace utl = pp::ledger::utl;

std::string bytes32(char c) {
  return std::string(32, c);
}

/** A file in a fresh directory of this test's own. */
std::string scratch(const std::string& name) {
  const auto dir = std::filesystem::temp_directory_path() /
                   ("pp-program-files-" + std::string(::testing::UnitTest::GetInstance()->current_test_info()->name()));
  std::filesystem::create_directories(dir);
  return (dir / name).string();
}

pf::OwnedLeafFile ownedLeaf() {
  pf::OwnedLeafFile f;
  f.ids.kind = prog::Leaf::KIND_CLAIM;
  f.ids.accountId = bytes32('a');
  f.state = bytes32('z');
  f.salt = prog::owned::saltOf(f.state);
  f.amount = 640;
  f.debited = 30;
  f.lastAuth = bytes32('l');
  f.credits = {{prog::owned::authCreditId(bytes32('p')), 50}, {prog::owned::authCreditId(bytes32('q')), 20}};
  f.creditedBefore = 600;
  f.content = bytes32('c');
  return f;
}

} // namespace

TEST(ProgramFilesTest, AnOwnedLeafFileReadsBackToTheSameLeaf) {
  const pf::OwnedLeafFile f = ownedLeaf();
  const std::string path = scratch("leaf.json");
  ASSERT_TRUE(pf::writeText(path, f.json()).isOk());
  auto back = pf::OwnedLeafFile::read(path);
  ASSERT_TRUE(back.isOk()) << back.error().message;
  EXPECT_EQ(back.value().key(), f.key());
  EXPECT_EQ(back.value().salt, f.salt) << "the salt from the chain state";
  EXPECT_EQ(back.value().leaf().value().hash(), f.leaf().value().hash());
  EXPECT_EQ(f.leaf().value().key, f.ids.keyFor(prog::owned::saltOf(bytes32('z'))));

  // The leaves file names it, and its tree opens it for a slash with the leaf's path.
  auto line = pf::leafOf("owned," + path);
  ASSERT_TRUE(line.isOk()) << line.error().message;
  auto tree = prog::Tree::build({line.value()});
  ASSERT_TRUE(tree.isOk());
  auto opened = f.opened(tree.value(), 4);
  ASSERT_TRUE(opened.isOk());
  EXPECT_EQ(opened.value().period, 4u);
  EXPECT_EQ(opened.value().credits.root().value(), f.creditTree().value().root());
  EXPECT_FALSE(f.opened(prog::Tree::build({}).value(), 4).isOk()) << "a tree without the leaf";
}

TEST(ProgramFilesTest, AnOwnedLeafFileWhoseKeyIsNotItsIdsAndSaltIsRefused) {
  const std::string path = scratch("leaf.json");
  std::string text = ownedLeaf().json();
  const std::string key = utl::hexEncode(ownedLeaf().key());
  text.replace(text.find(key), key.size(), std::string(key.size(), '0'));
  ASSERT_TRUE(pf::writeText(path, text).isOk());
  EXPECT_FALSE(pf::OwnedLeafFile::read(path).isOk());
}

TEST(ProgramFilesTest, IdsAreAClaimOrAHold) {
  auto claim = pf::idsArg("claim:" + utl::hexEncode(bytes32('a')));
  ASSERT_TRUE(claim.isOk());
  EXPECT_EQ(claim.value().kind, prog::Leaf::KIND_CLAIM);
  auto hold = pf::idsArg("hold:" + utl::hexEncode(bytes32('p')) + ":" + utl::hexEncode(bytes32('a')) + ":77");
  ASSERT_TRUE(hold.isOk());
  EXPECT_EQ(hold.value().kind, prog::Leaf::KIND_HOLD);
  EXPECT_EQ(hold.value().payerId, bytes32('p'));
  EXPECT_EQ(hold.value().expirySlot, 77u);
  EXPECT_EQ(pf::idsArg(pf::idsSpec(hold.value())).value().encode(), hold.value().encode());
  EXPECT_FALSE(pf::idsArg("claim:00").isOk());
  EXPECT_FALSE(pf::idsArg("hold:" + utl::hexEncode(bytes32('p')) + ":" + utl::hexEncode(bytes32('a'))).isOk());
}

TEST(ProgramFilesTest, WhatAStatementNamesHashesAsItsContent) {
  const std::string key = ownedLeaf().key();
  auto named = pf::namedArg(utl::hexEncode(key) + ",600,30," + utl::hexEncode(bytes32('l')) + "," +
                            utl::hexEncode(bytes32('o')));
  ASSERT_TRUE(named.isOk());
  const prog::bond::Named& n = named.value();
  EXPECT_EQ(prog::Leaf::leafStatementHash(n.key, n.amount, n.debited, n.lastAuth, n.other),
            prog::Leaf::leafStatementHash(key, 600, 30, bytes32('l'), bytes32('o')));
  EXPECT_FALSE(pf::namedArg("00,1,2").isOk());
}

TEST(ProgramFilesTest, AnOwnersSayReadsBack) {
  const auto pair = utl::mlDsaGenerate().value();
  prog::challenge::OwnerProof say;
  say.ids.accountId = utl::accountIdOf(pair.publicKey);
  say.salt = bytes32('s');
  say.authorization.series = 9;
  say.authorization.domain = "example:balance";
  say.authorization.key = say.ids.keyFor(say.salt);
  say.authorization.decrease = 10;
  say.authorization.purpose = bytes32('u');
  ASSERT_TRUE(say.authorization.sign(pair.privateKey).isOk());
  say.publicKey = pair.publicKey;
  const std::string path = scratch("say.json");
  ASSERT_TRUE(pf::writeText(path, pf::ownerSayJson(say)).isOk());
  auto back = pf::readOwnerSay(path);
  ASSERT_TRUE(back.isOk()) << back.error().message;
  EXPECT_EQ(back.value().authorization.id(), say.authorization.id());
  EXPECT_TRUE(back.value().authorization.verify(back.value().publicKey).isOk());
  EXPECT_EQ(back.value().ids.keyFor(back.value().salt), say.authorization.key);
}

TEST(ProgramFilesTest, ABondIsMadeOnlyForTheOwnersSeriesAtTheIdItNames) {
  prog::series::Terms terms;
  terms.owner = 7;
  terms.bond = 900;
  auto id = program_files::bondIdFor(terms, 7, 0);
  ASSERT_TRUE(id.isOk()) << id.error().message;
  EXPECT_EQ(id.value(), 900u) << "the id the series names";
  EXPECT_TRUE(program_files::bondIdFor(terms, 7, 900).isOk());
  EXPECT_FALSE(program_files::bondIdFor(terms, 7, 901).isOk()) << "another id: the series wouldn't name it";
  EXPECT_FALSE(program_files::bondIdFor(terms, 8, 0).isOk()) << "somebody else's series (PG045)";
  terms.bond = 0;
  EXPECT_FALSE(program_files::bondIdFor(terms, 7, 0).isOk()) << "a series with no bond";
}

TEST(ProgramFilesTest, ASettlementsShardNodesJoinUpToTheRoot) {
  // A bond's settlement takes 2^(depth − shardDepth) nodes that join up to the committed root: the nodes
  // shardDepth levels above the leaves, whatever the depth.
  for (size_t count : {1u, 2u, 5u, 8u, 9u, 33u}) {
    std::vector<prog::Leaf> leaves;
    for (size_t i = 0; i < count; ++i) {
      leaves.push_back(prog::Leaf{prog::Leaf::claimKey(std::string(32, static_cast<char>('a' + i % 26)),
                                                       std::string(31, 'x') + static_cast<char>(i)),
                                  bytes32('h'), 10 + i});
    }
    std::sort(leaves.begin(), leaves.end(), [](const prog::Leaf& a, const prog::Leaf& b) { return a.key < b.key; });
    auto tree = prog::Tree::build(leaves);
    ASSERT_TRUE(tree) << count << ": " << tree.error().message;
    const prog::Tree& t = tree.value();
    for (uint8_t shardDepth = 1; shardDepth <= 3; ++shardDepth) {
      const std::vector<prog::Node> shards = pf::shardNodes(t, shardDepth);
      if (t.depth() <= shardDepth) {
        EXPECT_TRUE(shards.empty()) << count << " leaves, shard depth " << int(shardDepth);
        continue;
      }
      ASSERT_EQ(shards.size(), size_t{1} << (t.depth() - shardDepth))
          << count << " leaves, shard depth " << int(shardDepth);
      std::vector<prog::Node> level = shards;
      while (level.size() > 1) {
        std::vector<prog::Node> above;
        for (size_t i = 0; i < level.size(); i += 2) {
          auto joined = prog::Node::join(level[i], level[i + 1]);
          ASSERT_TRUE(joined);
          above.push_back(joined.value());
        }
        level = std::move(above);
      }
      EXPECT_EQ(level.front().hash, t.root().hash) << count << " leaves, shard depth " << int(shardDepth);
      EXPECT_EQ(level.front().sum, t.root().sum);
    }
  }
}
