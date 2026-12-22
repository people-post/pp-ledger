// A node's reply as a client reads it: the envelope (parseResponse: the payload, or the node's error), then the
// payload of STATUS and REGISTER, CALIBRATION, BLOCK_GET, BLOCK_WAIT and BLOCK_ADD, MINER_LIST. Each reads bytes from
// a node the client need not trust and touches nothing else. Private to this repository: Client reads replies with
// them, and their fuzz target (src/client/fuzz) calls them as Client does.

#pragma once

#include "ledger/client/Client.h"

#include <string>
#include <vector>

namespace pp::ledger::replies {

Client::Roe<std::string> parseResponse(const ILedgerTransport::Roe<std::string>& result);
Client::Roe<Client::BeaconState> parseBeaconState(const std::string& payload);
Client::Roe<Client::CalibrationResponse> parseCalibration(const std::string& payload);
Client::Roe<Ledger::ChainNode> parseBlock(const std::string& payload);
Client::Roe<Client::TipReply> parseTipReply(const std::string& payload);
Client::Roe<std::vector<Client::MinerInfo>> parseMinerList(const std::string& payload);

} // namespace pp::ledger::replies
