#include "chain/ProgramEngine.h"

#include "ledger/chain/ErrorCodes.h"
#include "ledger/chain/TxFees.h"

#include <algorithm>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <type_traits>

namespace pp::ledger::program {

namespace {

using chain_tx::TxError;
/** The chain's result. `Roe` here is the program's: what a host function gives a program. */
template <typename T>
using TxRoe = chain_tx::Roe<T>;

constexpr uint64_t kNative = AccountBuffer::ID_GENESIS;
constexpr uint64_t kMaxAmount = static_cast<uint64_t>(std::numeric_limits<int64_t>::max());

TxError failed(const std::string& why) {
  return TxError(chain_err::E_TX_PROGRAM, why);
}

/** A program's refusal as the transaction's: the ledger's code where a host function gave one. */
TxError fromProgram(const Error& error) {
  return TxError(error.code < 0 ? chain_err::E_TX_PROGRAM : error.code, error.message);
}

Error toProgram(const TxError& error) {
  return Error(error.code, error.message);
}

TxRoe<void> fromBuffer(const AccountBuffer::Roe<void>& result, const std::string& what) {
  if (!result) {
    return failed(what + ": " + result.error().message);
  }
  return {};
}

/** The network's parameters as a program reads them. */
Network networkOf(const BlockChainConfig& config) {
  Network network;
  network.slotDuration = config.slotDuration;
  network.maxPledges = config.programs.maxPledges;
  for (const auto& entry : config.programs.params) {
    network.params.emplace(entry.program, entry.bytes);
  }
  network.renewalSeconds = config.checkpoint.minAgeSeconds;
  network.finalitySeconds = config.finalitySeconds;
  network.networkId = config.networkId;
  return network;
}

/** The rent `account` would pay per renewal, as a program reads it. */
Roe<uint64_t> rentOfNew(const BlockChainConfig& config, const NewAccount& account) {
  ProgramAccount made;
  made.program = account.program;
  made.terms = account.terms;
  made.onEnd = account.onEnd;
  made.capacity = account.capacity;
  made.held = account.held;
  auto rent = chain_tx::programRentFee(config, made);
  if (!rent) {
    return toProgram(rent.error());
  }
  return rent.value();
}

/** One call on the stack. */
struct Frame {
  uint64_t self{0};
  uint64_t caller{0};
  bool callerIsSigner{false};
  uint64_t value{0};
};

/** One transaction's run: the call stack, the program states it changed, and what it did. */
class Engine {
public:
  Engine(const Scope& scope, const CallInput& input)
      : scope_(scope), input_(input), network_(networkOf(scope.config)) {}

  TxRoe<CallOutput> run();

  const Scope& scope() const { return scope_; }
  const Network& network() const { return network_; }
  uint64_t signer() const { return input_.signer; }

  /** A held program account's state as the transaction has left it; none for any other account. */
  const ProgramAccount* state(uint64_t id) const;
  /** The running account's state, to change: it is in the effects from here on. */
  ProgramAccount& ownState(uint64_t self);
  Ledger::ProgramEffects::Account& touch(uint64_t id);

  TxRoe<void> move(uint64_t from, uint64_t to, uint64_t tokenId, uint64_t amount);
  TxRoe<void> invoke(const Frame& frame, uint16_t method, std::string_view args);
  TxRoe<uint64_t> create(uint64_t creator, const NewAccount& account);
  /** `accountId` is pledged to `programAccountId`, and that account lists it. */
  bool pledgeCounts(uint64_t accountId, uint64_t programAccountId);
  /**
   * The result of a host function that changes something. A change that failed ends the
   * transaction, whatever the program does with the error: it may have been part done.
   */
  template <typename T>
  Roe<T> changed(const TxRoe<T>& result) {
    if (!result) {
      if (!failure_) {
        failure_ = result.error();
      }
      return toProgram(result.error());
    }
    if constexpr (std::is_void_v<T>) {
      return {};
    } else {
      return result.value();
    }
  }

private:
  TxRoe<void> charge(uint64_t amount);
  TxRoe<void> addDelta(uint64_t id, uint64_t tokenId, int64_t delta);

  const Scope& scope_;
  const CallInput& input_;
  const Network network_;
  /** The accounts running, outermost first. */
  std::vector<uint64_t> stack_;
  /** Every program account that ran, as the transaction has left it; `dirty_` names the changed ones. */
  std::map<uint64_t, ProgramAccount> states_;
  std::set<uint64_t> dirty_;
  std::map<uint64_t, Ledger::ProgramEffects::Account> touched_;
  size_t nextNewId_{0};
  uint64_t charges_{0};
  std::optional<TxError> failure_;
};

/** The host functions for one frame. */
class FrameHost final : public Host {
public:
  FrameHost(Engine& engine, const Frame& frame) : engine_(engine), frame_(frame) {}

  uint64_t self() const override { return frame_.self; }
  uint64_t caller() const override { return frame_.caller; }
  bool callerIsSigner() const override { return frame_.callerIsSigner; }
  uint64_t value() const override { return frame_.value; }
  Now now() const override { return engine_.scope().now; }
  const Network& network() const override { return engine_.network(); }

  Roe<uint64_t> finalizedSlot() override {
    if (!engine_.scope().finalizedSlot) {
      return Error(chain_err::E_TX_PROGRAM, "The finalized slot is not known here");
    }
    auto slot = engine_.scope().finalizedSlot();
    if (!slot) {
      return toProgram(slot.error());
    }
    return slot.value();
  }

  Roe<std::string> signerKey(uint32_t index) override {
    const uint64_t signer = engine_.signer();
    const auto found = engine_.scope().bank.getAccount(signer);
    if (!found) {
      return Error(chain_err::E_ACCOUNT_NOT_FOUND, "Account not found: " + std::to_string(signer));
    }
    const auto& keys = found.value().wallet.publicKeys;
    if (index >= keys.size()) {
      return Error(chain_err::E_TX_PROGRAM,
                   "Account " + std::to_string(signer) + " has no key " + std::to_string(index));
    }
    if (!engine_.scope().signedBy || !engine_.scope().signedBy(keys[index])) {
      return Error(chain_err::E_TX_PROGRAM, "Key " + std::to_string(index) + " of account " + std::to_string(signer) +
                                                " did not sign this transaction");
    }
    return keys[index];
  }

  Roe<uint64_t> rentOf(const NewAccount& account) override { return rentOfNew(engine_.scope().config, account); }

  const ProgramAccount& state() const override { return *engine_.state(frame_.self); }

  Roe<AccountView> readAccount(uint64_t accountId) override {
    return readAccountIn(engine_.scope(), accountId, engine_.state(accountId));
  }

  Roe<std::vector<Pledge>> pledges() override {
    std::vector<Pledge> out;
    for (uint64_t id : state().pledges) {
      if (engine_.pledgeCounts(id, frame_.self)) {
        out.push_back({id, engine_.scope().bank.getBalance(id, kNative)});
      }
    }
    return out;
  }

  Roe<void> transfer(uint64_t toAccountId, uint64_t tokenId, uint64_t amount) override {
    return engine_.changed(engine_.move(frame_.self, toAccountId, tokenId, amount));
  }

  Roe<void> setHeld(uint64_t held) override { return engine_.changed(doSetHeld(held)); }

  Roe<void> writeStorage(std::string_view key, uint64_t offset, std::string_view bytes) override {
    return engine_.changed(doWriteStorage(key, offset, bytes));
  }

  Roe<uint64_t> create(const NewAccount& account) override {
    return engine_.changed(engine_.create(frame_.self, account));
  }

  Roe<void> call(uint64_t accountId, uint16_t method, std::string_view args, uint64_t value) override {
    return engine_.changed(engine_.invoke(Frame{accountId, frame_.self, false, value}, method, args));
  }

  Roe<void> setPledge(bool pledged) override { return engine_.changed(doSetPledge(pledged)); }

private:
  TxRoe<void> doSetHeld(uint64_t held) {
    const int64_t balance = engine_.scope().bank.getBalance(frame_.self, kNative);
    if (balance < 0 || held > static_cast<uint64_t>(balance)) {
      return failed("An account holds no more than its native balance: " + std::to_string(held));
    }
    engine_.ownState(frame_.self).held = held;
    engine_.touch(frame_.self).held = held;
    return {};
  }

  TxRoe<void> doWriteStorage(std::string_view key, uint64_t offset, std::string_view bytes) {
    if (!engine_.ownState(frame_.self).write(key, offset, bytes)) {
      return failed("A storage write past the capacity of account " + std::to_string(frame_.self));
    }
    engine_.touch(frame_.self).writes.push_back({std::string(key), offset, std::string(bytes)});
    return {};
  }

  TxRoe<void> doSetPledge(bool pledged) {
    if (!frame_.callerIsSigner) {
      return failed("An account's pledge changes only by its own call");
    }
    const uint64_t signer = engine_.signer();
    AccountBuffer& bank = engine_.scope().bank;
    const auto found = bank.getAccount(signer); // as it is before this call changes it
    const uint64_t current = found.value().wallet.pledgedTo;
    if (!pledged) {
      if (current != frame_.self) {
        return failed("Account " + std::to_string(signer) + " is not pledged to account " +
                      std::to_string(frame_.self));
      }
      ProgramAccount& own = engine_.ownState(frame_.self);
      own.removePledge(signer);
      engine_.touch(frame_.self).pledges = own.pledges;
      engine_.touch(signer).pledgedTo = 0;
      return fromBuffer(bank.setPledgedTo(signer, 0), "Pledge");
    }
    if (found.value().program) {
      return failed("A program account pledges to none");
    }
    if (current != 0 && engine_.pledgeCounts(signer, current)) {
      return failed("Account " + std::to_string(signer) + " is pledged to account " + std::to_string(current));
    }
    // Entries left by accounts that ended or pledged elsewhere take no place.
    ProgramAccount& own = engine_.ownState(frame_.self);
    const std::vector<uint64_t> listed = own.pledges;
    for (uint64_t id : listed) {
      if (!engine_.pledgeCounts(id, frame_.self)) {
        own.removePledge(id);
      }
    }
    if (own.pledges.size() >= engine_.scope().config.programs.maxPledges) {
      return failed("Account " + std::to_string(frame_.self) + " takes no more pledges");
    }
    if (!own.addPledge(signer)) {
      return failed("A pledge past the capacity of account " + std::to_string(frame_.self));
    }
    engine_.touch(frame_.self).pledges = own.pledges;
    engine_.touch(signer).pledgedTo = frame_.self;
    return fromBuffer(bank.setPledgedTo(signer, frame_.self), "Pledge");
  }

  Engine& engine_;
  Frame frame_;
};

const ProgramAccount* Engine::state(uint64_t id) const {
  if (const auto it = states_.find(id); it != states_.end()) {
    return &it->second;
  }
  auto account = scope_.bank.getAccount(id);
  return account ? account.value().program.get() : nullptr;
}

ProgramAccount& Engine::ownState(uint64_t self) {
  dirty_.insert(self);
  return states_.at(self);
}

Ledger::ProgramEffects::Account& Engine::touch(uint64_t id) {
  Ledger::ProgramEffects::Account& account = touched_[id];
  account.id = id;
  return account;
}

bool Engine::pledgeCounts(uint64_t accountId, uint64_t programAccountId) {
  if (!holdAccount(scope_, accountId) || !holdAccount(scope_, programAccountId)) {
    return false;
  }
  const auto found = scope_.bank.getAccount(accountId);
  const ProgramAccount* program = state(programAccountId);
  return !found.value().program && found.value().wallet.pledgedTo == programAccountId && program != nullptr &&
         program->hasPledge(accountId);
}

TxRoe<void> Engine::charge(uint64_t amount) {
  if (amount > kMaxAmount - charges_) {
    return failed("The call's charges are out of range");
  }
  charges_ += amount;
  return {};
}

TxRoe<void> Engine::addDelta(uint64_t id, uint64_t tokenId, int64_t delta) {
  int64_t& total = touch(id).deltas[tokenId];
  if ((delta > 0 && total > std::numeric_limits<int64_t>::max() - delta) ||
      (delta < 0 && total < std::numeric_limits<int64_t>::min() - delta)) {
    return failed("A balance change is out of range");
  }
  total += delta;
  return {};
}

TxRoe<void> Engine::move(uint64_t from, uint64_t to, uint64_t tokenId, uint64_t amount) {
  if (amount == 0) {
    return {};
  }
  if (from == to) {
    return failed("Account " + std::to_string(from) + " cannot pay itself");
  }
  if (amount > kMaxAmount) {
    return failed("An amount is out of range");
  }
  if (!holdAccount(scope_, to)) {
    return TxError(chain_err::E_ACCOUNT_NOT_FOUND, "Account not found: " + std::to_string(to));
  }
  // What the payer has, whoever it is: a program never mints, and never spends what an account holds
  // for others.
  const int64_t balance = scope_.bank.getBalance(from, tokenId);
  const ProgramAccount* program = tokenId == kNative ? state(from) : nullptr;
  const uint64_t held = program ? program->held : 0;
  if (balance < 0 || static_cast<uint64_t>(balance) < amount || static_cast<uint64_t>(balance) - amount < held) {
    return TxError(chain_err::E_ACCOUNT_BALANCE, "Account " + std::to_string(from) + " cannot pay " +
                                                     std::to_string(amount) + " of token " + std::to_string(tokenId) +
                                                     (held > 0 ? " beside what it holds" : ""));
  }
  const int64_t signedAmount = static_cast<int64_t>(amount);
  if (auto paid = fromBuffer(scope_.bank.withdrawBalance(from, tokenId, signedAmount), "Payer"); !paid) {
    return paid;
  }
  if (auto credited = fromBuffer(scope_.bank.depositBalance(to, tokenId, signedAmount), "Payee"); !credited) {
    return credited;
  }
  if (auto noted = addDelta(from, tokenId, -signedAmount); !noted) {
    return noted;
  }
  return addDelta(to, tokenId, signedAmount);
}

TxRoe<void> Engine::invoke(const Frame& frame, uint16_t method, std::string_view args) {
  if (stack_.size() >= scope_.config.programs.maxCallDepth) {
    return failed("Calls chain no deeper than " + std::to_string(scope_.config.programs.maxCallDepth));
  }
  if (std::find(stack_.begin(), stack_.end(), frame.self) != stack_.end()) {
    return failed("Account " + std::to_string(frame.self) + " is already running in this transaction");
  }
  if (!holdAccount(scope_, frame.self)) {
    return TxError(chain_err::E_ACCOUNT_NOT_FOUND, "Account not found: " + std::to_string(frame.self));
  }
  const ProgramAccount* current = state(frame.self);
  if (!current) {
    return failed("Account " + std::to_string(frame.self) + " runs no program");
  }
  const Program* program = scope_.programs.find(current->program);
  if (!program) {
    return failed("Program " + std::to_string(current->program) + " is not known to this node");
  }
  if (auto charged = charge(scope_.config.programs.costOf(current->program, method)); !charged) {
    return charged;
  }
  if (auto paid = move(frame.caller, frame.self, kNative, frame.value); !paid) {
    return paid;
  }
  // The running account's state, held here from now on: one place a program reads and writes it.
  states_.try_emplace(frame.self, *current);
  stack_.push_back(frame.self);
  FrameHost host(*this, frame);
  auto ran = program->call(host, method, args);
  stack_.pop_back();
  if (!ran) {
    return fromProgram(ran.error());
  }
  return {};
}

TxRoe<uint64_t> Engine::create(uint64_t creator, const NewAccount& account) {
  if (nextNewId_ >= input_.newAccountIds.size()) {
    return failed("The call creates more accounts than its transaction named ids for");
  }
  const uint64_t id = input_.newAccountIds[nextNewId_++];
  auto checked = checkNewAccount(scope_, account, id, creator, /*creatorIsSigner=*/false,
                                 [this](uint64_t read) { return readAccountIn(scope_, read, state(read)); });
  if (!checked) {
    return checked.error();
  }
  auto cost = newAccountCharge(scope_.config, checked.value());
  if (!cost) {
    return cost.error();
  }
  if (auto charged = charge(cost.value()); !charged) {
    return charged.error();
  }
  auto record = addNewAccount(scope_, id, checked.value());
  if (!record) {
    return record.error();
  }
  touch(id).created = std::move(record.value());
  if (auto funded = move(creator, id, kNative, account.amount); !funded) {
    return funded.error();
  }
  return id;
}

TxRoe<CallOutput> Engine::run() {
  if (!holdAccount(scope_, input_.signer)) {
    return TxError(chain_err::E_ACCOUNT_NOT_FOUND, "Account not found: " + std::to_string(input_.signer));
  }
  if (auto ran = invoke(Frame{input_.account, input_.signer, true, input_.amount}, input_.method, input_.args); !ran) {
    return ran.error();
  }
  if (failure_) {
    return *failure_; // a program went on after a change that failed
  }
  if (nextNewId_ != input_.newAccountIds.size()) {
    return failed("The call created " + std::to_string(nextNewId_) + " account(s); its transaction named " +
                  std::to_string(input_.newAccountIds.size()));
  }
  // One write of each changed account: its attachment hash is computed once.
  for (uint64_t id : dirty_) {
    if (auto set = fromBuffer(scope_.bank.setProgramState(id, states_.at(id)), "Program state"); !set) {
      return set.error();
    }
  }
  CallOutput out;
  out.charges = charges_;
  for (auto& [id, account] : touched_) {
    std::erase_if(account.deltas, [](const auto& delta) { return delta.second == 0; });
    if (account.flags() != 0) {
      out.effects.accounts.push_back(std::move(account));
    }
  }
  return out;
}

} // namespace

bool holdAccount(const Scope& scope, uint64_t id) {
  if (scope.bank.hasAccount(id)) {
    return true;
  }
  // A draft takes it from the committed state, unless the draft ended it.
  return scope.committed != nullptr && scope.bank.seedFromCommittedIfMissing(*scope.committed, id).isOk();
}

Roe<AccountView> readAccountIn(const Scope& scope, uint64_t id, const ProgramAccount* current) {
  if (!holdAccount(scope, id)) {
    return Error(chain_err::E_ACCOUNT_NOT_FOUND, "Account not found: " + std::to_string(id));
  }
  // Held by name: getAccount gives a copy, and a reference into a temporary would dangle.
  const auto found = scope.bank.getAccount(id);
  const AccountBuffer::Account& account = found.value();
  AccountView view;
  view.wallet = account.wallet;
  if (current == nullptr) {
    current = account.program.get();
  }
  if (current != nullptr) {
    // The buffer's copy is behind once the transaction wrote the account.
    view.program =
        current == account.program.get() ? account.program : std::make_shared<const ProgramAccount>(*current);
  }
  return view;
}

chain_tx::Roe<ProgramAccount> checkNewAccount(const Scope& scope, const NewAccount& account, uint64_t id,
                                              uint64_t creator, bool creatorIsSigner,
                                              std::function<Roe<AccountView>(uint64_t)> readAccount) {
  auto invalid = [](const std::string& why) { return TxError(chain_err::E_TX_VALIDATION, why); };
  if (id < AccountIds::ID_FIRST_USER || id >= AccountIds::ID_LIMIT) {
    return invalid("A program account takes a user id (2^30 up to 2^63): " + std::to_string(id));
  }
  if (scope.committed != nullptr ? scope.bank.heldOrCommitted(*scope.committed, id) : scope.bank.hasAccount(id)) {
    return TxError(chain_err::E_ACCOUNT_EXISTS, "Account already exists: " + std::to_string(id));
  }
  const ProgramsConfig& programs = scope.config.programs;
  const Program* program = programs.isEnabled(account.program) ? scope.programs.find(account.program) : nullptr;
  if (!program) {
    return invalid("Program " + std::to_string(account.program) + " is not on");
  }
  if (programs.isClosed(account.program)) {
    return invalid("Program " + std::to_string(account.program) + " is closed to new accounts");
  }
  // The recycle account or a user account: never an issuer, whose own token would leave circulation.
  if (account.onEnd >= AccountIds::ID_LIMIT || account.onEnd == id ||
      (account.onEnd != AccountIds::ID_RECYCLE && account.onEnd < AccountIds::ID_FIRST_USER)) {
    return invalid("A program account's balances go to the recycle account or another user account when it ends");
  }
  if (account.amount > kMaxAmount || account.held > account.amount) {
    return invalid("A program account holds no more than it is funded with");
  }
  ProgramAccount made;
  made.program = account.program;
  made.terms = account.terms;
  made.onEnd = account.onEnd;
  made.capacity = account.capacity;
  made.held = account.held;
  // Its attachment at capacity is within the network's size limit.
  if (auto rent = chain_tx::programRentFee(scope.config, made); !rent) {
    return rent.error();
  }
  if (auto allowed = program->checkCreate(
          Creation{account, id, creator, creatorIsSigner, scope.now, networkOf(scope.config), std::move(readAccount),
                   [&scope](const NewAccount& asked) { return rentOfNew(scope.config, asked); }});
      !allowed) {
    return fromProgram(allowed.error());
  }
  return made;
}

chain_tx::Roe<uint64_t> newAccountCharge(const BlockChainConfig& config, const ProgramAccount& account) {
  auto rent = chain_tx::programRentFee(config, account);
  if (!rent) {
    return rent.error();
  }
  if (config.newAccountFee > kMaxAmount || rent.value() > kMaxAmount - config.newAccountFee) {
    return TxError(chain_err::E_TX_VALIDATION, "New account fee overflows");
  }
  return rent.value() + config.newAccountFee;
}

chain_tx::Roe<std::string> addNewAccount(const Scope& scope, uint64_t id, const ProgramAccount& account) {
  Client::UserAccount first; // no keys, no balances: only its program moves what it is paid
  first.meta = account.ltsToString();
  auto made = AccountBuffer::makeAccount(id, scope.now.height, first.wallet, first.meta);
  if (!made) {
    return TxError(chain_err::E_INTERNAL_BUFFER, made.error().message);
  }
  if (auto added = scope.bank.add(made.value()); !added) {
    return TxError(chain_err::E_INTERNAL_BUFFER, "Failed to add program account: " + added.error().message);
  }
  return first.ltsToString();
}

chain_tx::Roe<CallOutput> runCall(const Scope& scope, const CallInput& call) {
  return Engine(scope, call).run();
}

chain_tx::Roe<void> applyEffects(AccountBuffer& bank, const Ledger::ProgramEffects& effects, uint64_t blockId) {
  auto diverged = [](uint64_t id, const std::string& why) {
    return TxError(chain_err::E_TX_PROGRAM, "A call's effects do not fit account " + std::to_string(id) + ": " + why);
  };
  for (const auto& effect : effects.accounts) {
    if (!effect.created.empty() && !bank.hasAccount(effect.id)) {
      Client::UserAccount first;
      if (!first.ltsFromString(effect.created)) {
        return diverged(effect.id, "its first record does not read");
      }
      auto made = AccountBuffer::makeAccount(effect.id, blockId, first.wallet, first.meta);
      if (!made) {
        return diverged(effect.id, made.error().message);
      }
      if (auto added = bank.add(made.value()); !added) {
        return diverged(effect.id, added.error().message);
      }
    }
    if (!bank.hasAccount(effect.id)) {
      continue; // arrives whole with its renewal
    }
    for (const auto& [tokenId, delta] : effect.deltas) {
      if (delta == std::numeric_limits<int64_t>::min()) {
        return diverged(effect.id, "a balance change out of range");
      }
      const auto moved =
          delta > 0 ? bank.depositBalance(effect.id, tokenId, delta) : bank.withdrawBalance(effect.id, tokenId, -delta);
      if (!moved) {
        return diverged(effect.id, moved.error().message);
      }
    }
    if (effect.held || !effect.writes.empty() || effect.pledges) {
      const std::shared_ptr<const ProgramAccount> held = bank.getAccount(effect.id).value().program;
      if (!held) {
        return diverged(effect.id, "it runs no program");
      }
      ProgramAccount state = *held;
      if (effect.held) {
        state.held = *effect.held;
      }
      if (effect.pledges) {
        state.pledges = *effect.pledges;
      }
      for (const auto& write : effect.writes) {
        if (!state.write(write.key, write.offset, write.bytes)) {
          return diverged(effect.id, "a storage write past its capacity");
        }
      }
      if (state.stateBytes() > state.capacity) {
        return diverged(effect.id, "its state past its capacity");
      }
      if (auto set = bank.setProgramState(effect.id, std::move(state)); !set) {
        return diverged(effect.id, set.error().message);
      }
    }
    if (effect.pledgedTo) {
      if (auto set = bank.setPledgedTo(effect.id, *effect.pledgedTo); !set) {
        return diverged(effect.id, set.error().message);
      }
    }
  }
  return {};
}

} // namespace pp::ledger::program
