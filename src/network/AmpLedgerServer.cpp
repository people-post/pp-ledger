#include "ledger/network/AmpLedgerServer.h"

#include "ledger/network/LedgerRpcProtocol.h"
#include "amp/link/RequestServer.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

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
 * One of the two RPC protocols (B034, lr8): how large its requests come, and how many channels may be receiving one at
 * once. A small request counts until its body has arrived (it then waits in the server's queue, which has limits of
 * its own); a large one until it is answered, so large requests waiting in the queue count too and cannot fill the
 * queue small ones share. The reply may be larger than the request was (up to a block and its envelope).
 */
pp::amp::ServedProtocol Lane(const char* protocolId, const size_t maxRequestBytes, const size_t perPeer,
                             const size_t total, const pp::amp::ServedProtocol::CountUntil countUntil,
                             const std::chrono::milliseconds readTimeout) {
  pp::amp::ServedProtocol lane;
  lane.protocol_id = protocolId;
  lane.policy = LedgerRpcChannelPolicy(readTimeout);
  lane.policy.max_message_bytes = maxRequestBytes;
  lane.reply_policy = LedgerRpcChannelPolicy(readTimeout);
  lane.max_per_peer = perPeer;
  lane.max_total = total;
  lane.count_until = countUntil;
  return lane;
}

Refusal ToRefusal(const pp::amp::RequestRefusal why) {
  switch (why) {
    case pp::amp::RequestRefusal::NotAllowed:
      return Refusal::NotAllowed;
    case pp::amp::RequestRefusal::PeerBusy:
      return Refusal::PeerBusy;
    case pp::amp::RequestRefusal::NodeBusy:
      return Refusal::NodeBusy;
  }
  return Refusal::NodeBusy;
}

/**
 * Who is served, and what a refused open is told, before its body is sent: the client binds its channel when it opens
 * and sends the body only once the open is acknowledged, so it reads the refusal first. `admit` and `trusted` are the
 * bulk lane's: strangers are refused before they can send a large body (a small one is checked when it arrives:
 * HEALTH is served to anyone), and trusted peers' large requests have places outside the node's share (LR009).
 */
pp::amp::RequestServerOptions ServerOptions(const AmpLedgerServer::Options& options) {
  pp::amp::RequestServerOptions out;
  if (options.admit) {
    out.admit = [admit = options.admit](const std::string& peerId, const std::string& protocolId) {
      return protocolId != kBulkProtocolId || admit(peerId);
    };
  }
  if (options.trusted) {
    out.trusted = [trusted = options.trusted](const std::string& peerId, const std::string& protocolId) {
      return protocolId == kBulkProtocolId && trusted(peerId);
    };
  }
  if (options.refusal) {
    out.refusal = [refusal = options.refusal](
                      const pp::amp::RequestRefusal why,
                      const std::string& /*protocolId*/) -> std::optional<std::vector<uint8_t>> {
      const std::string bytes = refusal(ToRefusal(why));
      return std::vector<uint8_t>(bytes.begin(), bytes.end());
    };
  }
  return out;
}

} // namespace

AmpLedgerServer::Ports::Ports() = default;

AmpLedgerServer::Ports::~Ports() {
  unbind();
}

AmpLedgerServer::Ports::Ports(Ports&& other) noexcept : server_(std::move(other.server_)) {}

AmpLedgerServer::Ports& AmpLedgerServer::Ports::operator=(Ports&& other) noexcept {
  if (this != &other) {
    unbind();
    server_ = std::move(other.server_);
  }
  return *this;
}

void AmpLedgerServer::Ports::unbind() {
  if (server_) {
    server_->Stop();
    server_.reset();
  }
}

pp::Roe<AmpLedgerServer::Ports> AmpLedgerServer::BindAsync(const pp::amp::AmpGuest& guest, AsyncHandler handler,
                                                           Options options) {
  const auto bound = std::make_shared<const AsyncHandler>(std::move(handler));
  // On the io lane, as the request arrives: the handler replies now or later, from any thread.
  const pp::amp::RequestHandler serve = [bound](pp::amp::ServedRequest request,
                                                std::shared_ptr<pp::amp::ServedReply> served) {
    Reply reply = [served = std::move(served)](std::string response) {
      served->Reply(std::vector<uint8_t>(response.begin(), response.end()));
    };
    (*bound)(std::move(request.peer_id), std::string(request.body.begin(), request.body.end()), std::move(reply));
  };
  const pp::amp::ServedProtocol lanes[] = {
      Lane(kProtocolId, kMaxSmallRequestBytes, kMaxReceivingPerPeer, 0,
           pp::amp::ServedProtocol::CountUntil::RequestArrived, options.read_timeout),
      Lane(kBulkProtocolId, kMaxMessageBytes, options.bulkPerPeer, options.bulkTotal,
           pp::amp::ServedProtocol::CountUntil::Replied, options.read_timeout),
  };
  Ports ports;
  ports.server_ = std::make_unique<pp::amp::RequestServer>(guest, ServerOptions(options));
  for (const auto& lane : lanes) {
    if (auto served = ports.server_->Serve(lane, serve); !served) {
      return pp::Error(std::string("AmpLedgerServer: ") + lane.protocol_id +
                       " is served on this runtime already: " + served.error().message);
    }
  }
  return ports;
}

pp::Roe<AmpLedgerServer::Ports> AmpLedgerServer::BindAsync(const pp::amp::AmpGuest& guest, AsyncHandler handler,
                                                           const std::chrono::milliseconds read_timeout) {
  Options options;
  options.read_timeout = read_timeout;
  return BindAsync(guest, std::move(handler), std::move(options));
}

pp::Roe<AmpLedgerServer::Ports> AmpLedgerServer::Bind(const pp::amp::AmpGuest& guest, Handler handler,
                                                      WorkerPost post_worker,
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
      read_timeout);
}

std::vector<std::string> AmpLedgerServer::protocolIds() {
  return {kProtocolId, kBulkProtocolId};
}

} // namespace network
} // namespace pp::ledger
