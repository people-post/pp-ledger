#include "chain/ProgramTxHandler.h"

#include "chain/ProgramEngine.h"
#include "chain/TxTyped.h"
#include "ledger/chain/AccountPolicy.h"
#include "ledger/chain/ErrorCodes.h"
#include "ledger/chain/TxFees.h"

#include <algorithm>
#include <limits>
#include <string>

namespace pp::ledger {

namespace {

constexpr uint64_t kMaxAmount = static_cast<uint64_t>(std::numeric_limits<int64_t>::max());

/**
 * The bytes a call's size fee is on: its `meta` (the args), its `effects`, and 8 for each id it names
 * for a new account, made or not (PG051: an unused id is carried but never charged as an account).
 */
uint64_t billedBytesOf(const Ledger::TxProgramCall& call) {
  return call.meta.size() + call.effects.size() + 8 * static_cast<uint64_t>(call.newAccountIds.size());
}

using IdempotencyKey = std::optional<std::pair<uint64_t, uint64_t>>;

/** Programs are on in this network, and `signer` may use them. */
chain_tx::Roe<void> checkProgramsOpen(const TxContext& ctx, uint16_t type, uint64_t signer) {
  if (!ctx.optChainConfig.has_value()) {
    return chain_tx::TxError(chain_err::E_STATE_INIT, "Chain config required for a program transaction");
  }
  if (ctx.optChainConfig->programs.enabled.empty()) {
    return chain_tx::TxError(chain_err::E_TX_TYPE,
                             "Unknown transaction type " + std::to_string(type) + ": no program is on in this network");
  }
  // Genesis's balance is the supply it has yet to issue: what it paid a program would be minted.
  if (signer == AccountBuffer::ID_GENESIS) {
    return chain_tx::TxError(chain_err::E_TX_VALIDATION, "The genesis account uses no programs");
  }
  return {};
}

/**
 * The slot of the highest block below `blockId` whose `finalAt` is at or before `slotStart` (0 when
 * none is): `finalAt` never falls along the chain (FN007), so the final blocks are a prefix.
 */
chain_tx::Roe<uint64_t> finalizedSlotBelow(const Ledger& ledger, uint64_t blockId, int64_t slotStart) {
  const uint64_t first = ledger.getStartingBlockId();
  if (blockId <= first) {
    return uint64_t{0};
  }
  auto read = [&](uint64_t id) -> chain_tx::Roe<Ledger::Block> {
    auto node = ledger.readBlock(id);
    if (!node) {
      return chain_tx::TxError(chain_err::E_TX_PROGRAM,
                               "Block " + std::to_string(id) + " can't be read for finality: " + node.error().message);
    }
    return node.value().block;
  };
  auto lowest = read(first);
  if (!lowest) {
    return lowest.error();
  }
  if (lowest.value().finalAt > slotStart) {
    return uint64_t{0};
  }
  uint64_t lo = first, hi = blockId - 1;
  while (lo < hi) {
    const uint64_t mid = lo + (hi - lo + 1) / 2;
    auto b = read(mid);
    if (!b) {
      return b.error();
    }
    if (b.value().finalAt <= slotStart) {
      lo = mid;
    } else {
      hi = mid - 1;
    }
  }
  auto found = read(lo);
  if (!found) {
    return found.error();
  }
  return found.value().slot;
}

/**
 * What a program running in block `blockId` at `slot` sees. With `record`, the call's signer is
 * `signer`, and a key signed when one of the record's signatures verifies under it.
 */
program::Scope scopeOf(const TxContext& ctx, AccountBuffer& bank, const AccountBuffer* committed, uint64_t blockId,
                       uint64_t slot, const Ledger::Record* record = nullptr, uint64_t signer = 0) {
  const int64_t slotStart = ctx.consensus.getSlotStartTime(slot);
  program::Scope scope{ctx.optChainConfig.value(), *ctx.programs, bank, committed,
                       program::Now{blockId, slot, slotStart, ctx.consensus.getEpochFromSlot(slot)}};
  scope.finalizedSlot = [&ctx, blockId, slotStart]() { return finalizedSlotBelow(ctx.ledger, blockId, slotStart); };
  if (record != nullptr) {
    scope.signedBy = [&ctx, &bank, record, signer](const std::string& publicKey) {
      const auto account = bank.getAccount(signer);
      if (!account) {
        return false;
      }
      const std::string message = record->signingMessage(ctx.optChainConfig.value().networkId);
      for (const std::string& signature : record->signatures) {
        if (ctx.crypto.verify(account.value().wallet.keyType, publicKey, message, signature)) {
          return true;
        }
      }
      return false;
    };
  }
  return scope;
}

ProgramAccount attachmentOf(const Ledger::TxProgramCreate& tx) {
  ProgramAccount account;
  account.program = tx.program;
  account.terms = tx.meta;
  account.onEnd = tx.onEnd;
  account.capacity = tx.capacity;
  account.held = tx.held;
  return account;
}

} // namespace

// --- T_PROGRAM_CREATE ---

chain_tx::Roe<uint64_t> ProgramCreateTxHandler::getSignerAccountId(const Ledger::TypedTx& tx,
                                                                   uint64_t /*slotLeaderId*/) const {
  auto p = chain_tx::expectTx<Ledger::TxProgramCreate>(tx, "getSignerAccountId", "TxProgramCreate");
  if (!p) {
    return p.error();
  }
  return p.value()->fromWalletId;
}

chain_tx::Roe<bool> ProgramCreateTxHandler::matchesWalletForIndex(const Ledger::TypedTx& tx, uint64_t walletId) const {
  auto p = chain_tx::expectTx<Ledger::TxProgramCreate>(tx, "matchesWalletForIndex", "TxProgramCreate");
  if (!p) {
    return p.error();
  }
  return p.value()->fromWalletId == walletId || p.value()->toWalletId == walletId;
}

chain_tx::Roe<IdempotencyKey> ProgramCreateTxHandler::getIdempotencyKey(const Ledger::TypedTx& tx) const {
  auto p = chain_tx::expectTx<Ledger::TxProgramCreate>(tx, "getIdempotencyKey", "TxProgramCreate");
  if (!p) {
    return p.error();
  }
  if (p.value()->idempotentId == 0) {
    return IdempotencyKey{};
  }
  return IdempotencyKey(std::make_pair(p.value()->fromWalletId, p.value()->idempotentId));
}

chain_tx::Roe<size_t> ProgramCreateTxHandler::getBillableCustomMetaSizeForFee(const BlockChainConfig& /*config*/,
                                                                              const Ledger::TypedTx& tx) const {
  auto p = chain_tx::expectTx<Ledger::TxProgramCreate>(tx, "getBillableCustomMetaSizeForFee", "TxProgramCreate");
  if (!p) {
    return p.error();
  }
  const uint64_t bytes = attachmentOf(*p.value()).rentBytes();
  if (bytes > std::numeric_limits<size_t>::max()) {
    return chain_tx::TxError(chain_err::E_TX_VALIDATION, "A program account's capacity is out of range");
  }
  return static_cast<size_t>(bytes);
}

chain_tx::Roe<void> ProgramCreateTxHandler::applyBuffer(const Ledger::TypedTx& tx, AccountBuffer& bank,
                                                        const BufferApplyContext& c) const {
  auto p = chain_tx::expectTx<Ledger::TxProgramCreate>(tx, "applyBuffer", "TxProgramCreate");
  if (!p) {
    return p.error();
  }
  const Ledger::TxProgramCreate& create = *p.value();
  if (auto open = checkProgramsOpen(c.ctx, Ledger::T_PROGRAM_CREATE, create.fromWalletId); !open) {
    return open;
  }
  if (auto idem = validateIdempotencyUsingContext(c.ctx, create.idempotentId, create.fromWalletId,
                                                  create.validationTsMin, create.validationTsMax, c.effectiveSlot,
                                                  c.admissionMode, /*requireNonZeroId=*/true);
      !idem) {
    return idem;
  }
  if (auto seeded = chain_tx::seedCommittedAccount(bank, c.ctx.bank, create.fromWalletId); !seeded) {
    return seeded;
  }
  if (auto seeded = chain_tx::seedFeeAccountIfNeeded(bank, c.ctx.bank, create.fee); !seeded) {
    return seeded;
  }
  return apply(create, c.ctx, bank, &c.ctx.bank, c.blockId, c.effectiveSlot, /*strict=*/true);
}

chain_tx::Roe<void> ProgramCreateTxHandler::applyBlock(const Ledger::TypedTx& tx, AccountBuffer& bank,
                                                       const BlockApplyContext& c) const {
  auto p = chain_tx::expectTx<Ledger::TxProgramCreate>(tx, "applyBlock", "TxProgramCreate");
  if (!p) {
    return p.error();
  }
  const Ledger::TxProgramCreate& create = *p.value();
  if (auto open = checkProgramsOpen(c.ctx, Ledger::T_PROGRAM_CREATE, create.fromWalletId); !open) {
    return open;
  }
  if (auto idem = validateIdempotencyUsingContext(c.ctx, create.idempotentId, create.fromWalletId,
                                                  create.validationTsMin, create.validationTsMax, c.blockSlot,
                                                  c.admissionMode, /*requireNonZeroId=*/true);
      !idem) {
    return idem;
  }
  return apply(create, c.ctx, bank, nullptr, c.blockId, c.blockSlot, chain_block::admissionTxStrict(c.admissionMode));
}

chain_tx::Roe<void> ProgramCreateTxHandler::apply(const Ledger::TxProgramCreate& tx, const TxContext& ctx,
                                                  AccountBuffer& bank, const AccountBuffer* committed, uint64_t blockId,
                                                  uint64_t slot, bool strict) const {
  const program::Scope scope = scopeOf(ctx, bank, committed, blockId, slot);
  if (!strict) {
    // Warming up (beacon-authority ba5b): the block was valid, so the account is as the record says;
    // the payer and the fee account get their legs if this node holds them.
    if (auto added = program::addNewAccount(scope, tx.toWalletId, attachmentOf(tx)); !added) {
      return added.error();
    }
    return chain_tx::applyTransferToHeldAccounts(bank, tx.fromWalletId, tx.toWalletId, AccountBuffer::ID_GENESIS,
                                                 token_amounts::native(tx.amounts), tx.fee);
  }

  const uint64_t amount = token_amounts::native(tx.amounts);
  program::NewAccount request;
  request.program = tx.program;
  request.terms = tx.meta;
  request.onEnd = tx.onEnd;
  request.capacity = tx.capacity;
  request.amount = amount;
  request.held = token_amounts::native(tx.held);
  auto account = program::checkNewAccount(scope, request, tx.toWalletId, tx.fromWalletId, /*creatorIsSigner=*/true,
                                          [&scope](uint64_t id) { return program::readAccountIn(scope, id, nullptr); });
  if (!account) {
    return account.error();
  }
  // What it pays in and holds, by token (PG052): the instance's token and native, taken under the rules in force.
  if (auto paid = program::checkPayment(scope, tx.program, tx.meta, tx.amounts, &tx.held); !paid) {
    return paid;
  }
  // The account as the record states it, `held` whole: the one a node warming up adds, so the two paths make the
  // same bytes whatever tokens the rules take.
  const ProgramAccount made = attachmentOf(tx);
  if (made.stateBytes() > made.capacity) {
    return chain_tx::TxError(chain_err::E_TX_VALIDATION, "A program account's held tokens pass its capacity");
  }
  auto minimum = program::newAccountCharge(scope.config, made);
  if (!minimum) {
    return minimum.error();
  }
  if (tx.fee < minimum.value()) {
    return chain_tx::TxError(chain_err::E_TX_FEE, "Program account creation fee below minimum " +
                                                      std::to_string(minimum.value()) + ": " + std::to_string(tx.fee));
  }
  if (auto funds = bank.verifySpendingPower(tx.fromWalletId, AccountBuffer::ID_GENESIS, amount, tx.fee); !funds) {
    return chain_tx::TxError(chain_err::E_ACCOUNT_BALANCE,
                             "Source account must have sufficient balance: " + funds.error().message);
  }
  if (auto added = program::addNewAccount(scope, tx.toWalletId, made); !added) {
    return added.error();
  }
  if (auto paid = bank.transferBalance(tx.fromWalletId, tx.toWalletId, AccountBuffer::ID_GENESIS, amount, tx.fee);
      !paid) {
    return chain_tx::TxError(chain_err::E_TX_TRANSFER, "Failed to transfer balance: " + paid.error().message);
  }
  return {};
}

// --- T_PROGRAM_CALL ---

chain_tx::Roe<uint64_t> ProgramCallTxHandler::getSignerAccountId(const Ledger::TypedTx& tx,
                                                                 uint64_t /*slotLeaderId*/) const {
  auto p = chain_tx::expectTx<Ledger::TxProgramCall>(tx, "getSignerAccountId", "TxProgramCall");
  if (!p) {
    return p.error();
  }
  return p.value()->fromWalletId;
}

chain_tx::Roe<bool> ProgramCallTxHandler::matchesWalletForIndex(const Ledger::TypedTx& tx, uint64_t walletId) const {
  auto p = chain_tx::expectTx<Ledger::TxProgramCall>(tx, "matchesWalletForIndex", "TxProgramCall");
  if (!p) {
    return p.error();
  }
  if (p.value()->fromWalletId == walletId || p.value()->toWalletId == walletId) {
    return true;
  }
  auto effects = utl::binaryUnpack<Ledger::ProgramEffects>(p.value()->effects);
  return effects && std::any_of(effects.value().accounts.begin(), effects.value().accounts.end(),
                                [walletId](const auto& account) { return account.id == walletId; });
}

chain_tx::Roe<IdempotencyKey> ProgramCallTxHandler::getIdempotencyKey(const Ledger::TypedTx& tx) const {
  auto p = chain_tx::expectTx<Ledger::TxProgramCall>(tx, "getIdempotencyKey", "TxProgramCall");
  if (!p) {
    return p.error();
  }
  if (p.value()->idempotentId == 0) {
    return IdempotencyKey{};
  }
  return IdempotencyKey(std::make_pair(p.value()->fromWalletId, p.value()->idempotentId));
}

chain_tx::Roe<size_t> ProgramCallTxHandler::getBillableCustomMetaSizeForFee(const BlockChainConfig& /*config*/,
                                                                            const Ledger::TypedTx& tx) const {
  auto p = chain_tx::expectTx<Ledger::TxProgramCall>(tx, "getBillableCustomMetaSizeForFee", "TxProgramCall");
  if (!p) {
    return p.error();
  }
  const uint64_t bytes = billedBytesOf(*p.value());
  if (bytes > std::numeric_limits<size_t>::max()) {
    return chain_tx::TxError(chain_err::E_TX_VALIDATION, "A program call's size is out of range");
  }
  return static_cast<size_t>(bytes);
}

chain_tx::Roe<void> ProgramCallTxHandler::applyBuffer(const Ledger::TypedTx& tx, AccountBuffer& bank,
                                                      const BufferApplyContext& c) const {
  auto p = chain_tx::expectTx<Ledger::TxProgramCall>(tx, "applyBuffer", "TxProgramCall");
  if (!p) {
    return p.error();
  }
  const Ledger::TxProgramCall& call = *p.value();
  if (auto open = checkProgramsOpen(c.ctx, Ledger::T_PROGRAM_CALL, call.fromWalletId); !open) {
    return open;
  }
  if (auto idem = validateIdempotencyUsingContext(c.ctx, call.idempotentId, call.fromWalletId, call.validationTsMin,
                                                  call.validationTsMax, c.effectiveSlot, c.admissionMode,
                                                  /*requireNonZeroId=*/true);
      !idem) {
    return idem;
  }
  if (auto seeded = chain_tx::seedCommittedAccount(bank, c.ctx.bank, call.fromWalletId); !seeded) {
    return seeded;
  }
  if (auto seeded = chain_tx::seedFeeAccountIfNeeded(bank, c.ctx.bank, call.fee); !seeded) {
    return seeded;
  }
  // Whatever the record carries, a draft runs the call on its own state: the effects are this run's.
  auto ran = run(call, c.ctx, bank, &c.ctx.bank, c.blockId, c.effectiveSlot, c.record);
  if (!ran) {
    return ran.error();
  }
  if (c.completedData != nullptr) {
    *c.completedData = utl::binaryPack(ran.value());
  }
  return {};
}

chain_tx::Roe<void> ProgramCallTxHandler::applyBlock(const Ledger::TypedTx& tx, AccountBuffer& bank,
                                                     const BlockApplyContext& c) const {
  auto p = chain_tx::expectTx<Ledger::TxProgramCall>(tx, "applyBlock", "TxProgramCall");
  if (!p) {
    return p.error();
  }
  const Ledger::TxProgramCall& call = *p.value();
  if (auto open = checkProgramsOpen(c.ctx, Ledger::T_PROGRAM_CALL, call.fromWalletId); !open) {
    return open;
  }
  if (auto idem = validateIdempotencyUsingContext(c.ctx, call.idempotentId, call.fromWalletId, call.validationTsMin,
                                                  call.validationTsMax, c.blockSlot, c.admissionMode,
                                                  /*requireNonZeroId=*/true);
      !idem) {
    return idem;
  }
  if (call.outcome != Ledger::TxProgramCall::OUTCOME_OK) {
    return chain_tx::TxError(chain_err::E_TX_VALIDATION, "A call in a block carries its outcome and effects");
  }
  if (!chain_block::admissionTxStrict(c.admissionMode)) {
    return applyRecorded(call, bank, c.blockId);
  }
  auto ran = run(call, c.ctx, bank, nullptr, c.blockId, c.blockSlot, c.record);
  if (!ran) {
    return ran.error();
  }
  if (ran.value().effects != call.effects) {
    return chain_tx::TxError(chain_err::E_TX_VALIDATION,
                             "The call's recorded effects differ from what it does on this state");
  }
  return {};
}

chain_tx::Roe<Ledger::TxProgramCall> ProgramCallTxHandler::run(const Ledger::TxProgramCall& tx, const TxContext& ctx,
                                                               AccountBuffer& bank, const AccountBuffer* committed,
                                                               uint64_t blockId, uint64_t slot,
                                                               const Ledger::Record* record) const {
  const program::Scope scope = scopeOf(ctx, bank, committed, blockId, slot, record, tx.fromWalletId);
  // The fee first: the signer's own, whatever the call does with the rest of its balance.
  if (tx.fee > kMaxAmount) {
    return chain_tx::TxError(chain_err::E_TX_FEE, "Fee exceeds int64_t range");
  }
  auto signer = bank.getAccount(tx.fromWalletId);
  if (!signer) {
    return chain_tx::TxError(chain_err::E_ACCOUNT_NOT_FOUND, "Account not found: " + std::to_string(tx.fromWalletId));
  }
  if (bank.getBalance(tx.fromWalletId, AccountBuffer::ID_GENESIS) < static_cast<int64_t>(tx.fee)) {
    return chain_tx::TxError(chain_err::E_ACCOUNT_BALANCE, "The signer cannot pay the call's fee");
  }
  if (tx.fee > 0) {
    if (auto paid = bank.withdrawBalance(tx.fromWalletId, AccountBuffer::ID_GENESIS, static_cast<int64_t>(tx.fee));
        !paid) {
      return chain_tx::TxError(chain_err::E_ACCOUNT_BALANCE, "Failed to pay the call's fee: " + paid.error().message);
    }
    if (auto credited = chain_tx::creditFeeToFeeAccount(bank, tx.fee, "Failed to credit the call's fee: "); !credited) {
      return credited.error();
    }
  }

  // What it pays in (PG052): the called account's token and native, taken under the rules in force.
  if (!tx.amounts.empty()) {
    auto called = program::readAccountIn(scope, tx.toWalletId, nullptr);
    if (!called || !called.value().program) {
      return chain_tx::TxError(chain_err::E_TX_VALIDATION,
                               "A call pays only a program account: " + std::to_string(tx.toWalletId));
    }
    const ProgramAccount& account = *called.value().program;
    if (auto paid = program::checkPayment(scope, account.program, account.terms, tx.amounts, nullptr); !paid) {
      return paid.error();
    }
  }
  auto output = program::runCall(scope, program::CallInput{tx.fromWalletId, tx.toWalletId, tx.method, tx.meta,
                                                           token_amounts::native(tx.amounts), tx.newAccountIds});
  if (!output) {
    return output.error();
  }
  Ledger::TxProgramCall done = tx;
  done.outcome = Ledger::TxProgramCall::OUTCOME_OK;
  done.effects = utl::binaryPack(output.value().effects);

  // Paid in advance: the size fee on what the record carries, and what the call's chain owes.
  auto sizeFee = chain_tx::calculateSizeFee(scope.config, billedBytesOf(done));
  if (!sizeFee) {
    return sizeFee.error();
  }
  if (output.value().charges > kMaxAmount - sizeFee.value()) {
    return chain_tx::TxError(chain_err::E_TX_FEE, "The call's fee is out of range");
  }
  const uint64_t minimum = sizeFee.value() + output.value().charges;
  if (tx.fee < minimum) {
    return chain_tx::TxError(chain_err::E_TX_FEE, "Program call fee below minimum " + std::to_string(minimum) +
                                                      " (size fee " + std::to_string(sizeFee.value()) + " + charges " +
                                                      std::to_string(output.value().charges) +
                                                      "): " + std::to_string(tx.fee));
  }
  return done;
}

chain_tx::Roe<void> ProgramCallTxHandler::applyRecorded(const Ledger::TxProgramCall& tx, AccountBuffer& bank,
                                                        uint64_t blockId) const {
  // Warming up (beacon-authority ba5b): this node holds only some accounts and cannot run the call;
  // the block was valid, so its effects are as recorded (PG007).
  auto effects = utl::binaryUnpack<Ledger::ProgramEffects>(tx.effects);
  if (!effects || utl::binaryPack(effects.value()) != tx.effects) {
    return chain_tx::TxError(chain_err::E_TX_VALIDATION, "The call's effects do not read");
  }
  if (tx.fee > kMaxAmount) {
    return chain_tx::TxError(chain_err::E_TX_FEE, "Fee exceeds int64_t range");
  }
  if (tx.fee > 0 && bank.hasAccount(tx.fromWalletId)) {
    if (auto paid = bank.withdrawBalance(tx.fromWalletId, AccountBuffer::ID_GENESIS, static_cast<int64_t>(tx.fee));
        !paid) {
      return chain_tx::TxError(chain_err::E_TX_TRANSFER, "Payer fee: " + paid.error().message);
    }
  }
  if (auto credited = chain_tx::creditFeeToFeeAccount(bank, tx.fee, "Fee: "); !credited) {
    return credited;
  }
  return program::applyEffects(bank, effects.value(), blockId);
}

} // namespace pp::ledger
