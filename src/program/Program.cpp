#include "ledger/program/Program.h"

#include "ledger/program/BuiltIn.h"
#include "ledger/program/Bond.h"
#include "ledger/program/Challenge.h"
#include "ledger/program/Distribution.h"
#include "ledger/program/Series.h"
#include "ledger/program/Vault.h"

namespace pp::ledger::program {

void Registry::add(uint64_t programId, std::shared_ptr<const Program> program) {
  programs_[programId] = std::move(program);
}

const Program* Registry::find(uint64_t programId) const {
  const auto it = programs_.find(programId);
  return it == programs_.end() ? nullptr : it->second.get();
}

std::vector<uint64_t> Registry::ids() const {
  std::vector<uint64_t> out;
  out.reserve(programs_.size());
  for (const auto& [id, program] : programs_) {
    out.push_back(id);
  }
  return out;
}

Roe<void> Program::checkParams(std::string_view params) const {
  if (!params.empty()) {
    return Error("This program takes no parameters");
  }
  return {};
}

std::optional<uint64_t> Program::tokenOf(std::string_view) const {
  return AccountIds::ID_GENESIS;
}

Lines Program::describeParams(std::string_view, const AmountText&) const {
  return {};
}

Lines Program::describeTerms(std::string_view, const AmountText&) const {
  return {};
}

Lines Program::describeCall(uint16_t, std::string_view, const AmountText&) const {
  return {};
}

Lines Program::describeState(const ProgramAccount&, const AmountText&) const {
  return {};
}

const Registry& Registry::builtIn() {
  // Known here once built; a network runs the ones its config switches on (projects/programs PHASES).
  static const Registry registry = [] {
    Registry built;
    built.add(BuiltIn::SERIES, std::make_shared<series::Program>());
    built.add(BuiltIn::BOND, std::make_shared<bond::Program>());
    built.add(BuiltIn::CHALLENGE, std::make_shared<challenge::Program>());
    built.add(BuiltIn::DISTRIBUTION, std::make_shared<distribution::Program>());
    built.add(BuiltIn::VAULT, std::make_shared<vault::Program>());
    return built;
  }();
  return registry;
}

} // namespace pp::ledger::program
