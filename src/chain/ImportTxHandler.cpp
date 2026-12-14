#include "chain/ImportTxHandler.h"
#include "ledger/chain/AccountBuffer.h"
#include "ledger/chain/AccountPolicy.h"
#include "ledger/ledger/AccountIds.h"
#include "ledger/chain/ErrorCodes.h"
#include "chain/TxTyped.h"
#include "ledger/common/BinaryPack.hpp"

#include <algorithm>

namespace pp::ledger {

chain_tx::Roe<uint64_t> ImportTxHandler::getSignerAccountId(const Ledger::TypedTx& tx,
                                                            uint64_t /*slotLeaderId*/) const {
  // Never consulted: an import is unsigned (Chain::validateTxSignatures).
  auto pRoe = chain_tx::expectTx<Ledger::TxImport>(tx, "getSignerAccountId", "TxImport");
  if (!pRoe) {
    return pRoe.error();
  }
  return pRoe.value()->walletId;
}

chain_tx::Roe<bool> ImportTxHandler::matchesWalletForIndex(const Ledger::TypedTx& tx, uint64_t walletId) const {
  auto pRoe = chain_tx::expectTx<Ledger::TxImport>(tx, "matchesWalletForIndex", "TxImport");
  if (!pRoe) {
    return pRoe.error();
  }
  return pRoe.value()->walletId == walletId;
}

chain_tx::Roe<void> ImportTxHandler::applyBuffer(const Ledger::TypedTx& /*tx*/, AccountBuffer& /*bank*/,
                                                 const BufferApplyContext& /*c*/) const {
  return chain_tx::TxError(chain_err::E_TX_VALIDATION, "An import is written by the importing genesis, never pooled");
}

chain_tx::Roe<StateSnapshot::Account> ImportTxHandler::decodeAccount(const Ledger::TxImport& tx) {
  if (tx.fee != 0) {
    return chain_tx::TxError(chain_err::E_TX_VALIDATION, "An import has fee 0");
  }
  auto account = utl::binaryUnpack<StateSnapshot::Account>(tx.meta);
  if (!account) {
    return chain_tx::TxError(chain_err::E_INTERNAL_DESERIALIZE, "Invalid imported account: " + account.error().message);
  }
  if (account.value().id != tx.walletId) {
    return chain_tx::TxError(chain_err::E_TX_VALIDATION, "An import's account is not its walletId");
  }
  return account.value();
}

Ledger::Record ImportTxHandler::makeRecord(const StateSnapshot::Account& account) {
  Ledger::TxImport tx;
  tx.walletId = account.id;
  tx.meta = utl::binaryPack(account);
  Ledger::Record record;
  record.type = Ledger::T_IMPORT;
  record.data = utl::binaryPack(tx);
  return record;
}

chain_tx::Roe<AccountBuffer::Account> ImportTxHandler::entering(const StateSnapshot::Account& old,
                                                                const ImportProgress& progress,
                                                                const BlockChainConfig& config, uint64_t blockId) {
  // A program account comes with its state (projects/programs).
  auto made = AccountBuffer::makeAccount(old.id, blockId, old.wallet, old.attachment);
  if (!made) {
    return chain_tx::TxError(chain_err::E_TX_VALIDATION, "Imported account: " + made.error().message);
  }
  AccountBuffer::Account account = std::move(made.value());
  // Slots and epochs of the old network mean nothing under the new genesis time.
  account.wallet.miner.lastProducedSlot = 0;
  account.wallet.miner.missedDue = 0;
  account.wallet.miner.autoDeregisteredEpoch = Client::MinerState::kNever;
  if (AccountIds::isSystemAccount(old.id)) {
    const auto keys = std::find_if(progress.systemKeys.begin(), progress.systemKeys.end(),
                                   [&](const SystemAccountKeys& k) { return k.id == old.id; });
    if (keys == progress.systemKeys.end()) {
      return chain_tx::TxError(chain_err::E_TX_VALIDATION,
                               "No keys for imported system account " + std::to_string(old.id));
    }
    account.wallet.publicKeys = keys->publicKeys;
    account.wallet.minSignatures = keys->minSignatures;
    // The re-genesis gives it new keys, vouched for by the admin set: the old network's recovery set
    // (and any announcement) would otherwise take the account back from them. The new keys name a new
    // set if they want one.
    account.wallet.recovery = {};
  }
  // A pending recovery's apply epoch counted the old network's epochs; the new one starts again at 0, so
  // kept as it is the takeover would wait about the old network's whole height again. It restarts its
  // delay from the new network's start (the import's slot 0): never sooner than the owner was promised,
  // at most one delay later. The announcement now dates from the import block.
  if (account.wallet.recovery.pending) {
    account.wallet.recovery.applyEpoch = chain_tx::recoveryApplyEpoch(config, 0, account.wallet.recovery.delaySeconds);
    account.wallet.recovery.announcedAt = blockId;
  }
  return account;
}

chain_tx::Roe<void> ImportTxHandler::applyBlock(const Ledger::TypedTx& tx, AccountBuffer& bank,
                                                const BlockApplyContext& c) const {
  auto pRoe = chain_tx::expectTx<Ledger::TxImport>(tx, "applyBlock", "TxImport");
  if (!pRoe) {
    return pRoe.error();
  }
  auto& progress = c.ctx.importProgress;
  if (!progress.has_value() || c.blockId == 0 || c.slotLeaderId != 0) {
    return chain_tx::TxError(chain_err::E_TX_VALIDATION, "An import outside an importing genesis's span");
  }
  auto old = decodeAccount(*pRoe.value());
  if (!old) {
    return old.error();
  }
  const auto& account = old.value();
  if (progress->complete()) {
    return chain_tx::TxError(chain_err::E_TX_VALIDATION, "More imports than the genesis announced");
  }
  if (progress->lastId.has_value() && account.id <= *progress->lastId) {
    return chain_tx::TxError(chain_err::E_TX_VALIDATION,
                             "Imports go by ascending account id: " + std::to_string(account.id) + " after " +
                                 std::to_string(*progress->lastId));
  }

  // The leaf as the old chain hashed it: the predecessor's state root checks them all.
  AccountBuffer::Account oldLeaf;
  oldLeaf.id = account.id;
  oldLeaf.wallet = account.wallet;
  oldLeaf.blockId = account.blockId;
  oldLeaf.attachmentHash = AccountBuffer::attachmentHashOf(account.attachment);
  AccountBuffer::setLeaves(progress->oldLeaves, oldLeaf);

  if (account.id == AccountBuffer::ID_GENESIS) {
    // The genesis record set its keys and attachment at block 0: only the balances come over.
    auto held = bank.getAccount(AccountBuffer::ID_GENESIS);
    if (!held) {
      return chain_tx::TxError(chain_err::E_ACCOUNT_NOT_FOUND, "No genesis account to import into");
    }
    AccountBuffer::Account genesis = held.value();
    genesis.wallet.mBalances = account.wallet.mBalances;
    bank.remove(AccountBuffer::ID_GENESIS);
    if (auto added = bank.add(genesis); !added) {
      return chain_tx::TxError(chain_err::E_INTERNAL_BUFFER,
                               "Failed to import the genesis account: " + added.error().message);
    }
  } else {
    if (!c.ctx.optChainConfig.has_value()) {
      return chain_tx::TxError(chain_err::E_STATE_INIT, "Chain config required for an import");
    }
    auto entered = entering(account, *progress, c.ctx.optChainConfig.value(), c.blockId);
    if (!entered) {
      return entered.error();
    }
    if (bank.hasAccount(account.id)) {
      return chain_tx::TxError(chain_err::E_TX_VALIDATION, "Account " + std::to_string(account.id) + " imported twice");
    }
    if (auto added = bank.add(entered.value()); !added) {
      return chain_tx::TxError(chain_err::E_INTERNAL_BUFFER,
                               "Failed to import account " + std::to_string(account.id) + ": " + added.error().message);
    }
  }
  ++progress->imported;
  progress->lastId = account.id;
  return {};
}

std::optional<std::string> ImportTxHandler::getUserAccountMetaForTx(const Ledger::TypedTx& tx,
                                                                    uint64_t accountId) const {
  const auto* p = std::get_if<Ledger::TxImport>(&tx);
  if (!p || accountId == AccountBuffer::ID_GENESIS || p->walletId != accountId) {
    return std::nullopt;
  }
  auto account = utl::binaryUnpack<StateSnapshot::Account>(p->meta);
  if (!account) {
    return std::nullopt;
  }
  Client::UserAccount user;
  user.wallet = account.value().wallet;
  user.meta = account.value().attachment;
  return user.ltsToString();
}

} // namespace pp::ledger
