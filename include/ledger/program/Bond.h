#ifndef PP_LEDGER_PROGRAM_BOND_H
#define PP_LEDGER_PROGRAM_BOND_H

#include "ledger/program/Program.h"
#include "ledger/program/Statement.h"
#include "ledger/program/Tree.h"

#include <cstdint>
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

/** The bond's network parameters (PG030). A member's initial value is a new network's default. */
struct Params {
  constexpr static uint8_t VERSION = 1;
  /** A least release delay of a year at most. */
  constexpr static uint64_t MAX_RELEASE_DELAY_SECONDS = 365ULL * 24 * 3600;
  /** Rent periods a bond may be held to give each distribution it makes, at least. */
  constexpr static uint32_t MAX_MIN_RENT_PERIODS = 100;

  /** The least release delay a bond states, in seconds: a week (PG025). */
  uint64_t releaseDelayMinSeconds{7ULL * 24 * 3600};
  /** The least renewal periods of rent a bond gives each distribution it makes (PG013). */
  uint32_t minRentPeriods{1};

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
  constexpr static uint8_t VERSION = 1;
  constexpr static size_t MAX_KEYS = 8;
  /** Every fault: `faults` is a bit per `Fault`, bit `n - 1` for fault `n`. */
  constexpr static uint8_t ALL_FAULTS = 0x07;

  uint64_t owner{0};
  /** The series it answers for, which names it back. */
  uint64_t series{0};
  /** Raw ML-DSA-65 public keys: the statements it answers for are signed by one of them. */
  std::vector<std::string> keys;
  uint8_t faults{ALL_FAULTS};
  /** What the prover gets, in parts in 10 000 of `held`. */
  uint32_t proverShare{0};
  /** Where the rest goes: an account, or 0 for distributions over the last good commitment. */
  uint64_t payTo{0};
  /** After the series' final commitment, how long before the owner may release it. */
  uint64_t releaseDelaySlots{0};
  /** The renewal periods of rent each distribution it makes gets. */
  uint32_t rentPeriods{0};

  std::string encode() const;
  static ResultOrError<Terms, RoeErrorBase> decode(std::string_view bytes);
  bool slashableFor(Fault fault) const { return (faults & (1u << (static_cast<uint8_t>(fault) - 1))) != 0; }
  /** One of its keys signed `statement`; that key, or none. */
  const std::string* signerOf(const Statement& statement) const;
};

enum class Status : uint8_t {
  Open = 0,
  Slashed = 1,
  Released = 2,
};

/** A bond's state, in its storage. */
struct State {
  Status status{Status::Open};
  /** The challenges it opened that are not answered yet. */
  uint32_t openChallenges{0};

  static ResultOrError<State, RoeErrorBase> read(const ProgramAccount& account);
  std::string encode() const;
};

/** What a bond's account needs for its state. */
uint64_t capacityNeeded();

/** A slash: the fault, its proof, and the tree's nodes at the shard level when the pot is split. */
struct Slash {
  constexpr static uint8_t VERSION = 1;

  Fault fault{Fault::Missed};
  /** `Equivocation`: two statements by one of the bond's keys, the same domain and sequence. */
  Statement first;
  Statement second;
  /** `Unanswered`: the challenge account. */
  uint64_t challenge{0};
  /** Over a tree deeper than a shard: every node at the shard level, left to right. */
  std::vector<Node> shards;

  std::string encode() const;
  static ResultOrError<Slash, RoeErrorBase> decode(std::string_view bytes);
};

class Program final : public program::Program {
public:
  Roe<void> checkCreate(const Creation& creation) const override;
  Roe<void> call(Host& host, uint16_t method, std::string_view args) const override;
  std::string defaultParams() const override;
  Roe<void> checkParams(std::string_view params) const override;
  Lines describeParams(std::string_view params) const override;
  std::string name() const override;
  Lines describeTerms(std::string_view terms) const override;
  Lines describeCall(uint16_t method, std::string_view args) const override;
  Lines describeState(const ProgramAccount& account) const override;

private:
  Roe<void> slash(Host& host, std::string_view args) const;
  Roe<void> release(Host& host) const;
  Roe<void> challenge(Host& host, std::string_view args) const;
  Roe<void> answered(Host& host) const;
};

} // namespace pp::ledger::program::bond

#endif
