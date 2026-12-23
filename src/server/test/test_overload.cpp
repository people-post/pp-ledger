#include "ledger/client/Client.h"
#include "server/FollowerServer.h"
#include "ledger/client/InProcessLedgerTransport.h"
#include "server/Server.h"
#include "ledger/chain/ErrorCodes.h"
#include "ledger/common/BinaryPack.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <memory>
#include <optional>

using namespace pp;
using namespace pp::ledger;
using namespace std::chrono_literals;

namespace {

// LR006 / LR007: version 2 carries the deadline and the retry-after; version 1 is still read.
TEST(OverloadTest, EnvelopesOfBothVersionsAreRead) {
  Client::Request v1;
  v1.version = 1;
  v1.type = Client::T_REQ_STATUS;
  v1.payload = "p";
  v1.deadlineMs = 777; // not on the wire in version 1
  auto request = utl::binaryUnpack<Client::Request>(utl::binaryPack(v1));
  ASSERT_TRUE(request) << request.error().message;
  EXPECT_EQ(request.value().payload, "p");
  EXPECT_EQ(request.value().deadlineMs, 0u);

  Client::Request v2;
  v2.type = Client::T_REQ_TX_ADD;
  v2.deadlineMs = 30000;
  request = utl::binaryUnpack<Client::Request>(utl::binaryPack(v2));
  ASSERT_TRUE(request);
  EXPECT_EQ(request.value().deadlineMs, 30000u);

  Client::Response old;
  old.version = 1;
  old.errorCode = 3;
  old.payload = "an error";
  auto response = utl::binaryUnpack<Client::Response>(utl::binaryPack(old));
  ASSERT_TRUE(response);
  EXPECT_EQ(response.value().retryAfterMs, 0u);
  Client::Response busy;
  busy.errorCode = Client::E_BUSY;
  busy.retryAfterMs = 1500;
  response = utl::binaryUnpack<Client::Response>(utl::binaryPack(busy));
  ASSERT_TRUE(response);
  EXPECT_EQ(response.value().retryAfterMs, 1500u);
}

/** A node scripted reply by reply; it records each request it got. */
struct ScriptedNode {
  std::vector<std::string> replies; ///< packed Responses, in turn (the last repeats)
  std::vector<Client::Request> got;

  std::unique_ptr<ILedgerTransport> transport() {
    return std::make_unique<InProcessLedgerTransport>([this](const std::string& body) {
      auto request = utl::binaryUnpack<Client::Request>(body);
      got.push_back(request ? request.value() : Client::Request{});
      return replies[std::min(got.size(), replies.size()) - 1];
    });
  }
};

std::string reply(uint16_t code, const std::string& payload, uint32_t retryAfterMs = 0) {
  Client::Response r;
  r.errorCode = code;
  r.payload = payload;
  r.retryAfterMs = retryAfterMs;
  return utl::binaryPack(r);
}

Ledger::Record someRecord() {
  Ledger::Record record;
  record.type = Ledger::T_DEFAULT;
  Ledger::TxDefault tx;
  tx.fromWalletId = (1ULL << 30) + 1;
  tx.toWalletId = (1ULL << 30) + 2;
  tx.amount = 1;
  tx.idempotentId = 9;
  tx.validationTsMax =
      std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count() +
      3600;
  record.data = utl::binaryPack(tx);
  record.signatures = {"sig"};
  return record;
}

// LR007: the client sees the node's code and when to try again.
TEST(OverloadTest, TheClientSeesTheCodeAndTheRetryAfter) {
  ScriptedNode node;
  node.replies = {reply(Client::E_POOL_FULL, "Transaction pool full, please retry later", 1234)};
  Client client;
  client.setTransport(node.transport());
  auto result = client.addTransaction(someRecord());
  ASSERT_FALSE(result);
  EXPECT_EQ(result.error().code, Client::E_POOL_FULL);
  EXPECT_EQ(result.error().retryAfterMs, 1234u);
  EXPECT_TRUE(Client::isRetryable(result.error()));
  ASSERT_EQ(node.got.size(), 1u);
  EXPECT_GT(node.got[0].deadlineMs, 0u) << "every request says how long its client waits (LR006)";
}

/** A transport failing every call with `delivery`, as the AMP transport says it. */
struct FailingTransport : ILedgerTransport {
  explicit FailingTransport(RequestDelivery delivery) : delivery(delivery) {}
  Roe<std::string> roundTrip(const std::string&, std::chrono::milliseconds) override {
    return LedgerTransportError(-1, "AmpLedgerTransport: some failure", delivery);
  }
  RequestDelivery delivery;
};

// Whether the peer may have a request is the transport's word, carried to every caller with the error —
// a relay's async forwards too (it answers E_UPSTREAM_TIMEOUT for a timeout after the write, E_BUSY
// otherwise).
TEST(OverloadTest, TheClientCarriesWhetherTheRequestMayHaveArrived) {
  for (const auto delivery : {RequestDelivery::NotSent, RequestDelivery::TimedOut, RequestDelivery::CutOff}) {
    Client client;
    client.setTransport(std::make_unique<FailingTransport>(delivery));
    auto result = client.addTransaction(someRecord());
    ASSERT_FALSE(result);
    EXPECT_EQ(result.error().code, Client::E_REQUEST_FAILED);
    EXPECT_EQ(result.error().delivery, delivery);
    EXPECT_EQ(Client::maybeSent(result.error()), delivery != RequestDelivery::NotSent);
    EXPECT_EQ(Client::timedOut(result.error()), delivery == RequestDelivery::TimedOut);
    std::optional<Client::Error> async;
    client.registerMinerServerAsync({}, [&async](Client::Roe<Client::BeaconState> state) { async = state.error(); });
    ASSERT_TRUE(async);
    EXPECT_EQ(async->delivery, delivery) << "the async forms keep it";
  }
  Client::Error server(Client::E_SERVER_ERROR, "refused");
  server.delivery = RequestDelivery::TimedOut;
  EXPECT_FALSE(Client::maybeSent(server)) << "a node's answer is not a transport's failure";
  EXPECT_FALSE(Client::timedOut(server));
}

// A node that answered "no such account" is told apart from one that did not answer (pp-ledger #223):
// the code reaches the caller as itself; a node's other errors stay E_SERVER_ERROR.
TEST(OverloadTest, AMissingAccountIsNamedAndAFailedCallIsNot) {
  ScriptedNode missing;
  missing.replies = {reply(Client::E_ACCOUNT_NOT_FOUND, "Failed to get account: Account not found: 7")};
  Client client;
  client.setTransport(missing.transport());
  auto account = client.fetchUserAccount(7);
  ASSERT_FALSE(account);
  EXPECT_EQ(account.error().code, Client::E_ACCOUNT_NOT_FOUND);
  EXPECT_FALSE(Client::isRetryable(account.error()));

  ScriptedNode refused;
  refused.replies = {reply(1, "Failed to get account: Ledger read failed")};
  client.setTransport(refused.transport());
  account = client.fetchUserAccount(7);
  ASSERT_FALSE(account);
  EXPECT_EQ(account.error().code, Client::E_SERVER_ERROR);

  for (const auto delivery : {RequestDelivery::NotSent, RequestDelivery::TimedOut}) {
    client.setTransport(std::make_unique<FailingTransport>(delivery));
    account = client.fetchUserAccount(7);
    ASSERT_FALSE(account);
    EXPECT_NE(account.error().code, Client::E_ACCOUNT_NOT_FOUND) << "no answer is not an answer";
  }
}

// The same transaction sent again, once it is in a block: the sender learns it was done, by a code.
TEST(OverloadTest, ADuplicateIdIsNamedAndNotRetried) {
  ScriptedNode node;
  node.replies = {reply(Client::E_DUPLICATE_ID, "Transaction refused: Duplicate idempotent id: 9 for wallet: 4")};
  Client client;
  client.setTransport(node.transport());
  auto sent = client.submitTransaction(someRecord(), 10s);
  ASSERT_FALSE(sent);
  EXPECT_EQ(sent.error().code, Client::E_DUPLICATE_ID);
  EXPECT_FALSE(Client::isRetryable(sent.error()));
  EXPECT_EQ(node.got.size(), 1u) << "sent once: it is done, not busy";
}

// A refused record is named, and sent once: the same bytes are refused again (no retry on it).
TEST(OverloadTest, ARefusedRecordIsNamedAndNotRetried) {
  for (const uint16_t code : {Client::E_TX_INVALID, Client::E_TX_REFUSED}) {
    ScriptedNode node;
    node.replies = {reply(code, "Transaction refused: Insufficient balance")};
    Client client;
    client.setTransport(node.transport());
    auto sent = client.submitTransaction(someRecord(), 10s);
    ASSERT_FALSE(sent);
    EXPECT_EQ(sent.error().code, code);
    EXPECT_FALSE(Client::isRetryable(sent.error()));
    EXPECT_EQ(node.got.size(), 1u);
  }
}

// A code this library does not name (one a newer node may send, as 22 and 23 reach a library older than
// them) reads as a plain refusal: E_SERVER_ERROR, with the node's text, sent once. A node of an older
// library refusing as E_SERVER_ERROR stays a valid answer: nothing depends on every node naming it.
TEST(OverloadTest, AnUnnamedCodeReadsAsAPlainRefusal) {
  for (const uint16_t code : {uint16_t{1}, uint16_t{24}, uint16_t{99}}) {
    ScriptedNode node;
    node.replies = {reply(code, "Transaction refused: something newer")};
    Client client;
    client.setTransport(node.transport());
    auto sent = client.submitTransaction(someRecord(), 10s);
    ASSERT_FALSE(sent);
    EXPECT_EQ(sent.error().code, Client::E_SERVER_ERROR) << "code " << code;
    EXPECT_NE(sent.error().message.find("something newer"), std::string::npos);
    EXPECT_FALSE(Client::isRetryable(sent.error()));
    EXPECT_EQ(node.got.size(), 1u);
  }
}

/** Reaches Server::replyWith (static, protected): what every handler's result goes through. */
struct ReplyProbe : Server {
  using Server::admissionRefusal;
  using Server::replyWith;
};

// A relay checking a transaction itself names its refusal as the beacon does: a used idempotent id (done
// already), a record never admitted as built, a record the rules refuse at this state. A window not
// open yet and the node's own state stay unnamed.
TEST(OverloadTest, AnAdmissionRefusalIsNamedAlikeOnEveryNode) {
  for (const auto& [code, wire] :
       std::vector<std::pair<int32_t, uint16_t>>{{chain_err::E_TX_DUPLICATE_ID, Client::E_DUPLICATE_ID},
                                                 {chain_err::E_TX_MALFORMED, Client::E_TX_INVALID},
                                                 {chain_err::E_TX_TIME_OUTSIDE_WINDOW, Client::E_TX_INVALID},
                                                 {chain_err::E_TX_SIGNATURE, Client::E_TX_REFUSED},
                                                 {chain_err::E_TX_FEE, Client::E_TX_REFUSED},
                                                 {chain_err::E_TX_PROGRAM, Client::E_TX_REFUSED},
                                                 {chain_err::E_ACCOUNT_BALANCE, Client::E_TX_REFUSED},
                                                 {chain_err::E_ACCOUNT_NOT_FOUND, Client::E_TX_REFUSED},
                                                 {chain_err::E_TX_WINDOW_NOT_OPEN, 1},
                                                 {chain_err::E_LEDGER_READ, 1},
                                                 {chain_err::E_STATE_INIT, 1}}) {
    std::string sent;
    ReplyProbe::replyWith([&sent](std::string body) { sent = std::move(body); },
                          Service::Roe<std::string>(ReplyProbe::admissionRefusal(code, "Duplicate idempotent id: 9")));
    auto response = utl::binaryUnpack<Client::Response>(sent);
    ASSERT_TRUE(response);
    EXPECT_EQ(response.value().errorCode, wire) << "chain code " << code;
    EXPECT_NE(response.value().payload.find("Transaction refused: "), std::string::npos);
  }
}

// The server sends the code only for a handler's named answers; a chain code that happens to equal a
// client code (10 to 14, 20 to 23) is not passed on as one.
TEST(OverloadTest, OnlyANamedAnswerCarriesItsCode) {
  for (const auto& [code, wire] :
       std::vector<std::pair<int32_t, uint16_t>>{{Server::E_ACCOUNT_NOT_FOUND, Client::E_ACCOUNT_NOT_FOUND},
                                                 {Server::E_DUPLICATE_ID, Client::E_DUPLICATE_ID},
                                                 {Server::E_TX_INVALID, Client::E_TX_INVALID},
                                                 {Server::E_TX_REFUSED, Client::E_TX_REFUSED},
                                                 {Server::E_REQUEST, 1},
                                                 {Client::E_BUSY, 1},
                                                 {Client::E_ACCOUNT_NOT_FOUND, 1},
                                                 {Client::E_DUPLICATE_ID, 1},
                                                 {Client::E_TX_INVALID, 1},
                                                 {Client::E_TX_REFUSED, 1}}) {
    std::string sent;
    ReplyProbe::replyWith([&sent](std::string body) { sent = std::move(body); },
                          Service::Roe<std::string>(Service::Error(code, "no")));
    auto response = utl::binaryUnpack<Client::Response>(sent);
    ASSERT_TRUE(response);
    EXPECT_EQ(response.value().errorCode, wire) << "handler code " << code;
  }
}

// LR007: one retry policy — the same bytes again after an overload code, until taken.
TEST(OverloadTest, SubmitSendsTheSameBytesAgainUntilTaken) {
  ScriptedNode node;
  node.replies = {reply(Client::E_BUSY, "Server busy, please retry", 20),
                  reply(Client::E_UPSTREAM_TIMEOUT, "The upstream did not answer in time", 20),
                  reply(0, "Transaction submitted")};
  Client client;
  client.setTransport(node.transport());
  auto result = client.submitTransaction(someRecord(), 10s);
  ASSERT_TRUE(result) << result.error().message;
  EXPECT_EQ(result.value(), "Transaction submitted");
  ASSERT_EQ(node.got.size(), 3u);
  EXPECT_EQ(node.got[1].payload, node.got[0].payload) << "never re-signed";
  EXPECT_EQ(node.got[2].payload, node.got[0].payload);
}

TEST(OverloadTest, SubmitStopsAtARefusalOrWhenItsTimeIsUp) {
  ScriptedNode refusing;
  refusing.replies = {reply(1, "Transaction refused: Invalid or duplicate signature")};
  Client client;
  client.setTransport(refusing.transport());
  EXPECT_FALSE(client.submitTransaction(someRecord(), 10s));
  EXPECT_EQ(refusing.got.size(), 1u) << "a refusal is final";

  ScriptedNode full;
  full.replies = {reply(Client::E_POOL_FULL, "full", 50)};
  client.setTransport(full.transport());
  const auto start = std::chrono::steady_clock::now();
  auto result = client.submitTransaction(someRecord(), 300ms);
  ASSERT_FALSE(result);
  EXPECT_EQ(result.error().code, Client::E_POOL_FULL);
  EXPECT_LT(std::chrono::steady_clock::now() - start, 1s);
  EXPECT_GE(full.got.size(), 2u);
}

struct Peek : FollowerServer {
  using FollowerServer::forwardBudget;
  using FollowerServer::kMinForward;
  using FollowerServer::replyUpstreamError;
};

// LR006: a relay forwards with the client's remaining deadline, less a margin to answer in.
TEST(OverloadTest, ARelayForwardsWithWhatRemainsOfTheDeadline) {
  Client::Request request;
  request.deadlineMs = 30000;
  EXPECT_EQ(Peek::forwardBudget(request), 28000ms) << "a tenth, at most 2 s";
  request.deadlineMs = 1000;
  EXPECT_EQ(Peek::forwardBudget(request), 750ms) << "at least 250 ms";
  request.deadlineMs = 200;
  EXPECT_LT(Peek::forwardBudget(request), Peek::kMinForward) << "no time left: not forwarded";
  request.deadlineMs = 0; // an old client: half the default
  EXPECT_EQ(Peek::forwardBudget(request), 15000ms);
}

// LR006 (lr8): a request that waited its turn on the client tells the node what is left of its
// deadline, so a relay never forwards with time its client no longer has.
TEST(OverloadTest, ARequestThatWaitedCarriesWhatIsLeftOfItsDeadline) {
  Client::Request request;
  request.type = Client::T_REQ_TX_ADD;
  request.payload = std::string(100, 'p');
  request.deadlineMs = 6000;
  const std::string packed = utl::binaryPack(request);
  auto cut = utl::binaryUnpack<Client::Request>(Client::withRemainingDeadline(packed, 2500));
  ASSERT_TRUE(cut);
  EXPECT_EQ(cut.value().deadlineMs, 2500u);
  EXPECT_EQ(cut.value().payload, request.payload);
  EXPECT_EQ(cut.value().type, request.type);
  EXPECT_EQ(Client::withRemainingDeadline(packed, 9000), packed) << "never lengthened";
  request.deadlineMs = 0;
  EXPECT_EQ(Client::withRemainingDeadline(utl::binaryPack(request), 10), utl::binaryPack(request))
      << "no deadline stays none";
  Client::Request old = request;
  old.version = 1;
  EXPECT_EQ(Client::withRemainingDeadline(utl::binaryPack(old), 10), utl::binaryPack(old)) << "version 1 has none";
}

// lr8: whatever went wrong upstream, a relay's client gets an answer it can act on — a code to retry
// on, with when — not a bare failure it would take as final.
TEST(OverloadTest, ARelayAnswersForItsUpstreamInCodes) {
  auto answer = [](const Client::Error& upstream) {
    Client::Response out;
    Peek::replyUpstreamError([&out](std::string packed) { out = utl::binaryUnpack<Client::Response>(packed).value(); },
                             upstream, "");
    return out;
  };
  auto error = [](int32_t code, const char* message, uint32_t retryAfterMs = 0,
                  RequestDelivery delivery = RequestDelivery::NotSent) {
    Client::Error e(code, message);
    e.retryAfterMs = retryAfterMs;
    e.delivery = delivery;
    return e;
  };
  // Slow: sent, no answer in time — it may have been taken; the same bytes may go again.
  auto slow = answer(error(Client::E_REQUEST_FAILED, "Request failed: AmpLedgerTransport: response timeout", 0,
                           RequestDelivery::TimedOut));
  EXPECT_EQ(slow.errorCode, Client::E_UPSTREAM_TIMEOUT);
  // Sent, then the link went before the answer: busy, as it always was answered (the wire's replies
  // do not change) — the transport says which, not the text.
  auto cut = answer(error(Client::E_REQUEST_FAILED,
                          "Request failed: AmpLedgerTransport: channel closed before the reply (link-dropped)", 0,
                          RequestDelivery::CutOff));
  EXPECT_EQ(cut.errorCode, Client::E_BUSY);
  EXPECT_GT(cut.retryAfterMs, 0u);
  // Absent: no link to it.
  auto absent = answer(error(Client::E_REQUEST_FAILED, "Request failed: amp link manager: dial timeout"));
  EXPECT_EQ(absent.errorCode, Client::E_BUSY);
  EXPECT_GT(absent.retryAfterMs, 0u);
  // Never sent, whatever the text says.
  auto unsent = answer(error(Client::E_REQUEST_FAILED, "Request failed: AmpLedgerTransport: response timeout"));
  EXPECT_EQ(unsent.errorCode, Client::E_BUSY);
  // Busy upstream, or this relay's way up full: busy, with when (its own when if it said one).
  auto busy = answer(error(Client::E_BUSY, "Server busy, please retry", 700));
  EXPECT_EQ(busy.errorCode, Client::E_BUSY);
  EXPECT_EQ(busy.retryAfterMs, 700u);
  auto full = answer(error(Client::E_BUSY, "AmpLedgerTransport: too many requests waiting for the peer"));
  EXPECT_EQ(full.errorCode, Client::E_BUSY);
  EXPECT_GT(full.retryAfterMs, 0u) << "a busy way up says when, as a busy queue does";
  auto pool = answer(error(Client::E_POOL_FULL, "Transaction pool full", 4000));
  EXPECT_EQ(pool.errorCode, Client::E_POOL_FULL);
  EXPECT_EQ(pool.retryAfterMs, 4000u);
  // Named answers pass down as themselves: the transaction is in a block already.
  auto duplicate = answer(error(Client::E_DUPLICATE_ID, "Transaction refused: Duplicate idempotent id: 9"));
  EXPECT_EQ(duplicate.errorCode, Client::E_DUPLICATE_ID);
  EXPECT_NE(duplicate.payload.find("Duplicate idempotent id"), std::string::npos);
  // A refused record, named upstream: passed down as itself.
  for (const uint16_t code : {Client::E_TX_INVALID, Client::E_TX_REFUSED}) {
    auto named = answer(error(code, "Transaction refused: Insufficient balance"));
    EXPECT_EQ(named.errorCode, code);
  }
  // Refusing: the upstream's own refusal is passed on as such (final).
  auto refused = answer(error(Client::E_SERVER_ERROR, "Transaction refused: Invalid or duplicate signature"));
  EXPECT_FALSE(Client::isOverloadCode(refused.errorCode));
  EXPECT_NE(refused.payload.find("Invalid or duplicate signature"), std::string::npos);
}

} // namespace
