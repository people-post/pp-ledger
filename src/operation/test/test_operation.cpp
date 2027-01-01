// Operation files (docs/contracts/OPERATION_FILE.md): built, written and read back, signed apart and
// merged, refused when tampered with, summarized from the record alone.
#include "ledger/operation/Operation.h"

#include "ledger/chain/Types.h"
#include "ledger/ledger/AccountIds.h"
#include "ledger/program/BuiltIn.h"
#include "ledger/program/Challenge.h"
#include "ledger/program/Distribution.h"
#include "ledger/program/Series.h"
#include "ledger/program/Vault.h"
#include "ledger/common/Utilities.h"

#include "crypto/MlDsa.h"

#include <gtest/gtest.h>

#include <algorithm>

#include <map>
#include <set>

using namespace pp;
using namespace pp::ledger;
using namespace pp::ledger::operation;

namespace {

struct Keys {
  std::vector<utl::MlDsaKeyPair> pairs;
  explicit Keys(size_t n) {
    for (size_t i = 0; i < n; ++i) {
      pairs.push_back(utl::mlDsaGenerate().value());
    }
  }
  std::vector<std::string> publicKeys() const {
    std::vector<std::string> out;
    for (const auto& p : pairs) {
      out.push_back(p.publicKey);
    }
    return out;
  }
};

Common common(const Keys& keys, uint32_t minSignatures, std::optional<uint64_t> account) {
  Common c;
  c.networkId = "test-net";
  c.genesisHash = std::string(32, '\x07');
  c.signers.account = account;
  c.signers.minSignatures = minSignatures;
  c.signers.publicKeys = keys.publicKeys();
  c.window = windowFrom(1'800'000'000, 86400);
  c.notes = "monthly treasury top-up";
  c.createdAt = 1'800'000'000;
  return c;
}

TEST(OperationTest, AFileReadsBackAsItWasWritten) {
  Keys keys(3);
  auto op = transfer(common(keys, 2, AccountIds::ID_RESERVE), AccountIds::ID_REGISTRAR, 5'000'000, 10);
  ASSERT_TRUE(op) << op.error().message;
  ASSERT_TRUE(sign(op.value(), keys.pairs[1].privateKey));
  auto back = fromJson(toJson(op.value()));
  ASSERT_TRUE(back) << back.error().message;
  EXPECT_EQ(back.value().kind, Kind::Transfer);
  EXPECT_EQ(back.value().networkId, "test-net");
  EXPECT_EQ(back.value().genesisHash, std::string(32, '\x07'));
  EXPECT_EQ(back.value().record.data, op.value().record.data);
  EXPECT_EQ(back.value().signers, op.value().signers);
  EXPECT_EQ(back.value().signatures, op.value().signatures);
  EXPECT_EQ(back.value().notes, "monthly treasury top-up");
  EXPECT_EQ(check(back.value()).signedBy.size(), 1u);
}

// Signers sign their own copies, in parallel; any copy merges them.
TEST(OperationTest, CopiesSignedApartMergeIntoACompleteOperation) {
  Keys keys(3);
  auto op = mint(common(keys, 2, std::nullopt), 1'000'000, 0);
  ASSERT_TRUE(op) << op.error().message;
  EXPECT_EQ(op.value().kind, Kind::Mint);
  Operation alice = op.value(), carol = op.value();
  ASSERT_TRUE(sign(alice, keys.pairs[0].privateKey));
  ASSERT_TRUE(sign(carol, keys.pairs[2].privateKey));
  EXPECT_FALSE(signedRecord(alice)) << "one of two: not yet";
  auto merged = merge({alice, carol, alice});
  ASSERT_TRUE(merged) << merged.error().message;
  const auto checked = check(merged.value());
  EXPECT_TRUE(checked.complete());
  EXPECT_EQ(checked.signedBy.size(), 2u);
  EXPECT_EQ(merged.value().signatures.size(), 2u) << "a key counted once";
  auto record = signedRecord(merged.value());
  ASSERT_TRUE(record) << record.error().message;
  for (const auto& signature : record.value().signatures) { // as the chain checks them
    bool byASigner = false;
    for (const auto& key : keys.publicKeys()) {
      byASigner = byASigner || utl::mlDsaVerify(key, record.value().signingMessage("test-net"), signature);
    }
    EXPECT_TRUE(byASigner);
  }
}

TEST(OperationTest, OnlyTheSignersSignAndEachOnce) {
  Keys keys(2);
  Keys stranger(1);
  auto op = transfer(common(keys, 2, AccountIds::ID_RESERVE), 1 << 30, 7, 1);
  ASSERT_TRUE(op);
  EXPECT_FALSE(sign(op.value(), stranger.pairs[0].privateKey));
  ASSERT_TRUE(sign(op.value(), keys.pairs[0].privateKey));
  EXPECT_FALSE(sign(op.value(), keys.pairs[0].privateKey)) << "a second signature by one key";
  EXPECT_EQ(op.value().signatures.size(), 1u);
}

// A file changed after signing shows: its signatures no longer hold; a claimed kind must be the
// record's.
TEST(OperationTest, ATamperedFileLosesItsSignatures) {
  Keys keys(1);
  auto op = transfer(common(keys, 1, AccountIds::ID_RESERVE), AccountIds::ID_REGISTRAR, 100, 1);
  ASSERT_TRUE(op);
  ASSERT_TRUE(sign(op.value(), keys.pairs[0].privateKey));
  ASSERT_TRUE(check(op.value()).complete());

  auto changed = transfer(common(keys, 1, AccountIds::ID_RESERVE), AccountIds::ID_REGISTRAR, 100'000, 1);
  ASSERT_TRUE(changed);
  changed.value().signatures = op.value().signatures; // the old signature on a new amount
  const auto checked = check(changed.value());
  EXPECT_FALSE(checked.complete());
  EXPECT_EQ(checked.invalid, 1u);

  std::string json = toJson(op.value());
  json.replace(json.find("\"transfer\""), 10, "\"mint\"");
  EXPECT_FALSE(fromJson(json)) << "the file says mint, the record is a transfer";
}

TEST(OperationTest, OnlyCopiesOfOneOperationMerge) {
  Keys keys(2);
  auto a = transfer(common(keys, 2, AccountIds::ID_RESERVE), AccountIds::ID_REGISTRAR, 100, 1);
  auto b = transfer(common(keys, 2, AccountIds::ID_RESERVE), AccountIds::ID_REGISTRAR, 100, 1);
  ASSERT_TRUE(a && b);
  EXPECT_FALSE(merge({a.value(), b.value()})) << "same terms, another idempotent id: another transaction";

  // Unsigned, but what a signer is shown: a copy that would show something else is refused.
  Operation otherProgram = a.value();
  otherProgram.program = 9;
  auto refused = merge({a.value(), otherProgram});
  ASSERT_FALSE(refused) << "another program";
  EXPECT_NE(refused.error().message.find("Copy 2's program differs"), std::string::npos) << refused.error().message;
  Operation otherConfig = a.value();
  otherConfig.configBefore = "another config";
  refused = merge({a.value(), otherConfig});
  ASSERT_FALSE(refused) << "another configBefore";
  EXPECT_NE(refused.error().message.find("Copy 2's configBefore differs"), std::string::npos)
      << refused.error().message;
  EXPECT_TRUE(merge({otherProgram, otherProgram})) << "the same twice still merges";
}

TEST(OperationTest, SummariesComeFromTheRecord) {
  Keys keys(3);
  auto mintOp = mint(common(keys, 2, std::nullopt), 1'234'567, 0);
  ASSERT_TRUE(mintOp);
  auto s = summarize(mintOp.value());
  ASSERT_TRUE(s) << s.error().message;
  EXPECT_EQ(s.value().title, "Mint new tokens to the reserve");
  bool amount = false;
  for (const auto& [label, value] : s.value().lines) {
    amount = amount || (label == "Amount" && value == "1,234,567");
  }
  EXPECT_TRUE(amount);
  EXPECT_EQ(s.value().validUntil - s.value().validFrom, 86400);

  UserAccount account;
  account.wallet.publicKeys = {keys.pairs[0].publicKey, keys.pairs[1].publicKey};
  account.wallet.minSignatures = 2;
  account.wallet.keyType = 1;
  auto created = newAccount(common(keys, 2, AccountIds::ID_REGISTRAR), (1ULL << 20) + 5, account, 1000, 50);
  ASSERT_TRUE(created);
  auto c = summarize(created.value());
  ASSERT_TRUE(c);
  EXPECT_EQ(c.value().title, "Create an account");
  EXPECT_EQ(c.value().lines.back().first, "Its keys");
  EXPECT_EQ(c.value().lines.back().second.rfind("2 of 2:", 0), 0u);

  RecoveryAnnouncement announcement;
  announcement.networkId = "test-net";
  announcement.adminPublicKeys = keys.publicKeys();
  announcement.adminMinSignatures = 2;
  Ledger::TxRecovery recoveryTx;
  recoveryTx.meta = announcement.ltsToString();
  Ledger::Record record;
  record.type = Ledger::T_RECOVERY;
  record.data = utl::binaryPack(recoveryTx);
  auto recovery = wrap(common(keys, 2, std::nullopt), record);
  ASSERT_TRUE(recovery);
  EXPECT_EQ(recovery.value().kind, Kind::Recovery);
  auto r = summarize(recovery.value());
  ASSERT_TRUE(r) << r.error().message;
  EXPECT_EQ(r.value().title, "Replace the admin keys (recovery)");
  EXPECT_EQ(r.value().lines.back().second.rfind("2 of 3:", 0), 0u);
}

TEST(OperationTest, ABeaconCertificateShowsItsSeedAnchor) {
  Keys keys(2);
  auto show = [&](const std::string& anchor) {
    BeaconCertificate cert;
    cert.networkId = "test-net";
    cert.generation = 2;
    cert.publicKey = keys.pairs[0].publicKey;
    cert.cutoverHeight = BeaconCertificate::kNoCutover;
    cert.seedAnchor = anchor;
    cert.seedAnchorEpoch = 7;
    cert.seedChainLength = anchor.empty() ? 0 : 50;
    Ledger::TxBeaconCert tx;
    tx.meta = cert.ltsToString();
    Ledger::Record record;
    record.type = Ledger::T_BEACON_CERT;
    record.data = utl::binaryPack(tx);
    auto op = wrap(common(keys, 2, AccountIds::ID_GENESIS), record);
    EXPECT_TRUE(op) << op.error().message;
    auto summary = summarize(op.value());
    EXPECT_TRUE(summary);
    return summary.value().lines.back().second;
  };
  const std::string anchor(32, '\x5a');
  EXPECT_EQ(show(anchor), utl::hexEncode(anchor) + ", epoch 7, 50 epochs");
  EXPECT_EQ(show(""), "none");
}

// A block number names a block: it is written plain, as people type it to look the block up.
TEST(OperationTest, ACutoverNamesItsBlockPlain) {
  Keys keys(2);
  BeaconCertificate cert;
  cert.networkId = "test-net";
  cert.generation = 2;
  cert.publicKey = keys.pairs[0].publicKey;
  cert.cutoverHeight = 1'234'567;
  Ledger::TxBeaconCert tx;
  tx.meta = cert.ltsToString();
  Ledger::Record record;
  record.type = Ledger::T_BEACON_CERT;
  record.data = utl::binaryPack(tx);
  auto op = wrap(common(keys, 2, AccountIds::ID_GENESIS), record);
  ASSERT_TRUE(op) << op.error().message;
  auto summary = summarize(op.value());
  ASSERT_TRUE(summary) << summary.error().message;
  bool cutover = false;
  for (const auto& [label, value] : summary.value().lines) {
    cutover = cutover || (label == "Cutover" && value == "block 1234567 (blocks after it are dropped)");
  }
  EXPECT_TRUE(cutover);
  EXPECT_NE(summary.value().headline.find(", dropping the blocks after 1234567"), std::string::npos)
      << summary.value().headline;
}

TEST(OperationTest, TheSignersAreTheAccountTheChainChecks) {
  Keys keys(2);
  auto op = transfer(common(keys, 1, AccountIds::ID_RESERVE), AccountIds::ID_REGISTRAR, 1, 0);
  ASSERT_TRUE(op);
  EXPECT_EQ(signerAccountOf(op.value().record), AccountIds::ID_RESERVE);

  // A file naming other signers than the payer is refused: their signatures could never count.
  Operation other = op.value();
  other.signers.account = AccountIds::ID_REGISTRAR;
  EXPECT_FALSE(fromJson(toJson(other)));

  // A record from elsewhere wraps only with its own signers: a transfer's payer, a recovery's key set.
  EXPECT_FALSE(wrap(common(keys, 1, AccountIds::ID_FEE), op.value().record));
  EXPECT_TRUE(wrap(common(keys, 1, AccountIds::ID_RESERVE), op.value().record));
  Ledger::TxRecovery recovery;
  Ledger::Record record;
  record.type = Ledger::T_RECOVERY;
  record.data = utl::binaryPack(recovery);
  EXPECT_FALSE(wrap(common(keys, 1, AccountIds::ID_GENESIS), record));
}

/** Block 0 by hand (the beacon builds it with chain_genesis::records): genesis meta, two accounts. */
std::vector<Ledger::Record> genesisRecords(const Keys& admins) {
  GenesisAccountMeta meta;
  meta.config.networkId = "test-net";
  meta.config.genesisTime = 1'800'000'000;
  // One program's own parameters, and bytes for a program this build doesn't know.
  meta.config.programs.params = {{program::BuiltIn::SERIES, program::series::Params{}.encode()},
                                 {program::BuiltIn::SERIES + 100, "abc"}};
  meta.genesis.wallet.publicKeys = admins.publicKeys();
  meta.genesis.wallet.minSignatures = 2;
  Ledger::TxGenesis genesisTx;
  genesisTx.meta = meta.ltsToString();
  std::vector<Ledger::Record> records(1);
  records[0].type = Ledger::T_GENESIS;
  records[0].data = utl::binaryPack(genesisTx);
  for (uint64_t id : {AccountIds::ID_FEE, AccountIds::ID_RESERVE}) {
    UserAccount account;
    account.wallet.publicKeys = {admins.pairs[0].publicKey};
    account.wallet.minSignatures = 1;
    Ledger::TxNewUser tx;
    tx.fromWalletId = AccountIds::ID_GENESIS;
    tx.toWalletId = id;
    tx.amount = id == AccountIds::ID_RESERVE ? 1'000'000 : 0;
    tx.meta = account.ltsToString();
    Ledger::Record record;
    record.type = Ledger::T_NEW_USER;
    record.data = utl::binaryPack(tx);
    records.push_back(record);
  }
  return records;
}

TEST(OperationTest, AGenesisIsSignedRecordByRecordAndMerged) {
  Keys admins(3);
  auto op = genesis(genesisRecords(admins), "launch", 1'800'000'000);
  ASSERT_TRUE(op) << op.error().message;
  EXPECT_EQ(op.value().kind, Kind::Genesis);
  EXPECT_EQ(op.value().networkId, "test-net");
  EXPECT_EQ(op.value().signers.account, AccountIds::ID_GENESIS);
  EXPECT_EQ(op.value().signers.minSignatures, 2u);
  ASSERT_EQ(op.value().moreRecords.size(), 2u);

  // Two admins sign their own copies: each copy carries a signature of every record.
  auto a = fromJson(toJson(op.value())).value();
  auto b = fromJson(toJson(op.value())).value();
  ASSERT_TRUE(sign(a, admins.pairs[0].privateKey));
  ASSERT_TRUE(sign(b, admins.pairs[2].privateKey));
  EXPECT_EQ(a.moreRecords[1].signatures.size(), 1u);
  EXPECT_FALSE(signedRecords(a));
  auto merged = merge({fromJson(toJson(a)).value(), fromJson(toJson(b)).value()});
  ASSERT_TRUE(merged) << merged.error().message;
  EXPECT_TRUE(check(merged.value()).complete());
  auto records = signedRecords(merged.value());
  ASSERT_TRUE(records) << records.error().message;
  ASSERT_EQ(records.value().size(), 3u);
  for (const auto& record : records.value()) {
    EXPECT_EQ(record.signatures.size(), 2u);
  }

  // A key that has signed some records only has not signed the operation.
  Operation partial = a;
  partial.moreRecords[1].signatures.clear();
  EXPECT_TRUE(check(partial).signedBy.empty());
  // A changed account record breaks its signatures, and copies with it no longer merge.
  Operation tampered = merged.value();
  auto tx = utl::binaryUnpack<Ledger::TxNewUser>(tampered.moreRecords[1].data).value();
  tx.amount += 1;
  tampered.moreRecords[1].data = utl::binaryPack(tx);
  auto reread = fromJson(toJson(tampered));
  ASSERT_TRUE(reread);
  EXPECT_FALSE(check(reread.value()).complete());
  EXPECT_FALSE(merge({merged.value(), reread.value()}));

  auto s = summarize(merged.value());
  ASSERT_TRUE(s) << s.error().message;
  EXPECT_EQ(s.value().title, "Start the chain (genesis)");
  bool reserve = false;
  bool kept = false;
  bool unknown = false;
  for (const auto& [label, value] : s.value().lines) {
    reserve = reserve || (label == "Reserve" && value.rfind("1,000,000; keys 1 of 1:", 0) == 0);
    kept = kept || (label == "Commitments a series keeps, most" && value == "30");
    unknown = unknown || (label == "Params, program " + std::to_string(program::BuiltIn::SERIES + 100) &&
                          value.rfind("3 bytes, sha256 ", 0) == 0);
  }
  EXPECT_TRUE(reserve);
  EXPECT_TRUE(kept) << "a program describes its own parameters";
  EXPECT_TRUE(unknown) << "bytes no program here reads show as their size and hash";
}

TEST(OperationTest, MoreRecordsAreAGenesissAccountsOrABatchsTransfers) {
  Keys keys(2);
  auto op = transfer(common(keys, 1, AccountIds::ID_RESERVE), AccountIds::ID_REGISTRAR, 1, 0);
  ASSERT_TRUE(op);
  Operation withMore = op.value();
  withMore.moreRecords.push_back(genesisRecords(Keys(3))[1]);
  EXPECT_FALSE(fromJson(toJson(withMore)));
  // A batch's more records are transfers from its account, each once.
  auto other = transfer(common(keys, 1, AccountIds::ID_REGISTRAR), AccountIds::ID_RESERVE, 1, 0);
  ASSERT_TRUE(other);
  Operation fromAnother = op.value();
  fromAnother.moreRecords.push_back(other.value().record);
  EXPECT_FALSE(fromJson(toJson(fromAnother)));
  Operation twice = op.value();
  twice.moreRecords.push_back(op.value().record);
  EXPECT_FALSE(fromJson(toJson(twice)));
  auto mint = pp::ledger::operation::mint(common(keys, 1, AccountIds::ID_GENESIS), 5, 0);
  ASSERT_TRUE(mint);
  Operation mints = mint.value();
  auto again = pp::ledger::operation::mint(common(keys, 1, AccountIds::ID_GENESIS), 5, 0);
  mints.moreRecords.push_back(again.value().record);
  EXPECT_FALSE(fromJson(toJson(mints))); // a mint is not batched
  // Nor does a genesis carry anything but accounts the genesis account creates.
  Keys admins(3);
  auto records = genesisRecords(admins);
  records.push_back(op.value().record);
  EXPECT_FALSE(genesis(records, "", 0));
}

TEST(OperationTest, ABatchIsSignedOnceAndSubmittedTransferByTransfer) {
  Keys keys(3);
  const std::vector<Payment> payments = {{AccountIds::ID_FIRST_USER + 1, 700, 0},
                                         {AccountIds::ID_FIRST_ISSUED + 9, 300, 0},
                                         {AccountIds::ID_FIRST_USER + 2, 50, AccountIds::ID_FIRST_ISSUED + 5}};
  auto op = transfers(common(keys, 2, AccountIds::ID_FEE), payments, 2, "round 3");
  ASSERT_TRUE(op) << op.error().message;
  EXPECT_EQ(op.value().kind, Kind::Batch);
  ASSERT_EQ(op.value().moreRecords.size(), 2u);
  // Each its own transaction: distinct idempotency ids, one window, the same metadata.
  std::set<uint64_t> ids;
  for (const auto* record : {&op.value().record, &op.value().moreRecords[0], &op.value().moreRecords[1]}) {
    auto tx = utl::binaryUnpack<Ledger::TxDefault>(record->data);
    ASSERT_TRUE(tx);
    EXPECT_EQ(tx.value().fromWalletId, AccountIds::ID_FEE);
    EXPECT_EQ(tx.value().fee, 2u);
    EXPECT_EQ(tx.value().meta, "round 3");
    ids.insert(tx.value().idempotentId);
  }
  EXPECT_EQ(ids.size(), 3u);

  // Signed apart, merged: complete once two holders signed every transfer.
  Operation a = op.value();
  Operation b = op.value();
  ASSERT_TRUE(sign(a, keys.pairs[0].privateKey));
  ASSERT_TRUE(sign(b, keys.pairs[2].privateKey));
  EXPECT_FALSE(signedRecords(a));
  auto merged = merge({fromJson(toJson(a)).value(), fromJson(toJson(b)).value()});
  ASSERT_TRUE(merged) << merged.error().message;
  EXPECT_EQ(merged.value().kind, Kind::Batch);
  auto records = signedRecords(merged.value());
  ASSERT_TRUE(records) << records.error().message;
  ASSERT_EQ(records.value().size(), 3u);
  for (const auto& record : records.value()) {
    EXPECT_EQ(record.signatures.size(), 2u);
  }

  auto summary = summarize(merged.value());
  ASSERT_TRUE(summary) << summary.error().message;
  EXPECT_EQ(summary.value().title, "3 transfers from Fee");
  bool total = false;
  bool fees = false;
  for (const auto& [label, value] : summary.value().lines) {
    total = total || (label == "Total" && value == "1,000");
    fees = fees || (label == "Fees, all" && value == "6");
  }
  EXPECT_TRUE(total);
  EXPECT_TRUE(fees);

  EXPECT_FALSE(transfers(common(keys, 2, AccountIds::ID_FEE), {payments[0]}, 2)); // one is a transfer
  EXPECT_FALSE(transfers(common(keys, 2, AccountIds::ID_FEE), {payments[0], {AccountIds::ID_FEE, 1, 0}}, 2));
  EXPECT_FALSE(transfers(common(keys, 2, AccountIds::ID_FEE), {payments[0], {7, 0, 0}}, 2));
}

TEST(OperationTest, AnAccountReplacesItsKeysSignedByThoseInForce) {
  Keys inForce(2);
  Keys next(3);
  const uint64_t issuer = AccountIds::ID_FIRST_ISSUED + 9;
  UserAccount current;
  current.wallet.publicKeys = inForce.publicKeys();
  current.wallet.minSignatures = 2;
  current.wallet.mBalances[AccountIds::ID_GENESIS] = 500;
  current.wallet.mBalances[issuer] = -1000; // its own token, issued
  current.meta = "attachment";

  EXPECT_FALSE(replaceKeys(common(inForce, 2, issuer), current, next.publicKeys(), 4, 10));  // more than the keys
  EXPECT_FALSE(replaceKeys(common(inForce, 2, issuer), current, next.publicKeys(), 2, 501)); // cannot pay
  auto update = replaceKeys(common(inForce, 2, issuer), current, next.publicKeys(), 2, 10);
  ASSERT_TRUE(update) << update.error().message;
  EXPECT_EQ(update.value().kind, Kind::AccountUpdate);
  EXPECT_EQ(signerAccountOf(update.value().record), issuer);
  EXPECT_EQ(update.value().signers.publicKeys, inForce.publicKeys()); // the keys in force sign

  // It carries the account as it will be: new keys, the fee out of the native balance, the rest kept.
  auto tx = utl::binaryUnpack<Ledger::TxUserUpdate>(update.value().record.data).value();
  UserAccount carried;
  ASSERT_TRUE(carried.ltsFromString(tx.meta));
  EXPECT_EQ(carried.wallet.publicKeys, next.publicKeys());
  EXPECT_EQ(carried.wallet.mBalances.at(AccountIds::ID_GENESIS), 490);
  EXPECT_EQ(carried.wallet.mBalances.at(issuer), -1000);
  EXPECT_EQ(carried.meta, "attachment");

  auto s = summarize(update.value());
  ASSERT_TRUE(s) << s.error().message;
  EXPECT_EQ(s.value().title, "Update an account: its keys, its recovery");
  auto back = fromJson(toJson(update.value()));
  ASSERT_TRUE(back) << back.error().message;
  EXPECT_EQ(back.value().kind, Kind::AccountUpdate);
  Operation otherSigners = update.value();
  otherSigners.signers.account = AccountIds::ID_RESERVE;
  EXPECT_FALSE(fromJson(toJson(otherSigners))); // the updated account signs, no other
}

TEST(OperationTest, AnAccountNamesItsFirstRecoverySetThenTheSetActs) {
  Keys owner(1);
  Keys guardians(3);
  Keys next(1);
  const uint64_t account = AccountIds::ID_FIRST_USER + 4;
  UserAccount current;
  current.wallet.publicKeys = owner.publicKeys();
  current.wallet.minSignatures = 1;
  current.wallet.mBalances[AccountIds::ID_GENESIS] = 500;

  // The account's keys name the first set: the set, how many act, the delay; its keys and the rest kept.
  EXPECT_FALSE(setRecovery(common(owner, 1, account), current, guardians.publicKeys(), 4, 3600, 10)); // 4 of 3
  EXPECT_FALSE(setRecovery(common(owner, 1, account), current, guardians.publicKeys(), 2, 0, 10));    // no delay
  auto set = setRecovery(common(owner, 1, account), current, guardians.publicKeys(), 2, 86400, 10);
  ASSERT_TRUE(set) << set.error().message;
  EXPECT_EQ(set.value().kind, Kind::AccountUpdate);
  UserAccount carried;
  ASSERT_TRUE(carried.ltsFromString(utl::binaryUnpack<Ledger::TxUserUpdate>(set.value().record.data).value().meta));
  EXPECT_EQ(carried.wallet.publicKeys, owner.publicKeys());
  EXPECT_EQ(carried.wallet.recovery.publicKeys, guardians.publicKeys());
  EXPECT_EQ(carried.wallet.recovery.minSignatures, 2);
  EXPECT_EQ(carried.wallet.recovery.delaySeconds, 86400u);
  EXPECT_EQ(carried.wallet.mBalances.at(AccountIds::ID_GENESIS), 490);
  // Once it has a set, its keys do not change it.
  EXPECT_FALSE(setRecovery(common(owner, 1, account), carried, next.publicKeys(), 1, 86400, 10));

  // The set acts for the account: announce, withdraw, change itself — never named by another account.
  EXPECT_FALSE(announceRecovery(common(guardians, 2, AccountIds::ID_FIRST_USER), account, next.publicKeys(), 1, 10));
  EXPECT_FALSE(announceRecovery(common(guardians, 2, account), account, next.publicKeys(), 2, 10)); // 2 of 1
  auto announce = announceRecovery(common(guardians, 2, account), account, next.publicKeys(), 1, 10);
  ASSERT_TRUE(announce) << announce.error().message;
  EXPECT_EQ(announce.value().kind, Kind::AccountRecovery);
  EXPECT_EQ(signerAccountOf(announce.value().record), account);
  auto s = summarize(announce.value());
  ASSERT_TRUE(s) << s.error().message;
  EXPECT_EQ(s.value().title, "Recover an account: new keys, the account frozen until then");
  auto back = fromJson(toJson(announce.value()));
  ASSERT_TRUE(back) << back.error().message;
  EXPECT_EQ(back.value().kind, Kind::AccountRecovery);

  auto withdraw = withdrawRecovery(common(guardians, 2, account), account, 10);
  ASSERT_TRUE(withdraw) << withdraw.error().message;
  EXPECT_EQ(summarize(withdraw.value()).value().title, "Withdraw an account's recovery");
  auto change = changeRecovery(common(guardians, 2, account), account, next.publicKeys(), 1, 3600, 10);
  ASSERT_TRUE(change) << change.error().message;
  EXPECT_EQ(summarize(change.value()).value().title, "Change an account's recovery set");
  EXPECT_TRUE(changeRecovery(common(guardians, 2, account), account, {}, 0, 0, 10)); // removed
  EXPECT_FALSE(changeRecovery(common(guardians, 2, account), account, next.publicKeys(), 1, 0, 10));

  // Announced (as the chain holds it): the account is frozen — its keys make no update.
  carried.wallet.recovery.pending = true;
  carried.wallet.recovery.nextPublicKeys = next.publicKeys();
  carried.wallet.recovery.nextMinSignatures = 1;
  carried.wallet.recovery.applyEpoch = 9;
  EXPECT_FALSE(replaceKeys(common(owner, 1, account), carried, next.publicKeys(), 1, 10));
}

TEST(OperationTest, TheRegistrarGivesAnIssuedAccountItsDomain) {
  Keys registrar(2);
  const uint64_t issuer = AccountIds::ID_FIRST_ISSUED + 12;
  EXPECT_FALSE(assignDomain(common(registrar, 2, AccountIds::ID_RESERVE), issuer, "ACME", 10)) << "the registrar signs";
  EXPECT_FALSE(assignDomain(common(registrar, 2, AccountIds::ID_REGISTRAR), AccountIds::ID_FIRST_USER, "ACME", 10));
  EXPECT_FALSE(assignDomain(common(registrar, 2, AccountIds::ID_REGISTRAR), issuer, "ABC", 10));
  EXPECT_FALSE(assignDomain(common(registrar, 2, AccountIds::ID_REGISTRAR), issuer, "acme", 10));
  auto op = assignDomain(common(registrar, 2, AccountIds::ID_REGISTRAR), issuer, "ACME", 10);
  ASSERT_TRUE(op) << op.error().message;
  EXPECT_EQ(op.value().kind, Kind::DomainAssign);
  EXPECT_EQ(signerAccountOf(op.value().record), AccountIds::ID_REGISTRAR);
  auto s = summarize(op.value());
  ASSERT_TRUE(s) << s.error().message;
  EXPECT_EQ(s.value().title, "Give an account its domain");
  auto back = fromJson(toJson(op.value()));
  ASSERT_TRUE(back) << back.error().message;
  EXPECT_EQ(back.value().kind, Kind::DomainAssign);
}

// A miner account's keys certify its producer key (or clear it), as any record of its own.
TEST(OperationTest, AMinersKeysCertifyItsProducerKey) {
  Keys owners(3);
  const uint64_t miner = AccountIds::ID_FIRST_ISSUED + 7;
  const std::string producerKey = utl::mlDsaGenerate().value().publicKey;
  EXPECT_FALSE(minerProducerKey(common(owners, 2, AccountIds::ID_RESERVE), producerKey, 10)) << "not a system account";
  EXPECT_FALSE(minerProducerKey(common(owners, 2, miner), "not a key", 10));
  auto op = minerProducerKey(common(owners, 2, miner), producerKey, 10);
  ASSERT_TRUE(op) << op.error().message;
  EXPECT_EQ(op.value().kind, Kind::MinerProducerKey);
  EXPECT_EQ(op.value().record.type, Ledger::T_MINER_PRODUCER_KEY);
  EXPECT_EQ(signerAccountOf(op.value().record), miner);
  auto s = summarize(op.value());
  ASSERT_TRUE(s) << s.error().message;
  EXPECT_EQ(s.value().title, "Certify a miner's producer key");
  auto back = fromJson(toJson(op.value()));
  ASSERT_TRUE(back) << back.error().message;
  EXPECT_EQ(back.value().kind, Kind::MinerProducerKey);

  auto cleared = minerProducerKey(common(owners, 2, miner), "", 10);
  ASSERT_TRUE(cleared) << cleared.error().message;
  EXPECT_EQ(summarize(cleared.value()).value().title, "Clear a miner's producer key");
}

TEST(OperationTest, AmountsAreGroupedByThousands) {
  EXPECT_EQ(groupDigits(0), "0");
  EXPECT_EQ(groupDigits(999), "999");
  EXPECT_EQ(groupDigits(1000), "1,000");
  EXPECT_EQ(groupDigits(1073741824), "1,073,741,824");
}

// Every amount a summary writes is the caller's text, with the token it is in; none is left in base units.
struct Amount {
  uint64_t value;
  uint64_t token;
};

std::string marker(uint64_t value, uint64_t token) {
  return "<" + std::to_string(value) + "/" + std::to_string(token) + ">";
}

std::string allText(const Summary& s) {
  std::string text = s.title + "\n" + s.headline + "\n";
  for (const auto& [label, value] : s.lines) {
    text += label + ": " + value + "\n";
  }
  return text;
}

/** Each of `amounts` (distinct values, each at least 1,000) went through the marker with its token, and only there. */
void expectAmountsThroughTheCaller(const pp::Roe<Operation>& made, const std::vector<Amount>& amounts,
                                   const std::string& what) {
  ASSERT_TRUE(made) << what << " is not made: " << made.error().message;
  auto shown = summarize(made.value(), std::nullopt, marker);
  ASSERT_TRUE(shown) << what << ": " << shown.error().message;
  const std::string text = allText(shown.value());
  std::string outside = text; // the text with every marker taken out
  for (size_t at = outside.find('<'); at != std::string::npos; at = outside.find('<', at)) {
    const size_t end = outside.find('>', at);
    if (end == std::string::npos) {
      break;
    }
    outside.erase(at, end - at + 1);
  }
  for (const auto& [value, token] : amounts) {
    EXPECT_NE(text.find(marker(value, token)), std::string::npos)
        << what << ": " << value << " of token " << token << " is not the caller's text\n"
        << text;
    EXPECT_EQ(outside.find(groupDigits(value)), std::string::npos) << what << ": " << value << " in base units\n"
                                                                   << text;
    EXPECT_EQ(outside.find(std::to_string(value)), std::string::npos) << what << ": " << value << " as digits\n"
                                                                      << text;
  }
}

TEST(OperationTest, EveryAmountASummaryWritesIsTheCallersText) {
  Keys keys(3);
  const uint64_t alice = AccountIds::ID_FIRST_USER + 5;
  const auto from = [&keys](std::optional<uint64_t> account) { return common(keys, 2, account); };

  expectAmountsThroughTheCaller(transfer(from(alice), alice + 1, 7'000'101, 7'000'102, 5),
                                {{7'000'101, 5}, {7'000'102, 0}}, "a transfer of a token");
  expectAmountsThroughTheCaller(transfer(from(alice), alice + 1, 7'000'111, 7'000'112),
                                {{7'000'111, 0}, {7'000'112, 0}}, "a transfer");
  // A batch: each payment, the total per token, the fees together.
  expectAmountsThroughTheCaller(
      transfers(from(alice), {{alice + 1, 7'000'201, 0}, {alice + 2, 7'000'202, 5}, {alice + 3, 7'000'203, 5}}, 1'000),
      {{7'000'201, 0}, {7'000'202, 5}, {7'000'203, 5}, {7'000'202 + 7'000'203, 5}, {3'000, 0}}, "a batch");
  expectAmountsThroughTheCaller(mint(from(std::nullopt), 7'000'301, 7'000'302), {{7'000'301, 0}, {7'000'302, 0}},
                                "a mint");
  // A mint-shaped record naming a token is shown with that token, as the record says.
  auto minted = mint(from(std::nullopt), 7'000'311, 7'000'312);
  ASSERT_TRUE(minted);
  auto mintTx = utl::binaryUnpack<Ledger::TxDefault>(minted.value().record.data).value();
  mintTx.tokenId = 5;
  minted.value().record.data = utl::binaryPack(mintTx);
  expectAmountsThroughTheCaller(minted, {{7'000'311, 5}, {7'000'312, 0}}, "a mint naming a token");

  UserAccount account;
  account.wallet.publicKeys = {keys.pairs[0].publicKey, keys.pairs[1].publicKey};
  account.wallet.minSignatures = 2;
  account.wallet.keyType = 1;
  account.wallet.mBalances[AccountIds::ID_GENESIS] = 8'000'000; // it pays the update's fee
  expectAmountsThroughTheCaller(
      newAccount(from(AccountIds::ID_REGISTRAR), (1ULL << 20) + 5, account, 7'000'401, 7'000'402),
      {{7'000'401, 0}, {7'000'402, 0}}, "a new account");
  expectAmountsThroughTheCaller(replaceKeys(from(alice), account, {keys.pairs[2].publicKey}, 1, 7'000'501),
                                {{7'000'501, 0}}, "an account update");
  expectAmountsThroughTheCaller(
      assignDomain(from(AccountIds::ID_REGISTRAR), AccountIds::ID_FIRST_ISSUED + 12, "ACME", 7'000'601),
      {{7'000'601, 0}}, "a domain");
  expectAmountsThroughTheCaller(minerProducerKey(from(alice), keys.pairs[2].publicKey, 7'000'701), {{7'000'701, 0}},
                                "a producer key");
  expectAmountsThroughTheCaller(announceRecovery(from(alice), alice, {keys.pairs[2].publicKey}, 1, 7'000'801),
                                {{7'000'801, 0}}, "an account recovery");

  program::series::Terms terms;
  terms.owner = alice;
  terms.periodSlots = 10;
  terms.kept = 3;
  terms.domain = "example:balance";
  ProgramAccountSpec spec;
  spec.id = alice + 1;
  spec.program = program::BuiltIn::SERIES;
  spec.terms = terms.encode();
  spec.capacity = terms.capacityNeeded();
  spec.amounts = token_amounts::nativeOnly(7'000'902);
  spec.held = token_amounts::nativeOnly(7'000'901); // of what it is funded with
  expectAmountsThroughTheCaller(programCreate(from(alice), spec, 7'000'903),
                                {{7'000'902, 0}, {7'000'901, 0}, {7'000'903, 0}}, "a program account made");
  expectAmountsThroughTheCaller(programCall(from(alice), alice + 1, program::BuiltIn::SERIES, 1, "",
                                            token_amounts::nativeOnly(7'001'001), {}, 7'001'002),
                                {{7'001'001, 0}, {7'001'002, 0}}, "a program call");
  // A program's own lines too: a distribution's terms carry its total and its pot.
  program::distribution::Terms pot;
  pot.root = std::string(32, '\x11');
  pot.total = 7'001'011;
  pot.depth = 2;
  pot.pot = 7'001'012;
  ProgramAccountSpec potSpec;
  potSpec.id = alice + 2;
  potSpec.program = program::BuiltIn::DISTRIBUTION;
  potSpec.terms = pot.encode();
  potSpec.capacity = pot.capacityNeeded();
  potSpec.amounts = token_amounts::nativeOnly(7'001'014);
  potSpec.held = token_amounts::nativeOnly(7'001'013);
  expectAmountsThroughTheCaller(programCreate(from(alice), potSpec, 7'001'015),
                                {{7'001'011, 0}, {7'001'012, 0}, {7'001'013, 0}, {7'001'014, 0}, {7'001'015, 0}},
                                "a distribution account made, its terms");

  // A config: its amount settings, each fee coefficient, each method's cost; against a config before it too.
  GenesisAccountMeta next;
  next.config.networkId = "test-net";
  next.config.maxIssuancePerEpoch = 7'001'101;
  next.config.newAccountFee = 7'001'102;
  next.config.minerMinStake = 7'001'103;
  next.config.minerRegistrationFee = 7'001'104;
  next.config.minFeeCoefficients = {4'321, 5'432};
  next.config.programs.enabled = {program::BuiltIn::SERIES};
  next.config.programs.costs = {{program::BuiltIn::SERIES, 1, 7'001'105}};
  const std::vector<Amount> willAmounts = {{7'001'101, 0}, {7'001'102, 0}, {7'001'103, 0}, {7'001'104, 0},
                                           {4'321, 0},     {5'432, 0},     {7'001'105, 0}};
  expectAmountsThroughTheCaller(configUpdate(from(AccountIds::ID_GENESIS), next), willAmounts, "a config update");
  BlockChainConfig before = next.config;
  before.newAccountFee = 7'001'201;
  before.minerMinStake = 7'001'202;
  before.minFeeCoefficients = {6'543, 5'432};
  auto against = willAmounts;
  against.insert(against.end(), {{7'001'201, 0}, {7'001'202, 0}, {6'543, 0}});
  expectAmountsThroughTheCaller(configUpdate(from(AccountIds::ID_GENESIS), next, before), against,
                                "a config update against the config before it");

  // A genesis: its config's amounts and each account's funding.
  auto records = genesisRecords(keys);
  auto meta = GenesisAccountMeta{};
  ASSERT_TRUE(meta.ltsFromString(utl::binaryUnpack<Ledger::TxGenesis>(records[0].data).value().meta));
  meta.config.newAccountFee = 7'001'301;
  meta.config.minerRegistrationFee = 7'001'302;
  Ledger::TxGenesis genesisTx;
  genesisTx.meta = meta.ltsToString();
  records[0].data = utl::binaryPack(genesisTx);
  auto reserve = utl::binaryUnpack<Ledger::TxNewUser>(records[2].data).value();
  reserve.amount = 7'001'303;
  records[2].data = utl::binaryPack(reserve);
  expectAmountsThroughTheCaller(genesis(records, "launch", 1'800'000'000),
                                {{7'001'301, 0}, {7'001'302, 0}, {7'001'303, 0}}, "a genesis");
}

// Without the caller's text, an amount reads in base units, with its token when it is not the native one.
TEST(OperationTest, WithoutTheCallersTextAnAmountIsInBaseUnits) {
  EXPECT_EQ(baseUnitsText(1'234'567, 0), "1,234,567");
  EXPECT_EQ(baseUnitsText(1'000, 5), "1,000 of token 5");
  Keys keys(2);
  auto sent = transfer(common(keys, 2, AccountIds::ID_FIRST_USER), AccountIds::ID_FIRST_USER + 1, 2'500, 1, 5);
  ASSERT_TRUE(sent);
  auto shown = summarize(sent.value());
  ASSERT_TRUE(shown);
  EXPECT_EQ(shown.value().headline.rfind("Send 2,500 of token 5 from ", 0), 0u) << shown.value().headline;
}

// pp-specs vectors/card_vectors.json, fingerprints.keys: operator-1 and operator-2.
TEST(OperationTest, AFingerprintIsTheCardFingerprint) {
  const auto key = [](uint8_t seedByte) {
    const auto pair =
        pp::crypto::MlDsa::GenerateKeyPairFromSeed(pp::crypto::ByteVector(pp::crypto::kMlDsa65SeedBytes, seedByte));
    EXPECT_TRUE(pair);
    return std::string(pair.value().public_key.begin(), pair.value().public_key.end());
  };
  EXPECT_EQ(fingerprint(key(0x01)), "8c1b-ed17-c668-92a4");
  EXPECT_EQ(fingerprint(key(0x02)), "12c5-1e48-3c05-ca0b");
}

// Program records (projects/programs): made, shown through the program's own description, read back.
TEST(OperationTest, ProgramRecordsShowWhatTheyDoThroughTheirProgram) {
  Keys keys(2);
  const uint64_t alice = AccountIds::ID_FIRST_USER + 5;
  program::series::Terms terms;
  terms.owner = alice;
  terms.periodSlots = 10;
  terms.kept = 3;
  terms.domain = "example:balance";
  ProgramAccountSpec spec;
  spec.id = alice + 1;
  spec.program = program::BuiltIn::SERIES;
  spec.terms = terms.encode();
  spec.capacity = terms.capacityNeeded();
  spec.amounts = token_amounts::nativeOnly(500);
  auto made = programCreate(common(keys, 2, alice), spec, 3);
  ASSERT_TRUE(made) << made.error().message;
  EXPECT_EQ(made.value().kind, Kind::ProgramCreate);
  auto shown = summarize(made.value());
  ASSERT_TRUE(shown) << shown.error().message;
  EXPECT_EQ(shown.value().title, "Make a series account");
  bool domain = false;
  for (const auto& [label, value] : shown.value().lines) {
    domain = domain || (label == "Terms: Domain" && value == "example:balance");
  }
  EXPECT_TRUE(domain) << "the series shows its own terms";
  spec.held = token_amounts::nativeOnly(501);
  EXPECT_FALSE(programCreate(common(keys, 2, alice), spec, 3)) << "holds more than it is funded with";

  program::series::Commit commit;
  commit.root = std::string(32, 'r');
  commit.total = 1'000;
  commit.lastSequence = 9;
  auto call = programCall(common(keys, 2, alice), spec.id, program::BuiltIn::SERIES, program::series::M_COMMIT,
                          commit.encode(), TokenAmounts{}, {}, 2);
  ASSERT_TRUE(call) << call.error().message;
  auto reread = fromJson(toJson(call.value()));
  ASSERT_TRUE(reread) << reread.error().message;
  EXPECT_EQ(reread.value().program, program::BuiltIn::SERIES) << "the program it names travels in the file";
  auto callShown = summarize(reread.value());
  ASSERT_TRUE(callShown);
  bool method = false;
  for (const auto& [label, value] : callShown.value().lines) {
    method = method ||
             (label == "Method" && value == std::to_string(program::series::M_COMMIT) + " (the file says: commit)");
  }
  EXPECT_TRUE(method) << "shown as the program the file names";
  EXPECT_NE(callShown.value().headline.find(
                ": method " + std::to_string(program::series::M_COMMIT) + " (the file says: " +
                program::Registry::builtIn().find(program::BuiltIn::SERIES)->name() + " commit), paying "),
            std::string::npos)
      << "the signed number first; the name only as the file's reading: " << callShown.value().headline;
  Operation unnamed = call.value();
  unnamed.program = 0;
  callShown = summarize(unnamed);
  ASSERT_TRUE(callShown);
  method = false;
  for (const auto& [label, value] : callShown.value().lines) {
    method = method || (label == "Method" && value == std::to_string(program::series::M_COMMIT));
  }
  EXPECT_TRUE(method) << "with no program named, the method's number";
  EXPECT_NE(callShown.value().headline.find(": method " + std::to_string(program::series::M_COMMIT) + ", paying "),
            std::string::npos)
      << callShown.value().headline;

  Operation transferNamingAProgram = transfer(common(keys, 2, alice), alice + 9, 1, 1).value();
  transferNamingAProgram.program = program::BuiltIn::SERIES;
  EXPECT_FALSE(fromJson(toJson(transferNamingAProgram))) << "only a call names a program";
}

TEST(OperationTest, AConfigUpdateIsTheGenesisAccounts) {
  Keys keys(3);
  GenesisAccountMeta next;
  next.config.networkId = "test-net";
  next.config.programs.enabled = {program::BuiltIn::SERIES};
  auto update = configUpdate(common(keys, 2, AccountIds::ID_GENESIS), next);
  ASSERT_TRUE(update) << update.error().message;
  EXPECT_EQ(update.value().kind, Kind::ConfigUpdate);
  EXPECT_FALSE(configUpdate(common(keys, 2, AccountIds::ID_RESERVE), next)) << "signed by the admin keys";
}

// A config update keeps the network id: not built, and a file that names another is shown refused, first, and is
// neither signed nor sent.
TEST(OperationTest, AConfigUpdateNamingAnotherNetworkIsShownRefusedAndNotSignedOrSent) {
  Keys keys(1);
  GenesisAccountMeta next;
  next.config.networkId = "other-net";
  EXPECT_FALSE(configUpdate(common(keys, 1, AccountIds::ID_GENESIS), next)) << "not built";

  next.config.networkId = "test-net";
  auto update = configUpdate(common(keys, 1, AccountIds::ID_GENESIS), next);
  ASSERT_TRUE(update) << update.error().message;
  EXPECT_TRUE(checkConfigNetwork(update.value()));
  Operation edited = update.value(); // a file edited, or made by another tool
  auto tx = utl::binaryUnpack<Ledger::TxConfig>(edited.record.data);
  ASSERT_TRUE(tx);
  next.config.networkId = "other-net";
  tx.value().meta = next.ltsToString();
  edited.record.data = utl::binaryPack(tx.value());

  auto shown = summarize(edited);
  ASSERT_TRUE(shown) << shown.error().message;
  EXPECT_EQ(shown.value().title.rfind("REFUSED: ", 0), 0u) << shown.value().title;
  ASSERT_FALSE(shown.value().lines.empty());
  EXPECT_EQ(shown.value().lines.front().first, "NOT FOR THIS NETWORK");
  EXPECT_NE(shown.value().lines.front().second.find("other-net"), std::string::npos);

  EXPECT_FALSE(checkConfigNetwork(edited));
  EXPECT_FALSE(sign(edited, keys.pairs[0].privateKey)) << "not signed";
  ASSERT_TRUE(sign(update.value(), keys.pairs[0].privateKey));
  auto byHand = utl::mlDsaSign(keys.pairs[0].privateKey, edited.record.signingMessage(edited.networkId));
  ASSERT_TRUE(byHand);
  edited.signatures.push_back(byHand.value()); // a quorum's signature, however it came
  EXPECT_TRUE(check(edited).complete());
  EXPECT_FALSE(signedRecords(edited)) << "not sent";
  EXPECT_TRUE(signedRecords(update.value()));
  EXPECT_EQ(summarize(update.value()).value().title.rfind("REFUSED", 0), std::string::npos);
}

/** The value of the line labelled `label`; empty when there is none. */
std::string lineOf(const Summary& summary, const std::string& label) {
  for (const auto& [l, value] : summary.lines) {
    if (l == label) {
      return value;
    }
  }
  return {};
}

// What changed in a config is decided in base units: a caller's text that reads the same for two values hides no
// change, and a changed setting is never folded as detail.
TEST(OperationTest, AChangedSettingShowsWhateverTheCallersTextIs) {
  Keys keys(3);
  GenesisAccountMeta next;
  next.config.networkId = "test-net";
  next.config.newAccountFee = 2'000;
  next.config.minFeeCoefficients = {65'535, 1'000};
  ConfigBaseline inForce;
  inForce.meta = next;
  inForce.meta.config.newAccountFee = 1'000;
  inForce.full = true;
  inForce.whose = "a node of yours";
  auto update = configUpdate(common(keys, 2, AccountIds::ID_GENESIS), next);
  ASSERT_TRUE(update);
  auto shown = summarize(update.value(), inForce, [](uint64_t, uint64_t) { return std::string("some"); });
  ASSERT_TRUE(shown) << shown.error().message;
  EXPECT_EQ(lineOf(shown.value(), "New account fee"), "some → some  [changed]");
  EXPECT_EQ(lineOf(shown.value(), "Settings changed"), "1");
  const auto& lines = shown.value().lines;
  bool coefficientsDetail = false;
  for (size_t i : shown.value().detail) {
    EXPECT_NE(lines[i].first, "New account fee") << "a changed setting is never detail";
    coefficientsDetail = coefficientsDetail || lines[i].first == "Fee coefficients";
  }
  EXPECT_TRUE(coefficientsDetail) << "unchanged against the chain: detail";
  // The coefficients are told apart by a separator no amount's text holds.
  auto plain = summarize(update.value());
  ASSERT_TRUE(plain);
  EXPECT_EQ(lineOf(plain.value(), "Fee coefficients"), "65,535; 1,000");
}

// The config an update replaces rides unsigned beside it: every signed setting is listed, each changed one old → new,
// and whose baseline it is said.
TEST(OperationTest, AConfigUpdateShowsEverySettingAndWhatChangesAgainstTheConfigItReplaces) {
  Keys keys(3);
  GenesisAccountMeta next;
  next.config.networkId = "test-net";
  next.config.heartbeatSlots = 43;
  BlockChainConfig before = next.config;
  before.heartbeatSlots = 60;
  auto update = configUpdate(common(keys, 2, AccountIds::ID_GENESIS), next, before);
  ASSERT_TRUE(update) << update.error().message;
  const std::string signedBytes = signingMessage(update.value());

  auto back = fromJson(toJson(update.value()));
  ASSERT_TRUE(back) << back.error().message;
  EXPECT_EQ(back.value().configBefore, update.value().configBefore);
  EXPECT_EQ(signingMessage(back.value()), signedBytes) << "not signed: the record is the same";

  auto shown = summarize(back.value());
  ASSERT_TRUE(shown) << shown.error().message;
  EXPECT_EQ(lineOf(shown.value(), "Heartbeat slots"), "60 → 43  [changed]");
  EXPECT_FALSE(lineOf(shown.value(), "Block bytes").empty()) << "unchanged and listed: every signed setting";
  EXPECT_EQ(lineOf(shown.value(), "Settings changed"), "1");
  EXPECT_NE(lineOf(shown.value(), "Compared against").find("not signed, not checked here"), std::string::npos);
  EXPECT_NE(lineOf(shown.value(), "Admin keys").find("(not compared)"), std::string::npos);

  // Without it, the whole config, compared with nothing; on another kind, or not a config, the file is refused.
  auto whole = configUpdate(common(keys, 2, AccountIds::ID_GENESIS), next);
  ASSERT_TRUE(whole);
  EXPECT_TRUE(whole.value().configBefore.empty());
  auto all = summarize(whole.value());
  ASSERT_TRUE(all);
  EXPECT_EQ(all.value().lines.size(), shown.value().lines.size() - 1) << "the same lines, less the count";
  EXPECT_NE(lineOf(all.value(), "Compared against").find("nothing"), std::string::npos);
  Operation transferWithIt = transfer(common(keys, 2, 1u << 30), (1u << 30) + 1, 1, 1).value();
  transferWithIt.configBefore = update.value().configBefore;
  EXPECT_FALSE(fromJson(toJson(transferWithIt))) << "only a config update names the config it replaces";
  Operation notAConfig = update.value();
  notAConfig.configBefore = "not a config";
  EXPECT_FALSE(fromJson(toJson(notAConfig)));
}

// From review: a creator who changes a second setting and writes a configBefore already carrying it cannot hide it:
// the signed value is listed (unmarked against the file's word), and a signer's own read marks it.
TEST(OperationTest, AConfigBeforeThatHidesAChangeDoesNotHideTheSignedValue) {
  Keys keys(3);
  GenesisAccountMeta inForce;
  inForce.config.networkId = "test-net";
  inForce.config.heartbeatSlots = 60;
  inForce.config.newAccountFee = 5;
  inForce.genesis.wallet.publicKeys = keys.publicKeys();
  inForce.genesis.wallet.minSignatures = 2;
  inForce.genesis.meta = "attachment";
  GenesisAccountMeta next = inForce;
  next.config.heartbeatSlots = 43;
  next.config.newAccountFee = 5'000'000; // the hidden change
  BlockChainConfig claimed = next.config;
  claimed.heartbeatSlots = 60; // the file's configBefore already carries the new fee
  auto update = configUpdate(common(keys, 2, AccountIds::ID_GENESIS), next, claimed);
  ASSERT_TRUE(update) << update.error().message;

  auto fileOnly = summarize(update.value());
  ASSERT_TRUE(fileOnly);
  EXPECT_EQ(lineOf(fileOnly.value(), "New account fee"), "5,000,000") << "the signed value, shown";
  EXPECT_EQ(lineOf(fileOnly.value(), "Settings changed"), "1") << "against the file's word, which is said";

  // The signer's own read of the config in force (op show --genesis-hash with a node): the fee is marked too, and
  // the admin keys and attachment are compared.
  next.genesis.wallet.minSignatures = 1;
  next.genesis.meta = "another attachment";
  auto rekeyed = configUpdate(common(keys, 2, AccountIds::ID_GENESIS), next, claimed);
  ASSERT_TRUE(rekeyed) << rekeyed.error().message;
  auto checked = summarize(rekeyed.value(), ConfigBaseline{inForce, true, "read by this command"});
  ASSERT_TRUE(checked) << checked.error().message;
  EXPECT_EQ(lineOf(checked.value(), "New account fee"), "5 → 5,000,000  [changed]");
  EXPECT_EQ(lineOf(checked.value(), "Heartbeat slots"), "60 → 43  [changed]");
  EXPECT_EQ(lineOf(checked.value(), "Settings changed"), "2");
  EXPECT_EQ(lineOf(checked.value(), "Compared against"), "read by this command") << "its own read, not the file's";
  EXPECT_NE(lineOf(checked.value(), "Admin keys").find("[changed]"), std::string::npos);
  EXPECT_NE(checked.value().headline.find("4 changes against the config in force, one replaces the admin keys"),
            std::string::npos)
      << checked.value().headline;
  EXPECT_NE(lineOf(checked.value(), "Genesis account attachment").find("[changed]"), std::string::npos);
}

/** Counts the fields a struct's serialize names (ar & a & b …), top level only. */
struct FieldCount {
  size_t n = 0;
  template <typename T>
  FieldCount& operator&(T&) {
    ++n;
    return *this;
  }
};

// From review: "every signed setting" rests on describeConfig printing every config field. A field added to the
// config (or dropped) fails here until describeConfig shows it and the count is updated.
TEST(OperationTest, EveryConfigFieldIsShown) {
  BlockChainConfig config;
  FieldCount top, checkpoint, programs;
  config.serialize(top);
  config.checkpoint.serialize(checkpoint);
  config.programs.serialize(programs);
  const char* why = "a config field changed: show it in describeConfig (Operation.cpp), then update this count";
  EXPECT_EQ(top.n, 21u) << why;
  EXPECT_EQ(checkpoint.n, 2u) << why;
  EXPECT_EQ(programs.n, 6u) << why;

  // And the ones a config update can't change are shown too: the reader sees all of what is signed.
  Keys keys(1);
  GenesisAccountMeta next;
  next.config.networkId = "test-net";
  next.config.minerReregisterCooldownEpochs = 7;
  next.config.programs.params.push_back({999, "opaque"});
  auto update = configUpdate(common(keys, 1, AccountIds::ID_GENESIS), next);
  ASSERT_TRUE(update) << update.error().message;
  auto shown = summarize(update.value());
  ASSERT_TRUE(shown);
  EXPECT_EQ(lineOf(shown.value(), "Network"), "test-net");
  EXPECT_FALSE(lineOf(shown.value(), "Genesis time (Unix seconds)").empty());
  EXPECT_EQ(lineOf(shown.value(), "Miner re-registration cooldown (epochs)"), "7");
  EXPECT_NE(lineOf(shown.value(), "Params, program 999").find("6 bytes, sha256 "), std::string::npos)
      << "bytes no program here reads: a same-size change shows by its hash";
}

bool isDetail(const Summary& s, const std::string& label) {
  for (size_t i : s.detail) {
    if (i < s.lines.size() && s.lines[i].first == label) {
      return true;
    }
  }
  return false;
}

TEST(OperationTest, AHeadlineSaysWhatItDoesWithWhatDecidesIt) {
  Keys keys(2);
  auto send = transfer(common(keys, 2, AccountIds::ID_RESERVE), AccountIds::ID_FIRST_USER + 3, 1'500, 1);
  ASSERT_TRUE(send);
  auto s = summarize(send.value());
  ASSERT_TRUE(s) << s.error().message;
  EXPECT_EQ(s.value().headline, "Send 1,500 from Reserve to Account " + std::to_string(AccountIds::ID_FIRST_USER + 3));
  EXPECT_TRUE(s.value().detail.empty()) << "every line of a transfer decides";

  auto minted = mint(common(keys, 2, std::nullopt), 1'234'567, 0);
  ASSERT_TRUE(minted);
  EXPECT_EQ(summarize(minted.value()).value().headline, "Mint 1,234,567 new tokens to the Reserve");
}

TEST(OperationTest, OnlyWhatNothingDecidesOnIsDetail) {
  Keys keys(3);
  GenesisAccountMeta next;
  next.config.networkId = "test-net";
  next.config.heartbeatSlots = 43;
  BlockChainConfig before = next.config;
  before.heartbeatSlots = 60;

  // Against the file's own configBefore, its creator's word: nothing folds, as a changed value copied into it would
  // fold the change, and the headline names no count.
  auto update = configUpdate(common(keys, 2, AccountIds::ID_GENESIS), next, before);
  ASSERT_TRUE(update);
  auto shown = summarize(update.value());
  ASSERT_TRUE(shown) << shown.error().message;
  EXPECT_TRUE(shown.value().detail.empty());
  EXPECT_FALSE(isDetail(shown.value(), "Block bytes"));
  EXPECT_EQ(shown.value().headline.find("change "), std::string::npos) << shown.value().headline;
  EXPECT_NE(shown.value().headline.find("its creator's word, not checked"), std::string::npos)
      << shown.value().headline;

  // Compared with nothing: every setting decides.
  auto whole = configUpdate(common(keys, 2, AccountIds::ID_GENESIS), next);
  ASSERT_TRUE(whole);
  auto all = summarize(whole.value());
  ASSERT_TRUE(all);
  EXPECT_TRUE(all.value().detail.empty());
}

// Against the config in force, read by the signer: what it leaves as it is folds, and the count takes in the admin
// keys and attachment too.
TEST(OperationTest, AgainstTheConfigInForceWhatStaysIsDetail) {
  Keys keys(3);
  GenesisAccountMeta inForce;
  inForce.config.networkId = "test-net";
  inForce.config.heartbeatSlots = 60;
  inForce.genesis.wallet.publicKeys = keys.publicKeys();
  inForce.genesis.wallet.minSignatures = 2;
  inForce.genesis.meta = "attachment";
  GenesisAccountMeta next = inForce;
  next.config.heartbeatSlots = 43;
  next.genesis.meta = "another attachment";
  auto update = configUpdate(common(keys, 2, AccountIds::ID_GENESIS), next);
  ASSERT_TRUE(update);
  auto shown = summarize(update.value(), ConfigBaseline{inForce, true, "read by this command"});
  ASSERT_TRUE(shown) << shown.error().message;
  const Summary& s = shown.value();
  EXPECT_FALSE(isDetail(s, "Heartbeat slots"));
  EXPECT_TRUE(isDetail(s, "Block bytes"));
  EXPECT_TRUE(isDetail(s, "Admin keys")) << "as in force";
  EXPECT_FALSE(isDetail(s, "Genesis account attachment"));
  EXPECT_FALSE(isDetail(s, "Settings changed"));
  EXPECT_FALSE(isDetail(s, "Compared against"));
  // The network setting, as in force, moves first and never folds: the signature binds it.
  ASSERT_EQ(s.lines.front().first, "Network");
  EXPECT_EQ(std::count(s.detail.begin(), s.detail.end(), 0u), 0);
  EXPECT_NE(s.headline.find("2 changes against the config in force"), std::string::npos) << s.headline;
  EXPECT_EQ(s.headline.find("admin keys"), std::string::npos) << "unchanged, so not named: " << s.headline;
  for (size_t i : s.detail) {
    ASSERT_LT(i, s.lines.size());
    EXPECT_EQ(s.lines[i].second.find("[changed]"), std::string::npos) << s.lines[i].first;
  }
}

// A file naming another network gets two lines put first: the marks move with the lines they were made for.
TEST(OperationTest, TheRefusedLinesPutFirstDoNotMoveTheDetail) {
  Keys keys(1);
  GenesisAccountMeta inForce;
  inForce.config.networkId = "test-net";
  inForce.genesis.wallet.publicKeys = keys.publicKeys();
  inForce.genesis.wallet.minSignatures = 1;
  auto update = configUpdate(common(keys, 1, AccountIds::ID_GENESIS), inForce);
  ASSERT_TRUE(update) << update.error().message;
  Operation edited = update.value();
  auto tx = utl::binaryUnpack<Ledger::TxConfig>(edited.record.data);
  ASSERT_TRUE(tx);
  GenesisAccountMeta other = inForce;
  other.config.networkId = "other-net";
  tx.value().meta = other.ltsToString();
  edited.record.data = utl::binaryPack(tx.value());

  auto shown = summarize(edited, ConfigBaseline{inForce, true, "read by this command"});
  ASSERT_TRUE(shown) << shown.error().message;
  const Summary& s = shown.value();
  ASSERT_GE(s.lines.size(), 2u);
  EXPECT_EQ(s.lines[0].first, "NOT FOR THIS NETWORK");
  EXPECT_EQ(s.lines[1].first, "Network");
  EXPECT_EQ(s.headline.rfind("REFUSED, not for this network: ", 0), 0u) << s.headline;
  EXPECT_TRUE(isDetail(s, "Block bytes"));
  EXPECT_TRUE(isDetail(s, "Admin keys"));
  for (size_t i : s.detail) {
    ASSERT_LT(i, s.lines.size());
    EXPECT_GE(i, 2u);
    EXPECT_EQ(s.lines[i].second.find("[changed]"), std::string::npos) << s.lines[i].first;
  }
}

// A genesis and a config update list their config's network among the settings: the file's network is said once,
// first, and a config update's network line never folds, while the settings after it keep their marks.
TEST(OperationTest, TheNetworkIsSaidOnceAndFirst) {
  auto count = [](const Summary& s) {
    return std::count_if(s.lines.begin(), s.lines.end(), [](const auto& l) { return l.first == "Network"; });
  };
  Keys admins(3);
  auto start = genesis(genesisRecords(admins), "launch", 1'800'000'000);
  ASSERT_TRUE(start) << start.error().message;
  auto started = summarize(start.value());
  ASSERT_TRUE(started) << started.error().message;
  EXPECT_EQ(count(started.value()), 1);
  EXPECT_EQ(started.value().lines.front(), (std::pair<std::string, std::string>{"Network", "test-net"}));

  Keys keys(2);
  GenesisAccountMeta inForce;
  inForce.config.networkId = "test-net";
  inForce.config.heartbeatSlots = 60;
  inForce.genesis.wallet.publicKeys = keys.publicKeys();
  inForce.genesis.wallet.minSignatures = 2;
  GenesisAccountMeta next = inForce;
  next.config.heartbeatSlots = 43;
  auto update = configUpdate(common(keys, 2, AccountIds::ID_GENESIS), next);
  ASSERT_TRUE(update) << update.error().message;
  for (const auto& shown : {summarize(update.value()), summarize(update.value(), ConfigBaseline{inForce, true, "x"})}) {
    ASSERT_TRUE(shown) << shown.error().message;
    const Summary& s = shown.value();
    EXPECT_EQ(count(s), 1);
    EXPECT_EQ(s.lines.front(), (std::pair<std::string, std::string>{"Network", "test-net"}));
    EXPECT_FALSE(isDetail(s, "Network"));
  }
  auto against = summarize(update.value(), ConfigBaseline{inForce, true, "x"});
  EXPECT_TRUE(isDetail(against.value(), "Block bytes"));
  EXPECT_FALSE(isDetail(against.value(), "Heartbeat slots"));
  for (size_t i : against.value().detail) {
    ASSERT_LT(i, against.value().lines.size());
    EXPECT_EQ(against.value().lines[i].second.find("[changed]"), std::string::npos) << against.value().lines[i].first;
  }
}

// The program a file names is its creator's word, and method numbers overlap: a vault withdraw (2) under the
// challenge program reads as its settle (2). Neither the headline nor the lines state that reading as fact.
TEST(OperationTest, AMethodNameIsTheFilesReadingBesideTheSignedNumber) {
  static_assert(program::vault::M_WITHDRAW == program::challenge::M_SETTLE, "the overlap this test is about");
  Keys keys(2);
  const uint64_t alice = AccountIds::ID_FIRST_USER + 1;
  auto call = programCall(common(keys, 2, alice), AccountIds::ID_FIRST_USER + 7, program::BuiltIn::CHALLENGE,
                          program::vault::M_WITHDRAW, "", TokenAmounts{}, {}, 2);
  ASSERT_TRUE(call) << call.error().message;
  auto shown = summarize(call.value());
  ASSERT_TRUE(shown) << shown.error().message;
  const std::string number = std::to_string(program::vault::M_WITHDRAW);
  EXPECT_NE(shown.value().headline.find(": method " + number + " (the file says: "), std::string::npos)
      << shown.value().headline;
  EXPECT_EQ(lineOf(shown.value(), "Method"), number + " (the file says: settle)");
  for (const auto& [label, value] : shown.value().lines) {
    EXPECT_NE(value, "settle") << label << ": the reading stated bare";
  }
}

// ---- Summaries as phrases: keys an app says in its own language ----

const std::string* english(const std::string& key) {
  static const std::map<std::string, std::string> byKey(summaryKeys().begin(), summaryKeys().end());
  const auto found = byKey.find(key);
  return found == byKey.end() ? nullptr : &found->second;
}

std::set<std::string> placeholdersOf(const std::string& tmpl) {
  std::set<std::string> names;
  for (size_t open = tmpl.find('{'); open != std::string::npos; open = tmpl.find('{', open + 1)) {
    names.insert(tmpl.substr(open + 1, tmpl.find('}', open) - open - 1));
  }
  return names;
}

/** Checks one phrase and all below it; records the keys; returns how many keyed levels it has. */
size_t walk(const Phrase& phrase, std::set<std::string>& used) {
  size_t below = 0;
  for (const auto& arg : phrase.args) {
    below = std::max(below, walk(arg.value, used));
  }
  if (phrase.key.empty()) {
    EXPECT_TRUE(phrase.args.empty()) << "data has no arguments: " << phrase.text;
    return 0;
  }
  used.insert(phrase.key);
  const std::string* tmpl = english(phrase.key);
  EXPECT_NE(tmpl, nullptr) << "not listed: " << phrase.key;
  if (tmpl) {
    std::set<std::string> names;
    for (const auto& arg : phrase.args) {
      EXPECT_TRUE(names.insert(arg.name).second) << phrase.key << " has " << arg.name << " twice";
    }
    EXPECT_EQ(names, placeholdersOf(*tmpl)) << "the arguments are the template's placeholders: " << phrase.key;
  }
  EXPECT_EQ(render(phrase, english), phrase.text) << "one source for the English: " << phrase.key;
  return below + 1;
}

/** Every built-in summary shape, built through the library's own builders where they take it. */
std::vector<Summary> everySummary() {
  Keys keys(3);
  Keys one(1);
  std::vector<Summary> all;
  const uint64_t alice = AccountIds::ID_FIRST_USER + 5;
  auto add = [&all](const pp::Roe<Operation>& op, const std::optional<ConfigBaseline>& against = std::nullopt) {
    EXPECT_TRUE(op) << op.error().message;
    if (!op) {
      return;
    }
    auto summary = summarize(op.value(), against);
    EXPECT_TRUE(summary) << summary.error().message;
    if (summary) {
      all.push_back(summary.value());
    }
  };
  auto wrapped = [&](uint16_t type, const std::string& data, std::optional<uint64_t> account) {
    Ledger::Record record;
    record.type = type;
    record.data = data;
    return wrap(common(keys, 2, account), record);
  };

  add(transfer(common(keys, 2, AccountIds::ID_RESERVE), AccountIds::ID_REGISTRAR, 5'000, 10));
  add(transfer(common(keys, 2, AccountIds::ID_GENESIS), alice, 5'000, 10));
  add(transfers(common(keys, 2, AccountIds::ID_RESERVE),
                {{AccountIds::ID_FEE, 10, 0}, {AccountIds::ID_RECYCLE, 20, 5}, {alice, 30, 6}}, 1, "payroll"));
  add(transfers(common(keys, 2, AccountIds::ID_RESERVE), {{alice, 10, 0}, {alice + 1, 20, 0}}, 1));
  add(mint(common(keys, 2, std::nullopt), 1'000, 0));

  UserAccount account;
  account.wallet.publicKeys = keys.publicKeys();
  account.wallet.minSignatures = 2;
  account.wallet.keyType = 1;
  account.wallet.domain = "ABC";
  add(newAccount(common(keys, 2, AccountIds::ID_REGISTRAR), alice, account, 1000, 50));
  Ledger::TxNewUser unread;
  unread.fromWalletId = AccountIds::ID_REGISTRAR;
  unread.toWalletId = alice;
  unread.meta = "not an account";
  add(wrapped(Ledger::T_NEW_USER, utl::binaryPack(unread), AccountIds::ID_REGISTRAR));

  UserAccount current;
  current.wallet.publicKeys = keys.publicKeys();
  current.wallet.minSignatures = 2;
  current.wallet.keyType = 1;
  current.wallet.mBalances[AccountIds::ID_GENESIS] = 500;
  add(setRecovery(common(keys, 2, alice), current, one.publicKeys(), 1, 7 * 86400, 1));
  add(replaceKeys(common(keys, 2, alice), current, one.publicKeys(), 1, 1));
  add(announceRecovery(common(one, 1, alice), alice, keys.publicKeys(), 2, 1));
  add(withdrawRecovery(common(one, 1, alice), alice, 1));
  add(changeRecovery(common(one, 1, alice), alice, keys.publicKeys(), 2, 3 * 3600, 1));
  add(changeRecovery(common(one, 1, alice), alice, keys.publicKeys(), 2, 90, 1));
  add(changeRecovery(common(one, 1, alice), alice, {}, 0, 0, 1));
  add(assignDomain(common(keys, 2, AccountIds::ID_REGISTRAR), AccountIds::ID_FIRST_ISSUED + 12, "ACME", 1));
  add(minerProducerKey(common(keys, 2, alice), one.publicKeys().front(), 1));
  add(minerProducerKey(common(keys, 2, alice), "", 1));

  program::series::Terms terms;
  terms.owner = alice;
  terms.periodSlots = 10;
  terms.kept = 3;
  terms.domain = "example:balance";
  ProgramAccountSpec spec;
  spec.id = alice + 1;
  spec.program = program::BuiltIn::SERIES;
  spec.terms = terms.encode();
  spec.capacity = terms.capacityNeeded();
  spec.amounts = token_amounts::nativeOnly(500);
  add(programCreate(common(keys, 2, alice), spec, 3));
  Ledger::TxProgramCreate made;
  made.fromWalletId = alice;
  made.toWalletId = alice + 1;
  made.program = program::BuiltIn::SERIES;
  made.meta = "not terms";
  add(wrapped(Ledger::T_PROGRAM_CREATE, utl::binaryPack(made), alice));
  made.program = 999;
  add(wrapped(Ledger::T_PROGRAM_CREATE, utl::binaryPack(made), alice));
  program::series::Commit commit;
  commit.root = std::string(32, 'r');
  commit.total = 1'000;
  commit.lastSequence = 9;
  auto call = programCall(common(keys, 2, alice), spec.id, program::BuiltIn::SERIES, program::series::M_COMMIT,
                          commit.encode(), TokenAmounts{}, {alice + 2}, 2);
  add(call);
  if (call) {
    Operation unnamed = call.value();
    unnamed.program = 0;
    add(unnamed);
  }

  // Config updates: against nothing, against the file's word, against the chain (one change, several, the keys).
  GenesisAccountMeta next;
  next.config.networkId = "test-net";
  next.config.programs.closed = {7};
  next.config.programs.params = {{999, "abc"}};
  next.config.programs.costs = {{program::BuiltIn::SERIES, 1, 5}};
  next.genesis.wallet.publicKeys = keys.publicKeys();
  next.genesis.wallet.minSignatures = 2;
  add(configUpdate(common(keys, 2, AccountIds::ID_GENESIS), next));
  BlockChainConfig before = next.config;
  before.heartbeatSlots += 1;
  before.programs.closed = {};
  add(configUpdate(common(keys, 2, AccountIds::ID_GENESIS), next, before));
  GenesisAccountMeta inForce = next;
  inForce.genesis.wallet.publicKeys = one.publicKeys();
  inForce.genesis.wallet.minSignatures = 1;
  add(configUpdate(common(keys, 2, AccountIds::ID_GENESIS), next), ConfigBaseline{inForce, true, "read here"});
  inForce.config.heartbeatSlots += 1;
  add(configUpdate(common(keys, 2, AccountIds::ID_GENESIS), next), ConfigBaseline{inForce, true, "read here"});
  inForce.config.slotsPerEpoch += 1;
  add(configUpdate(common(keys, 2, AccountIds::ID_GENESIS), next), ConfigBaseline{inForce, true, "read here"});
  inForce.genesis.wallet = next.genesis.wallet;
  add(configUpdate(common(keys, 2, AccountIds::ID_GENESIS), next), ConfigBaseline{inForce, true, "read here"});
  inForce.config.slotsPerEpoch = next.config.slotsPerEpoch;
  add(configUpdate(common(keys, 2, AccountIds::ID_GENESIS), next), ConfigBaseline{inForce, true, "read here"});
  inForce.genesis.meta = "attached";
  add(configUpdate(common(keys, 2, AccountIds::ID_GENESIS), next), ConfigBaseline{inForce, true, "read here"});
  auto other = configUpdate(common(keys, 2, AccountIds::ID_GENESIS), next);
  if (other) {
    auto tx = utl::binaryUnpack<Ledger::TxConfig>(other.value().record.data).value();
    GenesisAccountMeta elsewhere = next;
    elsewhere.config.networkId = "other-net";
    tx.meta = elsewhere.ltsToString();
    other.value().record.data = utl::binaryPack(tx);
  }
  add(other);

  for (const bool cutover : {true, false}) {
    BeaconCertificate cert;
    cert.networkId = "test-net";
    cert.generation = 2;
    cert.publicKey = keys.pairs[0].publicKey;
    cert.cutoverHeight = cutover ? 1'234 : BeaconCertificate::kNoCutover;
    cert.seedAnchor = cutover ? std::string(32, 'a') : "";
    cert.seedAnchorEpoch = 7;
    cert.seedChainLength = cutover ? 50 : 0;
    Ledger::TxBeaconCert tx;
    tx.meta = cert.ltsToString();
    add(wrapped(Ledger::T_BEACON_CERT, utl::binaryPack(tx), AccountIds::ID_GENESIS));
  }
  RecoveryAnnouncement announcement;
  announcement.networkId = "test-net";
  announcement.adminPublicKeys = keys.publicKeys();
  announcement.adminMinSignatures = 2;
  Ledger::TxRecovery recoveryTx;
  recoveryTx.meta = announcement.ltsToString();
  add(wrapped(Ledger::T_RECOVERY, utl::binaryPack(recoveryTx), std::nullopt));

  auto records = genesisRecords(keys);
  add(genesis(records, "launch", 1'800'000'000));
  {
    auto tx = utl::binaryUnpack<Ledger::TxGenesis>(records[0].data).value();
    GenesisAccountMeta meta;
    meta.ltsFromString(tx.meta);
    meta.genesis.wallet.domain = "PP";
    tx.meta = meta.ltsToString();
    records[0].data = utl::binaryPack(tx);
    UserAccount minerAccount;
    minerAccount.wallet.publicKeys = {};
    minerAccount.wallet.minSignatures = 0;
    minerAccount.wallet.domain = "MNR";
    minerAccount.wallet.miner.registered = true;
    minerAccount.wallet.miner.producerKey = one.publicKeys().front();
    Ledger::TxNewUser minerTx;
    minerTx.fromWalletId = AccountIds::ID_GENESIS;
    minerTx.toWalletId = alice;
    minerTx.amount = 10;
    minerTx.meta = minerAccount.ltsToString();
    records.resize(2);
    records[1].data = utl::binaryPack(minerTx);
    add(genesis(records, "launch", 1'800'000'000));
  }
  add(wrapped(Ledger::T_MINER_REVOKE, utl::binaryPack(Ledger::TxMinerRevoke{}), alice));
  return all;
}

// Rule: every key is listed, has exactly its template's placeholders, says the English text the pairs carry, and is
// used; nesting is fixed by code (at most four keyed levels).
TEST(SummaryKeysTest, EveryKeyIsListedSaysTheEnglishAndIsUsed) {
  std::set<std::string> listed;
  for (const auto& [key, tmpl] : summaryKeys()) {
    EXPECT_TRUE(listed.insert(key).second) << "listed twice: " << key;
    EXPECT_EQ(key.rfind("op.", 0), 0u) << key;
    EXPECT_EQ(tmpl.find("{{"), std::string::npos) << key;
  }
  std::set<std::string> used;
  for (const Summary& s : everySummary()) {
    size_t depth = std::max(walk(s.keyed.title, used), walk(s.keyed.headline, used));
    EXPECT_FALSE(s.keyed.title.key.empty());
    EXPECT_FALSE(s.keyed.headline.key.empty()) << s.headline;
    EXPECT_EQ(s.title, s.keyed.title.text);
    EXPECT_EQ(s.headline, s.keyed.headline.text);
    ASSERT_EQ(s.lines.size(), s.keyed.lines.size());
    for (size_t i = 0; i < s.lines.size(); ++i) {
      depth = std::max({depth, walk(s.keyed.lines[i].label, used), walk(s.keyed.lines[i].value, used)});
      EXPECT_EQ(s.lines[i].first, s.keyed.lines[i].label.text);
      EXPECT_EQ(s.lines[i].second, s.keyed.lines[i].value.text);
    }
    EXPECT_LE(depth, kPhraseDepth) << s.headline;
  }
  for (const auto& key : listed) {
    EXPECT_TRUE(used.count(key)) << "listed and never said: " << key;
  }
}

// Rule: an argument is data, put in once: a name from an operation file holding a placeholder shows as typed, in the
// English and in another language.
TEST(SummaryKeysTest, AnArgumentIsPutInOnceAndNeverReadAgain) {
  Keys keys(1);
  const uint64_t alice = AccountIds::ID_FIRST_ISSUED + 12;
  Ledger::TxDomainAssign tx; // a file made by another tool: its domain is whatever it says
  tx.walletId = alice;
  tx.domain = "{account}";
  tx.fee = 1;
  Ledger::Record record;
  record.type = Ledger::T_DOMAIN_ASSIGN;
  record.data = utl::binaryPack(tx);
  auto op = wrap(common(keys, 1, AccountIds::ID_REGISTRAR), record);
  ASSERT_TRUE(op) << op.error().message;
  op.value().networkId = "{domain}";
  auto shown = summarize(op.value(), std::nullopt, [](uint64_t, uint64_t) { return std::string("{from}"); });
  ASSERT_TRUE(shown) << shown.error().message;
  EXPECT_EQ(shown.value().headline, "Give Account " + std::to_string(alice) + " the domain {account}");
  EXPECT_EQ(shown.value().lines.front(), std::make_pair(std::string("Network"), std::string("{domain}")));
  EXPECT_EQ(shown.value().lines.back().second, "{from}");

  const std::map<std::string, std::string> other{{"op.domain_assign.headline", "给{account}域名{domain}"},
                                                 {"op.account.numbered", "账户{id}"}};
  auto said = render(shown.value().keyed.headline, [&](const std::string& key) {
    const auto found = other.find(key);
    return found == other.end() ? nullptr : &found->second;
  });
  EXPECT_EQ(said, "给账户" + std::to_string(alice) + "域名{account}");
}

// Rule: a language says a phrase only when it holds every key below it and each template has exactly the phrase's
// placeholders; otherwise nothing, and the app shows the library's English for the whole summary.
TEST(SummaryKeysTest, ATemplateMissingOrOffSaysNothing) {
  Keys keys(1);
  auto op = transfer(common(keys, 1, AccountIds::ID_RESERVE), AccountIds::ID_FIRST_USER + 5, 5'000, 10);
  ASSERT_TRUE(op);
  const Phrase headline = summarize(op.value()).value().keyed.headline;
  std::map<std::string, std::string> table{{"op.transfer.headline", "从{from}向{to}发送{amount}"},
                                           {"op.account.reserve", "储备"},
                                           {"op.account.numbered", "账户{id}"}};
  auto in = [&table](const std::string& key) {
    const auto found = table.find(key);
    return found == table.end() ? nullptr : &found->second;
  };
  EXPECT_EQ(render(headline, in), "从储备向账户" + std::to_string(AccountIds::ID_FIRST_USER + 5) + "发送5,000");

  table.erase("op.account.reserve");
  EXPECT_FALSE(render(headline, in)) << "a key below it missing";
  table["op.account.reserve"] = "储备";
  table["op.transfer.headline"] = "从{from}向{to}发送";
  EXPECT_FALSE(render(headline, in)) << "a template that drops the amount";
  table["op.transfer.headline"] = "从{from}向{to}发送{amount}{fee}";
  EXPECT_FALSE(render(headline, in)) << "a placeholder the phrase does not have";
  table["op.transfer.headline"] = "从{from}向{to}发送{amount";
  EXPECT_FALSE(render(headline, in)) << "a brace left open";
  EXPECT_EQ(render(Phrase{"", {}, "as it is {x}"}, in), "as it is {x}") << "data is said as it is";
}

// Rule: render says keyed phrases kPhraseDepth deep at most, whoever built them; deeper says nothing.
TEST(SummaryKeysTest, RenderSaysNoDeeperThanTheBound) {
  const std::map<std::string, std::string> table{{"op.value.and", "{first} and {second}"}};
  auto in = [&table](const std::string& key) {
    const auto found = table.find(key);
    return found == table.end() ? nullptr : &found->second;
  };
  Phrase phrase{"", {}, "x"};
  for (size_t level = 1; level <= kPhraseDepth + 1; ++level) {
    phrase = Phrase{"op.value.and", {{"first", phrase}, {"second", Phrase{"", {}, "y"}}}, ""};
    EXPECT_EQ(render(phrase, in).has_value(), level <= kPhraseDepth) << level << " keyed levels";
  }
}

// Rule: an operation that says it is a config update and whose record is not one is refused, never summarized as
// what its record is (only an operation built by hand reaches this: a file's kind is checked against its record).
TEST(SummaryKeysTest, AConfigUpdateWhoseRecordIsNotOneIsRefused) {
  Keys keys(1);
  auto op = transfer(common(keys, 1, AccountIds::ID_RESERVE), AccountIds::ID_FIRST_USER + 5, 5'000, 10);
  ASSERT_TRUE(op);
  op.value().kind = Kind::ConfigUpdate;
  auto shown = summarize(op.value());
  ASSERT_FALSE(shown);
  EXPECT_EQ(shown.error().message, "The config update does not decode");
  EXPECT_FALSE(checkConfigNetwork(op.value()));
}

} // namespace
