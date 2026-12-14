#include "ledger/program/Program.h"

namespace pp::ledger::program {

void Registry::add(uint64_t programId, std::shared_ptr<const Program> program) {
  programs_[programId] = std::move(program);
}

const Program* Registry::find(uint64_t programId) const {
  const auto it = programs_.find(programId);
  return it == programs_.end() ? nullptr : it->second.get();
}

const Registry& Registry::builtIn() {
  // None yet: the first programs come with their formats (projects/programs PHASES pg2, pg3).
  static const Registry registry;
  return registry;
}

} // namespace pp::ledger::program
