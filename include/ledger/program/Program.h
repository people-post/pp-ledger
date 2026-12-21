#ifndef PP_LEDGER_PROGRAM_H
#define PP_LEDGER_PROGRAM_H

#include "common/ResultOrError.hpp"
#include "ledger/ledger/Account.h"
#include "ledger/ledger/AccountIds.h"
#include "ledger/ledger/ProgramAccount.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

/**
 * The program slot (projects/programs DESIGN § 5): what a program is to the ledger, and the host
 * functions, which are all a program reaches the ledger through (PG004). A built-in program is code
 * in the node behind this interface; a contract engine later runs behind the same one.
 *
 * This library knows the ledger's stored formats and nothing of the chain: a program cannot name the
 * accounts' buffer, a block or the network, only `Host`. The chain runs programs (its engine and its
 * two transaction handlers); it is not theirs to reach.
 */
namespace pp::ledger::program {

/**
 * Why a program, or a host function, said no. A program gives a message; a host function's error
 * also carries the ledger's code, which is kept when the program passes it on.
 */
struct Error : RoeErrorBase {
  using RoeErrorBase::RoeErrorBase;
};

template <typename T>
using Roe = ResultOrError<T, Error>;

/** What a program shows a person: a name and a value a line. */
using Lines = std::vector<std::pair<std::string, std::string>>;

/** The block a call runs in: every deadline is read against it, lazily (PG014). */
struct Now {
  uint64_t height{0};
  uint64_t slot{0};
  /** The slot's start, Unix seconds. */
  int64_t slotTime{0};
  uint64_t epoch{0};
};

/**
 * What a program reads of the network (projects/programs § 12), from the config in force for the
 * block. The ledger's own facts are fields; each program's parameters are its own bytes, which only
 * it reads and checks (`Program::checkParams`, PG030). Seconds are converted to slots by the program
 * with `slotDuration`.
 */
struct Network {
  uint64_t slotDuration{0};
  /** The most accounts pledged to one program account. */
  uint32_t maxPledges{0};
  /** How often an account renews and pays its rent, in seconds (the checkpoint's least age). */
  uint64_t renewalSeconds{0};
  /** How long a block may take to become final at most, in seconds (PG046). */
  uint64_t finalitySeconds{0};
  /** The network a signature binds to. */
  std::string networkId;
  /** Each program's parameters, by program id: bytes its program wrote. */
  std::map<uint64_t, std::string> params;

  /** `program`'s parameter bytes; none when the network sets none. */
  const std::string* paramsOf(uint64_t program) const {
    const auto it = params.find(program);
    return it == params.end() ? nullptr : &it->second;
  }
};

/** An account as a program reads it: current state only. */
struct AccountView {
  /** Its keys, balances and `pledgedTo`. */
  Wallet wallet;
  /** A program account's program, terms, `held`, pledges and storage; none for any other account. */
  std::shared_ptr<const ProgramAccount> program;
};

/** An account pledged to the running account, and the native balance it holds now. */
struct Pledge {
  uint64_t accountId{0};
  int64_t balance{0};
};

/** A program account to make. */
struct NewAccount {
  uint64_t program{0};
  std::string terms;
  /** Where its balances go if it ends. */
  uint64_t onEnd{AccountIds::ID_RECYCLE};
  uint64_t capacity{0};
  /** Native funding from its creator, and how much of it starts held. */
  uint64_t amount{0};
  uint64_t held{0};
};

/**
 * The host functions, for one running call. Every function that changes something is all or nothing
 * with the transaction: an error from any of them undoes the whole transaction, whatever the program
 * does with it after. Reading fails without that: a program may ask for an account that is not
 * there. Checks of statements and paths join the list with their formats.
 */
class Host {
public:
  virtual ~Host() = default;

  /** The account whose program runs. */
  virtual uint64_t self() const = 0;
  /** Who called: the transaction's signer, or the program account that called (never the signer behind one). */
  virtual uint64_t caller() const = 0;
  /** The signer called directly: no program in between. */
  virtual bool callerIsSigner() const = 0;
  /** Native tokens the caller paid into the running account with this call. */
  virtual uint64_t value() const = 0;
  virtual Now now() const = 0;
  virtual const Network& network() const = 0;
  /**
   * The finalized slot, as the chain's headers say (never a node's clock): the slot of the highest
   * block whose `finalAt` is at or before the start of the slot `now()` names; 0 when none is. A limit
   * this slot has passed can no longer move by a rewind.
   */
  virtual Roe<uint64_t> finalizedSlot() = 0;
  /**
   * Key `index` of the transaction's signer, when that key signed this transaction: refused for a key
   * the signer's account doesn't have, or one whose signature the record doesn't carry.
   */
  virtual Roe<std::string> signerKey(uint32_t index) = 0;
  /** What one renewal period of `account`'s rent costs, as the network charges it. */
  virtual Roe<uint64_t> rentOf(const NewAccount& account) = 0;

  /** The running account's own program fields, as the call has left them so far. */
  virtual const ProgramAccount& state() const = 0;
  /** Any account, as the transaction has left it so far. */
  virtual Roe<AccountView> readAccount(uint64_t accountId) = 0;
  /** The accounts pledged to the running account (each names it back), ascending. */
  virtual Roe<std::vector<Pledge>> pledges() = 0;

  /** Moves the running account's tokens to an account that exists; never its `held` native balance. */
  virtual Roe<void> transfer(uint64_t toAccountId, uint64_t tokenId, uint64_t amount) = 0;
  /** The running account's `held`: at most its native balance. */
  virtual Roe<void> setHeld(uint64_t held) = 0;
  /** Writes a range of the running account's storage (`ProgramAccount::write`), within its capacity. */
  virtual Roe<void> writeStorage(std::string_view key, uint64_t offset, std::string_view bytes) = 0;
  /**
   * Creates a program account at the next id the transaction named, funded from the running account,
   * which is its creator. The id.
   */
  virtual Roe<uint64_t> create(const NewAccount& account) = 0;
  /**
   * Calls another program account's method, paying `value` native tokens into it first. The callee
   * sees the running account as its caller. Refused for an account already running in this
   * transaction (no re-entry) and past the network's call depth.
   */
  virtual Roe<void> call(uint64_t accountId, uint16_t method, std::string_view args, uint64_t value) = 0;
  /**
   * The signer's pledge: to the running account, or cleared. Only when the signer called directly:
   * its signature is its consent. Setting needs the signer to be an ordinary account with no pledge
   * that counts, and room in the running account (its capacity, the network's `maxPledges`).
   */
  virtual Roe<void> setPledge(bool pledged) = 0;
};

/** What a program is asked before an account running it is made. */
struct Creation {
  const NewAccount& account;
  uint64_t accountId{0};
  /** Who makes it: the transaction's signer, or the program account that called `create`. */
  uint64_t creator{0};
  bool creatorIsSigner{true};
  Now now;
  Network network;
  /** Any account, as the transaction has left it so far (`Host::readAccount`): read only (PG046). */
  std::function<Roe<AccountView>(uint64_t accountId)> readAccount;
  /** The rent an account would pay per renewal (`Host::rentOf`; PG046). */
  std::function<Roe<uint64_t>(const NewAccount& account)> rentOf;
};

/**
 * A program: fixed behaviour under one id (PG003). Deterministic, with no state of its own: all it
 * knows is its arguments and what the host functions return.
 */
class Program {
public:
  virtual ~Program() = default;
  /** May this account be made? Its terms, capacity and funding, and who makes it. Changes nothing. */
  virtual Roe<void> checkCreate(const Creation& creation) const = 0;
  /** Runs `method`; an unknown method is an error. */
  virtual Roe<void> call(Host& host, uint16_t method, std::string_view args) const = 0;

  /**
   * Its network parameters (PG030): the bytes a new network starts with. Empty for a program that
   * takes none.
   */
  virtual std::string defaultParams() const { return {}; }
  /** May a network set these parameter bytes? They read, exactly, and keep to the program's bounds. */
  virtual Roe<void> checkParams(std::string_view params) const;
  /** These parameter bytes as a person reads them. Bytes that don't read: none. */
  virtual Lines describeParams(std::string_view params) const;

  /**
   * How a program shows itself to a person (PG031): tools and operation files show program records
   * from these, and know nothing of any one program. Bytes that don't read: no lines.
   */
  /** Its name: one lowercase word. */
  virtual std::string name() const { return {}; }
  /** An account's terms. */
  virtual Lines describeTerms(std::string_view terms) const;
  /** A call: `method`'s name, then its arguments. An unknown method: none. */
  virtual Lines describeCall(uint16_t method, std::string_view args) const;
  /** An account's state, from its storage. */
  virtual Lines describeState(const ProgramAccount& account) const;
};

/**
 * Parameter bytes read as `P` (PG030): `P::decode` takes exactly these bytes, and `P::check` the
 * program's bounds. A program's `checkParams` and every read of its parameters go through here.
 */
template <typename P>
Roe<P> readParams(std::string_view bytes) {
  auto read = P::decode(bytes);
  if (!read) {
    return Error(read.error().message);
  }
  if (auto kept = read.value().check(); !kept) {
    return kept.error();
  }
  return std::move(read).value();
}

/** Program `id`'s parameters as the network sets them: refused when it sets none. */
template <typename P>
Roe<P> paramsOf(const Network& network, uint64_t id) {
  const std::string* bytes = network.paramsOf(id);
  if (bytes == nullptr) {
    return Error("The network sets no parameters for program " + std::to_string(id));
  }
  return readParams<P>(*bytes);
}

/** The programs a node can run, by id. A network runs the ones its config switches on. */
class Registry {
public:
  void add(uint64_t programId, std::shared_ptr<const Program> program);
  const Program* find(uint64_t programId) const;
  /** Every program's id, ascending. */
  std::vector<uint64_t> ids() const;

  /** The built-in programs. */
  static const Registry& builtIn();

private:
  std::map<uint64_t, std::shared_ptr<const Program>> programs_;
};

} // namespace pp::ledger::program

#endif
