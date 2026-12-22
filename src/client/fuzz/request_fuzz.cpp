// A request, as a node reads one any peer sends (Server::serveRequest: utl::binaryUnpack<Client::Request>, after
// Client::peekRequestType chose its queue), then its payload, by the request's type, as that type's handler reads
// it; and the deadline a node rewrites before forwarding it (Client::withRemainingDeadline). What reads packs back
// the same.

#include "ledger/client/Client.h"
#include "ledger/common/Meta.h"
#include "testing/FuzzRecordChecks.h"
#include "testing/FuzzChecks.h"

#include <cstdlib>
#include <string>

namespace {

using pp::ledger::Client;
using pp::ledger::Ledger;
namespace fuzz = pp::ledger::fuzz;

void readPayload(uint32_t type, const std::string& payload) {
  switch (type) {
    case Client::T_REQ_BLOCK_GET:
    case Client::T_REQ_BLOCK_WAIT:
    case Client::T_REQ_AUTHORITY_PROOF:
    case Client::T_REQ_ACCOUNT_GET:
    case Client::T_REQ_ACCOUNT_PROOF:
    case Client::T_REQ_TX_PULL:
      fuzz::unpackChecked<uint64_t>(payload);
      break;
    case Client::T_REQ_DOMAIN_GET:
      fuzz::unpackChecked<std::string>(payload);
      break;
    case Client::T_REQ_TX_GET_BY_WALLET:
      fuzz::unpackChecked<Client::TxGetByWalletRequest>(payload);
      break;
    case Client::T_REQ_PRODUCER_STATS:
      fuzz::unpackChecked<Client::ProducerStatsRequest>(payload);
      break;
    case Client::T_REQ_TX_TO_ACCOUNT:
      fuzz::unpackChecked<Client::TransfersToRequest>(payload);
      break;
    case Client::T_REQ_TX_GET_BY_INDEX:
      fuzz::unpackChecked<Client::TxGetByIndexRequest>(payload);
      break;
    case Client::T_REQ_REGISTER:
      fuzz::unpackChecked<pp::ledger::Meta>(payload);
      break;
    case Client::T_REQ_TX_ADD:
      if (auto record = pp::ledger::utl::binaryUnpack<Ledger::Record>(payload)) {
        fuzz::checkPackRoundTrip(record.value());
        fuzz::checkRecord(record.value());
      }
      break;
    case Client::T_REQ_BLOCK_ADD:
      fuzz::ltsChecked<Ledger::ChainNode>(payload);
      break;
    case Client::T_REQ_EQUIVOCATION_ADD:
      fuzz::ltsChecked<Client::Equivocation>(payload);
      break;
    default: // the rest read no payload
      break;
  }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  const std::string body = fuzz::bytesOf(data, size);
  const auto peeked = Client::peekRequestType(body);
  auto request = pp::ledger::utl::binaryUnpack<Client::Request>(body);
  if (!request) {
    return 0;
  }
  // One type: the one the queue chose by is the one the handler serves.
  if (!peeked || *peeked != request.value().type) {
    std::abort();
  }
  fuzz::checkPackRoundTrip(request.value());

  // Forwarding: a shorter deadline, or the body unchanged; either way the same request otherwise.
  const uint32_t remaining = request.value().deadlineMs / 2;
  auto forwarded = pp::ledger::utl::binaryUnpack<Client::Request>(Client::withRemainingDeadline(body, remaining));
  if (!forwarded || forwarded.value().type != request.value().type ||
      forwarded.value().payload != request.value().payload ||
      forwarded.value().deadlineMs > request.value().deadlineMs) {
    std::abort();
  }

  readPayload(request.value().type, request.value().payload);
  return 0;
}
