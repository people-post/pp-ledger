// Each built-in program's parameters, terms and call arguments, as the program reads them from a
// creation or a call (PG030: `P::decode` takes exactly these bytes). The first byte picks the decoder
// (ProgramDecoders.h). What decodes encodes back the same.

#include "ProgramDecoders.h"
#include "testing/FuzzChecks.h"

#include <string_view>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  if (size == 0) {
    return 0;
  }
  const std::string_view bytes(reinterpret_cast<const char*>(data) + 1, size - 1);
  pp::ledger::fuzz::ProgramDecoders::pick(data[0], [&]<typename T>() { pp::ledger::fuzz::decodeChecked<T>(bytes); });
  return 0;
}
