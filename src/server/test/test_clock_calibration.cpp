#include "server/ClockCalibration.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdlib>
#include <deque>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace pp;
using namespace pp::ledger;
using namespace pp::ledger::clock_calibration;

// beacon-authority bp3: relays and miners estimate the beacon's clock through an upstream, in
// milliseconds, and estimate it again when a new beacon generation is in force.

namespace {

/** Answers CALIBRATION at once with the local clock shifted by `skewMs`, after `delays` (one per sample). */
struct FakeUpstream {
  int64_t skewMs{0};
  std::deque<std::chrono::milliseconds> delays;
  bool fail{false};
  size_t asked{0};

  Fetch fetch() {
    return [this](Client::Done<Client::CalibrationResponse> done) {
      ++asked;
      if (fail) {
        done(Client::Roe<Client::CalibrationResponse>(Client::Error(Client::E_NOT_CONNECTED, "down")));
        return;
      }
      const auto delay = delays.empty() ? std::chrono::milliseconds(0) : delays.front();
      if (!delays.empty()) {
        delays.pop_front();
      }
      // The round trip: a CI host may sleep longer than asked, so stamp half way through the time
      // that actually passed.
      const int64_t start = localNowMs();
      std::this_thread::sleep_for(delay);
      const int64_t now = localNowMs();
      Client::CalibrationResponse response;
      response.msTimestamp = now + skewMs - (now - start) / 2;
      done(Client::Roe<Client::CalibrationResponse>(response));
    };
  }
};

} // namespace

TEST(ClockCalibrationTest, AnOffsetIsTheServersTimeHalfARoundTripLaterMinusOurs) {
  EXPECT_EQ(offsetOf(10'000, 9'000, 0), 1'000);
  EXPECT_EQ(offsetOf(10'000, 10'100, 200), 0) << "100 ms each way";
  EXPECT_EQ(offsetOf(10'000, 10'500, 0), -500) << "our clock ahead";
}

TEST(ClockCalibrationTest, OneShortRoundTripIsEnough) {
  FakeUpstream upstream;
  upstream.skewMs = 1'500;
  std::optional<Client::Roe<Offset>> result;
  estimate(upstream.fetch(), [&](Client::Roe<Offset> offset) { result = std::move(offset); });
  ASSERT_TRUE(result.has_value() && result->isOk());
  EXPECT_EQ(upstream.asked, 1u);
  EXPECT_LE(std::abs(result->value().offsetMs - 1'500), 50) << "kept to the millisecond, not the second";
}

TEST(ClockCalibrationTest, SlowRoundTripsTakeMoreSamplesAndKeepTheShortest) {
  FakeUpstream upstream;
  upstream.skewMs = -700;
  const auto slow = kPreciseRtt + std::chrono::milliseconds(150);
  // The other samples are far slower, so the shortest stands out however much a host oversleeps.
  upstream.delays = {slow + std::chrono::milliseconds(400), slow + std::chrono::milliseconds(300), slow, slow, slow};
  std::optional<Client::Roe<Offset>> result;
  estimate(upstream.fetch(), [&](Client::Roe<Offset> offset) { result = std::move(offset); });
  ASSERT_TRUE(result.has_value() && result->isOk());
  EXPECT_EQ(upstream.asked, kMaxSamples);
  EXPECT_EQ(result->value().samples, kMaxSamples);
  EXPECT_GE(result->value().rttMs, slow.count());
  EXPECT_LT(result->value().rttMs, slow.count() + 300) << "the shortest round trip";
  EXPECT_LE(std::abs(result->value().offsetMs - (-700)), 50);
}

TEST(ClockCalibrationTest, AFailedSampleFailsTheEstimate) {
  FakeUpstream upstream;
  upstream.fail = true;
  std::optional<Client::Roe<Offset>> result;
  estimate(upstream.fetch(), [&](Client::Roe<Offset> offset) { result = std::move(offset); });
  ASSERT_TRUE(result.has_value());
  EXPECT_FALSE(result->isOk());
}

TEST(ClockFollowerTest, EstimatesAgainWhenANewGenerationIsInForce) {
  FakeUpstream upstream;
  upstream.skewMs = 300;
  uint64_t generation = 1;
  std::vector<int64_t> applied;
  ClockFollower::Hooks hooks;
  hooks.generation = [&]() { return generation; };
  hooks.fetch = upstream.fetch();
  hooks.apply = [&](int64_t offsetMs) { applied.push_back(offsetMs); };
  ClockFollower follower(std::move(hooks));
  follower.calibratedFor(1);

  follower.maintain();
  EXPECT_TRUE(applied.empty()) << "calibrated at start for this generation";
  EXPECT_EQ(upstream.asked, 0u);

  generation = 2; // the block committing the new beacon's certificate applied
  follower.maintain();
  ASSERT_EQ(applied.size(), 1u);
  EXPECT_LE(std::abs(applied[0] - 300), 50);
  follower.maintain();
  EXPECT_EQ(applied.size(), 1u) << "once per generation";

  generation = 3;
  upstream.fail = true;
  follower.maintain();
  EXPECT_EQ(applied.size(), 1u);
  const size_t asked = upstream.asked;
  follower.maintain();
  EXPECT_EQ(upstream.asked, asked) << "a failure is retried later, not on every loop";
}

// pp-specs outside-time OT002: an upstream's time corrects this node's clock by at most kMaxCorrection (15 s). At the
// bound it is used as measured; one past it, on either side, only up to the bound, and the node then says why it
// mines nothing, says nothing final and answers no time. Every number: 0 and the type's least and most too.
TEST(ClockBoundTest, AnUpstreamCorrectsTheClockByTheBoundAndNoMore) {
  EXPECT_EQ(kMaxCorrection, std::chrono::milliseconds(15'000));
  ClockBound bound;
  EXPECT_FALSE(bound.beyond()) << "within until a measurement says otherwise";
  EXPECT_EQ(bound.refusal(), std::nullopt);
  for (const int64_t within : {int64_t{0}, int64_t{15'000}, int64_t{-15'000}, int64_t{1}, int64_t{-14'999}}) {
    EXPECT_EQ(bound.take(within), within);
    EXPECT_FALSE(bound.beyond()) << within;
    EXPECT_EQ(bound.refusal(), std::nullopt) << within;
  }
  struct Past {
    int64_t measured;
    int64_t used;
    const char* said; // upstream = local + offset: negative, this clock is ahead
  };
  for (const auto& past :
       std::vector<Past>{{15'001, 15'000, "15001 ms behind"},
                         {-15'001, -15'000, "15001 ms ahead of"},
                         {std::numeric_limits<int64_t>::max(), 15'000, "9223372036854775807 ms behind"},
                         {std::numeric_limits<int64_t>::min(), -15'000, "9223372036854775808 ms ahead of"}}) {
    EXPECT_EQ(bound.take(past.measured), past.used) << past.measured;
    EXPECT_TRUE(bound.beyond()) << past.measured;
    const auto why = bound.refusal();
    ASSERT_TRUE(why.has_value()) << past.measured;
    EXPECT_NE(why->find(std::string("clock is ") + past.said + " its upstream's"), std::string::npos) << *why;
    EXPECT_NE(why->find("past the 15000 ms an upstream may correct"), std::string::npos) << *why;
    EXPECT_NE(why->find("seals no block, says none is final and answers no time"), std::string::npos) << *why;
    EXPECT_NE(why->find("until the two agree within it (check this host's time sync first)"), std::string::npos)
        << "either clock may be the wrong one: " << *why;
  }
  EXPECT_EQ(bound.take(-200), -200) << "a clock set again";
  EXPECT_FALSE(bound.beyond());
  EXPECT_EQ(bound.refusal(), std::nullopt);
}

// OT002: besides at start and on a new generation, the offset is measured again every recheckEvery
// (kRecheckInterval, the upstreams' re-rank interval), so a clock that drifts or is stepped is seen.
TEST(ClockFollowerTest, MeasuresAgainAtItsInterval) {
  EXPECT_EQ(kRecheckInterval, std::chrono::seconds(60));
  EXPECT_EQ(ClockFollower::Hooks{}.recheckEvery, kRecheckInterval);
  FakeUpstream upstream;
  upstream.skewMs = 20'000;
  std::vector<int64_t> applied;
  ClockFollower::Hooks hooks;
  hooks.generation = []() { return uint64_t{1}; };
  hooks.fetch = upstream.fetch();
  hooks.apply = [&](int64_t offsetMs) { applied.push_back(offsetMs); };
  hooks.recheckEvery = std::chrono::seconds(2); // seconds of margin on a loaded runner
  ClockFollower follower(std::move(hooks));
  follower.calibratedFor(1);

  follower.maintain();
  EXPECT_TRUE(applied.empty()) << "just calibrated";
  std::this_thread::sleep_for(std::chrono::milliseconds(2'100));
  follower.maintain();
  ASSERT_EQ(applied.size(), 1u) << "measured again once the interval passed";
  EXPECT_LE(std::abs(applied[0] - 20'000), 50) << "as measured: the node bounds it (ClockBound)";
  follower.maintain();
  EXPECT_EQ(applied.size(), 1u) << "and not again before the next interval";
}

// OT002 with more than one upstream: when the one followed answers past the bound (its time, or this clock, is
// wrong) or not at all, the others are measured in turn and the first within the bound is taken, so one wrong
// upstream does not stop a node that can reach a right one. None within it: the followed one's answer (the node is
// past the bound and says so), else the first other's; none answers: the offset in use stays.
TEST(ClockFollowerTest, PastTheBoundThroughTheOneFollowedItMeasuresThroughTheOthers) {
  struct Upstream {
    int64_t skewMs;
    bool fail;
  };
  struct Row {
    const char* what;
    std::vector<Upstream> upstreams; // the one followed first
    std::optional<int64_t> applied;
    std::vector<size_t> asked;
  };
  const std::vector<Row> rows{
      {"one wrong followed, one right", {{20'000, false}, {300, false}}, 300, {1, 1}},
      {"the one followed right: no other asked", {{300, false}, {20'000, false}}, 300, {1, 0}},
      {"at the bound is within it", {{20'000, false}, {-15'000, false}}, -15'000, {1, 1}},
      {"the first right one taken", {{20'000, false}, {-20'000, false}, {100, false}, {200, false}}, 100, {1, 1, 1, 0}},
      {"none within: the followed one's", {{20'000, false}, {-20'000, false}}, 20'000, {1, 1}},
      {"the followed one silent, the other wrong", {{0, true}, {-20'000, false}}, -20'000, {1, 1}},
      {"the followed one silent, the others right after one silent",
       {{0, true}, {0, true}, {-400, false}},
       -400,
       {1, 1, 1}},
      {"none answers: nothing applied", {{0, true}, {0, true}}, std::nullopt, {1, 1}},
  };
  for (const auto& row : rows) {
    std::vector<std::unique_ptr<FakeUpstream>> upstreams;
    for (const auto& u : row.upstreams) {
      upstreams.push_back(std::make_unique<FakeUpstream>());
      upstreams.back()->skewMs = u.skewMs;
      upstreams.back()->fail = u.fail;
    }
    std::vector<int64_t> applied;
    ClockFollower::Hooks hooks;
    hooks.generation = []() { return uint64_t{2}; };
    hooks.fetch = upstreams[0]->fetch();
    hooks.others = [&upstreams]() {
      std::vector<Fetch> others;
      for (size_t i = 1; i < upstreams.size(); ++i) {
        others.push_back(upstreams[i]->fetch());
      }
      return others;
    };
    hooks.apply = [&](int64_t offsetMs) { applied.push_back(offsetMs); };
    ClockFollower follower(std::move(hooks));
    follower.calibratedFor(1);
    follower.maintain(); // generation 2 in force: measured now

    if (row.applied) {
      ASSERT_EQ(applied.size(), 1u) << row.what;
      EXPECT_LE(std::abs(applied[0] - *row.applied), 50) << row.what << ": " << applied[0];
    } else {
      EXPECT_TRUE(applied.empty()) << row.what;
    }
    for (size_t i = 0; i < upstreams.size(); ++i) {
      EXPECT_EQ(upstreams[i]->asked > 0, row.asked[i] > 0) << row.what << ": upstream " << i;
    }
  }
}

// The rule both the start and a running node choose by (UpstreamChoice): answers in the order asked, the one followed
// first; the first within the bound is taken and no further one asked; none within, the first that answered; none
// answered, none.
TEST(UpstreamChoiceTest, TheFirstWithinTheBoundElseTheFirstThatAnswered) {
  const std::optional<int64_t> silent;
  struct Row {
    const char* what;
    std::vector<std::optional<int64_t>> answers;
    std::optional<size_t> chosen;
    size_t asked; // offered before it said "ask no further", or all
  };
  const std::vector<Row> rows{
      {"one upstream, within", {300}, 0, 1},
      {"one upstream, past", {20'000}, 0, 1},
      {"one upstream, silent", {silent}, std::nullopt, 1},
      {"the one followed right: no other asked", {300, 20'000}, 0, 1},
      {"one wrong followed, one right", {20'000, 300}, 1, 2},
      {"at the bound is within it", {20'000, -15'000}, 1, 2},
      {"one past the bound is not", {15'001, -15'001}, 0, 2},
      {"the first right one taken", {20'000, -20'000, 100, 200}, 2, 3},
      {"none within: the first that answered", {silent, 20'000, -20'000}, 1, 3},
      {"silent, silent, right", {silent, silent, -400}, 2, 3},
      {"none answers", {silent, silent}, std::nullopt, 2},
      {"the int64 ends are past it", {std::numeric_limits<int64_t>::min(), std::numeric_limits<int64_t>::max()}, 0, 2},
  };
  for (const auto& row : rows) {
    UpstreamChoice choice;
    size_t asked = 0;
    for (const auto& answer : row.answers) {
      ++asked;
      if (choice.offer(answer)) {
        break;
      }
    }
    EXPECT_EQ(asked, row.asked) << row.what;
    EXPECT_EQ(choice.chosen(), row.chosen) << row.what;
  }
}
