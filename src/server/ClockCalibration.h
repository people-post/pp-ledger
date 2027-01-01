#ifndef PP_LEDGER_CLOCK_CALIBRATION_H
#define PP_LEDGER_CLOCK_CALIBRATION_H

#include "ledger/client/Client.h"
#include "common/Module.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace pp::ledger::clock_calibration {

/** The beacon's clock as seen through one upstream: beacon time (ms) = local time (ms) + offsetMs. */
struct Offset {
  int64_t offsetMs{0};
  /** Round trip of the sample kept (its error is at most half of it). */
  int64_t rttMs{0};
  size_t samples{0};
};

/** A round trip shorter than this is precise enough: one sample. */
constexpr std::chrono::milliseconds kPreciseRtt{200};
/** Otherwise up to this many samples, keeping the one with the shortest round trip. */
constexpr size_t kMaxSamples = 5;

/**
 * An upstream's time corrects this node's own clock by at most this much (pp-specs outside-time OT002). It is the
 * least slack the chain allows a block from the future (max(2 slots, 15 s)), so it adds no number of its own: the
 * correction inside it does the fine work of meeting a slot, and the bound is what an upstream's wrong time can move.
 */
constexpr std::chrono::milliseconds kMaxCorrection{15'000};
/**
 * How often a relay or miner measures its offset again, besides at start and on a new beacon generation (OT002): a
 * clock that drifts, or that time sync steps, is seen within it. The upstreams' re-rank interval
 * (UpstreamSet::kRerankInterval); each time at most kMaxSamples light requests to the upstream followed.
 */
constexpr std::chrono::seconds kRecheckInterval{60};

/** Ask one upstream for CALIBRATION; `done` runs on the caller's (server) thread. */
using Fetch = std::function<void(Client::Done<Client::CalibrationResponse> done)>;
using Done = std::function<void(Client::Roe<Offset>)>;

/**
 * Estimate the offset to the beacon's clock through `fetch`, one sample after another (beacon
 * authority bp3: at start, when a node follows a new beacon generation, and for the clock check of a
 * beacon taking over). Times in milliseconds; a failed sample fails the estimate.
 */
void estimate(Fetch fetch, Done done);

/** One sample: the server's time, half the round trip later, against the local time on receipt. */
int64_t offsetOf(int64_t serverMs, int64_t localReceiptMs, int64_t rttMs);

/** The local wall clock in milliseconds. */
int64_t localNowMs();

/** An offset an upstream may correct this node's clock by: within ±kMaxCorrection. */
bool withinBound(int64_t offsetMs);

/**
 * Which upstream's answer sets the clock (OT002), one answer after another in the order tried, the one followed
 * first: the first within the bound is taken and no further one is asked; none within, the first that answered (the
 * node is then past the bound); none answered, none. Both the start (FollowerServer::calibrateTimeToBeacon) and
 * ClockFollower choose by it.
 */
class UpstreamChoice {
public:
  /** The next answer, its offset or none when it did not answer. True: it is taken, ask no further. */
  bool offer(std::optional<int64_t> offsetMs);
  /** Of the answers offered (0 the first), the one to use, once offer() said true or every upstream was asked. */
  std::optional<size_t> chosen() const;

private:
  size_t offered_{0};
  std::optional<size_t> taken_;
  std::optional<size_t> firstAnswered_;
};

/**
 * This node's own clock against what its upstream says the time is (OT002): an offset measured within kMaxCorrection
 * is used as it is; one past it is used only up to the bound, and while it is past the node mines nothing, says no
 * block is final and answers no time to others, and says why (refusal()).
 */
class ClockBound {
public:
  /** A measured offset (upstream ms = local ms + offset); returns the offset to use, within ±kMaxCorrection. */
  int64_t take(int64_t measuredMs);
  /** The last offset taken was past the bound. */
  bool beyond() const { return beyondMs_.has_value(); }
  /** Why, while beyond(): the offset measured and the bound. None within it. */
  std::optional<std::string> refusal() const;

private:
  std::optional<int64_t> beyondMs_;
};

/**
 * Keeps a relay's or miner's clock offset to the beacon (bp3, OT002): calibrated at start, again when
 * the beacon generation in force rises — a new beacon, maybe another host with another clock — and
 * every recheckEvery. Through the upstream followed; when it answers past the bound or not at all,
 * through the others in turn, the first within the bound taken (the chain is still followed from the
 * one the re-rank chose). None within it: the followed one's answer, else the first other's. None
 * answers: the offset in use stays, and the estimate is retried after kRetryAfter. Server thread.
 */
class ClockFollower : public Module {
public:
  struct Hooks {
    /** The beacon generation in force. */
    std::function<uint64_t()> generation;
    /** CALIBRATION through the upstream followed now. */
    Fetch fetch;
    /** CALIBRATION through each other upstream, in the order tried (none when unset). */
    std::function<std::vector<Fetch>()> others;
    /** Use the new offset as measured (the node bounds it: ClockBound). */
    std::function<void(int64_t offsetMs)> apply;
    /** How long an estimate stands before the next (kRecheckInterval). */
    std::chrono::milliseconds recheckEvery{kRecheckInterval};
  };

  static constexpr std::chrono::seconds kRetryAfter{30};

  explicit ClockFollower(Hooks hooks);
  /** The offset in use is calibrated for `generation`, now (at start). */
  void calibratedFor(uint64_t generation);
  /**
   * Run loop: estimate again once the generation in force is above the one calibrated for, or once
   * recheckEvery has passed since the last estimate.
   */
  void maintain();

private:
  struct Round; // one measurement: the upstreams asked, their answers and the choice
  /** Ask the next upstream of `round` (the one followed first), or finish. */
  void ask(uint64_t generation, std::shared_ptr<Round> round);
  /** Use the answer chosen (through another upstream when `through` > 0), or retry later. */
  void finish(uint64_t generation, const Client::Roe<Offset>& offset, size_t through);

  Hooks hooks_;
  uint64_t calibratedGeneration_{0};
  std::chrono::steady_clock::time_point calibratedAt_{};
  bool inFlight_{false};
  std::chrono::steady_clock::time_point notBefore_{};
};

} // namespace pp::ledger::clock_calibration

#endif // PP_LEDGER_CLOCK_CALIBRATION_H
