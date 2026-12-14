#ifndef PP_LEDGER_PROGRAM_TX_HANDLER_H
#define PP_LEDGER_PROGRAM_TX_HANDLER_H

#include "ledger/chain/ITxHandler.h"

namespace pp::ledger {

/**
 * T_PROGRAM_CREATE (projects/programs DESIGN § 4): an ordinary account creates an account that runs
 * a program, funds it, and pays its first period's rent and the new-account fee. Refused in a
 * network with no program on. A node warming up adds the account from the record alone.
 */
class ProgramCreateTxHandler final : public ITxHandler {
public:
  chain_tx::Roe<uint64_t> getSignerAccountId(const Ledger::TypedTx& tx, uint64_t slotLeaderId) const override;
  chain_tx::Roe<bool> matchesWalletForIndex(const Ledger::TypedTx& tx, uint64_t walletId) const override;
  chain_tx::Roe<std::optional<std::pair<uint64_t, uint64_t>>> getIdempotencyKey(
      const Ledger::TypedTx& tx) const override;
  /** The new account's attachment with its state at capacity: what its rent is charged on. */
  chain_tx::Roe<size_t> getBillableCustomMetaSizeForFee(const BlockChainConfig& config,
                                                        const Ledger::TypedTx& tx) const override;
  chain_tx::Roe<void> applyBuffer(const Ledger::TypedTx& tx, AccountBuffer& bank,
                                  const BufferApplyContext& c) const override;
  chain_tx::Roe<void> applyBlock(const Ledger::TypedTx& tx, AccountBuffer& bank,
                                 const BlockApplyContext& c) const override;

private:
  chain_tx::Roe<void> apply(const Ledger::TxProgramCreate& tx, const TxContext& ctx, AccountBuffer& bank,
                            const AccountBuffer* committed, uint64_t blockId, uint64_t slot, bool strict) const;
};

/**
 * T_PROGRAM_CALL (projects/programs DESIGN § 4–6): an ordinary account calls a program account's
 * method. The record carries what the call did (PG007):
 *  - a draft (the leader's, the pool's) runs the call and fills the effects in
 *    (`BufferApplyContext::completedData`), whatever the record carried;
 *  - Full admission runs it and refuses a record whose effects differ;
 *  - a node warming up applies the recorded effects to the accounts it holds.
 * The fee covers the size fee on the arguments and effects, the methods' costs along the call chain
 * and what the accounts it creates pay.
 */
class ProgramCallTxHandler final : public ITxHandler {
public:
  chain_tx::Roe<uint64_t> getSignerAccountId(const Ledger::TypedTx& tx, uint64_t slotLeaderId) const override;
  /** The signer, the account called, and every account in the effects. */
  chain_tx::Roe<bool> matchesWalletForIndex(const Ledger::TypedTx& tx, uint64_t walletId) const override;
  chain_tx::Roe<std::optional<std::pair<uint64_t, uint64_t>>> getIdempotencyKey(
      const Ledger::TypedTx& tx) const override;
  /** The arguments and the effects. */
  chain_tx::Roe<size_t> getBillableCustomMetaSizeForFee(const BlockChainConfig& config,
                                                        const Ledger::TypedTx& tx) const override;
  chain_tx::Roe<void> applyBuffer(const Ledger::TypedTx& tx, AccountBuffer& bank,
                                  const BufferApplyContext& c) const override;
  chain_tx::Roe<void> applyBlock(const Ledger::TypedTx& tx, AccountBuffer& bank,
                                 const BlockApplyContext& c) const override;

private:
  /** Runs the call on `bank` after taking its fee; the transaction as a block carries it. */
  chain_tx::Roe<Ledger::TxProgramCall> run(const Ledger::TxProgramCall& tx, const TxContext& ctx, AccountBuffer& bank,
                                           const AccountBuffer* committed, uint64_t blockId, uint64_t slot,
                                           const Ledger::Record* record) const;
  chain_tx::Roe<void> applyRecorded(const Ledger::TxProgramCall& tx, AccountBuffer& bank, uint64_t blockId) const;
};

} // namespace pp::ledger

#endif
