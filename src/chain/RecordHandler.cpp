#include "ledger/chain/RecordHandler.h"
#include "ledger/chain/TxFees.h"

#include <limits>
#include <variant>

#include "ledger/chain/ErrorCodes.h"
#include "chain/BeaconCertTxHandler.h"
#include "chain/BeaconSeedTxHandler.h"
#include "chain/RecoveryTxHandler.h"
#include "chain/AccountRecoveryTxHandler.h"
#include "chain/DomainAssignTxHandler.h"
#include "chain/ImportTxHandler.h"
#include "chain/ConfigTxHandler.h"
#include "chain/DefaultTxHandler.h"
#include "chain/EndUserTxHandler.h"
#include "chain/MinerTxHandler.h"
#include "chain/GenesisTxHandler.h"
#include "chain/NewUserTxHandler.h"
#include "chain/ProgramTxHandler.h"
#include "chain/RenewalTxHandler.h"
#include "chain/UserUpdateTxHandler.h"

namespace pp::ledger {

RecordHandler::RecordHandler() {
  auto install = [this](std::size_t type, std::unique_ptr<ITxHandler> handler) {
    handlers_[type] = std::move(handler);
  };

  install(Ledger::T_GENESIS, std::make_unique<GenesisTxHandler>());
  install(Ledger::T_CONFIG, std::make_unique<ConfigTxHandler>());
  install(Ledger::T_NEW_USER, std::make_unique<NewUserTxHandler>());
  install(Ledger::T_USER_UPDATE, std::make_unique<UserUpdateTxHandler>());
  install(Ledger::T_DEFAULT, std::make_unique<DefaultTxHandler>());
  install(Ledger::T_RENEWAL, std::make_unique<RenewalTxHandler>());
  install(Ledger::T_END_USER, std::make_unique<EndUserTxHandler>());
  install(Ledger::T_MINER_REGISTER, std::make_unique<MinerTxHandler>(MinerTxHandler::Kind::Register));
  install(Ledger::T_MINER_REVOKE, std::make_unique<MinerTxHandler>(MinerTxHandler::Kind::Revoke));
  install(Ledger::T_MINER_PRODUCER_KEY, std::make_unique<MinerTxHandler>(MinerTxHandler::Kind::ProducerKey));
  install(Ledger::T_BEACON_CERT, std::make_unique<BeaconCertTxHandler>());
  install(Ledger::T_RECOVERY, std::make_unique<RecoveryTxHandler>());
  install(Ledger::T_IMPORT, std::make_unique<ImportTxHandler>());
  install(Ledger::T_ACCOUNT_RECOVERY, std::make_unique<AccountRecoveryTxHandler>());
  install(Ledger::T_DOMAIN_ASSIGN, std::make_unique<DomainAssignTxHandler>());
  install(Ledger::T_BEACON_SEED, std::make_unique<BeaconSeedTxHandler>());
  install(Ledger::T_PROGRAM_CREATE, std::make_unique<ProgramCreateTxHandler>());
  install(Ledger::T_PROGRAM_CALL, std::make_unique<ProgramCallTxHandler>());
}

ITxHandler* RecordHandler::get(std::size_t type) {
  return type < handlers_.size() ? handlers_[type].get() : nullptr;
}

const ITxHandler* RecordHandler::get(std::size_t type) const {
  return type < handlers_.size() ? handlers_[type].get() : nullptr;
}

chain_tx::Roe<std::pair<const ITxHandler*, Ledger::TypedTx>> RecordHandler::decodeWithHandler(
    const Ledger::Record& rec) const {
  auto typedRoe = rec.decode();
  if (!typedRoe) {
    return chain_tx::TxError(chain_err::E_INVALID_ARGUMENT,
                             "Invalid packed transaction payload: " + typedRoe.error().message);
  }
  const ITxHandler* handler = get(rec.type);
  if (!handler) {
    return chain_tx::TxError(chain_err::E_INTERNAL,
                             "Transaction handler not registered for type " + std::to_string(rec.type));
  }
  return std::make_pair(handler, typedRoe.value());
}

bool RecordHandler::matchesWalletForIndex(const Ledger::Record& rec, uint64_t walletId) const {
  auto typedRoe = rec.decode();
  if (!typedRoe) {
    return false;
  }
  const ITxHandler* handler = get(rec.type);
  if (!handler) {
    return false;
  }
  auto matchRoe = handler->matchesWalletForIndex(typedRoe.value(), walletId);
  return matchRoe && matchRoe.value();
}

chain_tx::Roe<uint64_t> RecordHandler::getSignerAccountId(const Ledger::Record& rec, uint64_t slotLeaderId) const {
  auto decoded = decodeWithHandler(rec);
  if (!decoded) {
    return decoded.error();
  }
  auto signerRoe = decoded.value().first->getSignerAccountId(decoded.value().second, slotLeaderId);
  if (!signerRoe) {
    return chain_tx::TxError(chain_err::E_TX_SIGNATURE,
                             "Failed to resolve signer account id: " + signerRoe.error().message);
  }
  return signerRoe.value();
}

chain_tx::Roe<void> RecordHandler::applyBuffer(const Ledger::Record& rec, AccountBuffer& bank,
                                               const BufferApplyContext& ctx) const {
  auto decoded = decodeWithHandler(rec);
  if (!decoded) {
    return decoded.error();
  }
  if (auto open = checkNotFrozen(rec, *decoded.value().first, decoded.value().second, bank, ctx.ctx.bank); !open) {
    return open;
  }
  BufferApplyContext withRecord = ctx;
  withRecord.record = &rec;
  return decoded.value().first->applyBuffer(decoded.value().second, bank, withRecord);
}

chain_tx::Roe<void> RecordHandler::applyBlock(const Ledger::Record& rec, AccountBuffer& bank,
                                              const BlockApplyContext& ctx) const {
  auto decoded = decodeWithHandler(rec);
  if (!decoded) {
    return decoded.error();
  }
  if (auto open = checkNotFrozen(rec, *decoded.value().first, decoded.value().second, bank, ctx.ctx.bank); !open) {
    return open;
  }
  BlockApplyContext withRecord = ctx;
  withRecord.record = &rec;
  return decoded.value().first->applyBlock(decoded.value().second, bank, withRecord);
}

chain_tx::Roe<void> RecordHandler::checkNotFrozen(const Ledger::Record& rec, const ITxHandler& handler,
                                                  const Ledger::TypedTx& tx, const AccountBuffer& bank,
                                                  const AccountBuffer& committed) const {
  switch (rec.type) {
    case Ledger::T_DEFAULT:
    case Ledger::T_NEW_USER:
    case Ledger::T_USER_UPDATE:
    case Ledger::T_MINER_REGISTER:
    case Ledger::T_MINER_REVOKE:
    case Ledger::T_MINER_PRODUCER_KEY:
    case Ledger::T_PROGRAM_CREATE:
    case Ledger::T_PROGRAM_CALL:
      break;
    default: // signed by a leader, a recovery set, the admin set, or not at all
      return {};
  }
  auto signer = handler.getSignerAccountId(tx, 0);
  if (!signer) {
    return {}; // the handler reports it
  }
  auto account = bank.getAccount(signer.value());
  if (!account) {
    account = committed.getAccount(signer.value());
  }
  if (account && account.value().wallet.recovery.pending) {
    return chain_tx::TxError(chain_err::E_TX_VALIDATION,
                             "Account " + std::to_string(signer.value()) +
                                 " is frozen: its recovery set announced new keys, taking over at epoch " +
                                 std::to_string(account.value().wallet.recovery.applyEpoch));
  }
  return {};
}

void RecordHandler::redirectLoggers(const std::string& baseName) {
  for (std::size_t i = 0; i < handlers_.size(); ++i) {
    if (!handlers_[i]) {
      continue;
    }
    handlers_[i]->redirectLogger(baseName + ".TxHandler." + std::to_string(i));
  }
}

std::optional<std::string> RecordHandler::getUserAccountMeta(const Ledger::Record& rec, uint64_t accountId) const {
  auto typedRoe = rec.decode();
  if (!typedRoe) {
    return std::nullopt;
  }
  const ITxHandler* handler = get(rec.type);
  if (!handler) {
    return std::nullopt;
  }
  return handler->getUserAccountMetaForTx(typedRoe.value(), accountId);
}

chain_tx::Roe<std::optional<std::pair<uint64_t, uint64_t>>> RecordHandler::getIdempotencyKey(
    const Ledger::Record& rec) const {
  auto typedRoe = rec.decode();
  if (!typedRoe) {
    return std::optional<std::pair<uint64_t, uint64_t>>{};
  }
  if (rec.type >= kNumTxTypes) {
    return std::optional<std::pair<uint64_t, uint64_t>>{};
  }
  const ITxHandler* handler = get(rec.type);
  if (!handler) {
    return std::optional<std::pair<uint64_t, uint64_t>>{};
  }
  return handler->getIdempotencyKey(typedRoe.value());
}

std::optional<std::string> RecordHandler::getGenesisAccountMeta(const Ledger::Record& rec,
                                                                const Ledger::Block& block) const {
  auto typedRoe = rec.decode();
  if (!typedRoe) {
    return std::nullopt;
  }
  const ITxHandler* handler = get(rec.type);
  if (!handler) {
    return std::nullopt;
  }
  return handler->getGenesisAccountMetaForTx(typedRoe.value(), block);
}

chain_tx::Roe<size_t> RecordHandler::getBillableCustomMetaSizeForFee(const BlockChainConfig& config,
                                                                     const Ledger::TypedTx& tx) const {
  const auto type = static_cast<std::size_t>(Ledger::typeOf(tx));
  const ITxHandler* handler = get(type);
  if (!handler) {
    return chain_tx::TxError(chain_err::E_INTERNAL,
                             "Transaction handler not registered for type " + std::to_string(type));
  }
  return handler->getBillableCustomMetaSizeForFee(config, tx);
}

chain_tx::Roe<uint64_t> minimumFeeFor(const BlockChainConfig& config, const Ledger::TypedTx& tx, bool afterGenesis) {
  static const RecordHandler handler;
  auto fee = chain_tx::calculateMinimumFeeForTransaction(config, tx,
                                                         [](const BlockChainConfig& cfg, const Ledger::TypedTx& t) {
                                                           return handler.getBillableCustomMetaSizeForFee(cfg, t);
                                                         });
  if (!fee || !afterGenesis ||
      !(std::holds_alternative<Ledger::TxNewUser>(tx) || std::holds_alternative<Ledger::TxProgramCreate>(tx))) {
    return fee;
  }
  // NewUserTxHandler, ProgramCreateTxHandler: an account created after genesis also pays the flat newAccountFee.
  if (config.newAccountFee > std::numeric_limits<uint64_t>::max() - fee.value()) {
    return chain_tx::TxError(chain_err::E_TX_VALIDATION, "New account fee overflows");
  }
  return fee.value() + config.newAccountFee;
}

} // namespace pp::ledger
