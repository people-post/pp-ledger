#ifndef PP_LEDGER_I_TX_HANDLER_H
#define PP_LEDGER_I_TX_HANDLER_H

#include "ledger/chain/AccountBuffer.h"
#include "ledger/chain/ErrorCodes.h"
#include "ledger/chain/TxIdempotency.h"
#include "ledger/chain/TxContext.h"
#include "ledger/chain/TxError.h"
#include "ledger/ledger/Ledger.h"
#include "common/Module.h"

#include <optional>
#include <string>
#include <utility>

namespace pp::ledger {

/**
 * Per-transaction-type handler (validation + application).
 * Virtuals are added per type; defaults return errors so only the matching
 * handler for a dispatch path needs overrides.
 * Inherits Module so each handler owns its logger (redirect from Chain ctor).
 */
class ITxHandler : public Module {
public:
  ~ITxHandler() override = default;

  /**
   * Whether this tx should be included when blocks are restricted to renewals
   * only (e.g. checkpoint-driven renewal blocks).
   */
  virtual bool isRenewalTx() const { return false; }

  /** True for tx types that must be validated by validateAccountRenewals(). */
  virtual bool participatesInAccountRenewalValidation() const { return false; }

  /**
   * Wallet-indexing predicate used by Chain history queries.
   * Default is false: the tx does not belong to an arbitrary wallet query.
   */
  virtual chain_tx::Roe<bool> matchesWalletForIndex(const Ledger::TypedTx& tx, uint64_t walletId) const {
    (void)tx;
    (void)walletId;
    return false;
  }

  /**
   * If a tx participates in idempotency rules, return a (walletId,idempotentId)
   * key. Otherwise return nullopt.
   */
  virtual chain_tx::Roe<std::optional<std::pair<uint64_t, uint64_t>>> getIdempotencyKey(
      const Ledger::TypedTx& tx) const {
    (void)tx;
    return std::optional<std::pair<uint64_t, uint64_t>>{};
  }

  /**
   * If a tx renews (or terminates) an account as part of the renewal system,
   * return the affected account id. Otherwise return nullopt.
   */
  virtual chain_tx::Roe<std::optional<uint64_t>> getRenewalAccountIdIfAny(const Ledger::TypedTx& tx) const {
    (void)tx;
    return std::optional<uint64_t>{};
  }

  /**
   * Return the account id whose wallet must have signed this tx.
   * Used by Chain signature validation to avoid hard-coding per-type policies.
   *
   * slotLeaderId is non-zero when validating txs in a normal block.
   * Some tx types (e.g. T_RENEWAL/T_END_USER) may be miner-signed in that case.
   */
  virtual chain_tx::Roe<uint64_t> getSignerAccountId(const Ledger::TypedTx& tx, uint64_t slotLeaderId) const {
    (void)tx;
    (void)slotLeaderId;
    return chain_tx::TxError(chain_err::E_INTERNAL, "getSignerAccountId not implemented for this handler");
  }

  /**
   * Serialized user-account metadata when this tx updates `accountId`
   * (non-genesis). Default: nullopt.
   */
  virtual std::optional<std::string> getUserAccountMetaForTx(const Ledger::TypedTx& tx, uint64_t accountId) const {
    (void)tx;
    (void)accountId;
    return std::nullopt;
  }

  /**
   * Serialized genesis checkpoint metadata when this tx contributes (genesis on
   * block 0, config meta, genesis renewal). Default: nullopt.
   */
  virtual std::optional<std::string> getGenesisAccountMetaForTx(const Ledger::TypedTx& tx,
                                                                const Ledger::Block& block) const {
    (void)tx;
    (void)block;
    return std::nullopt;
  }

  /**
   * Billable (pre-free-tier) custom-meta size in bytes for fee calculation.
   *
   * The returned size is before applying the chain's free tier / max bound.
   * Default: use the tx's raw `meta.size()`.
   */
  virtual chain_tx::Roe<size_t> getBillableCustomMetaSizeForFee(const BlockChainConfig& config,
                                                                const Ledger::TypedTx& tx) const {
    (void)config;
    switch (Ledger::typeOf(tx)) {
      case Ledger::T_DEFAULT:
        return std::get<Ledger::TxDefault>(tx).meta.size();
      case Ledger::T_GENESIS:
        return std::get<Ledger::TxGenesis>(tx).meta.size();
      case Ledger::T_NEW_USER:
        return std::get<Ledger::TxNewUser>(tx).meta.size();
      case Ledger::T_CONFIG:
        return std::get<Ledger::TxConfig>(tx).meta.size();
      case Ledger::T_USER_UPDATE:
        return std::get<Ledger::TxUserUpdate>(tx).meta.size();
      case Ledger::T_RENEWAL:
        return std::get<Ledger::TxRenewal>(tx).meta.size();
      case Ledger::T_END_USER:
        return std::get<Ledger::TxEndUser>(tx).meta.size();
      case Ledger::T_MINER_REGISTER:
        return std::get<Ledger::TxMinerRegister>(tx).meta.size();
      case Ledger::T_MINER_REVOKE:
        return std::get<Ledger::TxMinerRevoke>(tx).meta.size();
      case Ledger::T_BEACON_CERT:
        return std::get<Ledger::TxBeaconCert>(tx).meta.size();
      case Ledger::T_RECOVERY:
        return std::get<Ledger::TxRecovery>(tx).meta.size();
      case Ledger::T_IMPORT:
        return std::get<Ledger::TxImport>(tx).meta.size();
      case Ledger::T_ACCOUNT_RECOVERY:
        return 0; // keys only: not custom metadata (an update's keys are not billed either)
      case Ledger::T_DOMAIN_ASSIGN:
        return std::get<Ledger::TxDomainAssign>(tx).meta.size();
      case Ledger::T_BEACON_SEED:
        return 0; // no meta, no fee
      case Ledger::T_MINER_PRODUCER_KEY:
        return std::get<Ledger::TxMinerProducerKey>(tx).meta.size(); // the key itself is not billed
      default:
        return chain_tx::TxError(chain_err::E_INTERNAL, "Unknown typed transaction variant");
    }
  }

  /** Scratch-buffer / mempool path after signature validation. */
  virtual chain_tx::Roe<void> applyBuffer(const Ledger::TypedTx& tx, AccountBuffer& bank,
                                          const BufferApplyContext& c) const {
    (void)tx;
    (void)bank;
    (void)c;
    return chain_tx::TxError(chain_err::E_INTERNAL, "applyBuffer not implemented for this handler");
  }

  /** Committed-chain (block replay) path after signature validation. */
  virtual chain_tx::Roe<void> applyBlock(const Ledger::TypedTx& tx, AccountBuffer& bank,
                                         const BlockApplyContext& c) const {
    (void)tx;
    (void)bank;
    (void)c;
    return chain_tx::TxError(chain_err::E_INTERNAL, "applyBlock not implemented for this handler");
  }

protected:
  /**
   * Cross-block idempotency check using `ctx.fnIdempotencyKeyForRecord` (wired by
   * Chain). Forwards to chain_tx::validateIdempotencyRules.
   */
  chain_tx::Roe<void> validateIdempotencyUsingContext(const TxContext& ctx, uint64_t idempotentId,
                                                      uint64_t walletIdForIdempotency, int64_t validationTsMin,
                                                      int64_t validationTsMax, uint64_t effectiveSlot,
                                                      chain_block::BlockAdmissionMode admissionMode,
                                                      bool requireNonZeroId = false) const {
    if (!ctx.fnIdempotencyKeyForRecord.has_value()) {
      return chain_tx::TxError(chain_err::E_INTERNAL, "Idempotency key extractor not configured on TxContext");
    }
    return chain_tx::validateIdempotencyRules(ctx.ledger, ctx.consensus, ctx.optChainConfig, idempotentId,
                                              walletIdForIdempotency, validationTsMin, validationTsMax, effectiveSlot,
                                              admissionMode, *ctx.fnIdempotencyKeyForRecord, requireNonZeroId,
                                              ctx.idempotencyScanCache.get());
  }
};
} // namespace pp::ledger

#endif
