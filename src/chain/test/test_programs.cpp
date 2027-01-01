// The program slot (projects/programs pg1): the program account, T_PROGRAM_CREATE and T_PROGRAM_CALL,
// the host functions, chained calls, effects, rent above `held` and `onEnd` — with a program
// that exists only here. No network runs it: a real program is switched on by a network's config.

#include "ChainFixtures.h"
#include "ProbeProgram.h"

#include "chain/ImportTxHandler.h"
#include "chain/EndUserTxHandler.h"
#include "chain/ProgramEngine.h"
#include "ledger/chain/ConfigPolicy.h"
#include "ledger/program/Bond.h"
#include "ledger/program/BuiltIn.h"
#include "ledger/program/Challenge.h"
#include "ledger/program/Distribution.h"
#include "ledger/program/Owner.h"
#include "ledger/program/Statement.h"
#include "ledger/program/Tree.h"
#include "ledger/program/Program.h"
#include "ledger/program/Series.h"
#include "ledger/program/Vault.h"
#include "ledger/ledger/ProgramAccount.h"
#include "ledger/client/AccountAttachment.h"
#include "common/Serialize.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

using namespace pp::ledger;
using namespace pp::ledger::chain_test;

namespace {

constexpr uint64_t kNative = AccountBuffer::ID_GENESIS;

constexpr uint64_t kAlice = AccountIds::ID_FIRST_USER + 1;
constexpr uint64_t kBob = AccountIds::ID_FIRST_USER + 2;
/** Program accounts take ids from here. */
constexpr uint64_t kP = AccountIds::ID_FIRST_USER + 100;

template <typename T>
T unpacked(const std::string& bytes) {
  auto value = utl::binaryUnpack<T>(bytes);
  EXPECT_TRUE(value.isOk());
  return value ? value.value() : T{};
}

bool contains(const std::string& text, const std::string& part) {
  return text.find(part) != std::string::npos;
}

/**
 * A producer and a peer on one genesis, both knowing the probe: every block is sealed by the
 * producer and checked in full by the peer, so what the leader's draft computed is what a validator
 * recomputes.
 */
struct Net {
  ComposeHarness h;
  program::Registry registry;
  Ledger::ChainNode tip;
  uint64_t nextIdempotentId{1};
  std::map<uint64_t, utl::MlDsaKeyPair> keys;

  explicit Net(const std::function<void(Chain::BlockChainConfig&)>& tweak = {}) {
    registry.add(kProbe, std::make_shared<Probe>());
    registry.add(kUnlisted, std::make_shared<Probe>());
    h.SetUp([&](Chain::BlockChainConfig& config) {
      config.programs.enabled = {kProbe};
      if (tweak) {
        tweak(config);
      }
    });
    h.producer.setPrograms(registry);
    h.peer.setPrograms(registry);
    tip = h.genesis;
  }
  ~Net() { h.TearDown(); }

  std::string networkId() const { return h.producer.getNetworkId(); }
  /** The next block goes in this slot, if it is later than the one after the tip. */
  uint64_t nextAt{0};
  uint64_t nextSlot() const { return std::max(tip.block.slot + 1, nextAt); }
  /** Both clocks at the end of `slot`: the slot a leader then drafts and seals. */
  void clockAt(uint64_t slot) {
    h.producer.setClockOverride(h.producer.getSlotEndTime(slot));
    h.peer.setClockOverride(h.peer.getSlotEndTime(slot));
  }

  /** "" once the next block holding `records` is on the producer and, checked in full, on the peer. */
  std::string commit(const std::vector<Ledger::Record>& records) {
    const uint64_t slot = nextSlot();
    clockAt(slot);
    (void)h.producer.refreshStakeholders(slot);
    if (auto seed = h.producer.ensureEpochSeed(h.producer.getEpochFromSlot(slot)); !seed) {
      return "seed: " + seed.error().message;
    }
    auto leader = h.producer.getSlotLeader(slot);
    if (!leader) {
      return "leader: " + leader.error().message;
    }
    auto block = h.producer.linkNextBlock(tip, slot, leader.value(), h.producer.getSlotEndTime(slot), records);
    if (auto sealed = h.producer.sealBlock(block); !sealed) {
      return "seal: " + sealed.error().message;
    }
    signAsLeader(block, networkId());
    if (auto added = h.producer.addBlock(block); !added) {
      return "producer: " + added.error().message;
    }
    if (auto added = h.peer.addBlock(block); !added) {
      return "peer: " + added.error().message;
    }
    tip = block;
    return {};
  }

  /** `record` as the leader's draft of the next block takes it (a call completed), or why not in `error`. */
  std::optional<Ledger::Record> lead(AccountBuffer& draft, Ledger::Record record, std::string* error = nullptr) {
    clockAt(nextSlot());
    std::string completed;
    auto added = h.producer.addBufferTransaction(draft, record, kTestMinerId, &completed);
    if (!added) {
      if (error) {
        *error = added.error().message;
      }
      return std::nullopt;
    }
    if (!completed.empty()) {
      record.data = std::move(completed);
    }
    return record;
  }
  /** Why a fresh draft refuses `record`; "" if it takes it. */
  std::string refusal(const Ledger::Record& record) {
    AccountBuffer draft;
    std::string error;
    return lead(draft, record, &error) ? std::string() : error;
  }
  /** Drafted alone, then committed: "" or why not. */
  std::string run(const Ledger::Record& record) {
    AccountBuffer draft;
    std::string error;
    auto done = lead(draft, record, &error);
    return done ? commit({*done}) : "draft: " + error;
  }

  template <typename Tx>
  Ledger::Record signedBy(uint64_t signer, uint16_t type, const Tx& tx) {
    return makeRecord(type, tx, keys.at(signer), networkId());
  }
  /** As the slot leader signs the records it writes itself. */
  Ledger::Record signedByLeader(Ledger::Record record) {
    record.signatures = {signMessage(testLeaderKeys().at(kTestMinerId), record.signingMessage(networkId()))};
    return record;
  }

  void addUser(uint64_t id, int64_t balance) {
    keys[id] = makeKeyPair();
    Ledger::TxNewUser tx;
    tx.fromWalletId = AccountBuffer::ID_RESERVE;
    tx.toWalletId = id;
    tx.amount = static_cast<uint64_t>(balance);
    tx.fee = 6; // meta fee 1 + newAccountFee 5
    tx.meta = makeUserAccount(keys[id].publicKey, balance).ltsToString();
    tx.idempotentId = nextIdempotentId++;
    tx.validationTsMax = 3600;
    ASSERT_EQ(commit({makeRecord(Ledger::T_NEW_USER, tx, h.reserveKey, networkId())}), "");
  }

  /** A probe account for `id`, paid for by `from`: capacity 200, so its rent is the base fee. */
  Ledger::TxProgramCreate creation(uint64_t from, uint64_t id, uint64_t amount = 0, uint64_t held = 0) {
    Ledger::TxProgramCreate tx;
    tx.fromWalletId = from;
    tx.toWalletId = id;
    tx.program = kProbe;
    tx.onEnd = AccountIds::ID_RECYCLE;
    tx.capacity = 200;
    tx.amounts = token_amounts::nativeOnly(amount);
    tx.held = token_amounts::nativeOnly(held);
    tx.fee = 6; // rent 1 + newAccountFee 5
    tx.meta = "t";
    tx.idempotentId = nextIdempotentId++;
    tx.validationTsMax = 3600;
    return tx;
  }
  void create(uint64_t from, uint64_t id, uint64_t amount = 0, uint64_t held = 0) {
    ASSERT_EQ(run(signedBy(from, Ledger::T_PROGRAM_CREATE, creation(from, id, amount, held))), "");
  }

  Ledger::TxProgramCall calling(uint64_t from, uint64_t account, uint16_t method, std::string args = {}) {
    Ledger::TxProgramCall tx;
    tx.fromWalletId = from;
    tx.toWalletId = account;
    tx.method = method;
    tx.fee = 20;
    tx.meta = std::move(args);
    tx.idempotentId = nextIdempotentId++;
    tx.validationTsMax = 3600;
    return tx;
  }
  std::string call(uint64_t from, uint64_t account, uint16_t method, std::string args = {}) {
    return run(signedBy(from, Ledger::T_PROGRAM_CALL, calling(from, account, method, std::move(args))));
  }
  std::string callRefusal(uint64_t from, uint64_t account, uint16_t method, std::string args = {}) {
    return refusal(signedBy(from, Ledger::T_PROGRAM_CALL, calling(from, account, method, std::move(args))));
  }

  int64_t balance(uint64_t id) {
    auto account = h.producer.getAccount(id);
    EXPECT_TRUE(account.isOk()) << "account " << id;
    if (!account) {
      return 0;
    }
    const auto it = account.value().wallet.mBalances.find(kNative);
    return it == account.value().wallet.mBalances.end() ? 0 : it->second;
  }
  bool exists(uint64_t id) { return h.producer.getAccount(id).isOk(); }
  ProgramAccount state(uint64_t id) {
    ProgramAccount state;
    auto account = h.producer.getAccount(id);
    EXPECT_TRUE(account.isOk()) << "account " << id;
    if (account) {
      EXPECT_TRUE(state.ltsFromString(account.value().meta)) << "account " << id;
    }
    return state;
  }
};

/** Accounts made by hand, for a run of the engine with no chain: users with 500, program accounts of the probe. */
void fillAccounts(AccountBuffer& bank, const std::vector<uint64_t>& ids) {
  for (uint64_t id : ids) {
    Client::UserAccount account;
    if (id >= kP) {
      ProgramAccount state;
      state.program = kProbe;
      state.capacity = 200;
      account.meta = state.ltsToString();
      account.wallet.mBalances[kNative] = 100;
    } else {
      account = makeUserAccount("key", 500);
    }
    auto made = AccountBuffer::makeAccount(id, 3, account.wallet, account.meta);
    ASSERT_TRUE(made.isOk());
    ASSERT_TRUE(bank.add(made.value()).isOk());
  }
}

std::string forward(uint64_t account, uint16_t method, std::string args = {}, uint64_t value = 0) {
  return utl::binaryPack(ForwardArgs{account, method, std::move(args), value});
}

// --- the attachment ---

TEST(ProgramAccountTest, ReadsOnlyItsOwnExactBytes) {
  ProgramAccount account;
  account.program = kProbe;
  account.terms = "terms";
  account.capacity = 100;
  account.held = token_amounts::nativeOnly(5);
  account.storage["k"] = "v";
  const std::string bytes = account.ltsToString();
  EXPECT_TRUE(ProgramAccount::isAttachment(bytes));
  EXPECT_FALSE(ProgramAccount::isAttachment(AccountAttachment::emptySerialized()));
  EXPECT_FALSE(ProgramAccount::isAttachment(""));

  ProgramAccount read;
  ASSERT_TRUE(read.ltsFromString(bytes));
  EXPECT_EQ(read, account);
  EXPECT_FALSE(read.ltsFromString(bytes + "x")) << "bytes after it";
  EXPECT_FALSE(read.ltsFromString(bytes.substr(0, bytes.size() - 1))) << "cut short";
  EXPECT_FALSE(read.ltsFromString(AccountAttachment::emptySerialized())) << "an ordinary attachment";

  ProgramAccount tight = account; // 16 + 1 + 1 for the entry
  tight.capacity = account.stateBytes();
  EXPECT_EQ(tight.capacity, 18u);
  EXPECT_TRUE(read.ltsFromString(tight.ltsToString()));
  tight.capacity -= 1;
  EXPECT_FALSE(read.ltsFromString(tight.ltsToString())) << "state past its capacity";
}

TEST(ProgramAccountTest, WritesARangeWithinItsCapacity) {
  ProgramAccount account;
  account.terms = "seven b";
  account.capacity = 40;
  const uint64_t rent = account.rentBytes();
  ASSERT_TRUE(account.write("k", 0, "abcd"));
  EXPECT_EQ(account.stateBytes(), 21u);
  ASSERT_TRUE(account.write("k", 6, "zz")); // the gap fills with zeros
  EXPECT_EQ(account.storage["k"], std::string("abcd\0\0zz", 8));
  ASSERT_TRUE(account.write("k", 2, "XY")); // in place: the rest stays
  EXPECT_EQ(account.storage["k"], std::string("abXY\0\0zz", 8));
  EXPECT_EQ(account.stateBytes(), 25u);

  const ProgramAccount before = account;
  EXPECT_FALSE(account.write("big", 0, std::string(30, 'x')));
  EXPECT_FALSE(account.write("k", 30, "x")) << "an offset past the capacity";
  EXPECT_EQ(account, before) << "a refused write changes nothing";

  // Rent is on the attachment at capacity, whatever the state takes now.
  EXPECT_EQ(account.rentBytes(), rent);
  EXPECT_EQ(rent, 52u + account.terms.size() + account.capacity);
}

// PG052: `held` is a map by token in one form only: each limit tried at 0 and at its most.
TEST(ProgramAccountTest, HoldsAMapByTokenInOneFormOnly) {
  static constexpr uint64_t kMost = std::numeric_limits<uint64_t>::max();
  const uint64_t issued = AccountIds::ID_FIRST_ISSUED;
  auto reads = [](const std::string& bytes) { return ProgramAccount().ltsFromString(bytes); };
  ProgramAccount account;
  account.program = kProbe;

  // No entry; then the native entry at its most, in its 8-byte place: nothing inside capacity.
  EXPECT_TRUE(reads(account.ltsToString()));
  account.held = {{AccountIds::ID_GENESIS, kMost}};
  EXPECT_EQ(account.stateBytes(), 0u);
  ASSERT_TRUE(reads(account.ltsToString()));

  // Sixteen entries, the native one and 15 others at their most: each other one 16 bytes inside capacity.
  for (uint64_t i = 0; i < 15; ++i) {
    account.held[issued + i] = kMost;
  }
  ASSERT_EQ(account.held.size(), token_amounts::kMaxEntries);
  EXPECT_EQ(account.stateBytes(), 15 * token_amounts::kEntryBytes);
  EXPECT_FALSE(reads(account.ltsToString())) << "past its capacity";
  account.capacity = account.stateBytes();
  ProgramAccount read;
  ASSERT_TRUE(read.ltsFromString(account.ltsToString()));
  EXPECT_EQ(read, account);
  account.capacity -= 1;
  EXPECT_FALSE(reads(account.ltsToString())) << "one byte short";
  account.capacity += 1;

  // Seventeen: more than the bytes take, whatever the capacity.
  ProgramAccount over = account;
  over.capacity += token_amounts::kEntryBytes;
  over.held[issued + 15] = 1;
  EXPECT_FALSE(reads(over.ltsToString()));

  // A zero amount: no second way to write an absent entry.
  ProgramAccount zero = account;
  zero.held[issued] = 0;
  EXPECT_FALSE(reads(zero.ltsToString()));
  zero.held = {{AccountIds::ID_GENESIS, 0}};
  EXPECT_FALSE(reads(zero.ltsToString()));

  // Out of order, or a token twice: bytes no map writes.
  ProgramAccount two;
  two.program = kProbe;
  two.capacity = 2 * token_amounts::kEntryBytes;
  two.held = {{issued, 1}, {issued + 1, 2}};
  const std::string bytes = two.ltsToString();
  ASSERT_TRUE(reads(bytes));
  auto entry = [](uint64_t token, uint64_t amount) {
    std::ostringstream oss(std::ios::binary);
    pp::OutputArchive ar(oss);
    ar & token & amount;
    return oss.str();
  };
  const std::string first = entry(issued, 1);
  const std::string second = entry(issued + 1, 2);
  const auto at = bytes.find(first + second);
  ASSERT_NE(at, std::string::npos);
  std::string swapped = bytes;
  swapped.replace(at, first.size() + second.size(), second + first);
  EXPECT_FALSE(reads(swapped)) << "out of order";
  std::string twice = bytes;
  twice.replace(at, first.size() + second.size(), first + entry(issued, 2));
  EXPECT_FALSE(reads(twice)) << "a token twice";
}

// The first form (tag 0x70670001, one native `held`) was on no chain: it reads as neither a program attachment
// nor an ordinary one, so no account carries it.
TEST(ProgramAccountTest, TheFirstFormReadsAsNeitherAttachment) {
  ProgramAccount account;
  account.program = kProbe;
  account.terms = "terms";
  account.capacity = 100;
  account.held = token_amounts::nativeOnly(5);
  account.storage["k"] = "v";
  std::ostringstream oss(std::ios::binary);
  pp::OutputArchive ar(oss);
  const uint64_t held = 5;
  ar& ProgramAccount::TAG_V1& account.program & account.terms & account.onEnd & account.capacity & held &
      account.storage;
  std::string retagged = account.ltsToString(); // today's layout under the old tag
  const std::string first = oss.str();
  retagged.replace(0, sizeof(uint32_t), first.substr(0, sizeof(uint32_t)));
  auto anyPublisher = [](uint64_t) { return true; };
  for (const std::string& bytes : {first, retagged}) {
    EXPECT_FALSE(ProgramAccount::isAttachment(bytes));
    EXPECT_FALSE(ProgramAccount().ltsFromString(bytes));
    EXPECT_FALSE(AccountAttachment::parseAndValidate(bytes, anyPublisher).isOk()) << "not an ordinary one either";
  }
  EXPECT_TRUE(ProgramAccount().ltsFromString(account.ltsToString())) << "the form in force";
}

// A create's and a call's amounts by token are read in the one form of `held`: limits at 0 and at their most.
TEST(ProgramRecordsTest, AmountsByTokenReadInOneFormOnly) {
  static constexpr uint64_t kMost = std::numeric_limits<uint64_t>::max();
  auto decodes = [](uint16_t type, const std::string& data) {
    Ledger::Record record;
    record.type = type;
    record.data = data;
    return record.decode().isOk();
  };
  auto sixteen = [] {
    TokenAmounts amounts{{AccountIds::ID_GENESIS, kMost}};
    for (uint64_t i = 0; i < 15; ++i) {
      amounts[AccountIds::ID_FIRST_ISSUED + i] = kMost;
    }
    return amounts;
  };
  Ledger::TxProgramCreate create;
  create.program = kProbe;
  create.meta = "t";
  Ledger::TxProgramCall call;
  call.toWalletId = kP;

  EXPECT_TRUE(decodes(Ledger::T_PROGRAM_CREATE, utl::binaryPack(create))) << "nothing paid, nothing held";
  EXPECT_TRUE(decodes(Ledger::T_PROGRAM_CALL, utl::binaryPack(call)));
  create.amounts = sixteen();
  create.held = sixteen();
  call.amounts = sixteen();
  EXPECT_TRUE(decodes(Ledger::T_PROGRAM_CREATE, utl::binaryPack(create))) << "sixteen entries at their most";
  EXPECT_TRUE(decodes(Ledger::T_PROGRAM_CALL, utl::binaryPack(call)));

  for (const auto& change : std::vector<std::function<void(TokenAmounts&)>>{
           [](TokenAmounts& a) { a[AccountIds::ID_FIRST_ISSUED + 15] = 1; }, // seventeen
           [](TokenAmounts& a) { a[AccountIds::ID_FIRST_ISSUED] = 0; },      // a zero amount
       }) {
    Ledger::TxProgramCreate badAmounts = create;
    change(badAmounts.amounts);
    EXPECT_FALSE(decodes(Ledger::T_PROGRAM_CREATE, utl::binaryPack(badAmounts)));
    Ledger::TxProgramCreate badHeld = create;
    change(badHeld.held);
    EXPECT_FALSE(decodes(Ledger::T_PROGRAM_CREATE, utl::binaryPack(badHeld)));
    Ledger::TxProgramCall badCall = call;
    change(badCall.amounts);
    EXPECT_FALSE(decodes(Ledger::T_PROGRAM_CALL, utl::binaryPack(badCall)));
  }
}

// Known answer, computed apart from this code from the bytes WIRE_SCHEMA states for the program account's second
// form (PG052): tag, program, terms, onEnd, capacity, `held` by token, storage.
TEST(ProgramAccountTest, KnownAnswer) {
  ProgramAccount account;
  account.program = program::BuiltIn::SERIES;
  account.terms = "t";
  account.onEnd = AccountIds::ID_RECYCLE;
  account.capacity = 16;
  account.held = {{AccountIds::ID_GENESIS, 5}, {AccountIds::ID_FIRST_ISSUED, 7}};
  EXPECT_EQ(utl::hexEncode(account.ltsToString()),
            "7067000200000000000100010000000000000001740000000000000004000000000000001000000000000000020000000000000000"
            "0000000000000005000000000010000000000000000000070000000000000000");
}

TEST(ProgramEffectsTest, CarryOnlyThePartsACallChanged) {
  Ledger::ProgramEffects effects;
  Ledger::ProgramEffects::Account paid;
  paid.id = 5;
  paid.deltas[kNative] = -3;
  Ledger::ProgramEffects::Account wrote;
  wrote.id = 9;
  wrote.held = TokenAmounts{}; // present, and empty: nothing held
  wrote.writes.push_back({"k", 4, "v"});
  effects.accounts = {paid, wrote};
  const std::string bytes = utl::binaryPack(effects);
  auto read = utl::binaryUnpack<Ledger::ProgramEffects>(bytes);
  ASSERT_TRUE(read.isOk());
  EXPECT_EQ(read.value().accounts, effects.accounts);
  EXPECT_EQ(paid.flags(), Ledger::ProgramEffects::Account::F_DELTAS);
  EXPECT_LT(utl::binaryPack(Ledger::ProgramEffects{{paid}}).size(), 50u) << "a balance change alone stays small";
}

TEST(ProgramConfigTest, ProgramSettingsAreChecked) {
  ProgramsConfig good = chain_genesis::defaultPrograms();
  good.enabled = {kProbe, kUnlisted};
  good.closed = {kUnlisted};
  good.costs = {{kProbe, 1, 5}, {kProbe, 2, 0}, {kUnlisted, 1, 9}};
  ASSERT_TRUE(chain_tx::validatePrograms(good).isOk());
  EXPECT_EQ(good.costOf(kProbe, 1), 5u);
  EXPECT_EQ(good.costOf(kProbe, 7), 0u) << "a method not listed costs nothing more";

  auto refused = [&](const std::function<void(ProgramsConfig&)>& change) {
    ProgramsConfig bad = good;
    change(bad);
    return !chain_tx::validatePrograms(bad).isOk();
  };
  EXPECT_TRUE(refused([](ProgramsConfig& c) { c.enabled = {kUnlisted, kProbe}; }));
  EXPECT_TRUE(refused([](ProgramsConfig& c) { c.enabled.push_back(AccountIds::ID_FIRST_USER); })) << "not a program id";
  EXPECT_TRUE(refused([](ProgramsConfig& c) { c.closed = {kProbe + 7}; })) << "closed but not on";
  EXPECT_TRUE(refused([](ProgramsConfig& c) { c.maxCallDepth = 0; }));
  EXPECT_TRUE(refused([](ProgramsConfig& c) { c.maxCallDepth = chain_tx::kMaxProgramCallDepth + 1; }));
  EXPECT_TRUE(refused([](ProgramsConfig& c) { c.maxPledges = chain_tx::kMaxProgramPledges + 1; }));
  EXPECT_TRUE(refused([](ProgramsConfig& c) { c.costs = {{kProbe, 2, 0}, {kProbe, 1, 5}}; })) << "costs in order";
  // Each program's parameters are its own bytes, checked by the program (PG030).
  using program::BuiltIn;
  namespace series = program::series;
  namespace bond = program::bond;
  namespace challenge = program::challenge;
  namespace distribution = program::distribution;
  ASSERT_NE(good.paramsOf(BuiltIn::SERIES), nullptr) << "a new network has every program's defaults";
  EXPECT_EQ(*good.paramsOf(BuiltIn::SERIES), series::Params{}.encode());
  auto set = [](ProgramsConfig& c, uint64_t id, const std::string& bytes) {
    for (auto& entry : c.params) {
      if (entry.program == id) {
        entry.bytes = bytes;
      }
    }
  };
  auto seriesWith = [&](const std::function<void(series::Params&)>& change) {
    return refused([&](ProgramsConfig& c) {
      series::Params p;
      change(p);
      set(c, BuiltIn::SERIES, p.encode());
    });
  };
  EXPECT_TRUE(seriesWith([](series::Params& p) { p.maxKept = 0; }));
  EXPECT_TRUE(seriesWith([](series::Params& p) { p.maxKept = series::Params::MAX_KEPT + 1; }));
  EXPECT_TRUE(seriesWith([](series::Params& p) { p.graceMinSeconds = p.graceMaxSeconds + 1; })) << "least above most";
  EXPECT_TRUE(seriesWith([](series::Params& p) { p.graceMaxSeconds = series::Params::MAX_GRACE_SECONDS + 1; }));
  EXPECT_TRUE(seriesWith([](series::Params& p) { p.lateFeeMin = series::Params::FEE_PARTS + 1; }));
  EXPECT_TRUE(refused([&](ProgramsConfig& c) { set(c, BuiltIn::DISTRIBUTION, distribution::Params{3}.encode()); }))
      << "a power of two";
  EXPECT_TRUE(refused([&](ProgramsConfig& c) {
    set(c, BuiltIn::DISTRIBUTION, distribution::Params{distribution::Params::MAX_SHARD_LEAVES * 2}.encode());
  }));
  EXPECT_TRUE(refused([&](ProgramsConfig& c) { set(c, BuiltIn::BOND, bond::Params{3600, 0}.encode()); }));
  EXPECT_TRUE(refused([&](ProgramsConfig& c) {
    set(c, BuiltIn::BOND, bond::Params{bond::Params::MAX_RELEASE_DELAY_SECONDS + 1, 1}.encode());
  }));
  EXPECT_TRUE(refused([&](ProgramsConfig& c) {
    set(c, BuiltIn::BOND, bond::Params{3600, 1, bond::Params::MAX_CHECK_WINDOW_SECONDS + 1, 1'000}.encode());
  }));
  EXPECT_TRUE(refused([&](ProgramsConfig& c) { set(c, BuiltIn::BOND, bond::Params{3600, 1, 0, 10'001}.encode()); }));
  // A network made before PG038 carries version 1 in every config it updates: it still reads.
  const std::string v1 = std::string(1, '\x01') + bond::Params{}.encode().substr(1, 8 + 4);
  EXPECT_FALSE(refused([&](ProgramsConfig& c) { set(c, BuiltIn::BOND, v1); }));
  ASSERT_TRUE(bond::Params::decode(v1).isOk());
  EXPECT_EQ(bond::Params::decode(v1).value().proverShareMax, bond::Params{}.proverShareMax) << "the default";
  EXPECT_TRUE(refused([&](ProgramsConfig& c) { set(c, BuiltIn::CHALLENGE, challenge::Params{0, 3600}.encode()); }));
  EXPECT_TRUE(refused([&](ProgramsConfig& c) {
    set(c, BuiltIn::CHALLENGE, challenge::Params{100, challenge::Params::MIN_ANSWER_WINDOW_SECONDS - 1}.encode());
  }));
  EXPECT_TRUE(refused([&](ProgramsConfig& c) {
    set(c, BuiltIn::CHALLENGE, challenge::Params{100, challenge::Params::MAX_ANSWER_WINDOW_SECONDS + 1}.encode());
  }));
  EXPECT_TRUE(refused([&](ProgramsConfig& c) { set(c, BuiltIn::SERIES, series::Params{}.encode() + "x"); }))
      << "bytes that don't read";
  EXPECT_TRUE(refused([&](ProgramsConfig& c) {
    set(c, BuiltIn::SERIES, "\x02" + series::Params{}.encode().substr(1));
  })) << "another version";
  EXPECT_TRUE(refused([](ProgramsConfig& c) { std::swap(c.params[0], c.params[1]); })) << "params in order";
  EXPECT_TRUE(refused([](ProgramsConfig& c) { c.params.push_back({kProbe + 7, ""}); })) << "a program this node lacks";
  ProgramsConfig withSeries = good;
  withSeries.enabled = {BuiltIn::SERIES, kProbe, kUnlisted};
  EXPECT_TRUE(chain_tx::validatePrograms(withSeries).isOk());
  withSeries.params.erase(withSeries.params.begin());
  EXPECT_FALSE(chain_tx::validatePrograms(withSeries).isOk()) << "on, and takes params the config doesn't set";
  EXPECT_TRUE(refused([](ProgramsConfig& c) { c.costs = {{kProbe + 7, 1, 5}}; })) << "a cost for a program not on";

  // A change: on stays on, closed stays closed; anything else may move.
  ProgramsConfig next = good;
  next.enabled = {kProbe, kUnlisted, kUnlisted + 1};
  next.costs.clear();
  next.maxPledges = 8;
  EXPECT_TRUE(chain_tx::validateProgramsChange(next, good).isOk());
  next.enabled = {kUnlisted};
  EXPECT_FALSE(chain_tx::validateProgramsChange(next, good).isOk());
  next = good;
  next.closed.clear();
  EXPECT_FALSE(chain_tx::validateProgramsChange(next, good).isOk());
}

// --- the two transactions ---

TEST(ProgramsTest, BothTypesAreRefusedWhileNoProgramIsOn) {
  Net net([](Chain::BlockChainConfig& config) { config.programs.enabled.clear(); });
  net.addUser(kAlice, 1000);
  const auto create = net.signedBy(kAlice, Ledger::T_PROGRAM_CREATE, net.creation(kAlice, kP));
  const auto call = net.signedBy(kAlice, Ledger::T_PROGRAM_CALL, net.calling(kAlice, kP, M_PUT));
  EXPECT_TRUE(contains(net.refusal(create), "no program is on")) << net.refusal(create);
  EXPECT_TRUE(contains(net.refusal(call), "no program is on")) << net.refusal(call);
  // A block carrying one is no block.
  EXPECT_NE(net.commit({create}), "");
  EXPECT_FALSE(net.exists(kP));
}

TEST(ProgramsTest, CreationMakesAnAccountWithNoKeys) {
  Net net;
  net.addUser(kAlice, 1000);
  Ledger::TxProgramCreate tx = net.creation(kAlice, kP, /*amount=*/100, /*held=*/40);
  ASSERT_EQ(net.run(net.signedBy(kAlice, Ledger::T_PROGRAM_CREATE, tx)), "");

  const auto account = net.h.producer.getAccount(kP).value();
  EXPECT_TRUE(account.wallet.publicKeys.empty()) << "nothing signs for it";
  EXPECT_EQ(account.wallet.minSignatures, 0);
  EXPECT_EQ(net.balance(kP), 100);
  EXPECT_EQ(net.balance(kAlice), 1000 - 100 - 6);
  const ProgramAccount state = net.state(kP);
  EXPECT_EQ(state.program, kProbe);
  EXPECT_EQ(state.terms, "t");
  EXPECT_EQ(state.capacity, 200u);
  EXPECT_EQ(state.nativeHeld(), 40u);
  EXPECT_EQ(state.onEnd, AccountIds::ID_RECYCLE);
  EXPECT_TRUE(state.storage.empty()) << "creation writes no state";
  ProgramAccount asRecorded; // what a node warming up adds from the record alone
  asRecorded.program = tx.program;
  asRecorded.terms = tx.meta;
  asRecorded.onEnd = tx.onEnd;
  asRecorded.capacity = tx.capacity;
  asRecorded.held = tx.held;
  EXPECT_EQ(state.ltsToString(), asRecorded.ltsToString()) << "the same bytes as the record states";

  // What a creation is refused for. Each on a fresh draft, with a fresh id.
  auto refusal = [&](const std::function<void(Ledger::TxProgramCreate&)>& change) {
    Ledger::TxProgramCreate bad = net.creation(kAlice, kP + 1, 10);
    change(bad);
    return net.refusal(net.signedBy(kAlice, Ledger::T_PROGRAM_CREATE, bad));
  };
  EXPECT_EQ(refusal([](auto&) {}), "") << "the unchanged one is taken";
  EXPECT_TRUE(contains(refusal([](auto& t) { t.fee = 5; }), "below minimum 6"));
  EXPECT_NE(refusal([](auto& t) { t.toWalletId = kTestMinerId + 5; }), "") << "not a user id";
  EXPECT_NE(refusal([](auto& t) { t.toWalletId = kAlice; }), "") << "the id is taken";
  EXPECT_NE(refusal([](auto& t) { t.toWalletId = kP; }), "") << "the id is taken";
  EXPECT_TRUE(contains(refusal([](auto& t) { t.program = kUnlisted; }), "is not on"));
  EXPECT_TRUE(contains(refusal([](auto& t) { t.program = kProbe + 50; }), "is not on")) << "unknown to the node";
  EXPECT_NE(refusal([](auto& t) { t.held = token_amounts::nativeOnly(token_amounts::native(t.amounts) + 1); }), "")
      << "holds more than it has";
  EXPECT_NE(refusal([](auto& t) { t.onEnd = t.toWalletId; }), "") << "ends into itself";
  EXPECT_NE(refusal([](auto& t) { t.onEnd = kTestMinerId; }), "") << "ends into an issuer";
  EXPECT_EQ(refusal([](auto& t) { t.onEnd = kAlice; }), "") << "ends into a user account";
  EXPECT_NE(refusal([](auto& t) { t.capacity = 5000; }), "") << "past the network's size limit";
  EXPECT_TRUE(contains(refusal([](auto& t) { t.meta = "refuse"; }), "refuses these terms")) << "the program's say";
  EXPECT_NE(refusal([](auto& t) { t.amounts = token_amounts::nativeOnly(5000); }), "") << "more than the payer has";
  EXPECT_NE(refusal([](auto& t) { t.idempotentId = 0; }), "") << "no replay protection";

  // A bigger capacity costs more rent: 52 + 1 + 600 bytes is one KiB step above the free size.
  EXPECT_TRUE(contains(refusal([](auto& t) { t.capacity = 600; }), "below minimum 7"));

  // Genesis's balance is the supply it has yet to issue: it uses no programs.
  Ledger::TxProgramCreate minted = net.creation(AccountBuffer::ID_GENESIS, kP + 2, 10);
  const auto byGenesis = makeRecord(Ledger::T_PROGRAM_CREATE, minted, net.h.genesisKey, net.networkId());
  EXPECT_TRUE(contains(net.refusal(byGenesis), "uses no programs")) << net.refusal(byGenesis);

  // An ordinary account never becomes a program account by updating itself.
  Client::UserAccount update = net.h.producer.getAccount(kAlice).value();
  update.meta = ProgramAccount{}.ltsToString();
  Ledger::TxUserUpdate uu;
  uu.walletId = kAlice;
  uu.fee = 10;
  uu.meta = update.ltsToString();
  uu.idempotentId = net.nextIdempotentId++;
  uu.validationTsMax = 3600;
  EXPECT_NE(net.refusal(net.signedBy(kAlice, Ledger::T_USER_UPDATE, uu)), "");
}

// PG052: a create or a call pays an instance in its token and in native, no other; it holds only its token. In
// step 1 every instance is native (no other token is taken), so a third token is any issued one.
TEST(ProgramsTest, APaymentIsInTheInstancesTokenAndNativeOnly) {
  Net net;
  net.addUser(kAlice, 1000);
  const uint64_t issued = AccountIds::ID_FIRST_ISSUED;
  auto createRefusal = [&](const std::function<void(Ledger::TxProgramCreate&)>& change) {
    Ledger::TxProgramCreate tx = net.creation(kAlice, kP, 10);
    change(tx);
    return net.refusal(net.signedBy(kAlice, Ledger::T_PROGRAM_CREATE, tx));
  };
  EXPECT_TRUE(contains(createRefusal([&](auto& t) { t.amounts[issued] = 1; }), "in no other"));
  EXPECT_TRUE(contains(createRefusal([&](auto& t) { t.amounts = {{issued, 1}}; }), "in no other"));
  EXPECT_TRUE(contains(createRefusal([&](auto& t) { t.held = {{issued, 1}}; }), "holds no other token"));
  EXPECT_TRUE(contains(createRefusal([&](auto& t) { t.held = token_amounts::nativeOnly(11); }), "holds"))
      << "more than it is paid";
  EXPECT_EQ(createRefusal([](auto&) {}), "");

  net.create(kAlice, kP, 10);
  auto callRefusal = [&](const TokenAmounts& amounts) {
    Ledger::TxProgramCall tx = net.calling(kAlice, kP, M_PUT, utl::binaryPack(PutArgs{"k", 0, "v"}));
    tx.amounts = amounts;
    return net.refusal(net.signedBy(kAlice, Ledger::T_PROGRAM_CALL, tx));
  };
  EXPECT_TRUE(contains(callRefusal({{issued, 1}}), "in no other"));
  EXPECT_TRUE(contains(callRefusal({{AccountIds::ID_GENESIS, 1}, {issued, 1}}), "in no other"));
  EXPECT_EQ(callRefusal(token_amounts::nativeOnly(1)), "");
  EXPECT_EQ(callRefusal({}), "");
}

TEST(ProgramsTest, AProgramClosedToNewAccountsKeepsItsOwnRunning) {
  // Closed from genesis: nobody makes an account of it.
  Net closed([](Chain::BlockChainConfig& config) { config.programs.closed = {kProbe}; });
  closed.addUser(kAlice, 1000);
  const auto create = closed.signedBy(kAlice, Ledger::T_PROGRAM_CREATE, closed.creation(kAlice, kP));
  EXPECT_TRUE(contains(closed.refusal(create), "closed to new accounts")) << closed.refusal(create);

  // Closed after an account was made: that account still takes calls, and makes no account either.
  Chain::BlockChainConfig config = makeChainConfig(0);
  config.programs.enabled = {kProbe};
  config.programs.closed = {kProbe};
  program::Registry registry;
  registry.add(kProbe, std::make_shared<Probe>());
  AccountBuffer bank;
  fillAccounts(bank, {kAlice, kP});
  const program::Scope scope{config, registry, bank, nullptr, program::Now{7, 9, 45, 0}};
  auto put =
      program::runCall(scope, program::CallInput{kAlice, kP, M_PUT, utl::binaryPack(PutArgs{"k", 0, "v"}), 0, {}});
  ASSERT_TRUE(put.isOk()) << put.error().message;
  EXPECT_EQ(bank.getAccount(kP).value().program->storage.at("k"), "v");

  SpawnArgs spawn;
  spawn.amount = 10;
  auto spawned =
      program::runCall(scope, program::CallInput{kAlice, kP, M_SPAWN, utl::binaryPack(spawn), 25, {kP + 10}});
  ASSERT_FALSE(spawned.isOk());
  EXPECT_TRUE(contains(spawned.error().message, "closed to new accounts")) << spawned.error().message;
  EXPECT_FALSE(bank.hasAccount(kP + 10));
}

TEST(ProgramsTest, ACallIsRecordedWithWhatItDid) {
  Net net;
  net.addUser(kAlice, 1000);
  net.create(kAlice, kP);
  const int64_t feesBefore = net.balance(AccountBuffer::ID_FEE);

  const auto submitted = net.signedBy(kAlice, Ledger::T_PROGRAM_CALL,
                                      net.calling(kAlice, kP, M_PUT, utl::binaryPack(PutArgs{"k", 0, "hello"})));
  ASSERT_EQ(unpacked<Ledger::TxProgramCall>(submitted.data).outcome, Ledger::TxProgramCall::OUTCOME_NONE);

  // The leader runs it and completes the record; the signature still covers what the signer sent.
  AccountBuffer draft;
  std::string error;
  auto completed = net.lead(draft, submitted, &error);
  ASSERT_TRUE(completed.has_value()) << error;
  const auto done = unpacked<Ledger::TxProgramCall>(completed->data);
  EXPECT_EQ(done.outcome, Ledger::TxProgramCall::OUTCOME_OK);
  EXPECT_EQ(completed->signatures, submitted.signatures);
  EXPECT_EQ(completed->signingMessage(net.networkId()), submitted.signingMessage(net.networkId()));
  const auto effects = unpacked<Ledger::ProgramEffects>(done.effects);
  ASSERT_EQ(effects.accounts.size(), 1u) << "the fee is the transaction's, not an effect";
  EXPECT_EQ(effects.accounts[0].id, kP);
  EXPECT_EQ(effects.accounts[0].flags(), Ledger::ProgramEffects::Account::F_WRITES);
  ASSERT_EQ(effects.accounts[0].writes.size(), 1u);
  EXPECT_EQ(effects.accounts[0].writes[0], (Ledger::ProgramEffects::Write{"k", 0, "hello"}));

  // A block carries the call completed, and exactly as it runs on the state it applies to.
  EXPECT_TRUE(contains(net.commit({submitted}), "outcome and effects"));
  {
    auto wrong = done;
    auto changed = effects;
    changed.accounts[0].writes[0].bytes = "jello";
    wrong.effects = utl::binaryPack(changed);
    Ledger::Record record = *completed;
    record.data = utl::binaryPack(wrong);
    EXPECT_TRUE(contains(net.commit({record}), "differ")) << "effects the call does not have";
  }
  {
    auto wrong = done;
    wrong.meta = utl::binaryPack(PutArgs{"k", 0, "HELLO"}); // what the signer did not sign
    Ledger::Record record = *completed;
    record.data = utl::binaryPack(wrong);
    EXPECT_NE(net.commit({record}), "");
  }
  {
    Ledger::Record record = *completed;
    record.data += '\0';
    EXPECT_FALSE(record.decode().isOk()) << "bytes after the payload";
  }
  ASSERT_EQ(net.commit({*completed}), "");
  EXPECT_EQ(net.state(kP).storage.at("k"), "hello");
  EXPECT_EQ(net.balance(kAlice), 1000 - 6 - 20);
  EXPECT_EQ(net.balance(AccountBuffer::ID_FEE), feesBefore + 20);

  // Written in place: a ranged write changes those bytes only.
  ASSERT_EQ(net.call(kAlice, kP, M_PUT, utl::binaryPack(PutArgs{"k", 1, "EL"})), "");
  EXPECT_EQ(net.state(kP).storage.at("k"), "hELlo");
  EXPECT_NE(net.callRefusal(kAlice, kP, M_PUT, utl::binaryPack(PutArgs{"k", 0, std::string(300, 'x')})), "")
      << "past its capacity";

  // The block the call runs in: the leader's draft and the validator read the same one.
  ASSERT_EQ(net.call(kAlice, kP, M_CLOCK), "");
  const auto now = unpacked<Clock>(net.state(kP).storage.at("now"));
  EXPECT_EQ(now.height, net.tip.block.index);
  EXPECT_EQ(now.slot, net.tip.block.slot);
  EXPECT_EQ(now.slotTime, net.h.producer.getSlotStartTime(net.tip.block.slot));
  EXPECT_EQ(now.epoch, net.h.producer.getEpochFromSlot(net.tip.block.slot));

  // What a call cannot be made on, and who cannot make one.
  EXPECT_TRUE(contains(net.callRefusal(kAlice, kAlice, M_PUT), "runs no program"));
  EXPECT_NE(net.callRefusal(kAlice, kP + 77, M_PUT), "") << "no such account";
  EXPECT_TRUE(contains(net.callRefusal(kAlice, kP, 999), "no method"));
  {
    auto tx = net.calling(kAlice, kP, M_WHO);
    tx.fee = 5000;
    EXPECT_NE(net.refusal(net.signedBy(kAlice, Ledger::T_PROGRAM_CALL, tx)), "") << "a fee it cannot pay";
  }
  {
    auto tx = net.calling(kAlice, kP, M_WHO);
    tx.fee = 0;
    EXPECT_TRUE(contains(net.refusal(net.signedBy(kAlice, Ledger::T_PROGRAM_CALL, tx)), "below minimum 1"));
  }

  // The account's state travels as its attachment: an export carries it, an import reads it back.
  auto exported = net.h.producer.exportAccounts();
  ASSERT_TRUE(exported.isOk()) << exported.error().message;
  bool found = false;
  for (const auto& account : exported.value()) {
    if (account.id != kP) {
      continue;
    }
    found = true;
    auto entering = ImportTxHandler::entering(account, ImportProgress{}, net.h.chainConfig, 0);
    ASSERT_TRUE(entering.isOk()) << entering.error().message;
    ASSERT_NE(entering.value().program, nullptr);
    EXPECT_EQ(*entering.value().program, net.state(kP));
  }
  EXPECT_TRUE(found);
}

TEST(ProgramsTest, ACallIsAllOrNothing) {
  Net net;
  net.addUser(kAlice, 1000);
  net.create(kAlice, kP, 50);
  net.create(kAlice, kP + 1);

  AccountBuffer draft;
  const std::string empty = draft.calculateStateRoot();
  std::string error;
  auto failing = net.signedBy(kAlice, Ledger::T_PROGRAM_CALL, net.calling(kAlice, kP, M_PUT_THEN_FAIL));
  EXPECT_FALSE(net.lead(draft, failing, &error).has_value());
  EXPECT_TRUE(contains(error, "fails after its write")) << error;
  EXPECT_EQ(draft.calculateStateRoot(), empty) << "nothing of the failed call stays, the fee neither";
  EXPECT_FALSE(draft.hasAccount(kP));

  // A program going on after a change that failed does not save the transaction: the callee had
  // written before it failed.
  auto swallowing = net.signedBy(kAlice, Ledger::T_PROGRAM_CALL,
                                 net.calling(kAlice, kP, M_SWALLOW, forward(kP + 1, M_PUT_THEN_FAIL, {}, 5)));
  EXPECT_FALSE(net.lead(draft, swallowing, &error).has_value());
  EXPECT_TRUE(contains(error, "fails after its write")) << error;
  EXPECT_EQ(draft.calculateStateRoot(), empty);

  EXPECT_FALSE(net.state(kP).storage.contains("doomed"));
  EXPECT_FALSE(net.state(kP + 1).storage.contains("doomed"));
}

TEST(ProgramsTest, ACalleeSeesItsCallerAndIsNeverEnteredTwice) {
  Net net([](Chain::BlockChainConfig& config) { config.programs.maxCallDepth = 2; });
  net.addUser(kAlice, 1000);
  const uint64_t a = kP, b = kP + 1, c = kP + 2;
  net.create(kAlice, a, 50);
  net.create(kAlice, b);
  net.create(kAlice, c);

  // Called by the signer, paying 30 in.
  {
    auto tx = net.calling(kAlice, b, M_WHO);
    tx.amounts = token_amounts::nativeOnly(30);
    AccountBuffer draft;
    auto done = net.lead(draft, net.signedBy(kAlice, Ledger::T_PROGRAM_CALL, tx));
    ASSERT_TRUE(done.has_value());
    const auto effects = unpacked<Ledger::ProgramEffects>(unpacked<Ledger::TxProgramCall>(done->data).effects);
    ASSERT_EQ(effects.accounts.size(), 2u) << "by ascending id: the signer, then the account";
    EXPECT_EQ(effects.accounts[0].id, kAlice);
    EXPECT_EQ(effects.accounts[0].deltas.at(kNative), -30);
    EXPECT_EQ(effects.accounts[1].id, b);
    EXPECT_EQ(effects.accounts[1].deltas.at(kNative), 30);
    ASSERT_EQ(net.commit({*done}), "");
  }
  EXPECT_EQ(unpacked<Seen>(net.state(b).storage.at("who")), (Seen{kAlice, true, 30}));
  EXPECT_EQ(net.balance(b), 30);

  // Called by a program account: that account is the caller, never the signer behind it. What it
  // pays in comes from its own balance.
  ASSERT_EQ(net.call(kAlice, a, M_FORWARD, forward(b, M_WHO, {}, 5)), "");
  EXPECT_EQ(unpacked<Seen>(net.state(b).storage.at("who")), (Seen{a, false, 5}));
  EXPECT_EQ(net.balance(a), 45);
  EXPECT_EQ(net.balance(b), 35);
  EXPECT_NE(net.callRefusal(kAlice, c, M_FORWARD, forward(b, M_WHO, {}, 5)), "") << "c has nothing to pay in";

  // No re-entry, and no deeper than the network allows (2 here: the transaction's call and one more).
  EXPECT_TRUE(contains(net.callRefusal(kAlice, a, M_FORWARD, forward(a, M_WHO)), "already running"));
  EXPECT_TRUE(
      contains(net.callRefusal(kAlice, a, M_FORWARD, forward(b, M_FORWARD, forward(c, M_WHO))), "no deeper than 2"));
  EXPECT_FALSE(net.state(c).storage.contains("who"));
}

TEST(ProgramsTest, AProgramMovesOnlyWhatItsAccountDoesNotHold) {
  Net net;
  net.addUser(kAlice, 1000);
  net.addUser(kBob, 10);
  net.create(kAlice, kP, /*amount=*/100, /*held=*/80);
  auto pay = [&](uint64_t to, uint64_t amount) { return utl::binaryPack(PayArgs{to, kNative, amount}); };

  EXPECT_TRUE(contains(net.callRefusal(kAlice, kP, M_PAY, pay(kBob, 30)), "beside what it holds"));
  ASSERT_EQ(net.call(kAlice, kP, M_PAY, pay(kBob, 20)), "");
  EXPECT_EQ(net.balance(kP), 80);
  EXPECT_EQ(net.balance(kBob), 30);
  EXPECT_NE(net.callRefusal(kAlice, kP, M_PAY, pay(kBob, 1)), "") << "all it has left is held";

  EXPECT_NE(net.callRefusal(kAlice, kP, M_HOLD, utl::binaryPack(HoldArgs{81})), "") << "more than its balance";
  ASSERT_EQ(net.call(kAlice, kP, M_HOLD, utl::binaryPack(HoldArgs{10})), "");
  EXPECT_EQ(net.state(kP).nativeHeld(), 10u);
  EXPECT_NE(net.callRefusal(kAlice, kP, M_PAY, pay(kP + 55, 5)), "") << "to an account that is not there";
  EXPECT_NE(net.callRefusal(kAlice, kP, M_PAY, pay(kBob, 71)), "");
  EXPECT_NE(net.callRefusal(kAlice, kP, M_PAY, pay(kBob, 5000)), "") << "a program mints nothing";
  EXPECT_NE(net.callRefusal(kAlice, kP, M_PAY, utl::binaryPack(PayArgs{kBob, kTestMinerId, 1})), "")
      << "a token it has none of";
  ASSERT_EQ(net.call(kAlice, kP, M_PAY, pay(kBob, 70)), "");
  EXPECT_EQ(net.balance(kP), 10);
  EXPECT_EQ(net.balance(kBob), 100);
}

// PG051: a call may create fewer accounts than it names. Its size fee counts every id it names, 8 bytes each; its
// charges only the accounts it made. An id left over is free for a later account.
TEST(ProgramsTest, ACallMayMakeFewerAccountsThanItNamesAndPaysForEachIdItNames) {
  Net net([](Chain::BlockChainConfig& config) {
    config.freeCustomMetaSize = 0;
    config.minFeeCoefficients = {0, 1, 0}; // a size fee of 1 a KiB begun
    config.maxCustomMetaSize = 64 * 1024;  // the billed bytes, ids included, stay within it
  });
  net.addUser(kAlice, 1000);
  net.create(kAlice, kP, 50);
  const uint64_t child = kP + 10;
  SpawnArgs spawn;
  spawn.terms = "child";
  spawn.onEnd = kAlice;
  spawn.amount = 10;
  const std::string spawnArgs = utl::binaryPack(spawn);
  auto spawning = [&](uint64_t fee, size_t ids) {
    auto tx = net.calling(kAlice, kP, M_SPAWN, spawnArgs);
    tx.fee = fee;
    for (size_t i = 0; i < ids; ++i) {
      tx.newAccountIds.push_back(child + i);
    }
    return net.signedBy(kAlice, Ledger::T_PROGRAM_CALL, tx);
  };

  // One id: its args, effects and 8 bytes fit a KiB. 130 ids add 1,040 bytes: a second KiB, the same account made.
  const std::string one = net.refusal(spawning(0, 1));
  const std::string many = net.refusal(spawning(0, 130));
  EXPECT_TRUE(contains(one, "size fee 1 ")) << one;
  EXPECT_TRUE(contains(many, "size fee 2 ")) << many;
  const auto chargesIn = [](const std::string& refusal) { return refusal.substr(refusal.find("charges ")); };
  EXPECT_EQ(chargesIn(one), chargesIn(many)) << "one account's charges either way";

  ASSERT_EQ(net.run(spawning(50, 130)), "");
  EXPECT_EQ(net.balance(child), 10);
  EXPECT_FALSE(net.exists(child + 1)) << "an id left over makes nothing";
  auto again = net.calling(kAlice, kP, M_SPAWN, spawnArgs);
  again.fee = 50;
  again.newAccountIds = {child + 1};
  ASSERT_EQ(net.run(net.signedBy(kAlice, Ledger::T_PROGRAM_CALL, again)), "") << "and stays free";
  EXPECT_EQ(net.balance(child + 1), 10);
}

TEST(ProgramsTest, ACallPaysInAdvanceForEverythingItRuns) {
  Net net([](Chain::BlockChainConfig& config) { config.programs.costs = {{kProbe, M_PUT, 7}}; });
  net.addUser(kAlice, 1000);
  net.create(kAlice, kP, 50);
  net.create(kAlice, kP + 1);
  const std::string put = utl::binaryPack(PutArgs{"k", 0, "v"});
  auto withFee = [&](uint64_t fee, uint16_t method, const std::string& args, std::vector<uint64_t> newIds = {}) {
    auto tx = net.calling(kAlice, kP, method, args);
    tx.fee = fee;
    tx.newAccountIds = std::move(newIds);
    return net.signedBy(kAlice, Ledger::T_PROGRAM_CALL, tx);
  };

  // The size fee (1 here) and the method's cost.
  EXPECT_TRUE(contains(net.refusal(withFee(7, M_PUT, put)), "below minimum 8"));
  EXPECT_EQ(net.refusal(withFee(8, M_PUT, put)), "");
  // Along the chain: forwarding costs nothing listed, the method it reaches does.
  EXPECT_TRUE(contains(net.refusal(withFee(7, M_FORWARD, forward(kP + 1, M_PUT, put))), "below minimum 8"));
  EXPECT_EQ(net.refusal(withFee(8, M_FORWARD, forward(kP + 1, M_PUT, put))), "");
  EXPECT_EQ(net.refusal(withFee(1, M_WHO, {})), "") << "a method not listed: the size fee alone";

  // A new account: its first rent (1) and the network's new-account fee (5), beside the size fee.
  const uint64_t child = kP + 10;
  SpawnArgs spawn;
  spawn.terms = "child";
  spawn.onEnd = kAlice;
  spawn.amount = 10;
  spawn.held = 4;
  const std::string spawnArgs = utl::binaryPack(spawn);
  EXPECT_TRUE(contains(net.refusal(withFee(6, M_SPAWN, spawnArgs, {child})), "below minimum 7"));
  EXPECT_TRUE(contains(net.refusal(withFee(50, M_SPAWN, spawnArgs)), "more accounts than"));
  // Fewer than it names (PG051): the ids left over stay free, unchecked.
  EXPECT_EQ(net.refusal(withFee(50, M_SPAWN, spawnArgs, {child, child + 1})), "") << "one id left over";
  EXPECT_EQ(net.refusal(withFee(50, M_WHO, {}, {child})), "") << "an id named and not used";
  EXPECT_EQ(net.refusal(withFee(50, M_WHO, {}, {kAlice})), "") << "an unused id may name an account that exists";
  EXPECT_NE(net.refusal(withFee(50, M_SPAWN, spawnArgs, {kAlice})), "") << "an id that is taken, used";
  ASSERT_EQ(net.run(withFee(7, M_SPAWN, spawnArgs, {child})), "");
  EXPECT_EQ(net.balance(child), 10) << "funded by the account that made it";
  EXPECT_EQ(net.balance(kP), 40);
  const ProgramAccount made = net.state(child);
  EXPECT_EQ(made.terms, "child");
  EXPECT_EQ(made.onEnd, kAlice);
  EXPECT_EQ(made.nativeHeld(), 4u);
  EXPECT_EQ(unpacked<IdArg>(net.state(kP).storage.at("child")).id, child);
  // The new account runs at once.
  ASSERT_EQ(net.run(withFee(8, M_FORWARD, forward(child, M_PUT, put))), "");
  EXPECT_EQ(net.state(child).storage.at("k"), "v");
}

// The wallet's `pledgedTo` is reserved (PG048): an update carries it as the chain holds it, and a new
// account carries none, so it stays 0.
TEST(ProgramsTest, TheReservedPledgedToStaysZero) {
  Net net;
  net.addUser(kAlice, 1000);
  net.addUser(kBob, 500);

  Client::UserAccount update = net.h.producer.getAccount(kAlice).value();
  update.wallet.pledgedTo = kP;
  Ledger::TxUserUpdate uu;
  uu.walletId = kAlice;
  uu.fee = 10;
  uu.meta = update.ltsToString();
  uu.idempotentId = net.nextIdempotentId++;
  uu.validationTsMax = 3600;
  const std::string set = net.refusal(net.signedBy(kAlice, Ledger::T_USER_UPDATE, uu));
  EXPECT_TRUE(contains(set, "cannot change a pledge")) << set;
  update.wallet.pledgedTo = 0;
  uu.meta = update.ltsToString();
  EXPECT_EQ(net.refusal(net.signedBy(kAlice, Ledger::T_USER_UPDATE, uu)), "");

  const auto key = makeKeyPair();
  Client::UserAccount fresh = makeUserAccount(key.publicKey, 10);
  fresh.wallet.pledgedTo = kP;
  Ledger::TxNewUser nu;
  nu.fromWalletId = kAlice;
  nu.toWalletId = kBob + 20;
  nu.amount = 10;
  nu.fee = 6;
  nu.meta = fresh.ltsToString();
  nu.idempotentId = net.nextIdempotentId++;
  nu.validationTsMax = 3600;
  EXPECT_TRUE(contains(net.refusal(net.signedBy(kAlice, Ledger::T_NEW_USER, nu)), "carries no pledge"));
}

// A node warming up from a checkpoint holds only some accounts and cannot run a call: it applies the
// effects the record carries, and its accounts come out as a full run leaves them.
TEST(ProgramsTest, RecordedEffectsLeaveHeldAccountsAsTheRunDid) {
  Chain::BlockChainConfig config = makeChainConfig(0);
  config.programs.enabled = {kProbe};
  config.newAccountFee = 5;
  program::Registry registry;
  registry.add(kProbe, std::make_shared<Probe>());
  const uint64_t child = kP + 10;

  // Alice calls kP with 25: it makes a child (funded 10, holding 4), and is asked nothing else. Then
  // it pays Bob.
  struct Step {
    uint16_t method;
    std::string args;
    uint64_t amount;
    std::vector<uint64_t> newIds;
  };
  SpawnArgs spawn;
  spawn.amount = 10;
  spawn.held = 4;
  const std::vector<Step> steps = {
      {M_SPAWN, utl::binaryPack(spawn), 25, {child}},
      {M_PAY, utl::binaryPack(PayArgs{kBob, kNative, 30}), 0, {}},
      {M_HOLD, utl::binaryPack(HoldArgs{50}), 0, {}},
      {M_FORWARD, forward(child, M_PUT, utl::binaryPack(PutArgs{"k", 2, "v"}), 1), 0, {}},
  };

  AccountBuffer full;
  fillAccounts(full, {kAlice, kBob, kP});
  // Warming up with the program account only, with the others only, and with none of them.
  AccountBuffer programOnly, usersOnly, nothing;
  fillAccounts(programOnly, {kP});
  fillAccounts(usersOnly, {kAlice, kBob});

  for (const Step& step : steps) {
    const program::Scope scope{config, registry, full, nullptr, program::Now{7, 9, 45, 0}};
    auto ran =
        program::runCall(scope, program::CallInput{kAlice, kP, step.method, step.args, step.amount, step.newIds});
    ASSERT_TRUE(ran.isOk()) << ran.error().message;
    // As a record carries them.
    auto effects = utl::binaryUnpack<Ledger::ProgramEffects>(utl::binaryPack(ran.value().effects));
    ASSERT_TRUE(effects.isOk());
    for (AccountBuffer* bank : {&programOnly, &usersOnly, &nothing}) {
      auto applied = program::applyEffects(*bank, effects.value(), 7);
      ASSERT_TRUE(applied.isOk()) << applied.error().message;
    }
  }
  auto leaf = [](const AccountBuffer& bank, uint64_t id) {
    return AccountBuffer::accountLeafHash(bank.getAccount(id).value());
  };
  ASSERT_TRUE(full.hasAccount(child));
  EXPECT_EQ(full.getAccount(child).value().program->storage.at("k"), std::string("\0\0v", 3));
  EXPECT_EQ(full.getAccount(kP).value().program->nativeHeld(), 50u);
  EXPECT_EQ(full.getBalance(kBob, kNative), 530);

  EXPECT_EQ(leaf(programOnly, kP), leaf(full, kP));
  EXPECT_EQ(leaf(programOnly, child), leaf(full, child)) << "an account a call made is held from then on";
  EXPECT_FALSE(programOnly.hasAccount(kAlice)) << "an account not held arrives with its renewal";
  EXPECT_EQ(leaf(usersOnly, kAlice), leaf(full, kAlice));
  EXPECT_EQ(leaf(usersOnly, kBob), leaf(full, kBob));
  EXPECT_EQ(leaf(usersOnly, child), leaf(full, child));
  EXPECT_EQ(leaf(nothing, child), leaf(full, child));

  // Effects that do not fit a held account mean this node's state diverged.
  Ledger::ProgramEffects wrong;
  Ledger::ProgramEffects::Account overdrawn;
  overdrawn.id = kBob;
  overdrawn.deltas[kNative] = -5000;
  wrong.accounts = {overdrawn};
  EXPECT_FALSE(program::applyEffects(usersOnly, wrong, 8).isOk());
  Ledger::ProgramEffects::Account notAProgram;
  notAProgram.id = kBob;
  notAProgram.held = token_amounts::nativeOnly(1);
  wrong.accounts = {notAProgram};
  EXPECT_FALSE(program::applyEffects(usersOnly, wrong, 8).isOk());
}

// An account at the network's size limit, its state full and holding native: rent counts the limit exactly, and the
// attachment is 16 bytes more, the native entry of `held` (PG052). A renewal carries it whole.
TEST(ProgramsTest, AnAccountAtTheSizeLimitHoldingNativeRenewsWhole) {
  constexpr uint64_t kLimit = 1000;
  Net net([](Chain::BlockChainConfig& config) {
    config.maxCustomMetaSize = kLimit;
    config.checkpoint.minBlocks = 8; // room to fill its state before renewals come due
  });
  net.addUser(kAlice, 1'000'000);
  Ledger::TxProgramCreate tx = net.creation(kAlice, kP, /*amount=*/10'000, /*held=*/5);
  tx.capacity = kLimit - 52 - tx.meta.size();
  tx.fee = 1'000;
  Ledger::TxProgramCreate over = tx;
  over.capacity += 1;
  EXPECT_TRUE(contains(net.refusal(net.signedBy(kAlice, Ledger::T_PROGRAM_CREATE, over)), "maxCustomMetaSize"));
  ASSERT_EQ(net.run(net.signedBy(kAlice, Ledger::T_PROGRAM_CREATE, tx)), "");

  // Its state filled to capacity, in ranged writes: one entry, key "k".
  const uint64_t value = tx.capacity - ProgramAccount::kEntryOverhead - 1;
  for (uint64_t offset = 0; offset < value; offset += 310) {
    Ledger::TxProgramCall put =
        net.calling(kAlice, kP, M_PUT,
                    utl::binaryPack(PutArgs{"k", offset, std::string(std::min<uint64_t>(310, value - offset), 'x')}));
    put.fee = 1'000;
    ASSERT_EQ(net.run(net.signedBy(kAlice, Ledger::T_PROGRAM_CALL, put)), "") << offset;
  }
  const ProgramAccount before = net.state(kP);
  ASSERT_EQ(before.stateBytes(), before.capacity);
  ASSERT_EQ(before.nativeHeld(), 5u);
  EXPECT_EQ(before.rentBytes(), kLimit);
  EXPECT_EQ(before.ltsToString().size(), kLimit + token_amounts::kEntryBytes);

  // Blocks until it is due; its renewal is then taken in full.
  std::optional<Ledger::Record> renewal;
  for (int i = 0; i < 24 && !renewal; ++i) {
    net.clockAt(net.nextSlot());
    auto due = net.h.producer.collectRenewals(net.nextSlot());
    ASSERT_TRUE(due.isOk()) << due.error().message;
    std::optional<Ledger::Record> other;
    for (const auto& record : due.value()) {
      if (record.type != Ledger::T_RENEWAL) {
        continue;
      }
      const uint64_t id = unpacked<Ledger::TxRenewal>(record.data).walletId;
      if (id == kP) {
        renewal = net.signedByLeader(record);
      } else if (id != AccountBuffer::ID_GENESIS && id != AccountBuffer::ID_FEE && !other) {
        other = net.signedByLeader(record);
      }
    }
    if (!renewal) {
      // Another renewal when one is due (a block then holds renewals only), else a write that changes no byte.
      Ledger::TxProgramCall same = net.calling(kAlice, kP, M_PUT, utl::binaryPack(PutArgs{"k", 0, "x"}));
      same.fee = 1'000;
      ASSERT_EQ(other ? net.commit({*other}) : net.run(net.signedBy(kAlice, Ledger::T_PROGRAM_CALL, same)), "")
          << "block " << net.tip.block.index + 1;
    }
  }
  ASSERT_TRUE(renewal.has_value()) << "the account came due";
  const auto renewed = unpacked<Ledger::TxRenewal>(renewal->data);
  Client::UserAccount carried;
  ASSERT_TRUE(carried.ltsFromString(renewed.meta));
  EXPECT_EQ(carried.meta, before.ltsToString()) << "the whole account, 16 bytes past the limit";
  const int64_t balanceBefore = net.balance(kP);
  ASSERT_EQ(net.commit({*renewal}), "");
  EXPECT_EQ(net.state(kP), before);
  EXPECT_EQ(net.balance(kP), balanceBefore - static_cast<int64_t>(renewed.fee)) << "renewed, not ended";
}

// Rent comes only from a program account's native balance above `held`; one that cannot pay ends, and
// its balances go where its `onEnd` says while that account exists.
TEST(ProgramsTest, RentIsPaidAboveHeldAndAnEndedAccountsBalancesGoToOnEnd) {
  Net net([](Chain::BlockChainConfig& config) { config.checkpoint.minBlocks = 4; });
  net.addUser(kAlice, 1000);
  const uint64_t pays = kP, toAlice = kP + 1, toEnded = kP + 2, toNext = kP + 3, credited = kP + 4;
  {
    // One block: the five are due together.
    std::vector<Ledger::Record> records;
    auto add = [&](uint64_t id, uint64_t amount, uint64_t held, uint64_t onEnd) {
      auto tx = net.creation(kAlice, id, amount, held);
      tx.onEnd = onEnd;
      records.push_back(net.signedBy(kAlice, Ledger::T_PROGRAM_CREATE, tx));
    };
    add(pays, 10, 0, AccountIds::ID_RECYCLE);    // pays its rent
    add(toAlice, 50, 50, kAlice);                // all of it held: ends, to Alice
    add(toEnded, 3, 3, toAlice);                 // ends, into an account that ended before it: recycled
    add(toNext, 7, 7, credited);                 // ends, into an account due after it
    add(credited, 0, 0, AccountIds::ID_RECYCLE); // pays its rent with what the one before left it
    ASSERT_EQ(net.commit(records), "");
  }
  ASSERT_EQ(net.call(kAlice, pays, M_PUT, utl::binaryPack(PutArgs{"k", 0, "kept"})), "");
  const ProgramAccount stateBefore = net.state(pays);

  auto walletOf = [](const Ledger::Record& record) {
    return record.type == Ledger::T_END_USER ? unpacked<Ledger::TxEndUser>(record.data).walletId
                                             : unpacked<Ledger::TxRenewal>(record.data).walletId;
  };
  // Blocks of renewals until the five are due (the genesis account's own needs the keys of a real
  // network: left out, as a block of renewals may).
  std::vector<Ledger::Record> due;
  for (int i = 0; i < 12 && due.empty(); ++i) {
    net.clockAt(net.nextSlot());
    auto renewals = net.h.producer.collectRenewals(net.nextSlot());
    ASSERT_TRUE(renewals.isOk()) << renewals.error().message;
    for (const auto& record : renewals.value()) {
      if (walletOf(record) >= kP) {
        due.push_back(net.signedByLeader(record));
      }
    }
    if (!due.empty()) {
      break;
    }
    std::optional<Ledger::Record> one;
    for (const auto& record : renewals.value()) {
      const uint64_t id = walletOf(record);
      if (id != AccountBuffer::ID_GENESIS && id != AccountBuffer::ID_FEE && !one) {
        one = net.signedByLeader(record);
      }
    }
    ASSERT_TRUE(one.has_value()) << "block " << net.tip.block.index + 1 << ": nothing to renew";
    ASSERT_EQ(net.commit({*one}), "");
  }
  ASSERT_EQ(due.size(), 5u);
  const int64_t aliceBefore = net.balance(kAlice);
  const int64_t recycleBefore = net.balance(AccountBuffer::ID_RECYCLE);

  // What the leader wrote for each.
  EXPECT_EQ(due[0].type, Ledger::T_RENEWAL);
  const auto renewal = unpacked<Ledger::TxRenewal>(due[0].data);
  EXPECT_EQ(renewal.walletId, pays);
  EXPECT_EQ(renewal.fee, 1u);
  Client::UserAccount carried;
  ASSERT_TRUE(carried.ltsFromString(renewal.meta));
  ProgramAccount carriedState;
  ASSERT_TRUE(carriedState.ltsFromString(carried.meta));
  EXPECT_EQ(carriedState, stateBefore) << "a renewal re-records the account with its state";
  auto endOf = [&](size_t i) {
    EXPECT_EQ(due[i].type, Ledger::T_END_USER) << i;
    return unpacked<EndUserTxHandler::WrittenOff>(unpacked<Ledger::TxEndUser>(due[i].data).meta);
  };
  EXPECT_EQ(endOf(1).to, kAlice);
  EXPECT_EQ(endOf(2).to, AccountIds::ID_RECYCLE) << "its onEnd ended in this block";
  EXPECT_EQ(endOf(3).to, credited);
  EXPECT_EQ(due[4].type, Ledger::T_RENEWAL) << "what ended into it pays its rent";

  // The leader chooses none of it.
  {
    auto tx = unpacked<Ledger::TxEndUser>(due[1].data);
    tx.meta = EndUserTxHandler::writtenOffMeta(endOf(1).balances, AccountIds::ID_RECYCLE);
    Ledger::Record record = due[1];
    record.data = utl::binaryPack(tx);
    const std::string why = net.refusal(net.signedByLeader(record));
    EXPECT_TRUE(contains(why, "go to account")) << why;
  }
  {
    Ledger::TxEndUser tx; // ending the one that can pay
    tx.walletId = pays;
    tx.meta = EndUserTxHandler::writtenOffMeta(net.h.producer.getAccount(pays).value().wallet.mBalances);
    Ledger::Record record;
    record.type = Ledger::T_END_USER;
    record.data = utl::binaryPack(tx);
    EXPECT_NE(net.refusal(net.signedByLeader(record)), "");
  }
  {
    Client::UserAccount held = net.h.producer.getAccount(toAlice).value(); // renewing from what it holds
    held.wallet.mBalances[kNative] -= 1;
    Ledger::TxRenewal tx;
    tx.walletId = toAlice;
    tx.fee = 1;
    tx.meta = held.ltsToString();
    Ledger::Record record;
    record.type = Ledger::T_RENEWAL;
    record.data = utl::binaryPack(tx);
    const std::string why = net.refusal(net.signedByLeader(record));
    EXPECT_TRUE(contains(why, "cannot pay its renewal fee")) << why;
  }

  // One draft takes them in order; an account it ended is gone for the rest of the draft.
  {
    AccountBuffer draft;
    for (const auto& record : due) {
      std::string error;
      ASSERT_TRUE(net.lead(draft, record, &error).has_value()) << error;
    }
    Ledger::TxDefault pay;
    pay.tokenId = kNative;
    pay.fromWalletId = kAlice;
    pay.toWalletId = toAlice;
    pay.amount = 1;
    pay.fee = 1;
    pay.idempotentId = net.nextIdempotentId++;
    pay.validationTsMax = 3600;
    std::string error;
    EXPECT_FALSE(net.lead(draft, net.signedBy(kAlice, Ledger::T_DEFAULT, pay), &error).has_value())
        << "paid into an account the draft ended";
    auto again = net.creation(kAlice, toAlice); // its id is free again
    EXPECT_TRUE(net.lead(draft, net.signedBy(kAlice, Ledger::T_PROGRAM_CREATE, again), &error).has_value()) << error;
  }

  ASSERT_EQ(net.commit(due), "");
  EXPECT_EQ(net.balance(pays), 9);
  EXPECT_EQ(net.state(pays), stateBefore);
  EXPECT_FALSE(net.exists(toAlice));
  EXPECT_FALSE(net.exists(toEnded));
  EXPECT_FALSE(net.exists(toNext));
  EXPECT_EQ(net.balance(kAlice), aliceBefore + 50);
  EXPECT_EQ(net.balance(AccountBuffer::ID_RECYCLE), recycleBefore + 3);
  EXPECT_EQ(net.balance(credited), 7 - 1);
  // It runs on after its renewal, on the state it had.
  AccountBuffer draft;
  std::string error;
  const auto more = net.signedBy(kAlice, Ledger::T_PROGRAM_CALL,
                                 net.calling(kAlice, pays, M_PUT, utl::binaryPack(PutArgs{"k", 4, "!"})));
  ASSERT_TRUE(net.lead(draft, more, &error).has_value()) << error;
  EXPECT_EQ(draft.getAccount(pays).value().program->storage.at("k"), "kept!");
}

// --- the series ---

/** The fixtures' least check window: 10 minutes of 5 s slots (`shortWindows`). */
constexpr uint64_t kCheckWindowSlots = 120;
/**
 * What a series with a bond is funded with: its rent through every window (PG046). The fixtures renew
 * every 20 s and take an hour to be final, so that is a few hundred renewals ahead.
 */
constexpr uint64_t kSeriesRent = 10'000;

/** A call in `slot`, valid then only: its window placed there however far the chain has come. */
Ledger::Record callIn(Net& net, uint64_t slot, Ledger::TxProgramCall tx) {
  tx.validationTsMin = net.h.producer.getSlotStartTime(slot);
  tx.validationTsMax = net.h.producer.getSlotEndTime(slot);
  net.nextAt = slot;
  return net.signedBy(tx.fromWalletId, Ledger::T_PROGRAM_CALL, tx);
}

/**
 * A bond of 100 000 by `owner` for series `seriesId` with `seriesTerms`, made first (PG046), answering for
 * `owner`'s own key.
 */
Ledger::TxProgramCreate bondCreation(Net& net, uint64_t owner, uint64_t bondId, uint64_t seriesId,
                                     const program::series::Terms& seriesTerms) {
  program::bond::Terms terms;
  terms.owner = owner;
  terms.series = seriesId;
  terms.seriesTerms = program::series::termsHash(seriesTerms.encode());
  terms.keys = {net.keys.at(owner).publicKey};
  terms.proverShare = 1'000;
  terms.releaseDelaySlots = 120'960; // the network's least: 7 days of 5 s slots
  terms.rentPeriods = 1;
  terms.checkWindowSlots = kCheckWindowSlots;
  Ledger::TxProgramCreate tx = net.creation(owner, bondId, 100'000 + kSeriesRent, 100'000); // its rent too (PG047)
  tx.program = program::BuiltIn::BOND;
  tx.meta = terms.encode();
  tx.capacity = program::bond::capacityNeeded(terms);
  tx.fee = 100; // rent on the terms' keys, and the new-account fee
  return tx;
}

/** A series' grace from 10 s, two slots; a bond's check window from 10 minutes. */
void shortWindows(Chain::BlockChainConfig& config) {
  program::series::Params p;
  p.graceMinSeconds = 10;
  program::bond::Params b;
  b.checkWindowMinSeconds = kCheckWindowSlots * 5;
  for (auto& entry : config.programs.params) {
    if (entry.program == program::BuiltIn::SERIES) {
      entry.bytes = p.encode();
    } else if (entry.program == program::BuiltIn::BOND) {
      entry.bytes = b.encode();
    } else if (entry.program == program::BuiltIn::CHALLENGE) {
      // The least answer window: what a slash keeps for rent through `settle` stays small (PG047).
      entry.bytes = program::challenge::Params{100, program::challenge::Params::MIN_ANSWER_WINDOW_SECONDS}.encode();
    }
  }
}

TEST(SeriesOnChainTest, CommitsEachPeriodPaysTheLateFeeAndMissesForGood) {
  using program::BuiltIn;
  namespace series = program::series;
  Net net([](Chain::BlockChainConfig& config) {
    config.programs.enabled = {BuiltIn::SERIES, BuiltIn::BOND, kProbe};
    shortWindows(config);                 // so the test's periods stay short
    config.maxCustomMetaSize = 64 * 1024; // a bond's terms carry its ML-DSA keys
  });
  net.registry.add(BuiltIn::SERIES, std::make_shared<series::Program>());
  net.registry.add(BuiltIn::BOND, std::make_shared<program::bond::Program>());
  net.addUser(kAlice, 1'000'000);
  const uint64_t bond = kP;
  const uint64_t id = kP + 1;
  series::Terms terms;
  terms.owner = kAlice;
  terms.startSlot = net.nextSlot() + 2;
  terms.periodSlots = 4;
  terms.deadlineSlots = 1;
  terms.graceSlots = 2;
  terms.kept = 2;
  terms.domain = "example:balance";
  terms.bond = bond;
  terms.lateFee = 10'000; // all of held a day: 100 000 × 5 s / 86 400 s ≈ 5.8 a slot late
  Ledger::TxProgramCreate making = net.creation(kAlice, id, kSeriesRent);
  making.program = BuiltIn::SERIES;
  making.meta = terms.encode();
  making.capacity = terms.capacityNeeded();
  making.capacity = std::max<uint64_t>(making.capacity, 200);
  ASSERT_EQ(net.run(net.signedBy(kAlice, Ledger::T_PROGRAM_CREATE, making)), "");
  ASSERT_EQ(net.run(net.signedBy(kAlice, Ledger::T_PROGRAM_CREATE, bondCreation(net, kAlice, bond, id, terms))), "");

  auto commitment = [](uint64_t period, uint64_t lastSequence) {
    series::Commit c;
    c.period = period;
    c.root = std::string(32, 'r');
    c.depth = 2;
    c.lastSequence = lastSequence;
    return c.encode();
  };
  auto commit = [&](uint64_t slot, uint64_t period, uint64_t lastSequence, uint64_t amount) {
    net.nextAt = slot;
    Ledger::TxProgramCall call = net.calling(kAlice, id, series::M_COMMIT, commitment(period, lastSequence));
    call.amounts = token_amounts::nativeOnly(amount);
    return net.run(net.signedBy(kAlice, Ledger::T_PROGRAM_CALL, call));
  };

  // On time: the value comes back.
  int64_t alice = net.balance(kAlice);
  int64_t fees = net.balance(AccountIds::ID_FEE);
  ASSERT_EQ(commit(*terms.endOf(0), 0, 3, 50), "");
  EXPECT_EQ(net.balance(kAlice), alice - 20);
  const int64_t callFee = net.balance(AccountIds::ID_FEE) - fees;

  // Two slots late: ⌈100 000 × 10 / 86 400⌉ = 12 to the fee account, the rest back.
  alice = net.balance(kAlice);
  fees = net.balance(AccountIds::ID_FEE);
  ASSERT_EQ(commit(*terms.deadlineOf(1) + 2, 1, 7, 50), "");
  EXPECT_EQ(net.balance(kAlice), alice - 20 - 12);
  EXPECT_EQ(net.balance(AccountIds::ID_FEE) - fees, callFee + 12);
  EXPECT_EQ(net.balance(id), static_cast<int64_t>(kSeriesRent)) << "the series keeps only its rent";

  auto state = series::State::read(terms, net.state(id));
  ASSERT_TRUE(state.isOk());
  EXPECT_EQ(state.value().next, 2u);
  ASSERT_EQ(state.value().kept.size(), 2u);
  EXPECT_EQ(state.value().kept[1].lastSequence, 7u);
  EXPECT_EQ(state.value().kept[1].height, net.tip.block.index);

  // Past period 2's grace: missed, for good.
  net.nextAt = *terms.graceEndOf(2) + 1;
  Ledger::TxProgramCall late = net.calling(kAlice, id, series::M_COMMIT, commitment(2, 9));
  late.amounts = token_amounts::nativeOnly(1'000);
  EXPECT_TRUE(contains(net.refusal(net.signedBy(kAlice, Ledger::T_PROGRAM_CALL, late)), "missed"));
}

TEST(SeriesOnChainTest, AnEquivocationIsSlashedIntoADistributionClaimedFromAnAccount) {
  using program::BuiltIn;
  namespace series = program::series;
  namespace bond = program::bond;
  namespace distribution = program::distribution;
  Net net([](Chain::BlockChainConfig& config) {
    config.programs.enabled = {BuiltIn::SERIES, BuiltIn::BOND, BuiltIn::DISTRIBUTION};
    shortWindows(config);
    config.maxCustomMetaSize = 64 * 1024; // keys in the bond's terms, statements in a slash
  });
  net.registry.add(BuiltIn::SERIES, std::make_shared<series::Program>());
  net.registry.add(BuiltIn::BOND, std::make_shared<bond::Program>());
  net.registry.add(BuiltIn::DISTRIBUTION, std::make_shared<distribution::Program>());
  net.addUser(kAlice, 1'000'000);
  net.addUser(kBob, 1'000);
  const uint64_t bondId = kP;
  const uint64_t seriesId = kP + 1;
  const uint64_t potId = kP + 2;
  series::Terms terms;
  terms.owner = kAlice;
  terms.startSlot = net.nextSlot() + 2;
  terms.periodSlots = 4;
  terms.deadlineSlots = 1;
  terms.graceSlots = 2;
  terms.kept = 2;
  terms.domain = "example:balance";
  terms.bond = bondId;
  terms.lateFee = 100;
  Ledger::TxProgramCreate making = net.creation(kAlice, seriesId, kSeriesRent);
  making.program = BuiltIn::SERIES;
  making.meta = terms.encode();
  making.capacity = std::max<uint64_t>(terms.capacityNeeded(), 200);
  ASSERT_EQ(net.run(net.signedBy(kAlice, Ledger::T_PROGRAM_CREATE, making)), "");
  ASSERT_EQ(net.run(net.signedBy(kAlice, Ledger::T_PROGRAM_CREATE, bondCreation(net, kAlice, bondId, seriesId, terms))),
            "");

  // A period's tree: Bob's 600, and 400 for a key no one here holds.
  const std::string salt(32, 's');
  const program::Leaf bobs{program::Leaf::claimKey(salt, utl::accountIdOf(net.keys.at(kBob).publicKey)),
                           std::string(32, 'c'), 600};
  const program::Leaf other{program::Leaf::claimKey(salt, std::string(32, 'x')), std::string(32, 'c'), 400};
  std::vector<program::Leaf> leaves{bobs, other};
  std::sort(leaves.begin(), leaves.end(), [](const auto& a, const auto& b) { return a.key < b.key; });
  auto tree = program::Tree::build(leaves);
  ASSERT_TRUE(tree.isOk());
  series::Commit c{0, tree.value().root().hash, 1'000, tree.value().depth(), 1, false};
  net.nextAt = *terms.endOf(0);
  ASSERT_EQ(net.call(kAlice, seriesId, series::M_COMMIT, c.encode()), "");

  // Alice signs two contents for one sequence: anyone may slash.
  auto statement = [&](char content) {
    program::Statement s;
    s.domain = terms.domain;
    s.sequence = 7;
    s.contentHash = std::string(32, content);
    EXPECT_TRUE(s.sign(net.keys.at(kAlice).privateKey).isOk());
    return s;
  };
  bond::Slash slash;
  slash.fault = bond::Fault::Equivocation;
  slash.first = statement('a');
  slash.second = statement('b');
  Ledger::TxProgramCall slashing = net.calling(kBob, bondId, bond::M_SLASH, slash.encode());
  slashing.fee = 500;
  const int64_t bob = net.balance(kBob);
  ASSERT_EQ(net.run(net.signedBy(kBob, Ledger::T_PROGRAM_CALL, slashing)), "");
  EXPECT_EQ(net.balance(kBob), bob - 500 + 10'000) << "the prover's 10 %, at once";

  // The rest once period 0's commitment stood the check window (PG038): anyone settles.
  const uint64_t windowEnd = *terms.endOf(0) + kCheckWindowSlots;
  Ledger::TxProgramCall settling = net.calling(kBob, bondId, bond::M_SETTLE, bond::Settlement{}.encode());
  settling.newAccountIds = {potId};
  settling.fee = 50;
  const std::string early = net.refusal(callIn(net, windowEnd, settling));
  EXPECT_TRUE(contains(early, "check window")) << early;
  ASSERT_EQ(net.run(callIn(net, windowEnd + 1, settling)), "");
  const auto pot = distribution::Terms::decode(net.state(potId).terms);
  ASSERT_TRUE(pot.isOk());
  EXPECT_EQ(pot.value().root, tree.value().root().hash);
  EXPECT_EQ(net.state(potId).nativeHeld(), pot.value().pot);

  // Bob claims his leaf from his own account: his transaction's signature is the proof.
  size_t index = 0;
  while (tree.value().leaves()[index].key != bobs.key) {
    ++index;
  }
  distribution::Claim claim;
  claim.form = distribution::ClaimForm::Account;
  claim.salt = salt;
  claim.contentHash = bobs.contentHash;
  claim.amount = 600;
  claim.path = tree.value().path(index);
  claim.keyIndex = 0;
  const int64_t before = net.balance(kBob);
  ASSERT_EQ(net.call(kBob, potId, distribution::M_CLAIM, claim.encode()), "");
  EXPECT_EQ(net.balance(kBob), before - 20 + static_cast<int64_t>(pot.value().pot * 600 / 1'000));
  EXPECT_TRUE(contains(net.callRefusal(kBob, potId, distribution::M_CLAIM, claim.encode()), "was claimed"));
  // Alice's key isn't the leaf's: her claim of Bob's leaf fails even signed by her.
  EXPECT_FALSE(net.callRefusal(kAlice, potId, distribution::M_CLAIM, claim.encode()).empty());
}

/** A slash for a missed commitment: no proof but the series. */
std::string missedSlash() {
  program::bond::Slash s;
  s.fault = program::bond::Fault::Missed;
  return s.encode();
}

TEST(SeriesOnChainTest, AMissedCommitmentIsSlashedOnceABlockPastItsGraceIsFinal) {
  using program::BuiltIn;
  namespace series = program::series;
  namespace bond = program::bond;
  Net net([](Chain::BlockChainConfig& config) {
    config.programs.enabled = {BuiltIn::SERIES, BuiltIn::BOND};
    shortWindows(config);
    config.maxCustomMetaSize = 64 * 1024;
  });
  net.registry.add(BuiltIn::SERIES, std::make_shared<series::Program>());
  net.registry.add(BuiltIn::BOND, std::make_shared<bond::Program>());
  net.addUser(kAlice, 1'000'000);
  net.addUser(kBob, 1'000);
  const uint64_t bondId = kP;
  const uint64_t seriesId = kP + 1;
  series::Terms terms;
  terms.owner = kAlice;
  terms.startSlot = net.nextSlot() + 4; // the bond is made after it: the empty block past grace needs its lag
  terms.periodSlots = 4;
  terms.deadlineSlots = 1;
  terms.graceSlots = 2;
  terms.kept = 2;
  terms.domain = "example:balance";
  terms.bond = bondId;
  terms.lateFee = 100;
  Ledger::TxProgramCreate making = net.creation(kAlice, seriesId, kSeriesRent);
  making.program = BuiltIn::SERIES;
  making.meta = terms.encode();
  making.capacity = std::max<uint64_t>(terms.capacityNeeded(), 200);
  ASSERT_EQ(net.run(net.signedBy(kAlice, Ledger::T_PROGRAM_CREATE, making)), "");
  ASSERT_EQ(net.run(net.signedBy(kAlice, Ledger::T_PROGRAM_CREATE, bondCreation(net, kAlice, bondId, seriesId, terms))),
            "");

  // Period 0 is never committed. A block lands just past its grace.
  const uint64_t graceEnd = *terms.graceEndOf(0);
  net.nextAt = graceEnd + 1;
  ASSERT_EQ(net.commit({}), "");
  const uint64_t finalitySlots = 3600 / 5; // the fixtures' finalitySeconds over their slot duration

  // Before that block is final, a rewind could still put a commitment in its place.
  auto slashing = [&]() {
    Ledger::TxProgramCall tx = net.calling(kBob, bondId, bond::M_SLASH, missedSlash());
    tx.validationTsMax = 80'000; // past the finality wait, within the network's most
    return net.signedBy(kBob, Ledger::T_PROGRAM_CALL, tx);
  };
  net.nextAt = graceEnd + finalitySlots;
  const std::string early = net.refusal(slashing());
  EXPECT_TRUE(contains(early, "not missed")) << early;

  net.nextAt = graceEnd + 1 + finalitySlots;
  const int64_t bob = net.balance(kBob);
  ASSERT_EQ(net.run(slashing()), "");
  EXPECT_EQ(net.balance(kBob), bob - 20 + 10'000);
  const int64_t recycled = net.balance(AccountIds::ID_RECYCLE);
  // Named for the distribution it may make (PG051): with no tree it makes none, and the call stands.
  const uint64_t potId = kP + 7;
  Ledger::TxProgramCall settling = net.calling(kBob, bondId, bond::M_SETTLE, bond::Settlement{}.encode());
  settling.newAccountIds = {potId};
  ASSERT_EQ(net.run(callIn(net, net.nextSlot(), settling)), "") << "nothing committed: no window to wait for";
  EXPECT_EQ(net.balance(AccountIds::ID_RECYCLE), recycled + 90'000) << "no tree: the rest recycled";
  EXPECT_FALSE(net.exists(potId)) << "no distribution made";
}

TEST(SeriesOnChainTest, ASeriesAndItsBondMayShareABlockSeriesFirst) {
  // A bond's creation reads its series as the transaction finds the draft (PG046): made earlier in the
  // same block counts, on the leader and on a node checking the block.
  using program::BuiltIn;
  namespace series = program::series;
  namespace bond = program::bond;
  Net net([](Chain::BlockChainConfig& config) {
    config.programs.enabled = {BuiltIn::SERIES, BuiltIn::BOND};
    shortWindows(config);
    config.maxCustomMetaSize = 64 * 1024;
  });
  net.registry.add(BuiltIn::SERIES, std::make_shared<series::Program>());
  net.registry.add(BuiltIn::BOND, std::make_shared<bond::Program>());
  net.addUser(kAlice, 1'000'000);
  const uint64_t bondId = kP;
  const uint64_t seriesId = kP + 1;
  series::Terms terms;
  terms.owner = kAlice;
  terms.startSlot = net.nextSlot() + 2;
  terms.periodSlots = 4;
  terms.deadlineSlots = 1;
  terms.graceSlots = 2;
  terms.kept = 2;
  terms.domain = "example:balance";
  terms.bond = bondId;
  terms.lateFee = 100;
  Ledger::TxProgramCreate making = net.creation(kAlice, seriesId, kSeriesRent);
  making.program = BuiltIn::SERIES;
  making.meta = terms.encode();
  making.capacity = std::max<uint64_t>(terms.capacityNeeded(), 200);
  const Ledger::Record seriesRecord = net.signedBy(kAlice, Ledger::T_PROGRAM_CREATE, making);
  const Ledger::Record bondRecord =
      net.signedBy(kAlice, Ledger::T_PROGRAM_CREATE, bondCreation(net, kAlice, bondId, seriesId, terms));

  {
    AccountBuffer draft;
    std::string error;
    ASSERT_FALSE(net.lead(draft, bondRecord, &error)) << "the bond before its series";
    EXPECT_TRUE(contains(error, "is not there")) << error;
  }
  AccountBuffer draft;
  std::string error;
  const auto first = net.lead(draft, seriesRecord, &error);
  ASSERT_TRUE(first) << error;
  const auto second = net.lead(draft, bondRecord, &error);
  ASSERT_TRUE(second) << error;
  ASSERT_EQ(net.commit({*first, *second}), "");
  EXPECT_EQ(net.state(bondId).program, BuiltIn::BOND);
}

/** A series by `owner` on bond `bondId`: periods of 4 slots from two slots on, two kept. */
program::series::Terms makeSeries(Net& net, uint64_t owner, uint64_t bondId, uint64_t seriesId) {
  program::series::Terms terms;
  terms.owner = owner;
  terms.startSlot = net.nextSlot() + 2;
  terms.periodSlots = 4;
  terms.deadlineSlots = 1;
  terms.graceSlots = 2;
  terms.kept = 2;
  terms.domain = "example:balance";
  terms.bond = bondId;
  terms.lateFee = 100;
  Ledger::TxProgramCreate making = net.creation(owner, seriesId, kSeriesRent);
  making.program = program::BuiltIn::SERIES;
  making.meta = terms.encode();
  making.capacity = std::max<uint64_t>(terms.capacityNeeded(), 200);
  EXPECT_EQ(net.run(net.signedBy(owner, Ledger::T_PROGRAM_CREATE, making)), "");
  return terms;
}

/** A network running the series, the bond, the challenge and the distribution, Alice's bond and series. */
struct OwnedScene {
  OwnedScene()
      : net([](Chain::BlockChainConfig& config) {
          using program::BuiltIn;
          config.programs.enabled = {BuiltIn::SERIES, BuiltIn::BOND, BuiltIn::CHALLENGE, BuiltIn::DISTRIBUTION};
          shortWindows(config);
          for (auto& entry : config.programs.params) {
            if (entry.program == BuiltIn::CHALLENGE) { // the least answer window: a challenge's rent stays small
              entry.bytes =
                  program::challenge::Params{100, program::challenge::Params::MIN_ANSWER_WINDOW_SECONDS}.encode();
            }
          }
          config.maxCustomMetaSize = 64 * 1024; // keys in the bond's terms, leaves and statements in calls
        }) {
    using program::BuiltIn;
    net.registry.add(BuiltIn::SERIES, std::make_shared<program::series::Program>());
    net.registry.add(BuiltIn::BOND, std::make_shared<program::bond::Program>());
    net.registry.add(BuiltIn::CHALLENGE, std::make_shared<program::challenge::Program>());
    net.registry.add(BuiltIn::DISTRIBUTION, std::make_shared<program::distribution::Program>());
    net.addUser(kAlice, 1'000'000);
    net.addUser(kBob, 1'000'000);
    terms = makeSeries(net, kAlice, kBondId, kSeriesId);
    EXPECT_EQ(
        net.run(net.signedBy(kAlice, Ledger::T_PROGRAM_CREATE, bondCreation(net, kAlice, kBondId, kSeriesId, terms))),
        "");
    ids.accountId = utl::accountIdOf(net.keys.at(kBob).publicKey);
  }

  /** Alice's statement, signed with her bond's key. */
  program::Statement statement(uint64_t sequence, std::string contentHash) {
    program::Statement s;
    s.domain = terms.domain;
    s.sequence = sequence;
    s.contentHash = std::move(contentHash);
    EXPECT_TRUE(s.sign(net.keys.at(kAlice).privateKey).isOk());
    return s;
  }
  /** Period 0's commitment of `tree`, on time. */
  std::string commit(const program::Tree& tree, uint64_t lastSequence) {
    program::series::Commit c{0, tree.root().hash, tree.root().sum, tree.depth(), lastSequence, false};
    net.nextAt = *terms.endOf(0);
    return net.call(kAlice, kSeriesId, program::series::M_COMMIT, c.encode());
  }

  constexpr static uint64_t kBondId = kP;
  constexpr static uint64_t kSeriesId = kP + 1;
  constexpr static uint64_t kChallengeId = kP + 2;
  constexpr static uint64_t kPotId = kP + 3;

  Net net;
  program::series::Terms terms;
  /** Bob's leaf ids: a claim leaf his account owns. */
  program::owned::Ids ids;
  const std::string salt = std::string(32, 's');
};

/** An owned leaf, as its holder keeps it. */
struct OwnedLeaf {
  std::string key;
  uint64_t amount{0};
  uint64_t debited{0};
  std::string lastAuth = program::owned::zeros();
  uint64_t creditedBefore{0};
  program::owned::ListOpening credits;
  std::string content = std::string(32, 'c');

  program::Leaf leaf() const {
    return program::Leaf{
        key, program::owned::contentHash(debited, lastAuth, creditedBefore, credits.root().value().hash, content),
        amount};
  }
};

size_t indexOf(const program::Tree& tree, const program::Leaf& leaf) {
  size_t i = 0;
  while (tree.leaves()[i].key != leaf.key) {
    ++i;
  }
  return i;
}

program::Tree treeOf(std::vector<program::Leaf> leaves) {
  std::sort(leaves.begin(), leaves.end(), [](const auto& a, const auto& b) { return a.key < b.key; });
  auto tree = program::Tree::build(leaves);
  EXPECT_TRUE(tree.isOk());
  return tree.value();
}

TEST(SeriesOnChainTest, AChallengeOfAnOwnedLeafIsAnsweredWithItsOwnersSay) {
  namespace bond = program::bond;
  namespace challenge = program::challenge;
  namespace owned = program::owned;
  OwnedScene s;
  Net& net = s.net;

  // Alice told Bob his leaf holds 600; since, Bob signed a lowering of 100, and the leaf shows it.
  OwnedLeaf bobs;
  bobs.key = s.ids.keyFor(s.salt);
  bobs.amount = 500;
  bobs.debited = 100;
  bobs.creditedBefore = 600;
  program::Authorization lowering;
  lowering.series = OwnedScene::kSeriesId;
  lowering.domain = s.terms.domain;
  lowering.key = bobs.key;
  lowering.decrease = 100;
  lowering.purpose = std::string(32, 'u');
  ASSERT_TRUE(lowering.sign(net.keys.at(kBob).privateKey).isOk());
  bobs.lastAuth = lowering.id();
  const program::Leaf other{program::Leaf::claimKey(s.salt, std::string(32, 'x')), std::string(32, 'c'), 400};
  const program::Tree tree = treeOf({bobs.leaf(), other});
  ASSERT_EQ(s.commit(tree, 1), "");

  // Bob, holding the statement that said 600, asks the bond whether his leaf still holds it.
  challenge::Opening o;
  o.kind = challenge::Kind::Holds;
  o.statement =
      s.statement(1, program::Leaf::leafStatementHash(bobs.key, 600, 0, owned::zeros(), std::string(32, 'o')));
  o.key = bobs.key;
  o.amount = 600;
  o.lastAuth = owned::zeros();
  o.other = std::string(32, 'o');
  Ledger::TxProgramCall opening = net.calling(kBob, OwnedScene::kBondId, bond::M_CHALLENGE, o.encode());
  opening.amounts = token_amounts::nativeOnly(100'000); // the deposit and the challenge's rent
  opening.newAccountIds = {OwnedScene::kChallengeId};
  opening.fee = 100;
  ASSERT_EQ(net.run(net.signedBy(kBob, Ledger::T_PROGRAM_CALL, opening)), "");
  const int64_t deposit = net.balance(OwnedScene::kChallengeId);
  EXPECT_EQ(challenge::statusOf(net.state(OwnedScene::kChallengeId)), challenge::Status::Open);

  // Alice answers with the leaf as it is and Bob's own say for the 100: the deposit is hers.
  challenge::Answer a;
  a.form = challenge::Answer::Form::Owned;
  a.amount = bobs.amount;
  a.debited = bobs.debited;
  a.lastAuth = bobs.lastAuth;
  a.creditedBefore = bobs.creditedBefore;
  a.credits = bobs.credits;
  a.content = bobs.content;
  a.path = tree.path(indexOf(tree, bobs.leaf()));
  const std::string unsaid = net.callRefusal(kAlice, OwnedScene::kChallengeId, challenge::M_ANSWER, a.encode());
  EXPECT_TRUE(contains(unsaid, "owner's authorization")) << unsaid;
  a.owner = challenge::OwnerProof{lowering, net.keys.at(kBob).publicKey, s.salt, s.ids};
  const int64_t alice = net.balance(kAlice);
  ASSERT_EQ(net.call(kAlice, OwnedScene::kChallengeId, challenge::M_ANSWER, a.encode()), "");
  EXPECT_EQ(net.balance(kAlice), alice - 20 + deposit);
  EXPECT_EQ(challenge::statusOf(net.state(OwnedScene::kChallengeId)), challenge::Status::Answered);
}

TEST(SeriesOnChainTest, AnOwnedLeafBreakingTheSumRuleIsSlashedAndSettled) {
  namespace bond = program::bond;
  namespace distribution = program::distribution;
  namespace owned = program::owned;
  OwnedScene s;
  Net& net = s.net;

  // Bob's leaf says 640 with 590 credited before and a credit list of 40: 630, not 640.
  OwnedLeaf bobs;
  bobs.key = s.ids.keyFor(s.salt);
  bobs.amount = 640;
  bobs.creditedBefore = 590;
  auto credits = owned::creditList({{owned::authCreditId(std::string(32, 'a')), 40}});
  ASSERT_TRUE(credits.isOk());
  bobs.credits = owned::openingOf(credits.value());
  const program::Leaf other{program::Leaf::claimKey(s.salt, std::string(32, 'x')), std::string(32, 'c'), 400};
  const program::Tree tree = treeOf({bobs.leaf(), other});
  ASSERT_EQ(s.commit(tree, 1), "");

  // The leaf opened is the proof: anyone slashes.
  bond::Slash slash;
  slash.fault = bond::Fault::Equivocation;
  slash.form = bond::Equivocation::SumRule;
  slash.leaf.period = 0;
  slash.leaf.key = bobs.key;
  slash.leaf.amount = bobs.amount;
  slash.leaf.debited = bobs.debited;
  slash.leaf.lastAuth = bobs.lastAuth;
  slash.leaf.creditedBefore = bobs.creditedBefore;
  slash.leaf.credits = bobs.credits;
  slash.leaf.content = bobs.content;
  slash.leaf.path = tree.path(indexOf(tree, bobs.leaf()));
  Ledger::TxProgramCall slashing = net.calling(kBob, OwnedScene::kBondId, bond::M_SLASH, slash.encode());
  slashing.fee = 500;
  const int64_t bob = net.balance(kBob);
  ASSERT_EQ(net.run(net.signedBy(kBob, Ledger::T_PROGRAM_CALL, slashing)), "");
  EXPECT_EQ(net.balance(kBob), bob - 500 + 10'000) << "the prover's 10 %, at once";

  // The rest once the commitment stood its check window, against that commitment.
  const uint64_t windowEnd = *s.terms.endOf(0) + kCheckWindowSlots;
  Ledger::TxProgramCall settling = net.calling(kBob, OwnedScene::kBondId, bond::M_SETTLE, bond::Settlement{}.encode());
  settling.newAccountIds = {OwnedScene::kPotId};
  settling.fee = 50;
  ASSERT_EQ(net.run(callIn(net, windowEnd + 1, settling)), "");
  const auto pot = distribution::Terms::decode(net.state(OwnedScene::kPotId).terms);
  ASSERT_TRUE(pot.isOk());
  EXPECT_EQ(pot.value().root, tree.root().hash);
}

TEST(VaultOnChainTest, ADepositIsCreditedWithdrawnAndPaidAfterTheCheckWindow) {
  // § 9.6, PG047: series, vault, then bond; Bob's deposit credited to his leaf, his withdrawal of part of
  // it recorded by the leaf's proof and paid once its commitment stood the check window.
  using program::BuiltIn;
  namespace series = program::series;
  namespace bond = program::bond;
  namespace vault = program::vault;
  namespace owned = program::owned;
  Net net([](Chain::BlockChainConfig& config) {
    config.programs.enabled = {BuiltIn::SERIES, BuiltIn::BOND, BuiltIn::CHALLENGE, BuiltIn::DISTRIBUTION,
                               BuiltIn::VAULT};
    shortWindows(config);
    config.maxCustomMetaSize = 64 * 1024;
  });
  net.registry.add(BuiltIn::SERIES, std::make_shared<series::Program>());
  net.registry.add(BuiltIn::BOND, std::make_shared<bond::Program>());
  net.registry.add(BuiltIn::CHALLENGE, std::make_shared<program::challenge::Program>());
  net.registry.add(BuiltIn::DISTRIBUTION, std::make_shared<program::distribution::Program>());
  net.registry.add(BuiltIn::VAULT, std::make_shared<vault::Program>());
  net.addUser(kAlice, 1'000'000);
  net.addUser(kBob, 1'000'000);
  constexpr uint64_t kBondId = kP;
  constexpr uint64_t kSeriesId = kP + 1;
  constexpr uint64_t kVaultId = kP + 2;

  series::Terms terms;
  terms.owner = kAlice;
  terms.startSlot = net.nextSlot() + 4;
  terms.periodSlots = 40;
  terms.deadlineSlots = 1;
  terms.graceSlots = 2;
  terms.kept = 2;
  terms.domain = "example:balance";
  terms.bond = kBondId;
  terms.lateFee = 100;
  terms.vault = kVaultId;
  Ledger::TxProgramCreate making = net.creation(kAlice, kSeriesId, kSeriesRent);
  making.program = BuiltIn::SERIES;
  making.meta = terms.encode();
  making.capacity = std::max<uint64_t>(terms.capacityNeeded(), 200);
  ASSERT_EQ(net.run(net.signedBy(kAlice, Ledger::T_PROGRAM_CREATE, making)), "");

  vault::Terms vt;
  vt.owner = kAlice;
  vt.series = kSeriesId;
  vt.bond = kBondId;
  vt.seriesTerms = series::termsHash(terms.encode());
  vt.depositsKept = 4;
  vt.payoutsKept = 4;
  vt.minDeposit = vault::Params{}.minDeposit;
  Ledger::TxProgramCreate vaultMaking = net.creation(kAlice, kVaultId, kSeriesRent);
  vaultMaking.program = BuiltIn::VAULT;
  vaultMaking.meta = vt.encode();
  vaultMaking.capacity = vault::capacityNeeded(vt);
  vaultMaking.fee = 100;
  ASSERT_EQ(net.run(net.signedBy(kAlice, Ledger::T_PROGRAM_CREATE, vaultMaking)), "");

  Ledger::TxProgramCreate bondMaking = bondCreation(net, kAlice, kBondId, kSeriesId, terms);
  auto bt = bond::Terms::decode(bondMaking.meta).value();
  bt.vault = kVaultId;
  program::Network pn;
  pn.slotDuration = 5;
  pn.params[BuiltIn::CHALLENGE] =
      program::challenge::Params{100, program::challenge::Params::MIN_ANSWER_WINDOW_SECONDS}.encode();
  bt.timelyPeriods = static_cast<uint32_t>(*bond::timelyPeriodsNeeded(terms, bt.checkWindowSlots, pn));
  bondMaking.meta = bt.encode();
  bondMaking.capacity = bond::capacityNeeded(bt);
  ASSERT_EQ(net.run(net.signedBy(kAlice, Ledger::T_PROGRAM_CREATE, bondMaking)), "");

  // Bob pays 1 000 in for himself, with a nonce Alice gave him.
  const std::string bobId = utl::accountIdOf(net.keys.at(kBob).publicKey);
  vault::DepositArgs deposit;
  deposit.reference = vault::depositReference(bobId, std::string(32, 'n'));
  Ledger::TxProgramCall paying = net.calling(kBob, kVaultId, vault::M_DEPOSIT, deposit.encode());
  paying.amounts = token_amounts::nativeOnly(1'000);
  ASSERT_EQ(net.run(net.signedBy(kBob, Ledger::T_PROGRAM_CALL, paying)), "");
  EXPECT_EQ(net.state(kVaultId).nativeHeld(), 1'000u);

  // Period 0: Bob's leaf lists the deposit and his lowering of 400 for a payout to himself.
  owned::Ids ids;
  ids.accountId = bobId;
  const std::string salt(32, 's');
  program::Authorization lowering;
  lowering.series = kSeriesId;
  lowering.domain = terms.domain;
  lowering.key = ids.keyFor(salt);
  lowering.decrease = 400;
  lowering.purpose = vault::payoutPurpose(kVaultId, 400, kBob);
  ASSERT_TRUE(lowering.sign(net.keys.at(kBob).privateKey).isOk());
  const program::Tree credits = owned::creditList({{owned::depositCreditId(kVaultId, 0), 1'000}}).value();
  const std::string content(32, 'c');
  const program::Leaf bobs{lowering.key, owned::contentHash(400, lowering.id(), 0, credits.root().hash, content), 600};
  const program::Tree tree = treeOf({bobs});
  const auto commit = [&](uint64_t period) {
    net.nextAt = *terms.endOf(period);
    return net.call(kAlice, kSeriesId, series::M_COMMIT,
                    series::Commit{period, tree.root().hash, tree.root().sum, tree.depth(), 1, false, 1}.encode());
  };
  ASSERT_EQ(commit(0), "");

  vault::WithdrawArgs w;
  w.owner = program::challenge::OwnerProof{lowering, net.keys.at(kBob).publicKey, salt, ids};
  w.amount = 400;
  w.destination = kBob;
  w.proof = vault::WithdrawArgs::Proof::Leaf;
  w.leafAmount = 600;
  w.period = 0;
  w.creditedBefore = 0;
  w.credits = owned::openingOf(credits);
  w.content = content;
  w.path = tree.path(0);
  ASSERT_EQ(net.call(kBob, kVaultId, vault::M_WITHDRAW, w.encode()), "");

  // Paid once period 0's commitment stood the check window, the series current.
  const std::string early = net.callRefusal(kBob, kVaultId, vault::M_PAY, vault::PayArgs{0}.encode());
  EXPECT_TRUE(contains(early, "check window")) << early;
  for (uint64_t period = 1; period <= 4; ++period) {
    ASSERT_EQ(commit(period), "") << period;
  }
  const int64_t before = net.balance(kBob);
  net.nextAt = *terms.endOf(4) + 1;
  ASSERT_EQ(net.call(kBob, kVaultId, vault::M_PAY, vault::PayArgs{0}.encode()), "");
  EXPECT_EQ(net.balance(kBob), before - 20 + 400);
  EXPECT_EQ(net.state(kVaultId).nativeHeld(), 600u);
}

} // namespace
