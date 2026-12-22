// Seeds of the record and block targets: a record of each transaction type, and blocks holding them
// (testing/FuzzSeeds.h).

#include "ledger/ledger/Ledger.h"
#include "testing/FuzzSeeds.h"

#include <gtest/gtest.h>

#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace {

using pp::ledger::Ledger;
namespace utl = pp::ledger::utl;

const std::filesystem::path kSeeds = PP_LEDGER_FUZZ_SEEDS;

/** A record of each transaction type, its transaction default but for a fee and a meta where it has them. */
std::vector<Ledger::Record> recordOfEachType() {
  std::vector<Ledger::Record> records;
  [&]<size_t... I>(std::index_sequence<I...>) {
    (
        [&] {
          std::variant_alternative_t<I, Ledger::TypedTx> tx{};
          if constexpr (std::is_base_of_v<Ledger::TxCommon, decltype(tx)>) {
            tx.fee = 1000 + I;
            tx.meta = "meta of type " + std::to_string(Ledger::typeOf(Ledger::TypedTx(tx)));
          }
          Ledger::Record record;
          record.type = Ledger::typeOf(Ledger::TypedTx(tx));
          record.data = utl::binaryPack(tx);
          record.signatures = {std::string(64, 's')};
          records.push_back(std::move(record));
        }(),
        ...);
  }(std::make_index_sequence<std::variant_size_v<Ledger::TypedTx>>{});
  return records;
}

Ledger::ChainNode blockOf(std::vector<Ledger::Record> records) {
  Ledger::ChainNode node;
  node.block.index = 42;
  node.block.timestamp = 1766400000;
  node.block.previousHash = std::string(32, 'p');
  node.block.slot = 420;
  node.block.slotLeader = 7;
  node.block.epoch = 3;
  node.block.txIndex = 1000;
  node.block.txRoot = std::string(32, 't');
  node.block.stateRoot = std::string(32, 'r');
  node.block.stakeSnapshotHash = std::string(32, 'k');
  node.block.epochSeed = std::string(32, 'e');
  node.block.finalAt = 40;
  node.block.records = std::move(records);
  node.block.committee = {{7, 500}, {9, 300}};
  node.block.producerSignatures = {std::string(64, 'g')};
  node.hash = std::string(32, 'h');
  return node;
}

TEST(FuzzSeeds, Record) {
  for (const auto& record : recordOfEachType()) {
    ASSERT_TRUE(record.decode()) << record.type;
    pp::ledger::fuzz::seed(kSeeds / "record", "type_" + std::to_string(record.type), utl::binaryPack(record));
  }
}

TEST(FuzzSeeds, Block) {
  pp::ledger::fuzz::seed(kSeeds / "block", "empty", blockOf({}).ltsToString());
  pp::ledger::fuzz::seed(kSeeds / "block", "each_type", blockOf(recordOfEachType()).ltsToString());
}

} // namespace
