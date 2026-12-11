#include "ledger/ledger/Ledger.h"
#include "testing/TestTempPath.h"
#include <gtest/gtest.h>
#include <filesystem>
#include <chrono>
#include <fstream>

using namespace pp;
using namespace pp::ledger;

class LedgerTest : public ::testing::Test {
protected:
  void SetUp() override {
    // Create a unique test directory path (but don't create the directory itself)
    testDir_ = pp::ledger::test::uniqueTempPath("ledger_test");
    cleanupTestDir();
  }

  void TearDown() override { cleanupTestDir(); }

  void cleanupTestDir() {
    std::error_code ec;
    if (std::filesystem::exists(testDir_, ec)) {
      std::filesystem::remove_all(testDir_, ec);
    }
  }

  void ensureTestDirDoesNotExist() {
    std::error_code ec;
    if (std::filesystem::exists(testDir_, ec)) {
      std::filesystem::remove_all(testDir_, ec);
    }
  }

  // `index` must be the ledger's real next block ID: Ledger::addBlock now
  // rejects any block whose index doesn't match getNextBlockId(). `label`
  // is only used to make the hash/previousHash strings distinguishable.
  Ledger::ChainNode createTestBlock(uint64_t index, const std::string& label) {
    Ledger::ChainNode block;
    block.block.index = index;
    block.block.previousHash = "prev_hash_" + label;
    block.block.timestamp = static_cast<int64_t>(std::time(nullptr));
    block.hash = "hash_" + label;
    return block;
  }

  std::filesystem::path testDir_;
};

TEST_F(LedgerTest, InitializeNewLedger) {
  ensureTestDirDoesNotExist();
  Ledger ledger;
  Ledger::InitConfig config;
  config.workDir = testDir_.string();
  config.startingBlockId = 0;

  auto result = ledger.init(config);
  ASSERT_TRUE(result.isOk()) << result.error().message;
  EXPECT_EQ(ledger.getNextBlockId(), 0);

  // Verify directory structure
  EXPECT_TRUE(std::filesystem::exists(testDir_ / "volumes"));
  EXPECT_TRUE(std::filesystem::exists(testDir_ / "ledger_index.dat"));
}

TEST_F(LedgerTest, GetCurrentBlockIdReturnsZeroWhenNoData) {
  ensureTestDirDoesNotExist();
  Ledger ledger;
  Ledger::InitConfig config;
  config.workDir = testDir_.string();
  config.startingBlockId = 0;

  auto result = ledger.init(config);
  ASSERT_TRUE(result.isOk());
  EXPECT_EQ(ledger.getNextBlockId(), 0);
}

TEST_F(LedgerTest, AddBlocksAndGetCurrentBlockId) {
  ensureTestDirDoesNotExist();
  Ledger ledger;
  Ledger::InitConfig config;
  config.workDir = testDir_.string();
  config.startingBlockId = 0;

  auto result = ledger.init(config);
  ASSERT_TRUE(result.isOk());

  // Add blocks
  for (uint64_t i = 1; i <= 5; ++i) {
    Ledger::ChainNode block = createTestBlock(ledger.getNextBlockId(), "data_" + std::to_string(i));
    auto addResult = ledger.addBlock(block);
    ASSERT_TRUE(addResult.isOk()) << addResult.error().message;
    EXPECT_EQ(ledger.getNextBlockId(), i);
  }
}

TEST_F(LedgerTest, AddBlockRejectsIndexMismatch) {
  ensureTestDirDoesNotExist();
  Ledger ledger;
  Ledger::InitConfig config;
  config.workDir = testDir_.string();
  config.startingBlockId = 0;

  auto result = ledger.init(config);
  ASSERT_TRUE(result.isOk());

  // Skipping ahead of nextBlockId (0) must be rejected.
  Ledger::ChainNode aheadBlock = createTestBlock(5, "ahead");
  auto aheadResult = ledger.addBlock(aheadBlock);
  ASSERT_FALSE(aheadResult.isOk());
  EXPECT_NE(aheadResult.error().message.find("index mismatch"), std::string::npos);
  EXPECT_EQ(ledger.getNextBlockId(), 0);

  // Add the real next block, then try to replay an already-committed index.
  Ledger::ChainNode block0 = createTestBlock(ledger.getNextBlockId(), "block0");
  ASSERT_TRUE(ledger.addBlock(block0).isOk());
  EXPECT_EQ(ledger.getNextBlockId(), 1);

  Ledger::ChainNode replay = createTestBlock(0, "replay");
  auto replayResult = ledger.addBlock(replay);
  ASSERT_FALSE(replayResult.isOk());
  EXPECT_NE(replayResult.error().message.find("index mismatch"), std::string::npos);
  EXPECT_EQ(ledger.getNextBlockId(), 1);
}

TEST_F(LedgerTest, ReopenExistingLedger) {
  // Create ledger and add blocks
  {
    ensureTestDirDoesNotExist();
    Ledger ledger;
    Ledger::InitConfig config;
    config.workDir = testDir_.string();
    config.startingBlockId = 0;

    auto result = ledger.init(config);
    ASSERT_TRUE(result.isOk());

    for (uint64_t i = 1; i <= 3; ++i) {
      Ledger::ChainNode block = createTestBlock(ledger.getNextBlockId(), "data_" + std::to_string(i));
      auto addResult = ledger.addBlock(block);
      ASSERT_TRUE(addResult.isOk());
    }
    EXPECT_EQ(ledger.getNextBlockId(), 3);
  }

  // Reopen ledger using mount()
  {
    Ledger ledger;
    auto result = ledger.mount(testDir_.string());
    ASSERT_TRUE(result.isOk());
    EXPECT_EQ(ledger.getNextBlockId(), 3);

    // Add more blocks
    for (uint64_t i = 4; i <= 5; ++i) {
      Ledger::ChainNode block = createTestBlock(ledger.getNextBlockId(), "data_" + std::to_string(i));
      auto addResult = ledger.addBlock(block);
      ASSERT_TRUE(addResult.isOk());
    }
    EXPECT_EQ(ledger.getNextBlockId(), 5);
  }
}

TEST_F(LedgerTest, CleanupWhenStartingBlockIdIsNewer) {
  // Create ledger with some blocks
  {
    ensureTestDirDoesNotExist();
    Ledger ledger;
    Ledger::InitConfig config;
    config.workDir = testDir_.string();
    config.startingBlockId = 0;

    auto result = ledger.init(config);
    ASSERT_TRUE(result.isOk());

    for (uint64_t i = 1; i <= 3; ++i) {
      Ledger::ChainNode block = createTestBlock(ledger.getNextBlockId(), "data_" + std::to_string(i));
      auto addResult = ledger.addBlock(block);
      ASSERT_TRUE(addResult.isOk());
    }
    EXPECT_EQ(ledger.getNextBlockId(), 3);
  }

  // For cleanup scenario, we need to delete and reinit with newer startingBlockId
  {
    ensureTestDirDoesNotExist();
    Ledger ledger;
    Ledger::InitConfig config;
    config.workDir = testDir_.string();
    config.startingBlockId = 10; // Newer than previous

    auto result = ledger.init(config);
    ASSERT_TRUE(result.isOk());
    EXPECT_EQ(ledger.getNextBlockId(), 10); // Should be startingBlockId (fresh init)

    // Can add new blocks
    Ledger::ChainNode block = createTestBlock(ledger.getNextBlockId(), "new_data");
    auto addResult = ledger.addBlock(block);
    ASSERT_TRUE(addResult.isOk());
    EXPECT_EQ(ledger.getNextBlockId(), 11); // startingBlockId + blockCount = 10 + 1 = 11
  }
}

TEST_F(LedgerTest, WorkOnExistingDataWhenStartingBlockIdIsOlder) {
  // Create ledger with some blocks
  {
    ensureTestDirDoesNotExist();
    Ledger ledger;
    Ledger::InitConfig config;
    config.workDir = testDir_.string();
    config.startingBlockId = 0;

    auto result = ledger.init(config);
    ASSERT_TRUE(result.isOk());

    for (uint64_t i = 1; i <= 5; ++i) {
      Ledger::ChainNode block = createTestBlock(ledger.getNextBlockId(), "data_" + std::to_string(i));
      auto addResult = ledger.addBlock(block);
      ASSERT_TRUE(addResult.isOk());
    }
    EXPECT_EQ(ledger.getNextBlockId(), 5);
  }

  // Reopen with mount() - existing data is preserved
  {
    Ledger ledger;
    auto result = ledger.mount(testDir_.string());
    ASSERT_TRUE(result.isOk());
    EXPECT_EQ(ledger.getNextBlockId(), 5); // Should keep existing data

    // Can continue adding blocks
    Ledger::ChainNode block = createTestBlock(ledger.getNextBlockId(), "data_6");
    auto addResult = ledger.addBlock(block);
    ASSERT_TRUE(addResult.isOk());
    EXPECT_EQ(ledger.getNextBlockId(), 6);
  }
}

TEST_F(LedgerTest, UpdateCheckpointsSorted) {
  ensureTestDirDoesNotExist();
  Ledger ledger;
  Ledger::InitConfig config;
  config.workDir = testDir_.string();
  config.startingBlockId = 0;

  auto result = ledger.init(config);
  ASSERT_TRUE(result.isOk());

  // Add blocks
  for (uint64_t i = 1; i <= 10; ++i) {
    Ledger::ChainNode block = createTestBlock(ledger.getNextBlockId(), "data_" + std::to_string(i));
    auto addResult = ledger.addBlock(block);
    ASSERT_TRUE(addResult.isOk());
  }

  // Update checkpoints with sorted IDs (0-based)
  std::vector<uint64_t> checkpoints = {1, 4, 7, 9};
  auto updateResult = ledger.updateCheckpoints(checkpoints);
  ASSERT_TRUE(updateResult.isOk()) << updateResult.error().message;
}

TEST_F(LedgerTest, UpdateCheckpointsNotSortedFails) {
  ensureTestDirDoesNotExist();
  Ledger ledger;
  Ledger::InitConfig config;
  config.workDir = testDir_.string();
  config.startingBlockId = 0;

  auto result = ledger.init(config);
  ASSERT_TRUE(result.isOk());

  // Add blocks
  for (uint64_t i = 1; i <= 10; ++i) {
    Ledger::ChainNode block = createTestBlock(ledger.getNextBlockId(), "data_" + std::to_string(i));
    auto addResult = ledger.addBlock(block);
    ASSERT_TRUE(addResult.isOk());
  }

  // Update checkpoints with unsorted IDs (should fail)
  std::vector<uint64_t> checkpoints = {4, 1, 7, 9};
  auto updateResult = ledger.updateCheckpoints(checkpoints);
  ASSERT_FALSE(updateResult.isOk());
  EXPECT_NE(updateResult.error().message.find("sorted"), std::string::npos);
}

TEST_F(LedgerTest, UpdateCheckpointsWithDuplicatesFails) {
  ensureTestDirDoesNotExist();
  Ledger ledger;
  Ledger::InitConfig config;
  config.workDir = testDir_.string();
  config.startingBlockId = 0;

  auto result = ledger.init(config);
  ASSERT_TRUE(result.isOk());

  // Add blocks
  for (uint64_t i = 1; i <= 10; ++i) {
    Ledger::ChainNode block = createTestBlock(ledger.getNextBlockId(), "data_" + std::to_string(i));
    auto addResult = ledger.addBlock(block);
    ASSERT_TRUE(addResult.isOk());
  }

  // Update checkpoints with duplicates (should fail)
  std::vector<uint64_t> checkpoints = {1, 4, 4, 9};
  auto updateResult = ledger.updateCheckpoints(checkpoints);
  ASSERT_FALSE(updateResult.isOk());
  EXPECT_NE(updateResult.error().message.find("duplicate"), std::string::npos);
}

TEST_F(LedgerTest, UpdateCheckpointsExceedingCurrentBlockIdFails) {
  ensureTestDirDoesNotExist();
  Ledger ledger;
  Ledger::InitConfig config;
  config.workDir = testDir_.string();
  config.startingBlockId = 0;

  auto result = ledger.init(config);
  ASSERT_TRUE(result.isOk());

  // Add blocks
  for (uint64_t i = 1; i <= 5; ++i) {
    Ledger::ChainNode block = createTestBlock(ledger.getNextBlockId(), "data_" + std::to_string(i));
    auto addResult = ledger.addBlock(block);
    ASSERT_TRUE(addResult.isOk());
  }

  // Update checkpoints with ID exceeding current (should fail)
  std::vector<uint64_t> checkpoints = {1, 3, 9}; // 9 > 4 (current block ID)
  auto updateResult = ledger.updateCheckpoints(checkpoints);
  ASSERT_FALSE(updateResult.isOk());
  EXPECT_NE(updateResult.error().message.find("exceeds"), std::string::npos);
}

TEST_F(LedgerTest, UpdateCheckpointsWithOverlappingDataMatches) {
  ensureTestDirDoesNotExist();
  Ledger ledger;
  Ledger::InitConfig config;
  config.workDir = testDir_.string();
  config.startingBlockId = 0;

  auto result = ledger.init(config);
  ASSERT_TRUE(result.isOk());

  // Add blocks
  for (uint64_t i = 1; i <= 10; ++i) {
    Ledger::ChainNode block = createTestBlock(ledger.getNextBlockId(), "data_" + std::to_string(i));
    auto addResult = ledger.addBlock(block);
    ASSERT_TRUE(addResult.isOk());
  }

  // Set initial checkpoints
  std::vector<uint64_t> checkpoints1 = {1, 4, 7};
  auto updateResult1 = ledger.updateCheckpoints(checkpoints1);
  ASSERT_TRUE(updateResult1.isOk());

  // Update with overlapping data that matches
  std::vector<uint64_t> checkpoints2 = {1, 4, 7, 9};
  auto updateResult2 = ledger.updateCheckpoints(checkpoints2);
  ASSERT_TRUE(updateResult2.isOk());
}

TEST_F(LedgerTest, UpdateCheckpointsWithOverlappingDataMismatchFails) {
  ensureTestDirDoesNotExist();
  Ledger ledger;
  Ledger::InitConfig config;
  config.workDir = testDir_.string();
  config.startingBlockId = 0;

  auto result = ledger.init(config);
  ASSERT_TRUE(result.isOk());

  // Add blocks
  for (uint64_t i = 1; i <= 10; ++i) {
    Ledger::ChainNode block = createTestBlock(ledger.getNextBlockId(), "data_" + std::to_string(i));
    auto addResult = ledger.addBlock(block);
    ASSERT_TRUE(addResult.isOk());
  }

  // Set initial checkpoints
  std::vector<uint64_t> checkpoints1 = {1, 4, 7};
  auto updateResult1 = ledger.updateCheckpoints(checkpoints1);
  ASSERT_TRUE(updateResult1.isOk());

  // Update with overlapping data that doesn't match (should fail)
  std::vector<uint64_t> checkpoints2 = {1, 5, 7, 9}; // 5 != 4
  auto updateResult2 = ledger.updateCheckpoints(checkpoints2);
  ASSERT_FALSE(updateResult2.isOk());
  EXPECT_NE(updateResult2.error().message.find("mismatch"), std::string::npos);
}

TEST_F(LedgerTest, CheckpointsPersistAcrossReopens) {
  // Create ledger and set checkpoints
  {
    ensureTestDirDoesNotExist();
    Ledger ledger;
    Ledger::InitConfig config;
    config.workDir = testDir_.string();
    config.startingBlockId = 0;

    auto result = ledger.init(config);
    ASSERT_TRUE(result.isOk());

    // Add blocks
    for (uint64_t i = 1; i <= 10; ++i) {
      Ledger::ChainNode block = createTestBlock(ledger.getNextBlockId(), "data_" + std::to_string(i));
      auto addResult = ledger.addBlock(block);
      ASSERT_TRUE(addResult.isOk());
    }

    // Set checkpoints
    std::vector<uint64_t> checkpoints = {1, 4, 7, 9};
    auto updateResult = ledger.updateCheckpoints(checkpoints);
    ASSERT_TRUE(updateResult.isOk());
  }

  // Reopen and verify checkpoints persist
  {
    Ledger ledger;
    auto result = ledger.mount(testDir_.string());
    ASSERT_TRUE(result.isOk());

    // Update with same checkpoints (should succeed)
    std::vector<uint64_t> checkpoints = {1, 4, 7, 9};
    auto updateResult = ledger.updateCheckpoints(checkpoints);
    ASSERT_TRUE(updateResult.isOk());

    // Can extend checkpoints
    std::vector<uint64_t> extendedCheckpoints = {1, 4, 7, 9};
    auto extendResult = ledger.updateCheckpoints(extendedCheckpoints);
    ASSERT_TRUE(extendResult.isOk());
  }
}

TEST_F(LedgerTest, ReadBlockSuccessfully) {
  ensureTestDirDoesNotExist();
  Ledger ledger;
  Ledger::InitConfig config;
  config.workDir = testDir_.string();
  config.startingBlockId = 0;

  auto result = ledger.init(config);
  ASSERT_TRUE(result.isOk());

  // Add test blocks
  std::vector<Ledger::ChainNode> testBlocks;
  for (uint64_t i = 1; i <= 5; ++i) {
    Ledger::ChainNode block = createTestBlock(ledger.getNextBlockId(), "data_" + std::to_string(i));
    testBlocks.push_back(block);
    auto addResult = ledger.addBlock(block);
    ASSERT_TRUE(addResult.isOk());
  }

  // Read back blocks and verify (0-based IDs)
  for (uint64_t i = 0; i < 5; ++i) {
    auto readResult = ledger.readBlock(i);
    ASSERT_TRUE(readResult.isOk()) << "Failed to read block " << i << ": " << readResult.error().message;

    const Ledger::ChainNode& readBlock = readResult.value();
    EXPECT_EQ(readBlock.block.index, testBlocks[i].block.index);
    EXPECT_EQ(readBlock.hash, testBlocks[i].hash);
    EXPECT_EQ(readBlock.block.previousHash, testBlocks[i].block.previousHash);
  }
}

TEST_F(LedgerTest, ReadBlockWithInvalidIdFails) {
  ensureTestDirDoesNotExist();
  Ledger ledger;
  Ledger::InitConfig config;
  config.workDir = testDir_.string();
  config.startingBlockId = 0;

  auto result = ledger.init(config);
  ASSERT_TRUE(result.isOk());

  // Add some blocks
  for (uint64_t i = 1; i <= 3; ++i) {
    Ledger::ChainNode block = createTestBlock(ledger.getNextBlockId(), "data_" + std::to_string(i));
    auto addResult = ledger.addBlock(block);
    ASSERT_TRUE(addResult.isOk());
  }

  // Try to read block beyond current (ID 10 > 2)
  auto readResult10 = ledger.readBlock(10);
  ASSERT_FALSE(readResult10.isOk());
  EXPECT_NE(readResult10.error().message.find("exceeds"), std::string::npos);
}

TEST_F(LedgerTest, ReadBlockFromEmptyLedgerFails) {
  ensureTestDirDoesNotExist();
  Ledger ledger;
  Ledger::InitConfig config;
  config.workDir = testDir_.string();
  config.startingBlockId = 0;

  auto result = ledger.init(config);
  ASSERT_TRUE(result.isOk());

  // Try to read from empty ledger
  auto readResult = ledger.readBlock(0);
  ASSERT_FALSE(readResult.isOk());
  EXPECT_NE(readResult.error().message.find("exceeds"), std::string::npos);
}

TEST_F(LedgerTest, ReadBlockAfterReopen) {
  // Create ledger and add blocks
  {
    ensureTestDirDoesNotExist();
    Ledger ledger;
    Ledger::InitConfig config;
    config.workDir = testDir_.string();
    config.startingBlockId = 0;

    auto result = ledger.init(config);
    ASSERT_TRUE(result.isOk());

    for (uint64_t i = 1; i <= 5; ++i) {
      Ledger::ChainNode block = createTestBlock(ledger.getNextBlockId(), "data_" + std::to_string(i));
      auto addResult = ledger.addBlock(block);
      ASSERT_TRUE(addResult.isOk());
    }
  }

  // Reopen ledger and read blocks
  {
    Ledger ledger;
    auto result = ledger.mount(testDir_.string());
    ASSERT_TRUE(result.isOk());

    // Read blocks after reopening (0-based IDs)
    for (uint64_t i = 0; i < 5; ++i) {
      auto readResult = ledger.readBlock(i);
      ASSERT_TRUE(readResult.isOk()) << "Failed to read block " << i << " after reopen: " << readResult.error().message;

      const Ledger::ChainNode& readBlock = readResult.value();
      EXPECT_EQ(readBlock.block.index, i);
    }
  }
}

TEST_F(LedgerTest, CleanupWhenStartingBlockIdGreaterThanExistingNextBlockId) {
  // Create ledger with startingBlockId = 10 and add some blocks
  {
    ensureTestDirDoesNotExist();
    Ledger ledger;
    Ledger::InitConfig config;
    config.workDir = testDir_.string();
    config.startingBlockId = 10;

    auto result = ledger.init(config);
    ASSERT_TRUE(result.isOk());

    // Add 3 blocks, so nextBlockId = 10 + 3 = 13
    for (uint64_t i = 1; i <= 3; ++i) {
      Ledger::ChainNode block = createTestBlock(ledger.getNextBlockId(), "data_" + std::to_string(i));
      auto addResult = ledger.addBlock(block);
      ASSERT_TRUE(addResult.isOk());
    }
    EXPECT_EQ(ledger.getNextBlockId(), 13); // startingBlockId + blockCount = 10 + 3
  }

  // Reopen with startingBlockId = 15, which is > existingNextBlockId (13)
  // Should trigger cleanup
  {
    ensureTestDirDoesNotExist();
    Ledger ledger;
    Ledger::InitConfig config;
    config.workDir = testDir_.string();
    config.startingBlockId = 15; // Greater than existing nextBlockId (13)

    auto result = ledger.init(config);
    ASSERT_TRUE(result.isOk());
    EXPECT_EQ(ledger.getNextBlockId(), 15); // Should be startingBlockId (no blocks after cleanup)

    // Verify old data is gone - should have 0 blocks
    uint64_t blockCount = 0;
    for (uint64_t i = 10; i < 13; ++i) {
      auto readResult = ledger.readBlock(i);
      if (readResult.isOk()) {
        blockCount++;
      }
    }
    EXPECT_EQ(blockCount, 0); // Old blocks should be cleaned up
  }
}

TEST_F(LedgerTest, PreserveExistingStartingBlockIdWhenNotCleaningUp) {
  // Create ledger with startingBlockId = 5 and add some blocks
  {
    ensureTestDirDoesNotExist();
    Ledger ledger;
    Ledger::InitConfig config;
    config.workDir = testDir_.string();
    config.startingBlockId = 5;

    auto result = ledger.init(config);
    ASSERT_TRUE(result.isOk());

    // Add 2 blocks, so nextBlockId = 5 + 2 = 7
    for (uint64_t i = 1; i <= 2; ++i) {
      Ledger::ChainNode block = createTestBlock(ledger.getNextBlockId(), "data_" + std::to_string(i));
      auto addResult = ledger.addBlock(block);
      ASSERT_TRUE(addResult.isOk());
    }
    EXPECT_EQ(ledger.getNextBlockId(), 7);
  }

  // Reopen with mount() - preserves existing startingBlockId
  {
    Ledger ledger;
    auto result = ledger.mount(testDir_.string());
    ASSERT_TRUE(result.isOk());
    // Should preserve existing startingBlockId (5), so nextBlockId = 5 + 2 = 7
    EXPECT_EQ(ledger.getNextBlockId(), 7);

    // Verify existing blocks are still accessible
    auto readResult1 = ledger.readBlock(5);
    ASSERT_TRUE(readResult1.isOk());
    EXPECT_EQ(readResult1.value().block.index, 5);

    auto readResult2 = ledger.readBlock(6);
    ASSERT_TRUE(readResult2.isOk());
    EXPECT_EQ(readResult2.value().block.index, 6);

    // Add a new block - should get ID 7 (nextBlockId)
    Ledger::ChainNode block = createTestBlock(ledger.getNextBlockId(), "data_3");
    auto addResult = ledger.addBlock(block);
    ASSERT_TRUE(addResult.isOk());
    EXPECT_EQ(ledger.getNextBlockId(), 8); // 5 + 3 = 8
  }
}

TEST_F(LedgerTest, PreserveExistingStartingBlockIdWhenEqual) {
  // Create ledger with startingBlockId = 20 and add some blocks
  {
    ensureTestDirDoesNotExist();
    Ledger ledger;
    Ledger::InitConfig config;
    config.workDir = testDir_.string();
    config.startingBlockId = 20;

    auto result = ledger.init(config);
    ASSERT_TRUE(result.isOk());

    // Add 4 blocks, so nextBlockId = 20 + 4 = 24
    for (uint64_t i = 1; i <= 4; ++i) {
      Ledger::ChainNode block = createTestBlock(ledger.getNextBlockId(), "data_" + std::to_string(i));
      auto addResult = ledger.addBlock(block);
      ASSERT_TRUE(addResult.isOk());
    }
    EXPECT_EQ(ledger.getNextBlockId(), 24);
  }

  // Reopen with mount() - preserves existing startingBlockId
  {
    Ledger ledger;
    auto result = ledger.mount(testDir_.string());
    ASSERT_TRUE(result.isOk());
    // Should preserve existing startingBlockId (20), so nextBlockId = 20 + 4 = 24
    EXPECT_EQ(ledger.getNextBlockId(), 24);

    // Verify existing blocks are still accessible
    for (uint64_t i = 20; i < 24; ++i) {
      auto readResult = ledger.readBlock(i);
      ASSERT_TRUE(readResult.isOk()) << "Failed to read block " << i;
    }
  }
}

TEST_F(LedgerTest, StartingBlockIdPreservedWithNonZeroStartingBlockId) {
  // Create ledger with startingBlockId = 100
  {
    ensureTestDirDoesNotExist();
    Ledger ledger;
    Ledger::InitConfig config;
    config.workDir = testDir_.string();
    config.startingBlockId = 100;

    auto result = ledger.init(config);
    ASSERT_TRUE(result.isOk());
    EXPECT_EQ(ledger.getNextBlockId(), 100); // No blocks yet

    // Add 5 blocks
    for (uint64_t i = 1; i <= 5; ++i) {
      Ledger::ChainNode block = createTestBlock(ledger.getNextBlockId(), "data_" + std::to_string(i));
      auto addResult = ledger.addBlock(block);
      ASSERT_TRUE(addResult.isOk());
    }
    EXPECT_EQ(ledger.getNextBlockId(), 105); // 100 + 5
  }

  // Reopen with mount() - should preserve existing startingBlockId
  {
    Ledger ledger;
    auto result = ledger.mount(testDir_.string());
    ASSERT_TRUE(result.isOk());
    // Should preserve startingBlockId = 100, so nextBlockId = 100 + 5 = 105
    EXPECT_EQ(ledger.getNextBlockId(), 105);

    // Verify blocks are accessible with correct IDs
    auto readResult = ledger.readBlock(100);
    ASSERT_TRUE(readResult.isOk());
    EXPECT_EQ(readResult.value().block.index, 100);

    auto readResult2 = ledger.readBlock(104);
    ASSERT_TRUE(readResult2.isOk());
    EXPECT_EQ(readResult2.value().block.index, 104);
  }
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}

// --- Commit policy: what a crash keeps ---

namespace {

/** The ledger directory as a crash would leave it right now (what reached its files). */
std::filesystem::path snapshotDir(const std::filesystem::path& dir, const std::string& suffix) {
  std::filesystem::path copy = dir;
  copy += suffix;
  std::error_code ec;
  std::filesystem::remove_all(copy, ec);
  std::filesystem::copy(dir, copy, std::filesystem::copy_options::recursive);
  return copy;
}

uint64_t nextBlockIdAfterCrash(const std::filesystem::path& dir, const std::string& suffix) {
  const auto copy = snapshotDir(dir, suffix);
  uint64_t next = 0;
  {
    Ledger restarted;
    EXPECT_TRUE(restarted.mount(copy.string()).isOk());
    next = restarted.getNextBlockId();
  }
  std::error_code ec;
  std::filesystem::remove_all(copy, ec);
  return next;
}

} // namespace

// A block is durable once committed: by the policy (every block for the beacon, which signs what
// it commits; batches for relays and miners) or by commit(). A crash loses only what follows.
TEST_F(LedgerTest, ACrashKeepsCommittedBlocksOnly) {
  ensureTestDirDoesNotExist();
  Ledger ledger;
  Ledger::InitConfig config;
  config.workDir = testDir_.string();
  ASSERT_TRUE(ledger.init(config).isOk());
  Ledger::CommitPolicy batches;
  batches.maxUncommittedBlocks = 3;
  batches.maxUncommittedAge = std::chrono::hours(1);
  ledger.setCommitPolicy(batches);

  ASSERT_TRUE(ledger.addBlock(createTestBlock(0, "a")).isOk());
  ASSERT_TRUE(ledger.addBlock(createTestBlock(1, "b")).isOk());
  EXPECT_EQ(nextBlockIdAfterCrash(testDir_, "-crash1"), 0u) << "two appended, none committed yet";
  ASSERT_TRUE(ledger.addBlock(createTestBlock(2, "c")).isOk());
  EXPECT_EQ(nextBlockIdAfterCrash(testDir_, "-crash2"), 3u) << "the third append commits the batch";

  ledger.setCommitPolicy(Ledger::CommitPolicy::everyBlock());
  ASSERT_TRUE(ledger.addBlock(createTestBlock(3, "d")).isOk());
  EXPECT_EQ(nextBlockIdAfterCrash(testDir_, "-crash3"), 4u) << "every block, as the beacon commits";

  ledger.setCommitPolicy(batches);
  ASSERT_TRUE(ledger.addBlock(createTestBlock(4, "e")).isOk());
  ASSERT_TRUE(ledger.commit().isOk());
  EXPECT_EQ(nextBlockIdAfterCrash(testDir_, "-crash4"), 5u) << "an explicit commit";
}

// --- Rewind (beacon-authority bp1) ---

// A rewind drops the blocks from a height on, with the checkpoints among them, durably; appending
// continues from there.
TEST_F(LedgerTest, RewindDropsBlocksAndCheckpointsDurably) {
  ensureTestDirDoesNotExist();
  Ledger ledger;
  Ledger::InitConfig config;
  config.workDir = testDir_.string();
  ASSERT_TRUE(ledger.init(config).isOk());
  for (uint64_t i = 0; i < 6; ++i) {
    ASSERT_TRUE(ledger.addBlock(createTestBlock(i, "v1-" + std::to_string(i))).isOk());
  }
  ASSERT_TRUE(ledger.updateCheckpoints({1, 4}).isOk());

  EXPECT_FALSE(ledger.rewindTo(7).isOk()) << "not forward";
  ASSERT_TRUE(ledger.rewindTo(3).isOk());
  EXPECT_EQ(ledger.getNextBlockId(), 3u);
  EXPECT_EQ(ledger.readLastBlock().value().block.index, 2u);
  EXPECT_EQ(nextBlockIdAfterCrash(testDir_, "-rewound"), 3u) << "durable";
  ASSERT_TRUE(ledger.addBlock(createTestBlock(3, "v2-3")).isOk());
  ASSERT_TRUE(ledger.addBlock(createTestBlock(4, "v2-4")).isOk());
  ASSERT_TRUE(ledger.addBlock(createTestBlock(5, "v2-5")).isOk());
  ASSERT_TRUE(ledger.commit().isOk());
  EXPECT_EQ(ledger.readBlock(3).value().hash, createTestBlock(3, "v2-3").hash);
  EXPECT_TRUE(ledger.updateCheckpoints({1, 5}).isOk()) << "checkpoint 4 went with its block";
  EXPECT_TRUE(ledger.rewindTo(6).isOk()) << "at the tip: nothing to drop";
}

TEST_F(LedgerTest, RewindRefusesTheBlocksBeforeItsStart) {
  ensureTestDirDoesNotExist();
  Ledger ledger;
  Ledger::InitConfig config;
  config.workDir = testDir_.string();
  config.startingBlockId = 10;
  ASSERT_TRUE(ledger.init(config).isOk());
  ASSERT_TRUE(ledger.addBlock(createTestBlock(10, "a")).isOk());
  EXPECT_FALSE(ledger.rewindTo(9).isOk());
  EXPECT_TRUE(ledger.rewindTo(10).isOk());
  EXPECT_EQ(ledger.getNextBlockId(), 10u);
}

// --- A block read back is the block asked for (review H1) ---

// The store returns whatever sits at a position. If that is not the block asked for (a fault that
// numbered the store wrongly), readBlock says so instead of handing back another block.
TEST_F(LedgerTest, ReadBlockRefusesABlockWithAnotherIndex) {
  ensureTestDirDoesNotExist();
  std::filesystem::path other = testDir_;
  other += "-other";
  std::error_code ec;
  std::filesystem::remove_all(other, ec);
  {
    Ledger a; // blocks 0, 1, 2
    ASSERT_TRUE(a.init({testDir_.string(), 0}).isOk());
    Ledger b; // blocks 1, 2, 3: the same positions hold the next block
    ASSERT_TRUE(b.init({other.string(), 1}).isOk());
    for (uint64_t i = 0; i < 3; ++i) {
      ASSERT_TRUE(a.addBlock(createTestBlock(i, "a" + std::to_string(i))).isOk());
      ASSERT_TRUE(b.addBlock(createTestBlock(i + 1, "b" + std::to_string(i + 1))).isOk());
    }
  }
  std::filesystem::remove_all(testDir_ / "volumes", ec);
  std::filesystem::copy(other / "volumes", testDir_ / "volumes", std::filesystem::copy_options::recursive);

  Ledger mounted;
  ASSERT_TRUE(mounted.mount(testDir_.string()).isOk());
  auto read = mounted.readBlock(0);
  ASSERT_FALSE(read.isOk()) << "handed back block " << read.value().block.index << " for block 0";
  EXPECT_NE(read.error().message.find("index"), std::string::npos) << read.error().message;
  std::filesystem::remove_all(other, ec);
}
