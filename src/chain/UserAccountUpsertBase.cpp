#include "chain/UserAccountUpsertBase.h"

#include "ledger/chain/AccountBuffer.h"
#include "ledger/chain/AccountPolicy.h"
#include "ledger/chain/ErrorCodes.h"
#include "ledger/chain/TxFees.h"
#include "ledger/chain/TxLedgerMeta.h"
#include "ledger/client/Client.h"
#include "ledger/ledger/ProgramAccount.h"

#include <optional>
#include <string>

namespace pp::ledger {

chain_tx::Roe<void> UserAccountUpsertBase::applyUserUpdateBlockCommon(const Ledger::TxUserUpdate& tx,
                                                                      AccountBuffer& bank, const BlockApplyContext& c,
                                                                      UpsertKind kind) const {
  // User-signed updates must carry a non-zero id (0 would skip replay
  // protection). Chain-generated renewals: their id is always 0 and
  // validateAccountRenewals bounds them per block instead.
  if (auto idem =
          validateIdempotencyUsingContext(c.ctx, tx.idempotentId, tx.walletId, tx.validationTsMin, tx.validationTsMax,
                                          c.blockSlot, c.admissionMode, kind == UpsertKind::Update);
      !idem) {
    return idem;
  }
  return applyUserAccountUpsert(tx, c.ctx, bank, c.blockId, false, c.admissionMode, kind);
}

chain_tx::Roe<void> UserAccountUpsertBase::applyUserUpdateBufferCommon(const Ledger::TxUserUpdate& tx,
                                                                       AccountBuffer& bank, const BufferApplyContext& c,
                                                                       UpsertKind kind) const {
  if (auto idem =
          validateIdempotencyUsingContext(c.ctx, tx.idempotentId, tx.walletId, tx.validationTsMin, tx.validationTsMax,
                                          c.effectiveSlot, c.admissionMode, kind == UpsertKind::Update);
      !idem) {
    return idem;
  }

  if (auto seeded = chain_tx::seedCommittedAccount(bank, c.ctx.bank, tx.walletId); !seeded) {
    return seeded;
  }
  if (tx.walletId != AccountBuffer::ID_FEE) {
    if (auto seeded = chain_tx::seedFeeAccountIfNeeded(bank, c.ctx.bank, tx.fee); !seeded) {
      return seeded;
    }
  }

  // Preserve existing semantics: buffer-path user-update applies in Full mode.
  return applyUserAccountUpsert(tx, c.ctx, bank, c.blockId, true, chain_block::BlockAdmissionMode::Full, kind);
}

chain_tx::Roe<void> UserAccountUpsertBase::applyUserAccountUpsert(const Ledger::TxUserUpdate& tx, const TxContext& ctx,
                                                                  AccountBuffer& bank, uint64_t blockId,
                                                                  bool isBufferMode,
                                                                  chain_block::BlockAdmissionMode admissionMode,
                                                                  UpsertKind kind) const {
  if (kind == UpsertKind::SystemRenewal) {
    if (tx.fee != 0) {
      return chain_tx::TxError(chain_err::E_TX_VALIDATION,
                               "System account renewal must be fee-free: " + std::to_string(tx.walletId));
    }
  } else if (chain_block::admissionTxStrict(admissionMode) && kind == UpsertKind::Renewal) {
    // The slot leader signs a renewal, not the account: the fee is the chain's renewal fee, never the
    // leader's choice, and only an account that covers it is renewed (else it is ended, T_END_USER).
    if (!ctx.optChainConfig.has_value() || !ctx.fnAccountMetaForRecord.has_value()) {
      return chain_tx::TxError(chain_err::E_INTERNAL, "Chain config required for Full-mode renewal fee validation");
    }
    auto due = chain_tx::calculateMinimumFeeForAccountMeta(ctx.ledger, ctx.optChainConfig.value(), bank, tx.walletId,
                                                           ctx.fnAccountMetaForRecord->fnUser,
                                                           ctx.fnAccountMetaForRecord->fnGenesis);
    if (!due) {
      return due.error();
    }
    if (tx.fee != due.value()) {
      return chain_tx::TxError(chain_err::E_TX_FEE, "Renewal of account " + std::to_string(tx.walletId) +
                                                        " must carry its renewal fee " + std::to_string(due.value()) +
                                                        ", not " + std::to_string(tx.fee));
    }
    // A program account pays only from its native balance above what it holds back (projects/programs).
    auto renewing = bank.getAccount(tx.walletId);
    if (!renewing || chain_tx::balanceForRenewal(renewing.value()) < tx.fee) {
      return chain_tx::TxError(chain_err::E_TX_TRANSFER, "Account " + std::to_string(tx.walletId) +
                                                             " cannot pay its renewal fee (it is ended instead)");
    }
  } else if (chain_block::admissionTxStrict(admissionMode)) {
    if (auto feeGate =
            chain_tx::requireMinimumFee(ctx.optChainConfig, ctx.fnBillableCustomMetaSizeForFee, Ledger::TypedTx(tx),
                                        tx.fee, "Chain config required for Full-mode user-update fee validation",
                                        "User update transaction fee below minimum: ");
        !feeGate) {
      return feeGate;
    }
  }

  const std::string deserializeError = "Failed to deserialize user meta for account " + std::to_string(tx.walletId) +
                                       ": " + std::to_string(tx.meta.size()) + " bytes";
  auto userAccountRoe = kind == UpsertKind::Renewal ? loadProgramAccountRenewal(tx.meta) : std::nullopt;
  if (!userAccountRoe) {
    auto loaded = chain_tx::loadAndValidateUserAccountMeta(
        tx.meta, ctx.crypto, bank, isBufferMode ? &ctx.bank : nullptr, tx.walletId, deserializeError,
        chain_block::admissionTxStrict(admissionMode));
    if (!loaded) {
      return loaded.error();
    }
    userAccountRoe = std::move(loaded.value());
  }
  Client::UserAccount userAccount = std::move(*userAccountRoe);

  auto bufferAccountResult = bank.getAccount(tx.walletId);
  if (!bufferAccountResult) {
    if (chain_block::admissionTxStrict(admissionMode)) {
      return chain_tx::TxError(chain_err::E_ACCOUNT_NOT_FOUND,
                               "User account not found in buffer: " + std::to_string(tx.walletId));
    }
  } else if (kind == UpsertKind::Update) {
    // The balances are the chain's: they move while the account's holders sign (transfers in,
    // renewals, its own issuing). An update replaces the keys, key type and meta; the fee comes out
    // of the native balance held now. The balances it carries are not used.
    auto balances = bufferAccountResult.value().wallet.mBalances;
    int64_t& native = balances[AccountBuffer::ID_GENESIS];
    if (native < 0 || static_cast<uint64_t>(native) < tx.fee) {
      return chain_tx::TxError(chain_err::E_TX_TRANSFER,
                               "Account " + std::to_string(tx.walletId) + " cannot pay the update's fee");
    }
    native -= static_cast<int64_t>(tx.fee);
    userAccount.wallet.mBalances = std::move(balances);
  } else {
    auto balanceVerifyResult = bank.verifyBalance(tx.walletId, 0, tx.fee, userAccount.wallet.mBalances);
    if (!balanceVerifyResult) {
      return chain_tx::TxError(chain_err::E_TX_VALIDATION, balanceVerifyResult.error().message);
    }
  }
  if (bufferAccountResult) {
    // Miner state is chain-owned: an update or renewal carries it unchanged (only
    // T_MINER_REGISTER / T_MINER_REVOKE and block apply change it).
    if (userAccount.wallet.miner != bufferAccountResult.value().wallet.miner) {
      return chain_tx::TxError(chain_err::E_TX_VALIDATION,
                               "Account update cannot change miner state: " + std::to_string(tx.walletId));
    }
    // `pledgedTo` is reserved (projects/programs PG048): carried as held, so it stays 0.
    if (userAccount.wallet.pledgedTo != bufferAccountResult.value().wallet.pledgedTo) {
      return chain_tx::TxError(chain_err::E_TX_VALIDATION,
                               "Account update cannot change a pledge: " + std::to_string(tx.walletId));
    }
    // The domain is chain-owned (projects/domains): carried as held.
    if (userAccount.wallet.domain != bufferAccountResult.value().wallet.domain) {
      return chain_tx::TxError(chain_err::E_TX_VALIDATION,
                               "An account's domain is given once and never changed: " + std::to_string(tx.walletId));
    }
    // Recovery (projects/account-recovery): the recovery set stands above the account's keys. They
    // name the first one; after that only the set changes itself (T_ACCOUNT_RECOVERY), and every
    // update or renewal carries the recovery as the chain holds it.
    const Client::AccountRecovery& held = bufferAccountResult.value().wallet.recovery;
    if (kind == UpsertKind::Update && !held.hasSet()) {
      if (auto valid = chain_tx::validateRecoverySet(userAccount.wallet.recovery, tx.walletId, ctx.optChainConfig);
          !valid) {
        return valid;
      }
    } else if (userAccount.wallet.recovery != held) {
      return chain_tx::TxError(
          chain_err::E_TX_VALIDATION,
          std::string(kind == UpsertKind::Update ? "Only its recovery set changes" : "Renewal cannot change") +
              " the recovery of account " + std::to_string(tx.walletId));
    }
    if (kind != UpsertKind::Update && chain_block::admissionTxStrict(admissionMode)) {
      if (auto kept = checkRenewalKeepsAccount(userAccount, bufferAccountResult.value()); !kept) {
        return kept;
      }
    }
  }

  if (auto replaced = chain_tx::replaceAccount(bank, tx.walletId, blockId, userAccount.wallet, userAccount.meta,
                                               "Failed to add user account to buffer: ");
      !replaced) {
    return replaced;
  }

  return chain_tx::creditFeeToFeeAccount(bank, tx.fee, "Failed to credit fee to fee account: ");
}

std::optional<Client::UserAccount> UserAccountUpsertBase::loadProgramAccountRenewal(const std::string& meta) {
  Client::UserAccount account;
  if (!account.ltsFromString(meta) || !ProgramAccount::isAttachment(account.meta)) {
    return std::nullopt;
  }
  // A program account has no keys: nothing signs for it, only its program moves what it holds. Its
  // state is read when the account is written (replaceAccount), and refused there if it does not read.
  if (!account.wallet.publicKeys.empty() || account.wallet.minSignatures != 0) {
    return std::nullopt;
  }
  return account;
}

chain_tx::Roe<void> UserAccountUpsertBase::checkRenewalKeepsAccount(const Client::UserAccount& carried,
                                                                    const AccountBuffer::Account& held) const {
  // The slot leader signs renewals: it may re-record an account, never choose any of it — every
  // wallet field (the balances are verifyBalance's) and the meta.
  const std::string who = std::to_string(held.id);
  if (auto changed = chain_tx::renewalChangedWalletField(carried.wallet, held.wallet)) {
    return chain_tx::TxError(chain_err::E_TX_VALIDATION,
                             "Renewal cannot change the " + *changed + " of account " + who);
  }
  // The meta in force is the one the account's last write recorded (what renewal builds from); the
  // account holds its hash (B031), so no block read is needed.
  if (AccountBuffer::attachmentHashOf(carried.meta) != held.attachmentHash) {
    return chain_tx::TxError(chain_err::E_TX_VALIDATION, "Renewal cannot change the meta of account " + who);
  }
  return {};
}

} // namespace pp::ledger
