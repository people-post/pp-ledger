#ifndef PP_LEDGER_USER_UPDATE_TX_HANDLER_H
#define PP_LEDGER_USER_UPDATE_TX_HANDLER_H

#include "chain/UserAccountUpsertBase.h"

namespace pp::ledger {

class UserUpdateTxHandler final : public UserAccountUpsertBase {
public:
  chain_tx::Roe<uint64_t> getSignerAccountId(const Ledger::TypedTx& tx, uint64_t slotLeaderId) const override;

  chain_tx::Roe<bool> matchesWalletForIndex(const Ledger::TypedTx& tx, uint64_t walletId) const override;

  chain_tx::Roe<std::optional<std::pair<uint64_t, uint64_t>>> getIdempotencyKey(
      const Ledger::TypedTx& tx) const override;

  chain_tx::Roe<void> applyBuffer(const Ledger::TypedTx& tx, AccountBuffer& bank,
                                  const BufferApplyContext& c) const override;

  chain_tx::Roe<void> applyBlock(const Ledger::TypedTx& tx, AccountBuffer& bank,
                                 const BlockApplyContext& c) const override;

  std::optional<std::string> getUserAccountMetaForTx(const Ledger::TypedTx& tx, uint64_t accountId) const override;

  chain_tx::Roe<size_t> getBillableCustomMetaSizeForFee(const BlockChainConfig& config,
                                                        const Ledger::TypedTx& tx) const override;
};

} // namespace pp::ledger

#endif
