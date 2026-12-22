// A record, as a node reads one a client submits (TX_ADD: utl::binaryUnpack<Ledger::Record>, then decode() to its
// typed transaction). What reads packs back the same.

#include "testing/FuzzRecordChecks.h"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  using namespace pp::ledger;
  auto record = utl::binaryUnpack<Ledger::Record>(fuzz::bytesOf(data, size));
  if (record) {
    fuzz::checkPackRoundTrip(record.value());
    fuzz::checkRecord(record.value());
  }
  return 0;
}
