#ifndef PP_LEDGER_PROGRAM_BUILT_IN_H
#define PP_LEDGER_PROGRAM_BUILT_IN_H

#include "ledger/ledger/AccountIds.h"

#include <cstdint>

namespace pp::ledger::program {

/**
 * The built-in programs' ids (projects/programs § 9, PG003): fixed, so a network's config can name
 * them before any runs. A program is known to `Registry::builtIn()` once it is built; a network runs
 * the ones its config switches on.
 */
struct BuiltIn {
  constexpr static uint64_t SERIES = AccountIds::ID_FIRST_PROGRAM + 1;
  constexpr static uint64_t BOND = AccountIds::ID_FIRST_PROGRAM + 2;
  constexpr static uint64_t CHALLENGE = AccountIds::ID_FIRST_PROGRAM + 3;
  constexpr static uint64_t DISTRIBUTION = AccountIds::ID_FIRST_PROGRAM + 4;
  constexpr static uint64_t VAULT = AccountIds::ID_FIRST_PROGRAM + 5;
};

} // namespace pp::ledger::program

#endif
