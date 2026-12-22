// A node's answers, as a client reads them (replies::parseResponse, then each request's reply): a client asks nodes it
// does not trust, so every reply is a stranger's bytes. The first byte picks the reply. What reads writes back the
// same.

#include "client/Replies.h"
#include "ledger/client/Client.h"
#include "ledger/common/Meta.h"
#include "testing/FuzzChecks.h"

#include <cstdlib>
#include <string>
#include <vector>

namespace {

using pp::ledger::Client;
using pp::ledger::Ledger;
using pp::ledger::Meta;
namespace fuzz = pp::ledger::fuzz;
namespace utl = pp::ledger::utl;
namespace replies = pp::ledger::replies;

/** A reply read through Meta (parse(bytes) → T with ltsToMeta()): its Meta, packed, reads back to the same Meta. */
template <typename Parse>
void checkMetaReply(const std::string& bytes, Parse parse) {
  auto value = parse(bytes);
  if (!value) {
    return;
  }
  const std::string once = utl::binaryPack(value.value().ltsToMeta());
  auto again = parse(once);
  if (!again || utl::binaryPack(again.value().ltsToMeta()) != once) {
    std::abort();
  }
}

Client::Roe<Client::NodeHealth> parseHealth(const std::string& bytes) {
  auto meta = utl::binaryUnpack<Meta>(bytes);
  if (!meta) {
    return Client::Error(Client::E_INVALID_RESPONSE, "not a Meta");
  }
  Client::NodeHealth health;
  if (auto parsed = health.ltsFromMeta(meta.value()); !parsed) {
    return parsed.error();
  }
  return health;
}

void readReply(uint8_t pick, const std::string& bytes) {
  switch (pick % 16) {
    case 0: { // every answer's envelope
      auto payload = replies::parseResponse(pp::ledger::ILedgerTransport::Roe<std::string>(bytes));
      if (payload) {
        fuzz::unpackChecked<Client::Response>(bytes);
      }
      break;
    }
    case 1: // STATUS, REGISTER
      checkMetaReply(bytes, &replies::parseBeaconState);
      break;
    case 2: // HEALTH
      checkMetaReply(bytes, &parseHealth);
      break;
    case 3: // MINER_LIST
      if (auto miners = replies::parseMinerList(bytes)) {
        std::vector<Meta> metas;
        for (const auto& miner : miners.value()) {
          metas.push_back(miner.ltsToMeta());
        }
        const std::string once = utl::binaryPack(metas);
        auto again = replies::parseMinerList(once);
        if (!again || again.value().size() != metas.size()) {
          std::abort();
        }
      }
      break;
    case 4: // CALIBRATION
      if (auto calibration = replies::parseCalibration(bytes)) {
        fuzz::checkPackRoundTrip(calibration.value());
      }
      break;
    case 5: // BLOCK_GET
      if (auto node = replies::parseBlock(bytes)) {
        fuzz::checkLtsRoundTrip(node.value());
      }
      break;
    case 6: // BLOCK_WAIT, BLOCK_ADD
      if (auto reply = replies::parseTipReply(bytes)) {
        fuzz::checkPackRoundTrip(reply.value());
      }
      break;
    case 7:
      fuzz::unpackChecked<Client::AuthorityProof>(bytes);
      break;
    case 8:
      fuzz::unpackChecked<Client::AccountProof>(bytes);
      break;
    case 9:
      fuzz::unpackChecked<Client::DomainProof>(bytes);
      break;
    case 10:
      fuzz::unpackChecked<Client::ProducerStatsResponse>(bytes);
      break;
    case 11:
      fuzz::unpackChecked<Client::TransfersToResponse>(bytes);
      break;
    case 12:
      fuzz::unpackChecked<Client::TxGetByWalletResponse>(bytes);
      break;
    case 13: // TX_PULL
      fuzz::unpackChecked<std::vector<Ledger::Record>>(bytes);
      break;
    case 14: // a beacon state's signed tip and rewind report
      fuzz::ltsChecked<Client::SignedTip>(bytes);
      fuzz::ltsChecked<Client::RewindReport>(bytes);
      break;
    default: // a beacon state's recovery status
      fuzz::unpackChecked<Client::RecoveryStatus>(bytes);
      break;
  }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  if (size == 0) {
    return 0;
  }
  readReply(data[0], fuzz::bytesOf(data + 1, size - 1));
  return 0;
}
