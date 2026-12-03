#ifndef PP_LEDGER_GENESIS_TX_HANDLER_H
#define PP_LEDGER_GENESIS_TX_HANDLER_H

#include "ledger/chain/ITxHandler.h"

namespace pp::ledger {

class GenesisTxHandler final : public ITxHandler {
public:
  chain_tx::Roe<uint64_t> getSignerAccountId(const Ledger::TypedTx& tx, uint64_t slotLeaderId) const override;

  chain_tx::Roe<bool> matchesWalletForIndex(const Ledger::TypedTx& tx, uint64_t walletId) const override;

  chain_tx::Roe<void> applyBuffer(const Ledger::TypedTx& tx, AccountBuffer& bank,
                                  const BufferApplyContext& c) const override;

  chain_tx::Roe<void> applyBlock(const Ledger::TypedTx& tx, AccountBuffer& bank,
                                 const BlockApplyContext& c) const override;

  std::optional<std::string> getGenesisAccountMetaForTx(const Ledger::TypedTx& tx,
                                                        const Ledger::Block& block) const override;

private:
  /** An importing genesis (B032): check its import section and open the span (ImportProgress). */
  chain_tx::Roe<void> openImportSpan(const GenesisAccountMeta& gm, TxContext& ctx) const;
  chain_tx::Roe<void> applyGenesisInit(const Ledger::TxGenesis& tx, TxContext& ctx) const;
};

} // namespace pp::ledger

#endif
