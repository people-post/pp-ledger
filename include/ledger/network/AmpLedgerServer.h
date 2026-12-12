#pragma once

#include "ledger/network/LedgerRpcProtocol.h"
#include "ledger/network/NetworkTuning.h"
#include "amp/link/AmpGuest.h"
#include "common/Error.h"

#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace pp::amp {
class RequestServer;
}

namespace pp::ledger {
namespace network {

/**
 * Serves /pp-ledger/rpc/1.0.0 (requests up to kMaxSmallRequestBytes) and /pp-ledger/rpc-bulk/1.0.0
 * (larger ones) on a runtime's guest view, with pp-cpp-amp's request/reply server (pp::amp::RequestServer):
 * a port each, the ledger's limits and refusals as its options.
 * Requests are unframed binaryPack(Client::Request) bytes; replies are unframed response bytes.
 */
class AmpLedgerServer {
public:
  /**
   * Sends the reply for one inbound request, then closes its channel. Any thread (the server sends it on the
   * io lane); only the first call counts. Dropping every copy unsent closes the channel.
   */
  using Reply = std::function<void(std::string response)>;
  /**
   * Receives a request on the io lane; replies now or later via `reply`.
   * `remotePeerId` is the sender's authenticated AMP peer id.
   */
  using AsyncHandler = std::function<void(std::string remotePeerId, std::string requestBody, Reply reply)>;

  using Handler = std::function<std::string(const std::string& requestBody)>;
  using WorkerPost = std::function<void(std::function<void()>)>;

  /** Default inbound channel read timeout (NetworkTuning::channelReadTimeout at default settings). */
  static constexpr std::chrono::milliseconds kDefaultReadTimeout =
      NetworkTuning::dataTimeoutFor(NetworkTuning::kDefaultRpcTimeout);

  /** Why a request was refused when its channel opened, before its body was read. */
  enum class Refusal {
    NotAllowed, ///< a bulk request from a peer `admit` refuses
    PeerBusy,   ///< the peer already has its share of requests in progress
    NodeBusy,   ///< large requests from all peers fill the node's share
  };

  struct Options {
    std::chrono::milliseconds read_timeout{kDefaultReadTimeout};
    /** Whether a peer is served large requests, asked when the channel opens; empty: every peer. */
    std::function<bool(const std::string& remotePeerId)> admit;
    /**
     * Whether a peer's large requests have places of their own (its share per peer, outside the node's
     * share): the peers the node's chain work depends on (LR009). Empty: none.
     */
    std::function<bool(const std::string& remotePeerId)> trusted;
    /** The reply to a refused request, sent at once; empty: the channel is reset. */
    std::function<std::string(Refusal)> refusal;
    /**
     * Large requests in progress at once (arriving, or waiting for their answer), from one peer and from all;
     * 0: no cap (pp::amp::ServedProtocol's meaning).
     */
    size_t bulkPerPeer{rpc::kMaxBulkReceivingPerPeer};
    size_t bulkTotal{rpc::kMaxBulkReceivingTotal};
  };

  /**
   * The protocols served, a port each: served while this lives; unbind() or its end stops serving
   * (channels already open finish, answered by whoever holds their Reply). The guest's runtime must outlive it.
   */
  class Ports {
  public:
    Ports();
    ~Ports();
    Ports(Ports&& other) noexcept;
    Ports& operator=(Ports&& other) noexcept;
    Ports(const Ports&) = delete;
    Ports& operator=(const Ports&) = delete;

    /** Stop serving. Idempotent. */
    void unbind();
    bool isBound() const { return server_ != nullptr; }

  private:
    friend class AmpLedgerServer;
    std::unique_ptr<pp::amp::RequestServer> server_;
  };

  /**
   * The protocols a node serving ledger RPC answers on. Whoever runs the runtime advertises them:
   * LedgerAmpRuntime for a node of its own, the host for one on a host's (pi1).
   */
  static std::vector<std::string> protocolIds();

  /** An error when another port of the runtime serves one of the protocols already (one server per protocol). */
  [[nodiscard]] static pp::Roe<Ports> BindAsync(const pp::amp::AmpGuest& guest, AsyncHandler handler, Options options);
  [[nodiscard]] static pp::Roe<Ports> BindAsync(const pp::amp::AmpGuest& guest, AsyncHandler handler,
                                                std::chrono::milliseconds read_timeout = kDefaultReadTimeout);

  /** Synchronous handler, run inline on the io lane or via `post_worker`. */
  [[nodiscard]] static pp::Roe<Ports> Bind(const pp::amp::AmpGuest& guest, Handler handler, WorkerPost post_worker = {},
                                           std::chrono::milliseconds read_timeout = kDefaultReadTimeout);
};

} // namespace network
} // namespace pp::ledger
