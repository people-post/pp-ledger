#include "ledger/network/AmpLedgerServer.h"

#include "ledger/network/LedgerRpcProtocol.h"
#include "amp/L3/ChannelSession.h"

#include <atomic>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <span>

namespace pp::ledger {
namespace network {
namespace {

using pp::ledger::rpc::kBulkProtocolId;
using pp::ledger::rpc::kMaxMessageBytes;
using pp::ledger::rpc::kMaxReceivingPerPeer;
using pp::ledger::rpc::kMaxSmallRequestBytes;
using pp::ledger::rpc::kProtocolId;
using pp::ledger::rpc::LedgerRpcChannelPolicy;
using Refusal = AmpLedgerServer::Refusal;

/**
 * Channels receiving a request (opened, body not yet complete), per peer and in all: what peers can
 * make this node buffer, and how much of its socket large bodies can take at once (B034, lr8).
 */
class Receiving {
public:
  Receiving(const size_t perPeer, const size_t total) : perPeer_(perPeer), total_(total) {}

  /** Holds one of a peer's slots; gives it back when destroyed. */
  struct Slot {
    Slot(std::shared_ptr<Receiving> owner, std::string peer) : owner_(std::move(owner)), peer_(std::move(peer)) {}
    ~Slot() { owner_->release(peer_); }
    Slot(const Slot&) = delete;
    Slot& operator=(const Slot&) = delete;

  private:
    std::shared_ptr<Receiving> owner_;
    std::string peer_;
  };

  /** A slot for `peer`'s channel; none past either limit, with why in `refused`. */
  static std::shared_ptr<Slot> acquire(const std::shared_ptr<Receiving>& self, const std::string& peer,
                                       Refusal& refused) {
    {
      std::lock_guard<std::mutex> lock(self->mu_);
      auto& open = self->open_[peer];
      if (open >= self->perPeer_) {
        refused = Refusal::PeerBusy;
        return nullptr;
      }
      if (self->all_ >= self->total_) {
        if (open == 0) {
          self->open_.erase(peer);
        }
        refused = Refusal::NodeBusy;
        return nullptr;
      }
      ++open;
      ++self->all_;
    }
    return std::make_shared<Slot>(self, peer);
  }

private:
  void release(const std::string& peer) {
    std::lock_guard<std::mutex> lock(mu_);
    --all_;
    if (auto it = open_.find(peer); it != open_.end() && --it->second == 0) {
      open_.erase(it);
    }
  }

  const size_t perPeer_;
  const size_t total_;
  std::mutex mu_;
  std::map<std::string, size_t> open_;
  size_t all_{0};
};

/** One of the two RPC protocols: how large its requests come and how many may arrive at once. */
struct Lane {
  const char* protocolId;
  size_t maxRequestBytes;
  bool bulk;
  std::shared_ptr<Receiving> receiving;
  /** Trusted peers' requests, outside the node's share (bulk only; else null). */
  std::shared_ptr<Receiving> trustedReceiving;
};

pp::amp::ChannelPolicy InboundPolicy(const Lane& lane, const std::chrono::milliseconds read_timeout) {
  auto policy = LedgerRpcChannelPolicy(read_timeout);
  // The server closes after the reply is sent. read_once would Close() as soon as the request's
  // frame handler returns — before a deferred reply can be sent.
  policy.read_once = false;
  policy.max_message_bytes = lane.maxRequestBytes;
  return policy;
}

/** io lane: send `response` on `session` and close it; replies may be larger than requests were. */
void SendAndClose(pp::amp::ChannelSession& session, const std::chrono::milliseconds read_timeout,
                  std::string response) {
  if (session.IsClosed()) {
    return;
  }
  auto policy = LedgerRpcChannelPolicy(read_timeout);
  policy.read_once = false;
  (void)session.SetPolicy(std::move(policy));
  // A failed send closes the session itself (Amp v8: Closed, TooLarge or Failed): the client sees its
  // channel end before the reply, as when the link goes.
  (void)session.Send(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(response.data()), response.size()));
  if (!session.IsClosed()) {
    session.CloseQuiet();
  }
}

/** io lane: a channel the lane's port took, bound with the lane's inbound policy (InboundPolicy). */
void HandleInboundChannel(const pp::amp::PortChannel& channel, const AmpLedgerServer::AsyncHandler& handler,
                          const AmpLedgerServer::Options& options, const Lane& lane) {
  const auto& session = channel.session;
  const std::string& remote_peer_id = channel.peer_id;
  const auto read_timeout = options.read_timeout;
  // A refused request is answered at once, before its body is sent: the client binds its channel when
  // it opens and sends the body only once the open is acknowledged, so it reads this reply first.
  auto refuse = [&](const Refusal why) {
    if (!options.refusal) {
      session->Reset();
      return;
    }
    SendAndClose(*session, read_timeout, options.refusal(why));
  };
  // Strangers are refused before they can send a large body (a small one is checked when it arrives:
  // HEALTH is served to anyone).
  if (lane.bulk && options.admit && !options.admit(remote_peer_id)) {
    refuse(Refusal::NotAllowed);
    return;
  }
  // The slot is held while the request arrives — a large one until it is answered, so large requests
  // waiting in the server's queue count too and cannot fill the queue small ones share. Released then,
  // or when the channel closes first (its handlers, holding the token, are dropped).
  auto refused = Refusal::PeerBusy;
  const auto& receiving = lane.trustedReceiving && options.trusted && options.trusted(remote_peer_id)
                              ? lane.trustedReceiving
                              : lane.receiving;
  auto slot =
      std::make_shared<std::shared_ptr<Receiving::Slot>>(Receiving::acquire(receiving, remote_peer_id, refused));
  if (!*slot) {
    refuse(refused);
    return;
  }
  const auto post_io = options.post_io;
  const bool holdUntilReply = lane.bulk;
  // Set before the port's handler returns: no frame of the request is missed.
  session->SetFrameHandler([session, handler, post_io, read_timeout, remote_peer_id, slot,
                            holdUntilReply](pp::Roe<std::vector<uint8_t>> body) {
    // The body is complete (or failed): no longer receiving.
    auto held = std::make_shared<std::shared_ptr<Receiving::Slot>>();
    if (body && holdUntilReply) {
      *held = std::move(*slot);
    }
    slot->reset();
    if (!body) {
      return false;
    }
    auto sent = std::make_shared<std::atomic<bool>>(false);
    AmpLedgerServer::Reply reply = [session, post_io, read_timeout, sent, held](std::string response) {
      if (sent->exchange(true)) {
        return;
      }
      held->reset(); // answered (a reply never sent frees it with the last copy of `reply`)
      // ChannelSession is io-thread affine: send on the io lane.
      auto send = [session, read_timeout, response = std::move(response)]() mutable {
        SendAndClose(*session, read_timeout, std::move(response));
      };
      if (post_io) {
        post_io(std::move(send));
      } else {
        send();
      }
    };
    handler(remote_peer_id, std::string(body->begin(), body->end()), std::move(reply));
    return true;
  });
}

} // namespace

AmpLedgerServer::Ports& AmpLedgerServer::Ports::operator=(Ports&& other) noexcept {
  if (this != &other) {
    unbind();
    ports_ = std::move(other.ports_);
    other.ports_.clear();
  }
  return *this;
}

void AmpLedgerServer::Ports::unbind() {
  for (const auto& port : ports_) {
    port->StopServing();
  }
  ports_.clear();
}

pp::Roe<AmpLedgerServer::Ports> AmpLedgerServer::BindAsync(const pp::amp::AmpGuest& guest, AsyncHandler handler,
                                                           Options options) {
  const auto shared = std::make_shared<const Options>(std::move(options));
  const auto bound = std::make_shared<const AsyncHandler>(std::move(handler));
  const Lane lanes[] = {
      {kProtocolId, kMaxSmallRequestBytes, false,
       std::make_shared<Receiving>(kMaxReceivingPerPeer, std::numeric_limits<size_t>::max()), nullptr},
      {kBulkProtocolId, kMaxMessageBytes, true, std::make_shared<Receiving>(shared->bulkPerPeer, shared->bulkTotal),
       std::make_shared<Receiving>(shared->bulkPerPeer, std::numeric_limits<size_t>::max())},
  };
  Ports ports;
  for (const auto& lane : lanes) {
    auto port = guest.Port(lane.protocolId, InboundPolicy(lane, shared->read_timeout));
    const bool serving = port->Serve([bound, shared, lane](const pp::amp::PortChannel& channel) {
      HandleInboundChannel(channel, *bound, *shared, lane);
    });
    if (!serving) {
      return pp::Error(std::string("AmpLedgerServer: ") + lane.protocolId + " is served on this runtime already");
    }
    ports.ports_.push_back(std::move(port));
  }
  return ports;
}

pp::Roe<AmpLedgerServer::Ports> AmpLedgerServer::BindAsync(const pp::amp::AmpGuest& guest, AsyncHandler handler,
                                                           IoPost post_io,
                                                           const std::chrono::milliseconds read_timeout) {
  Options options;
  options.post_io = std::move(post_io);
  options.read_timeout = read_timeout;
  return BindAsync(guest, std::move(handler), std::move(options));
}

pp::Roe<AmpLedgerServer::Ports> AmpLedgerServer::Bind(const pp::amp::AmpGuest& guest, Handler handler,
                                                      WorkerPost post_worker, IoPost post_io,
                                                      const std::chrono::milliseconds read_timeout) {
  return BindAsync(
      guest,
      [handler = std::move(handler), post_worker = std::move(post_worker)](std::string /*remotePeerId*/,
                                                                           std::string request, Reply reply) {
        auto run = [handler, request = std::move(request), reply = std::move(reply)]() { reply(handler(request)); };
        if (post_worker) {
          post_worker(std::move(run));
        } else {
          run();
        }
      },
      std::move(post_io), read_timeout);
}

std::vector<std::string> AmpLedgerServer::protocolIds() {
  return {kProtocolId, kBulkProtocolId};
}

} // namespace network
} // namespace pp::ledger
