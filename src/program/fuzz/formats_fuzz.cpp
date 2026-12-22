// The shared formats a caller and a service sign and prove with (authorizations, owned leaves' openings and
// consents, statements, tree paths), as a program reads them from a call's arguments. The first byte picks the decoder
// (FormatDecoders.h). What decodes encodes back the same.

#include "FormatDecoders.h"
#include "testing/FuzzChecks.h"

#include <string_view>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  if (size == 0) {
    return 0;
  }
  const std::string_view bytes(reinterpret_cast<const char*>(data) + 1, size - 1);
  pp::ledger::fuzz::FormatDecoders::pick(data[0], [&]<typename T>() { pp::ledger::fuzz::decodeChecked<T>(bytes); });
  return 0;
}
