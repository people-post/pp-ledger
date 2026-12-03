#pragma once

/**
 * Ledger-only alias: Meta is Object (human intermediate tree for ltsToMeta).
 * Implementation lives in pp-cpp-common as Value/Object.
 */
#include "common/Value.h"

namespace pp::ledger {

using Meta = pp::common::Object;
using MetaPtr = pp::common::ObjectPtr;

} // namespace pp::ledger
