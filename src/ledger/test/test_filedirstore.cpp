#include "ledger/ledger/FileDirStore.h"
#include "testing/TestTempPath.h"
#include <gtest/gtest.h>
#include <algorithm>
#include <chrono>
#include <thread>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <cstring>
#include <cstdint>
#include <vector>
#include <string>

class FileDirStoreTest : public ::testing::Test {
protected:
  std::string testDir;
  pp::ledger::FileDirStore fileDirStore;
  pp::ledger::FileDirStore::InitConfig config;

  void SetUp() override {
    fileDirStore.redirectLogger("filedirstore");
    testDir = pp::ledger::test::uniqueTempPath("pp-ledger-filedirstore-test").string();

    // Clean up test directory
    std::error_code ec;
    std::filesystem::remove_all(testDir, ec);
    // Don't create the directory here - let init() do it

    config = pp::ledger::FileDirStore::InitConfig();
    config.dirPath = testDir;
    config.maxFileCount = 5;
    config.maxFileSize = 1024 * 1024; // 1MB per file
  }

  void TearDown() override {
    // Close open FileStore handles before deleting the directory (Windows).
    fileDirStore.close();
    std::error_code ec;
    std::filesystem::remove_all(testDir, ec);
  }

  // Helper to create test block data
  std::string createTestBlock(uint64_t index, size_t size = 100) {
    std::string data(size, 'A' + (index % 26));
    return data;
  }
};

// ============================================================================
// Initialization Tests
// ============================================================================

TEST_F(FileDirStoreTest, InitializesSuccessfully) {
  auto result = fileDirStore.init(config);
  EXPECT_TRUE(result.isOk());

  // Directory should exist
  EXPECT_TRUE(std::filesystem::exists(testDir));
  EXPECT_EQ(fileDirStore.getBlockCount(), 0);

  // Should fail to init again on existing directory
  pp::ledger::FileDirStore fileDirStore2;
  auto result2 = fileDirStore2.init(config);
  EXPECT_TRUE(result2.isError());
}

TEST_F(FileDirStoreTest, FailsWithInvalidConfig) {
  pp::ledger::FileDirStore::InitConfig invalidConfig;
  invalidConfig.dirPath = testDir;
  invalidConfig.maxFileCount = 0; // Invalid
  invalidConfig.maxFileSize = 1024 * 1024;

  auto result = fileDirStore.init(invalidConfig);
  EXPECT_TRUE(result.isError());
}

TEST_F(FileDirStoreTest, FailsWithSmallFileSize) {
  pp::ledger::FileDirStore::InitConfig smallConfig;
  smallConfig.dirPath = testDir;
  smallConfig.maxFileCount = 5;
  smallConfig.maxFileSize = 100; // Too small (must be at least 1MB)

  auto result = fileDirStore.init(smallConfig);
  EXPECT_TRUE(result.isError());
}

TEST_F(FileDirStoreTest, LoadsExistingIndex) {
  // First initialization and add blocks
  fileDirStore.init(config);
  auto block1 = createTestBlock(0);
  auto result1 = fileDirStore.appendBlock(block1);
  ASSERT_TRUE(result1.isOk());

  // Mount existing directory - should load existing index
  ASSERT_TRUE(fileDirStore.commit().isOk()); // a restart sees committed blocks only
  pp::ledger::FileDirStore fileDirStore2;
  fileDirStore2.redirectLogger("filedirstore2");
  auto result = fileDirStore2.mount(config.dirPath);
  EXPECT_TRUE(result.isOk());

  // Should have the block
  EXPECT_EQ(fileDirStore2.getBlockCount(), 1);
  auto readResult = fileDirStore2.readBlock(0);
  ASSERT_TRUE(readResult.isOk());
  EXPECT_EQ(readResult.value(), block1);
}

// ============================================================================
// Block Writing Tests
// ============================================================================

TEST_F(FileDirStoreTest, WritesSingleBlock) {
  fileDirStore.init(config);

  std::string blockData = "Test block data";
  auto result = fileDirStore.appendBlock(blockData);

  ASSERT_TRUE(result.isOk());
  EXPECT_EQ(result.value(), 0);
  EXPECT_EQ(fileDirStore.getBlockCount(), 1);
}

TEST_F(FileDirStoreTest, WritesMultipleBlocks) {
  fileDirStore.init(config);

  const size_t numBlocks = 10;
  std::vector<std::string> blockData;

  for (size_t i = 0; i < numBlocks; i++) {
    std::string data = createTestBlock(i);
    blockData.push_back(data);
    auto result = fileDirStore.appendBlock(data);
    ASSERT_TRUE(result.isOk()) << "Failed to add block " << i;
    EXPECT_EQ(result.value(), i);
  }

  EXPECT_EQ(fileDirStore.getBlockCount(), numBlocks);

  // Verify all blocks can be read back
  for (size_t i = 0; i < numBlocks; i++) {
    auto readResult = fileDirStore.readBlock(i);
    ASSERT_TRUE(readResult.isOk()) << "Failed to read block " << i;
    EXPECT_EQ(readResult.value(), blockData[i]);
  }
}

TEST_F(FileDirStoreTest, CreatesNewFileWhenMaxSizeReached) {
  // Use small max file size to trigger file rollover
  config.maxFileSize = 1024 * 1024; // 1MB
  fileDirStore.init(config);

  // Add blocks with large data to trigger file rollover
  // Each block will be ~200KB, so we should get ~5 blocks per file
  std::string largeData(200 * 1024, 'X'); // 200KB per block

  const size_t numBlocks = 15; // Enough to trigger multiple files

  for (size_t i = 0; i < numBlocks; i++) {
    auto result = fileDirStore.appendBlock(largeData);
    ASSERT_TRUE(result.isOk()) << "Failed to add block " << i;
  }

  EXPECT_EQ(fileDirStore.getBlockCount(), numBlocks);

  // Verify index file exists
  std::string indexFile = testDir + "/idx.dat";
  EXPECT_TRUE(std::filesystem::exists(indexFile));

  // Verify multiple block files exist
  size_t fileCount = 0;
  for (const auto& entry : std::filesystem::directory_iterator(testDir)) {
    if (entry.path().extension() == ".dat" && entry.path().filename() != "idx.dat") {
      fileCount++;
    }
  }
  EXPECT_GT(fileCount, 1); // Should have multiple files
}

TEST_F(FileDirStoreTest, StopsAtMaxFileCount) {
  config.maxFileCount = 3;
  config.maxFileSize = 1024 * 1024; // 1MB
  fileDirStore.init(config);

  // Add blocks until we reach max file count
  std::string largeData(200 * 1024, 'X'); // 200KB per block

  size_t blocksAdded = 0;
  for (size_t i = 0; i < 20; i++) { // Try to add more than max files allow
    auto result = fileDirStore.appendBlock(largeData);
    if (result.isOk()) {
      blocksAdded++;
    } else {
      // Should fail when max file count is reached
      break;
    }
  }

  // Should have added some blocks but stopped at max file count
  EXPECT_GT(blocksAdded, 0);
  EXPECT_LE(blocksAdded, config.maxFileCount * 5); // Rough estimate
}

// ============================================================================
// Block Reading Tests
// ============================================================================

TEST_F(FileDirStoreTest, ReadsBlockAcrossFiles) {
  config.maxFileSize = 1024 * 1024; // 1MB
  fileDirStore.init(config);

  // Add blocks that will span multiple files
  std::string largeData(200 * 1024, 'X');
  const size_t numBlocks = 10;

  std::vector<std::string> blockData;
  for (size_t i = 0; i < numBlocks; i++) {
    std::string data = largeData + std::to_string(i);
    blockData.push_back(data);
    auto result = fileDirStore.appendBlock(data);
    ASSERT_TRUE(result.isOk());
  }

  // Read blocks from different files
  for (size_t i = 0; i < numBlocks; i++) {
    auto readResult = fileDirStore.readBlock(i);
    ASSERT_TRUE(readResult.isOk()) << "Failed to read block " << i;
    EXPECT_EQ(readResult.value(), blockData[i]);
  }
}

TEST_F(FileDirStoreTest, ReadBlockOutOfRange) {
  fileDirStore.init(config);

  // Try to read from empty store
  auto result = fileDirStore.readBlock(0);
  EXPECT_TRUE(result.isError());

  // Add one block
  fileDirStore.appendBlock("test");

  // Try to read out of range
  auto result2 = fileDirStore.readBlock(1);
  EXPECT_TRUE(result2.isError());
}

// ============================================================================
// CanFit Tests
// ============================================================================

TEST_F(FileDirStoreTest, CanFitChecksCorrectly) {
  fileDirStore.init(config);

  // Should be able to fit data in first file
  EXPECT_TRUE(fileDirStore.canFit(100));
  EXPECT_TRUE(fileDirStore.canFit(config.maxFileSize / 2));

  // Should not be able to fit data larger than file size
  EXPECT_FALSE(fileDirStore.canFit(config.maxFileSize + 1));
}

TEST_F(FileDirStoreTest, CanFitRespectsMaxFileCount) {
  config.maxFileCount = 2;
  fileDirStore.init(config);

  // Fill up files
  std::string largeData(200 * 1024, 'X');
  for (size_t i = 0; i < 10; i++) {
    auto result = fileDirStore.appendBlock(largeData);
    if (!result.isOk()) {
      break;
    }
  }

  // Once max file count is reached, canFit should return false
  EXPECT_FALSE(fileDirStore.canFit(100));
}

// ============================================================================
// Rewind Tests
// ============================================================================

TEST_F(FileDirStoreTest, RewindToIndex) {
  fileDirStore.init(config);

  // Add multiple blocks
  const size_t numBlocks = 10;
  for (size_t i = 0; i < numBlocks; i++) {
    auto result = fileDirStore.appendBlock(createTestBlock(i));
    ASSERT_TRUE(result.isOk());
  }

  EXPECT_EQ(fileDirStore.getBlockCount(), numBlocks);

  // Rewind to middle
  auto rewindResult = fileDirStore.rewindTo(5);
  ASSERT_TRUE(rewindResult.isOk());
  EXPECT_EQ(fileDirStore.getBlockCount(), 5);

  // Verify blocks before rewind point are still readable
  for (size_t i = 0; i < 5; i++) {
    auto readResult = fileDirStore.readBlock(i);
    ASSERT_TRUE(readResult.isOk());
  }

  // Verify blocks after rewind point are gone
  auto readResult = fileDirStore.readBlock(5);
  EXPECT_TRUE(readResult.isError());
}

TEST_F(FileDirStoreTest, RewindToZero) {
  fileDirStore.init(config);

  // Add blocks
  for (size_t i = 0; i < 5; i++) {
    fileDirStore.appendBlock(createTestBlock(i));
  }

  // Rewind to zero
  auto rewindResult = fileDirStore.rewindTo(0);
  ASSERT_TRUE(rewindResult.isOk());
  EXPECT_EQ(fileDirStore.getBlockCount(), 0);
}

TEST_F(FileDirStoreTest, RewindOutOfRange) {
  fileDirStore.init(config);

  fileDirStore.appendBlock("test");

  // Try to rewind beyond block count
  auto rewindResult = fileDirStore.rewindTo(10);
  EXPECT_TRUE(rewindResult.isError());
}

// ============================================================================
// countSizeFromBlockId Tests
// ============================================================================

TEST_F(FileDirStoreTest, CountSizeFromBlockIdEmptyStore) {
  fileDirStore.init(config);
  // blockId >= getBlockCount() returns 0
  EXPECT_EQ(fileDirStore.countSizeFromBlockId(0), 0);
  EXPECT_EQ(fileDirStore.countSizeFromBlockId(1), 0);
}

TEST_F(FileDirStoreTest, CountSizeFromBlockIdSingleBlock) {
  fileDirStore.init(config);
  std::string blockData = "hello";
  auto appendResult = fileDirStore.appendBlock(blockData);
  ASSERT_TRUE(appendResult.isOk());
  EXPECT_EQ(fileDirStore.countSizeFromBlockId(0), blockData.size());
  EXPECT_EQ(fileDirStore.countSizeFromBlockId(1), 0);
  EXPECT_EQ(fileDirStore.countSizeFromBlockId(100), 0);
}

TEST_F(FileDirStoreTest, CountSizeFromBlockIdMultipleBlocksOneFile) {
  fileDirStore.init(config);
  const size_t numBlocks = 10;
  std::vector<std::string> blockData;
  uint64_t expectedTotal = 0;
  for (size_t i = 0; i < numBlocks; i++) {
    size_t sz = 50 + (i % 20); // varying sizes: 50, 51, ..., 69, 50, ...
    std::string data(sz, 'A' + static_cast<char>(i % 26));
    blockData.push_back(data);
    expectedTotal += data.size();
    auto result = fileDirStore.appendBlock(data);
    ASSERT_TRUE(result.isOk());
  }
  // From block 0: sum of all block sizes
  EXPECT_EQ(fileDirStore.countSizeFromBlockId(0), expectedTotal);
  // From block k: sum of blocks k..numBlocks-1
  for (size_t k = 0; k < numBlocks; k++) {
    uint64_t expected = 0;
    for (size_t i = k; i < numBlocks; i++) {
      expected += blockData[i].size();
    }
    EXPECT_EQ(fileDirStore.countSizeFromBlockId(k), expected) << "k=" << k;
  }
  // Past end
  EXPECT_EQ(fileDirStore.countSizeFromBlockId(numBlocks), 0);
  EXPECT_EQ(fileDirStore.countSizeFromBlockId(numBlocks + 1), 0);
}

TEST_F(FileDirStoreTest, CountSizeFromBlockIdAcrossMultipleFiles) {
  config.maxFileSize = 1024 * 1024; // 1MB
  fileDirStore.init(config);
  // Blocks large enough to span multiple files (~200KB each)
  const size_t blockPayloadSize = 200 * 1024;
  const size_t numBlocks = 10;
  std::vector<std::string> blockData;
  uint64_t expectedTotal = 0;
  for (size_t i = 0; i < numBlocks; i++) {
    std::string data(blockPayloadSize, 'A' + static_cast<char>(i % 26));
    blockData.push_back(data);
    expectedTotal += data.size();
    auto result = fileDirStore.appendBlock(data);
    ASSERT_TRUE(result.isOk());
  }
  EXPECT_EQ(fileDirStore.getBlockCount(), numBlocks);
  // From block 0: all data
  EXPECT_EQ(fileDirStore.countSizeFromBlockId(0), expectedTotal);
  // From block k: sum from k to end
  for (size_t k = 0; k < numBlocks; k++) {
    uint64_t expected = 0;
    for (size_t i = k; i < numBlocks; i++) {
      expected += blockData[i].size();
    }
    EXPECT_EQ(fileDirStore.countSizeFromBlockId(k), expected) << "k=" << k;
  }
  EXPECT_EQ(fileDirStore.countSizeFromBlockId(numBlocks), 0);
}

TEST_F(FileDirStoreTest, CountSizeFromBlockIdAfterMount) {
  fileDirStore.init(config);
  std::vector<std::string> blockData;
  const size_t numBlocks = 5;
  uint64_t expectedTotal = 0;
  for (size_t i = 0; i < numBlocks; i++) {
    std::string data = createTestBlock(i, 80);
    blockData.push_back(data);
    expectedTotal += data.size();
    fileDirStore.appendBlock(data);
  }
  ASSERT_TRUE(fileDirStore.commit().isOk()); // a restart sees committed blocks only
  pp::ledger::FileDirStore fileDirStore2;
  fileDirStore2.redirectLogger("filedirstore2");
  auto mountResult = fileDirStore2.mount(config.dirPath);
  ASSERT_TRUE(mountResult.isOk());
  EXPECT_EQ(fileDirStore2.countSizeFromBlockId(0), expectedTotal);
  EXPECT_EQ(fileDirStore2.countSizeFromBlockId(3), blockData[3].size() + blockData[4].size());
  EXPECT_EQ(fileDirStore2.countSizeFromBlockId(5), 0);
}

// ============================================================================
// Persistence Tests
// ============================================================================

TEST_F(FileDirStoreTest, PersistsAcrossRestarts) {
  // First session
  fileDirStore.init(config);
  const size_t numBlocks = 5;
  std::vector<std::string> blockData;

  for (size_t i = 0; i < numBlocks; i++) {
    std::string data = createTestBlock(i);
    blockData.push_back(data);
    fileDirStore.appendBlock(data);
  }

  // Second session - mount existing directory
  ASSERT_TRUE(fileDirStore.commit().isOk()); // a restart sees committed blocks only
  pp::ledger::FileDirStore fileDirStore2;
  fileDirStore2.redirectLogger("filedirstore2");
  fileDirStore2.mount(config.dirPath);

  EXPECT_EQ(fileDirStore2.getBlockCount(), numBlocks);

  // Verify all blocks are readable
  for (size_t i = 0; i < numBlocks; i++) {
    auto readResult = fileDirStore2.readBlock(i);
    ASSERT_TRUE(readResult.isOk());
    EXPECT_EQ(readResult.value(), blockData[i]);
  }
}

TEST_F(FileDirStoreTest, PersistsMultipleFiles) {
  config.maxFileSize = 1024 * 1024; // 1MB
  fileDirStore.init(config);

  // Add blocks that span multiple files
  std::string largeData(200 * 1024, 'X');
  const size_t numBlocks = 10;
  std::vector<std::string> blockData;

  for (size_t i = 0; i < numBlocks; i++) {
    std::string data = largeData + std::to_string(i);
    blockData.push_back(data);
    fileDirStore.appendBlock(data);
  }

  // Mount existing directory
  ASSERT_TRUE(fileDirStore.commit().isOk()); // a restart sees committed blocks only
  pp::ledger::FileDirStore fileDirStore2;
  fileDirStore2.redirectLogger("filedirstore2");
  fileDirStore2.mount(config.dirPath);

  EXPECT_EQ(fileDirStore2.getBlockCount(), numBlocks);

  // Verify all blocks across files are readable
  for (size_t i = 0; i < numBlocks; i++) {
    auto readResult = fileDirStore2.readBlock(i);
    ASSERT_TRUE(readResult.isOk());
    EXPECT_EQ(readResult.value(), blockData[i]);
  }
}

// --- Durable index (the file list) ---

// The index lists files, not blocks: an append within a file leaves it alone. It used to be
// rewritten in place on every append, so a crash mid-write left an index that would not mount.
TEST_F(FileDirStoreTest, AppendsWithinAFileLeaveTheIndexAlone) {
  ASSERT_TRUE(fileDirStore.init(config).isOk());
  ASSERT_TRUE(fileDirStore.appendBlock(createTestBlock(0)).isOk()); // creates file 1 and lists it
  const std::string index = testDir + "/idx.dat";
  const auto listed = std::filesystem::last_write_time(index);
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  for (uint64_t i = 1; i < 5; ++i) {
    ASSERT_TRUE(fileDirStore.appendBlock(createTestBlock(i)).isOk());
  }
  ASSERT_TRUE(fileDirStore.commit().isOk());
  EXPECT_EQ(std::filesystem::last_write_time(index), listed);
}

// A block file the index lists but the disk lost would shift every later block id: refused.
TEST_F(FileDirStoreTest, AMissingListedBlockFileIsRefused) {
  ASSERT_TRUE(fileDirStore.init(config).isOk());
  const std::string large(400 * 1024, 'X');
  for (int i = 0; i < 5; ++i) {
    ASSERT_TRUE(fileDirStore.appendBlock(large + std::to_string(i)).isOk());
  }
  fileDirStore.close();
  std::vector<std::filesystem::path> blockFiles;
  for (const auto& entry : std::filesystem::directory_iterator(testDir)) {
    if (entry.path().filename() != "idx.dat") {
      blockFiles.push_back(entry.path());
    }
  }
  ASSERT_GE(blockFiles.size(), 2u) << "the blocks span several files";
  std::sort(blockFiles.begin(), blockFiles.end());
  std::filesystem::remove(blockFiles.front());

  pp::ledger::FileDirStore restarted;
  restarted.redirectLogger("filedirstore2");
  auto mounted = restarted.mount(testDir);
  ASSERT_TRUE(mounted.isError());
  EXPECT_NE(mounted.error().message.find("missing"), std::string::npos) << mounted.error().message;
}

// A rewind keeps the file holding the target cut at it and deletes every later file; appends then
// continue in the kept file. Rewinding to the end is a no-op (it used to find no file there and
// drop them all).
TEST_F(FileDirStoreTest, RewindAcrossFilesDeletesTheLaterOnes) {
  ASSERT_TRUE(fileDirStore.init(config).isOk());
  const std::string large(400 * 1024, 'X');
  for (int i = 0; i < 6; ++i) {
    ASSERT_TRUE(fileDirStore.appendBlock(large + std::to_string(i)).isOk());
  }
  auto blockFiles = [&]() {
    size_t n = 0;
    for (const auto& entry : std::filesystem::directory_iterator(testDir)) {
      n += entry.path().filename() != "idx.dat" ? 1 : 0;
    }
    return n;
  };
  ASSERT_GE(blockFiles(), 3u);
  ASSERT_TRUE(fileDirStore.rewindTo(6).isOk());
  EXPECT_EQ(fileDirStore.getBlockCount(), 6u) << "rewinding to the end drops nothing";

  ASSERT_TRUE(fileDirStore.rewindTo(3).isOk());
  EXPECT_EQ(fileDirStore.getBlockCount(), 3u);
  EXPECT_EQ(blockFiles(), 2u) << "the later files are gone from disk";
  ASSERT_TRUE(fileDirStore.appendBlock("again").isOk());
  EXPECT_EQ(fileDirStore.readBlock(3).value(), "again");
  EXPECT_EQ(fileDirStore.readBlock(2).value(), large + "2");

  fileDirStore.close();
  pp::ledger::FileDirStore restarted;
  restarted.redirectLogger("filedirstore2");
  ASSERT_TRUE(restarted.mount(testDir).isOk());
  EXPECT_EQ(restarted.getBlockCount(), 4u);
  EXPECT_EQ(restarted.readBlock(3).value(), "again");
}

// --- A crash just after a rollover (review H1) ---

namespace {

/** Index entries are packed big-endian; these read and write the u64 that ends a buffer. */
uint64_t readBigEndianTail(const std::string& bytes) {
  uint64_t value = 0;
  for (size_t i = bytes.size() - sizeof(uint64_t); i < bytes.size(); ++i) {
    value = (value << 8) | static_cast<unsigned char>(bytes[i]);
  }
  return value;
}

void writeBigEndianTail(std::string& bytes, uint64_t value) {
  for (size_t i = 0; i < sizeof(uint64_t); ++i) {
    bytes[bytes.size() - 1 - i] = static_cast<char>((value >> (8 * i)) & 0xff);
  }
}

/** The directory as a crash would leave it right now (what reached its files). */
std::string snapshotDir(const std::string& dir, const std::string& suffix) {
  const std::string copy = dir + suffix;
  std::error_code ec;
  std::filesystem::remove_all(copy, ec);
  std::filesystem::copy(dir, copy, std::filesystem::copy_options::recursive);
  return copy;
}

/** 300 KB, distinct per index: three fill a 1 MB file, the fourth starts the next one. */
std::string bigBlock(uint64_t index) {
  return std::string(300 * 1024, static_cast<char>('a' + index % 26)) + std::to_string(index);
}

/** The last start id an index file lists (its last 8 bytes, little-endian), replaced by `to`. */
void replaceLastStartId(const std::string& indexPath, uint64_t from, uint64_t to) {
  std::string bytes;
  {
    std::ifstream in(indexPath, std::ios::binary);
    bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  }
  ASSERT_GE(bytes.size(), sizeof(uint64_t));
  ASSERT_EQ(readBigEndianTail(bytes), from) << "the index's last entry ends with its start id";
  writeBigEndianTail(bytes, to);
  std::ofstream out(indexPath, std::ios::binary | std::ios::trunc);
  out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

uint64_t lastStartId(const std::string& indexPath) {
  std::ifstream in(indexPath, std::ios::binary);
  std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  return bytes.size() >= sizeof(uint64_t) ? readBigEndianTail(bytes) : 0;
}

} // namespace

// The next file is numbered from the blocks before it. If some of those were never committed, a
// crash drops them; the next file must not be left numbered past them (the blocks appended again
// would land under the wrong ids). So a rollover commits the file it leaves.
TEST_F(FileDirStoreTest, ACrashAfterARolloverKeepsBlockIdsContiguous) {
  ASSERT_TRUE(fileDirStore.init(config).isOk());
  ASSERT_TRUE(fileDirStore.appendBlock(bigBlock(0)).isOk());
  ASSERT_TRUE(fileDirStore.appendBlock(bigBlock(1)).isOk());
  ASSERT_TRUE(fileDirStore.commit().isOk());
  ASSERT_TRUE(fileDirStore.appendBlock(bigBlock(2)).isOk()); // not committed
  ASSERT_TRUE(fileDirStore.appendBlock(bigBlock(3)).isOk()); // starts the second file
  ASSERT_TRUE(std::filesystem::exists(testDir + "/000002.dat"));

  const std::string crashed = snapshotDir(testDir, "-crashed");
  {
    pp::ledger::FileDirStore restarted;
    restarted.redirectLogger("filedirstore2");
    ASSERT_TRUE(restarted.mount(crashed).isOk());
    for (uint64_t i = restarted.getBlockCount(); i < 4; ++i) { // what a node syncs again
      auto appended = restarted.appendBlock(bigBlock(i));
      ASSERT_TRUE(appended.isOk()) << appended.error().message;
      EXPECT_EQ(appended.value(), i);
    }
    for (uint64_t i = 0; i < 4; ++i) {
      auto read = restarted.readBlock(i);
      ASSERT_TRUE(read.isOk()) << "block " << i << ": " << read.error().message;
      EXPECT_EQ(read.value(), bigBlock(i)) << "block " << i;
    }
    restarted.close();
  }
  std::error_code ec;
  std::filesystem::remove_all(crashed, ec);
}

// A build without that commit could already have listed a file numbered past the end of the one
// before it. The id of every stored block is its position (appends take the running count), so a
// mount numbers each file from the blocks before it, and saves the index if that changed anything.
TEST_F(FileDirStoreTest, AMountNumbersEachFileFromTheBlocksBeforeIt) {
  ASSERT_TRUE(fileDirStore.init(config).isOk());
  for (uint64_t i = 0; i < 5; ++i) { // three in the first file, two in the second
    ASSERT_TRUE(fileDirStore.appendBlock(bigBlock(i)).isOk());
  }
  fileDirStore.close();
  replaceLastStartId(testDir + "/idx.dat", 3, 8); // as the old rollover left it after a crash

  {
    pp::ledger::FileDirStore remounted;
    remounted.redirectLogger("filedirstore2");
    ASSERT_TRUE(remounted.mount(testDir).isOk());
    EXPECT_EQ(remounted.getBlockCount(), 5u);
    for (uint64_t i = 0; i < 5; ++i) {
      auto read = remounted.readBlock(i);
      ASSERT_TRUE(read.isOk()) << "block " << i << ": " << read.error().message;
      EXPECT_EQ(read.value(), bigBlock(i)) << "block " << i;
    }
    remounted.close();
  }
  EXPECT_EQ(lastStartId(testDir + "/idx.dat"), 3u) << "the repaired index is saved";
}
