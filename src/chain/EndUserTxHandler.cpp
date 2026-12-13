#include "chain/EndUserTxHandler.h"
#include "ledger/chain/AccountBuffer.h"
#include "ledger/chain/AccountPolicy.h"
#include "ledger/chain/ErrorCodes.h"
#include "ledger/chain/TxFees.h"
#include "chain/TxTyped.h"

#include <variant>

namespace pp::ledger {

chain_tx::Roe<uint64_t> EndUserTxHandler::getSignerAccountId(const Ledger::TypedTx& tx, uint64_t slotLeaderId) const {
  auto pRoe = chain_tx::expectTx<Ledger::TxEndUser>(tx, "getSignerAccountId", "TxEndUser");
  if (!pRoe) {
    return pRoe.error();
  }
  return slotLeaderId != 0 ? slotLeaderId : pRoe.value()->walletId;
}

chain_tx::Roe<bool> EndUserTxHandler::matchesWalletForIndex(const Ledger::TypedTx& tx, uint64_t walletId) const {
  auto pRoe = chain_tx::expectTx<Ledger::TxEndUser>(tx, "matchesWalletForIndex", "TxEndUser");
  if (!pRoe) {
    return pRoe.error();
  }
  return pRoe.value()->walletId == walletId;
}

chain_tx::Roe<std::optional<uint64_t>> EndUserTxHandler::getRenewalAccountIdIfAny(const Ledger::TypedTx& tx) const {
  auto pRoe = chain_tx::expectTx<Ledger::TxEndUser>(tx, "getRenewalAccountIdIfAny", "TxEndUser");
  if (!pRoe) {
    return pRoe.error();
  }
  return std::optional<uint64_t>(pRoe.value()->walletId);
}

chain_tx::Roe<void> EndUserTxHandler::applyBuffer(const Ledger::TypedTx& tx, AccountBuffer& bank,
                                                  const BufferApplyContext& c) const {
  auto pRoe = chain_tx::expectTx<Ledger::TxEndUser>(tx, "applyBuffer", "TxEndUser");
  if (!pRoe) {
    return pRoe.error();
  }
  const auto* p = pRoe.value();
  if (auto seeded = chain_tx::seedCommittedAccount(bank, c.ctx.bank, p->walletId); !seeded) {
    return seeded;
  }
  // Where its balances go, as the block will see it: an account this draft ended is gone.
  const uint64_t to = destinationOf(bank.getAccount(p->walletId).value(),
                                    [&](uint64_t id) { return bank.heldOrCommitted(c.ctx.bank, id); });
  if (auto seeded = chain_tx::seedCommittedAccount(bank, c.ctx.bank, to); !seeded) {
    return seeded;
  }
  if (auto ended = applyEndUser(*p, c.ctx, bank, chain_block::BlockAdmissionMode::Full); !ended) {
    return ended;
  }
  bank.markEndedInDraft(p->walletId);
  return {};
}

chain_tx::Roe<void> EndUserTxHandler::applyBlock(const Ledger::TypedTx& tx, AccountBuffer& bank,
                                                 const BlockApplyContext& c) const {
  auto pRoe = chain_tx::expectTx<Ledger::TxEndUser>(tx, "applyBlock", "TxEndUser");
  if (!pRoe) {
    return pRoe.error();
  }
  return applyEndUser(*pRoe.value(), c.ctx, bank, c.admissionMode);
}

std::string EndUserTxHandler::writtenOffMeta(const std::map<uint64_t, int64_t>& balances, uint64_t to) {
  return utl::binaryPack(WrittenOff{balances, to});
}

uint64_t EndUserTxHandler::destinationOf(const AccountBuffer::Account& account,
                                         const std::function<bool(uint64_t)>& exists) {
  if (!account.program) {
    return AccountIds::ID_RECYCLE;
  }
  const uint64_t onEnd = account.program->onEnd;
  return onEnd != account.id && exists(onEnd) ? onEnd : AccountIds::ID_RECYCLE;
}

chain_tx::Roe<void> EndUserTxHandler::applyEndUser(const Ledger::TxEndUser& tx, const TxContext& ctx,
                                                   AccountBuffer& bank,
                                                   chain_block::BlockAdmissionMode admissionMode) const {
  if (tx.fee != 0) {
    return chain_tx::TxError(chain_err::E_TX_VALIDATION, "User end transaction must have fee 0");
  }

  if (!ctx.optChainConfig.has_value()) {
    return chain_tx::TxError(chain_err::E_INTERNAL, "Chain config required for end-user minimum fee check");
  }

  if (AccountIds::isSystemAccount(tx.walletId)) {
    return chain_tx::TxError(chain_err::E_TX_VALIDATION,
                             "System account " + std::to_string(tx.walletId) + " cannot be terminated");
  }

  auto writtenOff = utl::binaryUnpack<WrittenOff>(tx.meta);
  if (!writtenOff || utl::binaryPack(writtenOff.value()) != tx.meta) {
    return chain_tx::TxError(chain_err::E_TX_VALIDATION,
                             "User end transaction must carry the account's balances and where they go");
  }
  const uint64_t to = writtenOff.value().to;
  if (to == tx.walletId || to >= AccountIds::ID_LIMIT) {
    return chain_tx::TxError(chain_err::E_TX_VALIDATION, "An ended account's balances go to another account");
  }

  const bool strict = chain_block::admissionTxStrict(admissionMode);
  if (!bank.hasAccount(tx.walletId)) {
    if (strict) {
      return chain_tx::TxError(chain_err::E_ACCOUNT_NOT_FOUND,
                               "User account not found: " + std::to_string(tx.walletId));
    }
    // Warming up (beacon-authority ba5b): the account is not held; its balances, as the record
    // carries them, still reach the destination if that is held.
    return creditHeld(bank, to, writtenOff.value().balances);
  }
  const AccountBuffer::Account account = bank.getAccount(tx.walletId).value();

  // The record carries exactly the balances written off (checked while warming up too: a
  // mismatch means this node's state diverged).
  if (account.wallet.mBalances != writtenOff.value().balances) {
    return chain_tx::TxError(chain_err::E_TX_VALIDATION,
                             "User end transaction must carry the account's balances: " + std::to_string(tx.walletId));
  }

  if (strict) {
    // The slot leader signs the record: where the balances go is the chain's rule, never its choice.
    const uint64_t expected = destinationOf(account, [&](uint64_t id) { return bank.hasAccount(id); });
    if (to != expected) {
      return chain_tx::TxError(chain_err::E_TX_VALIDATION, "The balances of account " + std::to_string(tx.walletId) +
                                                               " go to account " + std::to_string(expected) +
                                                               " when it ends, not " + std::to_string(to));
    }
    if (auto belowFee = checkCannotPayRenewal(tx, ctx, bank); !belowFee) {
      return belowFee;
    }
  }

  if (!bank.hasAccount(to) && !strict) {
    bank.remove(tx.walletId); // warming up: the destination arrives with its own renewal
    return {};
  }
  auto writeOffResult = bank.writeOff(tx.walletId, to);
  if (!writeOffResult) {
    return chain_tx::TxError(chain_err::E_INTERNAL_BUFFER,
                             "Failed to write off user account: " + writeOffResult.error().message);
  }

  return {};
}

chain_tx::Roe<void> EndUserTxHandler::checkCannotPayRenewal(const Ledger::TxEndUser& tx, const TxContext& ctx,
                                                            const AccountBuffer& bank) const {
  if (!ctx.fnAccountMetaForRecord.has_value()) {
    return chain_tx::TxError(chain_err::E_INTERNAL, "Account meta extractors not configured on TxContext");
  }
  const auto& metaFns = *ctx.fnAccountMetaForRecord;
  auto minimumFeeResult = chain_tx::calculateMinimumFeeForAccountMeta(ctx.ledger, ctx.optChainConfig.value(), bank,
                                                                      tx.walletId, metaFns.fnUser, metaFns.fnGenesis);
  if (!minimumFeeResult) {
    return minimumFeeResult.error();
  }
  const uint64_t minFeePerTransaction = minimumFeeResult.value();
  // A program account pays rent only from its native balance above what it holds back.
  if (chain_tx::balanceForRenewal(bank.getAccount(tx.walletId).value()) >= minFeePerTransaction) {
    return chain_tx::TxError(
        chain_err::E_TX_VALIDATION,
        "User account must have less than " + std::to_string(minFeePerTransaction) + " balance in ID_GENESIS token");
  }
  return {};
}

chain_tx::Roe<void> EndUserTxHandler::creditHeld(AccountBuffer& bank, uint64_t to,
                                                 const std::map<uint64_t, int64_t>& balances) {
  if (!bank.hasAccount(to)) {
    return {};
  }
  for (const auto& [tokenId, amount] : balances) {
    if (amount <= 0) {
      continue; // as writeOff: only positive balances move
    }
    if (auto credited = bank.depositBalance(to, tokenId, amount); !credited) {
      return chain_tx::TxError(chain_err::E_TX_TRANSFER, "Ended account: " + credited.error().message);
    }
  }
  return {};
}

} // namespace pp::ledger
