#ifndef PP_LEDGER_PROGRAM_BOND_H
#define PP_LEDGER_PROGRAM_BOND_H

#include "ledger/program/Owner.h"
#include "ledger/program/Program.h"
#include "ledger/program/Series.h"
#include "ledger/program/Statement.h"
#include "ledger/program/Tree.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

/**
 * The bond (projects/programs § 9.3): money in `held` against the faults of one series' owner,
 * slashed by anyone with a proof, released to the owner after the series' final commitment. Bytes in
 * docs/contracts/WIRE_SCHEMA.md § Programs: the bond.
 */
namespace pp::ledger::program::bond {

constexpr uint16_t M_SLASH = 1;
constexpr uint16_t M_RELEASE = 2;
constexpr uint16_t M_CHALLENGE = 3;
/** From a challenge the bond opened, when it is answered. */
constexpr uint16_t M_ANSWERED = 4;
/** After a slash, once its series' owners had time to check (PG038): the rest of the stake paid out. */
constexpr uint16_t M_SETTLE = 5;

/** The bond's network parameters (PG030). A member's initial value is a new network's default. */
struct Params {
  /** Version 1, from before PG038, still reads: the members it lacks are their defaults. */
  constexpr static uint8_t VERSION = 2;
  /** A least release delay of a year at most. */
  constexpr static uint64_t MAX_RELEASE_DELAY_SECONDS = 365ULL * 24 * 3600;
  /** Rent periods a bond may be held to give each distribution it makes, at least. */
  constexpr static uint32_t MAX_MIN_RENT_PERIODS = 100;
  /** A least check window of 90 days at most. */
  constexpr static uint64_t MAX_CHECK_WINDOW_SECONDS = 90ULL * 24 * 3600;

  /** The least release delay a bond states, in seconds: a week (PG025). */
  uint64_t releaseDelayMinSeconds{7ULL * 24 * 3600};
  /** The least renewal periods of rent a bond gives each distribution it makes (PG013). */
  uint32_t minRentPeriods{1};
  /** The least check window a bond states, in seconds: a day (PG038). */
  uint64_t checkWindowMinSeconds{24ULL * 3600};
  /** The most a bond's prover's share may be, in parts in 10 000: a tenth (PG038). */
  uint32_t proverShareMax{1'000};

  std::string encode() const;
  /** Exactly these bytes. */
  static Roe<Params> decode(std::string_view bytes);
  /** Within the bounds above. */
  Roe<void> check() const;
  /** A name and a value a line, as a person reads them. */
  Lines describe() const;
};

/** The faults a bond can be slashed for (bits of `Terms::faults`; the fault's number in a slash). */
enum class Fault : uint8_t {
  Equivocation = 1,
  Missed = 2,
  Unanswered = 3,
};

/** Set at creation, never changed. */
struct Terms {
  constexpr static uint8_t VERSION = 2;
  constexpr static size_t MAX_KEYS = 8;
  /** Every fault: `faults` is a bit per `Fault`, bit `n - 1` for fault `n`. */
  constexpr static uint8_t ALL_FAULTS = 0x07;

  /**
   * The token every amount inside the instance is in (PG052): the native token (0) or an issued token's id. The
   * rules in force take the native token only (`tokenTaken`); an instance it links to names the same token.
   */
  uint64_t tokenId{0};

  uint64_t owner{0};
  /** The series it answers for, which names it back. */
  uint64_t series{0};
  /** Raw ML-DSA-65 public keys: the statements it answers for are signed by one of them. */
  std::vector<std::string> keys;
  uint8_t faults{ALL_FAULTS};
  /** What the prover gets at the slash, in parts in 10 000 of `held`: at most the network's maximum. */
  uint32_t proverShare{0};
  /** Where the rest goes: an account, or 0 for distributions over the last good commitment. */
  uint64_t payTo{0};
  /** After the series' final commitment, how long before the owner may release it. */
  uint64_t releaseDelaySlots{0};
  /** The renewal periods of rent each distribution it makes gets. */
  uint32_t rentPeriods{0};
  /**
   * How long the holders of its series' leaves have to check a commitment (PG038), at least the
   * network's least: a challenge opened within it is timely, and a slash settles once every kept
   * commitment has stood it.
   */
  uint64_t checkWindowSlots{0};
  /** The series' terms it answers for, as `series::termsHash` of them (PG046): an id alone names no series. */
  std::string seriesTerms;
  /** The series' vault, 0 for none: the bond finds it without reading the series (PG047). */
  uint64_t vault{0};
  /**
   * With a vault, how many periods its count of open timely challenges covers (PG047): at least
   * `timelyPeriodsNeeded` when made. 0 without one.
   */
  uint32_t timelyPeriods{0};

  std::string encode() const;
  static ResultOrError<Terms, RoeErrorBase> decode(std::string_view bytes);
  bool slashableFor(Fault fault) const { return (faults & (1u << (static_cast<uint8_t>(fault) - 1))) != 0; }
  /** One of its keys signed `statement`; that key, or none. */
  const std::string* signerOf(const Statement& statement) const;
};

enum class Status : uint8_t {
  Open = 0,
  /** The prover's share paid; the rest waits for `settle`. */
  Slashed = 1,
  Released = 2,
  /** The rest paid out over the last good commitment. */
  Settled = 3,
};

/** A bond's state, in its storage. */
struct State {
  Status status{Status::Open};
  /** The challenges it opened that are not answered or settled yet. */
  uint32_t openChallenges{0};
  /** Of those, the timely ones: `settle` waits for them. */
  uint32_t openTimely{0};
  /**
   * The earliest period a timely challenge was left unanswered on (PG038), and the commitment before
   * it as the series kept it when the challenge was opened (none: nothing good to pay against).
   */
  std::optional<uint64_t> badPeriod;
  std::optional<series::Kept> beforeBad;
  /**
   * The series' newest kept commitment when it was slashed (PG046): the series commits no more, so
   * `settle` reads this, not the series. None: nothing committed then, or no series to read.
   */
  std::optional<series::Kept> newestAtSlash;

  static ResultOrError<State, RoeErrorBase> read(const ProgramAccount& account);
  std::string encode() const;
};

/**
 * The timely challenges a bond with a vault has open, by the period each holds its series to (PG047):
 * exact, so a vault's payout waits for every one that could undo it and for no other. A ring of
 * `(period, count)` over the periods that can still have one answerable, and the lowest period whose
 * count left the ring unanswered, with how many: those end only in a slash.
 */
struct Timely {
  constexpr static uint32_t MAX_PERIODS = uint32_t{1} << 20;
  constexpr static size_t ENTRY_BYTES = 8 + 4;

  uint64_t stuckPeriod{0};
  uint32_t stuckCount{0};
  /** `timelyPeriods` entries; period `p` at `p mod` their number, a count of 0 empty. */
  std::vector<std::pair<uint64_t, uint32_t>> ring;

  /** As `account` stores it, for a ring of `periods`; empty when nothing was stored. */
  static ResultOrError<Timely, RoeErrorBase> read(const ProgramAccount& account, uint32_t periods);
  std::string encode() const;
  /** A timely challenge of `period` opened. An entry it finds of another period left the ring: stuck. */
  void open(uint64_t period);
  /** One of `period` was answered or slashed; false when none is counted. */
  bool close(uint64_t period);
  /** The lowest period with a timely challenge open; none when none is. */
  std::optional<uint64_t> lowest() const;
};

/**
 * How many periods can have an answerable timely challenge at once (PG047): a timely challenge of
 * period `q` opens by `q`'s commitment plus `checkWindowSlots` and is answered by an answer window
 * later, and `q` is committed by its grace's end. Past `⌊(deadline + grace + checkWindow + answer
 * window) / period⌋ + 1` periods none of an older one is answerable. None past range.
 */
std::optional<uint64_t> timelyPeriodsNeeded(const series::Terms& series, uint64_t checkWindowSlots,
                                            const Network& network);

/** A challenge's answer window on this network, in slots. */
uint64_t answerWindowSlots(const Network& network);

/** What a bond's account needs for its state, and with a vault its count of timely challenges. */
uint64_t capacityNeeded(const Terms& terms);

/**
 * What an equivocation proves (PG011, PG033, PG039): every form is something the bond's keys or its
 * series' trees said twice, or said against themselves.
 */
enum class Equivocation : uint8_t {
  /** Two statements, one sequence, two contents. */
  Contents = 1,
  /** Two statements naming one owned leaf, the later in sequence with the lower `debited`. */
  Debited = 2,
  /** An owned leaf in a kept commitment whose credit list breaks the sum rule. */
  SumRule = 3,
  /** Two leaves of one owner's chain in two kept commitments: the later's `debited` lower, or its floor broken. */
  Chain = 4,
};

/** What a statement says of the leaf it names: its content hash is `Leaf::leafStatementHash` of these. */
struct Named {
  std::string key;
  uint64_t amount{0};
  uint64_t debited{0};
  /** 32 bytes. */
  std::string lastAuth;
  /** 32 bytes. */
  std::string other;
};

/** An owned leaf of a kept commitment, opened, with its path. */
struct OpenedLeaf {
  uint64_t period{0};
  std::string key;
  uint64_t amount{0};
  uint64_t debited{0};
  /** 32 bytes. */
  std::string lastAuth;
  uint64_t creditedBefore{0};
  owned::ListOpening credits;
  /** 32 bytes. */
  std::string content;
  Path path;
};

/**
 * `rest`, which the running account has above its `held`, into distributions over `good` (§ 9.3, PG016),
 * each given `rentPeriods` of rent first; split at the shard level by `shards` for a deep tree. Too little
 * for the rents: all of it to the recycle account. Each distribution is in `tokenId`, its maker's (PG052).
 */
Roe<void> distribute(Host& host, uint32_t rentPeriods, const series::Kept& good, const std::vector<Node>& shards,
                     uint64_t rest, uint64_t tokenId);

/** An owned leaf, opened, in the commitment the series keeps for its period (its key, its path). */
Roe<void> checkOpened(const series::State& state, const OpenedLeaf& leaf);

/** The chain linking two keys of one owned leaf (PG036, PG041): the earlier one's state, and its owner's ids. */
struct Link {
  /** 32 bytes. */
  std::string state;
  owned::Ids ids;
};

/**
 * A slash: the fault and its proof. A bond already slashed takes `Unanswered` slashes still, each
 * settling its challenge, with no share paid.
 */
struct Slash {
  /** Version 1, before PG033's leaf faults, still reads: an equivocation of `Contents`. */
  constexpr static uint8_t VERSION = 2;

  Fault fault{Fault::Missed};
  Equivocation form{Equivocation::Contents};
  /** `Contents` and `Debited`: two statements by the bond's keys, `first` the earlier in sequence. */
  Statement first;
  Statement second;
  /** `Debited`: the leaf each names. */
  Named firstNames;
  Named secondNames;
  /** `SumRule`: the leaf; `Chain`: the earlier leaf. */
  OpenedLeaf leaf;
  /** `Chain`: the later leaf. */
  OpenedLeaf laterLeaf;
  /** `Chain`, and `Debited` across periods: what links the two keys. */
  std::optional<Link> link;
  /** `Unanswered`: the challenge account. */
  uint64_t challenge{0};

  std::string encode() const;
  static ResultOrError<Slash, RoeErrorBase> decode(std::string_view bytes);
};

/** A settlement's arguments: the tree's nodes at the shard level when the pot is split. */
struct Settlement {
  constexpr static uint8_t VERSION = 1;

  /** Over a tree deeper than a shard: every node at the shard level, left to right. */
  std::vector<Node> shards;

  std::string encode() const;
  static ResultOrError<Settlement, RoeErrorBase> decode(std::string_view bytes);
};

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
  Roe<void> slash(Host& host, std::string_view args) const;
  Roe<void> release(Host& host) const;
  Roe<void> challenge(Host& host, std::string_view args) const;
  Roe<void> answered(Host& host) const;
  Roe<void> settle(Host& host, std::string_view args) const;
};

} // namespace pp::ledger::program::bond

#endif
