#include "ledger/network/NetworkTuning.h"

namespace pp::ledger {
namespace network {

void NetworkTuning::applyTo(pp::amp::PeerLinkConfig& config) const {
  config.adp = adp;
  config.mux = mux;
}

} // namespace network
} // namespace pp::ledger
