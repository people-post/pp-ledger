#include "ledger/ledger/FileDirStore.h"
#include "ledger/ledger/FileStore.h"
#include "ledger/common/BinaryPack.hpp"
#include "common/Serialize.hpp"
#include "common/Logger.h"
#include "common/FileSync.h"
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace pp::ledger {

FileDirStore::FileDirStore() {}

FileDirStore::~FileDirStore() {
  close();
}

void FileDirStore::close() {
  if (auto committed = commit(); !committed) {
    log().error << "Failed to commit on close: " << committed.error().message;
  }
  fileInfoMap_.clear();
  fileIdOrder_.clear();
  totalBlockCount_ = 0;
  currentFileId_ = 0;
  indexFilePath_.clear();
  config_ = {};
}

FileDirStore::Roe<void> FileDirStore::init(const InitConfig& config) {
  auto sizeResult = validateMinFileSize(config.maxFileSize);
  if (!sizeResult.isOk()) {
    return sizeResult;
  }

  if (config.maxFileCount == 0) {
    return Error("Max file count must be greater than 0");
  }

  config_.dirPath = config.dirPath;
  config_.maxFileCount = config.maxFileCount;
  config_.maxFileSize = config.maxFileSize;
  currentFileId_ = 0;
  indexFilePath_ = getIndexFilePath(config.dirPath);
  fileInfoMap_.clear();
  fileIdOrder_.clear();
  totalBlockCount_ = 0;

  // Verify index file does NOT exist (fresh initialization)
  if (std::filesystem::exists(indexFilePath_)) {
    return Error("Index file already exists: " + indexFilePath_ + ". Use mount() to load existing directory.");
  }

  // Create directory if it doesn't exist
  auto dirResult = ensureDirectory(config.dirPath);
  if (!dirResult.isOk()) {
    return dirResult;
  }

  // Create empty index file to mark directory as initialized
  if (!saveIndex()) {
    return Error("Failed to create index file");
  }
  // The directory itself is a new entry in its parent.
  const std::string parent = std::filesystem::path(config.dirPath).parent_path().string();
  if (auto synced = utl::syncDirectory(parent.empty() ? std::string(".") : parent); !synced) {
    return Error(synced.error().message);
  }

  log().info << "FileDirStore initialized at " << config_.dirPath << " (maxFileCount: " << config_.maxFileCount
             << ", maxFileSize: " << config_.maxFileSize << ")";

  return {};
}

FileDirStore::Roe<void> FileDirStore::mount(const std::string& dirPath) {
  // Verify directory exists (mounting existing directory)
  if (!std::filesystem::exists(dirPath)) {
    return Error("Directory does not exist: " + dirPath + ". Use init() to create new directory.");
  }

  config_.dirPath = dirPath;
  currentFileId_ = 0;
  indexFilePath_ = getIndexFilePath(config_.dirPath);
  fileInfoMap_.clear();
  fileIdOrder_.clear();
  totalBlockCount_ = 0;

  if (!std::filesystem::exists(indexFilePath_)) {
    return Error("Index file does not exist: " + indexFilePath_);
  }

  // Load index (this will also load maxFileCount and maxFileSize from the index file)
  if (!loadIndex()) {
    return Error("Failed to load index file");
  }

  // Validate the loaded config values
  auto sizeResult = validateMinFileSize(config_.maxFileSize);
  if (!sizeResult.isOk()) {
    return sizeResult;
  }

  if (config_.maxFileCount == 0) {
    return Error("Invalid max file count loaded from index: " + std::to_string(config_.maxFileCount));
  }

  log().info << "Loaded index with " << fileInfoMap_.size() << " files";
  updateCurrentFileId();

  auto openResult = openExistingBlockFiles();
  if (!openResult.isOk()) {
    return openResult;
  }

  if (renumberFiles() && !saveIndex()) {
    return Error("Failed to save the index after renumbering its files");
  }

  recalculateTotalBlockCount();

  log().info << "FileDirStore mounted from " << config_.dirPath << " with " << fileInfoMap_.size() << " files and "
             << totalBlockCount_ << " blocks";

  return {};
}

bool FileDirStore::canFit(uint64_t size) const {
  // First check if the data can fit in a single file at all
  // FileStore's canFit accounts for header (24 bytes: 4+2+2+8+8) and size prefix (8 bytes)
  // So the maximum data size that can fit is maxFileSize - 24 - 8 = maxFileSize - 32
  // But to be safe, we check if size > maxFileSize, which definitely won't fit
  if (size > config_.maxFileSize) {
    return false; // Data is too large to fit in any single file
  }

  // Check if we can add another file
  if (fileInfoMap_.size() >= config_.maxFileCount) {
    return false;
  }

  // Check if current file can fit the data
  if (!fileInfoMap_.empty()) {
    auto it = fileInfoMap_.find(currentFileId_);
    if (it != fileInfoMap_.end() && it->second.blockFile) {
      if (it->second.blockFile->canFit(size)) {
        return true;
      }
      // Current file can't fit, but we can create a new one if under limit
      return fileInfoMap_.size() < config_.maxFileCount;
    }
  }

  // No files yet, can always create first file (if data fits)
  return true;
}

uint64_t FileDirStore::getBlockCount() const {
  return totalBlockCount_;
}

FileDirStore::Roe<std::string> FileDirStore::readBlock(uint64_t index) const {
  auto [fileId, indexWithinFile] = findBlockFile(index);
  if (fileId == 0 && indexWithinFile == 0 && index != 0) {
    return Error("Block " + std::to_string(index) + " not found");
  }

  // Get the block file
  auto it = fileInfoMap_.find(fileId);
  if (it == fileInfoMap_.end() || !it->second.blockFile) {
    // Try to open the file
    FileDirStore* nonConstThis = const_cast<FileDirStore*>(this);
    FileStore* blockFile = nonConstThis->getBlockFile(fileId);
    if (!blockFile) {
      return Error("Block file " + std::to_string(fileId) + " not found");
    }
    it = fileInfoMap_.find(fileId);
  }

  // Read block using FileStore's index-based read
  auto readResult = it->second.blockFile->readBlock(indexWithinFile);
  if (!readResult.isOk()) {
    return Error("Failed to read block " + std::to_string(index) + ": " + readResult.error().message);
  }

  return readResult.value();
}

uint64_t FileDirStore::countSizeFromBlockId(uint64_t blockId) const {
  if (blockId >= totalBlockCount_) {
    return 0;
  }
  auto [fileId, indexWithinFile] = findBlockFile(blockId);
  if (fileId == 0 && indexWithinFile == 0 && blockId != 0) {
    return 0;
  }
  FileDirStore* self = const_cast<FileDirStore*>(this);
  uint64_t total = 0;

  // Sum sizes in the file containing blockId, from indexWithinFile to end
  FileStore* blockFile = self->getBlockFile(fileId);
  if (!blockFile) {
    return 0;
  }
  uint64_t blockCountInFile = blockFile->getBlockCount();
  for (uint64_t i = indexWithinFile; i < blockCountInFile; ++i) {
    auto sizeResult = blockFile->getBlockSize(i);
    if (!sizeResult.isOk()) {
      return 0;
    }
    total += sizeResult.value();
  }

  // Sum sizes in all subsequent files (in fileIdOrder_ order)
  auto orderIt = std::find(fileIdOrder_.begin(), fileIdOrder_.end(), fileId);
  if (orderIt != fileIdOrder_.end()) {
    ++orderIt;
    for (; orderIt != fileIdOrder_.end(); ++orderIt) {
      uint32_t fid = *orderIt;
      FileStore* f = self->getBlockFile(fid);
      if (!f) {
        return 0;
      }
      uint64_t n = f->getBlockCount();
      for (uint64_t i = 0; i < n; ++i) {
        auto sizeResult = f->getBlockSize(i);
        if (!sizeResult.isOk()) {
          return 0;
        }
        total += sizeResult.value();
      }
    }
  }
  return total;
}

FileDirStore::Roe<uint64_t> FileDirStore::appendBlock(const std::string& block) {
  // Get active block file for writing
  FileStore* blockFile = getActiveBlockFile(block.size());
  if (!blockFile) {
    log().error << "Failed to get active block file";
    return Error("Failed to get active block file");
  }

  // Write data to the file (FileStore handles size prefix)
  auto result = blockFile->appendBlock(block);
  if (!result.isOk()) {
    log().error << "Failed to write block to file";
    return Error("Failed to write block to file: " + result.error().message);
  }

  // Update total block count
  totalBlockCount_++;

  log().debug << "Wrote block " << totalBlockCount_ - 1 << " to file " << currentFileId_ << " (size: " << block.size()
              << " bytes, total blocks: " << totalBlockCount_ << ")";

  return totalBlockCount_ - 1;
}

FileDirStore::Roe<void> FileDirStore::commit() {
  for (uint32_t fileId : fileIdOrder_) {
    auto it = fileInfoMap_.find(fileId);
    if (it == fileInfoMap_.end() || !it->second.blockFile || !it->second.blockFile->hasUncommitted()) {
      continue;
    }
    if (auto committed = it->second.blockFile->commit(); !committed) {
      return Error("Failed to commit block file " + std::to_string(fileId) + ": " + committed.error().message);
    }
  }
  return {};
}

FileDirStore::Roe<void> FileDirStore::rewindTo(uint64_t index) {
  if (index > totalBlockCount_) {
    return Error("Cannot rewind to index " + std::to_string(index) + " (max: " + std::to_string(totalBlockCount_) +
                 ")");
  }
  if (index == totalBlockCount_) {
    return {}; // nothing to drop (and no file holds `index` to look up)
  }

  // The file holding block `index` stays (cut at it); every later file goes. Each step leaves a
  // prefix of the chain on disk, so a crash midway mounts consistently and the rewind is redone.
  auto [fileId, indexWithinFile] = findBlockFile(index);
  if (fileId == 0) {
    return Error("No block file holds block " + std::to_string(index));
  }
  std::vector<uint32_t> filesToRemove;
  for (uint32_t fid : fileIdOrder_) {
    if (fid > fileId) {
      filesToRemove.push_back(fid);
    }
  }
  std::vector<std::unique_ptr<FileStore>> closing;
  for (uint32_t fid : filesToRemove) {
    if (auto it = fileInfoMap_.find(fid); it != fileInfoMap_.end()) {
      closing.push_back(std::move(it->second.blockFile));
      fileInfoMap_.erase(it);
    }
    fileIdOrder_.erase(std::remove(fileIdOrder_.begin(), fileIdOrder_.end(), fid), fileIdOrder_.end());
  }
  // 1. Unlist the later files durably.
  if (!filesToRemove.empty() && !saveIndex()) {
    return Error("Failed to save the index before removing block files");
  }
  // 2. Cut the file holding `index` (FileStore lowers its commit point first).
  auto it = fileInfoMap_.find(fileId);
  if (it == fileInfoMap_.end() || !it->second.blockFile) {
    return Error("Block file " + std::to_string(fileId) + " is not open");
  }
  if (auto rewound = it->second.blockFile->rewindTo(indexWithinFile); !rewound) {
    return Error("Failed to rewind file: " + rewound.error().message);
  }
  // 3. Delete the unlisted files; new files continue after the one kept.
  for (auto& file : closing) {
    if (file) {
      file->close(); // Windows cannot delete an open file
    }
  }
  for (uint32_t fid : filesToRemove) {
    std::error_code ec;
    std::filesystem::remove(getBlockFilePath(fid), ec);
  }
  currentFileId_ = fileId;
  recalculateTotalBlockCount();
  return {};
}

// Private methods

FileStore* FileDirStore::createBlockFile(uint32_t fileId, uint64_t startBlockId) {
  std::string filepath = getBlockFilePath(fileId);
  auto ukpBlockFile = std::make_unique<FileStore>();
  ukpBlockFile->redirectLogger(log().getFullName() + ".File" + std::to_string(fileId));

  FileStore::InitConfig bfConfig;
  bfConfig.filepath = filepath;
  bfConfig.maxSize = config_.maxFileSize;
  auto result = ukpBlockFile->init(bfConfig);
  if (!result.isOk()) {
    log().error << "Failed to create block file: " << filepath;
    return nullptr;
  }

  log().info << "Created new block file: " << filepath << " (startBlockId: " << startBlockId << ")";

  FileStore* pBlockFile = ukpBlockFile.get();
  FileInfo fileInfo;
  fileInfo.blockFile = std::move(ukpBlockFile);
  fileInfo.startBlockId = startBlockId;
  fileInfoMap_[fileId] = std::move(fileInfo);
  fileIdOrder_.push_back(fileId);
  // List the new file only once it exists on the device (FileStore::init synced it): an index
  // naming a file a power loss took would not mount.
  if (auto synced = utl::syncDirectory(config_.dirPath); !synced) {
    log().error << synced.error().message;
    return nullptr;
  }
  if (!saveIndex()) {
    return nullptr;
  }
  return pBlockFile;
}

FileStore* FileDirStore::getActiveBlockFile(uint64_t dataSize) {
  // Check if current file exists and can fit the data
  auto it = fileInfoMap_.find(currentFileId_);
  if (it != fileInfoMap_.end() && it->second.blockFile && it->second.blockFile->canFit(dataSize)) {
    return it->second.blockFile.get();
  }

  // Check if we've reached max file count
  if (fileInfoMap_.size() >= config_.maxFileCount) {
    log().error << "Reached max file count: " << config_.maxFileCount;
    return nullptr;
  }

  // The next file is numbered from every block appended so far. Commit them first: a crash that
  // dropped some would leave the next file numbered past them, and the blocks appended again
  // would be read back under the wrong ids.
  if (auto committed = commit(); !committed) {
    log().error << "Failed to commit before starting the next block file: " << committed.error().message;
    return nullptr;
  }

  // Need to create a new file
  currentFileId_++;
  return createBlockFile(currentFileId_, totalBlockCount_);
}

FileStore* FileDirStore::getBlockFile(uint32_t fileId) {
  auto it = fileInfoMap_.find(fileId);
  if (it != fileInfoMap_.end() && it->second.blockFile) {
    return it->second.blockFile.get();
  }

  // Try to open the file if it exists
  std::string filepath = getBlockFilePath(fileId);
  if (std::filesystem::exists(filepath)) {
    auto ukpBlockFile = std::make_unique<FileStore>();
    ukpBlockFile->redirectLogger(log().getFullName() + ".File" + std::to_string(fileId));
    auto result = ukpBlockFile->mount(filepath, config_.maxFileSize);
    if (result.isOk()) {
      FileStore* pBlockFile = ukpBlockFile.get();
      if (fileInfoMap_.find(fileId) == fileInfoMap_.end()) {
        FileInfo fileInfo;
        fileInfo.blockFile = std::move(ukpBlockFile);
        fileInfo.startBlockId = 0; // Will be loaded from index
        fileInfoMap_[fileId] = std::move(fileInfo);
      } else {
        fileInfoMap_[fileId].blockFile = std::move(ukpBlockFile);
      }
      return pBlockFile;
    }
  }

  return nullptr;
}

std::string FileDirStore::getBlockFilePath(uint32_t fileId) const {
  return config_.dirPath + "/" + formatId(fileId) + ".dat";
}

std::pair<uint32_t, uint64_t> FileDirStore::findBlockFile(uint64_t blockId) const {
  // Find the file containing this blockId
  for (const auto& [fileId, fileInfo] : fileInfoMap_) {
    uint64_t startBlockId = fileInfo.startBlockId;
    uint64_t blockCount = 0;

    if (fileInfo.blockFile) {
      blockCount = fileInfo.blockFile->getBlockCount();
    } else {
      continue;
    }

    if (blockId >= startBlockId && blockId < startBlockId + blockCount) {
      uint64_t indexWithinFile = blockId - startBlockId;
      return {fileId, indexWithinFile};
    }
  }

  return {0, 0}; // Not found
}

bool FileDirStore::loadIndex() {
  std::ifstream indexFile(indexFilePath_, std::ios::binary);
  if (!indexFile.is_open()) {
    log().error << "Failed to open index file: " << indexFilePath_;
    return false;
  }

  fileInfoMap_.clear();
  fileIdOrder_.clear();

  // Read and validate header
  if (!readIndexHeader(indexFile)) {
    log().error << "Failed to read or validate index file header";
    indexFile.close();
    return false;
  }

  // Read index entries
  FileIndexEntry entry;
  while (indexFile.good() && !indexFile.eof()) {
    if (indexFile.peek() == EOF)
      break;

    InputArchive ar(indexFile);
    ar & entry;
    if (ar.failed()) {
      if (indexFile.gcount() == 0)
        break;
      log().warning << "Failed to read complete index entry";
      break;
    }

    FileInfo fileInfo;
    fileInfo.blockFile = nullptr;
    fileInfo.startBlockId = entry.startBlockId;
    fileInfoMap_[entry.fileId] = std::move(fileInfo);
    fileIdOrder_.push_back(entry.fileId);
  }

  indexFile.close();
  log().debug << "Loaded " << fileInfoMap_.size() << " file entries from index";

  return true;
}

bool FileDirStore::saveIndex() {
  std::ostringstream indexBytes(std::ios::binary);
  if (!writeIndexHeader(indexBytes)) {
    log().error << "Failed to write index file header";
    return false;
  }
  for (uint32_t fileId : fileIdOrder_) {
    auto it = fileInfoMap_.find(fileId);
    if (it == fileInfoMap_.end()) {
      continue;
    }
    FileIndexEntry entry(fileId, it->second.startBlockId);
    indexBytes << utl::binaryPack(entry);
  }
  // Replaced durably: written in place, a crash mid-write left an index that would not mount.
  if (auto replaced = utl::replaceFile(indexFilePath_, indexBytes.str()); !replaced) {
    log().error << "Failed to save index: " << replaced.error().message;
    return false;
  }
  log().debug << "Saved " << fileInfoMap_.size() << " file entries to index";
  return true;
}

bool FileDirStore::writeIndexHeader(std::ostream& os) {
  IndexFileHeader header;
  header.maxFileCount = config_.maxFileCount;
  header.maxFileSize = config_.maxFileSize;
  OutputArchive ar(os);
  ar & header;

  if (!os.good()) {
    log().error << "Failed to write index file header";
    return false;
  }

  log().debug << "Wrote index file header (magic: 0x" << std::hex << header.magic << std::dec
              << ", version: " << header.version << ", maxFileCount: " << header.maxFileCount
              << ", maxFileSize: " << header.maxFileSize << ")";

  return true;
}

bool FileDirStore::readIndexHeader(std::istream& is) {
  IndexFileHeader header;

  InputArchive ar(is);
  ar & header;
  if (ar.failed()) {
    log().error << "Failed to read index file header";
    return false;
  }

  // Validate header
  if (header.magic != IndexFileHeader::MAGIC) {
    log().error << "Invalid magic number in index file header: 0x" << std::hex << header.magic << std::dec;
    return false;
  }

  if (header.version != IndexFileHeader::CURRENT_VERSION) {
    log().error << "Unsupported index file version " << header.version
                << " (expected: " << IndexFileHeader::CURRENT_VERSION << ")";
    return false;
  }

  // Load config values from header
  config_.maxFileCount = header.maxFileCount;
  config_.maxFileSize = header.maxFileSize;

  log().debug << "Read index file header (magic: 0x" << std::hex << header.magic << std::dec
              << ", version: " << header.version << ", maxFileCount: " << header.maxFileCount
              << ", maxFileSize: " << header.maxFileSize << ")";

  return true;
}

FileDirStore::Roe<void> FileDirStore::openExistingBlockFiles() {
  for (auto& [fileId, fileInfo] : fileInfoMap_) {
    std::string filepath = getBlockFilePath(fileId);
    if (!std::filesystem::exists(filepath)) {
      // Skipping it would shift every later block id.
      return Error("Block file listed in the index is missing: " + filepath);
    }

    auto ukpBlockFile = std::make_unique<FileStore>();
    ukpBlockFile->redirectLogger(log().getFullName() + ".File" + std::to_string(fileId));
    auto result = ukpBlockFile->mount(filepath, config_.maxFileSize);
    if (!result.isOk()) {
      log().error << "Failed to open block file: " << filepath << ": " << result.error().message;
      return Error("Failed to open block file: " + filepath + ": " + result.error().message);
    }

    fileInfo.blockFile = std::move(ukpBlockFile);
    log().debug << "Opened existing block file: " << filepath << " (blocks: " << fileInfo.blockFile->getBlockCount()
                << ")";
  }
  return {};
}

bool FileDirStore::renumberFiles() {
  // Every append takes the running block count as its id, so a file's first block is the sum of
  // the blocks before it. An index can say otherwise (a crash after a rollover, before this store
  // committed the file it left); that file's blocks are still where appends put them.
  bool changed = false;
  bool first = true;
  uint64_t expected = 0;
  for (uint32_t fileId : fileIdOrder_) {
    auto it = fileInfoMap_.find(fileId);
    if (it == fileInfoMap_.end() || !it->second.blockFile) {
      continue;
    }
    if (first) {
      expected = it->second.startBlockId;
      first = false;
    } else if (it->second.startBlockId != expected) {
      log().warning << "Block file " << fileId << " was listed as starting at block " << it->second.startBlockId
                    << "; the blocks before it end at " << expected << ", so it starts there";
      it->second.startBlockId = expected;
      changed = true;
    }
    expected += it->second.blockFile->getBlockCount();
  }
  return changed;
}

void FileDirStore::recalculateTotalBlockCount() {
  totalBlockCount_ = 0;
  for (const auto& [fileId, fileInfo] : fileInfoMap_) {
    if (fileInfo.blockFile) {
      totalBlockCount_ += fileInfo.blockFile->getBlockCount();
    }
  }
}

void FileDirStore::updateCurrentFileId() {
  for (const auto& [fileId, _] : fileInfoMap_) {
    if (fileId > currentFileId_) {
      currentFileId_ = fileId;
    }
  }
}

} // namespace pp::ledger
