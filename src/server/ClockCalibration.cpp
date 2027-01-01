#include "server/ClockCalibration.h"

#include <algorithm>
#include <memory>
#include <string>

namespace pp::ledger::clock_calibration {

namespace {

struct Run : std::enable_shared_from_this<Run> {
  Fetch fetch;
  Done done;
  Offset best;
  std::chrono::steady_clock::time_point sentAt;

  void sample() {
    sentAt = std::chrono::steady_clock::now();
    auto self = shared_from_this();
    fetch([self](Client::Roe<Client::CalibrationResponse> response) { self->onResponse(std::move(response)); });
  }

  void onResponse(Client::Roe<Client::CalibrationResponse> response) {
    if (!response) {
      done(Client::Roe<Offset>(response.error()));
      return;
    }
    const int64_t rttMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - sentAt).count();
    const int64_t offsetMs = offsetOf(response.value().msTimestamp, localNowMs(), rttMs);
    if (best.samples == 0 || rttMs < best.rttMs) {
      best.offsetMs = offsetMs;
      best.rttMs = rttMs;
    }
    ++best.samples;
    if (rttMs <= kPreciseRtt.count() || best.samples >= kMaxSamples) {
      done(Client::Roe<Offset>(best));
      return;
    }
    sample();
  }
};

} // namespace

int64_t offsetOf(int64_t serverMs, int64_t localReceiptMs, int64_t rttMs) {
  return serverMs + rttMs / 2 - localReceiptMs;
}

int64_t localNowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
      .count();
}

void estimate(Fetch fetch, Done done) {
  auto run = std::make_shared<Run>();
  run->fetch = std::move(fetch);
  run->done = std::move(done);
  run->sample();
}

bool withinBound(int64_t offsetMs) {
  return offsetMs >= -kMaxCorrection.count() && offsetMs <= kMaxCorrection.count();
}

bool UpstreamChoice::offer(std::optional<int64_t> offsetMs) {
  const size_t index = offered_++;
  if (taken_) {
    return true;
  }
  if (!offsetMs) {
    return false;
  }
  if (!firstAnswered_) {
    firstAnswered_ = index;
  }
  if (withinBound(*offsetMs)) {
    taken_ = index;
    return true;
  }
  return false;
}

std::optional<size_t> UpstreamChoice::chosen() const {
  return taken_ ? taken_ : firstAnswered_;
}

int64_t ClockBound::take(int64_t measuredMs) {
  const int64_t bound = kMaxCorrection.count();
  if (measuredMs > bound || measuredMs < -bound) {
    beyondMs_ = measuredMs;
    return measuredMs > 0 ? bound : -bound;
  }
  beyondMs_.reset();
  return measuredMs;
}

std::optional<std::string> ClockBound::refusal() const {
  if (!beyondMs_) {
    return std::nullopt;
  }
  // upstream = local + offset: a negative offset is a clock ahead. Its size as unsigned (the least int64 has none).
  const int64_t offset = *beyondMs_;
  const uint64_t size = offset < 0 ? uint64_t{0} - static_cast<uint64_t>(offset) : static_cast<uint64_t>(offset);
  return "this host's clock is " + std::to_string(size) + " ms " + (offset < 0 ? "ahead of" : "behind") +
         " its upstream's, past the " + std::to_string(kMaxCorrection.count()) +
         " ms an upstream may correct: it seals no block, says none is final and answers no time until the two agree "
         "within it (check this host's time sync first)";
}

struct ClockFollower::Round {
  std::vector<Fetch> upstreams;
  std::vector<Client::Roe<Offset>> answers;
  UpstreamChoice choice;
};

ClockFollower::ClockFollower(Hooks hooks) : hooks_(std::move(hooks)) {
  redirectLogger("ClockFollower");
}

void ClockFollower::calibratedFor(uint64_t generation) {
  calibratedGeneration_ = generation;
  calibratedAt_ = std::chrono::steady_clock::now();
}

void ClockFollower::maintain() {
  const uint64_t generation = hooks_.generation();
  const auto now = std::chrono::steady_clock::now();
  const bool due = generation > calibratedGeneration_ || now - calibratedAt_ >= hooks_.recheckEvery;
  if (inFlight_ || !due || now < notBefore_) {
    return;
  }
  inFlight_ = true;
  auto round = std::make_shared<Round>();
  round->upstreams.push_back(hooks_.fetch);
  if (hooks_.others) {
    for (auto& other : hooks_.others()) {
      round->upstreams.push_back(std::move(other));
    }
  }
  ask(generation, std::move(round));
}

void ClockFollower::ask(uint64_t generation, std::shared_ptr<Round> round) {
  const size_t index = round->answers.size();
  estimate(round->upstreams[index], [this, generation, round](Client::Roe<Offset> offset) {
    const bool taken = round->choice.offer(offset ? std::optional<int64_t>(offset.value().offsetMs) : std::nullopt);
    round->answers.push_back(std::move(offset));
    if (!taken && round->answers.size() < round->upstreams.size()) {
      ask(generation, round);
      return;
    }
    const auto chosen = round->choice.chosen();
    finish(generation, chosen ? round->answers[*chosen] : round->answers.front(), chosen.value_or(0));
  });
}

void ClockFollower::finish(uint64_t generation, const Client::Roe<Offset>& offset, size_t through) {
  inFlight_ = false;
  if (!offset) {
    log().warning << "Recalibration for beacon generation " << generation << " failed (retry in " << kRetryAfter.count()
                  << " s): " << offset.error().message;
    notBefore_ = std::chrono::steady_clock::now() + kRetryAfter;
    return;
  }
  const std::string via =
      through > 0 ? " through another upstream (the one followed answers past the bound or not at all)" : "";
  if (generation > calibratedGeneration_) {
    log().info << "Clock recalibrated for beacon generation " << generation << via << ": offset "
               << offset.value().offsetMs << " ms (round trip " << offset.value().rttMs << " ms)";
  } else if (through > 0) {
    log().info << "Clock checked again" << via << ": offset " << offset.value().offsetMs << " ms (round trip "
               << offset.value().rttMs << " ms)";
  } else {
    log().debug << "Clock checked again: offset " << offset.value().offsetMs << " ms (round trip "
                << offset.value().rttMs << " ms)";
  }
  calibratedFor(std::max(generation, calibratedGeneration_));
  hooks_.apply(offset.value().offsetMs);
}

} // namespace pp::ledger::clock_calibration
