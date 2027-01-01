#pragma once
// A program account's attachment (projects/programs DESIGN § 2): what an account that runs a program
// holds beside its balances. Pure data, like Account.h.

#include "ledger/ledger/AccountIds.h"
#include "ledger/ledger/TokenAmounts.h"

#include <cstdint>
#include <map>
#include <string>
#include <string_view>

namespace pp::ledger {

/**
 * The attachment (`UserAccount.meta`) of an account that runs a program. The account has no keys:
 * only its program moves its balances and writes this state. A full record of the account (its
 * creation, each renewal) carries all of it; a call changes `held` and `storage` in place, and the account's attachment hash follows.
 */
struct ProgramAccount {
  /**
   * Leads the attachment's bytes, where an ordinary attachment has its version: "pg" and this
   * format's version. Never an `AccountAttachment` version, so the bytes say which they are. Version 2
   * (PG052) holds a map by token; version 1 (`0x70670001`, one native `held`) was never on a chain and
   * reads as neither form.
   */
  constexpr static uint32_t TAG = 0x70670002;
  /** The first form's tag: refused, as a program attachment and as an ordinary one. */
  constexpr static uint32_t TAG_V1 = 0x70670001;
  /** What a storage entry takes beside its key and value: their two length prefixes. */
  constexpr static uint64_t kEntryOverhead = 16;

  /** The program the account runs: set at creation, never changed. */
  uint64_t program{0};
  /** The program's parameters for this account, in the program's format: set at creation. */
  std::string terms;
  /** Where the balances go if the account ends: an account id (the recycle account by default). */
  uint64_t onEnd{AccountIds::ID_RECYCLE};
  /** The most bytes `storage` may take (`stateBytes`); rent is charged as if they did. */
  uint64_t capacity{0};
  /**
   * Balance held for others, by token (PG052), in the one form `token_amounts::wellFormed` checks: renewal
   * never takes it, and no entry exceeds the balance of its token. Each entry beyond the native one counts
   * `token_amounts::kEntryBytes` inside `capacity`.
   */
  TokenAmounts held;
  /** The program's state, keyed, in its own format. */
  std::map<std::string, std::string> storage;

  bool operator==(const ProgramAccount& other) const = default;

  template <typename Archive>
  void serialize(Archive& ar) {
    ar & program & terms & onEnd & capacity & held & storage;
  }

  std::string ltsToString() const;
  /**
   * Reads an attachment as recorded: these exact bytes (`ltsToString` gives them back), and the
   * state within `capacity`.
   */
  bool ltsFromString(const std::string& str);
  /** `raw` leads with `TAG`: a program account's attachment, not an ordinary one. */
  static bool isAttachment(std::string_view raw);

  /** The native token's entry of `held`. */
  uint64_t nativeHeld() const { return token_amounts::native(held); }

  /** Bytes the state takes now: `storage`, and `held`'s entries beyond the native one. */
  uint64_t stateBytes() const;
  /**
   * Bytes the account's rent is charged on: the attachment with its state at `capacity`, less the native entry of
   * `held` (16 bytes) when it has one, which rent never counts (PG052).
   */
  uint64_t rentBytes() const;

  /**
   * Writes `bytes` at `offset` of storage value `key`; a gap before it (a new key, or an offset past
   * the value's end) fills with zeros. False, and nothing written, when the state would pass
   * `capacity`.
   */
  bool write(std::string_view key, uint64_t offset, std::string_view bytes);
};

} // namespace pp::ledger
