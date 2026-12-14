#pragma once

#include "ledger/chain/ITxHandler.h"
#include "ledger/chain/TxError.h"
#include "ledger/chain/Types.h"
#include "ledger/ledger/Ledger.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>

namespace pp::ledger {

/** RecordHandler owns the per-record-type tx handlers. */
class RecordHandler final {
public:
  /** Handler table size: record type ids 0..T_PROGRAM_CALL (8..15 reserved, no handler). */
  static constexpr std::size_t kNumTxTypes = Ledger::T_PROGRAM_CALL + 1;

  RecordHandler();
  ~RecordHandler() = default;

  RecordHandler(const RecordHandler&) = delete;
  RecordHandler& operator=(const RecordHandler&) = delete;
  RecordHandler(RecordHandler&&) = delete;
  RecordHandler& operator=(RecordHandler&&) = delete;

  /** Get handler for a ledger record type id (below kNumTxTypes). */
  ITxHandler* get(std::size_t type);
  const ITxHandler* get(std::size_t type) const;

  /**
   * Decode `rec`, dispatch to its tx handler, and return whether the tx is
   * indexed for `walletId`. Decode failure, unknown type, handler errors, or
   * a negative match all yield false.
   */
  bool matchesWalletForIndex(const Ledger::Record& rec, uint64_t walletId) const;

  /**
   * Decode `rec`, dispatch to its handler, and return getSignerAccountId.
   * Decode / missing-handler use the same codes as applyBuffer. Handler
   * failures are reported as E_TX_SIGNATURE with the same message prefix as
   * Chain::validateTxSignatures.
   */
  chain_tx::Roe<uint64_t> getSignerAccountId(const Ledger::Record& rec, uint64_t slotLeaderId) const;

  /**
   * Serialized user-account metadata blob from a single record, if this record
   * updates the given non-genesis account (new user / user update / renewal).
   */
  std::optional<std::string> getUserAccountMeta(const Ledger::Record& rec, uint64_t accountId) const;

  /**
   * Serialized genesis checkpoint metadata from a single record, if applicable
   * (genesis on block 0, config meta, or genesis renewal).
   */
  std::optional<std::string> getGenesisAccountMeta(const Ledger::Record& rec, const Ledger::Block& block) const;

  /**
   * If this record participates in idempotency rules, return (walletId,
   * idempotentId). Decode failure or non-participating types yield nullopt
   * without error (scan skips the record).
   */
  chain_tx::Roe<std::optional<std::pair<uint64_t, uint64_t>>> getIdempotencyKey(const Ledger::Record& rec) const;

  /**
   * Billable (pre-free-tier) custom-meta size for fee calculation.
   *
   * This is tx-type aware (e.g. serialized user account meta in tx.meta).
   */
  chain_tx::Roe<size_t> getBillableCustomMetaSizeForFee(const BlockChainConfig& config,
                                                        const Ledger::TypedTx& tx) const;

  /**
   * Decode `rec`, dispatch to its handler, and run applyBuffer. Mirrors
   * Chain's decode / handler-not-registered errors. Both apply paths refuse a
   * record the account's own keys sign while its recovery is announced
   * (the account is frozen: projects/account-recovery).
   */
  chain_tx::Roe<void> applyBuffer(const Ledger::Record& rec, AccountBuffer& bank, const BufferApplyContext& ctx) const;

  /**
   * Decode `rec`, dispatch to its handler, and run applyBlock. Same error
   * mapping as applyBuffer.
   */
  chain_tx::Roe<void> applyBlock(const Ledger::Record& rec, AccountBuffer& bank, const BlockApplyContext& ctx) const;

  /** Set per-handler logger names (optional). */
  void redirectLoggers(const std::string& baseName);

private:
  /** Decode record and resolve its handler (shared by apply/signer paths). */
  chain_tx::Roe<std::pair<const ITxHandler*, Ledger::TypedTx>> decodeWithHandler(const Ledger::Record& rec) const;

  /**
   * A record its account's own keys sign (a transfer, an account creation or
   * update, a miner registration or revocation, a program account's creation
   * or a call), refused while that account has a recovery announced. `bank`
   * first, then `committed`.
   */
  chain_tx::Roe<void> checkNotFrozen(const Ledger::Record& rec, const ITxHandler& handler, const Ledger::TypedTx& tx,
                                     const AccountBuffer& bank, const AccountBuffer& committed) const;

  std::array<std::unique_ptr<ITxHandler>, kNumTxTypes> handlers_{};
};

/**
 * The least fee `tx` may carry under `config`, by the validators' rules (from a handler table of its
 * own): the fee for its billable metadata, and — for a new account after genesis (`afterGenesis`),
 * a program account included — the config's flat newAccountFee. For a T_PROGRAM_CALL this is the
 * size fee on the transaction as given, without what the call's chain owes (its methods' costs, the
 * accounts it creates): those are known once it has run. For tools building transactions.
 */
chain_tx::Roe<uint64_t> minimumFeeFor(const BlockChainConfig& config, const Ledger::TypedTx& tx,
                                      bool afterGenesis = true);

} // namespace pp::ledger
