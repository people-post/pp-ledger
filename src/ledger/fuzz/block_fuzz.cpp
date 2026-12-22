// A block, as a node reads one a peer sends (BLOCK_ADD: Ledger::ChainNode::ltsFromString), and each of its records'
// typed transactions, as validation reads them. What reads writes back the same.

#include "testing/FuzzRecordChecks.h"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  using namespace pp::ledger;
  Ledger::ChainNode node;
  if (!node.ltsFromString(fuzz::bytesOf(data, size))) {
    return 0;
  }
  fuzz::checkLtsRoundTrip(node);
  for (const auto& record : node.block.records) {
    fuzz::checkRecord(record);
  }
  return 0;
}
