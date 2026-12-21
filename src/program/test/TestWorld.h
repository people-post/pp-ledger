#ifndef PP_LEDGER_PROGRAM_TEST_WORLD_H
#define PP_LEDGER_PROGRAM_TEST_WORLD_H

#include "ledger/program/Program.h"

#include <algorithm>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace pp::ledger::program::test {

/**
 * A few accounts and the built-in programs, with no chain: a call runs as the engine would run it
 * (frames, chained calls, no re-entry, held balances, creation through `checkCreate`, all or
 * nothing), so programs that call each other are tested together. Rent is a flat `rent` a period,
 * and a new account costs its creator nothing more.
 */
struct World {
  struct Account {
    int64_t balance{0};
    std::vector<std::string> keys;
    uint64_t pledgedTo{0};
    std::optional<ProgramAccount> program;
  };

  std::map<uint64_t, Account> accounts;
  Network network;
  Now now;
  uint64_t finalized{0};
  /** The keys the transaction carries a signature by. */
  std::set<std::string> signedKeys;
  uint64_t rent{3};
  /** The ids a call's new accounts take, in order; what each was made with. */
  std::vector<uint64_t> newIds;
  std::vector<std::pair<uint64_t, NewAccount>> created;
  const Registry* registry{&Registry::builtIn()};

  void user(uint64_t id, int64_t balance, std::vector<std::string> keys = {}) {
    accounts[id] = Account{balance, std::move(keys), 0, std::nullopt};
  }
  void programAccount(uint64_t id, ProgramAccount account, int64_t balance) {
    accounts[id] = Account{balance, {}, 0, std::move(account)};
  }
  int64_t balance(uint64_t id) const { return accounts.count(id) ? accounts.at(id).balance : 0; }
  const ProgramAccount& state(uint64_t id) const { return *accounts.at(id).program; }

  /** "" once `signer`'s call ran, or why it was refused; refused, nothing changes. */
  std::string call(uint64_t signer, uint64_t account, uint16_t method, const std::string& args, uint64_t value = 0);
  /** "" once `signer` made the account at `id`, or why not. */
  std::string make(uint64_t signer, uint64_t id, const NewAccount& account);

private:
  friend class Frame;
  std::optional<std::string> failure_;
  std::vector<uint64_t> stack_;
  uint64_t signer_{0};
  size_t nextNew_{0};
};

class Frame final : public Host {
public:
  Frame(World& w, uint64_t self, uint64_t caller, bool callerIsSigner, uint64_t value)
      : w_(w), self_(self), caller_(caller), callerIsSigner_(callerIsSigner), value_(value) {}

  uint64_t self() const override { return self_; }
  uint64_t caller() const override { return caller_; }
  bool callerIsSigner() const override { return callerIsSigner_; }
  uint64_t value() const override { return value_; }
  Now now() const override { return w_.now; }
  const Network& network() const override { return w_.network; }
  Roe<uint64_t> finalizedSlot() override { return w_.finalized; }
  Roe<std::string> signerKey(uint32_t index) override {
    const auto& keys = w_.accounts.at(w_.signer_).keys;
    if (index >= keys.size() || !w_.signedKeys.count(keys[index])) {
      return Error("key " + std::to_string(index) + " did not sign");
    }
    return keys[index];
  }
  Roe<uint64_t> rentOf(const NewAccount&) override { return w_.rent; }

  const ProgramAccount& state() const override { return *w_.accounts.at(self_).program; }
  Roe<AccountView> readAccount(uint64_t id) override {
    auto it = w_.accounts.find(id);
    if (it == w_.accounts.end()) {
      return Error("Account not found: " + std::to_string(id));
    }
    AccountView view;
    view.wallet.mBalances[AccountIds::ID_GENESIS] = it->second.balance;
    view.wallet.publicKeys = it->second.keys;
    view.wallet.pledgedTo = it->second.pledgedTo;
    if (it->second.program) {
      view.program = std::make_shared<const ProgramAccount>(*it->second.program);
    }
    return view;
  }
  Roe<std::vector<Pledge>> pledges() override {
    std::vector<Pledge> out;
    for (uint64_t id : state().pledges) {
      if (w_.accounts.count(id) && w_.accounts.at(id).pledgedTo == self_) {
        out.push_back({id, w_.accounts.at(id).balance});
      }
    }
    return out;
  }

  Roe<void> transfer(uint64_t to, uint64_t, uint64_t amount) override {
    World::Account& from = w_.accounts.at(self_);
    const uint64_t held = from.program ? from.program->held : 0;
    if (!w_.accounts.count(to)) {
      return fail("no account " + std::to_string(to));
    }
    if (from.balance < 0 || static_cast<uint64_t>(from.balance) < held + amount) {
      return fail("account " + std::to_string(self_) + " can't move " + std::to_string(amount));
    }
    from.balance -= static_cast<int64_t>(amount);
    w_.accounts.at(to).balance += static_cast<int64_t>(amount);
    return {};
  }
  Roe<void> setHeld(uint64_t held) override {
    World::Account& own = w_.accounts.at(self_);
    if (own.balance < 0 || held > static_cast<uint64_t>(own.balance)) {
      return fail("held past the balance");
    }
    own.program->held = held;
    return {};
  }
  Roe<void> writeStorage(std::string_view key, uint64_t offset, std::string_view bytes) override {
    return w_.accounts.at(self_).program->write(key, offset, bytes) ? Roe<void>{} : fail("past the capacity");
  }
  Roe<uint64_t> create(const NewAccount& account) override {
    if (w_.nextNew_ >= w_.newIds.size()) {
      return Error(w_.failure_.emplace("no id for a new account"));
    }
    const uint64_t id = w_.newIds[w_.nextNew_++];
    const Program* program = w_.registry->find(account.program);
    if (program == nullptr) {
      return Error(w_.failure_.emplace("no program"));
    }
    if (auto ok = program->checkCreate(Creation{account, id, self_, false, w_.now, w_.network,
                                                [this](uint64_t read) { return readAccount(read); },
                                                [this](const NewAccount& asked) { return rentOf(asked); }});
        !ok) {
      w_.failure_ = ok.error().message;
      return ok.error();
    }
    if (auto moved = transferTo(id, account); !moved) {
      return moved.error();
    }
    w_.created.emplace_back(id, account);
    return id;
  }
  Roe<void> call(uint64_t id, uint16_t method, std::string_view args, uint64_t value) override {
    return w_.accounts.count(id) ? run(w_, id, self_, false, method, args, value) : fail("no account");
  }
  Roe<void> setPledge(bool) override { return fail("unused"); }

  static Roe<void> run(World& w, uint64_t self, uint64_t caller, bool isSigner, uint16_t method, std::string_view args,
                       uint64_t value) {
    if (std::find(w.stack_.begin(), w.stack_.end(), self) != w.stack_.end()) {
      return Error(w.failure_.emplace("re-entry"));
    }
    World::Account& callee = w.accounts.at(self);
    const Program* program = callee.program ? w.registry->find(callee.program->program) : nullptr;
    if (program == nullptr) {
      return Error(w.failure_.emplace("not a program account"));
    }
    World::Account& from = w.accounts.at(caller);
    if (from.balance < static_cast<int64_t>(value)) {
      return Error(w.failure_.emplace("the caller can't pay"));
    }
    from.balance -= static_cast<int64_t>(value);
    callee.balance += static_cast<int64_t>(value);
    w.stack_.push_back(self);
    Frame frame(w, self, caller, isSigner, value);
    auto done = program->call(frame, method, args);
    w.stack_.pop_back();
    return done;
  }

private:
  Roe<void> fail(const std::string& why) { return Error(w_.failure_.emplace(why)); }
  Roe<void> transferTo(uint64_t id, const NewAccount& account) {
    World::Account& from = w_.accounts.at(self_);
    const uint64_t held = from.program ? from.program->held : 0;
    if (from.balance < 0 || static_cast<uint64_t>(from.balance) < held + account.amount) {
      return fail("the creator can't fund it");
    }
    from.balance -= static_cast<int64_t>(account.amount);
    ProgramAccount made;
    made.program = account.program;
    made.terms = account.terms;
    made.onEnd = account.onEnd;
    made.capacity = account.capacity;
    made.held = account.held;
    w_.accounts[id] = World::Account{static_cast<int64_t>(account.amount), {}, 0, made};
    return {};
  }

  World& w_;
  uint64_t self_;
  uint64_t caller_;
  bool callerIsSigner_;
  uint64_t value_;
};

inline std::string World::call(uint64_t signer, uint64_t account, uint16_t method, const std::string& args,
                               uint64_t value) {
  const auto before = accounts;
  const auto made = created.size();
  failure_.reset();
  stack_.clear();
  signer_ = signer;
  nextNew_ = 0;
  auto done = Frame::run(*this, account, signer, true, method, args, value);
  std::string why;
  if (!done) {
    why = done.error().message;
  } else if (failure_) {
    why = "a change failed: " + *failure_;
  } else if (nextNew_ != newIds.size()) {
    why = "made " + std::to_string(nextNew_) + " of " + std::to_string(newIds.size()) + " accounts";
  }
  if (!why.empty()) {
    accounts = before;
    created.resize(made);
  }
  newIds.clear();
  return why;
}

inline std::string World::make(uint64_t signer, uint64_t id, const NewAccount& account) {
  const Program* program = registry->find(account.program);
  if (program == nullptr) {
    return "no program";
  }
  Frame reader(*this, signer, signer, true, 0);
  if (auto ok = program->checkCreate(Creation{account, id, signer, true, now, network,
                                              [&reader](uint64_t read) { return reader.readAccount(read); },
                                              [&reader](const NewAccount& asked) { return reader.rentOf(asked); }});
      !ok) {
    return ok.error().message;
  }
  if (accounts.at(signer).balance < static_cast<int64_t>(account.amount) || account.held > account.amount) {
    return "can't fund it";
  }
  accounts.at(signer).balance -= static_cast<int64_t>(account.amount);
  ProgramAccount made;
  made.program = account.program;
  made.terms = account.terms;
  made.onEnd = account.onEnd;
  made.capacity = account.capacity;
  made.held = account.held;
  accounts[id] = Account{static_cast<int64_t>(account.amount), {}, 0, made};
  return {};
}

} // namespace pp::ledger::program::test

#endif
