#include "network/ServerAmpSupport.h"

#include "ledger/common/Service.h"

namespace pp::ledger {
namespace network {

ServerAmpSupport::~ServerAmpSupport() {
  Stop();
}

Service::Roe<void> ServerAmpSupport::Start(LedgerAmpConfig config, DispatchFn dispatch,
                                           AmpLedgerServer::Options ingress) {
  const auto read_timeout = config.rpc_read_timeout;
  auto runtime = std::make_unique<LedgerAmpRuntime>();
  if (auto started = runtime->Start(std::move(config)); !started) {
    return Service::Error(-1, started.error().message);
  }
  own_ = runtime.get();
  host_ = std::move(runtime);
  ingress.read_timeout = read_timeout;
  if (auto bound = bind(std::move(dispatch), std::move(ingress)); !bound) {
    Stop();
    return bound;
  }
  // The host's part, on a runtime of its own: the protocols are advertised once served (it refuses
  // opens nothing serves).
  own_->setAdvertisedProtocols(AmpLedgerServer::protocolIds());
  return {};
}

Service::Roe<void> ServerAmpSupport::StartHosted(HostedAmpRuntime::Host host,
                                                 const std::chrono::milliseconds readTimeout, DispatchFn dispatch,
                                                 AmpLedgerServer::Options ingress) {
  auto hosted = std::make_unique<HostedAmpRuntime>(std::move(host));
  hosted_ = hosted.get();
  host_ = std::move(hosted);
  ingress.read_timeout = readTimeout;
  // The host advertises AmpLedgerServer::protocolIds() with its own (a guest cannot).
  if (auto bound = bind(std::move(dispatch), std::move(ingress)); !bound) {
    Stop();
    return bound;
  }
  return {};
}

Service::Roe<void> ServerAmpSupport::bind(DispatchFn dispatch, AmpLedgerServer::Options ingress) {
  // Channel sessions are io-thread affine — send replies on the io lane (post() wakes a pump of its
  // own). Requests reach the server only while the host is open.
  ingress.post_io = [host = host_.get()](std::function<void()> task) { host->post(std::move(task)); };
  auto ports = AmpLedgerServer::BindAsync(host_->guest(), host_->guard(std::move(dispatch)), std::move(ingress));
  if (!ports) {
    return Service::Error(-1, ports.error().message);
  }
  ports_ = std::move(ports.value());
  return {};
}

void ServerAmpSupport::Stop() {
  if (!host_) {
    return;
  }
  // The ports go first (an open in progress finishes under the io lock), then the gate: nothing from
  // the io lane reaches the server afterwards.
  ports_.unbind();
  if (hosted_) {
    hosted_->closeHosted();
  }
  if (own_) {
    own_->Stop();
  }
  host_.reset();
  own_ = nullptr;
  hosted_ = nullptr;
}

} // namespace network
} // namespace pp::ledger
