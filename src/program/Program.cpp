#include "ledger/program/Program.h"

#include "ledger/program/BuiltIn.h"
#include "ledger/program/Bond.h"
#include "ledger/program/Challenge.h"
#include "ledger/program/Distribution.h"
#include "ledger/program/Series.h"

namespace pp::ledger::program {

void Registry::add(uint64_t programId, std::shared_ptr<const Program> program) {
  programs_[programId] = std::move(program);
}

const Program* Registry::find(uint64_t programId) const {
  const auto it = programs_.find(programId);
  return it == programs_.end() ? nullptr : it->second.get();
}

const Registry& Registry::builtIn() {
  // Known here once built; a network runs the ones its config switches on (projects/programs PHASES).
  static const Registry registry = [] {
    Registry built;
    built.add(BuiltIn::SERIES, std::make_shared<series::Program>());
    built.add(BuiltIn::BOND, std::make_shared<bond::Program>());
    built.add(BuiltIn::CHALLENGE, std::make_shared<challenge::Program>());
    built.add(BuiltIn::DISTRIBUTION, std::make_shared<distribution::Program>());
    return built;
  }();
  return registry;
}

} // namespace pp::ledger::program
