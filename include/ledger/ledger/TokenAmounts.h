#pragma once
// Amounts by token, as program records and program accounts carry them (projects/programs PG052). Pure data.

#include "ledger/ledger/AccountIds.h"

#include <cstddef>
#include <cstdint>
#include <map>

namespace pp::ledger {

/**
 * Token id → amount: what a program account holds for others, or what a create or a call pays in. One form
 * only, that of the effects' `deltas`: ascending token (the map's order), each token once, no zero amount. The
 * bytes carry at most `kMaxEntries`; the rules in force take fewer (`program::tokenTaken`).
 */
using TokenAmounts = std::map<uint64_t, uint64_t>;

namespace token_amounts {

/** The most entries the bytes take. */
constexpr std::size_t kMaxEntries = 16;
/** What an entry beyond the native one counts inside a program account's `capacity`: its token and its amount. */
constexpr uint64_t kEntryBytes = 16;

/** No zero amount and at most `kMaxEntries` entries; the map itself keeps the order and each token once. */
inline bool wellFormed(const TokenAmounts& amounts) {
  if (amounts.size() > kMaxEntries) {
    return false;
  }
  for (const auto& [token, amount] : amounts) {
    if (amount == 0) {
      return false;
    }
  }
  return true;
}

/** The amount of `tokenId`: 0 when it has no entry. */
inline uint64_t of(const TokenAmounts& amounts, uint64_t tokenId) {
  const auto it = amounts.find(tokenId);
  return it == amounts.end() ? 0 : it->second;
}

/** The native token's amount. */
inline uint64_t native(const TokenAmounts& amounts) {
  return of(amounts, AccountIds::ID_GENESIS);
}

/** `amount` of the native token alone, or nothing when it is 0. */
inline TokenAmounts nativeOnly(uint64_t amount) {
  return amount == 0 ? TokenAmounts{} : TokenAmounts{{AccountIds::ID_GENESIS, amount}};
}

/** Entries other than the native token's. */
inline std::size_t nonNativeCount(const TokenAmounts& amounts) {
  return amounts.size() - (amounts.count(AccountIds::ID_GENESIS) > 0 ? 1 : 0);
}

} // namespace token_amounts

} // namespace pp::ledger
