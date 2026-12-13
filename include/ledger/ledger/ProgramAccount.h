#pragma once
// A program account's attachment (projects/programs DESIGN § 2): what an account that runs a program
// holds beside its balances. Pure data, like Account.h.

#include "ledger/client/AccountIds.h"

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace pp::ledger {

/**
 * The attachment (`UserAccount.meta`) of an account that runs a program. The account has no keys:
 * only its program moves its balances and writes this state. A full record of the account (its
 * creation, each renewal) carries all of it; a call changes `held`, `pledges` and `storage` in
 * place, and the account's attachment hash follows.
 */
struct ProgramAccount {
  /**
   * Leads the attachment's bytes, where an ordinary attachment has its version: "pg" and this
   * format's version. Never an `AccountAttachment` version, so the bytes say which they are.
   */
  constexpr static uint32_t TAG = 0x70670001;
  /** What a storage entry takes beside its key and value: their two length prefixes. */
  constexpr static uint64_t kEntryOverhead = 16;
  /** What one pledge takes: an account id. */
  constexpr static uint64_t kPledgeBytes = 8;

  /** The program the account runs: set at creation, never changed. */
  uint64_t program{0};
  /** The program's parameters for this account, in the program's format: set at creation. */
  std::string terms;
  /** Where the balances go if the account ends: an account id (the recycle account by default). */
  uint64_t onEnd{AccountIds::ID_RECYCLE};
  /** The most bytes `storage` and `pledges` may take (`stateBytes`); rent is charged as if they did. */
  uint64_t capacity{0};
  /** Native balance held for others: renewal never takes it, and it never exceeds the balance. */
  uint64_t held{0};
  /** The accounts pledged to this one, ascending; a pledge counts while the account names it back. */
  std::vector<uint64_t> pledges;
  /** The program's state, keyed, in its own format. */
  std::map<std::string, std::string> storage;

  bool operator==(const ProgramAccount& other) const = default;

  template <typename Archive>
  void serialize(Archive& ar) {
    ar & program & terms & onEnd & capacity & held & pledges & storage;
  }

  std::string ltsToString() const;
  /**
   * Reads an attachment as recorded: these exact bytes (`ltsToString` gives them back), `pledges`
   * ascending without repeats, and the state within `capacity`.
   */
  bool ltsFromString(const std::string& str);
  /** `raw` leads with `TAG`: a program account's attachment, not an ordinary one. */
  static bool isAttachment(std::string_view raw);

  /** Bytes `storage` and `pledges` take now. */
  uint64_t stateBytes() const;
  /** Bytes the account's rent is charged on: the attachment with its state at `capacity`. */
  uint64_t rentBytes() const;

  /**
   * Writes `bytes` at `offset` of storage value `key`; a gap before it (a new key, or an offset past
   * the value's end) fills with zeros. False, and nothing written, when the state would pass
   * `capacity`.
   */
  bool write(std::string_view key, uint64_t offset, std::string_view bytes);

  bool hasPledge(uint64_t accountId) const;
  /** False, and nothing changed, when it is there already or the state would pass `capacity`. */
  bool addPledge(uint64_t accountId);
  /** False when it was not there. */
  bool removePledge(uint64_t accountId);
};

} // namespace pp::ledger
