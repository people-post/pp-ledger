#ifndef PP_LEDGER_FINAL_STATEMENT_CHECK_H
#define PP_LEDGER_FINAL_STATEMENT_CHECK_H

#include "ledger/client/Client.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>

namespace pp::ledger {

/**
 * Evidence against a beacon key (projects/finality FN010), kept in a relay's `data/final-fault.dat`: a validly
 * signed statement of the final block that did not match the node's headers under `tip`, or two for one tip that
 * name different blocks (`equivocation`, the second in `other`). Nothing to clear: evidence for whoever holds the key.
 */
struct FinalFault {
  constexpr static const uint32_t VERSION = 1;

  Client::SignedTip tip;
  Client::SignedFinal statement;
  bool equivocation{false};
  Client::SignedFinal other; ///< with `equivocation`

  uint64_t generation() const { return statement.generation; }

  template <typename Archive>
  void serialize(Archive& ar) {
    ar & tip & statement & equivocation & other;
  }

  std::string ltsToString() const;
  bool ltsFromString(const std::string& str);
};

/**
 * A relay's check of the beacon's statements of the final block (projects/finality FN010). It keeps the statement
 * heard beside the held tip, checks it against the node's own headers once it holds the tip's block, and passes it
 * on only then. A mismatch, or two statements for one tip naming different blocks, is refused and reported, not a
 * halt: it raises a FinalFault and passes no statement of that generation afterwards, until a later one signs the
 * tip. No I/O: the relay persists and logs what it raises. Server thread only.
 */
class FinalStatementCheck {
public:
  enum class Outcome {
    Ignored, ///< not for the held tip, not signed by the generation in force, or of a withdrawn generation
    Waiting, ///< kept: the tip's block is not held yet (lag is not a mismatch)
    Passed,  ///< checked: served beside its tip
    Fault,   ///< refused: fault() holds the evidence
  };

  /** This node's statement for a tip whose block it holds (FollowerCore::finalStatementFor), unsigned. */
  using Mine = std::function<std::optional<Client::SignedFinal>(const Client::SignedTip& tip)>;

  /**
   * `statement` heard beside `tip` (the held tip, verified), with the key of the generation in force here
   * (`publicKey`, `generation`); `tipHeld`: the tip's block is held, so `mine` can check it now.
   */
  Outcome hear(const Client::SignedTip& tip, const Client::SignedFinal& statement, const std::string& publicKey,
               uint64_t generation, bool tipHeld, const Mine& mine);
  /** Check a kept statement for `tip` now that its block is held. Ignored when none waits for it. */
  Outcome check(const Client::SignedTip& tip, const Mine& mine);

  /** What STATUS serves beside `tip`: the checked statement naming it, unless its generation is withdrawn. */
  std::optional<Client::SignedFinal> served(const std::optional<Client::SignedTip>& tip) const;
  /** The generation withdrawn, while `tip` is not of a later one (STATUS and HEALTH `finalFault`). */
  std::optional<uint64_t> faultInForce(const std::optional<Client::SignedTip>& tip) const;
  /** The final block of the last statement checked, where this node's own search may start (final never falls). */
  std::optional<uint64_t> lastFinalHeight() const {
    return checked_ && checked_->hasFinal ? std::optional<uint64_t>(checked_->finalHeight) : std::nullopt;
  }
  /** The latest evidence raised here (none after a restart: restore() takes the generation only). */
  const std::optional<FinalFault>& fault() const { return fault_; }
  /** A withdrawal kept before a restart. */
  void restore(uint64_t generation) { withdrawn_ = generation; }

private:
  Outcome raise(FinalFault fault);

  std::optional<Client::SignedFinal> heard_;
  std::optional<Client::SignedFinal> checked_;
  std::optional<uint64_t> withdrawn_;
  std::optional<FinalFault> fault_;
};

} // namespace pp::ledger

#endif // PP_LEDGER_FINAL_STATEMENT_CHECK_H
