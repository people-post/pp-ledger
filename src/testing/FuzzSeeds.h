// The fuzz targets' seeds, made from code (pp-specs cpp-source-layout CS027: seeds come from the repository's tests).
// A seeds test makes each seed and checks the committed file holds exactly those bytes, so a format change fails it
// until the seeds are made again:
//
//   PP_LEDGER_WRITE_FUZZ_SEEDS=1 ctest --test-dir <build> -R FuzzSeeds   # writes them into the source tree
//
// Other files in a seed directory (inputs kept after a fault) are left as they are.

#pragma once

#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

namespace pp::ledger::fuzz {

inline bool writingSeeds() {
#ifdef _WIN32
  return false; // seeds are written on a POSIX system (MSVC deprecates getenv, C4996)
#else
  const char* raw = std::getenv("PP_LEDGER_WRITE_FUZZ_SEEDS");
  return raw != nullptr && *raw != '\0';
#endif
}

/** <dir>/<name> holds `bytes`: written when writingSeeds(), else checked. */
inline void seed(const std::filesystem::path& dir, const std::string& name, const std::string& bytes) {
  const auto path = dir / name;
  if (writingSeeds()) {
    std::filesystem::create_directories(dir);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << bytes;
    ASSERT_TRUE(out.good()) << "cannot write " << path;
    return;
  }
  std::ifstream in(path, std::ios::binary);
  ASSERT_TRUE(in.good()) << "no seed " << path << ": make it with PP_LEDGER_WRITE_FUZZ_SEEDS=1";
  const std::string held((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  EXPECT_TRUE(held == bytes) << path << " is not what the code makes now (" << held.size() << " bytes, now "
                             << bytes.size() << "): make it again with PP_LEDGER_WRITE_FUZZ_SEEDS=1";
}

} // namespace pp::ledger::fuzz
