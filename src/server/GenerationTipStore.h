#ifndef PP_LEDGER_GENERATION_TIP_STORE_H
#define PP_LEDGER_GENERATION_TIP_STORE_H

#include "chain/Chain.h"

#include "ledger/client/Client.h"
#include "common/Module.h"
#include "common/ResultOrError.hpp"

#include <deque>
#include <optional>
#include <string>

namespace pp::ledger {

/**
 * The lowest tip a node has verified of the highest beacon generation it knows (beacon-authority
 * B038): served on STATUS as `generationTip`, and, for a generation held out of band, the bound on
 * the older ones (Chain::offerGenerationTip). This store writes the tip the chain kept to
 * `generation-tip.dat` beside the ledger (the SignedTip versioned bytes, as `signed-tip.dat`), so a
 * restart keeps the bound; at start it is verified again, and the file is removed once the chain no
 * longer holds it (its generation is no longer the highest known, or its certificate changed).
 *
 * A node with no blocks cannot verify a tip yet: the stored one waits for the first block
 * (retryPending). Server thread only.
 */
class GenerationTipStore : public Module {
public:
  struct Error : RoeErrorBase {
    using RoeErrorBase::RoeErrorBase;
  };
  template <typename T>
  using Roe = ResultOrError<T, Error>;

  static constexpr const int32_t E_IO = 1;

  GenerationTipStore(Chain& chain, std::string path);

  /** After the certificate store loaded: offer the stored tip to the chain again (removed if not kept). */
  Roe<void> load();

  /**
   * Offer a tip read from `from` (a STATUS, a block wait, a BLOCK_ADD reply, the beacon's own); persist
   * it when kept. True when kept; a refusal is logged once per tip. Skipped while the chain holds no
   * block, as nothing can be verified yet.
   */
  bool note(const Client::SignedTip& tip, const std::string& from);

  /** A stored tip the chain could not take yet (no blocks, no certificate loaded): offer it again. */
  void retryPending();

  /** After the authority changed: remove the file once the chain no longer holds the tip. */
  void refresh();

private:
  void offerStored(const Client::SignedTip& tip);
  void remove();

  Chain& chain_;
  std::string path_;
  bool stored_{false};
  std::optional<Client::SignedTip> pending_;
  /** Bytes of the last tips note() reported as refused (a STATUS carries two). */
  std::deque<std::string> refused_;
  static constexpr size_t kRefusedKept = 4;
};

} // namespace pp::ledger

#endif // PP_LEDGER_GENERATION_TIP_STORE_H
