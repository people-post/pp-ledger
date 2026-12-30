#include "ledger/program/Program.h"

#include "ledger/program/BuiltIn.h"

#include <gtest/gtest.h>

#include <set>

#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace pp::ledger::program {
namespace {

constexpr uint16_t kCount = 1;

/** Amounts as plain digits: what these tests read is whether a line is there. */
std::string text(uint64_t value, uint64_t) {
  return std::to_string(value);
}

/** Counts its calls in its own storage, and refuses any method but `kCount`. */
class Counter final : public Program {
public:
  Roe<void> checkCreate(const Creation& creation) const override {
    if (creation.account.capacity < 32) {
      return Error("A counter needs room for its count");
    }
    return {};
  }

  Roe<void> call(Host& host, uint16_t method, std::string_view) const override {
    if (method != kCount) {
      return Error("A counter only counts");
    }
    const auto found = host.state().storage.find("n");
    const char next = found == host.state().storage.end() ? char{1} : static_cast<char>(found->second.at(0) + 1);
    return host.writeStorage("n", 0, std::string(1, next));
  }
};

/** A host with one account and no ledger behind it: what a program needs to be run alone. */
class LoneHost final : public Host {
public:
  ProgramAccount account;
  /** Set to make every change fail, as a ledger that refuses would. */
  bool refusing{false};

  uint64_t self() const override { return 7; }
  uint64_t caller() const override { return 9; }
  bool callerIsSigner() const override { return true; }
  uint64_t value() const override { return 0; }
  Now now() const override { return {}; }
  const Network& network() const override { return network_; }
  Roe<uint64_t> finalizedSlot() override { return uint64_t{0}; }
  Roe<std::string> signerKey(uint32_t) override { return Error("no keys here"); }
  Roe<uint64_t> rentOf(const NewAccount&) override { return uint64_t{1}; }
  const ProgramAccount& state() const override { return account; }
  Roe<AccountView> readAccount(uint64_t accountId) override {
    return Error(1, "Account not found: " + std::to_string(accountId));
  }
  Roe<void> transfer(uint64_t, uint64_t, uint64_t) override { return refused(); }
  Roe<void> setHeld(uint64_t) override { return refused(); }
  Roe<void> writeStorage(std::string_view key, uint64_t offset, std::string_view bytes) override {
    if (refusing || !account.write(key, offset, bytes)) {
      return refused();
    }
    return {};
  }
  Roe<uint64_t> create(const NewAccount&) override { return refused(); }
  Roe<void> call(uint64_t, uint16_t, std::string_view, uint64_t) override { return refused(); }

private:
  static Error refused() { return Error(2, "The ledger refuses"); }
  Network network_;
};

TEST(ProgramRegistryTest, FindsWhatWasAddedAndNothingElse) {
  Registry registry;
  const auto counter = std::make_shared<Counter>();
  registry.add(70000, counter);
  EXPECT_EQ(registry.find(70000), counter.get());
  EXPECT_EQ(registry.find(70001), nullptr);
}

TEST(ProgramRegistryTest, TheBuiltInProgramsAreTheOnesBuilt) {
  for (uint64_t id : {BuiltIn::SERIES, BuiltIn::BOND, BuiltIn::CHALLENGE, BuiltIn::DISTRIBUTION, BuiltIn::VAULT}) {
    EXPECT_NE(Registry::builtIn().find(id), nullptr) << id;
  }
  EXPECT_EQ(Registry::builtIn().find(BuiltIn::VAULT + 1), nullptr);
}

// Each program owns its network parameters (PG030): its defaults pass its own check and read as lines.
TEST(ProgramTest, EachBuiltInOwnsItsParameters) {
  const Registry& registry = Registry::builtIn();
  for (uint64_t id : registry.ids()) {
    const Program* program = registry.find(id);
    const std::string defaults = program->defaultParams();
    ASSERT_FALSE(defaults.empty()) << id;
    EXPECT_TRUE(program->checkParams(defaults).isOk()) << id;
    EXPECT_FALSE(program->describeParams(defaults, text).empty()) << id;
    EXPECT_FALSE(program->checkParams(defaults.substr(1)).isOk()) << id << ": bytes that don't read";
    EXPECT_TRUE(program->describeParams(defaults + "x", text).empty()) << id;
  }
  std::set<std::string> names;
  for (uint64_t id : registry.ids()) {
    const Program* program = registry.find(id);
    EXPECT_FALSE(program->name().empty()) << id;
    names.insert(program->name());
    EXPECT_TRUE(program->describeTerms("x", text).empty()) << id << ": terms that don't read show nothing";
    EXPECT_TRUE(program->describeCall(999, "", text).empty()) << id << ": an unknown method shows nothing";
  }
  EXPECT_EQ(names.size(), registry.ids().size()) << "each its own name";
  const Counter none;
  EXPECT_TRUE(none.defaultParams().empty()) << "a program may take none";
  EXPECT_TRUE(none.checkParams("").isOk());
  EXPECT_FALSE(none.checkParams("x").isOk());
}

// A program is run with a host and nothing else: no chain, no block, no ledger on disk.
TEST(ProgramTest, RunsBehindAHostAlone) {
  const Counter counter;
  LoneHost host;
  host.account.capacity = 64;
  ASSERT_TRUE(counter.call(host, kCount, {}).isOk());
  ASSERT_TRUE(counter.call(host, kCount, {}).isOk());
  EXPECT_EQ(host.account.storage.at("n"), std::string(1, char{2}));

  NewAccount small;
  small.capacity = 8;
  const auto refusedCreate = counter.checkCreate(Creation{small, 7, 9, true, {}, {}, {}, {}});
  ASSERT_FALSE(refusedCreate.isOk());
  EXPECT_LT(refusedCreate.error().code, 0) << "a program's own refusal carries no ledger code";
}

TEST(ProgramTest, AHostsRefusalReachesTheCallerWithItsCode) {
  const Counter counter;
  LoneHost host;
  host.account.capacity = 64;
  host.refusing = true;
  const auto ran = counter.call(host, kCount, {});
  ASSERT_FALSE(ran.isOk());
  EXPECT_EQ(ran.error().code, 2);
  EXPECT_EQ(ran.error().message, "The ledger refuses");
  EXPECT_FALSE(counter.call(host, 99, {}).isOk());
}

} // namespace
} // namespace pp::ledger::program
