// A build started on blocks of another format refuses with E_BLOCK_FORMAT and leaves the files as
// they are (docs/ops/RELEASE.md § Formats by library version): blocks are not migrated, and a node
// that wiped or rewrote them would lose the old network's copy.
#include "ledger/ledger/Ledger.h"
#include "server/Beacon.h"
#include "server/Relay.h"
#include "testing/TestTempPath.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

using namespace pp::ledger;

namespace {

constexpr uint16_t OLD_FORMAT = Ledger::Block::CURRENT_VERSION - 1;

std::string readFile(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void writeFile(const std::filesystem::path& path, const std::string& bytes) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

/** Every file under `dir` with its bytes, by path relative to `dir`. */
std::map<std::string, std::string> filesUnder(const std::filesystem::path& dir) {
  std::map<std::string, std::string> files;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(dir)) {
    if (entry.is_regular_file()) {
      files[std::filesystem::relative(entry.path(), dir).generic_string()] = readFile(entry.path());
    }
  }
  return files;
}

Ledger::ChainNode makeBlock(uint64_t index) {
  Ledger::ChainNode node;
  node.block.index = index;
  node.block.timestamp = 1700000000 + static_cast<int64_t>(index);
  node.block.previousHash = "previous-" + std::to_string(index);
  node.hash = "hash-" + std::to_string(index);
  return node;
}

/**
 * A ledger at `dir` whose blocks are of the format before this build's: written by this build,
 * then each block's leading version rewritten in place, as an older build left them.
 */
void writeOldFormatLedger(const std::filesystem::path& dir, uint64_t blocks) {
  std::vector<std::string> written;
  {
    Ledger ledger;
    ASSERT_TRUE(ledger.init({dir.string(), 0}).isOk());
    for (uint64_t i = 0; i < blocks; ++i) {
      const auto node = makeBlock(i);
      ASSERT_TRUE(ledger.addBlock(node).isOk());
      written.push_back(node.block.ltsToString());
    }
    ASSERT_TRUE(ledger.commit().isOk());
  }
  size_t patched = 0;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(dir / "volumes")) {
    if (!entry.is_regular_file()) {
      continue;
    }
    std::string bytes = readFile(entry.path());
    bool changed = false;
    for (const auto& block : written) {
      for (auto at = bytes.find(block); at != std::string::npos; at = bytes.find(block, at + 1)) {
        // The version leads the block, in the archive's byte order: keep it, change the number.
        const bool bigEndian = static_cast<uint8_t>(block[1]) == (Ledger::Block::CURRENT_VERSION & 0xff);
        bytes[at] = static_cast<char>(bigEndian ? OLD_FORMAT >> 8 : OLD_FORMAT & 0xff);
        bytes[at + 1] = static_cast<char>(bigEndian ? OLD_FORMAT & 0xff : OLD_FORMAT >> 8);
        changed = true;
        ++patched;
      }
    }
    if (changed) {
      writeFile(entry.path(), bytes);
    }
  }
  ASSERT_EQ(patched, blocks) << "every block found once in the store";
}

class BlockFormatTest : public ::testing::Test {
protected:
  void SetUp() override {
    workDir_ = pp::ledger::test::uniqueTempPath("block_format_test");
    std::filesystem::remove_all(workDir_);
    std::filesystem::create_directories(workDir_);
  }
  void TearDown() override {
    std::error_code ec;
    std::filesystem::remove_all(workDir_, ec);
  }

  std::filesystem::path ledgerDir() const { return workDir_ / "ledger"; }

  void expectRefused(const pp::RoeErrorBase& error) const {
    EXPECT_NE(error.message.find("blocks of format " + std::to_string(OLD_FORMAT)), std::string::npos) << error.message;
    EXPECT_NE(error.message.find("new genesis"), std::string::npos) << error.message;
  }

  std::filesystem::path workDir_;
};

} // namespace

TEST_F(BlockFormatTest, TheLedgerRefusesOldBlocksAndLeavesThem) {
  writeOldFormatLedger(ledgerDir(), 5);
  const auto before = filesUnder(ledgerDir());

  {
    Ledger ledger;
    auto mounted = ledger.mount(ledgerDir().string());
    ASSERT_FALSE(mounted.isOk());
    EXPECT_EQ(mounted.error().code, Ledger::E_BLOCK_FORMAT);
    expectRefused(mounted.error());
  }
  EXPECT_EQ(filesUnder(ledgerDir()), before);
}

TEST_F(BlockFormatTest, ALedgerOfThisFormatMounts) {
  {
    Ledger ledger;
    ASSERT_TRUE(ledger.init({ledgerDir().string(), 0}).isOk());
    ASSERT_TRUE(ledger.addBlock(makeBlock(0)).isOk());
  }
  Ledger ledger;
  auto mounted = ledger.mount(ledgerDir().string());
  ASSERT_TRUE(mounted.isOk()) << mounted.error().message;
  EXPECT_EQ(ledger.getNextBlockId(), 1u);
}

// A relay or a miner (FollowerCore) syncing from block 0: it refuses rather than loads.
TEST_F(BlockFormatTest, AFollowerRefusesOldBlocksAndLeavesThem) {
  writeOldFormatLedger(ledgerDir(), 5);
  const auto before = filesUnder(workDir_);

  {
    Relay relay;
    relay.redirectLogger("BlockFormatTest.Relay");
    auto started = relay.init({workDir_.string(), 0, 0});
    ASSERT_FALSE(started.isOk());
    expectRefused(started.error());
  }
  EXPECT_EQ(filesUnder(workDir_), before);
}

// A follower whose start is above the blocks it holds removes them and joins fresh. Old blocks are
// refused before that: a format change must not look like a ledger too old to keep.
TEST_F(BlockFormatTest, AFollowerStartingAboveOldBlocksStillLeavesThem) {
  writeOldFormatLedger(ledgerDir(), 5);
  const auto before = filesUnder(workDir_);

  {
    Relay relay;
    relay.redirectLogger("BlockFormatTest.Relay");
    auto started = relay.init({workDir_.string(), 0, 100});
    ASSERT_FALSE(started.isOk());
    expectRefused(started.error());
  }
  EXPECT_EQ(filesUnder(workDir_), before);
}

TEST_F(BlockFormatTest, TheBeaconRefusesOldBlocksAndLeavesThem) {
  writeOldFormatLedger(ledgerDir(), 5);
  const auto before = filesUnder(workDir_);

  {
    Beacon beacon;
    beacon.redirectLogger("BlockFormatTest.Beacon");
    auto mounted = beacon.mount({workDir_.string()});
    ASSERT_FALSE(mounted.isOk());
    expectRefused(mounted.error());
  }
  EXPECT_EQ(filesUnder(workDir_), before);
}
