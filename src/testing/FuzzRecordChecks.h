// A record's typed transaction, as a node reads it from a submitted record or a block (Ledger::Record::decode).

#pragma once

#include "ledger/ledger/Ledger.h"
#include "testing/FuzzChecks.h"

#include <cstdlib>
#include <variant>

namespace pp::ledger::fuzz {

/** record.decode(); what decodes packs back to bytes that decode as the same type. */
inline void checkRecord(const Ledger::Record& record) {
  auto typed = record.decode();
  if (!typed) {
    return;
  }
  if (Ledger::typeOf(typed.value()) != record.type) {
    std::abort();
  }
  std::visit(
      [&](const auto& tx) {
        checkPackRoundTrip(tx);
        Ledger::Record repacked;
        repacked.type = record.type;
        repacked.data = utl::binaryPack(tx);
        if (!repacked.decode()) {
          std::abort();
        }
      },
      typed.value());
}

} // namespace pp::ledger::fuzz
