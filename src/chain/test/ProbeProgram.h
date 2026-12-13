#pragma once
// A program that exists only in tests (projects/programs pg1): one method per host function, and
// nothing of its own. No network runs it.

#include "ledger/chain/AccountBuffer.h"
#include "ledger/chain/ErrorCodes.h"
#include "ledger/chain/Program.h"
#include "ledger/client/AccountIds.h"
#include "ledger/common/BinaryPack.hpp"

#include <cstdint>
#include <string>
#include <string_view>

namespace pp::ledger::chain_test {

/** The test program's id, and a second id a test node knows that no test network switches on. */
constexpr uint64_t kProbe = AccountIds::ID_FIRST_PROGRAM + 900;
constexpr uint64_t kUnlisted = kProbe + 1;

enum Method : uint16_t {
  M_PUT = 1,
  M_PAY,
  M_HOLD,
  M_SPAWN,
  M_FORWARD,
  M_PLEDGE,
  M_WHO,
  M_TALLY,
  M_PUT_THEN_FAIL,
  M_CLOCK,
  M_SWALLOW,
};

struct PutArgs {
  std::string key;
  uint64_t offset{0};
  std::string bytes;
  template <typename Archive>
  void serialize(Archive& ar) {
    ar & key & offset & bytes;
  }
};
struct PayArgs {
  uint64_t to{0};
  uint64_t tokenId{AccountBuffer::ID_GENESIS};
  uint64_t amount{0};
  template <typename Archive>
  void serialize(Archive& ar) {
    ar & to & tokenId & amount;
  }
};
struct HoldArgs {
  uint64_t held{0};
  template <typename Archive>
  void serialize(Archive& ar) {
    ar & held;
  }
};
struct SpawnArgs {
  uint64_t program{kProbe};
  std::string terms;
  uint64_t onEnd{AccountIds::ID_RECYCLE};
  uint64_t capacity{200};
  uint64_t amount{0};
  uint64_t held{0};
  template <typename Archive>
  void serialize(Archive& ar) {
    ar & program & terms & onEnd & capacity & amount & held;
  }
};
struct ForwardArgs {
  uint64_t account{0};
  uint16_t method{0};
  std::string args;
  uint64_t value{0};
  template <typename Archive>
  void serialize(Archive& ar) {
    ar & account & method & args & value;
  }
};
/** What M_WHO stores under "who". */
struct Seen {
  uint64_t caller{0};
  bool callerIsSigner{false};
  uint64_t value{0};
  bool operator==(const Seen&) const = default;
  template <typename Archive>
  void serialize(Archive& ar) {
    ar & caller & callerIsSigner & value;
  }
};
/** What M_TALLY stores under "tally". */
struct Tally {
  uint64_t count{0};
  int64_t sum{0};
  bool operator==(const Tally&) const = default;
  template <typename Archive>
  void serialize(Archive& ar) {
    ar & count & sum;
  }
};
/** What M_CLOCK stores under "now". */
struct Clock {
  uint64_t height{0};
  uint64_t slot{0};
  int64_t slotTime{0};
  uint64_t epoch{0};
  template <typename Archive>
  void serialize(Archive& ar) {
    ar & height & slot & slotTime & epoch;
  }
};
struct IdArg {
  uint64_t id{0};
  template <typename Archive>
  void serialize(Archive& ar) {
    ar & id;
  }
};

/** One method per host function, and nothing of its own. */
class Probe final : public program::Program {
public:
  chain_tx::Roe<void> checkCreate(const program::Creation& creation) const override {
    if (creation.account.terms == "refuse") {
      return refused("the probe refuses these terms");
    }
    return {};
  }

  chain_tx::Roe<void> call(program::Host& host, uint16_t method, std::string_view args) const override {
    const std::string raw(args);
    switch (method) {
      case M_PUT: {
        auto a = utl::binaryUnpack<PutArgs>(raw);
        return a ? host.writeStorage(a.value().key, a.value().offset, a.value().bytes) : badArgs();
      }
      case M_PAY: {
        auto a = utl::binaryUnpack<PayArgs>(raw);
        return a ? host.transfer(a.value().to, a.value().tokenId, a.value().amount) : badArgs();
      }
      case M_HOLD: {
        auto a = utl::binaryUnpack<HoldArgs>(raw);
        return a ? host.setHeld(a.value().held) : badArgs();
      }
      case M_SPAWN: {
        auto a = utl::binaryUnpack<SpawnArgs>(raw);
        if (!a) {
          return badArgs();
        }
        program::NewAccount account;
        account.program = a.value().program;
        account.terms = a.value().terms;
        account.onEnd = a.value().onEnd;
        account.capacity = a.value().capacity;
        account.amount = a.value().amount;
        account.held = a.value().held;
        auto id = host.create(account);
        if (!id) {
          return id.error();
        }
        return host.writeStorage("child", 0, utl::binaryPack(IdArg{id.value()}));
      }
      case M_FORWARD: {
        auto a = utl::binaryUnpack<ForwardArgs>(raw);
        return a ? host.call(a.value().account, a.value().method, a.value().args, a.value().value) : badArgs();
      }
      case M_PLEDGE:
        return host.setPledge(raw == "1");
      case M_WHO:
        return host.writeStorage("who", 0, utl::binaryPack(Seen{host.caller(), host.callerIsSigner(), host.value()}));
      case M_TALLY: {
        auto pledged = host.pledges();
        if (!pledged) {
          return pledged.error();
        }
        Tally tally;
        for (const auto& pledge : pledged.value()) {
          ++tally.count;
          tally.sum += pledge.balance;
        }
        return host.writeStorage("tally", 0, utl::binaryPack(tally));
      }
      case M_PUT_THEN_FAIL:
        if (auto put = host.writeStorage("doomed", 0, "x"); !put) {
          return put;
        }
        return refused("the probe fails after its write");
      case M_CLOCK: {
        const program::Now now = host.now();
        return host.writeStorage("now", 0, utl::binaryPack(Clock{now.height, now.slot, now.slotTime, now.epoch}));
      }
      case M_SWALLOW: {
        // A program that goes on after a change failed: the transaction fails all the same.
        auto a = utl::binaryUnpack<ForwardArgs>(raw);
        if (!a) {
          return badArgs();
        }
        (void)host.call(a.value().account, a.value().method, a.value().args, a.value().value);
        return host.writeStorage("after", 0, "x");
      }
      default:
        return refused("the probe has no method " + std::to_string(method));
    }
  }

private:
  static chain_tx::TxError refused(const std::string& why) { return chain_tx::TxError(chain_err::E_TX_PROGRAM, why); }
  static chain_tx::TxError badArgs() { return refused("the probe's arguments do not read"); }
};

} // namespace pp::ledger::chain_test
