#include "client/AmpLedgerTransport.h"
#include "ledger/client/Client.h"

#include "ledger/network/AmpHost.h"
#include "ledger/network/LedgerRpcProtocol.h"
#include "amp/L3/ChannelSession.h"
#include "amp/link/ProtocolPort.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <optional>

namespace pp::ledger {
namespace {

using pp::ledger::rpc::LedgerRpcChannelPolicy;
using pp::ledger::rpc::ProtocolFor;
using Clock = std::chrono::steady_clock;
using TransportRoe = ILedgerTransport::Roe<std::string>;

/** Extra wall time a threaded waiter allows past the io-lane timeout before giving up. */
constexpr std::chrono::milliseconds kWaiterGrace{1000};

TransportRoe TransportError(const std::string& message, const RequestDelivery delivery = RequestDelivery::NotSent) {
  return LedgerTransportError(-1, message, delivery);
}

/** One-shot result slot shared by the io lane (producer) and the waiting caller. */
template <typename T>
class ResultSlot {
public:
  /** First result wins; later ones are dropped. Returns true if this call set it. */
  bool set(T value) {
    {
      std::lock_guard<std::mutex> lock(mu_);
      if (value_) {
        return false;
      }
      value_ = std::move(value);
    }
    cv_.notify_all();
    return true;
  }

  bool isSet() const {
    std::lock_guard<std::mutex> lock(mu_);
    return value_.has_value();
  }

  bool waitUntil(Clock::time_point deadline) {
    std::unique_lock<std::mutex> lock(mu_);
    return cv_.wait_until(lock, deadline, [this]() { return value_.has_value(); });
  }

  T take() {
    std::lock_guard<std::mutex> lock(mu_);
    return std::move(*value_);
  }

private:
  mutable std::mutex mu_;
  std::condition_variable cv_;
  std::optional<T> value_;
};

const char* SendErrName(const pp::amp::ChannelSendErr err) {
  switch (err) {
    case pp::amp::ChannelSendErr::Ok:
      return "ok";
    case pp::amp::ChannelSendErr::Closed:
      return "closed";
    case pp::amp::ChannelSendErr::TooLarge:
      return "too large";
    case pp::amp::ChannelSendErr::Failed:
      return "failed";
  }
  return "failed";
}

/** What a port's failed open means to a caller: none was sent, so the same request may go again. */
std::string OpenFailureMessage(const pp::amp::PortOpenFailure& failure, const std::string& protocol) {
  const std::string why = failure.message.empty() ? std::string{} : " (" + failure.message + ")";
  switch (failure.GetCode()) {
    case pp::amp::PortOpenErr::NoAddress:
      return "AmpLedgerTransport: no address for the peer" + why;
    case pp::amp::PortOpenErr::Busy:
      return "AmpLedgerTransport: busy dialing or linking the peer" + why;
    case pp::amp::PortOpenErr::Unreachable:
      return "AmpLedgerTransport: association failed" + why;
    case pp::amp::PortOpenErr::HandshakeFailed:
      return "AmpLedgerTransport: handshake failed" + why;
    case pp::amp::PortOpenErr::VersionMismatch:
      return "AmpLedgerTransport: the peer speaks another Amp wire version" + why;
    case pp::amp::PortOpenErr::Refused:
      return "AmpLedgerTransport: channel not open: refused" + why;
    case pp::amp::PortOpenErr::RefusedNoHandler:
      return "AmpLedgerTransport: channel not open: the peer does not serve " + protocol;
    case pp::amp::PortOpenErr::LinkGone:
      return "AmpLedgerTransport: channel not open: the link went" + why;
    case pp::amp::PortOpenErr::Ok:
    case pp::amp::PortOpenErr::Timeout:
      break;
  }
  return "AmpLedgerTransport: channel not open" + why;
}

} // namespace

/*
 * Whether the peer may have a request, decided by Amp's codes (never by a message's text): the
 * port's open code before the write, the channel's end after it.
 */

RequestDelivery AmpLedgerTransport::deliveryOf(const pp::amp::PortOpenErr err) {
  switch (err) {
    case pp::amp::PortOpenErr::Ok: // not a failure; nothing was written on it yet either
    case pp::amp::PortOpenErr::NoAddress:
    case pp::amp::PortOpenErr::Busy:
    case pp::amp::PortOpenErr::Unreachable:
    case pp::amp::PortOpenErr::HandshakeFailed:
    case pp::amp::PortOpenErr::VersionMismatch:
    case pp::amp::PortOpenErr::Refused:
    case pp::amp::PortOpenErr::RefusedNoHandler:
    case pp::amp::PortOpenErr::LinkGone:
    case pp::amp::PortOpenErr::Timeout:
      // The request is written only once the peer took the channel: a failed open sent nothing.
      return RequestDelivery::NotSent;
  }
  return RequestDelivery::NotSent;
}

RequestDelivery AmpLedgerTransport::deliveryAtEnd(const pp::amp::ChannelEnd& end, const bool written) {
  if (!written) { // it ended while the request was being written (the write failed): none of it went
    return RequestDelivery::NotSent;
  }
  switch (end.reason) {
    case pp::amp::ChannelEndReason::OpenRefused:
    case pp::amp::ChannelEndReason::OpenRefusedNoHandler:
      return RequestDelivery::NotSent; // the peer never took the channel
    case pp::amp::ChannelEndReason::Closed:
    case pp::amp::ChannelEndReason::Reset:
    case pp::amp::ChannelEndReason::PeerClosed:
    case pp::amp::ChannelEndReason::PeerReset:
    case pp::amp::ChannelEndReason::ReadTimeout:
    case pp::amp::ChannelEndReason::BadMessage:
    case pp::amp::ChannelEndReason::UnknownFrameType:
    case pp::amp::ChannelEndReason::WriteFailed:
    case pp::amp::ChannelEndReason::LinkDropped:
    case pp::amp::ChannelEndReason::MuxDestroyed:
    case pp::amp::ChannelEndReason::Other:
      // After the write the peer may have read it all, and taken it, whoever ended the channel: a node
      // resets a request it refused, but also one it took and could not answer in its read timeout.
      return RequestDelivery::MaybeSent;
  }
  return RequestDelivery::MaybeSent;
}

namespace {

/**
 * One ledger RPC round trip, run entirely on the io lane: a port's open by the peer's dial key
 * (on its link, or after dialing it) → send → first frame. The channel is bound as soon as it is
 * opened: a server refusing the request (busy, not allowed) answers right after it acknowledges the
 * open, before the body is sent. Callbacks hold a shared_ptr, so late ones after a timeout are
 * harmless no-ops.
 */
class RoundTripCall : public std::enable_shared_from_this<RoundTripCall> {
public:
  enum class Stage { Waiting, Opening, Response };

  using Done = ILedgerTransport::Done;

  RoundTripCall(pp::amp::AmpGuest guest, std::string peer_key, std::string body, std::chrono::milliseconds timeout,
                std::shared_ptr<network::InFlightLimit> limit, Done done = {})
      : guest_(std::move(guest)),
        peer_key_(std::move(peer_key)),
        body_(std::move(body)),
        timeout_(timeout),
        limit_(std::move(limit)),
        done_(std::move(done)) {}

  ResultSlot<TransportRoe>& result() { return result_; }

  /**
   * io lane. Start when the peer has room for one more request from this node, else wait in turn
   * (InFlightLimit); the timeout runs from now either way.
   */
  void enqueue() {
    auto self = shared_from_this();
    queued_at_ = Clock::now();
    timer_ = guest_.PostAfter(timeout_, [self]() { self->expire(); });
    std::weak_ptr<RoundTripCall> weak = self;
    const auto type = Client::peekRequestType(body_);
    const auto cls = type && Client::isChainDuty(*type) ? network::InFlightLimit::Class::Duty
                                                        : network::InFlightLimit::Class::Normal;
    const bool queued = limit_->run(
        peer_key_,
        network::InFlightLimit::Waiter{[weak]() {
                                         auto call = weak.lock();
                                         return call && !call->result_.isSet();
                                       },
                                       [weak]() {
                                         if (auto call = weak.lock()) {
                                           call->start();
                                         } // gone: InFlightLimit counted it in flight; nothing to release later
                                       }},
        cls);
    if (!queued) { // as many wait for this peer as may: busy now, not a timeout later
      finish(LedgerTransportError(Client::E_BUSY, "AmpLedgerTransport: too many requests waiting for the peer"));
    }
  }

  /** io lane: it holds one of the peer's places from here until cleanup(). */
  void start() {
    started_ = true;
    if (result_.isSet()) { // gave up meanwhile
      cleanup();
      return;
    }
    if (timer_ != 0) {
      guest_.CancelTimer(timer_);
      timer_ = 0;
    }
    const auto remaining = timeout_ - std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - queued_at_);
    if (remaining.count() <= 0) {
      finish(TransportError(timeoutMessage()));
      return;
    }
    // It waited its turn here: the node is told what is left of the client's deadline.
    if (timeout_ - remaining >= std::chrono::milliseconds(50)) {
      body_ = Client::withRemainingDeadline(body_, static_cast<uint32_t>(remaining.count()));
    }
    stage_ = Stage::Opening;
    noteLink();
    auto self = shared_from_this();
    timer_ = guest_.PostAfter(remaining, [self]() { self->expire(); });
    // A port per call: its policy carries the call's deadline as the channel's read timeout. The call
    // holds it until the open is answered (a port gone first answers LinkGone).
    protocol_ = ProtocolFor(body_.size());
    port_ = guest_.Port(protocol_, LedgerRpcChannelPolicy(timeout_));
    pp::amp::PortHandlers handlers;
    handlers.on_frame = [self](pp::Roe<std::vector<uint8_t>> body) { return self->onFrame(std::move(body)); };
    handlers.on_closed = [self](const pp::amp::ChannelEnd& end) { self->onClosed(end); };
    port_->Open(peer_key_, remaining, std::move(handlers),
                [self](pp::amp::PortOpenRoe opened) { self->onOpened(std::move(opened)); });
  }

  /** io lane. Fail with the timeout for the current stage. */
  void expire() {
    timer_ = 0;
    noteLink();
    finish(TransportError(timeoutMessage(), written()));
  }

  /** Any thread: the waiter gave up. Resolves the result, then cleans up on the io lane. */
  void abandon(const std::function<void(std::function<void()>)>& post) {
    if (!resolve(TransportError(timeoutMessage(), written()))) {
      return;
    }
    auto self = shared_from_this();
    post([self]() { self->cleanup(); });
  }

private:
  /**
   * Any thread, for a timeout: whether the request may have been written. From the response stage on
   * (set just before Send; a failed Send answers first), it may — a waiter giving up during the Send
   * cannot tell, so it says maybe.
   */
  RequestDelivery written() const {
    return stage_.load() == Stage::Response ? RequestDelivery::MaybeSent : RequestDelivery::NotSent;
  }

  /** io lane: whether the peer's link is up (an open that timed out with none never got past the dial). */
  void noteLink() { linked_ = guest_.IsConnected(peer_key_); }

  /** Any thread. */
  const char* timeoutMessage() const {
    switch (stage_.load()) {
      case Stage::Waiting:
        return "AmpLedgerTransport: timeout waiting for a free channel to the peer";
      case Stage::Opening:
        return linked_ ? "AmpLedgerTransport: channel open timeout" : "AmpLedgerTransport: association timeout";
      case Stage::Response:
        break;
    }
    return "AmpLedgerTransport: response timeout";
  }

  /** io lane: the port's answer — the channel when the peer took it, else why not. */
  void onOpened(pp::amp::PortOpenRoe opened) {
    if (!opened) {
      if (!result_.isSet()) {
        const auto& failure = opened.error();
        noteLink();
        finish(TransportError(failure.GetCode() == pp::amp::PortOpenErr::Timeout
                                  ? std::string(timeoutMessage())
                                  : OpenFailureMessage(failure, protocol_),
                              AmpLedgerTransport::deliveryOf(failure.GetCode())));
      }
      return;
    }
    session_ = std::move(opened.value().session);
    if (result_.isSet()) { // answered already (a refusal read as the channel opened), or gave up
      detachLater();
      return;
    }
    if (session_->IsClosed()) {
      finish(TransportError("AmpLedgerTransport: channel not open"));
      return;
    }
    stage_ = Stage::Response;
    std::vector<uint8_t> request(body_.begin(), body_.end());
    // A write that fails closes the session first: onClosed answers, with nothing written.
    if (auto sent = session_->Send(std::move(request)); !sent) {
      finish(TransportError(std::string("AmpLedgerTransport: failed to enqueue request (") +
                            SendErrName(sent.error().GetCode()) + ")"));
      return;
    }
    written_ = true;
  }

  bool onFrame(pp::Roe<std::vector<uint8_t>> body) {
    if (!body) {
      finish(TransportError(body.error().message));
      return false;
    }
    if (body->size() > rpc::kMaxMessageBytes) {
      finish(TransportError("AmpLedgerTransport: response too large"));
      return false;
    }
    finish(std::string(body->begin(), body->end()));
    return true;
  }

  /** The channel closed before a reply: the server reset it (e.g. the request was too large), or the link went. */
  void onClosed(const pp::amp::ChannelEnd& end) {
    if (result_.isSet()) {
      return;
    }
    finish(TransportError(std::string("AmpLedgerTransport: channel closed before the reply (") + end.text + ")",
                          AmpLedgerTransport::deliveryAtEnd(end, written_)));
  }

  /** First result wins: store it for a waiter and hand it to `done_`. */
  bool resolve(TransportRoe result) {
    if (!done_) {
      return result_.set(std::move(result));
    }
    if (!result_.set(result)) {
      return false;
    }
    done_(std::move(result));
    return true;
  }

  /** io lane. */
  void finish(TransportRoe result) {
    if (!resolve(std::move(result))) {
      return;
    }
    cleanup();
  }

  /** io lane. Cancel the timer, give the peer's place back; let the session go on the teardown lane. */
  void cleanup() {
    if (timer_ != 0) {
      guest_.CancelTimer(timer_);
      timer_ = 0;
    }
    if (started_ && !released_) {
      released_ = true;
      limit_->release(peer_key_);
    }
    detachLater();
  }

  /**
   * io lane: close the session (if still open) and drop its handlers — after the delivery in
   * progress, on the teardown lane. Safe when its link went first: a dropped link closes its
   * sessions and they forget its mux, so a closed one never touches it again.
   */
  void detachLater() {
    if (!session_) {
      return;
    }
    guest_.PostDeferred([session = std::move(session_)]() {
      if (!session->IsClosed()) {
        session->CloseQuiet();
      }
      session->ReleaseHandlers();
    });
  }

  const pp::amp::AmpGuest guest_;
  const std::string peer_key_;
  std::string body_; ///< io lane after construction
  const std::chrono::milliseconds timeout_;
  const std::shared_ptr<network::InFlightLimit> limit_;
  const Done done_;
  ResultSlot<TransportRoe> result_;
  // io-lane state (stage_ is also read by a waiter building its timeout message).
  std::atomic<Stage> stage_{Stage::Waiting};
  std::atomic<bool> linked_{false}; ///< the peer's link was up when last looked (noteLink)
  bool written_{false};             ///< io lane: Send took the request
  Clock::time_point queued_at_{};
  bool started_{false};  ///< io lane: holds a place in InFlightLimit
  bool released_{false}; ///< io lane: gave it back
  pp::amp::AmpGuest::TimerId timer_{0};
  std::string protocol_;
  std::shared_ptr<pp::amp::ProtocolPort> port_;
  std::shared_ptr<pp::amp::ChannelSession> session_;
};

} // namespace

AmpLedgerTransport::AmpLedgerTransport(network::AmpHost& runtime, std::string peer_key)
    : guest_(runtime.guest()), runtime_(&runtime), peer_key_(std::move(peer_key)) {}

AmpLedgerTransport::AmpLedgerTransport(pp::amp::AmpGuest guest, std::string peer_key, DriveFn drive)
    : guest_(std::move(guest)),
      drive_(std::move(drive)),
      peer_key_(std::move(peer_key)),
      own_limit_(network::makeInFlightLimit()),
      own_bulk_limit_(network::makeBulkInFlightLimit()) {}

std::shared_ptr<network::InFlightLimit> AmpLedgerTransport::inFlightLimit(const size_t requestBytes) const {
  const bool bulk = requestBytes > rpc::kMaxSmallRequestBytes;
  if (runtime_) {
    if (auto limit = bulk ? runtime_->bulkInFlightLimit() : runtime_->inFlightLimit()) {
      return limit;
    }
  }
  if (auto limit = bulk ? own_bulk_limit_ : own_limit_) {
    return limit;
  }
  return bulk ? network::makeBulkInFlightLimit() : network::makeInFlightLimit();
}

void AmpLedgerTransport::post(std::function<void()> task) {
  if (runtime_) {
    runtime_->post(std::move(task));
  } else {
    guest_.PostToIo(std::move(task));
  }
}

bool AmpLedgerTransport::registerEndpoint(const std::string& peer_key, const std::string& multiaddr) {
  if (runtime_ && !runtime_->isRunning()) {
    return false;
  }
  if (runtime_ && runtime_->onIoThread()) {
    return guest_.RegisterEndpoint(peer_key, multiaddr).isOk();
  }
  auto done = std::make_shared<ResultSlot<bool>>();
  post(
      [guest = guest_, done, peer_key, multiaddr]() { done->set(guest.RegisterEndpoint(peer_key, multiaddr).isOk()); });
  const auto deadline = Clock::now() + kWaiterGrace;
  if (drive_) {
    while (!done->isSet() && Clock::now() < deadline) {
      drive_();
    }
  } else {
    done->waitUntil(deadline);
  }
  // Resolve a timed-out wait as failure; a late io-lane result is then dropped.
  done->set(false);
  return done->take();
}

AmpLedgerTransport::Roe<std::string> AmpLedgerTransport::roundTrip(const std::string& requestBody,
                                                                   const std::chrono::milliseconds timeout) {
  if (peer_key_.empty()) {
    return TransportError("AmpLedgerTransport: peer_key not set");
  }
  if (requestBody.size() > rpc::kMaxMessageBytes) {
    return TransportError("AmpLedgerTransport: request too large");
  }
  if (runtime_ && !runtime_->isRunning()) {
    return TransportError("AmpLedgerTransport: AMP runtime not running");
  }
  if (runtime_ && runtime_->onIoThread()) {
    return TransportError("AmpLedgerTransport: roundTrip on the AMP pump thread would deadlock");
  }

  auto call =
      std::make_shared<RoundTripCall>(guest_, peer_key_, requestBody, timeout, inFlightLimit(requestBody.size()));
  post([call]() { call->enqueue(); });

  const auto postTask = [this](std::function<void()> task) { post(std::move(task)); };
  if (drive_) {
    // Caller-driven: this thread is the driver. The amp clock may be virtual,
    // so bound the wait on wall time here rather than relying on the io timer.
    const auto deadline = Clock::now() + timeout;
    while (!call->result().isSet() && Clock::now() < deadline) {
      drive_();
    }
    if (!call->result().isSet()) {
      call->abandon(postTask);
      drive_();
    }
  } else if (!call->result().waitUntil(Clock::now() + timeout + kWaiterGrace)) {
    // The io-lane timer normally resolves first; this covers a stalled pump thread.
    call->abandon(postTask);
  }
  return call->result().take();
}

void AmpLedgerTransport::roundTripAsync(const std::string& requestBody, const std::chrono::milliseconds timeout,
                                        Done done) {
  if (peer_key_.empty()) {
    done(TransportError("AmpLedgerTransport: peer_key not set"));
    return;
  }
  if (requestBody.size() > rpc::kMaxMessageBytes) {
    done(TransportError("AmpLedgerTransport: request too large"));
    return;
  }
  if (runtime_ && !runtime_->isRunning()) {
    done(TransportError("AmpLedgerTransport: AMP runtime not running"));
    return;
  }
  // The io-lane amp timer bounds the call; no thread waits on it. On a host's runtime the reply may
  // come after its caller went away: `done` runs only while the host is open.
  if (runtime_) {
    done = runtime_->guard(std::move(done));
  }
  auto call = std::make_shared<RoundTripCall>(guest_, peer_key_, requestBody, timeout,
                                              inFlightLimit(requestBody.size()), std::move(done));
  post([call]() { call->enqueue(); });
}

} // namespace pp::ledger
