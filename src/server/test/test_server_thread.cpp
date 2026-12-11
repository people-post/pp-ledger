#include "server/BlockAddPolicy.h"
#include "server/BlockWaitList.h"
#include "server/MinerRegistry.h"
#include "server/RequestQueue.h"
#include "server/BlockSync.h"
#include "server/NodeConfig.h"
#include "server/Server.h"
#include "ledger/network/LedgerRpcProtocol.h"
#include "ledger/common/BinaryPack.hpp"
#include "ledger/common/Utilities.h"
#include "common/io/Json.h"

#include <gtest/gtest.h>

#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <set>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace pp;
using namespace pp::ledger;

namespace {

using namespace std::chrono_literals;

// --- RequestQueue ---

TEST(RequestQueueTest, PopsInOrderAndTimesOutWhenEmpty) {
  RequestQueue queue(4);
  ASSERT_TRUE(queue.push("", "a", [](std::string) {}));
  ASSERT_TRUE(queue.push("", "b", [](std::string) {}));
  auto first = queue.popUntil(RequestQueue::Clock::now() + 10ms);
  auto second = queue.popUntil(RequestQueue::Clock::now() + 10ms);
  ASSERT_TRUE(first && second);
  EXPECT_EQ(first->body, "a");
  EXPECT_EQ(second->body, "b");
  EXPECT_FALSE(queue.popUntil(RequestQueue::Clock::now() + 10ms));
}

TEST(RequestQueueTest, RefusesWhenFullOrClosed) {
  RequestQueue queue(1);
  ASSERT_TRUE(queue.push("", "a", [](std::string) {}));
  EXPECT_FALSE(queue.push("", "b", [](std::string) {}));
  auto pending = queue.close();
  ASSERT_EQ(pending.size(), 1u);
  EXPECT_EQ(pending.front().body, "a");
  EXPECT_TRUE(queue.isClosed());
  EXPECT_FALSE(queue.push("", "c", [](std::string) {}));
  EXPECT_FALSE(queue.popUntil(RequestQueue::Clock::now() + 10ms));
}

constexpr auto kLow = RequestQueue::Lane::Low;

std::string popBodies(RequestQueue& queue, size_t n) {
  std::string out;
  for (size_t i = 0; i < n; ++i) {
    auto item = queue.popUntil(RequestQueue::Clock::now() + 10ms);
    out += item ? item->body : "-";
  }
  return out;
}

TEST(RequestQueueTest, LowLaneIsServedAfterAStreakOfNormalWork) {
  RequestQueue queue(64);
  for (char c : std::string("ABCDEFGHIJ")) {
    ASSERT_TRUE(queue.push("", std::string(1, c), [](std::string) {}));
  }
  ASSERT_TRUE(queue.push("p", "x", [](std::string) {}, kLow));
  ASSERT_TRUE(queue.push("p", "y", [](std::string) {}, kLow));
  EXPECT_EQ(popBodies(queue, 12), "ABCDxEFGHyIJ");
}

TEST(RequestQueueTest, LowLaneAloneIsServedRightAway) {
  RequestQueue queue(64);
  ASSERT_TRUE(queue.push("p", "x", [](std::string) {}, kLow));
  EXPECT_EQ(popBodies(queue, 1), "x");
}

TEST(RequestQueueTest, ReadFloodGetsBusyWithoutCrowdingOutNormalWork) {
  RequestQueue queue(8); // Low lane holds 2
  ASSERT_TRUE(queue.push("p1", "r1", [](std::string) {}, kLow));
  ASSERT_TRUE(queue.push("p2", "r2", [](std::string) {}, kLow));
  EXPECT_FALSE(queue.push("p3", "r3", [](std::string) {}, kLow));
  for (int i = 0; i < 8; ++i) {
    EXPECT_TRUE(queue.push("", "n", [](std::string) {})) << i;
  }
  EXPECT_FALSE(queue.push("", "n", [](std::string) {}));
  EXPECT_EQ(queue.close().size(), 10u); // both lanes are handed back on close
}

// lr8 (LR009): a flood of strangers' reads fills the lanes it may; a miner's sync still gets in, and
// goes first — but cannot hold up everyone else for good.
TEST(RequestQueueTest, TrustedPeersHaveTheirOwnLaneServedFirst) {
  const auto kTrusted = RequestQueue::Lane::Trusted;
  RequestQueue queue(8); // Low lane holds 2
  ASSERT_TRUE(queue.push("s1", "r", [](std::string) {}, kLow));
  ASSERT_TRUE(queue.push("s2", "r", [](std::string) {}, kLow));
  EXPECT_FALSE(queue.push("s3", "r", [](std::string) {}, kLow)) << "strangers' reads fill their lane";
  for (int i = 0; i < 8; ++i) {
    ASSERT_TRUE(queue.push("s", "n", [](std::string) {}));
  }
  for (size_t i = 0; i < RequestQueue::kTrustedPerOther + 1; ++i) {
    ASSERT_TRUE(queue.push("miner", "t", [](std::string) {}, kTrusted)) << i;
  }
  EXPECT_EQ(popBodies(queue, RequestQueue::kTrustedPerOther + 2),
            std::string(RequestQueue::kTrustedPerOther, 't') + "nt")
      << "trusted first, another lane's turn after a streak";
}

TEST(RequestQueueTest, TrustedLaneIsBounded) {
  RequestQueue queue(8);
  for (size_t i = 0; i < RequestQueue::kTrustedCapacity; ++i) {
    ASSERT_TRUE(queue.push("miner", "t", [](std::string) {}, RequestQueue::Lane::Trusted));
  }
  EXPECT_FALSE(queue.push("miner", "t", [](std::string) {}, RequestQueue::Lane::Trusted));
  EXPECT_TRUE(queue.push("s", "n", [](std::string) {})) << "the other lanes keep their own room";
  EXPECT_EQ(queue.close().size(), RequestQueue::kTrustedCapacity + 1);
}

TEST(RequestQueueTest, OnePeerCannotTakeTheWholeLowLane) {
  RequestQueue queue(1024); // Low lane holds 256
  for (size_t i = 0; i < RequestQueue::kLowPerPeer; ++i) {
    ASSERT_TRUE(queue.push("greedy", "r", [](std::string) {}, kLow));
  }
  EXPECT_FALSE(queue.push("greedy", "r", [](std::string) {}, kLow));
  EXPECT_TRUE(queue.push("other", "r", [](std::string) {}, kLow));
  ASSERT_TRUE(queue.popUntil(RequestQueue::Clock::now() + 10ms)); // one of greedy's
  EXPECT_TRUE(queue.push("greedy", "r", [](std::string) {}, kLow));
}

// --- Server: requests handled one at a time on the serving thread ---

/** Echo server; records which thread handled each request and the max overlap. */
class EchoServer : public Server {
public:
  EchoServer() { echoTypes(); }
  /** What HEALTH would report now (the base's part). */
  Client::NodeHealth healthNow() const {
    Client::NodeHealth health;
    fillHealth(health);
    return health;
  }
  void handleNow(uint32_t type, Handler handler) { handle(type, std::move(handler)); }

  using Server::addUpstream;
  using Server::enqueueRequest;
  using Server::followUpstream;
  using Server::isTrustedPeer;
  using Server::laneFor;
  using Server::loadIdentityKeyIfGiven;
  using Server::loadOrCreateIdentityKey;
  using Server::noteMinerPeer;
  using Server::packResponse;
  using Server::postToServerThread;
  using Server::requestRestart;
  using Server::runStartupSync;
  using Server::serveRequestsFor;
  using Server::serveTasksUntil;
  using Server::setAllowedPeers;
  using Server::setNetworkTuning;
  using Server::setRequestLimits;
  using Server::setUpstreams;
  using Server::stopAmpServer;

  std::atomic<int> active{0};
  std::atomic<int> maxActive{0};
  std::atomic<int> handled{0};
  std::mutex threadsMu;
  std::vector<std::thread::id> threads;

protected:
  std::string getSignatureFileName() const override { return ".test"; }
  std::string getLogFileName() const override { return "test.log"; }
  std::string getServerName() const override { return "EchoServer"; }
  void runLoop() override {}

  /** Echoes every request type the tests send; "defer" holds the reply until the test completes it (like an outbound call). */
  void echoTypes() {
    for (uint32_t type : {uint32_t{1}, Client::T_REQ_BLOCK_ADD, Client::T_REQ_BLOCK_GET, Client::T_REQ_EQUIVOCATION_ADD,
                          Client::T_REQ_MINER_LIST, Client::T_REQ_REGISTER, Client::T_REQ_STATUS, Client::T_REQ_TX_ADD,
                          Client::T_REQ_TX_PULL}) {
      handleLater(type, [this](const Client::Request& request, const RequestQueue::Reply& reply) {
        if (request.payload == "defer") {
          deferredReply = reply;
          deferredThread = std::this_thread::get_id();
          return;
        }
        reply(echo(request));
      });
    }
  }

public:
  RequestQueue::Reply deferredReply;
  std::thread::id deferredThread;
  /** Set to serve BLOCK_WAIT (like a beacon / relay). */
  std::optional<uint64_t> tip;
  std::optional<Client::SignedTip> signedTip;

protected:
  std::optional<uint64_t> blockWaitTip() const override { return tip; }
  void fillHealth(Client::NodeHealth& health) const override {
    Server::fillHealth(health);
    health.role = "echo";
  }
  std::optional<Client::SignedTip> latestSignedTip() const override { return signedTip; }

public:
protected:
  std::string echo(const Client::Request& request) {
    const int now = ++active;
    int seen = maxActive.load();
    while (now > seen && !maxActive.compare_exchange_weak(seen, now)) {
    }
    {
      std::lock_guard<std::mutex> lock(threadsMu);
      threads.push_back(std::this_thread::get_id());
    }
    if (request.payload == "throw") {
      --active;
      throw std::runtime_error("boom");
    }
    std::this_thread::sleep_for(1ms);
    ++handled;
    --active;
    return packResponse(request.payload);
  }
};

std::string packRequest(const std::string& payload, uint32_t type = 1) {
  Client::Request request;
  request.type = type;
  request.payload = payload;
  return utl::binaryPack(request);
}

/** Collects replies from any thread. */
struct Replies {
  std::mutex mu;
  std::vector<Client::Response> items;

  RequestQueue::Reply sink() {
    return [this](std::string body) {
      auto response = utl::binaryUnpack<Client::Response>(body);
      std::lock_guard<std::mutex> lock(mu);
      items.push_back(response ? *response : Client::Response{});
    };
  }
  size_t size() {
    std::lock_guard<std::mutex> lock(mu);
    return items.size();
  }
};

TEST(ServerThreadTest, HandlesRequestsFromManyThreadsOneAtATimeOnServerThread) {
  EchoServer server;
  Replies replies;
  constexpr int kProducers = 4;
  constexpr int kPerProducer = 25;

  std::vector<std::thread> producers;
  for (int p = 0; p < kProducers; ++p) {
    producers.emplace_back([&, p]() {
      for (int i = 0; i < kPerProducer; ++i) {
        server.enqueueRequest(packRequest(std::to_string(p) + ":" + std::to_string(i)), replies.sink());
      }
    });
  }
  const auto until = std::chrono::steady_clock::now() + 10s;
  while (replies.size() < kProducers * kPerProducer && std::chrono::steady_clock::now() < until) {
    server.serveRequestsFor(20ms);
  }
  for (auto& t : producers) {
    t.join();
  }

  ASSERT_EQ(replies.size(), static_cast<size_t>(kProducers * kPerProducer));
  EXPECT_EQ(server.handled.load(), kProducers * kPerProducer);
  EXPECT_EQ(server.maxActive.load(), 1);
  for (const auto& id : server.threads) {
    EXPECT_EQ(id, std::this_thread::get_id());
  }
  for (const auto& r : replies.items) {
    EXPECT_EQ(r.errorCode, 0);
  }
}

// A serve turn ends when its budget is spent, even with requests still arriving: the role's run loop
// (sync, a leader's block) gets its turn between them.
TEST(ServerThreadTest, AServeTurnEndsWithItsBudgetUnderSteadyArrivals) {
  // Before the server: it answers what is still queued when it goes.
  auto served = std::make_shared<std::atomic<int>>(0);
  EchoServer server;
  server.handleNow(Client::T_REQ_STATUS, [served](const Client::Request&) {
    std::this_thread::sleep_for(1ms);
    ++*served;
    return Service::Roe<std::string>("slow");
  });
  std::atomic<bool> feeding{true};
  std::thread feeder([&]() {
    const auto stopAt = std::chrono::steady_clock::now() + 2s; // a turn that never ends still does
    while (feeding.load() && std::chrono::steady_clock::now() < stopAt) {
      server.enqueueRequest(packRequest("x", Client::T_REQ_STATUS), [](std::string) {});
      std::this_thread::sleep_for(500us);
    }
  });
  std::this_thread::sleep_for(5ms); // something queued
  const auto start = std::chrono::steady_clock::now();
  server.serveRequestsFor(50ms);
  const auto took = std::chrono::steady_clock::now() - start;
  feeding = false;
  feeder.join();
  EXPECT_LT(took, 500ms) << "the turn ran on while requests kept coming";
  EXPECT_GT(served->load(), 0);
}

// A miner's registration trusts the one peer it names; a newer one moves the trust, so one account
// cannot keep many peers trusted.
TEST(ServerThreadTest, AMinerHasOneTrustedPeer) {
  EchoServer server;
  server.noteMinerPeer(7, "peer-a");
  EXPECT_TRUE(server.isTrustedPeer("peer-a"));
  server.noteMinerPeer(7, "peer-b");
  EXPECT_TRUE(server.isTrustedPeer("peer-b"));
  EXPECT_FALSE(server.isTrustedPeer("peer-a")) << "the miner moved to peer-b";
  server.noteMinerPeer(8, "peer-c");
  EXPECT_TRUE(server.isTrustedPeer("peer-b"));
  EXPECT_TRUE(server.isTrustedPeer("peer-c")) << "another miner's peer";
  EXPECT_FALSE(server.isTrustedPeer("peer-d"));
}

TEST(ServerThreadTest, RepliesBusyWhenQueueIsFull) {
  EchoServer server;
  server.setRequestLimits(2, 8000ms);
  Replies replies;
  server.enqueueRequest(packRequest("a"), replies.sink());
  server.enqueueRequest(packRequest("b"), replies.sink());
  server.enqueueRequest(packRequest("c"), replies.sink());

  ASSERT_EQ(replies.size(), 1u); // refused at once, not queued
  EXPECT_EQ(replies.items[0].errorCode, Client::E_BUSY);
  EXPECT_EQ(replies.items[0].retryAfterMs, EchoServer::kBusyRetryAfterMs);
  EXPECT_NE(replies.items[0].payload.find("busy"), std::string::npos);

  server.serveRequestsFor(50ms);
  EXPECT_EQ(replies.size(), 3u);
  EXPECT_EQ(server.handled.load(), 2);
}

// One handler table: a type with no handler is refused, and a handler registered later replaces
// the one before it.
TEST(ServerThreadTest, RequestsGoThroughTheHandlerTable) {
  EchoServer server;
  Replies replies;
  server.enqueueRequest(packRequest("x", Client::T_REQ_ACCOUNT_GET), replies.sink()); // no handler
  server.serveRequestsFor(50ms);
  ASSERT_EQ(replies.size(), 1u);
  EXPECT_NE(replies.items[0].errorCode, 0);
  EXPECT_EQ(replies.items[0].payload, "Unsupported request type: " + std::to_string(Client::T_REQ_ACCOUNT_GET));
  EXPECT_EQ(server.handled.load(), 0);

  server.handleNow(Client::T_REQ_STATUS, [](const Client::Request&) { return Service::Roe<std::string>("now"); });
  server.enqueueRequest(packRequest("x", Client::T_REQ_STATUS), replies.sink());
  server.serveRequestsFor(50ms);
  ASSERT_EQ(replies.size(), 2u);
  EXPECT_EQ(replies.items[1].errorCode, 0);
  EXPECT_EQ(replies.items[1].payload, "now") << "the later registration replaced the echo";
  EXPECT_EQ(server.handled.load(), 0);
}

TEST(ServerThreadTest, NetworkTuningSizesTheRequestQueue) {
  EchoServer server;
  pp::ledger::network::NetworkTuning tuning;
  tuning.requestQueueCapacity = 1;
  server.setNetworkTuning(tuning);
  Replies replies;
  server.enqueueRequest(packRequest("a"), replies.sink());
  server.enqueueRequest(packRequest("b"), replies.sink());

  ASSERT_EQ(replies.size(), 1u);
  EXPECT_NE(replies.items[0].payload.find("busy"), std::string::npos);
  server.serveRequestsFor(50ms);
  EXPECT_EQ(server.handled.load(), 1);
}

TEST(ServerThreadTest, UpwardWritesAreRefusedFromOwnUpstream) {
  EchoServer server;
  ASSERT_TRUE(server.setUpstreams({"/ip4/127.0.0.1/udp/8517/adp/2/p2p/upstream-peer"}));
  Replies replies;
  server.enqueueRequest(packRequest("from-up", Client::T_REQ_BLOCK_ADD), replies.sink(), "upstream-peer");
  server.enqueueRequest(packRequest("reg-up", Client::T_REQ_REGISTER), replies.sink(), "upstream-peer");
  server.enqueueRequest(packRequest("from-down", Client::T_REQ_BLOCK_ADD), replies.sink(), "miner-peer");
  server.enqueueRequest(packRequest("status-up", Client::T_REQ_STATUS), replies.sink(), "upstream-peer");
  server.enqueueRequest(packRequest("list-up", Client::T_REQ_MINER_LIST), replies.sink(), "upstream-peer");
  server.enqueueRequest(packRequest("tx-up", Client::T_REQ_TX_ADD), replies.sink(), "upstream-peer");
  server.enqueueRequest(packRequest("pull-up", Client::T_REQ_TX_PULL), replies.sink(), "upstream-peer");
  server.enqueueRequest(packRequest("evidence-up", Client::T_REQ_EQUIVOCATION_ADD), replies.sink(), "upstream-peer");
  server.serveRequestsFor(50ms);

  // The upstream is trusted (LR009): its requests are served first, the miner's after.
  ASSERT_EQ(replies.size(), 8u);
  EXPECT_NE(replies.items[6].errorCode, 0); // evidence travels up; down it rides STATUS
  EXPECT_NE(replies.items[4].errorCode, 0); // transactions only travel up
  EXPECT_NE(replies.items[5].errorCode, 0); // the pool lives upstream
  EXPECT_NE(replies.items[3].errorCode, 0); // the registry lives upstream
  EXPECT_NE(replies.items[0].errorCode, 0);
  EXPECT_NE(replies.items[0].payload.find("upstream"), std::string::npos);
  EXPECT_NE(replies.items[1].errorCode, 0);
  EXPECT_EQ(replies.items[7].errorCode, 0); // a downstream may submit blocks
  EXPECT_EQ(replies.items[2].errorCode, 0); // reads are fine either way
  EXPECT_EQ(server.handled.load(), 2);      // refused ones never reached a handler
}

// bp2b: a node may have several upstreams but follows one; only that one is "its upstream". A relay
// that was below this one may be its candidate upstream and still send it writes.
TEST(ServerThreadTest, OnlyTheUpstreamFollowedIsRefusedUpwardWrites) {
  EchoServer server;
  ASSERT_TRUE(
      server.setUpstreams({"/ip4/127.0.0.1/udp/8517/adp/2/p2p/peer-a", "/ip4/127.0.0.1/udp/8518/adp/2/p2p/peer-b"}));
  server.setAllowedPeers(std::set<std::string>{});
  Replies replies;
  server.enqueueRequest(packRequest("a", Client::T_REQ_TX_ADD), replies.sink(), "peer-a");
  server.enqueueRequest(packRequest("b", Client::T_REQ_TX_ADD), replies.sink(), "peer-b");
  server.serveRequestsFor(50ms);
  ASSERT_EQ(replies.size(), 2u);
  EXPECT_NE(replies.items[0].errorCode, 0) << "the first is followed at start";
  EXPECT_EQ(replies.items[1].errorCode, 0) << "a candidate, not followed: allowed, and may write";

  ASSERT_TRUE(server.followUpstream("/ip4/127.0.0.1/udp/8518/adp/2/p2p/peer-b"));
  ASSERT_TRUE(server.addUpstream("/ip4/127.0.0.1/udp/9001/adp/2/p2p/gateway"));
  server.enqueueRequest(packRequest("a", Client::T_REQ_TX_ADD), replies.sink(), "peer-a");
  server.enqueueRequest(packRequest("b", Client::T_REQ_TX_ADD), replies.sink(), "peer-b");
  server.enqueueRequest(packRequest("g", Client::T_REQ_STATUS), replies.sink(), "gateway");
  server.serveRequestsFor(50ms);
  ASSERT_EQ(replies.size(), 5u);
  EXPECT_EQ(replies.items[2].errorCode, 0);
  EXPECT_NE(replies.items[3].errorCode, 0);
  EXPECT_EQ(replies.items[4].errorCode, 0) << "an added upstream passes allowedPeers";
  EXPECT_FALSE(server.addUpstream("/ip4/127.0.0.1/udp/9001"));
  EXPECT_FALSE(server.followUpstream("/ip4/127.0.0.1/udp/9001"));
}

TEST(ServerThreadTest, AllowedPeersAreServedOthersRefusedBeforeQueueing) {
  EchoServer server;
  ASSERT_TRUE(server.setUpstreams({"/ip4/127.0.0.1/udp/8517/adp/2/p2p/upstream-peer"}));
  server.setAllowedPeers(std::set<std::string>{"relay-a"});
  Replies replies;
  server.enqueueRequest(packRequest("stranger"), replies.sink(), "stranger");
  server.enqueueRequest(packRequest("anonymous"), replies.sink(), "");
  ASSERT_EQ(replies.size(), 2u); // refused at once, never queued
  EXPECT_NE(replies.items[0].payload.find("not allowed"), std::string::npos);
  EXPECT_NE(replies.items[1].errorCode, 0);

  server.enqueueRequest(packRequest("listed"), replies.sink(), "relay-a");
  server.enqueueRequest(packRequest("up"), replies.sink(), "upstream-peer"); // upstreams always
  server.serveRequestsFor(50ms);
  ASSERT_EQ(replies.size(), 4u);
  EXPECT_EQ(replies.items[2].errorCode, 0);
  EXPECT_EQ(replies.items[3].errorCode, 0);
  EXPECT_EQ(server.handled.load(), 2);
}

Client::NodeHealth unpackHealth(const Client::Response& response) {
  auto meta = utl::binaryUnpack<pp::ledger::Meta>(response.payload);
  Client::NodeHealth health;
  EXPECT_TRUE(meta && health.ltsFromMeta(meta.value()));
  return health;
}

TEST(ServerThreadTest, HealthIsAnsweredAtOnceToAnyPeerFromWhatTheServerThreadPublished) {
  Replies replies; // outlives the server, which answers the queued request when it closes
  EchoServer server;
  server.setAllowedPeers(std::set<std::string>{"relay-a"});
  server.enqueueRequest(packRequest("", Client::T_REQ_HEALTH), replies.sink(), "probe");
  ASSERT_EQ(replies.size(), 1u);            // answered without queueing
  EXPECT_NE(replies.items[0].errorCode, 0); // nothing published yet: starting

  server.serveRequestsFor(10ms); // the server thread publishes
  // A request waiting in the queue does not hold a probe up.
  server.enqueueRequest(packRequest("queued"), replies.sink(), "relay-a");
  server.enqueueRequest(packRequest("", Client::T_REQ_HEALTH), replies.sink(), "stranger");
  ASSERT_EQ(replies.size(), 2u);
  ASSERT_EQ(replies.items[1].errorCode, 0);
  const auto health = unpackHealth(replies.items[1]);
  EXPECT_EQ(health.role, "echo");
  EXPECT_TRUE(health.live());
  EXPECT_FALSE(health.readyNow()); // the base reports not ready; roles decide
  EXPECT_EQ(health.notReady, "not ready");
  EXPECT_EQ(server.handled.load(), 0);
}

TEST(ServerThreadTest, WithoutAllowedPeersAnyoneIsServed) {
  EchoServer server;
  Replies replies;
  server.enqueueRequest(packRequest("x"), replies.sink(), "anyone");
  server.serveRequestsFor(50ms);
  ASSERT_EQ(replies.size(), 1u);
  EXPECT_EQ(replies.items[0].errorCode, 0);
}

TEST(ServerThreadTest, ParseAllowedPeers) {
  auto parse = [](const std::string& json) {
    auto value = pp::common::io::valueFromJsonString(json);
    return NodeConfig::parseAllowedPeers(*pp::common::asObject(value.value()));
  };
  EXPECT_FALSE(parse(R"({"port": 1})").value().has_value()); // absent: anyone
  EXPECT_EQ(parse(R"({"allowedPeers": ["a", "b"]})").value()->size(), 2u);
  EXPECT_TRUE(parse(R"({"allowedPeers": []})").value()->empty()); // only upstreams
  EXPECT_FALSE(parse(R"({"allowedPeers": "a"})").isOk());
  EXPECT_FALSE(parse(R"({"allowedPeers": [""]})").isOk());
}

// The TCP transport's `whitelist` (IP addresses) is no longer read: a config that kept it still loads, filters no one,
// and says so at start (a warning), rather than failing a node whose old config.json still carries it.
TEST(ServerThreadTest, AnOldWhitelistKeyLoadsAndFiltersNoOne) {
  auto value = pp::common::io::valueFromJsonString(R"({"port": 8517, "whitelist": ["10.0.0.1"]})");
  NodeConfig config(8517);
  ASSERT_TRUE(config.fromJson(*pp::common::asObject(value.value())).isOk());
  EXPECT_FALSE(config.allowedPeers.has_value()) << "no PeerId list: the node serves any peer";
}

// One parser for every follower (relay, miner): `beacon` and/or `beacons`, in order and without
// repeats; the whole network anchor; the common fields.
TEST(ServerThreadTest, FollowerConfigReadsTheSameFieldsForEveryFollower) {
  const std::string a = "/ip4/127.0.0.1/udp/8517/adp/2/p2p/QmQxy7idP1HWWrhX6rzSxBp4Q94mKBzGGFjW3oCFgi69LZ";
  const std::string b = "/dns4/relay/udp/8519/adp/2/p2p/QmQxy7idP1HWWrhX6rzSxBp4Q94mKBzGGFjW3oCFgi69LZ";
  auto parse = [](const std::string& json) {
    FollowerConfig config(8519);
    auto value = pp::common::io::valueFromJsonString(json);
    auto parsed = config.fromJson(*pp::common::asObject(value.value()));
    return parsed ? pp::Roe<FollowerConfig>(config) : pp::Roe<FollowerConfig>(parsed.error());
  };
  auto one = parse(R"({"beacon": ")" + a + R"("})");
  ASSERT_TRUE(one) << one.error().message;
  EXPECT_EQ(one.value().upstreams, std::vector<std::string>{a});
  EXPECT_EQ(one.value().port, 8519u) << "no port: the role's default";

  auto both = parse(R"({"port": 9000, "beacon": ")" + a + R"(", "beacons": [")" + b + R"(", ")" + a + R"("],
                        "allowedPeers": ["p"], "networkAnchor": {"networkId": "net-1", "trustedCheckpointId": 7,
                        "predecessorDir": "old"}})");
  ASSERT_TRUE(both) << both.error().message;
  EXPECT_EQ(both.value().upstreams, (std::vector<std::string>{a, b}));
  EXPECT_EQ(both.value().port, 9000u);
  EXPECT_EQ(both.value().allowedPeers->size(), 1u);
  EXPECT_EQ(both.value().anchor.network_id, "net-1");
  EXPECT_TRUE(both.value().anchor.trusted_checkpoint_set);
  EXPECT_EQ(both.value().anchor.predecessor_dir, "old");

  EXPECT_FALSE(parse(R"({"port": 1})").isOk()) << "an upstream is required";
  EXPECT_FALSE(parse(R"({"beacons": ["not a multiaddr"]})").isOk());
  EXPECT_FALSE(parse(R"({"beacon": ")" + a + R"(", "port": 0})").isOk());

  // LR005: the link table and the handshake backlog, like TCP's connections and listen backlog.
  EXPECT_EQ(one.value().maxLinks, NodeConfig::kDefaultMaxLinks);
  EXPECT_EQ(one.value().handshakeBacklog, NodeConfig::kDefaultHandshakeBacklog);
  auto sized = parse(R"({"beacon": ")" + a + R"(", "maxLinks": 4000, "handshakeBacklog": 500})");
  ASSERT_TRUE(sized) << sized.error().message;
  EXPECT_EQ(sized.value().maxLinks, 4000u);
  EXPECT_EQ(sized.value().handshakeBacklog, 500u);
  EXPECT_FALSE(parse(R"({"beacon": ")" + a + R"(", "maxLinks": 0})").isOk());
  EXPECT_FALSE(parse(R"({"beacon": ")" + a + R"(", "maxLinks": 10, "handshakeBacklog": 20})").isOk());

  // lr8 (M12): the socket's buffers; 0 leaves the OS default.
  EXPECT_EQ(one.value().udpBufferBytes, NodeConfig::kDefaultUdpBufferBytes);
  auto buffers = parse(R"({"beacon": ")" + a + R"(", "udpBufferBytes": 0})");
  ASSERT_TRUE(buffers) << buffers.error().message;
  EXPECT_EQ(buffers.value().udpBufferBytes, 0u);
  EXPECT_FALSE(parse(R"({"beacon": ")" + a + R"(", "udpBufferBytes": 2147483648})").isOk());

  // Amp's budgets: a serving node's (as on a host) unless the config says otherwise, key by key.
  const auto serving = network::ServingNodeLinkBudgets();
  const auto& standard = one.value().ampBudgets;
  EXPECT_EQ(standard.pre_session.per_source, 256u);
  EXPECT_EQ(standard.pre_session.max_sources, 16384u);
  EXPECT_EQ(standard.pre_session.per_association, 256u);
  EXPECT_EQ(standard.opens.per_window, 2048u);
  EXPECT_EQ(standard.min_rekey_interval, std::chrono::seconds(10));
  auto budgets = parse(R"({"beacon": ")" + a + R"(", "ampBudgets": {"perSource": 1024, "opens": 0}})");
  ASSERT_TRUE(budgets) << budgets.error().message;
  EXPECT_EQ(budgets.value().ampBudgets.pre_session.per_source, 1024u);
  EXPECT_EQ(budgets.value().ampBudgets.opens.per_window, 0u) << "0: that limit off";
  EXPECT_EQ(budgets.value().ampBudgets.pre_session.max_sources, serving.pre_session.max_sources) << "the rest stay";
  pp::common::Object written;
  budgets.value().toJson(written, "");
  const pp::common::Object* json = written.getObject("ampBudgets");
  ASSERT_NE(json, nullptr);
  EXPECT_EQ(json->size(), 2u) << "only what differs from the serving node's";
  pp::common::Object plain;
  one.value().toJson(plain, "");
  EXPECT_FALSE(plain.contains("ampBudgets"));
  EXPECT_FALSE(parse(R"({"beacon": ")" + a + R"(", "ampBudgets": 5})").isOk());
  EXPECT_FALSE(parse(R"({"beacon": ")" + a + R"(", "ampBudgets": {"opens": -1}})").isOk());
  EXPECT_FALSE(parse(R"({"beacon": ")" + a + R"(", "ampBudgets": {"minRekeyIntervalMs": 3600001}})").isOk());
  EXPECT_FALSE(parse(R"({"beacon": ")" + a + R"(", "ampBudgets": {"maxSources": 0}})").isOk())
      << "a source budget counts in a window of sources";
  EXPECT_TRUE(parse(R"({"beacon": ")" + a + R"(", "ampBudgets": {"perSource": 0, "maxSources": 0}})").isOk());
}

// load-resilience lr1: every request is counted once, by what became of it.
TEST(ServerThreadTest, RequestsAreCountedByOutcome) {
  Replies replies;
  EchoServer server;
  server.setRequestLimits(1, 8000ms); // one Normal, one Low
  server.enqueueRequest(packRequest("x", Client::T_REQ_STATUS), replies.sink(), "a");
  server.enqueueRequest(packRequest("x", Client::T_REQ_ACCOUNT_GET), replies.sink(), "a"); // Low; unsupported
  server.enqueueRequest(packRequest("x", Client::T_REQ_STATUS), replies.sink(), "a");      // busy: Normal full
  server.enqueueRequest(packRequest(std::string(ledger::rpc::kMaxSmallRequestBytes + 1, 'x'), Client::T_REQ_STATUS),
                        replies.sink(), "a"); // too large
  server.setAllowedPeers(std::set<std::string>{"c"});
  server.enqueueRequest(packRequest("x", Client::T_REQ_STATUS), replies.sink(), "b"); // peer not allowed
  server.serveRequestsFor(50ms);
  auto health = server.healthNow();
  EXPECT_EQ(health.requestsBusy, 1u);
  EXPECT_EQ(health.requestsRefused, 3u) << "peer, size, unsupported type";
  ASSERT_EQ(health.requests.size(), 1u);
  EXPECT_EQ(health.requests[0].type, Client::T_REQ_STATUS);
  EXPECT_EQ(health.requests[0].served, 1u);

  server.setRequestLimits(8, 1ms); // a client that has given up
  server.enqueueRequest(packRequest("x", Client::T_REQ_STATUS), replies.sink(), "c");
  std::this_thread::sleep_for(5ms);
  server.serveRequestsFor(20ms);
  EXPECT_EQ(server.healthNow().requestsExpired, 1u);
  EXPECT_EQ(server.healthNow().requests[0].served, 1u) << "an expired request is not served";
}

// LR006: a request its client has stopped waiting for is answered E_EXPIRED, not served.
TEST(ServerThreadTest, ARequestPastItsDeadlineIsNotServed) {
  Replies replies;
  EchoServer server;
  Client::Request request;
  request.type = Client::T_REQ_STATUS;
  request.payload = "late";
  request.deadlineMs = 1;
  server.enqueueRequest(utl::binaryPack(request), replies.sink(), "a");
  request.payload = "in time";
  request.deadlineMs = 60000;
  server.enqueueRequest(utl::binaryPack(request), replies.sink(), "a");
  std::this_thread::sleep_for(5ms);
  server.serveRequestsFor(50ms);
  ASSERT_EQ(replies.size(), 2u);
  EXPECT_EQ(replies.items[0].errorCode, Client::E_EXPIRED);
  EXPECT_EQ(replies.items[1].errorCode, 0);
  EXPECT_EQ(server.handled.load(), 1);
  EXPECT_EQ(server.healthNow().requestsExpired, 1u);
}

// load-resilience lr1: a run-loop turn longer than a second (a slow handler or duty) is counted.
TEST(ServerThreadTest, SlowRunLoopTurnsAreCounted) {
  EchoServer server;
  server.serveRequestsFor(1ms);
  server.serveRequestsFor(1ms);
  EXPECT_EQ(server.healthNow().loopTurnsSlow, 0u);
  std::this_thread::sleep_for(std::chrono::milliseconds(Client::NodeHealth::kSlowTurnMs + 100));
  server.serveRequestsFor(1ms);
  const auto health = server.healthNow();
  EXPECT_EQ(health.loopTurnsSlow, 1u);
  EXPECT_GE(health.loopTurnMaxMs, static_cast<uint64_t>(Client::NodeHealth::kSlowTurnMs + 100));
}

// The identity key is created on first start and reloaded after; with a
// relative work dir (pp-beacon -d beacon) the path must not double up.
TEST(ServerThreadTest, IdentityKeyWithRelativeWorkDirIsCreatedThenReloaded) {
  const std::string dir = "pp-ledger-relative-identity-test";
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  {
    EchoServer server;
    ASSERT_TRUE(server.run(dir).isOk());
    auto first = server.loadOrCreateIdentityKey();
    ASSERT_TRUE(first.isOk()) << first.error().message;
    auto again = server.loadOrCreateIdentityKey();
    ASSERT_TRUE(again.isOk()) << again.error().message;
    EXPECT_EQ(first.value(), again.value());
    EXPECT_TRUE(std::filesystem::exists(std::filesystem::path(dir) / "keys" / "amp-identity.txt"));
  }
  std::filesystem::remove_all(dir, ec);
}

namespace {

/** Sets or clears an environment variable (POSIX setenv / unsetenv; MSVC _putenv_s, "" clears). */
void setEnvVar(const char* name, const std::string& value) {
#ifdef _WIN32
  _putenv_s(name, value.c_str());
#else
  setenv(name, value.c_str(), 1);
#endif
}

void clearEnvVar(const char* name) {
#ifdef _WIN32
  _putenv_s(name, "");
#else
  unsetenv(name);
#endif
}

} // namespace

// A miner's identity (loadIdentityKeyIfGiven): none unless given — the environment first, then an
// existing keys/amp-identity.txt — and nothing is created, so a miner without one keeps its first
// signing key's peer id.
TEST(ServerThreadTest, AnIdentityKeyIsTakenOnlyWhenGiven) {
  const std::string dir = "pp-ledger-given-identity-test";
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  clearEnvVar("PP_LEDGER_IDENTITY_KEY");
  clearEnvVar("PP_LEDGER_IDENTITY_KEY_FILE");
  {
    EchoServer server;
    ASSERT_TRUE(server.run(dir).isOk());
    auto none = server.loadIdentityKeyIfGiven();
    ASSERT_TRUE(none.isOk()) << none.error().message;
    EXPECT_FALSE(none.value().has_value());
    EXPECT_FALSE(std::filesystem::exists(std::filesystem::path(dir) / "keys" / "amp-identity.txt")) << "none created";

    auto created = server.loadOrCreateIdentityKey(); // as a relay would, or an operator's file
    ASSERT_TRUE(created.isOk()) << created.error().message;
    auto fromFile = server.loadIdentityKeyIfGiven();
    ASSERT_TRUE(fromFile.isOk() && fromFile.value().has_value());
    EXPECT_EQ(*fromFile.value(), created.value());

    const auto other = utl::mlDsaGenerate().value();
    setEnvVar("PP_LEDGER_IDENTITY_KEY", utl::hexEncode(other.privateKey));
    auto fromEnv = server.loadIdentityKeyIfGiven();
    clearEnvVar("PP_LEDGER_IDENTITY_KEY");
    ASSERT_TRUE(fromEnv.isOk() && fromEnv.value().has_value());
    EXPECT_EQ(*fromEnv.value(), other.privateKey) << "the environment first";
  }
  std::filesystem::remove_all(dir, ec);
}

// NODE_METRICS § Build identity: a node says what it runs (the build's version and commit, never empty) and how its
// process is doing (where the platform tells).
TEST(ServerThreadTest, HealthSaysWhatTheNodeRunsAndItsProcess) {
  EchoServer server;
  const auto health = server.healthNow();
  EXPECT_FALSE(health.version.empty());
  EXPECT_FALSE(health.commit.empty()) << "\"unknown\" at least";
  ASSERT_TRUE(health.startTimeSeconds.has_value());
  EXPECT_GT(*health.startTimeSeconds, 1700000000) << "Unix seconds";
#if !defined(_WIN32)
  EXPECT_TRUE(health.cpuMs.has_value());
#endif
#if defined(__linux__)
  ASSERT_TRUE(health.threads.has_value());
  EXPECT_GE(*health.threads, 1u);
  ASSERT_TRUE(health.openFds.has_value());
  EXPECT_GE(*health.openFds, 3u) << "stdin, stdout, stderr";
#endif
  EXPECT_FALSE(health.ampTxDatagrams.has_value()) << "no Amp runtime running";
}

TEST(ServerThreadTest, SetUpstreamsRejectsMultiaddrWithoutPeerId) {
  EchoServer server;
  EXPECT_FALSE(server.setUpstreams({"/ip4/127.0.0.1/udp/8517"}));
}

TEST(ServerThreadTest, ReadsGoToTheLowLane) {
  EXPECT_EQ(EchoServer::laneFor(Client::T_REQ_BLOCK_GET), kLow);
  EXPECT_EQ(EchoServer::laneFor(Client::T_REQ_TX_GET_BY_WALLET), kLow);
  EXPECT_EQ(EchoServer::laneFor(Client::T_REQ_BLOCK_ADD), RequestQueue::Lane::Normal);
  EXPECT_EQ(EchoServer::laneFor(Client::T_REQ_TX_PULL), RequestQueue::Lane::Normal); // leader-critical
  EXPECT_EQ(EchoServer::laneFor(Client::T_REQ_CALIBRATION), RequestQueue::Lane::Normal);
}

TEST(ServerThreadTest, PeekRequestTypeMatchesThePackedRequest) {
  EXPECT_EQ(Client::peekRequestType(packRequest("payload", Client::T_REQ_BLOCK_GET)), Client::T_REQ_BLOCK_GET);
  EXPECT_EQ(Client::peekRequestType(packRequest("", 70000)), 70000u);
  EXPECT_FALSE(Client::peekRequestType("short"));
}

// --- Miner registry: renewals keep a record, silence drops it ---

Client::MinerInfo minerInfo(uint64_t id) {
  Client::MinerInfo m;
  m.id = id;
  return m;
}

TEST(MinerRegistryTest, RenewalKeepsTheRecordWithoutChangingTheVersion) {
  MinerRegistry registry;
  registry.upsert(minerInfo(1), 1000);
  const uint64_t v = registry.version();
  registry.upsert(minerInfo(1), 1060); // renewal
  EXPECT_EQ(registry.version(), v);
  EXPECT_EQ(registry.miners().at(1).tLastMessage, 1060);
  EXPECT_EQ(registry.expire(1300, 300), 0u); // renewed 240 s ago
  registry.upsert(minerInfo(2), 1310);       // joined
  EXPECT_GT(registry.version(), v);
}

TEST(MinerRegistryTest, RecordsNotRenewedWithinTheTtlAreDropped) {
  MinerRegistry registry;
  registry.upsert(minerInfo(1), 1000);
  registry.upsert(minerInfo(2), 1200);
  const uint64_t v = registry.version();
  EXPECT_EQ(registry.expire(1301, 300), 1u);
  EXPECT_FALSE(registry.miners().contains(1));
  EXPECT_TRUE(registry.miners().contains(2));
  EXPECT_GT(registry.version(), v);
}

TEST(MinerRegistryTest, OnlyANewerRegistrationIsAccepted) {
  MinerRegistry registry;
  auto first = minerInfo(1);
  first.issuedAt = 500;
  EXPECT_TRUE(registry.isNewer(first));
  registry.upsert(first, 1000);
  EXPECT_FALSE(registry.isNewer(first)); // replay
  auto later = first;
  later.issuedAt = 560;
  EXPECT_TRUE(registry.isNewer(later));
}

TEST(MinerRegistryTest, SignedRecordSurvivesTheWire) {
  auto miner = minerInfo(7);
  miner.issuedAt = 1234;
  miner.signatures = {"sig-a", std::string("sig\0b", 5)};
  Client::MinerInfo back;
  ASSERT_TRUE(back.ltsFromMeta(miner.ltsToMeta()).isOk()); // as a relay re-sends it
  EXPECT_EQ(back.signatures, miner.signatures);
  EXPECT_EQ(back.signingMessage("net"), miner.signingMessage("net"));
  EXPECT_NE(back.signingMessage("net"), miner.signingMessage("other-net"));
}

// --- BLOCK_WAIT ---

TEST(BlockWaitListTest, ParksUntilTheTipPassesOrTheHoldEnds) {
  BlockWaitList waits(8);
  const auto now = BlockWaitList::Clock::now();
  int answered = 0;
  auto reply = [&](std::string) { ++answered; };
  EXPECT_EQ(waits.park("a", 5, now + 1s, reply, /*tip=*/6).size(), 1u); // already behind: answer now
  EXPECT_TRUE(waits.park("b", 6, now + 1s, reply, 6).empty());
  EXPECT_TRUE(waits.park("c", 6, now + 10ms, reply, 6).empty());
  EXPECT_TRUE(waits.poll(6, now).empty());
  EXPECT_EQ(waits.poll(6, now + 20ms).size(), 1u); // c's hold ended
  EXPECT_EQ(waits.poll(7, now + 20ms).size(), 1u); // the tip passed b
  EXPECT_EQ(waits.size(), 0u);
}

TEST(BlockWaitListTest, OneWaitPerPeerAndBounded) {
  BlockWaitList waits(1);
  const auto deadline = BlockWaitList::Clock::now() + 1s;
  auto reply = [](std::string) {};
  EXPECT_TRUE(waits.park("a", 6, deadline, reply, 6).empty());
  EXPECT_EQ(waits.park("a", 6, deadline, reply, 6).size(), 1u); // the older wait is answered
  EXPECT_EQ(waits.park("b", 6, deadline, reply, 6).size(), 1u); // full: answered at once
  EXPECT_EQ(waits.takeAll().size(), 1u);
}

uint64_t replyTip(const Client::Response& response) {
  return utl::binaryUnpack<Client::TipReply>(response.payload).value().nextBlockId;
}

TEST(ServerThreadTest, BlockWaitIsAnsweredWhenTheTipMoves) {
  EchoServer server;
  server.tip = 6;
  Replies replies;
  server.enqueueRequest(packRequest(utl::binaryPack(uint64_t{4}), Client::T_REQ_BLOCK_WAIT), replies.sink(), "m1");
  server.enqueueRequest(packRequest(utl::binaryPack(uint64_t{6}), Client::T_REQ_BLOCK_WAIT), replies.sink(), "m2");
  server.serveRequestsFor(20ms);
  ASSERT_EQ(replies.size(), 1u); // m1 was behind; m2 waits
  EXPECT_EQ(replyTip(replies.items[0]), 6u);

  server.tip = 7; // a block arrived
  server.serveRequestsFor(20ms);
  ASSERT_EQ(replies.size(), 2u);
  EXPECT_EQ(replies.items[1].errorCode, 0);
  EXPECT_EQ(replyTip(replies.items[1]), 7u);
}

// beacon-authority ba3: every BLOCK_WAIT answer carries the latest signed tip the node holds.
TEST(ServerThreadTest, BlockWaitAnswerCarriesTheSignedTip) {
  EchoServer server;
  server.tip = 6;
  Replies replies;
  server.enqueueRequest(packRequest(utl::binaryPack(uint64_t{4}), Client::T_REQ_BLOCK_WAIT), replies.sink(), "m1");
  server.serveRequestsFor(20ms);
  ASSERT_EQ(replies.size(), 1u);
  EXPECT_FALSE(utl::binaryUnpack<Client::TipReply>(replies.items[0].payload).value().hasSignedTip);

  Client::SignedTip tip;
  tip.networkId = "net";
  tip.generation = 1;
  tip.height = 6;
  tip.blockHash = "hash-6";
  tip.signature = "sig";
  server.signedTip = tip;
  server.enqueueRequest(packRequest(utl::binaryPack(uint64_t{4}), Client::T_REQ_BLOCK_WAIT), replies.sink(), "m1");
  server.serveRequestsFor(20ms);
  ASSERT_EQ(replies.size(), 2u);
  auto answer = utl::binaryUnpack<Client::TipReply>(replies.items[1].payload).value();
  EXPECT_EQ(answer.nextBlockId, 6u);
  ASSERT_TRUE(answer.tip().has_value());
  EXPECT_EQ(*answer.tip(), tip);
}

TEST(ServerThreadTest, BlockWaitHoldEndsWithTheTipUnchanged) {
  EchoServer server;
  network::NetworkTuning tuning;
  tuning.rpcTimeout = 1000ms; // hold = 500 ms
  server.setNetworkTuning(tuning);
  server.tip = 6;
  Replies replies;
  server.enqueueRequest(packRequest(utl::binaryPack(uint64_t{6}), Client::T_REQ_BLOCK_WAIT), replies.sink(), "m1");
  server.serveRequestsFor(300ms);
  EXPECT_EQ(replies.size(), 0u);
  server.serveRequestsFor(400ms);
  ASSERT_EQ(replies.size(), 1u);
  EXPECT_EQ(replyTip(replies.items[0]), 6u);
}

TEST(ServerThreadTest, BlockWaitIsRefusedByNodesThatDoNotServeIt) {
  EchoServer server; // a miner: no tip
  Replies replies;
  server.enqueueRequest(packRequest(utl::binaryPack(uint64_t{0}), Client::T_REQ_BLOCK_WAIT), replies.sink(), "m1");
  server.serveRequestsFor(20ms);
  ASSERT_EQ(replies.size(), 1u);
  EXPECT_NE(replies.items[0].errorCode, 0);
}

TEST(ServerThreadTest, StopAnswersParkedBlockWaits) {
  EchoServer server;
  server.tip = 6;
  Replies replies;
  server.enqueueRequest(packRequest(utl::binaryPack(uint64_t{6}), Client::T_REQ_BLOCK_WAIT), replies.sink(), "m1");
  server.serveRequestsFor(20ms);
  server.stopAmpServer();
  ASSERT_EQ(replies.size(), 1u);
  EXPECT_NE(replies.items[0].errorCode, 0);
}

TEST(ServerThreadTest, ExpiredRequestIsRefusedWithoutRunningHandler) {
  EchoServer server;
  server.setRequestLimits(8, 10ms);
  Replies replies;
  server.enqueueRequest(packRequest("stale"), replies.sink());
  std::this_thread::sleep_for(30ms);

  server.serveRequestsFor(20ms);
  ASSERT_EQ(replies.size(), 1u);
  EXPECT_NE(replies.items[0].errorCode, 0);
  EXPECT_NE(replies.items[0].payload.find("expired"), std::string::npos);
  EXPECT_EQ(server.handled.load(), 0);
}

TEST(ServerThreadTest, StopRepliesToPendingAndRefusesNew) {
  EchoServer server;
  Replies replies;
  server.enqueueRequest(packRequest("pending"), replies.sink());
  server.stopAmpServer();
  ASSERT_EQ(replies.size(), 1u);
  EXPECT_NE(replies.items[0].payload.find("stopping"), std::string::npos);

  server.enqueueRequest(packRequest("late"), replies.sink());
  ASSERT_EQ(replies.size(), 2u);
  EXPECT_NE(replies.items[1].errorCode, 0);
  EXPECT_EQ(server.handled.load(), 0);
}

TEST(ServerThreadTest, ThrowingHandlerStillReplies) {
  EchoServer server;
  Replies replies;
  server.enqueueRequest(packRequest("throw"), replies.sink());
  server.enqueueRequest(packRequest("after"), replies.sink());
  // Until both replied: a first throw can take tens of ms (Windows loads its unwind data then; 63 ms in CI).
  const auto until = std::chrono::steady_clock::now() + 10s;
  while (replies.size() < 2 && std::chrono::steady_clock::now() < until) {
    server.serveRequestsFor(20ms);
  }

  ASSERT_EQ(replies.size(), 2u);
  EXPECT_NE(replies.items[0].errorCode, 0);
  EXPECT_EQ(replies.items[1].errorCode, 0);
  EXPECT_EQ(replies.items[1].payload, "after");
}

// Phase 3: a handler that waits on an outbound call does not block the server
// thread; its completion comes back as a task and replies later.
TEST(ServerThreadTest, DeferredRequestRepliesFromCompletionWhileOthersAreServed) {
  EchoServer server;
  Replies replies;
  server.enqueueRequest(packRequest("defer"), replies.sink());
  server.enqueueRequest(packRequest("other"), replies.sink());
  server.serveRequestsFor(20ms);

  // "other" was served while "defer" is still outstanding.
  ASSERT_EQ(replies.size(), 1u);
  EXPECT_EQ(replies.items[0].payload, "other");
  ASSERT_TRUE(server.deferredReply);
  EXPECT_EQ(server.deferredThread, std::this_thread::get_id());

  // The "outbound call" completes on another thread and hops back.
  std::thread::id completionThread;
  std::thread io([&]() {
    server.postToServerThread([&]() {
      completionThread = std::this_thread::get_id();
      server.deferredReply(EchoServer::packResponse("deferred-done"));
    });
  });
  io.join();
  server.serveRequestsFor(20ms);

  ASSERT_EQ(replies.size(), 2u);
  EXPECT_EQ(replies.items[1].payload, "deferred-done");
  EXPECT_EQ(completionThread, std::this_thread::get_id());
}

TEST(ServerThreadTest, CompletionAfterStopIsDropped) {
  EchoServer server;
  server.stopAmpServer();
  bool ran = false;
  server.postToServerThread([&]() { ran = true; });
  server.serveRequestsFor(20ms);
  EXPECT_FALSE(ran);
}

} // namespace

// --- Block add check, transaction pool ---

#include "server/TxPool.h"

namespace {

/** Holds blocks 0..n-1; a block's hash is its slot number as text. */
struct FakeChain {
  std::vector<Ledger::ChainNode> blocks;
  uint64_t getNextBlockId() const { return blocks.size(); }
  Roe<Ledger::ChainNode> readBlock(uint64_t id) const {
    if (id >= blocks.size()) {
      return Error(1, "no block");
    }
    return blocks[id];
  }
  std::string calculateHash(const Ledger::Block& block) const { return std::to_string(block.slot); }
};

Ledger::ChainNode makeBlock(uint64_t index, uint64_t slot) {
  Ledger::ChainNode node;
  node.block.index = index;
  node.block.slot = slot;
  node.hash = std::to_string(slot);
  return node;
}

TEST(BlockAddPolicyTest, RepeatSucceedsConflictIsRefusedTipIsNew) {
  FakeChain chain;
  chain.blocks = {makeBlock(0, 0), makeBlock(1, 5)};
  EXPECT_EQ(checkBlockAdd(chain, makeBlock(1, 5)), BlockAddCheck::AlreadyHave);
  EXPECT_EQ(checkBlockAdd(chain, makeBlock(1, 6)), BlockAddCheck::Conflicts);
  EXPECT_EQ(checkBlockAdd(chain, makeBlock(2, 7)), BlockAddCheck::New);
  EXPECT_EQ(checkBlockAdd(chain, makeBlock(9, 9)), BlockAddCheck::New); // addBlock reports the gap
}

Ledger::Record transfer(uint64_t idempotentId, int64_t validUntil) {
  Ledger::TxDefault tx;
  tx.tokenId = 0;
  tx.fromWalletId = (1ULL << 30);
  tx.toWalletId = (1ULL << 30) + 1;
  tx.amount = 5;
  tx.fee = 1;
  tx.idempotentId = idempotentId;
  tx.validationTsMax = validUntil;
  Ledger::Record r;
  r.type = Ledger::T_DEFAULT;
  r.data = utl::binaryPack(tx);
  r.signatures = {"sig"};
  return r;
}

TEST(TxPoolTest, DuplicatesAreHeldOnceAndIncludedOnesLeave) {
  TxPool pool;
  auto a = transfer(1, 2000), b = transfer(2, 2000);
  EXPECT_EQ(pool.add(a, 1000), TxPool::Add::Added);
  EXPECT_EQ(pool.add(a, 1000), TxPool::Add::Duplicate);
  EXPECT_EQ(pool.add(b, 1000), TxPool::Add::Added);
  ASSERT_EQ(pool.pending(10).size(), 2u);
  EXPECT_EQ(pool.pending(1).front().data, a.data); // oldest first

  pool.removeIncluded({a}); // a committed block included it
  ASSERT_EQ(pool.size(), 1u);
  EXPECT_EQ(pool.pending(10).front().data, b.data);
}

TEST(TxPoolTest, ExpiresAtValidityWindowOrTtl) {
  TxPool::Limits limits;
  limits.ttlSeconds = 600;
  TxPool pool(limits);
  pool.add(transfer(1, /*validUntil=*/1100), 1000); // its own window ends first
  pool.add(transfer(2, /*validUntil=*/0), 1000);    // no window: TTL
  EXPECT_EQ(pool.expire(1100), 0u);
  EXPECT_EQ(pool.expire(1101), 1u);
  EXPECT_EQ(pool.expire(1600), 0u);
  EXPECT_EQ(pool.expire(1601), 1u);
  EXPECT_EQ(pool.size(), 0u);
}

// B034: a pull hands out no more than a block can take, oldest first, in order.
TEST(TxPoolTest, PendingStopsAtTheByteBudget) {
  TxPool pool;
  auto a = transfer(1, 2000), b = transfer(2, 2000), c = transfer(3, 2000);
  pool.add(a, 1000);
  pool.add(b, 1000);
  pool.add(c, 1000);
  const size_t one = utl::binaryPack(a).size();
  const auto two = pool.pending(10, 2 * one + one / 2);
  ASSERT_EQ(two.size(), 2u);
  EXPECT_EQ(two.back().data, b.data);
  EXPECT_TRUE(pool.pending(10, one - 1).empty());
}

// B034: the queue bounds the bytes of the request bodies it holds, not only their count.
TEST(RequestQueueTest, RefusesPastTheQueuedBytes) {
  RequestQueue queue(1024);
  const std::string big(RequestQueue::kMaxQueuedBytes / 2, 'x');
  EXPECT_TRUE(queue.push("a", big, [](std::string) {}));
  EXPECT_TRUE(queue.push("b", big, [](std::string) {}));
  EXPECT_FALSE(queue.push("c", "y", [](std::string) {})) << "full by bytes";
  ASSERT_TRUE(queue.popUntil(RequestQueue::Clock::now() + 10ms));
  EXPECT_TRUE(queue.push("c", "y", [](std::string) {})) << "room again once one is served";
}

// load-resilience lr1: what happened to submitted records, and how long the oldest has waited.
TEST(TxPoolTest, CountsWhatHappensToRecords) {
  TxPool::Limits limits;
  limits.maxRecords = 2;
  TxPool pool(limits);
  EXPECT_FALSE(pool.oldestAgeSeconds(1000));
  auto a = transfer(1, 0), b = transfer(2, 0);
  pool.add(a, 1000);
  pool.add(a, 1001);
  pool.add(b, 1005);
  pool.add(transfer(3, 0), 1005); // full
  EXPECT_EQ(pool.oldestAgeSeconds(1010), 10);
  EXPECT_EQ(pool.bytes(), a.data.size() + a.signatures[0].size() + b.data.size() + b.signatures[0].size());
  pool.removeIncluded({a});
  pool.expire(1005 + limits.ttlSeconds + 1);
  const auto& c = pool.counters();
  EXPECT_EQ(c.added, 2u);
  EXPECT_EQ(c.duplicates, 1u);
  EXPECT_EQ(c.full, 1u);
  EXPECT_EQ(c.included, 1u);
  EXPECT_EQ(c.expired, 1u);
  EXPECT_EQ(pool.size(), 0u);
  EXPECT_EQ(pool.bytes(), 0u);
}

// load-resilience lr4: no payer fills the pool alone; records that can no longer apply leave it.
TEST(TxPoolTest, ASenderHasAShareAndStaleRecordsLeave) {
  TxPool::Limits limits;
  limits.maxPerSender = 2;
  TxPool pool(limits);
  EXPECT_EQ(pool.add(transfer(1, 2000), 1000, 7), TxPool::Add::Added);
  EXPECT_EQ(pool.add(transfer(2, 2000), 1000, 7), TxPool::Add::Added);
  EXPECT_EQ(pool.add(transfer(3, 2000), 1000, 7), TxPool::Add::SenderFull);
  EXPECT_EQ(pool.add(transfer(4, 2000), 1000, 8), TxPool::Add::Added) << "another payer still has room";
  EXPECT_EQ(pool.add(transfer(5, 2000), 1000), TxPool::Add::Added) << "a record without a payer counts for none";
  EXPECT_EQ(pool.pooledBy(7), 2u);

  const auto first = transfer(1, 2000);
  EXPECT_EQ(pool.removeIf([&](const Ledger::Record& r) { return r.data == first.data; }), 1u);
  EXPECT_EQ(pool.pooledBy(7), 1u);
  EXPECT_EQ(pool.add(transfer(3, 2000), 1001, 7), TxPool::Add::Added) << "its share freed";
  EXPECT_EQ(pool.counters().senderFull, 1u);
  EXPECT_EQ(pool.counters().dropped, 1u);
  pool.removeIncluded({transfer(2, 2000), transfer(3, 2000)});
  EXPECT_EQ(pool.pooledBy(7), 0u);
}

TEST(TxPoolTest, FullPoolRefuses) {
  TxPool::Limits limits;
  limits.maxRecords = 1;
  TxPool pool(limits);
  EXPECT_EQ(pool.add(transfer(1, 2000), 1000), TxPool::Add::Added);
  EXPECT_EQ(pool.add(transfer(2, 2000), 1000), TxPool::Add::Full);
}

} // namespace

namespace {

// B034: only BLOCK_ADD and TX_ADD carry a block or a record; any other request above the small cap
// is refused before it is queued. A reply the RPC cannot carry reaches the client as an error.
TEST(ServerThreadTest, RequestsAreCappedByTypeAndOversizedRepliesBecomeErrors) {
  Replies replies;
  EchoServer server;
  const std::string large(ledger::rpc::kMaxSmallRequestBytes, 'x');
  server.enqueueRequest(packRequest(large, Client::T_REQ_STATUS), replies.sink(), "peer");
  ASSERT_EQ(replies.size(), 1u) << "refused at once, never queued";
  EXPECT_NE(replies.items[0].payload.find("too large for its type"), std::string::npos);
  server.enqueueRequest(packRequest(large, Client::T_REQ_BLOCK_ADD), replies.sink(), "peer");
  // The echo answers with the body: a reply the RPC cannot carry.
  server.enqueueRequest(packRequest(std::string(ledger::rpc::kMaxMessageBytes, 'r'), Client::T_REQ_BLOCK_ADD),
                        replies.sink(), "peer");
  server.serveRequestsFor(200ms);
  ASSERT_EQ(replies.size(), 3u);
  EXPECT_EQ(replies.items[1].errorCode, 0) << "a block-sized BLOCK_ADD is served";
  EXPECT_NE(replies.items[2].errorCode, 0);
  EXPECT_NE(replies.items[2].payload.find("larger than the RPC carries"), std::string::npos)
      << replies.items[2].payload;
}

TEST(ServerThreadTest, ServeTasksUntilRunsCompletionsAndLeavesRequestsQueued) {
  EchoServer server;
  Replies replies;
  server.enqueueRequest(packRequest("queued-request"), replies.sink());
  bool done = false;
  std::thread io([&]() { server.postToServerThread([&]() { done = true; }); });
  io.join();
  EXPECT_TRUE(server.serveTasksUntil([&]() { return done; }, std::chrono::seconds(2)));
  EXPECT_EQ(replies.size(), 0u); // the request was not served
  server.serveRequestsFor(std::chrono::milliseconds(20));
  EXPECT_EQ(replies.size(), 1u);
}

// onStart runs while Service's stop flag is still set (it is cleared after).
TEST(ServerThreadTest, ServeTasksUntilServesPostedTasks) {
  EchoServer server;
  bool done = false;
  std::thread io([&]() {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    server.postToServerThread([&]() { done = true; });
  });
  EXPECT_TRUE(server.serveTasksUntil([&]() { return done; }, std::chrono::seconds(2)));
  io.join();
}

// A stop request (SIGTERM during a startup sync) ends the wait promptly, not at its timeout.
TEST(ServerThreadTest, ServeTasksUntilEndsOnAStopRequest) {
  EchoServer server;
  std::thread stopper([&]() {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    server.setStop(true);
  });
  const auto started = std::chrono::steady_clock::now();
  EXPECT_FALSE(server.serveTasksUntil([]() { return false; }, std::chrono::seconds(30)));
  EXPECT_LT(std::chrono::steady_clock::now() - started, std::chrono::seconds(5));
  stopper.join();
}

TEST(ServerThreadTest, ServeTasksUntilTimesOut) {
  EchoServer server;
  EXPECT_FALSE(server.serveTasksUntil([]() { return false; }, std::chrono::milliseconds(30)));
}

} // namespace

#include "server/NetworkAnchor.h"

namespace {

// networkAnchor.genesisHash is configured as hex and pins the raw 32-byte block hash.
TEST(NetworkAnchorTest, GenesisHashIsHexOfTheRawBlockHash) {
  const std::string raw(32, '\x5a');
  pp::common::Object config;
  config.set("genesisHash", "0x" + utl::hexEncode(raw));
  auto anchor = NetworkAnchor::fromJson(config);
  ASSERT_TRUE(anchor.isOk()) << anchor.error().message;
  EXPECT_EQ(anchor.value().genesis_hash, raw);
  EXPECT_TRUE((NetworkAnchor::verifyGenesisHash<pp::Error>(anchor.value(), raw).isOk()));
  EXPECT_FALSE((NetworkAnchor::verifyGenesisHash<pp::Error>(anchor.value(), std::string(32, '\x00')).isOk()));

  config.set("genesisHash", utl::hexEncode(raw)); // without 0x
  EXPECT_TRUE(NetworkAnchor::fromJson(config).isOk());
  config.set("genesisHash", "not-hex");
  EXPECT_FALSE(NetworkAnchor::fromJson(config).isOk());
  config.set("genesisHash", "abcd"); // too short
  EXPECT_FALSE(NetworkAnchor::fromJson(config).isOk());
}

// --- Restart (beacon-authority bp1: a rewind is a restart) ---

// A restart requested while the node starts — its blocks past a cutover will not sync — ends the
// startup sync at once, without an error, instead of retrying until it times out and the node
// exits (which left a node that was offline during a cut unable to start).
TEST(ServerThreadTest, AStartupSyncEndsWhenARestartIsRequested) {
  EchoServer server;
  Client client;
  std::optional<BlockSync::Result> last;
  BlockSync::Hooks hooks;
  hooks.dialUpstream = []() { return pp::Roe<void>(pp::Error("upstream unreachable")); };
  hooks.nextBlockId = []() { return uint64_t{5}; };
  hooks.tipHash = []() { return std::optional<std::string>("tip"); };
  hooks.postToServerThread = [](std::function<void()> task) { task(); };
  hooks.onFinished = [&](const BlockSync::Result& result) {
    last = result;
    server.requestRestart(); // as orderRewindIfDue does when the sync brought a cutover below our tip
  };
  BlockSync sync(client, hooks);
  const auto started = std::chrono::steady_clock::now();
  const std::string error = server.runStartupSync(sync, last, 3000ms);
  EXPECT_TRUE(error.empty()) << error;
  EXPECT_LT(std::chrono::steady_clock::now() - started, 1000ms) << "it did not wait out its timeout";
  EXPECT_TRUE(server.restartRequested());
}

// The run loop stops once the grace after the request has passed, serving requests until then.
TEST(ServerThreadTest, ARequestedRestartStopsTheLoopAfterItsGrace) {
  EchoServer server;
  server.setStop(false);
  server.requestRestart(150ms);
  const auto started = std::chrono::steady_clock::now();
  while (!server.isStopSet() && std::chrono::steady_clock::now() - started < 2000ms) {
    server.serveRequestsFor(50ms);
  }
  const auto took = std::chrono::steady_clock::now() - started;
  EXPECT_TRUE(server.isStopSet());
  EXPECT_GE(took, 140ms) << "not before its grace";
  EXPECT_LT(took, 1000ms);
}

} // namespace
