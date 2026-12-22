// Seeds of the formats and programs targets: each decoder's default value, encoded, after the byte that picks it
// (FormatDecoders.h, ProgramDecoders.h, testing/FuzzSeeds.h).

#include "FormatDecoders.h"
#include "ProgramDecoders.h"
#include "testing/FuzzSeeds.h"

#include <gtest/gtest.h>

#include <string>

namespace {

namespace fuzz = pp::ledger::fuzz;

const std::filesystem::path kSeeds = PP_LEDGER_FUZZ_SEEDS;

template <typename List, size_t N>
void seedEach(const std::string& target, const std::array<std::string_view, N>& names) {
  List::each([&]<typename T>(size_t index) {
    fuzz::seed(kSeeds / target, std::string(names[index]), std::string(1, static_cast<char>(index)) + T{}.encode());
  });
}

TEST(FuzzSeeds, Formats) {
  seedEach<fuzz::FormatDecoders>("formats", fuzz::kFormatNames);
}

TEST(FuzzSeeds, Programs) {
  seedEach<fuzz::ProgramDecoders>("programs", fuzz::kProgramNames);
}

} // namespace
