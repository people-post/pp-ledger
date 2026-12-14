#ifndef PP_LEDGER_END_USER_TX_HANDLER_H
#define PP_LEDGER_END_USER_TX_HANDLER_H

#include "ledger/chain/AccountBuffer.h"
#include "ledger/chain/ITxHandler.h"
#include "ledger/ledger/AccountIds.h"

#include <functional>
#include <map>

namespace pp::ledger {

/**
 * T_END_USER: an account that cannot pay its renewal is closed. Its balances go to the recycle
 * account, or, for a program account, to the account its `onEnd` names while that account exists
 * (projects/programs). The record's meta carries those balances and where they go
 * (beacon-authority ba5b), so a node warming up from a checkpoint, which may not hold the account,
 * still credits the destination exactly.
 */
class EndUserTxHandler final : public ITxHandler {
public:
  /** The record's meta: the balances written off and the account they go to. */
  struct WrittenOff {
    std::map<uint64_t, int64_t> balances;
    uint64_t to{AccountIds::ID_RECYCLE};

    template <typename Archive>
    void serialize(Archive& ar) {
      ar & balances & to;
    }
  };
  /** The record's meta for an account with `balances`, written off to `to`. */
  static std::string writtenOffMeta(const std::map<uint64_t, int64_t>& balances, uint64_t to = AccountIds::ID_RECYCLE);
  /**
   * Where `account`'s balances go when it ends: a program account's `onEnd` while `exists` says
   * that account is there, else the recycle account.
   */
  static uint64_t destinationOf(const AccountBuffer::Account& account, const std::function<bool(uint64_t)>& exists);

  chain_tx::Roe<uint64_t> getSignerAccountId(const Ledger::TypedTx& tx, uint64_t slotLeaderId) const override;

  bool participatesInAccountRenewalValidation() const override { return true; }

  chain_tx::Roe<bool> matchesWalletForIndex(const Ledger::TypedTx& tx, uint64_t walletId) const override;

  chain_tx::Roe<std::optional<uint64_t>> getRenewalAccountIdIfAny(const Ledger::TypedTx& tx) const override;

  chain_tx::Roe<void> applyBuffer(const Ledger::TypedTx& tx, AccountBuffer& bank,
                                  const BufferApplyContext& c) const override;

  chain_tx::Roe<void> applyBlock(const Ledger::TypedTx& tx, AccountBuffer& bank,
                                 const BlockApplyContext& c) const override;

private:
  chain_tx::Roe<void> applyEndUser(const Ledger::TxEndUser& tx, const TxContext& ctx, AccountBuffer& bank,
                                   chain_block::BlockAdmissionMode admissionMode) const;
  /** The account's native balance (above what a program account holds back) is below its renewal fee. */
  chain_tx::Roe<void> checkCannotPayRenewal(const Ledger::TxEndUser& tx, const TxContext& ctx,
                                            const AccountBuffer& bank) const;
  /** Credit `to`, if held, with the positive `balances`. */
  static chain_tx::Roe<void> creditHeld(AccountBuffer& bank, uint64_t to, const std::map<uint64_t, int64_t>& balances);
};

} // namespace pp::ledger

#endif
