#pragma once

#include "common/ResultOrError.hpp"

#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>

namespace pp::ledger {

/**
 * How far a request got when its transport failed: whether the peer may have it. Callers decide by
 * this, never by the message (a relay answers E_UPSTREAM_TIMEOUT for TimedOut and E_BUSY for the
 * others; a load test counts a timeout or an unsent request).
 */
enum class RequestDelivery : uint8_t {
  /**
   * It never left this node: no address or link, the channel not opened (refused, or not in time), no
   * free place to the peer, the write refused. The peer has nothing. A transport that does not say.
   */
  NotSent = 0,
  /** It was written and no reply came in time. The peer may have it (the same bytes may go again). */
  TimedOut,
  /**
   * It was written, then the channel or its link ended before a reply (the peer reset or closed it,
   * the link dropped). The peer may have it (the same bytes may go again).
   */
  CutOff,
};

struct LedgerTransportError : RoeErrorBase {
  using RoeErrorBase::RoeErrorBase;
  LedgerTransportError(int32_t code, std::string message, RequestDelivery delivery)
      : RoeErrorBase(code, std::move(message)), delivery(delivery) {}

  RequestDelivery delivery{RequestDelivery::NotSent};
};

/**
 * Pluggable transport for ledger RPC envelope bytes.
 *
 * roundTrip() carries unframed binaryPack(Client::Request) bytes in and returns
 * unframed binaryPack(Client::Response) bytes out (AMP channels and
 * in-process carry them as-is, without framing).
 */
class ILedgerTransport {
public:
  virtual ~ILedgerTransport() = default;

  template <typename T>
  using Roe = ResultOrError<T, LedgerTransportError>;

  virtual bool requiresRemoteEndpoint() const { return true; }

  virtual Roe<std::string> roundTrip(const std::string& requestBody, std::chrono::milliseconds timeout) = 0;

  using Done = std::function<void(Roe<std::string>)>;

  /**
   * Start a round trip and return; `done` runs exactly once with the result.
   * It may run on a transport thread (AMP: the io lane), so it must not touch
   * caller state directly. Default: blocking roundTrip(), `done` inline.
   */
  virtual void roundTripAsync(const std::string& requestBody, std::chrono::milliseconds timeout, Done done) {
    done(roundTrip(requestBody, timeout));
  }
};

} // namespace pp::ledger
