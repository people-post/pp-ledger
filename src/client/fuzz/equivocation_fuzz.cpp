// Equivocation evidence, as a node reads it from any peer (EQUIVOCATION_ADD: Client::Equivocation::ltsFromString), and
// the shape check it then makes (Client::Equivocation::of). What reads writes back the same.

#include "ledger/client/Client.h"
#include "testing/FuzzChecks.h"

#include <cstdlib>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  using pp::ledger::Client;
  namespace fuzz = pp::ledger::fuzz;
  Client::Equivocation evidence;
  if (!evidence.ltsFromString(fuzz::bytesOf(data, size))) {
    return 0;
  }
  fuzz::checkLtsRoundTrip(evidence);
  // of() puts the tips in canonical order: from either order, the same evidence.
  auto shaped = Client::Equivocation::of(evidence.first, evidence.second);
  auto swapped = Client::Equivocation::of(evidence.second, evidence.first);
  if (shaped.has_value() != swapped.has_value() || (shaped && !(*shaped == *swapped))) {
    std::abort();
  }
  return 0;
}
