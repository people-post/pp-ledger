// The shared formats' decoders (pp_program_formats), in the order the formats target's first byte picks them. The
// target and its seeds read this list, so a decoder added here is fuzzed and seeded. It includes the shared formats
// alone, as their library does (check_includes).

#pragma once

#include "ledger/program/Owner.h"
#include "ledger/program/Statement.h"
#include "ledger/program/Tree.h"
#include "testing/FuzzDecoders.h"

#include <array>
#include <string_view>

namespace pp::ledger::fuzz {

using FormatDecoders =
    Decoders<program::Authorization, program::owned::ListOpening, program::owned::Ids, program::owned::PurposeOpening,
             program::owned::Consent, program::Statement, program::Path>;
inline constexpr std::array<std::string_view, FormatDecoders::size> kFormatNames = {
    "authorization", "list_opening", "ids", "purpose_opening", "consent", "statement", "path"};

} // namespace pp::ledger::fuzz
