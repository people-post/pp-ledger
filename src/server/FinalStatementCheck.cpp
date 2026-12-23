#include "server/FinalStatementCheck.h"

#include "common/Serialize.hpp"

#include <sstream>

namespace pp::ledger {

std::string FinalFault::ltsToString() const {
  std::ostringstream oss(std::ios::binary);
  OutputArchive ar(oss);
  ar & VERSION & *this;
  return oss.str();
}

bool FinalFault::ltsFromString(const std::string& str) {
  std::istringstream iss(str, std::ios::binary);
  InputArchive ar(iss);
  uint32_t version = 0;
  ar & version;
  if (version != VERSION) {
    return false;
  }
  ar&* this;
  return !ar.failed();
}

FinalStatementCheck::Outcome FinalStatementCheck::hear(const Client::SignedTip& tip,
                                                       const Client::SignedFinal& statement,
                                                       const std::string& publicKey, uint64_t generation,
                                                       bool tipHeld, const Mine& mine) {
  if (!statement.names(tip) || statement.generation != generation || !statement.verify(publicKey)) {
    return Outcome::Ignored;
  }
  if (withdrawn_ && statement.generation <= *withdrawn_) {
    return Outcome::Ignored;
  }
  // One tip has one statement: another one validly signed for it is a final equivocation.
  for (const auto* held : {&checked_, &heard_}) {
    if (*held && (*held)->names(tip) && !(*held)->sameNaming(statement)) {
      return raise(FinalFault{tip, **held, true, statement});
    }
  }
  if (checked_ && checked_->names(tip)) {
    return Outcome::Passed; // the same one again
  }
  heard_ = statement;
  return tipHeld ? check(tip, mine) : Outcome::Waiting;
}

FinalStatementCheck::Outcome FinalStatementCheck::check(const Client::SignedTip& tip, const Mine& mine) {
  if (!heard_ || !heard_->names(tip)) {
    heard_.reset(); // for a tip no longer held: dropped with it
    return Outcome::Ignored;
  }
  const auto own = mine(tip);
  if (!own) {
    return Outcome::Waiting; // this node can't name one yet (logged by the caller's `mine`)
  }
  if (!own->sameNaming(*heard_)) {
    return raise(FinalFault{tip, *heard_, false, Client::SignedFinal{}});
  }
  checked_ = std::move(heard_);
  heard_.reset();
  return Outcome::Passed;
}

std::optional<Client::SignedFinal> FinalStatementCheck::served(const std::optional<Client::SignedTip>& tip) const {
  if (!tip || !checked_ || !checked_->names(*tip) || faultInForce(tip)) {
    return std::nullopt;
  }
  return checked_;
}

std::optional<uint64_t> FinalStatementCheck::faultInForce(const std::optional<Client::SignedTip>& tip) const {
  if (!withdrawn_ || (tip && tip->generation > *withdrawn_)) {
    return std::nullopt;
  }
  return withdrawn_;
}

FinalStatementCheck::Outcome FinalStatementCheck::raise(FinalFault fault) {
  heard_.reset();
  checked_.reset();
  withdrawn_ = fault.generation();
  fault_ = std::move(fault);
  return Outcome::Fault;
}

} // namespace pp::ledger
