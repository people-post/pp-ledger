#ifndef PP_LEDGER_PROGRAM_SERIES_H
#define PP_LEDGER_PROGRAM_SERIES_H

#include "ledger/program/Program.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

/**
 * The series (projects/programs § 9.2): one commitment per period by one owner, in order, each by
 * its deadline, or late within its grace for a fee, or missed for good. Bytes in
 * docs/contracts/WIRE_SCHEMA.md § Programs: the series.
 */
namespace pp::ledger::program::series {

constexpr uint16_t M_COMMIT = 1;

/**
 * The series' network parameters (PG030), set by the network's config: bounds a series' terms keep
 * to. A member's initial value is the default a new network starts with.
 */
struct Params {
  constexpr static uint8_t VERSION = 1;
  /** A ring is a storage value: 1024 commitments are about 75 KB. */
  constexpr static uint32_t MAX_KEPT = 1024;
  /** A grace of a year at most, so a bond is never held up longer. */
  constexpr static uint64_t MAX_GRACE_SECONDS = 365ULL * 24 * 3600;
  /** A late fee's parts: 10 000 are all of `held`. */
  constexpr static uint32_t FEE_PARTS = 10'000;

  /** The most commitments a series keeps (its *K*). */
  uint32_t maxKept{30};
  /** A series' `grace`, least and most, in seconds: a day to a week (PG024). */
  uint64_t graceMinSeconds{24ULL * 3600};
  uint64_t graceMaxSeconds{7ULL * 24 * 3600};
  /** The least late fee a series with a bond states, in parts in 10 000 of the bond's `held` a day: 1 % (PG024). */
  uint32_t lateFeeMin{100};

  std::string encode() const;
  /** Exactly these bytes. */
  static Roe<Params> decode(std::string_view bytes);
  /** Within the bounds above. */
  Roe<void> check() const;
  /** A name and a value a line, as a person reads them. */
  Lines describe() const;
};

/** A series' terms as a bond binds them (PG046): `H("pp-ledger/series-terms/v1" ‖ terms)`, 32 bytes. */
std::string termsHash(std::string_view terms);

/** Set at creation, never changed. Times are in slots: the creator converts seconds with `⌈s / slotDuration⌉`. */
struct Terms {
  constexpr static uint8_t VERSION = 2;

  /**
   * The token every amount inside the instance is in (PG052): the native token (0) or an issued token's id. The
   * rules in force take the native token only (`tokenTaken`); an instance it links to names the same token.
   */
  uint64_t tokenId{0};

  /** The account that commits. */
  uint64_t owner{0};
  /** Period 0 starts here; period `n` covers `[startSlot + n·periodSlots, startSlot + (n+1)·periodSlots)`. */
  uint64_t startSlot{0};
  uint64_t periodSlots{0};
  /** After a period's end: a commitment by then is on time. */
  uint64_t deadlineSlots{0};
  /** After the deadline: a commitment by then is late, and pays the late fee. */
  uint64_t graceSlots{0};
  /** *K*: how many commitments it keeps. */
  uint32_t kept{0};
  /** The statements it commits, numbered in one sequence. */
  std::string domain;
  /** The bond answering for it; 0 for none. */
  uint64_t bond{0};
  /** With a bond: what a day late costs, in parts in 10 000 of the bond's `held`. */
  uint32_t lateFee{0};
  /** With a bond, 0 for none: the vault that holds the money behind its total, its cover (PG047). */
  uint64_t vault{0};

  std::string encode() const;
  /** Exactly these bytes. */
  static ResultOrError<Terms, RoeErrorBase> decode(std::string_view bytes);

  /** The slot period `n` starts at, ends at (its last slot + 1), its deadline and its grace's end; none past range. */
  std::optional<uint64_t> startOf(uint64_t period) const;
  std::optional<uint64_t> endOf(uint64_t period) const;
  std::optional<uint64_t> deadlineOf(uint64_t period) const;
  std::optional<uint64_t> graceEndOf(uint64_t period) const;
  /** The capacity an account needs for this series' state. */
  uint64_t capacityNeeded() const;
};

/** What a commitment says, for the series' next period. */
struct Commit {
  constexpr static uint8_t VERSION = 2;

  /**
   * The period it commits: refused unless it is the one due (`State::next`), so a signed commitment counts for its
   * period only, never for a later one it was not made for (PG049).
   */
  uint64_t period{0};
  /** 32 bytes: the period's tree. */
  std::string root;
  uint64_t total{0};
  uint8_t depth{0};
  /** The last statement sequence the period covers: never below the commitment before. */
  uint64_t lastSequence{0};
  /** The series' last: nothing is due after it. */
  bool final{false};
  /** With a vault: the highest deposit number credited so far, as a count (PG047); 0 without one. */
  uint64_t deposits{0};

  std::string encode() const;
  static ResultOrError<Commit, RoeErrorBase> decode(std::string_view bytes);
};

/** A commitment as the series keeps it. */
struct Kept {
  constexpr static size_t BYTES = 8 + 32 + 8 + 1 + 8 + 8 + 8 + 8;

  uint64_t period{0};
  std::string root;
  uint64_t total{0};
  uint8_t depth{0};
  uint64_t lastSequence{0};
  /** The deposits it counts as credited (PG047). */
  uint64_t deposits{0};
  /** The block it was written in, and that block's slot. */
  uint64_t height{0};
  uint64_t slot{0};

  bool operator==(const Kept& other) const = default;
  /** `BYTES` bytes, as the ring holds it. */
  std::string encode() const;
  /** Exactly `BYTES` bytes. */
  static ResultOrError<Kept, RoeErrorBase> decode(std::string_view bytes);
};

/** A series' state, read from its account's storage. */
struct State {
  /** The period due next: how many it has committed. */
  uint64_t next{0};
  /** It made a final commitment. */
  bool ended{false};
  /** The last sequence of the newest commitment no longer kept: the oldest kept covers what is above it. */
  uint64_t floor{0};
  /** Oldest first: periods `next - kept.size()` to `next - 1`. */
  std::vector<Kept> kept;

  static ResultOrError<State, RoeErrorBase> read(const Terms& terms, const ProgramAccount& account);
  /**
   * The commitment a statement of `sequence` falls in (PG018): the oldest kept whose `lastSequence`
   * is at or above it; past the newest, the final one once the series ended. None: not committed yet,
   * or no longer kept.
   */
  std::optional<Kept> periodOf(uint64_t sequence) const;
};

enum class Standing {
  /** The next period's deadline hasn't passed. */
  Current,
  /** Past the deadline, within the grace: a commitment still comes, with the late fee. */
  Late,
  /** Past the grace: a fault anyone can prove. */
  Missed,
  /** It made a final commitment. */
  Closed,
};

/** Read, never stored (§ 5): at `slot`, a tip's to show, a finalized one's to slash. */
Standing standing(const Terms& terms, const State& state, uint64_t slot);
std::string_view toString(Standing standing);

/**
 * The late fee for a commitment `slotsLate` past its deadline: `lateFee × held × t / 1 day`, `t` at
 * most one period, rounded up.
 */
uint64_t lateFee(const Terms& terms, uint64_t held, uint64_t slotsLate, uint64_t slotDuration);

/**
 * The slot a series with a bond lives through once it committed the period before `next` (PG046): the
 * end of period `next`'s grace, plus the network's finality bound, plus the bond's check window. A
 * bond's creation is as for `next = 0`. None past any slot.
 */
std::optional<uint64_t> livesThrough(const Terms& terms, uint64_t next, uint64_t checkWindowSlots,
                                     const Network& network);

/** What of `account`'s native balance pays rent: what is above its `held`. */
uint64_t rentBalanceOf(const AccountView& account);

/**
 * Refused unless `balance` pays a series' `rent` from `slot` through `until` (PG046). A lower bound:
 * renewals are at least `max(renewalSeconds, slotDuration)` apart, so `k` renewals' rent lasts at least
 * `k` of them.
 */
/**
 * The rent that pays an account's renewals from `slot` through `until` (PG046): `k × rent`, `k` the
 * renewals at least `max(renewalSeconds, slotDuration)` apart that can come in between. None past range.
 */
std::optional<uint64_t> rentThrough(uint64_t until, uint64_t slot, uint64_t rent, const Network& network);

Roe<void> checkRentThrough(std::string_view who, uint64_t until, uint64_t slot, uint64_t balance, uint64_t rent,
                           const Network& network);

/**
 * Refused unless the account `account` reads pays its rent from `slot` through `until` (PG046, PG047),
 * `who` naming it in the refusal. Its rent is what `rentOf` gives for it as it stands.
 */
Roe<void> checkAccountRentThrough(std::string_view who, const Roe<AccountView>& account, uint64_t until, uint64_t slot,
                                  const std::function<Roe<uint64_t>(const NewAccount&)>& rentOf,
                                  const Network& network);

class Program final : public program::Program {
public:
  Roe<void> checkCreate(const Creation& creation) const override;
  std::optional<uint64_t> tokenOf(std::string_view terms) const override;
  Roe<void> call(Host& host, uint16_t method, std::string_view args) const override;
  std::string defaultParams() const override;
  Roe<void> checkParams(std::string_view params) const override;
  Lines describeParams(std::string_view params, const AmountText& amount) const override;
  std::string name() const override;
  Lines describeTerms(std::string_view terms, const AmountText& amount) const override;
  Lines describeCall(uint16_t method, std::string_view args, const AmountText& amount) const override;
  Lines describeState(const ProgramAccount& account, const AmountText& amount) const override;

private:
  Roe<void> commit(Host& host, std::string_view args) const;
};

} // namespace pp::ledger::program::series

#endif
