#include "client/Replies.h"

#include "ledger/common/BinaryPack.hpp"
#include "ledger/common/Meta.h"

namespace pp::ledger::replies {

using Error = Client::Error;

Client::Roe<std::string> parseResponse(const ILedgerTransport::Roe<std::string>& result) {
  if (!result.isOk()) {
    Error error = Client::isOverloadCode(result.error().code) // the way to the peer is full (InFlightLimit): busy
                      ? Error(result.error().code, result.error().message)
                      : Error(Client::E_REQUEST_FAILED,
                              Client::getErrorMessage(Client::E_REQUEST_FAILED) + ": " + result.error().message);
    error.delivery = result.error().delivery; // whether the peer may have it: the transport's word, not its text
    return error;
  }
  auto respResult = utl::binaryUnpack<Client::Response>(result.value());
  if (!respResult) {
    return Error(Client::E_INVALID_RESPONSE, respResult.error().message);
  }
  const Client::Response& resp = respResult.value();
  if (resp.isError()) {
    Error error(Client::isNamedCode(resp.errorCode) ? resp.errorCode : Client::E_SERVER_ERROR, resp.payload);
    error.retryAfterMs = resp.retryAfterMs;
    return error;
  }
  return resp.payload;
}

Client::Roe<Ledger::ChainNode> parseBlock(const std::string& payload) {
  Ledger::ChainNode node;
  if (!node.ltsFromString(payload)) {
    return Error(Client::E_INVALID_RESPONSE, "Failed to deserialize block");
  }
  return node;
}

Client::Roe<Client::TipReply> parseTipReply(const std::string& payload) {
  auto reply = utl::binaryUnpack<Client::TipReply>(payload);
  if (!reply) {
    return Error(Client::E_INVALID_RESPONSE, "Invalid tip reply: " + reply.error().message);
  }
  return reply.value();
}

Client::Roe<Client::BeaconState> parseBeaconState(const std::string& payload) {
  auto metaResult = utl::binaryUnpack<Meta>(payload);
  if (!metaResult) {
    return Error(Client::E_INVALID_RESPONSE, "Failed to unpack beacon state Meta: " + metaResult.error().message);
  }
  Client::BeaconState state;
  auto parseResult = state.ltsFromMeta(metaResult.value());
  if (!parseResult) {
    return Error(parseResult.error().code, parseResult.error().message);
  }
  return state;
}

Client::Roe<Client::CalibrationResponse> parseCalibration(const std::string& payload) {
  auto roe = utl::binaryUnpack<Client::CalibrationResponse>(payload);
  if (!roe) {
    return Error(Client::E_INVALID_RESPONSE, "Failed to unpack calibration response: " + roe.error().message);
  }
  return roe.value();
}

Client::Roe<std::vector<Client::MinerInfo>> parseMinerList(const std::string& payload) {
  auto listResult = utl::binaryUnpack<std::vector<Meta>>(payload);
  if (!listResult) {
    return Error(Client::E_INVALID_RESPONSE, "Failed to unpack miner list: " + listResult.error().message);
  }
  std::vector<Client::MinerInfo> miners;
  miners.reserve(listResult.value().size());
  for (const auto& meta : listResult.value()) {
    Client::MinerInfo info;
    auto parseResult = info.ltsFromMeta(meta);
    if (!parseResult) {
      return Error(parseResult.error().code, parseResult.error().message);
    }
    miners.push_back(std::move(info));
  }
  return miners;
}

} // namespace pp::ledger::replies
