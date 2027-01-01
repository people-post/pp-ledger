#include "ledger/chain/ClientVerify.h"
#include "ledger/common/BinaryPack.hpp"
#include "ledger/common/Crypto.h"
#include "ledger/common/Utilities.h"
#include "ledger/chain/AccountBuffer.h"
#include "chain/Chain.h"
#include "ledger/chain/ConfigPolicy.h"
#include "ledger/chain/Genesis.h"
#include "ledger/chain/RecordHandler.h"
#include "chain/StateSnapshot.h"
#include "chain/ImportTxHandler.h"
#include "chain/BlockValidation.h"
#include "ledger/chain/AccountPolicy.h"
#include "ledger/chain/Domains.h"
#include "ledger/consensus/EpochSeed.h"
#include "ledger/client/AccountAttachment.h"
#include "ledger/client/Client.h"
#include "testing/TestTempPath.h"

#include <gtest/gtest.h>

#include <random>

#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>

using namespace pp;
using namespace pp::ledger;

#include "ChainFixtures.h"

using namespace pp::ledger::chain_test;

// A node holding no chain yet judges no record by the rules: its own state, not an E_TX_* refusal
// (a TX_ADD answers it unnamed, not as the record refused).
TEST(ChainTest, AdmissionOnANodeWithNoChainIsItsOwnState) {
  Chain chain;
  Ledger::TxDefault tx;
  tx.fromWalletId = (1ULL << 30) + 1;
  tx.toWalletId = (1ULL << 30) + 2;
  tx.amount = 1;
  tx.idempotentId = 9;
  tx.validationTsMax = 2'000'000'000;
  Ledger::Record record;
  record.type = Ledger::T_DEFAULT;
  record.data = utl::binaryPack(tx);
  record.signatures = {"sig"};
  auto admitted = chain.checkAdmission(record, 1'800'000'000, /*verifySignatures=*/true);
  ASSERT_FALSE(admitted);
  EXPECT_EQ(admitted.error().code, Chain::E_STATE_INIT) << admitted.error().message;
}

TEST(ChainTest, GenesisAccountMeta_RoundTrip) {
  Chain::GenesisAccountMeta gm;
  gm.config = makeChainConfig(12345);
  gm.genesis = makeUserAccount("pk", 0);

  std::string serialized = gm.ltsToString();
  Chain::GenesisAccountMeta parsed;
  EXPECT_TRUE(parsed.ltsFromString(serialized));
  EXPECT_EQ(parsed.config.genesisTime, gm.config.genesisTime);
  EXPECT_EQ(parsed.config.slotDuration, gm.config.slotDuration);
  EXPECT_EQ(parsed.config.slotsPerEpoch, gm.config.slotsPerEpoch);
  EXPECT_EQ(parsed.config.maxCustomMetaSize, gm.config.maxCustomMetaSize);
  EXPECT_EQ(parsed.config.maxTransactionsPerBlock, gm.config.maxTransactionsPerBlock);
  EXPECT_EQ(parsed.config.minFeeCoefficients, gm.config.minFeeCoefficients);
  EXPECT_EQ(parsed.config.freeCustomMetaSize, gm.config.freeCustomMetaSize);
  EXPECT_EQ(parsed.config.checkpoint.minBlocks, gm.config.checkpoint.minBlocks);
  EXPECT_EQ(parsed.config.checkpoint.minAgeSeconds, gm.config.checkpoint.minAgeSeconds);
  EXPECT_EQ(parsed.config.heartbeatSlots, gm.config.heartbeatSlots);
  EXPECT_EQ(parsed.config.finalitySeconds, gm.config.finalitySeconds);
  EXPECT_EQ(parsed.genesis.wallet.publicKeys, gm.genesis.wallet.publicKeys);
  EXPECT_EQ(parsed.genesis.wallet.minSignatures, gm.genesis.wallet.minSignatures);
  EXPECT_EQ(parsed.genesis.wallet.mBalances, gm.genesis.wallet.mBalances);
}

TEST(ChainTest, CalculateHash_DeterministicAndSensitive) {
  Chain validator;

  Ledger::Block block;
  block.index = 1;
  block.timestamp = 12345;
  block.previousHash = utl::zeroHash();
  block.slot = 2;
  block.slotLeader = 3;
  block.txRoot = utl::sha256Raw("txroot");
  block.stateRoot = utl::sha256Raw("stateroot");

  std::string hash1 = validator.calculateHash(block);
  std::string hash2 = validator.calculateHash(block);
  EXPECT_EQ(hash1, hash2);
  EXPECT_EQ(hash1.size(), utl::SHA256_DIGEST_SIZE);

  block.slotLeader = 4;
  std::string hash3 = validator.calculateHash(block);
  EXPECT_NE(hash1, hash3);

  // Body changes alone must not affect header hash when roots are unchanged.
  block.slotLeader = 3;
  block.records.push_back({});
  EXPECT_EQ(validator.calculateHash(block), hash1);

  block.txRoot = utl::sha256Raw("txroot-changed");
  EXPECT_NE(validator.calculateHash(block), hash1);
}

// A slot leader's renewal re-records an account: every wallet field but the balances (verifyBalance's,
// moved by the renewal fee) must come back as held — named, so a refusal says what was changed.
TEST(ChainTest, RenewalChangedWalletField_NamesEveryFieldButBalances) {
  Client::Wallet held;
  held.publicKeys = {makeKeyPair().publicKey, makeKeyPair().publicKey};
  held.minSignatures = 2;
  held.keyType = Crypto::TK_ML_DSA_65;
  held.mBalances[AccountBuffer::ID_GENESIS] = 1000;
  held.domain = "ABCD";
  held.recovery.publicKeys = {makeKeyPair().publicKey};
  held.recovery.minSignatures = 1;
  held.recovery.delaySeconds = 60;

  Client::Wallet carried = held;
  EXPECT_EQ(chain_tx::renewalChangedWalletField(carried, held), std::nullopt);
  carried.mBalances[AccountBuffer::ID_GENESIS] = 990; // the fee: verifyBalance's
  carried.mBalances[42] = 0;                          // a zero entry: verifyBalance reads it as absent
  EXPECT_EQ(chain_tx::renewalChangedWalletField(carried, held), std::nullopt) << "balances are not compared here";

  const std::vector<std::pair<std::string, std::function<void(Client::Wallet&)>>> changes = {
      {"keys", [](auto& w) { w.publicKeys.push_back(makeKeyPair().publicKey); }},
      {"keys", [](auto& w) { w.minSignatures = 1; }},
      {"keys", [](auto& w) { w.keyType = 0; }},
      {"miner state", [](auto& w) { w.miner.registered = true; }},
      {"miner state", [](auto& w) { w.miner.producerKey = makeKeyPair().publicKey; }},
      {"recovery", [](auto& w) { w.recovery.pending = true; }},
      {"recovery", [](auto& w) { w.recovery = {}; }},
      {"domain", [](auto& w) { w.domain = "WXYZ"; }},
  };
  for (const auto& [field, change] : changes) {
    Client::Wallet changed = held;
    change(changed);
    EXPECT_EQ(chain_tx::renewalChangedWalletField(changed, held), std::optional<std::string>(field)) << field;
  }
}

// Genesis has no account recovery (its keys change only by T_CONFIG and the genesis recovery set):
// every path that writes the genesis wallet — genesis, T_CONFIG, the leader-signed renewal — refuses one.
TEST(ChainTest, GenesisWalletShape_RefusesARecovery) {
  Client::Wallet wallet;
  wallet.publicKeys = {makeKeyPair().publicKey, makeKeyPair().publicKey, makeKeyPair().publicKey};
  wallet.minSignatures = 2;
  ASSERT_TRUE(chain_tx::validateGenesisWalletShape(wallet).isOk());

  Client::Wallet named = wallet;
  named.recovery.publicKeys = {makeKeyPair().publicKey};
  named.recovery.minSignatures = 1;
  EXPECT_FALSE(chain_tx::validateGenesisWalletShape(named).isOk()) << "a recovery set";

  Client::Wallet pending = wallet;
  pending.recovery.pending = true;
  pending.recovery.nextPublicKeys = {makeKeyPair().publicKey};
  pending.recovery.nextMinSignatures = 1;
  auto refused = chain_tx::validateGenesisWalletShape(pending);
  ASSERT_FALSE(refused.isOk()) << "a pending recovery alone";
  EXPECT_NE(refused.error().message.find("no recovery of its own"), std::string::npos) << refused.error().message;
}

// beacon-authority ba1: one rule per refusal (B004 / B006).
TEST(ChainTest, GenesisAuthority_RefusesEveryBadShape) {
  const auto admin = makeKeyPair();
  Client::Wallet adminWallet;
  adminWallet.publicKeys = {admin.publicKey};
  const Chain::ChainAuthority valid = makeTestAuthority("test-net");
  ASSERT_TRUE(chain_tx::validateGenesisAuthority(valid, adminWallet, "test-net").isOk());

  const std::vector<std::pair<std::string, std::function<void(Chain::ChainAuthority&)>>> refused = {
      {"at least one public key", [](auto& a) { a.recovery.publicKeys.clear(); }},
      {"malformed public key", [](auto& a) { a.recovery.publicKeys = {"short"}; }},
      {"same key twice", [](auto& a) { a.recovery.publicKeys.push_back(a.recovery.publicKeys[0]); }},
      {"must not be an admin", [&](auto& a) { a.recovery.publicKeys = {admin.publicKey}; }},
      {"between 1 and its key count", [](auto& a) { a.recovery.minSignatures = 0; }},
      {"between 1 and its key count", [](auto& a) { a.recovery.minSignatures = 2; }},
      {"delayEpochs must be at least 1", [](auto& a) { a.recovery.delayEpochs = 0; }},
      {"must be generation 1", [](auto& a) { a.beacon.generation = 2; }},
      {"cutoverHeight 0", [](auto& a) { a.beacon.cutoverHeight = 5; }},
      {"networkId does not match", [](auto& a) { a.beacon.networkId = "other-net"; }},
      {"Beacon certificate has a malformed", [](auto& a) { a.beacon.publicKey = "short"; }},
      {"not be an admin or recovery key", [&](auto& a) { a.beacon.publicKey = admin.publicKey; }},
      {"not be an admin or recovery key", [](auto& a) { a.beacon.publicKey = a.recovery.publicKeys[0]; }},
      {"cannot carry a pending recovery", [](auto& a) { a.hasPendingRecovery = true; }},
  };
  for (const auto& [why, change] : refused) {
    Chain::ChainAuthority authority = valid;
    change(authority);
    auto result = chain_tx::validateGenesisAuthority(authority, adminWallet, "test-net");
    ASSERT_FALSE(result.isOk()) << why;
    EXPECT_NE(result.error().message.find(why), std::string::npos) << result.error().message;
  }
}

TEST(BeaconCertificateTest, SeedAnchorRoundTrips) {
  BeaconCertificate cert = makeTestAuthority("test-net").beacon;
  EXPECT_TRUE(cert.hasSeedChain()) << "the fixture's beacon has a seed chain";
  cert.seedAnchor.clear();
  EXPECT_FALSE(cert.hasSeedChain()) << "an empty anchor is none";
  cert.seedAnchor = std::string(32, 'a');
  cert.seedAnchorEpoch = 7;
  cert.seedChainLength = 10000;
  EXPECT_TRUE(cert.hasSeedChain());
  BeaconCertificate back;
  ASSERT_TRUE(back.ltsFromString(cert.ltsToString()));
  EXPECT_EQ(back.seedAnchor, cert.seedAnchor);
  EXPECT_EQ(back.seedAnchorEpoch, 7u);
  EXPECT_EQ(back.seedChainLength, 10000u);
}

TEST(BeaconCertificateTest, RefusesABadSeedAnchor) {
  const auto admin = makeKeyPair();
  Client::Wallet adminWallet;
  adminWallet.publicKeys = {admin.publicKey};
  const Chain::ChainAuthority current = makeTestAuthority("test-net");
  Chain::ChainAuthority genesis = current;
  BeaconCertificate next = current.beacon;
  next.generation = current.beacon.generation + 1;
  next.publicKey = makeKeyPair().publicKey;
  next.cutoverHeight = BeaconCertificate::kNoCutover;
  next.cutoverHash.clear();
  const std::string good(32, 'a');
  const std::vector<std::function<void(BeaconCertificate&)>> bad = {
      [&](auto& c) {
        c.seedAnchor = good.substr(0, 31);
        c.seedChainLength = 10;
      },
      [&](auto& c) {
        c.seedAnchor = good;
        c.seedChainLength = 0;
      },
      [&](auto& c) {
        c.seedAnchor = good;
        c.seedChainLength = consensus::kMaxBeaconSeedChainLength + 1;
      },
  };
  for (const auto& change : bad) {
    BeaconCertificate cert = current.beacon;
    change(cert);
    genesis.beacon = cert;
    EXPECT_FALSE(chain_tx::validateGenesisAuthority(genesis, adminWallet, "test-net").isOk());
    BeaconCertificate offered = next;
    change(offered);
    EXPECT_FALSE(
        chain_tx::validateNextBeaconCertificate(offered, current, adminWallet, "test-net", std::nullopt).isOk());
  }
  BeaconCertificate ok = next;
  ok.seedAnchor = good;
  ok.seedChainLength = consensus::kMaxBeaconSeedChainLength;
  EXPECT_TRUE(chain_tx::validateNextBeaconCertificate(ok, current, adminWallet, "test-net", std::nullopt).isOk());
}

TEST(BeaconCertificateTest, AnEmptyAnchorIsValid) {
  const auto admin = makeKeyPair();
  Client::Wallet adminWallet;
  adminWallet.publicKeys = {admin.publicKey};
  Chain::ChainAuthority authority = makeTestAuthority("test-net");
  authority.beacon.seedAnchor.clear();
  authority.beacon.seedAnchorEpoch = 5;
  authority.beacon.seedChainLength = 0;
  EXPECT_TRUE(chain_tx::validateGenesisAuthority(authority, adminWallet, "test-net").isOk());
}

// The genesis record must carry a valid authority; a valid one is in force afterwards.
TEST(ChainTest, Genesis_SetsTheAuthorityAndRefusesAnInvalidOne) {
  auto genesisKey = makeKeyPair();
  auto feeKey = makeKeyPair();
  auto reserveKey = makeKeyPair();
  auto recycleKey = makeKeyPair();
  Chain::BlockChainConfig chainConfig = makeChainConfig(1000);

  for (const auto& tweak : std::vector<std::function<void(Chain::GenesisAccountMeta&)>>{
           [](auto& gm) { gm.authority = {}; },
           [&](auto& gm) { gm.authority.recovery.publicKeys = {genesisKey.publicKey}; },
       }) {
    Chain refuser;
    Ledger::ChainNode bad =
        buildUnsealedGenesis(chainConfig, genesisKey, feeKey, reserveKey, recycleKey, nullptr, nullptr, tweak);
    EXPECT_FALSE(refuser.sealBlock(bad).isOk());
    EXPECT_FALSE(refuser.getAuthority().has_value());
  }

  Chain validator;
  makeGenesisBlock(validator, chainConfig, genesisKey, feeKey, reserveKey, recycleKey);
  auto authority = validator.getAuthority();
  ASSERT_TRUE(authority.has_value());
  EXPECT_EQ(authority->beacon.generation, 1u);
  EXPECT_EQ(authority->beacon.networkId, chainConfig.networkId);
  EXPECT_EQ(authority->recovery.publicKeys.size(), 1u);
}

TEST(ChainTest, AddBlock_FailsOnGenesisHashMismatch) {
  Chain validator;

  auto genesisKey = makeKeyPair();
  auto feeKey = makeKeyPair();
  auto reserveKey = makeKeyPair();
  auto recycleKey = makeKeyPair();
  Chain::BlockChainConfig chainConfig = makeChainConfig(1000);

  Ledger::ChainNode genesis = makeGenesisBlock(validator, chainConfig, genesisKey, feeKey, reserveKey, recycleKey);
  // sealBlock already applied tip state; corrupting hash must not commit.
  genesis.hash = "bad-hash";

  auto result = validator.addBlock(genesis);
  EXPECT_TRUE(result.isError());
  EXPECT_NE(result.error().message.find("uncommitted sealed block"), std::string::npos);
}

TEST(ChainTest, AddBlock_AddsValidGenesisBlock) {
  Chain validator;

  auto genesisKey = makeKeyPair();
  auto feeKey = makeKeyPair();
  auto reserveKey = makeKeyPair();
  auto recycleKey = makeKeyPair();
  Chain::BlockChainConfig chainConfig = makeChainConfig(1000);

  consensus::SlotCommittee::Config consensusConfig;
  consensusConfig.genesisTime = 0;
  consensusConfig.timeOffsetMs = 0;
  consensusConfig.slotDuration = 1;
  consensusConfig.slotsPerEpoch = 10;
  validator.initConsensus(consensusConfig);

  std::filesystem::path tempDir = pp::ledger::test::uniqueTempPath("pp-ledger-chain-test");
  std::error_code ec;
  std::filesystem::remove_all(tempDir, ec);
  ASSERT_FALSE(ec);

  Ledger::InitConfig ledgerConfig;
  ledgerConfig.workDir = tempDir.string();
  ledgerConfig.startingBlockId = 0;
  auto initResult = validator.initLedger(ledgerConfig);
  ASSERT_TRUE(initResult.isOk());

  Ledger::ChainNode genesis = makeGenesisBlock(validator, chainConfig, genesisKey, feeKey, reserveKey, recycleKey);

  auto result = validator.addBlock(genesis);
  EXPECT_TRUE(result.isOk());
  EXPECT_EQ(validator.getNextBlockId(), 1u);

  std::filesystem::remove_all(tempDir, ec);
}

// CONFIG_GET serves this: what tools build transactions and config updates from.
TEST(ChainTest, TheGenesisMetaInForceIsTheConfigAdminKeysAndAuthority) {
  Chain validator;
  EXPECT_FALSE(validator.genesisMetaInForce()); // nothing loaded yet

  auto genesisKey = makeKeyPair();
  auto feeKey = makeKeyPair();
  auto reserveKey = makeKeyPair();
  auto recycleKey = makeKeyPair();
  Chain::BlockChainConfig chainConfig = makeChainConfig(1000);
  consensus::SlotCommittee::Config consensusConfig;
  consensusConfig.slotDuration = 1;
  consensusConfig.slotsPerEpoch = 10;
  validator.initConsensus(consensusConfig);
  std::filesystem::path tempDir = pp::ledger::test::uniqueTempPath("pp-ledger-chain-meta-test");
  std::error_code ec;
  std::filesystem::remove_all(tempDir, ec);
  Ledger::InitConfig ledgerConfig;
  ledgerConfig.workDir = tempDir.string();
  ASSERT_TRUE(validator.initLedger(ledgerConfig).isOk());
  ASSERT_TRUE(
      validator.addBlock(makeGenesisBlock(validator, chainConfig, genesisKey, feeKey, reserveKey, recycleKey)).isOk());

  auto meta = validator.genesisMetaInForce();
  ASSERT_TRUE(meta.isOk()) << meta.error().message;
  EXPECT_EQ(meta.value().config.networkId, chainConfig.networkId);
  EXPECT_EQ(meta.value().config.minFeeCoefficients, chainConfig.minFeeCoefficients);
  EXPECT_FALSE(meta.value().hasPending);
  EXPECT_EQ(meta.value().genesis.wallet.publicKeys, std::vector<std::string>{genesisKey.publicKey});
  EXPECT_EQ(meta.value().authority, validator.getAuthority().value());

  // The fee tools compute is the chain's.
  Ledger::TxDefault transfer;
  transfer.fromWalletId = AccountBuffer::ID_RESERVE;
  transfer.toWalletId = AccountBuffer::ID_FEE;
  transfer.amount = 1;
  auto toolFee = minimumFeeFor(meta.value().config, Ledger::TypedTx(transfer));
  auto chainFee = validator.calculateMinimumFeeForTransaction(meta.value().config, Ledger::TypedTx(transfer));
  ASSERT_TRUE(toolFee.isOk());
  ASSERT_TRUE(chainFee.isOk());
  EXPECT_EQ(toolFee.value(), chainFee.value());

  // A new account after genesis also pays the flat newAccountFee; genesis records do not.
  Chain::BlockChainConfig withFlat = meta.value().config;
  withFlat.newAccountFee = 50;
  Ledger::TxNewUser created;
  created.fromWalletId = AccountBuffer::ID_REGISTRAR;
  created.toWalletId = AccountBuffer::ID_FIRST_ISSUED + 1;
  auto metaOnly = minimumFeeFor(withFlat, Ledger::TypedTx(created), /*afterGenesis=*/false);
  auto full = minimumFeeFor(withFlat, Ledger::TypedTx(created));
  ASSERT_TRUE(metaOnly.isOk());
  ASSERT_TRUE(full.isOk());
  EXPECT_EQ(full.value(), metaOnly.value() + 50);

  std::filesystem::remove_all(tempDir, ec);
}

// The default config a plan starts from (pp-beacon --init, the Genesis app) passes the chain's rules.
TEST(ChainTest, TheDefaultGenesisConfigIsValid) {
  const auto config = chain_genesis::defaultConfig("test-net");
  EXPECT_EQ(config.networkId, "test-net");
  EXPECT_TRUE(chain_tx::validateLivenessSettings(config).isOk());
  EXPECT_TRUE(chain_tx::validateBlockLimits(config).isOk());
  EXPECT_EQ(config.maxIssuancePerEpoch, 0u); // no minting until a config update allows it
  // A heartbeat about every 5 minutes (projects/finality FN011): 43 slots of 7 s, rounded up, never past an epoch.
  EXPECT_EQ(config.heartbeatSlots, 43u);
  EXPECT_LT(config.heartbeatSlots * config.slotDuration, chain_tx::kMinFinalitySeconds);
  EXPECT_EQ(chain_genesis::defaults::heartbeatSlots(5, 100), 60u);
  EXPECT_EQ(chain_genesis::defaults::heartbeatSlots(5, 50), 50u) << "an epoch shorter than 5 minutes";
  EXPECT_EQ(chain_genesis::defaults::heartbeatSlots(600, 100), 1u) << "a slot longer than 5 minutes";
  EXPECT_GE(chain_genesis::defaultRecoveryDelayEpochs(config), 1u);
  EXPECT_EQ(chain_genesis::defaultMinerStake(0), 0u);
  EXPECT_EQ(chain_genesis::defaultMinerStake(2), AccountBuffer::INITIAL_TOKEN_SUPPLY / 10 / 2);
}

TEST(ChainTest, FindTransactionsByWalletId_ReturnsEmptyWhenChainHasNoBlocks) {
  Chain validator;

  consensus::SlotCommittee::Config consensusConfig;
  consensusConfig.genesisTime = 0;
  consensusConfig.timeOffsetMs = 0;
  consensusConfig.slotDuration = 1;
  consensusConfig.slotsPerEpoch = 10;
  validator.initConsensus(consensusConfig);

  std::filesystem::path tempDir = pp::ledger::test::uniqueTempPath("pp-ledger-chain-test-findtx");
  std::error_code ec;
  std::filesystem::remove_all(tempDir, ec);
  ASSERT_FALSE(ec);

  Ledger::InitConfig ledgerConfig;
  ledgerConfig.workDir = tempDir.string();
  ledgerConfig.startingBlockId = 0;
  auto initResult = validator.initLedger(ledgerConfig);
  ASSERT_TRUE(initResult.isOk());
  ASSERT_EQ(validator.getNextBlockId(), 0u);

  uint64_t blockId = 0;
  auto result = validator.findTransactionsByWalletId(AccountBuffer::ID_GENESIS, blockId);
  ASSERT_TRUE(result.isOk());
  EXPECT_TRUE(result.value().empty());
  EXPECT_EQ(blockId, 0u);

  std::filesystem::remove_all(tempDir, ec);
}

TEST(ChainTest, FindTransactionsByWalletId_WhenStartBlockIdZero_ScansFromLatest) {
  Chain validator;

  auto genesisKey = makeKeyPair();
  auto feeKey = makeKeyPair();
  auto reserveKey = makeKeyPair();
  auto recycleKey = makeKeyPair();
  Chain::BlockChainConfig chainConfig = makeChainConfig(1000);

  consensus::SlotCommittee::Config consensusConfig;
  consensusConfig.genesisTime = 0;
  consensusConfig.timeOffsetMs = 0;
  consensusConfig.slotDuration = 1;
  consensusConfig.slotsPerEpoch = 10;
  validator.initConsensus(consensusConfig);

  std::filesystem::path tempDir = pp::ledger::test::uniqueTempPath("pp-ledger-chain-test-findtx");
  std::error_code ec;
  std::filesystem::remove_all(tempDir, ec);
  ASSERT_FALSE(ec);

  Ledger::InitConfig ledgerConfig;
  ledgerConfig.workDir = tempDir.string();
  ledgerConfig.startingBlockId = 0;
  auto initResult = validator.initLedger(ledgerConfig);
  ASSERT_TRUE(initResult.isOk());

  Ledger::ChainNode genesis = makeGenesisBlock(validator, chainConfig, genesisKey, feeKey, reserveKey, recycleKey);
  auto addResult = validator.addBlock(genesis);
  ASSERT_TRUE(addResult.isOk());

  uint64_t blockId = 0;
  auto result = validator.findTransactionsByWalletId(AccountBuffer::ID_GENESIS, blockId);
  ASSERT_TRUE(result.isOk());
  EXPECT_FALSE(result.value().empty());
  EXPECT_EQ(blockId, 0u);
  for (const auto& st : result.value()) {
    bool matches = false;
    switch (st.type) {
      case Ledger::T_DEFAULT: {
        auto txRoe = utl::binaryUnpack<Ledger::TxDefault>(st.data);
        ASSERT_TRUE(txRoe.isOk());
        const auto& tx = txRoe.value();
        matches = (tx.fromWalletId == AccountBuffer::ID_GENESIS || tx.toWalletId == AccountBuffer::ID_GENESIS);
        break;
      }
      case Ledger::T_GENESIS: {
        auto txRoe = utl::binaryUnpack<Ledger::TxGenesis>(st.data);
        ASSERT_TRUE(txRoe.isOk());
        matches = true;
        break;
      }
      case Ledger::T_NEW_USER: {
        auto txRoe = utl::binaryUnpack<Ledger::TxNewUser>(st.data);
        ASSERT_TRUE(txRoe.isOk());
        const auto& tx = txRoe.value();
        matches = (tx.fromWalletId == AccountBuffer::ID_GENESIS || tx.toWalletId == AccountBuffer::ID_GENESIS);
        break;
      }
      case Ledger::T_CONFIG: {
        auto txRoe = utl::binaryUnpack<Ledger::TxConfig>(st.data);
        ASSERT_TRUE(txRoe.isOk());
        matches = true;
        break;
      }
      case Ledger::T_USER_UPDATE: {
        auto txRoe = utl::binaryUnpack<Ledger::TxUserUpdate>(st.data);
        ASSERT_TRUE(txRoe.isOk());
        const auto& tx = txRoe.value();
        matches = (tx.walletId == AccountBuffer::ID_GENESIS);
        break;
      }
      case Ledger::T_RENEWAL: {
        auto txRoe = utl::binaryUnpack<Ledger::TxRenewal>(st.data);
        ASSERT_TRUE(txRoe.isOk());
        const auto& tx = txRoe.value();
        matches = (tx.walletId == AccountBuffer::ID_GENESIS);
        break;
      }
      case Ledger::T_END_USER: {
        auto txRoe = utl::binaryUnpack<Ledger::TxEndUser>(st.data);
        ASSERT_TRUE(txRoe.isOk());
        const auto& tx = txRoe.value();
        matches = (tx.walletId == AccountBuffer::ID_GENESIS);
        break;
      }
      default:
        break;
    }
    EXPECT_TRUE(matches);
  }

  std::filesystem::remove_all(tempDir, ec);
}

TEST(ChainTest, FindTransactionsByWalletId_ReturnsTransactionsInvolvingWallet) {
  Chain validator;

  auto genesisKey = makeKeyPair();
  auto feeKey = makeKeyPair();
  auto reserveKey = makeKeyPair();
  auto recycleKey = makeKeyPair();
  Chain::BlockChainConfig chainConfig = makeChainConfig(1000);

  consensus::SlotCommittee::Config consensusConfig;
  consensusConfig.genesisTime = 0;
  consensusConfig.timeOffsetMs = 0;
  consensusConfig.slotDuration = 1;
  consensusConfig.slotsPerEpoch = 10;
  validator.initConsensus(consensusConfig);

  std::filesystem::path tempDir = pp::ledger::test::uniqueTempPath("pp-ledger-chain-test-findtx");
  std::error_code ec;
  std::filesystem::remove_all(tempDir, ec);
  ASSERT_FALSE(ec);

  Ledger::InitConfig ledgerConfig;
  ledgerConfig.workDir = tempDir.string();
  ledgerConfig.startingBlockId = 0;
  auto initResult = validator.initLedger(ledgerConfig);
  ASSERT_TRUE(initResult.isOk());

  Ledger::ChainNode genesis = makeGenesisBlock(validator, chainConfig, genesisKey, feeKey, reserveKey, recycleKey);
  auto addResult = validator.addBlock(genesis);
  ASSERT_TRUE(addResult.isOk());

  uint64_t blockId = validator.getNextBlockId();
  ASSERT_GT(blockId, 0u);

  auto result = validator.findTransactionsByWalletId(AccountBuffer::ID_GENESIS, blockId);
  ASSERT_TRUE(result.isOk());
  const auto& txes = result.value();
  EXPECT_FALSE(txes.empty());
  for (const auto& st : txes) {
    bool matches = false;
    switch (st.type) {
      case Ledger::T_DEFAULT: {
        auto txRoe = utl::binaryUnpack<Ledger::TxDefault>(st.data);
        ASSERT_TRUE(txRoe.isOk());
        const auto& tx = txRoe.value();
        matches = (tx.fromWalletId == AccountBuffer::ID_GENESIS || tx.toWalletId == AccountBuffer::ID_GENESIS);
        break;
      }
      case Ledger::T_GENESIS: {
        auto txRoe = utl::binaryUnpack<Ledger::TxGenesis>(st.data);
        ASSERT_TRUE(txRoe.isOk());
        matches = true;
        break;
      }
      case Ledger::T_NEW_USER: {
        auto txRoe = utl::binaryUnpack<Ledger::TxNewUser>(st.data);
        ASSERT_TRUE(txRoe.isOk());
        const auto& tx = txRoe.value();
        matches = (tx.fromWalletId == AccountBuffer::ID_GENESIS || tx.toWalletId == AccountBuffer::ID_GENESIS);
        break;
      }
      case Ledger::T_CONFIG: {
        auto txRoe = utl::binaryUnpack<Ledger::TxConfig>(st.data);
        ASSERT_TRUE(txRoe.isOk());
        matches = true;
        break;
      }
      case Ledger::T_USER_UPDATE: {
        auto txRoe = utl::binaryUnpack<Ledger::TxUserUpdate>(st.data);
        ASSERT_TRUE(txRoe.isOk());
        const auto& tx = txRoe.value();
        matches = (tx.walletId == AccountBuffer::ID_GENESIS);
        break;
      }
      case Ledger::T_RENEWAL: {
        auto txRoe = utl::binaryUnpack<Ledger::TxRenewal>(st.data);
        ASSERT_TRUE(txRoe.isOk());
        const auto& tx = txRoe.value();
        matches = (tx.walletId == AccountBuffer::ID_GENESIS);
        break;
      }
      case Ledger::T_END_USER: {
        auto txRoe = utl::binaryUnpack<Ledger::TxEndUser>(st.data);
        ASSERT_TRUE(txRoe.isOk());
        const auto& tx = txRoe.value();
        matches = (tx.walletId == AccountBuffer::ID_GENESIS);
        break;
      }
      default:
        break;
    }
    EXPECT_TRUE(matches);
  }
  EXPECT_EQ(blockId, 0u);

  std::filesystem::remove_all(tempDir, ec);
}

TEST(ChainTest, FindTransactionsByWalletId_ReturnsEmptyForUnknownWallet) {
  Chain validator;

  auto genesisKey = makeKeyPair();
  auto feeKey = makeKeyPair();
  auto reserveKey = makeKeyPair();
  auto recycleKey = makeKeyPair();
  Chain::BlockChainConfig chainConfig = makeChainConfig(1000);

  consensus::SlotCommittee::Config consensusConfig;
  consensusConfig.genesisTime = 0;
  consensusConfig.timeOffsetMs = 0;
  consensusConfig.slotDuration = 1;
  consensusConfig.slotsPerEpoch = 10;
  validator.initConsensus(consensusConfig);

  std::filesystem::path tempDir = pp::ledger::test::uniqueTempPath("pp-ledger-chain-test-findtx");
  std::error_code ec;
  std::filesystem::remove_all(tempDir, ec);
  ASSERT_FALSE(ec);

  Ledger::InitConfig ledgerConfig;
  ledgerConfig.workDir = tempDir.string();
  ledgerConfig.startingBlockId = 0;
  auto initResult = validator.initLedger(ledgerConfig);
  ASSERT_TRUE(initResult.isOk());

  Ledger::ChainNode genesis = makeGenesisBlock(validator, chainConfig, genesisKey, feeKey, reserveKey, recycleKey);
  auto addResult = validator.addBlock(genesis);
  ASSERT_TRUE(addResult.isOk());

  constexpr uint64_t unknownWalletId = 9999;
  uint64_t blockId = validator.getNextBlockId();
  auto result = validator.findTransactionsByWalletId(unknownWalletId, blockId);
  ASSERT_TRUE(result.isOk());
  EXPECT_TRUE(result.value().empty());
  EXPECT_EQ(blockId, 0u);

  std::filesystem::remove_all(tempDir, ec);
}

TEST(ChainTest, FindTransactionsByWalletId_ClampsBlockIdToNextBlockId) {
  Chain validator;

  auto genesisKey = makeKeyPair();
  auto feeKey = makeKeyPair();
  auto reserveKey = makeKeyPair();
  auto recycleKey = makeKeyPair();
  Chain::BlockChainConfig chainConfig = makeChainConfig(1000);

  consensus::SlotCommittee::Config consensusConfig;
  consensusConfig.genesisTime = 0;
  consensusConfig.timeOffsetMs = 0;
  consensusConfig.slotDuration = 1;
  consensusConfig.slotsPerEpoch = 10;
  validator.initConsensus(consensusConfig);

  std::filesystem::path tempDir = pp::ledger::test::uniqueTempPath("pp-ledger-chain-test-findtx");
  std::error_code ec;
  std::filesystem::remove_all(tempDir, ec);
  ASSERT_FALSE(ec);

  Ledger::InitConfig ledgerConfig;
  ledgerConfig.workDir = tempDir.string();
  ledgerConfig.startingBlockId = 0;
  auto initResult = validator.initLedger(ledgerConfig);
  ASSERT_TRUE(initResult.isOk());

  Ledger::ChainNode genesis = makeGenesisBlock(validator, chainConfig, genesisKey, feeKey, reserveKey, recycleKey);
  auto addResult = validator.addBlock(genesis);
  ASSERT_TRUE(addResult.isOk());

  uint64_t nextBlockId = validator.getNextBlockId();
  uint64_t blockId = nextBlockId + 1000u;
  auto result = validator.findTransactionsByWalletId(AccountBuffer::ID_FEE, blockId);
  ASSERT_TRUE(result.isOk());
  EXPECT_GT(result.value().size(), 0u);
  EXPECT_EQ(blockId, 0u);

  std::filesystem::remove_all(tempDir, ec);
}

TEST(ChainTest, FindTransactionByIndex_ReturnsErrorWhenNoBlocks) {
  Chain validator;

  consensus::SlotCommittee::Config consensusConfig;
  consensusConfig.genesisTime = 0;
  consensusConfig.timeOffsetMs = 0;
  consensusConfig.slotDuration = 1;
  consensusConfig.slotsPerEpoch = 10;
  validator.initConsensus(consensusConfig);

  std::filesystem::path tempDir = pp::ledger::test::uniqueTempPath("pp-ledger-chain-test-gettx");
  std::error_code ec;
  std::filesystem::remove_all(tempDir, ec);
  ASSERT_FALSE(ec);

  Ledger::InitConfig ledgerConfig;
  ledgerConfig.workDir = tempDir.string();
  ledgerConfig.startingBlockId = 0;
  auto initResult = validator.initLedger(ledgerConfig);
  ASSERT_TRUE(initResult.isOk());
  ASSERT_EQ(validator.getNextBlockId(), 0u);

  auto result = validator.findTransactionByIndex(0);
  ASSERT_TRUE(result.isError());
  EXPECT_NE(result.error().message.find("No blocks"), std::string::npos);

  std::filesystem::remove_all(tempDir, ec);
}

TEST(ChainTest, FindTransactionByIndex_ReturnsErrorWhenIndexOutOfRange) {
  Chain validator;

  auto genesisKey = makeKeyPair();
  auto feeKey = makeKeyPair();
  auto reserveKey = makeKeyPair();
  auto recycleKey = makeKeyPair();
  Chain::BlockChainConfig chainConfig = makeChainConfig(1000);

  consensus::SlotCommittee::Config consensusConfig;
  consensusConfig.genesisTime = 0;
  consensusConfig.timeOffsetMs = 0;
  consensusConfig.slotDuration = 1;
  consensusConfig.slotsPerEpoch = 10;
  validator.initConsensus(consensusConfig);

  std::filesystem::path tempDir = pp::ledger::test::uniqueTempPath("pp-ledger-chain-test-gettx");
  std::error_code ec;
  std::filesystem::remove_all(tempDir, ec);
  ASSERT_FALSE(ec);

  Ledger::InitConfig ledgerConfig;
  ledgerConfig.workDir = tempDir.string();
  ledgerConfig.startingBlockId = 0;
  auto initResult = validator.initLedger(ledgerConfig);
  ASSERT_TRUE(initResult.isOk());

  Ledger::ChainNode genesis = makeGenesisBlock(validator, chainConfig, genesisKey, feeKey, reserveKey, recycleKey);
  auto addResult = validator.addBlock(genesis);
  ASSERT_TRUE(addResult.isOk());

  // Indices 0..n-1 are genesis transactions; index n is out of range.
  auto result = validator.findTransactionByIndex(genesis.block.records.size());
  ASSERT_TRUE(result.isError());
  EXPECT_EQ(result.error().code, Chain::E_INVALID_ARGUMENT);
  EXPECT_NE(result.error().message.find("out of range"), std::string::npos);

  std::filesystem::remove_all(tempDir, ec);
}

TEST(ChainTest, FindTransactionByIndex_ReturnsCorrectTransactionInGenesisBlock) {
  Chain validator;

  auto genesisKey = makeKeyPair();
  auto feeKey = makeKeyPair();
  auto reserveKey = makeKeyPair();
  auto recycleKey = makeKeyPair();
  Chain::BlockChainConfig chainConfig = makeChainConfig(1000);

  consensus::SlotCommittee::Config consensusConfig;
  consensusConfig.genesisTime = 0;
  consensusConfig.timeOffsetMs = 0;
  consensusConfig.slotDuration = 1;
  consensusConfig.slotsPerEpoch = 10;
  validator.initConsensus(consensusConfig);

  std::filesystem::path tempDir = pp::ledger::test::uniqueTempPath("pp-ledger-chain-test-gettx");
  std::error_code ec;
  std::filesystem::remove_all(tempDir, ec);
  ASSERT_FALSE(ec);

  Ledger::InitConfig ledgerConfig;
  ledgerConfig.workDir = tempDir.string();
  ledgerConfig.startingBlockId = 0;
  auto initResult = validator.initLedger(ledgerConfig);
  ASSERT_TRUE(initResult.isOk());

  Ledger::ChainNode genesis = makeGenesisBlock(validator, chainConfig, genesisKey, feeKey, reserveKey, recycleKey);
  auto addResult = validator.addBlock(genesis);
  ASSERT_TRUE(addResult.isOk());

  // Genesis block has 4 transactions at indices 0..3.
  for (size_t i = 0; i < genesis.block.records.size(); ++i) {
    auto result = validator.findTransactionByIndex(static_cast<uint64_t>(i));
    ASSERT_TRUE(result.isOk()) << "findTransactionByIndex(" << i << ") failed";
    EXPECT_EQ(result.value().type, genesis.block.records[i].type);

    auto unpackWallets = [&](uint16_t type, const std::string& data) -> std::pair<uint64_t, uint64_t> {
      switch (type) {
        case Ledger::T_DEFAULT: {
          auto txRoe = utl::binaryUnpack<Ledger::TxDefault>(data);
          EXPECT_TRUE(txRoe.isOk());
          if (!txRoe.isOk())
            return {0, 0};
          return {txRoe.value().fromWalletId, txRoe.value().toWalletId};
        }
        case Ledger::T_GENESIS: {
          auto txRoe = utl::binaryUnpack<Ledger::TxGenesis>(data);
          EXPECT_TRUE(txRoe.isOk());
          if (!txRoe.isOk())
            return {0, 0};
          return {AccountBuffer::ID_GENESIS, AccountBuffer::ID_GENESIS};
        }
        case Ledger::T_NEW_USER: {
          auto txRoe = utl::binaryUnpack<Ledger::TxNewUser>(data);
          EXPECT_TRUE(txRoe.isOk());
          if (!txRoe.isOk())
            return {0, 0};
          return {txRoe.value().fromWalletId, txRoe.value().toWalletId};
        }
        case Ledger::T_CONFIG: {
          auto txRoe = utl::binaryUnpack<Ledger::TxConfig>(data);
          EXPECT_TRUE(txRoe.isOk());
          if (!txRoe.isOk())
            return {0, 0};
          return {AccountBuffer::ID_GENESIS, AccountBuffer::ID_GENESIS};
        }
        case Ledger::T_USER_UPDATE: {
          auto txRoe = utl::binaryUnpack<Ledger::TxUserUpdate>(data);
          EXPECT_TRUE(txRoe.isOk());
          if (!txRoe.isOk())
            return {0, 0};
          return {txRoe.value().walletId, txRoe.value().walletId};
        }
        case Ledger::T_RENEWAL: {
          auto txRoe = utl::binaryUnpack<Ledger::TxRenewal>(data);
          EXPECT_TRUE(txRoe.isOk());
          if (!txRoe.isOk())
            return {0, 0};
          return {txRoe.value().walletId, txRoe.value().walletId};
        }
        case Ledger::T_END_USER: {
          auto txRoe = utl::binaryUnpack<Ledger::TxEndUser>(data);
          EXPECT_TRUE(txRoe.isOk());
          if (!txRoe.isOk())
            return {0, 0};
          return {txRoe.value().walletId, txRoe.value().walletId};
        }
        default:
          return {0, 0};
      }
    };

    const auto [gotFrom, gotTo] = unpackWallets(result.value().type, result.value().data);
    const auto [expFrom, expTo] = unpackWallets(genesis.block.records[i].type, genesis.block.records[i].data);
    EXPECT_EQ(gotFrom, expFrom);
    EXPECT_EQ(gotTo, expTo);
  }

  std::filesystem::remove_all(tempDir, ec);
}

// Regression: live tip admission must reject re-adding an already-committed
// block index, even when the resubmitted block is byte-for-byte the original
// (structurally valid) one. Without this, an old block could be replayed on
// top of the advanced tip and double-apply its transactions.
// Regression: a zero idempotentId used to skip cross-block replay
// protection entirely (chain_tx::checkIdempotency short-circuits on 0).
// Fund-moving tx types must now reject id 0 outright in Full mode.
TEST(ChainTest, AddBlock_RejectsDefaultTransferWithZeroIdempotentId) {
  Chain validator;

  auto genesisKey = makeKeyPair();
  auto feeKey = makeKeyPair();
  auto reserveKey = makeKeyPair();
  auto recycleKey = makeKeyPair();
  Chain::BlockChainConfig chainConfig = makeChainConfig(1000);

  consensus::SlotCommittee::Config consensusConfig;
  consensusConfig.genesisTime = 0;
  consensusConfig.timeOffsetMs = 0;
  consensusConfig.slotDuration = 5;
  consensusConfig.slotsPerEpoch = 10;
  validator.initConsensus(consensusConfig);

  std::filesystem::path tempDir = pp::ledger::test::uniqueTempPath("pp-ledger-chain-test-zero-idempotent-id");
  std::error_code ec;
  std::filesystem::remove_all(tempDir, ec);
  ASSERT_FALSE(ec);

  Ledger::InitConfig ledgerConfig;
  ledgerConfig.workDir = tempDir.string();
  ledgerConfig.startingBlockId = 0;
  auto initResult = validator.initLedger(ledgerConfig);
  ASSERT_TRUE(initResult.isOk());

  Ledger::ChainNode genesis = makeGenesisBlock(validator, chainConfig, genesisKey, feeKey, reserveKey, recycleKey);
  ASSERT_TRUE(validator.addBlock(genesis).isOk());

  Ledger::TxDefault tx;
  tx.tokenId = AccountBuffer::ID_GENESIS;
  tx.fromWalletId = AccountBuffer::ID_RESERVE;
  tx.toWalletId = AccountBuffer::ID_FEE;
  tx.amount = 100;
  tx.fee = 1;
  tx.idempotentId = 0; // must be rejected, not silently skip replay checks
  tx.validationTsMin = chainConfig.genesisTime;
  tx.validationTsMax = chainConfig.genesisTime + 3600;
  tx.meta.clear();
  Ledger::Record rec = makeRecord(Ledger::T_DEFAULT, tx, reserveKey);

  validator.refreshStakeholders();
  const uint64_t slot = genesis.block.slot + 1;
  const uint64_t epoch = validator.getEpochFromSlot(slot);
  ASSERT_TRUE(validator.ensureEpochSeed(epoch).isOk());
  auto leaderResult = validator.getSlotLeader(slot);
  ASSERT_TRUE(leaderResult.isOk());
  auto block1 = validator.linkNextBlock(genesis, slot, leaderResult.value(), validator.getSlotEndTime(slot), {rec});
  auto sealResult = validator.sealBlock(block1);
  ASSERT_FALSE(sealResult.isOk());
  EXPECT_NE(sealResult.error().message.find("idempotentId"), std::string::npos);

  std::filesystem::remove_all(tempDir, ec);
}

// Regression: a block's slot must strictly increase over its predecessor.
// validateBlockTiming only checked that the timestamp matched the block's
// own claimed slot, so a leader (or forged block) could reuse or rewind the
// slot number as long as it self-reported a matching timestamp.
TEST(ChainTest, Seal_RejectsNonIncreasingSlot) {
  Chain validator;

  auto genesisKey = makeKeyPair();
  auto feeKey = makeKeyPair();
  auto reserveKey = makeKeyPair();
  auto recycleKey = makeKeyPair();
  Chain::BlockChainConfig chainConfig = makeChainConfig(1000);

  consensus::SlotCommittee::Config consensusConfig;
  consensusConfig.genesisTime = 0;
  consensusConfig.timeOffsetMs = 0;
  consensusConfig.slotDuration = 5;
  consensusConfig.slotsPerEpoch = 10;
  validator.initConsensus(consensusConfig);

  std::filesystem::path tempDir = pp::ledger::test::uniqueTempPath("pp-ledger-chain-test-nonincreasing-slot");
  std::error_code ec;
  std::filesystem::remove_all(tempDir, ec);
  ASSERT_FALSE(ec);

  Ledger::InitConfig ledgerConfig;
  ledgerConfig.workDir = tempDir.string();
  ledgerConfig.startingBlockId = 0;
  ASSERT_TRUE(validator.initLedger(ledgerConfig).isOk());

  Ledger::ChainNode genesis = makeGenesisBlock(validator, chainConfig, genesisKey, feeKey, reserveKey, recycleKey);
  ASSERT_TRUE(validator.addBlock(genesis).isOk());

  // Non-empty so the heartbeat-lag policy doesn't also reject it.
  Ledger::TxDefault tx;
  tx.tokenId = AccountBuffer::ID_GENESIS;
  tx.fromWalletId = AccountBuffer::ID_RESERVE;
  tx.toWalletId = AccountBuffer::ID_FEE;
  tx.amount = 10;
  tx.fee = 1;
  tx.idempotentId = 1;
  tx.validationTsMin = chainConfig.genesisTime;
  tx.validationTsMax = chainConfig.genesisTime + 3600;
  tx.meta.clear();
  Ledger::Record rec = makeRecord(Ledger::T_DEFAULT, tx, reserveKey);

  validator.refreshStakeholders();
  Ledger::ChainNode block1 = makeNextBlock(validator, genesis, {rec});
  ASSERT_TRUE(validator.addBlock(block1).isOk());

  // Attempt a block2 that reuses block1's own slot instead of advancing.
  // Built manually (not via makeNextBlockAtSlot, which asserts seal
  // success). The slot check runs before seal applies anything.
  Ledger::TxDefault tx2;
  tx2.tokenId = AccountBuffer::ID_GENESIS;
  tx2.fromWalletId = AccountBuffer::ID_RESERVE;
  tx2.toWalletId = AccountBuffer::ID_FEE;
  tx2.amount = 10;
  tx2.fee = 1;
  tx2.idempotentId = 2;
  tx2.validationTsMin = chainConfig.genesisTime;
  tx2.validationTsMax = chainConfig.genesisTime + 3600;
  tx2.meta.clear();
  Ledger::Record rec2 = makeRecord(Ledger::T_DEFAULT, tx2, reserveKey);

  validator.refreshStakeholders();
  const uint64_t badSlot = block1.block.slot;
  const uint64_t epoch = validator.getEpochFromSlot(badSlot);
  ASSERT_TRUE(validator.ensureEpochSeed(epoch).isOk());
  auto leaderResult = validator.getSlotLeader(badSlot);
  ASSERT_TRUE(leaderResult.isOk());
  auto badBlock =
      validator.linkNextBlock(block1, badSlot, leaderResult.value(), validator.getSlotEndTime(badSlot), {rec2});
  auto reserveBefore = validator.getAccount(AccountBuffer::ID_RESERVE);
  ASSERT_TRUE(reserveBefore.isOk());
  auto sealResult = validator.sealBlock(badBlock);
  ASSERT_FALSE(sealResult.isOk());
  EXPECT_NE(sealResult.error().message.find("Invalid block slot"), std::string::npos);

  // Failed seal left no pending seal and no applied effects.
  auto reserveAfter = validator.getAccount(AccountBuffer::ID_RESERVE);
  ASSERT_TRUE(reserveAfter.isOk());
  EXPECT_EQ(reserveAfter.value().wallet.mBalances, reserveBefore.value().wallet.mBalances);
  Ledger::ChainNode next = makeNextBlockAtSlot(validator, block1, badSlot + 1, {rec2});
  auto addResult = validator.addBlock(next);
  ASSERT_TRUE(addResult.isOk()) << addResult.error().message;

  std::filesystem::remove_all(tempDir, ec);
}

// Regression: a block's slot must not be far beyond the local clock's
// current slot -- otherwise a block could claim an arbitrarily-future slot
// (with a self-consistent timestamp) and be accepted.
TEST(ChainTest, Seal_RejectsFarFutureSlot) {
  Chain validator;

  auto genesisKey = makeKeyPair();
  auto feeKey = makeKeyPair();
  auto reserveKey = makeKeyPair();
  auto recycleKey = makeKeyPair();
  Chain::BlockChainConfig chainConfig = makeChainConfig(1000);

  consensus::SlotCommittee::Config consensusConfig;
  consensusConfig.genesisTime = 0;
  consensusConfig.timeOffsetMs = 0;
  consensusConfig.slotDuration = 5;
  consensusConfig.slotsPerEpoch = 10;
  validator.initConsensus(consensusConfig);

  std::filesystem::path tempDir = pp::ledger::test::uniqueTempPath("pp-ledger-chain-test-far-future-slot");
  std::error_code ec;
  std::filesystem::remove_all(tempDir, ec);
  ASSERT_FALSE(ec);

  Ledger::InitConfig ledgerConfig;
  ledgerConfig.workDir = tempDir.string();
  ledgerConfig.startingBlockId = 0;
  ASSERT_TRUE(validator.initLedger(ledgerConfig).isOk());

  Ledger::ChainNode genesis = makeGenesisBlock(validator, chainConfig, genesisKey, feeKey, reserveKey, recycleKey);
  ASSERT_TRUE(validator.addBlock(genesis).isOk());

  // Pin the clock to slot 0's start so the check is deterministic, and stay
  // within epoch 0 (slotsPerEpoch=10) so genesis's epoch seed still covers
  // it -- only the future-slot bound is under test here.
  validator.setClockOverride(validator.getSlotStartTime(0));
  validator.refreshStakeholders();
  const uint64_t farFutureSlot = 5; // > currentSlot(0) + tolerance(2)
  // Built manually (not via makeNextBlockAtSlot, which asserts seal
  // success) since this seal is expected to fail.
  const uint64_t epoch = validator.getEpochFromSlot(farFutureSlot);
  ASSERT_TRUE(validator.ensureEpochSeed(epoch).isOk());
  auto leaderResult = validator.getSlotLeader(farFutureSlot);
  ASSERT_TRUE(leaderResult.isOk());
  auto badBlock = validator.linkNextBlock(genesis, farFutureSlot, leaderResult.value(),
                                          validator.getSlotEndTime(farFutureSlot), {});
  auto sealResult = validator.sealBlock(badBlock);
  ASSERT_FALSE(sealResult.isOk());
  EXPECT_NE(sealResult.error().message.find("too far in the future"), std::string::npos);

  std::filesystem::remove_all(tempDir, ec);
}

TEST(ChainTest, FutureSlotTolerance_IsMaxOfTwoSlotsAndFifteenSeconds) {
  EXPECT_EQ(chain_block::futureSlotToleranceSlots(0), 2u);
  EXPECT_EQ(chain_block::futureSlotToleranceSlots(1), 15u);
  EXPECT_EQ(chain_block::futureSlotToleranceSlots(5), 3u);
  EXPECT_EQ(chain_block::futureSlotToleranceSlots(4), 4u);
  EXPECT_EQ(chain_block::futureSlotToleranceSlots(10), 2u);
  EXPECT_EQ(chain_block::futureSlotToleranceSlots(60), 2u);
}

// Slot monotonicity is an arrival rule only: the structural layer used by
// ledger replay accepts a same-slot successor, checkBlockArrival rejects it.
TEST(ChainTest, SlotMonotonicity_ArrivalOnlyNotStructural) {
  std::filesystem::path tempDir = pp::ledger::test::uniqueTempPath("pp-ledger-chain-test-arrival");
  std::error_code ec;
  std::filesystem::remove_all(tempDir, ec);

  Ledger ledger;
  Ledger::InitConfig ledgerConfig;
  ledgerConfig.workDir = tempDir.string();
  ledgerConfig.startingBlockId = 0;
  ASSERT_TRUE(ledger.init(ledgerConfig).isOk());

  auto makeBlock = [](uint64_t index, uint64_t slot, const std::string& previousHash) {
    Ledger::ChainNode node;
    node.block.index = index;
    node.block.slot = slot;
    node.block.previousHash = previousHash;
    node.block.txRoot = chain_block::calculateTxRoot(node.block.records);
    node.hash = chain_block::calculateBlockHash(node.block);
    return node;
  };
  Ledger::ChainNode b0 = makeBlock(0, 0, utl::zeroHash());
  ASSERT_TRUE(ledger.addBlock(b0).isOk());
  Ledger::ChainNode b1 = makeBlock(1, 4, b0.hash);
  ASSERT_TRUE(ledger.addBlock(b1).isOk());
  Ledger::ChainNode sameSlot = makeBlock(2, 4, b1.hash);

  EXPECT_TRUE(chain_block::checkBlockStructural(sameSlot, ledger).isOk());

  consensus::SlotCommittee consensus;
  consensus::SlotCommittee::Config config;
  config.genesisTime = 0;
  config.slotDuration = 5;
  config.slotsPerEpoch = 10;
  consensus.init(config);
  consensus.setClockOverride(consensus.getSlotStartTime(4));
  auto arrival = chain_block::checkBlockArrival(sameSlot, ledger, consensus);
  ASSERT_FALSE(arrival.isOk());
  EXPECT_NE(arrival.error().message.find("Invalid block slot"), std::string::npos);
  EXPECT_TRUE(chain_block::checkBlockArrival(makeBlock(2, 5, b1.hash), ledger, consensus).isOk());

  std::filesystem::remove_all(tempDir, ec);
}

// Reload must not apply the future-slot bound: a node whose clock is behind
// the stored history (skew, restored backup) still loads its own ledger.
TEST(ChainTest, LoadFromLedger_IgnoresFutureSlotBound) {
  Chain validator;

  auto genesisKey = makeKeyPair();
  auto feeKey = makeKeyPair();
  auto reserveKey = makeKeyPair();
  auto recycleKey = makeKeyPair();
  Chain::BlockChainConfig chainConfig = makeChainConfig(1000);

  consensus::SlotCommittee::Config consensusConfig;
  consensusConfig.genesisTime = 0;
  consensusConfig.timeOffsetMs = 0;
  consensusConfig.slotDuration = 5;
  consensusConfig.slotsPerEpoch = 10;
  validator.initConsensus(consensusConfig);

  std::filesystem::path tempDir = pp::ledger::test::uniqueTempPath("pp-ledger-chain-test-reload-future");
  std::error_code ec;
  std::filesystem::remove_all(tempDir, ec);

  Ledger::InitConfig ledgerConfig;
  ledgerConfig.workDir = tempDir.string();
  ledgerConfig.startingBlockId = 0;
  ASSERT_TRUE(validator.initLedger(ledgerConfig).isOk());
  validator.setLedgerCommitPolicy(Ledger::CommitPolicy::everyBlock()); // replayed by a second chain below

  Ledger::ChainNode genesis = makeGenesisBlock(validator, chainConfig, genesisKey, feeKey, reserveKey, recycleKey);
  ASSERT_TRUE(validator.addBlock(genesis).isOk());

  Ledger::TxDefault tx;
  tx.tokenId = AccountBuffer::ID_GENESIS;
  tx.fromWalletId = AccountBuffer::ID_RESERVE;
  tx.toWalletId = AccountBuffer::ID_FEE;
  tx.amount = 10;
  tx.fee = 1;
  tx.idempotentId = 1;
  tx.validationTsMin = chainConfig.genesisTime;
  tx.validationTsMax = chainConfig.genesisTime + 3600;
  Ledger::Record rec = makeRecord(Ledger::T_DEFAULT, tx, reserveKey);

  const uint64_t slot = 5;
  const int64_t slot0Start = validator.getSlotStartTime(0);
  validator.setClockOverride(validator.getSlotStartTime(slot));
  validator.refreshStakeholders();
  Ledger::ChainNode block1 = makeNextBlockAtSlot(validator, genesis, slot, {rec});
  ASSERT_TRUE(validator.addBlock(block1).isOk());

  // Replay with the clock at slot 0: slot 5 > 0 + tolerance(3) for arrivals.
  Chain replay;
  replay.initConsensus(consensusConfig);
  replay.setClockOverride(slot0Start);
  ASSERT_TRUE(replay.mountLedger(tempDir.string()).isOk());
  auto loaded = replay.loadFromLedger(0);
  ASSERT_TRUE(loaded.isOk()) << loaded.error().message;
  EXPECT_EQ(loaded.value(), 2u);

  std::filesystem::remove_all(tempDir, ec);
}

// Regression: chain-generated renewals map to idempotentId == 0 and
// must stay exempt from the non-zero rule, or the first renewal-due block
// can never be produced and the chain stalls.
TEST(ChainTest, Renewal_ZeroIdempotentIdAccepted) {
  Chain producer;

  auto genesisKey = makeKeyPair();
  auto feeKey = makeKeyPair();
  auto reserveKey = makeKeyPair();
  auto recycleKey = makeKeyPair();
  Chain::BlockChainConfig chainConfig = makeChainConfig(0);
  chainConfig.checkpoint.minBlocks = 2;
  chainConfig.checkpoint.minAgeSeconds = 0;

  consensus::SlotCommittee::Config consensusConfig;
  consensusConfig.genesisTime = 0;
  consensusConfig.timeOffsetMs = 0;
  consensusConfig.slotDuration = 5;
  consensusConfig.slotsPerEpoch = 10;
  producer.initConsensus(consensusConfig);

  const auto tempDir = pp::ledger::test::uniqueTempPath("pp-ledger-chain-test-renewal");
  std::error_code ec;
  std::filesystem::remove_all(tempDir, ec);

  Ledger::InitConfig ledgerConfig;
  ledgerConfig.startingBlockId = 0;
  ledgerConfig.workDir = tempDir.string();
  ASSERT_TRUE(producer.initLedger(ledgerConfig).isOk());

  Ledger::ChainNode genesis = makeGenesisBlock(producer, chainConfig, genesisKey, feeKey, reserveKey, recycleKey);
  ASSERT_TRUE(producer.addBlock(genesis).isOk());

  Ledger::TxDefault tx;
  tx.tokenId = AccountBuffer::ID_GENESIS;
  tx.fromWalletId = AccountBuffer::ID_RESERVE;
  tx.toWalletId = AccountBuffer::ID_FEE;
  tx.amount = 10;
  tx.fee = 1;
  tx.idempotentId = 1;
  tx.validationTsMin = chainConfig.genesisTime;
  tx.validationTsMax = chainConfig.genesisTime + 3600;
  Ledger::Record rec = makeRecord(Ledger::T_DEFAULT, tx, reserveKey);

  producer.refreshStakeholders();
  Ledger::ChainNode block1 = makeNextBlock(producer, genesis, {rec});
  ASSERT_TRUE(producer.addBlock(block1).isOk());

  // minBlocks = 2: the genesis-era accounts are now due for renewal.
  const uint64_t slot2 = block1.block.slot + 1;
  auto renewals = producer.collectRenewals(slot2);
  ASSERT_TRUE(renewals.isOk()) << renewals.error().message;
  ASSERT_FALSE(renewals.value().empty());

  // Renewals are signed by the slot leader (as Miner::initSlotCache does).
  ASSERT_TRUE(producer.ensureEpochSeed(producer.getEpochFromSlot(slot2)).isOk());
  auto leader = producer.getSlotLeader(slot2);
  ASSERT_TRUE(leader.isOk());
  const std::map<uint64_t, const utl::MlDsaKeyPair*> keys = {{AccountBuffer::ID_GENESIS, &genesisKey},
                                                             {AccountBuffer::ID_FEE, &feeKey},
                                                             {AccountBuffer::ID_RESERVE, &reserveKey},
                                                             {AccountBuffer::ID_RECYCLE, &recycleKey},
                                                             {kTestMinerId, &reserveKey}};
  ASSERT_EQ(keys.count(leader.value()), 1u);

  // Same admission path the slot leader uses for renewals; block apply goes
  // through the same UserAccountUpsertBase flag. Genesis (own handler path,
  // fixture has a single key) and fee (self-paid fee) are not covered here.
  size_t userRenewals = 0;
  for (auto r : renewals.value()) {
    if (r.type != Ledger::T_RENEWAL) {
      continue;
    }
    auto renewal = utl::binaryUnpack<Ledger::TxRenewal>(r.data);
    ASSERT_TRUE(renewal.isOk());
    if (renewal.value().walletId == AccountBuffer::ID_GENESIS || renewal.value().walletId == AccountBuffer::ID_FEE) {
      continue;
    }
    auto sig = utl::mlDsaSign(keys.at(leader.value())->privateKey, r.signingMessage(producer.getNetworkId()));
    ASSERT_TRUE(sig.isOk());
    r.signatures.push_back(sig.value());
    AccountBuffer scratch;
    auto added = producer.addBufferTransaction(scratch, r, leader.value());
    EXPECT_TRUE(added.isOk()) << added.error().message;
    ++userRenewals;
  }
  EXPECT_GT(userRenewals, 0u);

  std::filesystem::remove_all(tempDir, ec);
}

// The records a slot leader signs in its place (renewals) are signed as its blocks are: by its producer
// key once it has one, and no longer by its account's keys.
TEST(ChainTest, ALeaderWithAProducerKeySignsItsRenewalsWithIt) {
  Chain producer;
  auto genesisKey = makeKeyPair();
  auto feeKey = makeKeyPair();
  auto reserveKey = makeKeyPair(); // the genesis miner's account key too (the fixture's default)
  auto recycleKey = makeKeyPair();
  const auto hot = makeKeyPair();
  Chain::BlockChainConfig chainConfig = makeChainConfig(0);
  chainConfig.checkpoint.minBlocks = 2;
  chainConfig.checkpoint.minAgeSeconds = 0;

  consensus::SlotCommittee::Config consensusConfig;
  consensusConfig.genesisTime = 0;
  consensusConfig.timeOffsetMs = 0;
  consensusConfig.slotDuration = 5;
  consensusConfig.slotsPerEpoch = 10;
  producer.initConsensus(consensusConfig);

  const auto tempDir = pp::ledger::test::uniqueTempPath("pp-ledger-chain-test-producer-renewal");
  std::error_code ec;
  std::filesystem::remove_all(tempDir, ec);
  Ledger::InitConfig ledgerConfig;
  ledgerConfig.startingBlockId = 0;
  ledgerConfig.workDir = tempDir.string();
  ASSERT_TRUE(producer.initLedger(ledgerConfig).isOk());

  Ledger::ChainNode genesis = makeGenesisBlock(producer, chainConfig, genesisKey, feeKey, reserveKey, recycleKey);
  ASSERT_TRUE(producer.addBlock(genesis).isOk());

  Ledger::TxMinerProducerKey pk;
  pk.walletId = kTestMinerId;
  pk.producerKey = hot.publicKey;
  pk.fee = 1;
  pk.idempotentId = 1;
  pk.validationTsMin = chainConfig.genesisTime;
  pk.validationTsMax = chainConfig.genesisTime + 3600;
  producer.refreshStakeholders();
  Ledger::ChainNode block1 = makeNextBlock(
      producer, genesis, {makeRecord(Ledger::T_MINER_PRODUCER_KEY, pk, reserveKey, producer.getNetworkId())});
  ASSERT_TRUE(producer.addBlock(block1).isOk());
  ASSERT_EQ(producer.getAccount(kTestMinerId).value().wallet.miner.producerKey, hot.publicKey);

  const uint64_t slot2 = block1.block.slot + 1;
  auto renewals = producer.collectRenewals(slot2);
  ASSERT_TRUE(renewals.isOk()) << renewals.error().message;
  ASSERT_TRUE(producer.ensureEpochSeed(producer.getEpochFromSlot(slot2)).isOk());
  auto leader = producer.getSlotLeader(slot2);
  ASSERT_TRUE(leader.isOk());
  ASSERT_EQ(leader.value(), kTestMinerId);

  size_t checked = 0;
  for (const auto& due : renewals.value()) {
    if (due.type != Ledger::T_RENEWAL) {
      continue;
    }
    auto renewal = utl::binaryUnpack<Ledger::TxRenewal>(due.data);
    ASSERT_TRUE(renewal.isOk());
    if (renewal.value().walletId == AccountBuffer::ID_GENESIS || renewal.value().walletId == AccountBuffer::ID_FEE) {
      continue; // own handler paths (see Renewal_ZeroIdempotentIdAccepted)
    }
    for (const utl::MlDsaKeyPair* key : {static_cast<const utl::MlDsaKeyPair*>(&reserveKey), &hot}) {
      Ledger::Record r = due;
      r.signatures = {utl::mlDsaSign(key->privateKey, r.signingMessage(producer.getNetworkId())).value()};
      AccountBuffer scratch;
      auto added = producer.addBufferTransaction(scratch, r, leader.value());
      if (key == &hot) {
        EXPECT_TRUE(added.isOk()) << "the producer key signs: " << added.error().message;
      } else {
        EXPECT_FALSE(added.isOk()) << "the account's key no longer signs for the leader";
      }
    }
    ++checked;
  }
  EXPECT_GT(checked, 0u);
  std::filesystem::remove_all(tempDir, ec);
}

// A renewal is signed by the slot leader, not the account. The leader re-records a due account for
// the chain's renewal fee and nothing else: not a higher fee, not one the account cannot cover, not an
// account that is not due (before the first cutoff, or renewed already).
TEST(ChainTest, ALeaderRenewsOnlyDueAccountsForTheirRenewalFee) {
  auto genesisKey = makeKeyPair();
  auto feeKey = makeKeyPair();
  auto reserveKey = makeKeyPair();
  auto recycleKey = makeKeyPair();
  const std::map<uint64_t, const utl::MlDsaKeyPair*> keys = {{AccountBuffer::ID_GENESIS, &genesisKey},
                                                             {AccountBuffer::ID_FEE, &feeKey},
                                                             {AccountBuffer::ID_RESERVE, &reserveKey},
                                                             {AccountBuffer::ID_RECYCLE, &recycleKey},
                                                             {kTestMinerId, &reserveKey}};
  // Removed after the chains close (declared before them): Windows keeps open files.
  struct Dirs {
    std::vector<std::filesystem::path> paths;
    ~Dirs() {
      for (const auto& p : paths) {
        std::error_code ec;
        std::filesystem::remove_all(p, ec);
      }
    }
  } dirs;
  struct Net {
    Chain chain;
    std::filesystem::path dir;
    Ledger::ChainNode tip;
  };
  // Genesis and one transfer; accounts last written before block `minBlocks - 1` are then due.
  auto open = [&](Net& net, uint64_t minBlocks) {
    Chain::BlockChainConfig config = makeChainConfig(0);
    config.checkpoint.minBlocks = minBlocks;
    config.checkpoint.minAgeSeconds = 0;
    consensus::SlotCommittee::Config consensusConfig;
    consensusConfig.slotDuration = 5;
    consensusConfig.slotsPerEpoch = 10;
    net.chain.initConsensus(consensusConfig);
    net.dir = pp::ledger::test::uniqueTempPath("pp-ledger-chain-test-renewal-fee-" + std::to_string(minBlocks));
    std::filesystem::remove_all(net.dir); // a run before this one's
    dirs.paths.push_back(net.dir);
    Ledger::InitConfig ledgerConfig;
    ledgerConfig.workDir = net.dir.string();
    ASSERT_TRUE(net.chain.initLedger(ledgerConfig).isOk());
    net.tip = makeGenesisBlock(net.chain, config, genesisKey, feeKey, reserveKey, recycleKey);
    ASSERT_TRUE(net.chain.addBlock(net.tip).isOk());
    Ledger::TxDefault tx;
    tx.tokenId = AccountBuffer::ID_GENESIS;
    tx.fromWalletId = AccountBuffer::ID_RESERVE;
    tx.toWalletId = AccountBuffer::ID_FEE;
    tx.amount = 10;
    tx.fee = 1;
    tx.idempotentId = 1;
    tx.validationTsMax = 3600;
    net.chain.refreshStakeholders();
    net.tip = makeNextBlock(net.chain, net.tip, {makeRecord(Ledger::T_DEFAULT, tx, reserveKey)});
    ASSERT_TRUE(net.chain.addBlock(net.tip).isOk());
  };
  auto signedBy = [&](Chain& chain, uint64_t slot, Ledger::Record r) {
    EXPECT_TRUE(chain.ensureEpochSeed(chain.getEpochFromSlot(slot)).isOk());
    const auto& key = *keys.at(chain.getSlotLeader(slot).value());
    r.signatures = {utl::mlDsaSign(key.privateKey, r.signingMessage(chain.getNetworkId())).value()};
    return r;
  };
  // The block at `slot` holding `records`: sealed, or why not.
  auto seal = [&](Net& net, uint64_t slot,
                  const std::vector<Ledger::Record>& records) -> Chain::Roe<Ledger::ChainNode> {
    net.chain.refreshStakeholders(slot);
    EXPECT_TRUE(net.chain.ensureEpochSeed(net.chain.getEpochFromSlot(slot)).isOk());
    auto block = net.chain.linkNextBlock(net.tip, slot, net.chain.getSlotLeader(slot).value(),
                                         net.chain.getSlotEndTime(slot), records);
    if (auto sealed = net.chain.sealBlock(block); !sealed) {
      return sealed.error();
    }
    return block;
  };

  Net net;
  open(net, 2);
  const uint64_t slot2 = net.tip.block.slot + 1;
  auto renewals = net.chain.collectRenewals(slot2);
  ASSERT_TRUE(renewals.isOk()) << renewals.error().message;
  std::optional<Ledger::Record> user;
  for (const auto& r : renewals.value()) {
    if (r.type == Ledger::T_RENEWAL && utl::binaryUnpack<Ledger::TxRenewal>(r.data).value().walletId == kTestMinerId) {
      user = r;
    }
  }
  ASSERT_TRUE(user.has_value()) << "the genesis miner's account is due";
  const auto due = utl::binaryUnpack<Ledger::TxRenewal>(user->data).value();
  ASSERT_GT(due.fee, 0u);
  const int64_t held = net.chain.getAccount(kTestMinerId).value().wallet.mBalances.at(AccountBuffer::ID_GENESIS);

  // The same renewal charging `fee`, carrying the balance that leaves.
  auto charging = [&](uint64_t fee) {
    Ledger::TxRenewal tx = due;
    Client::UserAccount carried;
    EXPECT_TRUE(carried.ltsFromString(tx.meta));
    carried.wallet.mBalances[AccountBuffer::ID_GENESIS] = held - static_cast<int64_t>(fee);
    tx.fee = fee;
    tx.meta = carried.ltsToString();
    Ledger::Record r = *user;
    r.data = utl::binaryPack(tx);
    return signedBy(net.chain, slot2, r);
  };
  const uint64_t leader = net.chain.getSlotLeader(slot2).value();
  {
    AccountBuffer draft;
    auto added = net.chain.addBufferTransaction(draft, charging(due.fee), leader);
    EXPECT_TRUE(added.isOk()) << added.error().message;
  }
  for (uint64_t fee : {due.fee + 1, static_cast<uint64_t>(held), static_cast<uint64_t>(held) + 5000}) {
    AccountBuffer draft;
    EXPECT_FALSE(net.chain.addBufferTransaction(draft, charging(fee), leader).isOk()) << "fee " << fee;
  }

  // The honest renewal commits (a block of renewals may leave others for later); the account is not
  // due again in the next block.
  auto block2 = seal(net, slot2, {signedBy(net.chain, slot2, *user)});
  ASSERT_TRUE(block2.isOk()) << block2.error().message;
  ASSERT_TRUE(net.chain.addBlock(block2.value()).isOk());
  net.tip = block2.value();
  const uint64_t slot3 = slot2 + 1;
  auto later = net.chain.collectRenewals(slot3);
  ASSERT_TRUE(later.isOk()) << later.error().message;
  for (const auto& r : later.value()) {
    if (r.type == Ledger::T_RENEWAL) {
      EXPECT_NE(utl::binaryUnpack<Ledger::TxRenewal>(r.data).value().walletId, kTestMinerId);
    }
  }
  Ledger::TxRenewal again = due;
  Client::UserAccount carried;
  ASSERT_TRUE(carried.ltsFromString(again.meta));
  carried.wallet = net.chain.getAccount(kTestMinerId).value().wallet; // as held now
  carried.wallet.mBalances[AccountBuffer::ID_GENESIS] -= static_cast<int64_t>(due.fee);
  again.meta = carried.ltsToString();
  Ledger::Record renewAgain = *user;
  renewAgain.data = utl::binaryPack(again);
  auto early = seal(net, slot3, {signedBy(net.chain, slot3, renewAgain)});
  ASSERT_FALSE(early.isOk()) << "renewed in the block before";
  EXPECT_NE(early.error().message.find("too early"), std::string::npos) << early.error().message;

  // Before the first cutoff nothing is due: the same renewal is refused there.
  Net young;
  open(young, 3);
  const uint64_t youngSlot = young.tip.block.slot + 1;
  auto none = young.chain.collectRenewals(youngSlot);
  ASSERT_TRUE(none.isOk()) << none.error().message;
  EXPECT_TRUE(none.value().empty());
  auto premature = seal(young, youngSlot, {signedBy(young.chain, youngSlot, *user)});
  ASSERT_FALSE(premature.isOk()) << "no account is due yet";
  EXPECT_NE(premature.error().message.find("too early"), std::string::npos) << premature.error().message;
}

// Regression: the recycle account (balance 0) used to get T_END_USER at its
// first renewal and be deleted, after which every write-off failed. System
// accounts (AccountIds::isSystemAccount) are never terminated and renew
// fee-free; validators enforce both.
TEST(ChainTest, SystemAccounts_RenewFeeFreeAndAreNeverTerminated) {
  Chain producer;
  auto genesisKey = makeKeyPair();
  auto feeKey = makeKeyPair();
  auto reserveKey = makeKeyPair();
  auto recycleKey = makeKeyPair();
  Chain::BlockChainConfig chainConfig = makeChainConfig(0);
  chainConfig.checkpoint.minBlocks = 2;
  chainConfig.checkpoint.minAgeSeconds = 0;
  consensus::SlotCommittee::Config consensusConfig;
  consensusConfig.genesisTime = 0;
  consensusConfig.timeOffsetMs = 0;
  consensusConfig.slotDuration = 5;
  consensusConfig.slotsPerEpoch = 10;
  producer.initConsensus(consensusConfig);

  const auto tempDir = pp::ledger::test::uniqueTempPath("pp-ledger-chain-test-system-accounts");
  std::error_code ec;
  std::filesystem::remove_all(tempDir, ec);
  Ledger::InitConfig ledgerConfig;
  ledgerConfig.startingBlockId = 0;
  ledgerConfig.workDir = tempDir.string();
  ASSERT_TRUE(producer.initLedger(ledgerConfig).isOk());

  Ledger::ChainNode genesis = makeGenesisBlock(producer, chainConfig, genesisKey, feeKey, reserveKey, recycleKey);
  ASSERT_TRUE(producer.addBlock(genesis).isOk());
  ASSERT_EQ(
      producer.getAccount(AccountBuffer::ID_RECYCLE).value().wallet.mBalances.count(AccountBuffer::ID_GENESIS) == 0 ||
          producer.getAccount(AccountBuffer::ID_RECYCLE).value().wallet.mBalances.at(AccountBuffer::ID_GENESIS) == 0,
      true); // recycle starts empty: it cannot pay a renewal fee

  Ledger::TxDefault tx;
  tx.tokenId = AccountBuffer::ID_GENESIS;
  tx.fromWalletId = AccountBuffer::ID_RESERVE;
  tx.toWalletId = AccountBuffer::ID_FEE;
  tx.amount = 10;
  tx.fee = 1;
  tx.idempotentId = 1;
  tx.validationTsMin = chainConfig.genesisTime;
  tx.validationTsMax = chainConfig.genesisTime + 3600;
  producer.refreshStakeholders();
  Ledger::ChainNode block1 = makeNextBlock(producer, genesis, {makeRecord(Ledger::T_DEFAULT, tx, reserveKey)});
  ASSERT_TRUE(producer.addBlock(block1).isOk());

  const uint64_t slot2 = block1.block.slot + 1;
  auto renewals = producer.collectRenewals(slot2);
  ASSERT_TRUE(renewals.isOk()) << renewals.error().message;
  ASSERT_TRUE(producer.ensureEpochSeed(producer.getEpochFromSlot(slot2)).isOk());
  auto leader = producer.getSlotLeader(slot2);
  ASSERT_TRUE(leader.isOk());
  const std::map<uint64_t, const utl::MlDsaKeyPair*> keys = {{AccountBuffer::ID_GENESIS, &genesisKey},
                                                             {AccountBuffer::ID_FEE, &feeKey},
                                                             {AccountBuffer::ID_RESERVE, &reserveKey},
                                                             {AccountBuffer::ID_RECYCLE, &recycleKey},
                                                             {kTestMinerId, &reserveKey}};
  const auto& leaderKey = *keys.at(leader.value());
  auto signByLeader = [&](Ledger::Record r) {
    r.signatures = {utl::mlDsaSign(leaderKey.privateKey, r.signingMessage(producer.getNetworkId())).value()};
    return r;
  };

  std::optional<Ledger::Record> recycleRenewal;
  for (const auto& r : renewals.value()) {
    ASSERT_NE(r.type, Ledger::T_END_USER) << "a system account must never be terminated";
    auto renewal = utl::binaryUnpack<Ledger::TxRenewal>(r.data);
    ASSERT_TRUE(renewal.isOk());
    if (renewal.value().walletId == AccountBuffer::ID_RECYCLE) {
      EXPECT_EQ(renewal.value().fee, 0u);
      recycleRenewal = signByLeader(r);
    }
  }
  ASSERT_TRUE(recycleRenewal.has_value());
  {
    AccountBuffer scratch;
    auto added = producer.addBufferTransaction(scratch, *recycleRenewal, leader.value());
    EXPECT_TRUE(added.isOk()) << added.error().message;
  }

  // Validators refuse: a fee on a system renewal, terminating a system
  // account, and creating a system-range id after genesis.
  {
    auto renewal = utl::binaryUnpack<Ledger::TxRenewal>(recycleRenewal->data).value();
    renewal.fee = 1;
    Ledger::Record charged = *recycleRenewal;
    charged.data = utl::binaryPack(renewal);
    AccountBuffer scratch;
    auto added = producer.addBufferTransaction(scratch, signByLeader(charged), leader.value());
    EXPECT_FALSE(added.isOk());
  }
  {
    Ledger::TxEndUser end;
    end.walletId = AccountBuffer::ID_RECYCLE;
    Ledger::Record r;
    r.type = Ledger::T_END_USER;
    r.data = utl::binaryPack(end);
    AccountBuffer scratch;
    auto added = producer.addBufferTransaction(scratch, signByLeader(r), leader.value());
    ASSERT_FALSE(added.isOk());
    EXPECT_NE(added.error().message.find("cannot be terminated"), std::string::npos) << added.error().message;
  }
  {
    Ledger::TxNewUser nu;
    nu.fromWalletId = AccountBuffer::ID_GENESIS;
    nu.toWalletId = 10; // system range
    nu.idempotentId = 7;
    const int64_t now = static_cast<int64_t>(std::time(nullptr)); // buffer admission checks wall time
    nu.validationTsMin = now - 60;
    nu.validationTsMax = now + 60;
    AccountBuffer scratch;
    auto added = producer.addBufferTransaction(
        scratch, makeRecord(Ledger::T_NEW_USER, nu, genesisKey, producer.getNetworkId()), leader.value());
    ASSERT_FALSE(added.isOk());
    EXPECT_NE(added.error().message.find("genesis block"), std::string::npos) << added.error().message;
  }

  // Fee-free system accounts renew before anything else in the block: other
  // records credit them (genesis renewal fee, write-offs), and each renewal
  // carries the committed balance the validator checks when it applies.
  {
    bool seenOther = false;
    for (const auto& r : renewals.value()) {
      const uint64_t id = utl::binaryUnpack<Ledger::TxRenewal>(r.data).value().walletId;
      const bool feeFreeSystem = AccountIds::isSystemAccount(id);
      EXPECT_FALSE(feeFreeSystem && seenOther) << "system account " << id << " renews after a crediting record";
      seenOther = seenOther || !feeFreeSystem;
    }
  }

  // Every system-account renewal in the set is fee-free (the full renewal
  // block needs a 3-key genesis account; smoke covers that path).
  for (const auto& r : renewals.value()) {
    auto renewal = utl::binaryUnpack<Ledger::TxRenewal>(r.data).value();
    // Genesis included: it issues the native token, so a fee would be minted.
    if (AccountIds::isSystemAccount(renewal.walletId)) {
      EXPECT_EQ(renewal.fee, 0u) << renewal.walletId;
    }
  }

  std::filesystem::remove_all(tempDir, ec);
}

TEST(ChainTest, AddBlock_RejectsReplayOfAlreadyCommittedIndex) {
  Chain validator;

  auto genesisKey = makeKeyPair();
  auto feeKey = makeKeyPair();
  auto reserveKey = makeKeyPair();
  auto recycleKey = makeKeyPair();
  Chain::BlockChainConfig chainConfig = makeChainConfig(1000);

  consensus::SlotCommittee::Config consensusConfig;
  consensusConfig.genesisTime = 0;
  consensusConfig.timeOffsetMs = 0;
  consensusConfig.slotDuration = 5;
  consensusConfig.slotsPerEpoch = 10;
  validator.initConsensus(consensusConfig);

  std::filesystem::path tempDir = pp::ledger::test::uniqueTempPath("pp-ledger-chain-test-replay-old-index");
  std::error_code ec;
  std::filesystem::remove_all(tempDir, ec);
  ASSERT_FALSE(ec);

  Ledger::InitConfig ledgerConfig;
  ledgerConfig.workDir = tempDir.string();
  ledgerConfig.startingBlockId = 0;
  auto initResult = validator.initLedger(ledgerConfig);
  ASSERT_TRUE(initResult.isOk());

  Ledger::ChainNode genesis = makeGenesisBlock(validator, chainConfig, genesisKey, feeKey, reserveKey, recycleKey);
  ASSERT_TRUE(validator.addBlock(genesis).isOk());

  // block1 moves funds from RESERVE to FEE.
  Ledger::TxDefault tx;
  tx.tokenId = AccountBuffer::ID_GENESIS;
  tx.fromWalletId = AccountBuffer::ID_RESERVE;
  tx.toWalletId = AccountBuffer::ID_FEE;
  tx.amount = 100;
  tx.fee = 1;
  tx.idempotentId = 7;
  tx.validationTsMin = chainConfig.genesisTime;
  tx.validationTsMax = chainConfig.genesisTime + 3600;
  tx.meta.clear();
  Ledger::Record rec = makeRecord(Ledger::T_DEFAULT, tx, reserveKey);

  validator.refreshStakeholders();
  Ledger::ChainNode block1 = makeNextBlock(validator, genesis, {rec});
  ASSERT_TRUE(validator.addBlock(block1).isOk());

  // Advance the tip past block1 with an unrelated non-empty block (heartbeat
  // policy would otherwise reject an empty block this soon after block1).
  Ledger::TxDefault tx2;
  tx2.tokenId = AccountBuffer::ID_GENESIS;
  tx2.fromWalletId = AccountBuffer::ID_RESERVE;
  tx2.toWalletId = AccountBuffer::ID_FEE;
  tx2.amount = 50;
  tx2.fee = 1;
  tx2.idempotentId = 8;
  tx2.validationTsMin = chainConfig.genesisTime;
  tx2.validationTsMax = chainConfig.genesisTime + 3600;
  tx2.meta.clear();
  Ledger::Record rec2 = makeRecord(Ledger::T_DEFAULT, tx2, reserveKey);

  validator.refreshStakeholders();
  Ledger::ChainNode block2 = makeNextBlock(validator, block1, {rec2});
  ASSERT_TRUE(validator.addBlock(block2).isOk());

  auto feeAfterBlock2 = validator.getAccount(AccountBuffer::ID_FEE);
  ASSERT_TRUE(feeAfterBlock2.isOk());
  const int64_t feeBalanceAfterBlock2 = feeAfterBlock2.value().wallet.mBalances.at(AccountBuffer::ID_GENESIS);

  // Resubmitting the already-committed block1 (index 1, tip is now at 2)
  // must be rejected outright, not re-applied on top of the current tip.
  auto replayResult = validator.addBlock(block1);
  ASSERT_FALSE(replayResult.isOk());
  EXPECT_NE(replayResult.error().message.find("Invalid block index"), std::string::npos);

  // block1's RESERVE->FEE transfer must not have been double-applied.
  auto feeAfterReplay = validator.getAccount(AccountBuffer::ID_FEE);
  ASSERT_TRUE(feeAfterReplay.isOk());
  EXPECT_EQ(feeAfterReplay.value().wallet.mBalances.at(AccountBuffer::ID_GENESIS), feeBalanceAfterBlock2);

  std::filesystem::remove_all(tempDir, ec);
}

TEST(ChainTest, ValidateIdempotencyRules_OnlyScansPreviousBlocksOnReplay) {
  Chain validator;

  auto genesisKey = makeKeyPair();
  auto feeKey = makeKeyPair();
  auto reserveKey = makeKeyPair();
  auto recycleKey = makeKeyPair();
  Chain::BlockChainConfig chainConfig = makeChainConfig(1000);

  consensus::SlotCommittee::Config consensusConfig;
  consensusConfig.genesisTime = 0;
  consensusConfig.timeOffsetMs = 0;
  consensusConfig.slotDuration = 5;
  consensusConfig.slotsPerEpoch = 10;
  validator.initConsensus(consensusConfig);

  std::filesystem::path tempDir = pp::ledger::test::uniqueTempPath("pp-ledger-chain-test-idempotency-replay");
  std::error_code ec;
  std::filesystem::remove_all(tempDir, ec);
  ASSERT_FALSE(ec);

  Ledger::InitConfig ledgerConfig;
  ledgerConfig.workDir = tempDir.string();
  ledgerConfig.startingBlockId = 0;
  auto initResult = validator.initLedger(ledgerConfig);
  ASSERT_TRUE(initResult.isOk());
  validator.setLedgerCommitPolicy(Ledger::CommitPolicy::everyBlock()); // replayed by a second chain below

  Ledger::ChainNode genesis = makeGenesisBlock(validator, chainConfig, genesisKey, feeKey, reserveKey, recycleKey);
  auto addGenesisResult = validator.addBlock(genesis);
  ASSERT_TRUE(addGenesisResult.isOk());

  // Create a normal block with a single idempotent transaction from RESERVE to FEE.
  Ledger::TxDefault tx;
  tx.tokenId = AccountBuffer::ID_GENESIS;
  tx.fromWalletId = AccountBuffer::ID_RESERVE;
  tx.toWalletId = AccountBuffer::ID_FEE;
  tx.amount = 0;
  tx.fee = 1; // Small non-zero fee; reserve account has ample balance.
  tx.idempotentId = 42;
  tx.validationTsMin = chainConfig.genesisTime;
  tx.validationTsMax = chainConfig.genesisTime + 3600;
  tx.meta.clear();
  Ledger::Record rec = makeRecord(Ledger::T_DEFAULT, tx, reserveKey);

  validator.refreshStakeholders();
  Ledger::ChainNode block1 = makeNextBlock(validator, genesis, {rec});
  auto addBlock1Result = validator.addBlock(block1);
  ASSERT_TRUE(addBlock1Result.isOk());

  // Now create a new validator instance and replay from the existing ledger.
  Chain replayValidator;

  consensus::SlotCommittee::Config consensusConfig2;
  consensusConfig2.genesisTime = 0;
  consensusConfig2.timeOffsetMs = 0;
  consensusConfig2.slotDuration = 5;
  consensusConfig2.slotsPerEpoch = 10;
  replayValidator.initConsensus(consensusConfig2);

  auto mountResult2 = replayValidator.mountLedger(tempDir.string());
  ASSERT_TRUE(mountResult2.isOk());

  auto loadResult = replayValidator.loadFromLedger(0);
  ASSERT_TRUE(loadResult.isOk()) << "loadFromLedger failed: " << loadResult.error().message;
  EXPECT_EQ(loadResult.value(), 2u); // genesis + one normal block

  std::filesystem::remove_all(tempDir, ec);
}

// Reproduces late joiner scenario: config not set (no T_GENESIS/T_CONFIG processed),
// checkpoint.currentId == checkpoint.lastId. collectRenewals must return empty, not error.
TEST(ChainTest, LateJoiner_CollectRenewals_WhenConfigNotSet_ReturnsEmpty) {
  Chain validator;

  // Minimal consensus: late joiner init with timeOffsetMs only (no genesis processed)
  consensus::SlotCommittee::Config consensusConfig;
  consensusConfig.genesisTime = 1000;
  consensusConfig.timeOffsetMs = 0;
  consensusConfig.slotDuration = 1;
  consensusConfig.slotsPerEpoch = 10;
  validator.initConsensus(consensusConfig);

  std::filesystem::path tempDir = pp::ledger::test::uniqueTempPath("pp-ledger-chain-test-late-joiner");
  std::error_code ec;
  std::filesystem::remove_all(tempDir, ec);
  ASSERT_FALSE(ec);

  // Ledger starting from checkpoint (e.g. 5) - no blocks in ledger yet
  Ledger::InitConfig ledgerConfig;
  ledgerConfig.workDir = tempDir.string();
  ledgerConfig.startingBlockId = 5;
  auto initResult = validator.initLedger(ledgerConfig);
  ASSERT_TRUE(initResult.isOk());

  // loadFromLedger(5): empty ledger, processes nothing, txContext_.optChainConfig stays unset
  auto loadResult = validator.loadFromLedger(5);
  ASSERT_TRUE(loadResult.isOk());
  EXPECT_EQ(loadResult.value(), 5u);

  EXPECT_FALSE(validator.isChainConfigReady());

  // collectRenewals must not fail with "Chain config not initialized"
  auto renewalsResult = validator.collectRenewals(0);
  ASSERT_TRUE(renewalsResult.isOk()) << "collectRenewals failed (late joiner config not set): "
                                     << (renewalsResult ? "" : renewalsResult.error().message);
  EXPECT_TRUE(renewalsResult.value().empty());

  std::filesystem::remove_all(tempDir, ec);
}

class ChainComposeTest : public ::testing::Test {
protected:
  void SetUp() override { harness_.SetUp(); }
  void TearDown() override { harness_.TearDown(); }
  ComposeHarness harness_;
};

// L-CONSENSUS-FORCE + L-SMOKE-L1 (in-process): forced leader block is accepted
// System accounts hold protocol funds (reserve holds nearly the whole supply)
// and never count as stake; the genesis miner is the committee.
TEST_F(ChainComposeTest, StakeExcludesSystemAccounts) {
  const auto stakeholders = harness_.producer.getStakeholders();
  ASSERT_EQ(stakeholders.size(), 1u);
  EXPECT_EQ(stakeholders.front().id, kTestMinerId);
  EXPECT_EQ(stakeholders.front().stake, static_cast<uint64_t>(kTestMinerStake));
}

// by producer (seal path) and by a peer (checkBlock Full path).
// load-resilience lr9: a node replaying its ledger at start reads it in linear time. Each epoch's seed
// was derived from a backward scan starting at the ledger's tip — the rest of the chain read again for
// every epoch, N^2 / epoch length block reads (here one epoch a block).
TEST(ChainReplayTest, ReplayReadsTheLedgerInLinearTime) {
  ComposeHarness harness;
  harness.SetUp([](Chain::BlockChainConfig& config) { config.checkpoint.minBlocks = 1'000'000'000; }); // no renewals
  struct TearDown {
    ComposeHarness& h;
    ~TearDown() { h.TearDown(); }
  } tearDown{harness};
  auto& producer = harness.producer;
  producer.setLedgerCommitPolicy(Ledger::CommitPolicy::everyBlock());
  constexpr uint64_t kBlocks = 200;
  Ledger::ChainNode tip = harness.genesis;
  for (uint64_t i = 0; i < kBlocks; ++i) {
    // Empty blocks a heartbeat apart: a new epoch each (10-slot epochs).
    tip = makeNextBlockAtSlot(producer, tip, tip.block.slot + producer.getHeartbeatSlots(), {});
    ASSERT_TRUE(producer.addBlock(tip).isOk());
  }
  Chain restarted;
  consensus::SlotCommittee::Config consensusConfig;
  consensusConfig.slotDuration = 5;
  consensusConfig.slotsPerEpoch = 10;
  restarted.initConsensus(consensusConfig);
  ASSERT_TRUE(restarted.mountLedger(harness.producerDir.string()).isOk());
  const uint64_t before = restarted.getLedgerBlockReadCount();
  auto loaded = restarted.loadFromLedger(0);
  ASSERT_TRUE(loaded.isOk()) << loaded.error().message;
  EXPECT_EQ(loaded.value(), kBlocks + 1);
  const uint64_t reads = restarted.getLedgerBlockReadCount() - before;
  EXPECT_LE(reads, 10 * (kBlocks + 1)) << "replay read " << reads << " blocks for " << kBlocks + 1;
}

TEST_F(ChainComposeTest, ForcedLeader_ProducerAndPeerAcceptTip) {
  auto& producer = harness_.producer;
  auto& peer = harness_.peer;

  // Empty body: use heartbeat threshold so seal/validate allow the empty.
  const uint64_t tipSlot = harness_.genesis.block.slot;
  const uint64_t slot = tipSlot + producer.getHeartbeatSlots();
  ASSERT_GE(slot, tipSlot + 1);
  const auto stakeholders = producer.getStakeholders();
  ASSERT_FALSE(stakeholders.empty());
  const uint64_t forced = stakeholders.front().id;

  producer.forceSlotLeader(slot, forced);
  peer.forceSlotLeader(slot, forced);
  // Pin clock inside the slot so timing checks on the peer unsealed path pass.
  producer.setClockOverride(producer.getSlotStartTime(slot));
  peer.setClockOverride(peer.getSlotStartTime(slot));

  Ledger::ChainNode block1 = makeNextBlockAtSlot(producer, harness_.genesis, slot, {});
  EXPECT_EQ(block1.block.slot, slot);
  EXPECT_EQ(block1.block.slotLeader, forced);
  ASSERT_TRUE(producer.addBlock(block1).isOk());

  // Peer did not seal — full checkBlock(Full) including slot-leader check.
  auto peerAdd = peer.addBlock(block1);
  ASSERT_TRUE(peerAdd.isOk()) << peerAdd.error().message;

  EXPECT_EQ(producer.getNextBlockId(), peer.getNextBlockId());
  auto tipP = producer.readLastBlock();
  auto tipQ = peer.readLastBlock();
  ASSERT_TRUE(tipP.isOk());
  ASSERT_TRUE(tipQ.isOk());
  EXPECT_EQ(tipP->hash, tipQ->hash);
  EXPECT_EQ(tipP->block.slotLeader, forced);
}

// L-CONSENSUS-WRONG-LEADER: unsealed addBlock rejects a forged slot leader.
TEST_F(ChainComposeTest, WrongLeader_UnsealedAddBlockRejected) {
  auto& producer = harness_.producer;

  // Slot at heartbeat threshold so empty-body policy does not fire first.
  const uint64_t tipSlot = harness_.genesis.block.slot;
  const uint64_t slot = tipSlot + producer.getHeartbeatSlots();
  const auto stakeholders = producer.getStakeholders();
  ASSERT_FALSE(stakeholders.empty());
  const uint64_t forced = stakeholders.front().id;
  const uint64_t wrong = (stakeholders.size() > 1) ? stakeholders.back().id : forced + 9999;
  ASSERT_NE(forced, wrong);

  producer.forceSlotLeader(slot, forced);
  producer.setClockOverride(producer.getSlotStartTime(slot));

  Ledger::ChainNode bad;
  bad.block.index = harness_.genesis.block.index + 1;
  bad.block.previousHash = harness_.genesis.hash;
  bad.block.slot = slot;
  bad.block.timestamp = producer.getSlotEndTime(slot);
  bad.block.slotLeader = wrong;
  bad.block.epoch = slot / 10; // slotsPerEpoch from harness config
  bad.block.txIndex = harness_.genesis.block.txIndex + harness_.genesis.block.records.size();
  bad.block.records = {};
  bad.block.txRoot = chain_block::calculateTxRoot(bad.block.records);
  bad.block.stakeSnapshotHash = chain_block::calculateStakeSnapshotHash(producer.getStakeholders());
  bad.block.committee = chain_block::toCommittee(producer.getStakeholders()); // it opens epoch 1
  ASSERT_TRUE(producer.ensureEpochSeed(bad.block.epoch).isOk());
  bad.block.epochSeed = producer.getEpochSeed();
  // Empty body: state unchanged; peer/producer tip root after genesis.
  // Hash must match header fields (including wrong leader) for validation to
  // reach the slot-leader check.
  auto tip = producer.readLastBlock();
  ASSERT_TRUE(tip.isOk());
  bad.block.stateRoot = tip->block.stateRoot;
  bad.hash = producer.calculateHash(bad.block);

  auto add = producer.addBlock(bad);
  ASSERT_TRUE(add.isError()) << "wrong leader must be rejected";
  // processNormalBlock maps checkBlock failures to E_BLOCK_VALIDATION.
  EXPECT_EQ(add.error().code, Chain::E_BLOCK_VALIDATION) << add.error().message;
  EXPECT_NE(add.error().message.find("slot leader"), std::string::npos) << add.error().message;
  EXPECT_EQ(producer.getNextBlockId(), harness_.genesis.block.index + 1);
}

namespace {

Ledger::Record makeReserveTransfer(const ComposeHarness& h, uint64_t amount, uint64_t idempotentId) {
  Ledger::TxDefault tx;
  tx.tokenId = AccountBuffer::ID_GENESIS;
  tx.fromWalletId = AccountBuffer::ID_RESERVE;
  tx.toWalletId = AccountBuffer::ID_FEE;
  tx.amount = amount;
  tx.fee = 1;
  tx.idempotentId = idempotentId;
  tx.validationTsMin = h.chainConfig.genesisTime;
  tx.validationTsMax = h.chainConfig.genesisTime + 3600;
  return makeRecord(Ledger::T_DEFAULT, tx, h.reserveKey, h.chainConfig.networkId);
}

int64_t reserveBalance(const Chain& chain) {
  auto acc = chain.getAccount(AccountBuffer::ID_RESERVE);
  return acc ? acc->wallet.mBalances.at(AccountBuffer::ID_GENESIS) : -1;
}

} // namespace

// A block with valid txs but a forged stateRoot is rejected without touching
// tip state; the honest block for the same height is still accepted.
TEST_F(ChainComposeTest, BadStateRoot_RejectedThenHonestBlockAccepted) {
  auto& producer = harness_.producer;
  auto& peer = harness_.peer;
  const uint64_t slot = harness_.genesis.block.slot + 1;
  const uint64_t leaderId = producer.getStakeholders().front().id;
  producer.forceSlotLeader(slot, leaderId);
  peer.forceSlotLeader(slot, leaderId);
  producer.setClockOverride(producer.getSlotStartTime(slot));
  peer.setClockOverride(peer.getSlotStartTime(slot));

  Ledger::ChainNode honest =
      makeNextBlockAtSlot(producer, harness_.genesis, slot, {makeReserveTransfer(harness_, 100, 1)});
  ASSERT_EQ(honest.block.records.size(), 1u);

  Ledger::ChainNode forged = honest;
  forged.block.stateRoot = utl::sha256Raw("forged-state-root");
  forged.hash = peer.calculateHash(forged.block);
  signAsLeader(forged, peer.getNetworkId()); // the leader's own bad block

  const int64_t balanceBefore = reserveBalance(peer);
  const auto stakeBefore = peer.getStakeholders();
  auto bad = peer.addBlock(forged);
  ASSERT_TRUE(bad.isError());
  EXPECT_NE(bad.error().message.find("stateRoot"), std::string::npos) << bad.error().message;
  EXPECT_EQ(peer.getNextBlockId(), honest.block.index);
  EXPECT_EQ(reserveBalance(peer), balanceBefore);
  EXPECT_EQ(peer.getStakeholders().size(), stakeBefore.size());

  ASSERT_TRUE(producer.addBlock(honest).isOk());
  auto good = peer.addBlock(honest);
  ASSERT_TRUE(good.isOk()) << good.error().message;
  EXPECT_EQ(reserveBalance(peer), reserveBalance(producer));
  auto tipP = producer.readLastBlock();
  auto tipQ = peer.readLastBlock();
  ASSERT_TRUE(tipP.isOk());
  ASSERT_TRUE(tipQ.isOk());
  EXPECT_EQ(tipP->hash, tipQ->hash);
}

// A seal whose commit is rejected rolls the tip back; the producer can then
// seal and commit the next honest block.
TEST_F(ChainComposeTest, RejectedSeal_RollsBackAndProducerRecovers) {
  auto& producer = harness_.producer;
  const uint64_t leaderId = producer.getStakeholders().front().id;
  const uint64_t tipSlot = harness_.genesis.block.slot;
  const int64_t balanceBefore = reserveBalance(producer);

  // Reuses the tip slot: rejected either at seal or at commit.
  producer.forceSlotLeader(tipSlot, leaderId);
  producer.setClockOverride(producer.getSlotStartTime(tipSlot));
  auto bad = producer.linkNextBlock(harness_.genesis, tipSlot, leaderId, producer.getSlotEndTime(tipSlot),
                                    {makeReserveTransfer(harness_, 50, 1)});
  auto seal = producer.sealBlock(bad);
  if (seal.isOk()) {
    EXPECT_TRUE(producer.addBlock(bad).isError());
  }
  EXPECT_EQ(reserveBalance(producer), balanceBefore);
  EXPECT_EQ(producer.getNextBlockId(), harness_.genesis.block.index + 1);

  const uint64_t slot = tipSlot + 1;
  producer.forceSlotLeader(slot, leaderId);
  producer.setClockOverride(producer.getSlotStartTime(slot));
  Ledger::ChainNode next =
      makeNextBlockAtSlot(producer, harness_.genesis, slot, {makeReserveTransfer(harness_, 50, 1)});
  auto add = producer.addBlock(next);
  ASSERT_TRUE(add.isOk()) << add.error().message;
  EXPECT_EQ(reserveBalance(producer), balanceBefore - 51);
}

// Unsealed peer path applies the arrival checks before touching the tip.
TEST_F(ChainComposeTest, UnsealedAddBlock_RejectsSlotRegressionAndFarFuture) {
  auto& producer = harness_.producer;
  auto& peer = harness_.peer;
  const uint64_t leaderId = producer.getStakeholders().front().id;
  const uint64_t slot1 = harness_.genesis.block.slot + 2;
  producer.forceSlotLeader(slot1, leaderId);
  peer.forceSlotLeader(slot1, leaderId);
  producer.setClockOverride(producer.getSlotStartTime(slot1));
  peer.setClockOverride(peer.getSlotStartTime(slot1));

  Ledger::ChainNode block1 =
      makeNextBlockAtSlot(producer, harness_.genesis, slot1, {makeReserveTransfer(harness_, 10, 1)});
  ASSERT_TRUE(producer.addBlock(block1).isOk());
  ASSERT_TRUE(peer.addBlock(block1).isOk());

  const int64_t balanceBefore = reserveBalance(peer);
  auto relabel = [&](uint64_t slot) {
    Ledger::ChainNode forged = block1;
    forged.block.index = block1.block.index + 1;
    forged.block.previousHash = block1.hash;
    forged.block.slot = slot;
    forged.block.timestamp = peer.getSlotEndTime(slot);
    forged.hash = peer.calculateHash(forged.block);
    return forged;
  };

  auto regress = peer.addBlock(relabel(slot1));
  ASSERT_TRUE(regress.isError());
  EXPECT_NE(regress.error().message.find("Invalid block slot"), std::string::npos) << regress.error().message;

  // slotDuration 5 -> tolerance 3 slots.
  auto future = peer.addBlock(relabel(slot1 + 4));
  ASSERT_TRUE(future.isError());
  EXPECT_NE(future.error().message.find("too far in the future"), std::string::npos) << future.error().message;

  EXPECT_EQ(reserveBalance(peer), balanceBefore);
  EXPECT_EQ(peer.getNextBlockId(), block1.block.index + 1);
}

// A seal that is never committed (e.g. broadcast failed) can be abandoned;
// the tip is restored and the producer seals the next slot.
TEST_F(ChainComposeTest, AbandonSeal_RestoresTipAndAllowsNextSeal) {
  auto& producer = harness_.producer;
  const uint64_t leaderId = producer.getStakeholders().front().id;
  const uint64_t slot = harness_.genesis.block.slot + 1;
  producer.forceSlotLeader(slot, leaderId);
  producer.forceSlotLeader(slot + 1, leaderId);
  producer.setClockOverride(producer.getSlotStartTime(slot));
  const int64_t balanceBefore = reserveBalance(producer);

  Ledger::ChainNode sealed =
      makeNextBlockAtSlot(producer, harness_.genesis, slot, {makeReserveTransfer(harness_, 20, 1)});
  EXPECT_EQ(reserveBalance(producer), balanceBefore - 21);

  producer.abandonSeal();
  EXPECT_EQ(reserveBalance(producer), balanceBefore);
  EXPECT_EQ(producer.getNextBlockId(), harness_.genesis.block.index + 1);

  producer.setClockOverride(producer.getSlotStartTime(slot + 1));
  Ledger::ChainNode next =
      makeNextBlockAtSlot(producer, harness_.genesis, slot + 1, {makeReserveTransfer(harness_, 20, 1)});
  auto add = producer.addBlock(next);
  ASSERT_TRUE(add.isOk()) << add.error().message;
  EXPECT_EQ(reserveBalance(producer), balanceBefore - 21);
  (void)sealed;
}

// Two leaders seal the same height; the peer's broadcast loses. Until the peer
// abandons its own seal it cannot take the winning block from sync (L1 smoke:
// a miner stuck forever after one failed broadcast).
TEST_F(ChainComposeTest, AbandonSeal_LetsLosingProducerAcceptWinningBlock) {
  auto& producer = harness_.producer;
  auto& peer = harness_.peer;
  const uint64_t leaderId = producer.getStakeholders().front().id;
  const uint64_t slot = harness_.genesis.block.slot + 1;
  producer.forceSlotLeader(slot, leaderId);
  peer.forceSlotLeader(slot, leaderId);
  producer.setClockOverride(producer.getSlotStartTime(slot));
  peer.setClockOverride(peer.getSlotStartTime(slot));

  Ledger::ChainNode winner =
      makeNextBlockAtSlot(producer, harness_.genesis, slot, {makeReserveTransfer(harness_, 100, 1)});
  Ledger::ChainNode loser = makeNextBlockAtSlot(peer, harness_.genesis, slot, {makeReserveTransfer(harness_, 50, 2)});
  ASSERT_EQ(loser.block.index, winner.block.index);
  ASSERT_NE(loser.hash, winner.hash);
  ASSERT_TRUE(producer.addBlock(winner).isOk());

  auto refused = peer.addBlock(winner);
  ASSERT_TRUE(refused.isError());
  EXPECT_NE(refused.error().message.find("uncommitted sealed block"), std::string::npos) << refused.error().message;

  peer.abandonSeal();
  auto accepted = peer.addBlock(winner);
  ASSERT_TRUE(accepted.isOk()) << accepted.error().message;
  EXPECT_EQ(reserveBalance(peer), reserveBalance(producer));
  auto tipP = producer.readLastBlock();
  auto tipQ = peer.readLastBlock();
  ASSERT_TRUE(tipP.isOk() && tipQ.isOk());
  EXPECT_EQ(tipP->hash, tipQ->hash);
}

// The stake snapshot for an epoch must depend only on the chain, never on when
// a node's wall-clock refresh ran. A node that refreshes into the next epoch and
// then receives a late block of the current epoch must still validate it with
// the same snapshot as the producer (L-SMOKE-LATEJOIN stakeSnapshotHash mismatch).
TEST_F(ChainComposeTest, StakeSnapshot_IndependentOfWallClockRefreshTiming) {
  auto& producer = harness_.producer;
  auto& peer = harness_.peer;
  const uint64_t leaderId = producer.getStakeholders().front().id;
  const uint64_t slotA = harness_.genesis.block.slot + 1;
  const uint64_t slotA2 = slotA + 1;
  ASSERT_EQ(producer.getEpochFromSlot(slotA), producer.getEpochFromSlot(slotA2));
  uint64_t slotNextEpoch = slotA2 + 1;
  while (producer.getEpochFromSlot(slotNextEpoch) == producer.getEpochFromSlot(slotA)) {
    ++slotNextEpoch;
  }
  for (uint64_t slot : {slotA, slotA2, slotNextEpoch}) {
    producer.forceSlotLeader(slot, leaderId);
    peer.forceSlotLeader(slot, leaderId);
  }

  // Producer: two stake-changing blocks in one epoch, then the next epoch's first.
  producer.setClockOverride(producer.getSlotStartTime(slotA));
  Ledger::ChainNode a = makeNextBlockAtSlot(producer, harness_.genesis, slotA, {makeReserveTransfer(harness_, 100, 1)});
  ASSERT_TRUE(producer.addBlock(a).isOk());
  producer.setClockOverride(producer.getSlotStartTime(slotA2));
  Ledger::ChainNode a2 = makeNextBlockAtSlot(producer, a, slotA2, {makeReserveTransfer(harness_, 50, 2)});
  ASSERT_TRUE(producer.addBlock(a2).isOk());
  producer.setClockOverride(producer.getSlotStartTime(slotNextEpoch));
  Ledger::ChainNode b = makeNextBlockAtSlot(producer, a2, slotNextEpoch, {makeReserveTransfer(harness_, 25, 3)});
  ASSERT_TRUE(producer.addBlock(b).isOk());

  // Peer: receives `a`, its clock crosses into the next epoch and its run loop
  // refreshes, and only then does the late `a2` arrive.
  peer.setClockOverride(peer.getSlotStartTime(slotA));
  ASSERT_TRUE(peer.addBlock(a).isOk());
  peer.setClockOverride(peer.getSlotStartTime(slotNextEpoch));
  peer.refreshStakeholders();
  auto lateA2 = peer.addBlock(a2);
  ASSERT_TRUE(lateA2.isOk()) << lateA2.error().message;
  peer.refreshStakeholders();
  auto addB = peer.addBlock(b);
  ASSERT_TRUE(addB.isOk()) << addB.error().message;
  auto tipP = producer.readLastBlock();
  auto tipQ = peer.readLastBlock();
  ASSERT_TRUE(tipP.isOk() && tipQ.isOk());
  EXPECT_EQ(tipP->hash, tipQ->hash);
}

// A lagging node's wall-clock refresh must not derive its tip epoch's seed
// from the clock epoch's provisional stakes. Seen in L-SMOKE-LATEJOIN: the
// wrong tip-epoch seed stuck (the clock epoch's seed could not be derived
// while the previous epoch had no local blocks) and every later block of the
// tip epoch was rejected with "Block epochSeed mismatch" until a restart.
TEST_F(ChainComposeTest, EpochSeed_LaggingRefreshDoesNotPoisonTipEpochSeed) {
  auto& producer = harness_.producer;
  auto& peer = harness_.peer;
  const uint64_t leaderId = producer.getStakeholders().front().id;
  // Epoch T >= 1: epoch 0's seed comes from the genesis config, not stakes.
  uint64_t slotA = harness_.genesis.block.slot + 1;
  while (producer.getEpochFromSlot(slotA) == producer.getEpochFromSlot(harness_.genesis.block.slot)) {
    ++slotA;
  }
  const uint64_t slotA2 = slotA + 1;
  const uint64_t epochT = producer.getEpochFromSlot(slotA);
  ASSERT_GE(epochT, 1u);
  ASSERT_EQ(epochT, producer.getEpochFromSlot(slotA2));
  uint64_t slotT1 = slotA2 + 1;
  while (producer.getEpochFromSlot(slotT1) == epochT) {
    ++slotT1;
  }
  uint64_t slotT2 = slotT1 + 1;
  while (producer.getEpochFromSlot(slotT2) == epochT + 1) {
    ++slotT2;
  }
  for (uint64_t slot : {slotA, slotA2}) {
    producer.forceSlotLeader(slot, leaderId);
    peer.forceSlotLeader(slot, leaderId);
  }

  // Two stake-changing blocks in epoch T.
  producer.setClockOverride(producer.getSlotStartTime(slotA));
  Ledger::ChainNode a = makeNextBlockAtSlot(producer, harness_.genesis, slotA, {makeReserveTransfer(harness_, 100, 1)});
  ASSERT_TRUE(producer.addBlock(a).isOk());
  producer.setClockOverride(producer.getSlotStartTime(slotA2));
  Ledger::ChainNode a2 = makeNextBlockAtSlot(producer, a, slotA2, {makeReserveTransfer(harness_, 50, 2)});
  ASSERT_TRUE(producer.addBlock(a2).isOk());

  // Peer has `a`, then its run loop refreshes while it lags: once in epoch
  // T+1 (derives T+1's provisional seed), once in T+2 (T+1 has no local blocks).
  peer.setClockOverride(peer.getSlotStartTime(slotA));
  ASSERT_TRUE(peer.addBlock(a).isOk());
  peer.setClockOverride(peer.getSlotStartTime(slotT1));
  peer.refreshStakeholders();
  peer.setClockOverride(peer.getSlotStartTime(slotT2));
  peer.refreshStakeholders();

  auto lateA2 = peer.addBlock(a2);
  ASSERT_TRUE(lateA2.isOk()) << lateA2.error().message;
  auto tipP = producer.readLastBlock();
  auto tipQ = peer.readLastBlock();
  ASSERT_TRUE(tipP.isOk() && tipQ.isOk());
  EXPECT_EQ(tipP->hash, tipQ->hash);
}

TEST(ChainPolicyTest, ShouldSealEmptyHeartbeat) {
  EXPECT_FALSE(shouldSealEmptyHeartbeat(/*slot=*/10, /*tip=*/0, /*hb=*/0));
  EXPECT_FALSE(shouldSealEmptyHeartbeat(5, 0, 10));
  EXPECT_FALSE(shouldSealEmptyHeartbeat(9, 0, 10));
  EXPECT_TRUE(shouldSealEmptyHeartbeat(10, 0, 10));
  EXPECT_TRUE(shouldSealEmptyHeartbeat(15, 5, 10));
  EXPECT_FALSE(shouldSealEmptyHeartbeat(5, 10, 1)); // tip ahead of clock
}

TEST_F(ChainComposeTest, EmptyHeartbeat_ForcedLeaderSealAccepted) {
  auto& producer = harness_.producer;
  auto& peer = harness_.peer;
  ASSERT_FALSE(producer.getStakeholders().empty());
  EXPECT_EQ(producer.getHeartbeatSlots(), 10u);

  const uint64_t tipSlot = harness_.genesis.block.slot;
  const uint64_t slot = tipSlot + producer.getHeartbeatSlots();
  const uint64_t leaderId = producer.getStakeholders().front().id;
  producer.forceSlotLeader(slot, leaderId);
  peer.forceSlotLeader(slot, leaderId);
  producer.setClockOverride(producer.getSlotStartTime(slot));
  peer.setClockOverride(peer.getSlotStartTime(slot));

  Ledger::ChainNode empty = makeNextBlockAtSlot(producer, harness_.genesis, slot, {});
  ASSERT_TRUE(empty.block.records.empty());
  ASSERT_TRUE(producer.addBlock(empty).isOk()) << "producer commit";
  ASSERT_TRUE(peer.addBlock(empty).isOk()) << "peer validate empty";
  EXPECT_EQ(producer.getNextBlockId(), empty.block.index + 1);
  EXPECT_EQ(peer.getNextBlockId(), empty.block.index + 1);
}

TEST_F(ChainComposeTest, EmptyHeartbeat_EarlyEmptyRejected) {
  auto& producer = harness_.producer;
  auto& peer = harness_.peer;
  ASSERT_EQ(producer.getHeartbeatSlots(), 10u);

  const uint64_t tipSlot = harness_.genesis.block.slot;
  const uint64_t earlySlot = tipSlot + 1; // lag 1 < heartbeatSlots 10
  ASSERT_LT(earlySlot - tipSlot, producer.getHeartbeatSlots());
  const uint64_t leaderId = producer.getStakeholders().front().id;
  producer.forceSlotLeader(earlySlot, leaderId);
  peer.forceSlotLeader(earlySlot, leaderId);
  producer.setClockOverride(producer.getSlotStartTime(earlySlot));
  peer.setClockOverride(peer.getSlotStartTime(earlySlot));

  // Seal path must refuse premature empties.
  Ledger::ChainNode early;
  early.block.index = harness_.genesis.block.index + 1;
  early.block.previousHash = harness_.genesis.hash;
  early.block.slot = earlySlot;
  early.block.timestamp = producer.getSlotEndTime(earlySlot);
  early.block.slotLeader = leaderId;
  early.block.txIndex = harness_.genesis.block.txIndex + harness_.genesis.block.records.size();
  early.block.records = {};
  auto seal = producer.sealBlock(early);
  ASSERT_TRUE(seal.isError()) << "seal must reject premature empty";
  EXPECT_NE(seal.error().message.find("Empty heartbeat"), std::string::npos) << seal.error().message;

  // Peer unsealed path: forge a well-formed early empty (skip seal).
  early.block.epoch = earlySlot / 10;
  early.block.txRoot = chain_block::calculateTxRoot(early.block.records);
  early.block.stakeSnapshotHash = chain_block::calculateStakeSnapshotHash(peer.getStakeholders());
  ASSERT_TRUE(peer.ensureEpochSeed(early.block.epoch).isOk());
  early.block.epochSeed = peer.getEpochSeed();
  auto tip = peer.readLastBlock();
  ASSERT_TRUE(tip.isOk());
  early.block.stateRoot = tip->block.stateRoot;
  early.hash = peer.calculateHash(early.block);

  auto peerAdd = peer.addBlock(early);
  ASSERT_TRUE(peerAdd.isError()) << "peer must reject premature empty";
  EXPECT_EQ(peerAdd.error().code, Chain::E_BLOCK_VALIDATION) << peerAdd.error().message;
  EXPECT_NE(peerAdd.error().message.find("Empty heartbeat"), std::string::npos) << peerAdd.error().message;
  EXPECT_EQ(peer.getNextBlockId(), harness_.genesis.block.index + 1);
}

// An epoch without blocks does not stop the chain (WIRE_SCHEMA § Epoch seed): the next block's
// seed chains through the empty epochs, on the producer and on a peer admitting the block.
TEST_F(ChainComposeTest, EpochSeed_ChainsThroughEmptyEpochs) {
  auto& producer = harness_.producer;
  auto& peer = harness_.peer;
  const uint64_t slot1 = 1;
  producer.setClockOverride(producer.getSlotStartTime(slot1));
  peer.setClockOverride(peer.getSlotStartTime(slot1));
  Ledger::ChainNode block1 =
      makeNextBlockAtSlot(producer, harness_.genesis, slot1, {makeReserveTransfer(harness_, 5, 50)});
  ASSERT_TRUE(producer.addBlock(block1).isOk());
  ASSERT_TRUE(peer.addBlock(block1).isOk());

  // Epochs 1 and 2 (slots 10..29) pass without a block; the next one lands in epoch 3.
  const uint64_t slot3 = 3 * harness_.chainConfig.slotsPerEpoch + 2;
  producer.setClockOverride(producer.getSlotStartTime(slot3));
  peer.setClockOverride(peer.getSlotStartTime(slot3));
  Ledger::ChainNode block3 = makeNextBlockAtSlot(producer, block1, slot3, {makeReserveTransfer(harness_, 5, 51)});
  ASSERT_EQ(block3.block.epoch, 3u);
  ASSERT_TRUE(producer.addBlock(block3).isOk());
  auto peerAdd = peer.addBlock(block3);
  ASSERT_TRUE(peerAdd.isOk()) << peerAdd.error().message;

  // Spec oracle: each epoch's seed from the one before; no reveal was recorded for epochs 1..3.
  const std::string& networkId = harness_.chainConfig.networkId;
  const std::string seed0 = harness_.genesis.block.epochSeed;
  const std::string seed1 = consensus::deriveEpochSeedV2(1, networkId, seed0, std::nullopt);
  const std::string seed2 = consensus::deriveEpochSeedV2(2, networkId, seed1, std::nullopt);
  const std::string seed3 = consensus::deriveEpochSeedV2(3, networkId, seed2, std::nullopt);
  EXPECT_EQ(block3.block.epochSeed, seed3);

  // Bounded: at most kMaxEmptyEpochs empty epochs after the last block's epoch (3).
  EXPECT_TRUE(peer.ensureEpochSeed(3 + consensus::kMaxEmptyEpochs + 1).isOk());
  auto tooFar = peer.ensureEpochSeed(3 + consensus::kMaxEmptyEpochs + 2);
  ASSERT_FALSE(tooFar.isOk());
  EXPECT_NE(tooFar.error().message.find("empty epochs past"), std::string::npos) << tooFar.error().message;
}

// After genesis: genesis creates no accounts and transfers only to reserve
// (every genesis transfer mints); issued ids come only from the registrar;
// user ids from any funded account.
TEST_F(ChainComposeTest, Registrar_AloneCreatesIssuedAccounts_GenesisOnlyFundsReserve) {
  auto& producer = harness_.producer;
  const auto& registrarKey = harness_.recycleKey;               // fixture default
  const int64_t now = static_cast<int64_t>(std::time(nullptr)); // buffer admission checks wall time
  uint64_t idem = 100;

  Ledger::TxDefault fund;
  fund.tokenId = AccountBuffer::ID_GENESIS;
  fund.fromWalletId = AccountBuffer::ID_RESERVE;
  fund.toWalletId = AccountBuffer::ID_REGISTRAR;
  fund.amount = 1000;
  fund.fee = 1;
  fund.idempotentId = idem++;
  fund.validationTsMin = harness_.chainConfig.genesisTime;
  fund.validationTsMax = harness_.chainConfig.genesisTime + 3600;
  Ledger::ChainNode block1 =
      makeNextBlock(producer, harness_.genesis, {makeRecord(Ledger::T_DEFAULT, fund, harness_.reserveKey)});
  ASSERT_TRUE(producer.addBlock(block1).isOk());
  auto leader = producer.getSlotLeader(block1.block.slot + 1);
  ASSERT_TRUE(leader.isOk());

  auto newAccount = [&](uint64_t from, uint64_t to, const utl::MlDsaKeyPair& signer, uint64_t fee = 6) {
    Ledger::TxNewUser nu;
    nu.fromWalletId = from;
    nu.toWalletId = to;
    nu.amount = 10;
    nu.fee = fee; // meta fee 1 + newAccountFee 5
    nu.meta = makeUserAccount(makeKeyPair().publicKey, 10).ltsToString();
    nu.idempotentId = idem++;
    nu.validationTsMin = now - 60;
    nu.validationTsMax = now + 60;
    AccountBuffer scratch;
    return producer.addBufferTransaction(scratch, makeRecord(Ledger::T_NEW_USER, nu, signer, producer.getNetworkId()),
                                         leader.value());
  };
  auto expectRefused = [](const auto& added, const std::string& why) {
    ASSERT_FALSE(added.isOk()) << why;
    EXPECT_NE(added.error().message.find(why), std::string::npos) << added.error().message;
  };

  const uint64_t issuedId = AccountBuffer::ID_FIRST_ISSUED + 1;
  const uint64_t userId = AccountBuffer::ID_FIRST_USER + 1;
  auto byRegistrar = newAccount(AccountBuffer::ID_REGISTRAR, issuedId, registrarKey);
  EXPECT_TRUE(byRegistrar.isOk()) << byRegistrar.error().message;
  auto byReserve = newAccount(AccountBuffer::ID_RESERVE, userId, harness_.reserveKey);
  EXPECT_TRUE(byReserve.isOk()) << byReserve.error().message;
  expectRefused(newAccount(AccountBuffer::ID_RESERVE, issuedId, harness_.reserveKey), "only by the registrar");
  expectRefused(newAccount(AccountBuffer::ID_GENESIS, userId, harness_.genesisKey), "Genesis creates no accounts");
  // Every creation pays the flat newAccountFee on top of the meta fee.
  expectRefused(newAccount(AccountBuffer::ID_RESERVE, userId + 1, harness_.reserveKey, 5), "newAccountFee 5");

  auto genesisTransfer = [&](uint64_t to) {
    Ledger::TxDefault tx;
    tx.tokenId = AccountBuffer::ID_GENESIS;
    tx.fromWalletId = AccountBuffer::ID_GENESIS;
    tx.toWalletId = to;
    tx.amount = 10;
    tx.fee = 1;
    tx.idempotentId = idem++;
    tx.validationTsMin = now - 60;
    tx.validationTsMax = now + 60;
    AccountBuffer scratch;
    return producer.addBufferTransaction(
        scratch, makeRecord(Ledger::T_DEFAULT, tx, harness_.genesisKey, producer.getNetworkId()), leader.value());
  };
  auto toReserve = genesisTransfer(AccountBuffer::ID_RESERVE); // within maxIssuancePerEpoch
  EXPECT_TRUE(toReserve.isOk()) << toReserve.error().message;
  expectRefused(genesisTransfer(AccountBuffer::ID_FEE), "only to reserve");
  expectRefused(genesisTransfer(kTestMinerId), "only to reserve");
}

// A config update applies at the next epoch boundary, and only one can be
// pending: at most one takes effect per epoch. (Key rotation applies at once.)
TEST_F(ChainComposeTest, ConfigUpdate_AppliesAtNextEpochAndOnlyOneIsPending) {
  auto& producer = harness_.producer;
  const uint64_t before = producer.getMaxTransactionsPerBlock();
  const std::vector<utl::MlDsaKeyPair> rotated = {makeKeyPair(), makeKeyPair(), makeKeyPair()};

  auto configTx = [&](uint64_t maxTransactions, uint64_t idem, int64_t tsMin, int64_t tsMax) {
    Chain::GenesisAccountMeta gm;
    gm.config = harness_.chainConfig;
    gm.config.maxTransactionsPerBlock = maxTransactions;
    gm.genesis.wallet = producer.getAccount(AccountBuffer::ID_GENESIS).value().wallet;
    gm.genesis.wallet.publicKeys = {rotated[0].publicKey, rotated[1].publicKey, rotated[2].publicKey};
    gm.genesis.wallet.minSignatures = 2;
    gm.genesis.meta = AccountAttachment::emptySerialized();
    gm.authority = producer.getAuthority().value();
    Ledger::TxConfig tx;
    tx.meta = gm.ltsToString();
    tx.idempotentId = idem;
    tx.validationTsMin = tsMin;
    tx.validationTsMax = tsMax;
    return tx;
  };

  // Epoch 0 (slots 0..9): accepted, not yet in force.
  const auto first = configTx(before + 1, 1, harness_.chainConfig.genesisTime, harness_.chainConfig.genesisTime + 3600);
  Ledger::ChainNode block1 =
      makeNextBlockAtSlot(producer, harness_.genesis, 1,
                          {makeRecord(Ledger::T_CONFIG, first, harness_.genesisKey, producer.getNetworkId())});
  ASSERT_TRUE(producer.addBlock(block1).isOk());
  EXPECT_EQ(producer.getMaxTransactionsPerBlock(), before);

  // A second update in the same epoch is refused while the first is pending
  // (signed by the rotated keys, which are in force already).
  {
    Ledger::Record second;
    second.type = Ledger::T_CONFIG;
    second.data = utl::binaryPack(
        configTx(before + 2, 2, harness_.chainConfig.genesisTime, harness_.chainConfig.genesisTime + 3600));
    for (size_t i = 0; i < 2; ++i) {
      second.signatures.push_back(signMessage(rotated[i], second.signingMessage(producer.getNetworkId())));
    }
    ASSERT_TRUE(producer.ensureEpochSeed(0).isOk());
    auto leader = producer.getSlotLeader(2);
    ASSERT_TRUE(leader.isOk());
    auto block = producer.linkNextBlock(block1, 2, leader.value(), producer.getSlotEndTime(2), {second});
    auto sealed = producer.sealBlock(block);
    ASSERT_FALSE(sealed.isOk());
    EXPECT_NE(sealed.error().message.find("already pending"), std::string::npos) << sealed.error().message;
    producer.abandonSeal();
  }

  // First block of epoch 1: in force.
  Ledger::TxDefault transfer;
  transfer.tokenId = AccountBuffer::ID_GENESIS;
  transfer.fromWalletId = AccountBuffer::ID_RESERVE;
  transfer.toWalletId = AccountBuffer::ID_REGISTRAR;
  transfer.amount = 10;
  transfer.fee = 1;
  transfer.idempotentId = 1;
  transfer.validationTsMin = harness_.chainConfig.genesisTime;
  transfer.validationTsMax = harness_.chainConfig.genesisTime + 3600;
  Ledger::ChainNode block2 = makeNextBlockAtSlot(producer, block1, harness_.chainConfig.slotsPerEpoch,
                                                 {makeRecord(Ledger::T_DEFAULT, transfer, harness_.reserveKey)});
  ASSERT_TRUE(producer.addBlock(block2).isOk());
  EXPECT_EQ(producer.getMaxTransactionsPerBlock(), before + 1);
}

// projects/finality FN002: a block keeps the finality bound it was committed under — a raised bound
// never makes a final block undoable, a block under a lowered one never final before the ones under
// it (the finalized height is prefix-closed).
TEST_F(ChainComposeTest, Finality_ABlockKeepsTheBoundItWasCommittedUnder) {
  auto& producer = harness_.producer;
  const auto& cfg = harness_.chainConfig; // 5 s slots, 10 slots an epoch, finality an hour
  ASSERT_EQ(cfg.finalitySeconds, 3600u);
  const std::vector<utl::MlDsaKeyPair> rotated = {makeKeyPair(), makeKeyPair(), makeKeyPair()};
  auto configRecord = [&](uint64_t finality, uint64_t idem, bool byRotated) {
    Chain::GenesisAccountMeta gm;
    gm.config = cfg;
    gm.config.finalitySeconds = finality;
    gm.genesis.wallet = producer.getAccount(AccountBuffer::ID_GENESIS).value().wallet;
    gm.genesis.wallet.publicKeys = {rotated[0].publicKey, rotated[1].publicKey, rotated[2].publicKey};
    gm.genesis.wallet.minSignatures = 2;
    gm.genesis.meta = AccountAttachment::emptySerialized();
    gm.authority = producer.getAuthority().value();
    Ledger::TxConfig tx;
    tx.meta = gm.ltsToString();
    tx.idempotentId = idem;
    tx.validationTsMin = cfg.genesisTime;
    tx.validationTsMax = cfg.genesisTime + 3600;
    if (!byRotated) {
      return makeRecord(Ledger::T_CONFIG, tx, harness_.genesisKey, producer.getNetworkId());
    }
    Ledger::Record record;
    record.type = Ledger::T_CONFIG;
    record.data = utl::binaryPack(tx);
    for (size_t i = 0; i < 2; ++i) {
      record.signatures.push_back(signMessage(rotated[i], record.signingMessage(producer.getNetworkId())));
    }
    return record;
  };
  // Epoch 0 (an hour): raise it to two from epoch 1. Epoch 1 (two hours): lower it to one from epoch 2.
  Ledger::ChainNode block1 = makeNextBlockAtSlot(producer, harness_.genesis, 1, {configRecord(7200, 1, false)});
  ASSERT_TRUE(producer.addBlock(block1).isOk());
  Ledger::ChainNode block2 = makeNextBlockAtSlot(producer, block1, cfg.slotsPerEpoch, {configRecord(3600, 2, true)});
  ASSERT_TRUE(producer.addBlock(block2).isOk());
  EXPECT_EQ(producer.getFinalitySeconds(), 7200u);
  Ledger::ChainNode block3 =
      makeNextBlockAtSlot(producer, block2, 2 * cfg.slotsPerEpoch, {configRecord(3600, 3, true)});
  ASSERT_TRUE(producer.addBlock(block3).isOk()) << "a third update, harmless: the same bound";
  EXPECT_EQ(producer.getFinalitySeconds(), 3600u);
  // FN007: each header says when it and every block below it are final — a running maximum.
  const auto start = [&](uint64_t slot) { return producer.getSlotStartTime(slot); };
  EXPECT_EQ(harness_.genesis.block.finalAt, start(0) + 3600);
  EXPECT_EQ(block1.block.finalAt, start(1) + 3600);
  EXPECT_EQ(block2.block.finalAt, start(10) + 7200) << "committed under two hours";
  EXPECT_EQ(block3.block.finalAt, block2.block.finalAt) << "its own hour ends sooner: block 2's time holds";

  auto finalizedAt = [&](int64_t now) {
    producer.setClockOverride(now);
    auto finalized = producer.finalizedHeight();
    EXPECT_TRUE(finalized.isOk()) << finalized.error().message;
    return finalized.value();
  };
  EXPECT_EQ(finalizedAt(start(0) + 3599), std::nullopt) << "nothing is an hour old";
  EXPECT_EQ(finalizedAt(start(1) + 3600), std::optional<uint64_t>(1)) << "blocks 0 and 1, under an hour";
  EXPECT_EQ(finalizedAt(start(10) + 3600), std::optional<uint64_t>(1)) << "block 2 keeps its two hours";
  EXPECT_EQ(finalizedAt(start(20) + 3600), std::optional<uint64_t>(1))
      << "block 3 is past its own hour, but block 2 is not: prefix-closed";
  EXPECT_EQ(finalizedAt(start(10) + 7200), std::optional<uint64_t>(3)) << "all";
  producer.setClockOverride(std::nullopt);
}

// FN010: the statement a beacon signs names the block FN009 shows final under the tip, whatever block the search
// starts from (the last statement's final block, below or above the answer, or none).
TEST_F(ChainComposeTest, Finality_TheFinalStatementIsTheSameFromAnyStartingBlock) {
  auto& producer = harness_.producer;
  const auto& cfg = harness_.chainConfig; // 5 s slots, finality an hour: 720 slots
  std::vector<Ledger::ChainNode> blocks = {harness_.genesis};
  for (uint64_t k = 1; k <= 20; ++k) {
    blocks.push_back(makeNextBlockAtSlot(producer, blocks.back(), 100 * k, {}));
    ASSERT_TRUE(producer.addBlock(blocks.back()).isOk()) << "block " << k;
  }
  ASSERT_EQ(cfg.finalitySeconds, 3600u);
  for (uint64_t height : {uint64_t{3}, uint64_t{8}, uint64_t{9}, uint64_t{14}, uint64_t{20}}) {
    Client::SignedTip tip;
    tip.networkId = producer.getNetworkId();
    tip.generation = 1;
    tip.height = height;
    tip.blockHash = blocks[height].hash;
    auto plain = producer.finalStatementFor(tip);
    ASSERT_TRUE(plain.isOk()) << plain.error().message;
    // Block k (slot 100k) is final under a tip at slot S once 100k + 720 <= S.
    const uint64_t slot = 100 * height;
    if (slot >= 720) {
      ASSERT_TRUE(plain.value().hasFinal) << "tip " << height;
      EXPECT_EQ(plain.value().finalHeight, (slot - 720) / 100);
      EXPECT_EQ(plain.value().finalHash, blocks[plain.value().finalHeight].hash);
    } else {
      EXPECT_FALSE(plain.value().hasFinal) << "tip " << height;
    }
    for (uint64_t from = 0; from <= height; ++from) {
      auto hinted = producer.finalStatementFor(tip, from);
      ASSERT_TRUE(hinted.isOk()) << hinted.error().message;
      EXPECT_TRUE(hinted.value().sameNaming(plain.value())) << "tip " << height << " from " << from;
    }
  }
}

// A client learns the config in force from the authority proof (WIRE_SCHEMA § Config updates): each
// T_CONFIG it carries is pending until the next epoch, then in force, as the chain has it at every
// block. One more update while one is pending does not replay.
TEST_F(ChainComposeTest, AuthorityProof_GivesTheConfigInForce) {
  auto& producer = harness_.producer;
  const auto& cfg = harness_.chainConfig; // 10 slots an epoch, finality an hour
  const std::vector<utl::MlDsaKeyPair> rotated = {makeKeyPair(), makeKeyPair(), makeKeyPair()};
  auto configRecord = [&](uint64_t finality, uint64_t idem, bool byRotated, const std::string& networkId = "") {
    Chain::GenesisAccountMeta gm;
    gm.config = cfg;
    gm.config.finalitySeconds = finality;
    if (!networkId.empty()) {
      gm.config.networkId = networkId;
    }
    gm.genesis.wallet = producer.getAccount(AccountBuffer::ID_GENESIS).value().wallet;
    gm.genesis.wallet.publicKeys = {rotated[0].publicKey, rotated[1].publicKey, rotated[2].publicKey};
    gm.genesis.wallet.minSignatures = 2;
    gm.genesis.meta = AccountAttachment::emptySerialized();
    gm.authority = producer.getAuthority().value();
    Ledger::TxConfig tx;
    tx.meta = gm.ltsToString();
    tx.idempotentId = idem;
    tx.validationTsMin = cfg.genesisTime;
    tx.validationTsMax = cfg.genesisTime + 3600;
    if (!byRotated) {
      return makeRecord(Ledger::T_CONFIG, tx, harness_.genesisKey, producer.getNetworkId());
    }
    Ledger::Record record;
    record.type = Ledger::T_CONFIG;
    record.data = utl::binaryPack(tx);
    for (size_t i = 0; i < 2; ++i) {
      record.signatures.push_back(signMessage(rotated[i], record.signingMessage(producer.getNetworkId())));
    }
    return record;
  };
  // The trail a client replays to `block`, beside what the chain holds there.
  auto trailAt = [&](const Ledger::ChainNode& block, uint64_t epoch) {
    auto proof = producer.authorityProof(block.block.index);
    EXPECT_TRUE(proof.isOk()) << (proof.isOk() ? "" : proof.error().message);
    auto trail = verify::authorityAt(harness_.genesis, harness_.genesis.hash, proof.value(), block.block.index, epoch);
    EXPECT_TRUE(trail.isOk()) << (trail.isOk() ? "" : trail.error().message);
    return trail.value();
  };

  // Epoch 0: an update to two hours, pending until epoch 1.
  const auto first = configRecord(7200, 1, false);
  Ledger::ChainNode block1 = makeNextBlockAtSlot(producer, harness_.genesis, 1, {first});
  ASSERT_TRUE(producer.addBlock(block1).isOk());
  auto at1 = trailAt(block1, 0);
  EXPECT_EQ(at1.config().finalitySeconds, 3600u);
  ASSERT_TRUE(at1.pending().has_value());
  EXPECT_EQ(at1.pending()->activationEpoch, 1u);
  EXPECT_EQ(at1.pending()->config.finalitySeconds, 7200u);
  EXPECT_EQ(producer.getChainConfig()->finalitySeconds, 3600u) << "the chain agrees";

  // Epoch 1: the first in force; a second update, back to an hour, pending until epoch 2.
  Ledger::ChainNode block2 = makeNextBlockAtSlot(producer, block1, cfg.slotsPerEpoch, {configRecord(3600, 2, true)});
  ASSERT_TRUE(producer.addBlock(block2).isOk());
  auto at2 = trailAt(block2, 1);
  EXPECT_EQ(at2.config().finalitySeconds, 7200u);
  EXPECT_EQ(producer.getChainConfig()->finalitySeconds, 7200u) << "the chain agrees";
  ASSERT_TRUE(at2.pending().has_value());
  EXPECT_EQ(at2.pending()->activationEpoch, 2u);
  EXPECT_EQ(at2.pending()->config.finalitySeconds, 3600u);

  // Read at a later epoch with no block of its own: the pending update is in force there.
  auto later = trailAt(block2, 2);
  EXPECT_EQ(later.config().finalitySeconds, 3600u);
  EXPECT_FALSE(later.pending().has_value());

  // Two updates in one epoch don't replay: the chain refuses the second while the first is pending.
  Client::AuthorityProof twice;
  twice.steps = {{1, 0, first}, {2, 0, configRecord(3600, 3, true)}};
  auto refused = AuthorityTrail::replayProof(harness_.genesis.block, twice, 2, 0);
  ASSERT_FALSE(refused.isOk());
  EXPECT_NE(refused.error().message.find("already pending"), std::string::npos) << refused.error().message;

  // Nor does one naming another network id, signed by the admin set in force (beacon-authority B040).
  Client::AuthorityProof renamed;
  renamed.steps = {{1, 0, configRecord(7200, 4, false, cfg.networkId + "-other")}};
  auto refusedId = AuthorityTrail::replayProof(harness_.genesis.block, renamed, 1, 0);
  ASSERT_FALSE(refusedId.isOk());
  EXPECT_NE(refusedId.error().message.find("network id is fixed"), std::string::npos) << refusedId.error().message;
}

// pp-specs outside-time OT002: a node whose clock is past the bound its upstream may correct says no block is final,
// in its finalized height and in what it serves (TransfersTo), and does not rewind on its own; back within the bound,
// it says so again.
TEST_F(ChainComposeTest, Finality_NothingIsSaidFinalWhileTheClockIsPastItsBound) {
  auto& producer = harness_.producer;
  const Ledger::ChainNode block1 =
      makeNextBlockAtSlot(producer, harness_.genesis, 1, {makeReserveTransfer(harness_, 100, 1)});
  ASSERT_TRUE(producer.addBlock(block1).isOk());
  producer.setClockOverride(block1.block.finalAt);
  ASSERT_EQ(producer.finalizedHeight().value(), std::optional<uint64_t>(1));
  Client::TransfersToRequest request;
  request.accountId = AccountBuffer::ID_FEE;
  ASSERT_TRUE(producer.transfersTo(request).value().hasFinalized);
  Client::RewindReport order;
  order.keptUpTo = 1; // keeps every final block: a node may take it alone
  ASSERT_EQ(producer.rewindCrossesFinality(order), std::optional<bool>(false));

  producer.setClockBeyondBound(true);
  auto finalized = producer.finalizedHeight();
  ASSERT_TRUE(finalized.isOk());
  EXPECT_EQ(finalized.value(), std::nullopt);
  auto page = producer.transfersTo(request);
  ASSERT_TRUE(page.isOk()) << page.error().message;
  EXPECT_FALSE(page.value().hasFinalized) << "no final height served";
  EXPECT_EQ(producer.rewindCrossesFinality(order), std::nullopt)
      << "unknown, not \"nothing final\": a cut is held for the operator, as when finality cannot be read";

  producer.setClockBeyondBound(false);
  EXPECT_EQ(producer.finalizedHeight().value(), std::optional<uint64_t>(1));
  EXPECT_TRUE(producer.transfersTo(request).value().hasFinalized);
}

// account-watch AW001: transfers to one account, read from final blocks only, page by page, with the
// chain's identity and a check that the reader's last block is still this chain's.
TEST_F(ChainComposeTest, TransfersToAnAccountComeFromFinalBlocks) {
  auto& producer = harness_.producer;
  const std::string reference = "pp-pay/1:AAECAwQFBgcICQoLDA0ODw";
  Ledger::Record paid = makeReserveTransfer(harness_, 100, 1);
  {
    auto tx = utl::binaryUnpack<Ledger::TxDefault>(paid.data).value();
    tx.meta = reference;
    paid = makeRecord(Ledger::T_DEFAULT, tx, harness_.reserveKey, harness_.chainConfig.networkId);
  }
  const Ledger::ChainNode block1 = makeNextBlockAtSlot(producer, harness_.genesis, 1, {paid});
  ASSERT_TRUE(producer.addBlock(block1).isOk());
  const Ledger::ChainNode block2 = makeNextBlockAtSlot(producer, block1, 5, {makeReserveTransfer(harness_, 7, 2)});
  ASSERT_TRUE(producer.addBlock(block2).isOk());

  auto read = [&](uint64_t account, uint64_t from, const std::string& after = "") {
    Client::TransfersToRequest request;
    request.accountId = account;
    request.fromHeight = from;
    request.afterHash = after;
    auto page = producer.transfersTo(request);
    EXPECT_TRUE(page.isOk()) << (page.isOk() ? "" : page.error().message);
    return page.isOk() ? page.value() : Client::TransfersToResponse{};
  };
  auto plain = [](const Client::TransfersToResponse& page) {
    std::vector<Client::TransferTo> out;
    for (const auto& t : page.transfers) {
      if (t.type == Ledger::T_DEFAULT) {
        out.push_back(t);
      }
    }
    return out;
  };

  producer.setClockOverride(harness_.genesis.block.finalAt - 1);
  auto none = read(AccountBuffer::ID_FEE, 0);
  EXPECT_FALSE(none.hasFinalized);
  EXPECT_TRUE(none.transfers.empty()) << "nothing is final yet";
  EXPECT_EQ(none.nextHeight, 0u);
  EXPECT_EQ(none.networkId, harness_.chainConfig.networkId);
  EXPECT_EQ(none.genesisHash, harness_.genesis.hash);

  producer.setClockOverride(block1.block.finalAt);
  ASSERT_EQ(producer.finalizedHeight().value(), std::optional<uint64_t>(1));
  auto first = read(AccountBuffer::ID_FEE, 0);
  EXPECT_EQ(first.finalizedHeight, 1u);
  auto transfers = plain(first);
  ASSERT_EQ(transfers.size(), 1u) << "block 2 is not final";
  EXPECT_EQ(transfers[0].height, 1u);
  EXPECT_EQ(block1.block.records.at(transfers[0].index).data, paid.data) << "the record it names";
  EXPECT_EQ(transfers[0].fromAccountId, AccountBuffer::ID_RESERVE);
  EXPECT_EQ(transfers[0].amount, 100u);
  EXPECT_EQ(transfers[0].fee, 1u);
  EXPECT_EQ(transfers[0].meta, reference) << "the meta as signed";
  EXPECT_EQ(first.nextHeight, 2u);
  EXPECT_EQ(first.lastHash, block1.hash);

  auto waiting = read(AccountBuffer::ID_FEE, first.nextHeight, first.lastHash);
  EXPECT_FALSE(waiting.rewound);
  EXPECT_TRUE(waiting.transfers.empty());
  EXPECT_EQ(waiting.nextHeight, 2u) << "the same place, until block 2 is final";
  EXPECT_EQ(waiting.lastHash, block1.hash);
  auto start = read(AccountBuffer::ID_FEE, first.finalizedHeight + 1);
  EXPECT_TRUE(start.transfers.empty()) << "a reader starting at the final height reads nothing yet";
  EXPECT_EQ(start.finalizedHeight, 1u);
  EXPECT_EQ(start.nextHeight, 2u);
  EXPECT_EQ(start.lastHash, block1.hash) << "its cursor from the first read";

  producer.setClockOverride(block2.block.finalAt);
  auto next = read(AccountBuffer::ID_FEE, first.nextHeight, first.lastHash);
  transfers = plain(next);
  ASSERT_EQ(transfers.size(), 1u);
  EXPECT_EQ(transfers[0].height, 2u);
  EXPECT_EQ(transfers[0].amount, 7u);
  EXPECT_TRUE(transfers[0].meta.empty());
  EXPECT_EQ(next.nextHeight, 3u);
  EXPECT_EQ(next.lastHash, block2.hash);

  EXPECT_TRUE(plain(read(AccountBuffer::ID_RECYCLE, 0)).empty()) << "only transfers to the account asked";
  auto otherChain = read(AccountBuffer::ID_FEE, 2, std::string(32, 'x'));
  EXPECT_TRUE(otherChain.rewound) << "the reader's block 1 is not this chain's";
  EXPECT_TRUE(otherChain.transfers.empty());

  Client::TransfersToRequest beforeGenesis;
  beforeGenesis.accountId = AccountBuffer::ID_FEE;
  beforeGenesis.afterHash = block1.hash;
  EXPECT_FALSE(producer.transfersTo(beforeGenesis).isOk()) << "no block before block 0";
  beforeGenesis.fromHeight = 10;
  EXPECT_FALSE(producer.transfersTo(beforeGenesis).isOk()) << "block 9 is not held";
  producer.setClockOverride(std::nullopt);
}

// AW005: with alsoFrom (version 3), the transfers from the account in the same blocks too; a version 2 read lists
// none, and a read for the account paid lists the same transfer among those to it.
TEST_F(ChainComposeTest, TransfersFromAnAccountComeBesideThoseToIt) {
  auto& producer = harness_.producer;
  const Ledger::ChainNode block1 =
      makeNextBlockAtSlot(producer, harness_.genesis, 1, {makeReserveTransfer(harness_, 100, 1)});
  ASSERT_TRUE(producer.addBlock(block1).isOk());
  const Ledger::ChainNode block2 = makeNextBlockAtSlot(producer, block1, 5, {makeReserveTransfer(harness_, 7, 2)});
  ASSERT_TRUE(producer.addBlock(block2).isOk());
  producer.setClockOverride(block2.block.finalAt);

  auto read = [&](uint64_t account, uint32_t version) {
    Client::TransfersToRequest request;
    request.version = version;
    request.accountId = account;
    request.alsoFrom = true;
    auto page = producer.transfersTo(request);
    EXPECT_TRUE(page.isOk()) << (page.isOk() ? "" : page.error().message);
    return page.isOk() ? page.value() : Client::TransfersToResponse{};
  };
  auto paid = read(AccountBuffer::ID_RESERVE, 3);
  EXPECT_EQ(paid.version, 3u);
  std::vector<Client::TransferFrom> out;
  for (const auto& t : paid.transfersFrom) {
    if (t.type == Ledger::T_DEFAULT && t.toAccountId == AccountBuffer::ID_FEE) {
      out.push_back(t);
    }
  }
  ASSERT_EQ(out.size(), 2u);
  EXPECT_EQ(out[0].height, 1u);
  EXPECT_EQ(out[0].amount, 100u);
  EXPECT_EQ(out[0].fee, 1u);
  EXPECT_EQ(out[0].finalAt, block1.block.finalAt);
  auto named = utl::binaryUnpack<Ledger::TxDefault>(block1.block.records.at(out[0].index).data);
  ASSERT_TRUE(named.isOk());
  EXPECT_EQ(named.value().fromWalletId, AccountBuffer::ID_RESERVE) << "the record it names";
  EXPECT_EQ(out[1].height, 2u);
  EXPECT_EQ(out[1].amount, 7u);
  EXPECT_EQ(paid.nextHeight, 3u);

  EXPECT_TRUE(read(AccountBuffer::ID_RESERVE, 2).transfersFrom.empty()) << "version 2 lists none";
  auto toFee = read(AccountBuffer::ID_FEE, 3);
  EXPECT_TRUE(std::none_of(toFee.transfersFrom.begin(), toFee.transfersFrom.end(), [](const Client::TransferFrom& t) {
    return t.toAccountId == AccountBuffer::ID_FEE;
  })) << "the fee account paid none of them";
  EXPECT_GE(toFee.transfers.size(), 2u) << "listed among the transfers to it";
  producer.setClockOverride(std::nullopt);
}

// AW005: a record is in one list at most — a transfer from the account to itself (the chain refuses one; the filter
// does not count on that) among the transfers to it only — so the rows of a block, both lists and their final times,
// take fewer bytes than the block: a page whose first block is taken whole fits one message.
TEST_F(ChainComposeTest, ABlocksTransfersToAndFromAnAccountTakeFewerBytesThanTheBlock) {
  const std::string meta(4000, 'm');
  auto transfer = [&](uint64_t from, uint64_t to, uint64_t idempotentId) {
    Ledger::TxDefault tx;
    tx.tokenId = AccountBuffer::ID_GENESIS;
    tx.fromWalletId = from;
    tx.toWalletId = to;
    tx.amount = 5;
    tx.fee = 1;
    tx.idempotentId = idempotentId;
    tx.meta = meta;
    return makeRecord(Ledger::T_DEFAULT, tx, harness_.reserveKey, harness_.chainConfig.networkId);
  };
  Ledger::ChainNode block;
  block.block.index = 9;
  block.block.finalAt = 1234;
  for (uint64_t i = 0; i < 30; ++i) {
    block.block.records.push_back(transfer(AccountBuffer::ID_RESERVE, AccountBuffer::ID_RESERVE, 3 * i + 1));
    block.block.records.push_back(transfer(AccountBuffer::ID_RESERVE, AccountBuffer::ID_FEE, 3 * i + 2));
    block.block.records.push_back(transfer(AccountBuffer::ID_FEE, AccountBuffer::ID_RESERVE, 3 * i + 3));
  }
  Client::TransfersToResponse reply;
  reply.version = Client::TransfersToResponse::VERSION;
  reply.transfers = verify::transfersTo(block, AccountBuffer::ID_RESERVE);
  reply.transfersFrom = verify::transfersFrom(block, AccountBuffer::ID_RESERVE);
  ASSERT_EQ(reply.transfers.size(), 60u) << "from the fee account, and to itself";
  ASSERT_EQ(reply.transfersFrom.size(), 30u) << "to the fee account only";
  EXPECT_TRUE(std::none_of(reply.transfersFrom.begin(), reply.transfersFrom.end(), [](const Client::TransferFrom& t) {
    return t.toAccountId == AccountBuffer::ID_RESERVE;
  })) << "a transfer to itself is among the transfers to it only";
  const size_t rows = utl::binaryPack(reply).size() - utl::binaryPack(Client::TransfersToResponse{}).size();
  EXPECT_LT(rows, utl::binaryPack(block.block).size());
}

// AW004: through the tip, each transfer carries when its block is final; a block 2 the node no longer
// holds (dropped by a rewind before it was final; here, the peer's other block 2) shows as `rewound` to
// the tail's cursor, and the tail read again from the final cursor no longer lists it. A version 1 read
// is as it was.
TEST_F(ChainComposeTest, TransfersThroughTheTipCarryWhenEachIsFinal) {
  auto& producer = harness_.producer;
  auto& peer = harness_.peer;
  const std::string reference = "pp-pay/1:AAECAwQFBgcICQoLDA0ODw";
  Ledger::Record paid = makeReserveTransfer(harness_, 100, 1);
  {
    auto tx = utl::binaryUnpack<Ledger::TxDefault>(paid.data).value();
    tx.meta = reference;
    paid = makeRecord(Ledger::T_DEFAULT, tx, harness_.reserveKey, harness_.chainConfig.networkId);
  }
  const Ledger::ChainNode block1 = makeNextBlockAtSlot(producer, harness_.genesis, 1, {paid});
  ASSERT_TRUE(producer.addBlock(block1).isOk());
  auto toPeer = peer.addBlock(block1);
  ASSERT_TRUE(toPeer.isOk()) << toPeer.error().message;
  // Block 2 here; the peer holds another block 2 instead.
  const Ledger::ChainNode dropped = makeNextBlockAtSlot(producer, block1, 5, {makeReserveTransfer(harness_, 7, 2)});
  ASSERT_TRUE(producer.addBlock(dropped).isOk());
  const Ledger::ChainNode other = makeNextBlockAtSlot(peer, block1, 6, {makeReserveTransfer(harness_, 9, 3)});
  auto otherAdded = peer.addBlock(other);
  ASSERT_TRUE(otherAdded.isOk()) << otherAdded.error().message;
  ASSERT_NE(other.hash, dropped.hash);

  auto readFrom = [&](Chain& node, uint64_t from, const std::string& after, bool throughTip, uint32_t version = 2) {
    Client::TransfersToRequest request;
    request.version = version;
    request.accountId = AccountBuffer::ID_FEE;
    request.fromHeight = from;
    request.afterHash = after;
    request.throughTip = throughTip;
    auto page = node.transfersTo(request);
    EXPECT_TRUE(page.isOk()) << (page.isOk() ? "" : page.error().message);
    return page.isOk() ? page.value() : Client::TransfersToResponse{};
  };
  auto read = [&](uint64_t from, const std::string& after, bool throughTip, uint32_t version = 2) {
    return readFrom(producer, from, after, throughTip, version);
  };
  auto plain = [](const Client::TransfersToResponse& page) {
    std::vector<Client::TransferTo> out;
    for (const auto& t : page.transfers) {
      if (t.type == Ledger::T_DEFAULT) {
        out.push_back(t);
      }
    }
    return out;
  };

  producer.setClockOverride(harness_.genesis.block.finalAt - 1);
  peer.setClockOverride(harness_.genesis.block.finalAt - 1);
  auto tail = read(0, "", true);
  EXPECT_EQ(tail.version, 2u);
  EXPECT_FALSE(tail.hasFinalized) << "nothing final yet";
  auto rows = plain(tail);
  ASSERT_EQ(rows.size(), 2u) << "both blocks, final or not";
  EXPECT_EQ(rows[0].height, 1u);
  EXPECT_EQ(rows[0].meta, reference);
  EXPECT_EQ(rows[0].finalAt, block1.block.finalAt);
  EXPECT_EQ(rows[1].height, 2u);
  EXPECT_EQ(rows[1].amount, 7u);
  EXPECT_EQ(rows[1].finalAt, dropped.block.finalAt);
  EXPECT_GE(rows[1].finalAt, rows[0].finalAt) << "finalAt never falls along the chain";
  EXPECT_EQ(tail.nextHeight, 3u);
  EXPECT_EQ(tail.lastHash, dropped.hash);
  EXPECT_TRUE(read(0, "", false).transfers.empty()) << "final only: nothing yet";
  EXPECT_TRUE(read(0, "", true, 1).transfers.empty()) << "version 1 has no tail";

  // A node whose block 2 is another (this one's was dropped before it was final).
  auto moved = readFrom(peer, tail.nextHeight, tail.lastHash, true);
  EXPECT_TRUE(moved.rewound) << "the tail's cursor names a block 2 that node does not hold";
  EXPECT_TRUE(moved.transfers.empty());
  rows = plain(readFrom(peer, 0, "", true)); // again from the final cursor
  ASSERT_EQ(rows.size(), 2u);
  EXPECT_EQ(rows[0].amount, 100u);
  EXPECT_EQ(rows[1].amount, 9u) << "the dropped transfer is gone";
  EXPECT_EQ(rows[1].finalAt, other.block.finalAt);

  // Block 1 final: in the tail as final, and to a final-only reader (version 1 as before).
  producer.setClockOverride(block1.block.finalAt);
  auto both = read(0, "", true);
  EXPECT_TRUE(both.hasFinalized);
  EXPECT_EQ(both.finalizedHeight, 1u);
  rows = plain(both);
  ASSERT_EQ(rows.size(), 2u);
  EXPECT_LE(rows[0].height, both.finalizedHeight) << "final";
  EXPECT_GT(rows[1].height, both.finalizedHeight) << "not yet";
  auto v1 = read(0, "", false, 1);
  EXPECT_EQ(v1.version, 1u);
  rows = plain(v1);
  ASSERT_EQ(rows.size(), 1u);
  EXPECT_EQ(rows[0].height, 1u);
  EXPECT_EQ(rows[0].finalAt, 0) << "no final time in version 1";
  EXPECT_EQ(v1.nextHeight, 2u);
  producer.setClockOverride(std::nullopt);
  peer.setClockOverride(std::nullopt);
}

// FN007: a block's finalAt is checked as its state root is — another value is refused, whatever its
// hash says.
// The elected leader is public; only its account's keys make its block. A block for its slot that
// it did not sign — whoever sealed it, from public chain data — is refused, and the leader's own
// block is then still taken.
TEST_F(ChainComposeTest, OnlyTheSlotLeaderSignsItsBlock) {
  auto& producer = harness_.producer;
  auto& peer = harness_.peer;
  const Ledger::ChainNode honest =
      makeNextBlockAtSlot(producer, harness_.genesis, 1, {makeReserveTransfer(harness_, 10, 1)});
  ASSERT_EQ(honest.block.producerSignatures.size(), 1u);

  Ledger::ChainNode unsigned_ = honest;
  unsigned_.block.producerSignatures.clear();
  auto refused = peer.addBlock(unsigned_);
  ASSERT_FALSE(refused.isOk()) << "no producer signature";
  EXPECT_NE(refused.error().message.find("not signed by its slot leader"), std::string::npos)
      << refused.error().message;

  Ledger::ChainNode byAnother = honest;
  byAnother.block.producerSignatures = {
      signMessage(makeKeyPair(), Ledger::Block::producerSigningMessage(peer.getNetworkId(), honest.hash))};
  EXPECT_FALSE(peer.addBlock(byAnother).isOk()) << "a key that is not the leader's";

  Ledger::ChainNode otherNetwork = honest;
  otherNetwork.block.producerSignatures = {
      signMessage(harness_.reserveKey, Ledger::Block::producerSigningMessage("other-net", honest.hash))};
  EXPECT_FALSE(peer.addBlock(otherNetwork).isOk()) << "the leader's signature for another network";

  auto added = peer.addBlock(honest);
  EXPECT_TRUE(added.isOk()) << added.error().message;
}

TEST_F(ChainComposeTest, Finality_ABlockWithAnotherFinalAtIsRefused) {
  auto& producer = harness_.producer;
  auto& peer = harness_.peer;
  Ledger::ChainNode block1 = makeNextBlockAtSlot(producer, harness_.genesis, 1, {makeReserveTransfer(harness_, 10, 1)});
  ASSERT_TRUE(producer.addBlock(block1).isOk());
  for (const int64_t delta : {int64_t{-1}, int64_t{1}}) {
    Ledger::ChainNode altered = block1;
    altered.block.finalAt += delta;
    altered.hash = chain_block::calculateBlockHash(altered.block);
    signAsLeader(altered, peer.getNetworkId());
    auto refused = peer.addBlock(altered);
    ASSERT_FALSE(refused.isOk()) << "finalAt " << delta;
    EXPECT_NE(refused.error().message.find("finalAt mismatch"), std::string::npos) << refused.error().message;
  }
  EXPECT_TRUE(peer.addBlock(block1).isOk());
}

// Genesis issuance (to reserve, fee included) is capped per epoch by
// maxIssuancePerEpoch (100 in the harness); a new epoch starts afresh.
namespace {

/** Offers T_CONFIG updates (harness config + `change`, genesis rotated to 3 keys) to the
 *  producer's buffer, each with a fresh idempotency id. */
struct ConfigUpdateProbe {
  ComposeHarness& h;
  std::vector<utl::MlDsaKeyPair> rotated{makeKeyPair(), makeKeyPair(), makeKeyPair()};
  uint64_t idem = 1;

  explicit ConfigUpdateProbe(ComposeHarness& harness) : h(harness) {}

  Chain::Roe<void> add(const std::function<void(Chain::BlockChainConfig&)>& change) {
    return addMeta([&](Chain::GenesisAccountMeta& gm) { change(gm.config); });
  }

  /** A T_CONFIG whose meta (config, rotated genesis keys, authority in force) `tweak` edits. */
  Chain::Roe<void> addMeta(const std::function<void(Chain::GenesisAccountMeta&)>& tweak) {
    Chain::GenesisAccountMeta gm;
    gm.config = h.chainConfig;
    gm.genesis.wallet = h.producer.getAccount(AccountBuffer::ID_GENESIS).value().wallet;
    gm.genesis.wallet.publicKeys = {rotated[0].publicKey, rotated[1].publicKey, rotated[2].publicKey};
    gm.genesis.wallet.minSignatures = 2;
    gm.genesis.meta = AccountAttachment::emptySerialized();
    gm.authority = h.producer.getAuthority().value();
    tweak(gm);
    Ledger::TxConfig tx;
    tx.meta = gm.ltsToString();
    tx.idempotentId = idem++;
    tx.validationTsMin = h.chainConfig.genesisTime;
    tx.validationTsMax = h.chainConfig.genesisTime + 3600;
    AccountBuffer scratch;
    auto added = h.producer.addBufferTransaction(
        scratch, makeRecord(Ledger::T_CONFIG, tx, h.genesisKey, h.producer.getNetworkId()), kTestMinerId);
    if (!added) {
      return added.error();
    }
    return {};
  }
};

} // namespace

// Slot timing is fixed at genesis (BLOCK_PIPELINE open item D): the slot schedule is set once
// from it, so a config update may not change slotDuration or slotsPerEpoch either way.
TEST_F(ChainComposeTest, ConfigUpdate_RefusesSlotTimingChanges) { // and the network id (beacon-authority B040)
  auto& producer = harness_.producer;
  producer.setClockOverride(producer.getSlotStartTime(1));
  ConfigUpdateProbe probe(harness_);
  auto tryConfig = [&](const std::function<void(Chain::BlockChainConfig&)>& change) { return probe.add(change); };
  auto refused = [&](const std::function<void(Chain::BlockChainConfig&)>& change, const std::string& why) {
    auto added = tryConfig(change);
    ASSERT_FALSE(added.isOk()) << why;
    EXPECT_NE(added.error().message.find(why), std::string::npos) << added.error().message;
  };
  refused([](auto& c) { c.slotDuration -= 1; }, "Slot duration is fixed at genesis");
  refused([](auto& c) { c.slotDuration += 1; }, "Slot duration is fixed at genesis");
  refused([](auto& c) { c.slotsPerEpoch += 1; }, "Slots per epoch is fixed at genesis");
  refused([](auto& c) { c.slotsPerEpoch -= 1; }, "Slots per epoch is fixed at genesis");
  refused([](auto& c) { c.networkId += "-other"; }, "The network id is fixed at genesis"); // B040
  auto other = tryConfig([](auto& c) { c.maxTransactionsPerBlock += 1; });
  EXPECT_TRUE(other.isOk()) << other.error().message;
}

namespace {

/** A T_BEACON_CERT for `cert`, signed by `signer` (the harness's admin key unless a test says otherwise). */
Ledger::Record makeBeaconCertRecord(const BeaconCertificate& cert, const utl::MlDsaKeyPair& signer,
                                    const std::string& networkId, uint64_t idem, int64_t genesisTime,
                                    uint64_t fee = 0) {
  Ledger::TxBeaconCert tx;
  tx.fee = fee;
  tx.meta = cert.ltsToString();
  tx.idempotentId = idem;
  tx.validationTsMin = genesisTime;
  tx.validationTsMax = genesisTime + 3600;
  return makeRecord(Ledger::T_BEACON_CERT, tx, signer, networkId);
}

/** The next certificate after `current`: a fresh key, no cutover (an honest rotation). */
BeaconCertificate nextCertificate(const Chain::ChainAuthority& current) {
  BeaconCertificate next = current.beacon;
  next.generation = current.beacon.generation + 1;
  next.publicKey = makeKeyPair().publicKey;
  next.cutoverHeight = BeaconCertificate::kNoCutover;
  next.cutoverHash.clear();
  return next;
}

} // namespace

// beacon-authority ba2: the admin set certifies the next generation; it is in force once its
// block applies, and genesis renewals then carry it.
TEST_F(ChainComposeTest, BeaconCert_NextGenerationTakesEffect) {
  auto& producer = harness_.producer;
  producer.setClockOverride(producer.getSlotStartTime(1));
  const auto before = producer.getAuthority().value();
  const BeaconCertificate next = nextCertificate(before);
  Ledger::ChainNode block1 = makeNextBlockAtSlot(
      producer, harness_.genesis, 1,
      {makeBeaconCertRecord(next, harness_.genesisKey, producer.getNetworkId(), 1, harness_.chainConfig.genesisTime)});
  ASSERT_TRUE(producer.addBlock(block1).isOk());
  const auto after = producer.getAuthority().value();
  EXPECT_EQ(after.beacon.generation, 2u);
  EXPECT_EQ(after.beacon.publicKey, next.publicKey);
  EXPECT_TRUE(after.recovery.publicKeys == before.recovery.publicKeys) << "the recovery set is untouched";

  // A config update now carries generation 2 (and is refused with generation 1).
  ConfigUpdateProbe probe(harness_);
  EXPECT_TRUE(probe.addMeta([](auto&) {}).isOk());
  auto stale = probe.addMeta([&](auto& gm) { gm.authority = before; });
  ASSERT_FALSE(stale.isOk());
}

TEST_F(ChainComposeTest, BeaconCert_RefusesEveryBadCertificate) {
  auto& producer = harness_.producer;
  producer.setClockOverride(producer.getSlotStartTime(1));
  const auto current = producer.getAuthority().value();
  const auto admin = producer.getAccount(AccountBuffer::ID_GENESIS).value().wallet;
  uint64_t idem = 1;
  auto tryCert = [&](const BeaconCertificate& cert, const utl::MlDsaKeyPair& signer, uint64_t fee = 0) {
    AccountBuffer scratch;
    return producer.addBufferTransaction(
        scratch,
        makeBeaconCertRecord(cert, signer, producer.getNetworkId(), idem++, harness_.chainConfig.genesisTime, fee),
        kTestMinerId);
  };
  const std::vector<std::pair<std::string, std::function<void(BeaconCertificate&)>>> refused = {
      {"must be generation 2", [](auto& c) { c.generation = 1; }},
      {"must be generation 2", [](auto& c) { c.generation = 3; }},
      {"networkId does not match", [](auto& c) { c.networkId = "other-net"; }},
      {"must not be the current beacon key", [&](auto& c) { c.publicKey = current.beacon.publicKey; }},
      {"must not be the current beacon key", [&](auto& c) { c.publicKey = admin.publicKeys[0]; }},
      {"must not be the current beacon key", [&](auto& c) { c.publicKey = current.recovery.publicKeys[0]; }},
      {"malformed public key", [](auto& c) { c.publicKey = "short"; }},
  };
  for (const auto& [why, change] : refused) {
    BeaconCertificate cert = nextCertificate(current);
    change(cert);
    auto added = tryCert(cert, harness_.genesisKey);
    ASSERT_FALSE(added.isOk()) << why;
    EXPECT_NE(added.error().message.find(why), std::string::npos) << added.error().message;
  }
  auto paid = tryCert(nextCertificate(current), harness_.genesisKey, 1);
  ASSERT_FALSE(paid.isOk());
  EXPECT_NE(paid.error().message.find("fee 0"), std::string::npos) << paid.error().message;
  auto unsignedByAdmin = tryCert(nextCertificate(current), harness_.reserveKey);
  EXPECT_FALSE(unsignedByAdmin.isOk()) << "only the admin set certifies a beacon";
  auto good = tryCert(nextCertificate(current), harness_.genesisKey);
  EXPECT_TRUE(good.isOk()) << good.error().message;
}

// beacon-authority ba5c: the previous generation never signs past a certificate's cutover, so a
// certificate commits no later than the block after it; a cutover above that (or none) is only a
// bound, and the one in force is the block before the commit — the last the old generation signed.
TEST_F(ChainComposeTest, BeaconCert_CommitsNoLaterThanTheBlockAfterItsCutover) {
  auto& producer = harness_.producer;
  const auto current = producer.getAuthority().value();
  const auto admin = producer.getAccount(AccountBuffer::ID_GENESIS).value().wallet;
  const std::string net = producer.getNetworkId();
  const std::string someHash(utl::SHA256_DIGEST_SIZE, 'h');
  BeaconCertificate next = nextCertificate(current);
  auto commitAt = [&](uint64_t cutover, uint64_t blockId, const std::string& hash) {
    next.cutoverHeight = cutover;
    next.cutoverHash = hash;
    return chain_tx::validateNextBeaconCertificate(next, current, admin, net, blockId);
  };
  EXPECT_TRUE(commitAt(4, 5, someHash).isOk()) << "the block right after the cutover";
  EXPECT_TRUE(commitAt(BeaconCertificate::kNoCutover, 5, "").isOk())
      << "no cutover: the old generation signs until the commit";
  auto passed = commitAt(3, 5, someHash);
  ASSERT_FALSE(passed.isOk()) << "block 4 was signed by the old generation, past its cutover";
  EXPECT_NE(passed.error().message.find("is passed"), std::string::npos) << passed.error().message;
  auto early = commitAt(9, 5, someHash);
  ASSERT_FALSE(early.isOk()) << "bp2: block 9 does not exist yet, so nothing can vouch for its hash";
  EXPECT_NE(early.error().message.find("commits in block 10"), std::string::npos) << early.error().message;
  EXPECT_FALSE(commitAt(4, 5, "").isOk()) << "a cutover comes with the block's hash";
  EXPECT_FALSE(commitAt(BeaconCertificate::kNoCutover, 5, someHash).isOk()) << "no hash without a cutover";
  next.cutoverHeight = 4;
  next.cutoverHash = someHash;
  EXPECT_EQ(chain_tx::certificateInForce(next, 5).cutoverHeight, 4u);

  // bp2: the block that committed the generation in force (here generation 2, at block 4) stays.
  auto rotated = current;
  rotated.beacon.generation = 2;
  rotated.beacon.cutoverHeight = 3;
  BeaconCertificate gen3 = nextCertificate(rotated);
  gen3.cutoverHash = someHash;
  gen3.cutoverHeight = 3;
  auto dropsCommit = chain_tx::validateNextBeaconCertificate(gen3, rotated, admin, net, std::nullopt);
  ASSERT_FALSE(dropsCommit.isOk());
  EXPECT_NE(dropsCommit.error().message.find("would drop block 4"), std::string::npos) << dropsCommit.error().message;
  gen3.cutoverHeight = 4;
  EXPECT_TRUE(chain_tx::validateNextBeaconCertificate(gen3, rotated, admin, net, std::nullopt).isOk());

  // On chain: the hash must be block C's — the one before the commit.
  producer.setClockOverride(producer.getSlotStartTime(1));
  const auto genesisTime = harness_.chainConfig.genesisTime;
  BeaconCertificate cut = nextCertificate(current);
  cut.cutoverHeight = 0;
  cut.cutoverHash = someHash;
  AccountBuffer draft;
  auto wrong = producer.addBufferTransaction(draft, makeBeaconCertRecord(cut, harness_.genesisKey, net, 1, genesisTime),
                                             kTestMinerId);
  ASSERT_FALSE(wrong.isOk());
  EXPECT_NE(wrong.error().message.find("is not the hash of block 0"), std::string::npos) << wrong.error().message;
  cut.cutoverHash = harness_.genesis.hash;
  Ledger::ChainNode block1 = makeNextBlockAtSlot(producer, harness_.genesis, 1,
                                                 {makeBeaconCertRecord(cut, harness_.genesisKey, net, 2, genesisTime)});
  ASSERT_TRUE(producer.addBlock(block1).isOk());
  EXPECT_EQ(producer.getAuthority()->beacon.generation, 2u);
  EXPECT_EQ(producer.getAuthority()->beacon.cutoverHeight, 0u) << "generation 1 signed up to block 0";
}

// A draft validates against the chain's authority, which moves only when a block applies: a second
// certificate in the same draft would seal a block the chain refuses, so the draft refuses it.
TEST_F(ChainComposeTest, BeaconCert_OnePerBlock) {
  auto& producer = harness_.producer;
  producer.setClockOverride(producer.getSlotStartTime(1));
  const auto current = producer.getAuthority().value();
  AccountBuffer draft;
  const auto genesisTime = harness_.chainConfig.genesisTime;
  ASSERT_TRUE(producer
                  .addBufferTransaction(draft,
                                        makeBeaconCertRecord(nextCertificate(current), harness_.genesisKey,
                                                             producer.getNetworkId(), 1, genesisTime),
                                        kTestMinerId)
                  .isOk());
  auto second = producer.addBufferTransaction(
      draft,
      makeBeaconCertRecord(nextCertificate(current), harness_.genesisKey, producer.getNetworkId(), 2, genesisTime),
      kTestMinerId);
  ASSERT_FALSE(second.isOk());
  EXPECT_NE(second.error().message.find("at most one beacon certificate"), std::string::npos) << second.error().message;
}

// beacon-authority ba8: one certificate per block is a rule of the chain, not only of a producer's
// draft. A block certifying N+1 and then N+2 passes each certificate's own checks in turn; validators
// and the authority trail refuse it whole.
TEST_F(ChainComposeTest, BeaconCert_ABlockWithTwoCertificatesIsRefused) {
  auto& producer = harness_.producer;
  auto& peer = harness_.peer;
  const uint64_t slot = 1;
  producer.setClockOverride(producer.getSlotStartTime(slot));
  peer.setClockOverride(peer.getSlotStartTime(slot));
  const auto current = producer.getAuthority().value();
  const std::string net = producer.getNetworkId();
  const auto genesisTime = harness_.chainConfig.genesisTime;
  BeaconCertificate gen2 = nextCertificate(current);
  gen2.cutoverHeight = UINT64_MAX;
  BeaconCertificate gen3 = gen2;
  gen3.generation = 3;
  gen3.publicKey = makeKeyPair().publicKey;
  const std::vector<Ledger::Record> records = {makeBeaconCertRecord(gen2, harness_.genesisKey, net, 1, genesisTime),
                                               makeBeaconCertRecord(gen3, harness_.genesisKey, net, 2, genesisTime)};

  Ledger::Block shape;
  shape.records = records;
  auto counted = chain_block::validateAuthorityRecordCount(shape);
  ASSERT_FALSE(counted.isOk());
  EXPECT_NE(counted.error().message.find("at most one beacon certificate"), std::string::npos);

  // Sealed by a producer that skips the draft, the block still does not commit anywhere.
  producer.refreshStakeholders(slot);
  ASSERT_TRUE(producer.ensureEpochSeed(producer.getEpochFromSlot(slot)).isOk());
  auto leader = producer.getSlotLeader(slot);
  ASSERT_TRUE(leader.isOk());
  auto block = producer.linkNextBlock(harness_.genesis, slot, leader.value(), producer.getSlotEndTime(slot), records);
  ASSERT_TRUE(producer.sealBlock(block).isOk()) << "each certificate passes its own checks in turn";
  EXPECT_FALSE(producer.addBlock(block).isOk());
  EXPECT_EQ(producer.getAuthority()->beacon.generation, 1u);
  auto atPeer = peer.addBlock(block);
  ASSERT_FALSE(atPeer.isOk());
  EXPECT_NE(atPeer.error().message.find("at most one beacon certificate"), std::string::npos) << atPeer.error().message;
  EXPECT_EQ(peer.getAuthority()->beacon.generation, 1u);

  // A node following blocks or an authority proof refuses it too.
  Client::AuthorityProof proof;
  proof.steps = {{5, 0, records[0]}, {5, 0, records[1]}};
  auto replayed = AuthorityTrail::replayProof(harness_.genesis.block, proof, 5, 0);
  ASSERT_FALSE(replayed.isOk());
  EXPECT_NE(replayed.error().message.find("at most one beacon certificate"), std::string::npos)
      << replayed.error().message;
  proof.steps = {{5, 0, records[0]}, {6, 0, records[1]}};
  auto apart = AuthorityTrail::replayProof(harness_.genesis.block, proof, 6, 0);
  ASSERT_TRUE(apart.isOk()) << apart.error().message;
  EXPECT_EQ(apart.value().beacon().generation, 3u) << "one per block, in two blocks";
}

// Out of band (a peer, a file): any higher generation the admin set signed, for this chain.
namespace {

Client::SignedTip signTip(const Chain& chain, uint64_t height, uint64_t generation, const utl::MlDsaKeyPair& key) {
  Client::SignedTip tip;
  tip.networkId = chain.getNetworkId();
  tip.generation = generation;
  tip.height = height;
  tip.blockHash = chain.readBlock(height).value().hash;
  tip.signature = utl::mlDsaSign(key.privateKey, tip.signingMessage()).value();
  return tip;
}

} // namespace

// FN010: a statement validly signed by the generation's key is still refused when it is not well formed: no final
// block but a final block's fields, a final block at or above its tip, or a final hash that is not 32 bytes.
TEST_F(ChainComposeTest, Finality_ASignedStatementOfTheWrongShapeIsRefused) {
  auto& producer = harness_.producer;
  std::vector<Ledger::ChainNode> blocks = {harness_.genesis};
  for (uint64_t k = 1; k <= 3; ++k) {
    blocks.push_back(makeNextBlockAtSlot(producer, blocks.back(), 100 * k, {})); // empty: a heartbeat apart
    ASSERT_TRUE(producer.addBlock(blocks.back()).isOk()) << "block " << k;
  }
  const auto tip = signTip(producer, 3, 1, testBeaconKey());
  auto proof = producer.authorityProof(3);
  ASSERT_TRUE(proof.isOk()) << proof.error().message;
  auto trail = verify::authorityAt(harness_.genesis, harness_.genesis.hash, proof.value(), 3, blocks[3].block.epoch);
  ASSERT_TRUE(trail.isOk()) << trail.error().message;

  auto signedBy = [&](Client::SignedFinal s) {
    s.signature = utl::mlDsaSign(testBeaconKey().privateKey, s.signingMessage()).value();
    return s;
  };
  Client::SignedFinal named;
  named.networkId = tip.networkId;
  named.generation = tip.generation;
  named.tipHeight = tip.height;
  named.tipHash = tip.blockHash;
  named.hasFinal = true;
  named.finalHeight = 1;
  named.finalHash = blocks[1].hash;
  named.finalSlot = blocks[1].block.slot;
  auto ok = verify::finalOfTip(trail.value(), tip, signedBy(named));
  ASSERT_TRUE(ok.isOk()) << ok.error().message;
  ASSERT_TRUE(ok.value());
  EXPECT_EQ(ok.value()->height, 1u);
  EXPECT_EQ(ok.value()->hash, blocks[1].hash);
  EXPECT_EQ(ok.value()->slot, blocks[1].block.slot);

  Client::SignedFinal none = named;
  none.hasFinal = false;
  none.finalHeight = 0;
  none.finalHash.clear();
  none.finalSlot = 0;
  auto empty = verify::finalOfTip(trail.value(), tip, signedBy(none));
  ASSERT_TRUE(empty.isOk()) << empty.error().message;
  EXPECT_FALSE(empty.value()) << "none final, well formed";

  auto refused = [&](Client::SignedFinal s, const char* what) {
    const auto statement = signedBy(std::move(s));
    ASSERT_TRUE(statement.verify(testBeaconKey().publicKey)) << what << ": signed";
    EXPECT_FALSE(verify::finalOfTip(trail.value(), tip, statement).isOk()) << what;
  };
  // No final block, but one of a final block's fields.
  Client::SignedFinal withHeight = none;
  withHeight.finalHeight = 1;
  refused(withHeight, "no final block but its height");
  Client::SignedFinal withSlot = none;
  withSlot.finalSlot = 1;
  refused(withSlot, "no final block but its slot");
  Client::SignedFinal withHash = none;
  withHash.finalHash = blocks[1].hash;
  refused(withHash, "no final block but its hash");
  Client::SignedFinal atTip = named;
  atTip.finalHeight = tip.height;
  atTip.finalHash = tip.blockHash;
  refused(atTip, "the tip itself");
  Client::SignedFinal aboveTip = named;
  aboveTip.finalHeight = tip.height + 1;
  refused(aboveTip, "above the tip");
  Client::SignedFinal shortHash = named;
  shortHash.finalHash = blocks[1].hash.substr(0, 31);
  refused(shortHash, "a 31-byte hash");
  Client::SignedFinal longHash = named;
  longHash.finalHash = blocks[1].hash + "x";
  refused(longHash, "a 33-byte hash");
}

// beacon-authority ba4: a node adopts a tip signed by the beacon generation in force for it.
TEST_F(ChainComposeTest, SignedTip_VerifiesOnlyWithTheGenerationInForce) {
  auto& producer = harness_.producer;
  const auto genesisTip = signTip(producer, 0, 1, testBeaconKey());
  EXPECT_TRUE(producer.verifySignedTip(genesisTip).isOk());

  auto otherNetwork = genesisTip;
  otherNetwork.networkId = "other-net";
  EXPECT_FALSE(producer.verifySignedTip(otherNetwork).isOk());
  EXPECT_FALSE(producer.verifySignedTip(signTip(producer, 0, 1, makeKeyPair())).isOk()) << "not the beacon key";
  auto altered = genesisTip;
  altered.height = 1;
  EXPECT_FALSE(producer.verifySignedTip(altered).isOk());

  // Generation 2 certified: its key now signs, generation 1 no longer does.
  producer.setClockOverride(producer.getSlotStartTime(1));
  const auto newKey = makeKeyPair();
  BeaconCertificate next = producer.getAuthority()->beacon;
  next.cutoverHeight = BeaconCertificate::kNoCutover;
  next.generation = 2;
  next.publicKey = newKey.publicKey;
  Ledger::ChainNode block1 = makeNextBlockAtSlot(
      producer, harness_.genesis, 1,
      {makeBeaconCertRecord(next, harness_.genesisKey, producer.getNetworkId(), 1, harness_.chainConfig.genesisTime)});

  // beacon-authority ba5: a node that has not applied block 1 verifies a tip over it given the
  // block itself (the producer applied it when sealing).
  auto& peer = harness_.peer;
  Client::SignedTip pendingTip;
  pendingTip.networkId = producer.getNetworkId();
  pendingTip.generation = 2;
  pendingTip.height = 1;
  pendingTip.blockHash = block1.hash;
  pendingTip.signature = utl::mlDsaSign(newKey.privateKey, pendingTip.signingMessage()).value();
  EXPECT_FALSE(peer.verifySignedTip(pendingTip).isOk()) << "generation 2 is not in force yet";
  EXPECT_TRUE(peer.verifySignedTip(pendingTip, {&block1.block}).isOk());

  ASSERT_TRUE(producer.addBlock(block1).isOk());
  EXPECT_TRUE(producer.verifySignedTip(signTip(producer, 1, 2, newKey)).isOk());
  auto superseded = producer.verifySignedTip(signTip(producer, 1, 1, testBeaconKey()));
  ASSERT_FALSE(superseded.isOk());
  EXPECT_NE(superseded.error().message.find("superseded"), std::string::npos) << superseded.error().message;
}

// beacon-authority ba5b: a node holding the chain from genesis serves the authority-changing
// records up to a block; replayed from genesis they reach the authority in force there.
TEST_F(ChainComposeTest, AuthorityProof_ReplaysFromGenesisToTheAuthorityInForce) {
  auto& producer = harness_.producer;
  auto none = producer.authorityProof(0);
  ASSERT_TRUE(none.isOk()) << none.error().message;
  EXPECT_TRUE(none.value().steps.empty());
  auto atGenesis = AuthorityTrail::replayProof(harness_.genesis.block, none.value(), 0, 0);
  ASSERT_TRUE(atGenesis.isOk()) << atGenesis.error().message;
  EXPECT_TRUE(atGenesis.value().authority() == producer.getAuthority().value());

  producer.setClockOverride(producer.getSlotStartTime(1));
  BeaconCertificate next = producer.getAuthority()->beacon;
  next.cutoverHeight = BeaconCertificate::kNoCutover;
  next.generation = 2;
  next.publicKey = makeKeyPair().publicKey;
  Ledger::ChainNode block1 = makeNextBlockAtSlot(
      producer, harness_.genesis, 1,
      {makeBeaconCertRecord(next, harness_.genesisKey, producer.getNetworkId(), 1, harness_.chainConfig.genesisTime)});
  ASSERT_TRUE(producer.addBlock(block1).isOk());

  auto proof = producer.authorityProof(1);
  ASSERT_TRUE(proof.isOk()) << proof.error().message;
  ASSERT_EQ(proof.value().steps.size(), 1u);
  EXPECT_EQ(proof.value().steps[0].blockId, 1u);
  auto replayed = AuthorityTrail::replayProof(harness_.genesis.block, proof.value(), 1, 0);
  ASSERT_TRUE(replayed.isOk()) << replayed.error().message;
  EXPECT_TRUE(replayed.value().authority() == producer.getAuthority().value()) << "generation 2, as in force";
  EXPECT_TRUE(replayed.value().agrees(producer.getAuthority().value(),
                                      producer.getAccount(AccountBuffer::ID_GENESIS).value().wallet));

  EXPECT_FALSE(AuthorityTrail::replayProof(harness_.genesis.block, proof.value(), 0, 0).isOk())
      << "a step beyond the block";
  EXPECT_FALSE(producer.authorityProof(producer.getNextBlockId()).isOk()) << "beyond the tip";
  auto withheld = AuthorityTrail::replayProof(harness_.genesis.block, Client::AuthorityProof{}, 1, 0);
  ASSERT_TRUE(withheld.isOk());
  EXPECT_FALSE(withheld.value().authority() == producer.getAuthority().value())
      << "a withheld step reaches another authority";
  EXPECT_FALSE(
      withheld.value()
          .agrees(producer.getAuthority().value(), producer.getAccount(AccountBuffer::ID_GENESIS).value().wallet)
          .isOk());
}

// The proof follows admin rotations: a certificate signed by the admins a config update installed
// replays; one signed by the replaced admins, or by anyone else, does not.
TEST_F(ChainComposeTest, AuthorityProof_FollowsAdminRotation) {
  const std::string net = harness_.producer.getNetworkId();
  std::vector<utl::MlDsaKeyPair> admins{makeKeyPair(), makeKeyPair(), makeKeyPair()};
  Chain::GenesisAccountMeta gm;
  gm.config = harness_.chainConfig;
  gm.genesis.wallet = harness_.producer.getAccount(AccountBuffer::ID_GENESIS).value().wallet;
  gm.genesis.wallet.publicKeys = {admins[0].publicKey, admins[1].publicKey, admins[2].publicKey};
  gm.genesis.wallet.minSignatures = 2;
  gm.authority = harness_.producer.getAuthority().value();
  Ledger::TxConfig config;
  config.meta = gm.ltsToString();
  const auto rotateAdmins = makeRecord(Ledger::T_CONFIG, config, harness_.genesisKey, net);

  BeaconCertificate next = gm.authority.beacon;
  next.generation = 2;
  next.publicKey = makeKeyPair().publicKey;
  next.cutoverHeight = UINT64_MAX; // none: generation 1 signs until block 7 commits it
  auto certBy = [&](const std::vector<utl::MlDsaKeyPair>& signers) {
    auto record = makeBeaconCertRecord(next, signers[0], net, 0, harness_.chainConfig.genesisTime);
    for (size_t i = 1; i < signers.size(); ++i) {
      record.signatures.push_back(signMessage(signers[i], record.signingMessage(net)));
    }
    return record;
  };
  auto replay = [&](const Ledger::Record& cert) {
    Client::AuthorityProof proof;
    proof.steps = {{3, 0, rotateAdmins}, {7, 0, cert}};
    return AuthorityTrail::replayProof(harness_.genesis.block, proof, 9, 0);
  };
  auto rotated = replay(certBy({admins[0], admins[2]}));
  ASSERT_TRUE(rotated.isOk()) << rotated.error().message;
  EXPECT_EQ(rotated.value().beacon().generation, 2u);
  EXPECT_EQ(rotated.value().beacon().publicKey, next.publicKey);
  EXPECT_EQ(rotated.value().beacon().cutoverHeight, 6u) << "in force: the block before its commit";
  EXPECT_EQ(rotated.value().admin().publicKeys, gm.genesis.wallet.publicKeys) << "the admins the config installed";
  EXPECT_FALSE(replay(certBy({harness_.genesisKey})).isOk()) << "the replaced admin set";
  EXPECT_FALSE(replay(certBy({makeKeyPair(), makeKeyPair()})).isOk()) << "not an admin set";

  Client::AuthorityProof outOfOrder;
  outOfOrder.steps = {{7, 0, certBy({admins[0], admins[1]})}, {3, 0, rotateAdmins}};
  EXPECT_FALSE(AuthorityTrail::replayProof(harness_.genesis.block, outOfOrder, 9, 0).isOk());
}

TEST_F(ChainComposeTest, BeaconCert_VerifyRecordOutOfBand) {
  auto& producer = harness_.producer;
  const auto current = producer.getAuthority().value();
  const auto genesisTime = harness_.chainConfig.genesisTime;
  BeaconCertificate skip = nextCertificate(current);
  skip.generation = 3;
  auto verified = producer.verifyBeaconCertificateRecord(
      makeBeaconCertRecord(skip, harness_.genesisKey, producer.getNetworkId(), 1, genesisTime));
  ASSERT_TRUE(verified.isOk()) << verified.error().message;
  EXPECT_EQ(verified.value().generation, 3u);

  BeaconCertificate stale = nextCertificate(current);
  stale.generation = 1;
  EXPECT_FALSE(producer
                   .verifyBeaconCertificateRecord(
                       makeBeaconCertRecord(stale, harness_.genesisKey, producer.getNetworkId(), 2, genesisTime))
                   .isOk());
  EXPECT_FALSE(producer
                   .verifyBeaconCertificateRecord(makeBeaconCertRecord(nextCertificate(current), harness_.reserveKey,
                                                                       producer.getNetworkId(), 3, genesisTime))
                   .isOk())
      << "not signed by the admin set";
}

// beacon-authority ba5c: a node keeps the highest certificate it sees out of band; until a block
// commits that generation, tips of older generations above its cutover are refused (whoever signed
// them — the case of a stolen beacon key), and the beacon commits nothing above it but a certificate.
TEST_F(ChainComposeTest, BeaconCert_SeenOutOfBandBoundsOlderTipsUntilOnChain) {
  auto& producer = harness_.producer;
  const auto current = producer.getAuthority().value();
  const std::string net = producer.getNetworkId();
  const auto genesisTime = harness_.chainConfig.genesisTime;
  uint64_t idem = 1;
  auto certRecord = [&](uint64_t generation, uint64_t cutover, const std::string& hash,
                        const utl::MlDsaKeyPair& signer) {
    BeaconCertificate cert = nextCertificate(current);
    cert.generation = generation;
    cert.cutoverHeight = cutover;
    cert.cutoverHash = hash;
    return makeBeaconCertRecord(cert, signer, net, idem++, genesisTime);
  };
  auto tipAt = [&](uint64_t height) {
    Client::SignedTip tip;
    tip.networkId = net;
    tip.generation = 1;
    tip.height = height;
    tip.blockHash = "block-" + std::to_string(height);
    tip.signature = utl::mlDsaSign(testBeaconKey().privateKey, tip.signingMessage()).value();
    return tip;
  };
  using Offer = Chain::CertificateOffer;
  EXPECT_FALSE(producer.currentCertificateRecord().has_value()) << "generation 1 has no record";
  EXPECT_TRUE(producer.verifySignedTip(tipAt(4)).isOk());

  // Block 1 (it will commit generation 2, with no cutover) is sealed elsewhere — the producer's own
  // tip stays at genesis — and generation 3 vouches for it.
  producer.setClockOverride(producer.getSlotStartTime(1));
  harness_.peer.setClockOverride(harness_.peer.getSlotStartTime(1));
  const auto none = BeaconCertificate::kNoCutover;
  Ledger::ChainNode block1 =
      makeNextBlockAtSlot(harness_.peer, harness_.genesis, 1, {certRecord(2, none, "", harness_.genesisKey)});
  const auto gen3 = certRecord(3, 1, block1.hash, harness_.genesisKey);
  ASSERT_EQ(producer.offerCertificate(gen3).value(), Offer::Newer);
  EXPECT_EQ(producer.offerCertificate(gen3).value(), Offer::Same);
  EXPECT_EQ(producer.offerCertificate(certRecord(3, 1, block1.hash, harness_.genesisKey)).value(), Offer::Conflict)
      << "another key for the generation held";
  EXPECT_EQ(producer.offerCertificate(certRecord(2, 1, block1.hash, harness_.genesisKey)).value(), Offer::Older);
  EXPECT_EQ(producer.offerCertificate(certRecord(1, 1, block1.hash, harness_.genesisKey)).value(), Offer::Older);
  EXPECT_FALSE(producer.offerCertificate(certRecord(4, 1, block1.hash, harness_.reserveKey)).isOk())
      << "not admin-signed";
  ASSERT_TRUE(producer.seenCertificate().has_value());
  EXPECT_EQ(producer.seenCertificate()->generation, 3u);
  EXPECT_EQ(producer.vouchedCutover(), std::make_optional(std::make_pair(uint64_t{1}, block1.hash)));
  ASSERT_TRUE(producer.currentCertificateRecord().has_value());
  EXPECT_EQ(producer.currentCertificateRecord()->data, gen3.data) << "STATUS serves the one held";

  EXPECT_TRUE(producer.verifySignedTip(tipAt(1)).isOk()) << "at the cutover";
  auto past = producer.verifySignedTip(tipAt(2));
  ASSERT_FALSE(past.isOk()) << "above the cutover";
  EXPECT_NE(past.error().message.find("past block 1"), std::string::npos) << past.error().message;

  Ledger::Block plain;
  plain.index = 1;
  EXPECT_TRUE(producer.checkSeenCutover(plain).isOk());
  plain.index = 2;
  EXPECT_FALSE(producer.checkSeenCutover(plain).isOk()) << "the beacon commits nothing past the cutover";
  plain.records.push_back(certRecord(2, none, "", harness_.genesisKey));
  EXPECT_TRUE(producer.checkSeenCutover(plain).isOk()) << "but a certificate";

  // Generation 2 on chain: generation 3 is still above it and stays held.
  ASSERT_TRUE(producer.addBlock(block1).isOk());
  ASSERT_TRUE(producer.seenCertificate().has_value());
  EXPECT_EQ(producer.seenCertificate()->generation, 3u);

  // Generation 3 on chain, right after the block it vouches for: the one held is dropped.
  producer.setClockOverride(producer.getSlotStartTime(2));
  Ledger::ChainNode block2 = makeNextBlockAtSlot(producer, block1, 2, {gen3});
  ASSERT_TRUE(producer.addBlock(block2).isOk());
  EXPECT_EQ(producer.getAuthority()->beacon.generation, 3u);
  EXPECT_FALSE(producer.seenCertificate().has_value());
  ASSERT_TRUE(producer.currentCertificateRecord().has_value());
  EXPECT_EQ(producer.currentCertificateRecord()->data, gen3.data) << "the latest on chain";
  EXPECT_EQ(producer.offerCertificate(gen3).value(), Offer::Older);
}

// beacon-authority B039: at the generation held out of band, a certificate with a cutover replaces one without, in
// the chain and in a trail alike; any other second certificate for it is refused, the first staying.
TEST_F(ChainComposeTest, BeaconCert_AtOneGenerationACutoverReplacesOneWithout) {
  const auto current = harness_.producer.getAuthority().value();
  const std::string net = harness_.producer.getNetworkId();
  const auto genesisTime = harness_.chainConfig.genesisTime;
  const auto none = BeaconCertificate::kNoCutover;
  uint64_t idem = 1;
  std::map<std::string, std::string> keys; // record data → the key it certifies
  auto certRecord = [&](uint64_t cutover) {
    BeaconCertificate cert = nextCertificate(current);
    cert.cutoverHeight = cutover;
    cert.cutoverHash = cutover == none ? "" : harness_.genesis.hash;
    auto record = makeBeaconCertRecord(cert, harness_.genesisKey, net, idem++, genesisTime);
    keys[record.data] = cert.publicKey;
    return record;
  };
  auto tipAt = [&](uint64_t height) {
    Client::SignedTip tip;
    tip.networkId = net;
    tip.generation = current.beacon.generation;
    tip.height = height;
    tip.blockHash = "block-" + std::to_string(height);
    tip.signature = utl::mlDsaSign(testBeaconKey().privateKey, tip.signingMessage()).value();
    return tip;
  };
  using Offer = Chain::CertificateOffer;
  const auto rotation = certRecord(none);
  const auto takeover = certRecord(0);
  const auto keyOf = [&keys](const Ledger::Record& record) { return keys.at(record.data); };

  // The rotation held first: the takeover replaces it.
  auto& chain = harness_.producer;
  ASSERT_EQ(chain.offerCertificate(rotation).value(), Offer::Newer);
  EXPECT_TRUE(chain.verifySignedTip(tipAt(1)).isOk()) << "a rotation bounds nothing";
  ASSERT_EQ(chain.offerCertificate(takeover).value(), Offer::Newer) << "a cutover over none";
  ASSERT_TRUE(chain.seenCertificate().has_value());
  EXPECT_EQ(chain.seenCertificate()->publicKey, keyOf(takeover));
  EXPECT_EQ(chain.seenCertificateRecord()->data, takeover.data);
  EXPECT_FALSE(chain.verifySignedTip(tipAt(1)).isOk()) << "the takeover's cutover bounds the generation in force";
  EXPECT_EQ(chain.offerCertificate(rotation).value(), Offer::Conflict) << "none over a cutover";
  EXPECT_EQ(chain.offerCertificate(certRecord(0)).value(), Offer::Conflict) << "a cutover over a cutover";
  EXPECT_EQ(chain.seenCertificate()->publicKey, keyOf(takeover));

  // The takeover held first: the rotation does not replace it.
  auto& other = harness_.peer;
  ASSERT_EQ(other.offerCertificate(takeover).value(), Offer::Newer);
  EXPECT_EQ(other.offerCertificate(rotation).value(), Offer::Conflict);
  EXPECT_EQ(other.seenCertificate()->publicKey, keyOf(takeover));

  // A trail, as a client checking tips builds one, alike in both orders.
  for (const bool rotationFirst : {true, false}) {
    auto trail = AuthorityTrail::fromGenesis(harness_.genesis.block);
    ASSERT_TRUE(trail.isOk()) << trail.error().message;
    ASSERT_TRUE(trail.value().acceptOutOfBand(rotationFirst ? rotation : takeover).isOk());
    ASSERT_TRUE(trail.value().acceptOutOfBand(rotationFirst ? takeover : rotation).isOk());
    EXPECT_FALSE(trail.value().verifyTip(tipAt(1)).isOk()) << "the takeover held, rotation first: " << rotationFirst;
    EXPECT_TRUE(trail.value().verifyTip(tipAt(0)).isOk()) << "at the cutover";
  }
  auto twoRotations = AuthorityTrail::fromGenesis(harness_.genesis.block);
  ASSERT_TRUE(twoRotations.isOk());
  ASSERT_TRUE(twoRotations.value().acceptOutOfBand(rotation).isOk());
  ASSERT_TRUE(twoRotations.value().acceptOutOfBand(certRecord(none)).isOk());
  EXPECT_TRUE(twoRotations.value().verifyTip(tipAt(1)).isOk()) << "a second rotation replaces nothing";
}

// beacon-authority B038: a node holding generation 2's certificate out of band (a rotation: no cutover) keeps the
// lowest tip of generation 2 it verifies, at h; until a block commits generation 2, generation 1 signs below h only.
// h only goes down; the tip goes with its certificate, stays when the block commits that certificate, and a trail a
// client builds takes it alike.
TEST_F(ChainComposeTest, BeaconCert_AHeldRotationIsBoundedByItsGenerationsLowestTip) {
  auto& producer = harness_.producer;
  const auto current = producer.getAuthority().value();
  const std::string net = producer.getNetworkId();
  const auto genesisTime = harness_.chainConfig.genesisTime;
  const auto key2 = makeKeyPair();
  uint64_t idem = 1;
  auto certRecord = [&](uint64_t cutover, const std::string& publicKey) {
    BeaconCertificate cert = nextCertificate(current);
    cert.publicKey = publicKey;
    cert.cutoverHeight = cutover;
    cert.cutoverHash = cutover == BeaconCertificate::kNoCutover ? "" : harness_.genesis.hash;
    return makeBeaconCertRecord(cert, harness_.genesisKey, net, idem++, genesisTime);
  };
  auto tipAt = [&](uint64_t generation, uint64_t height, const utl::MlDsaKeyPair& key) {
    Client::SignedTip tip;
    tip.networkId = net;
    tip.generation = generation;
    tip.height = height;
    tip.blockHash = "block-" + std::to_string(height);
    tip.signature = utl::mlDsaSign(key.privateKey, tip.signingMessage()).value();
    return tip;
  };
  const auto gen1 = [&](uint64_t height) { return tipAt(1, height, testBeaconKey()); };
  const auto gen2 = [&](uint64_t height) { return tipAt(2, height, key2); };
  const auto rotation = certRecord(BeaconCertificate::kNoCutover, key2.publicKey);

  ASSERT_EQ(producer.offerGenerationTip(gen1(6)).value(), true) << "the generation in force's, none held";
  ASSERT_EQ(producer.offerCertificate(rotation).value(), Chain::CertificateOffer::Newer);
  EXPECT_FALSE(producer.generationTip().has_value()) << "generation 1's tip went: 2 is the highest known";
  EXPECT_TRUE(producer.verifySignedTip(gen1(9)).isOk()) << "a rotation alone bounds nothing";

  ASSERT_EQ(producer.offerGenerationTip(gen2(5)).value(), true);
  EXPECT_FALSE(producer.verifySignedTip(gen1(5)).isOk()) << "at h";
  auto above = producer.verifySignedTip(gen1(9));
  ASSERT_FALSE(above.isOk()) << "above h";
  EXPECT_NE(above.error().message.find("at or above block 5"), std::string::npos) << above.error().message;
  EXPECT_TRUE(producer.verifySignedTip(gen1(4)).isOk()) << "below h";
  EXPECT_FALSE(producer.mayFollowTip(gen1(5)));
  EXPECT_TRUE(producer.mayFollowTip(gen1(4)));

  EXPECT_EQ(producer.offerGenerationTip(gen2(7)).value(), false) << "h only goes down";
  EXPECT_EQ(producer.offerGenerationTip(gen2(5)).value(), false);
  EXPECT_EQ(producer.offerGenerationTip(gen1(1)).value(), false) << "not the highest generation known";
  EXPECT_FALSE(producer.offerGenerationTip(tipAt(2, 1, testBeaconKey())).isOk()) << "not the held key";
  auto elsewhere = gen2(1);
  elsewhere.networkId = net + "-other";
  elsewhere.signature = utl::mlDsaSign(key2.privateKey, elsewhere.signingMessage()).value();
  EXPECT_FALSE(producer.offerGenerationTip(elsewhere).isOk()) << "another network";
  ASSERT_EQ(producer.generationTip()->height, 5u);
  ASSERT_EQ(producer.offerGenerationTip(gen2(3)).value(), true) << "lower";
  EXPECT_FALSE(producer.verifySignedTip(gen1(4)).isOk());
  EXPECT_TRUE(producer.verifySignedTip(gen1(2)).isOk());

  // A trail a client builds, handed the certificate and the tip, bounds alike.
  auto trail = AuthorityTrail::fromGenesis(harness_.genesis.block);
  ASSERT_TRUE(trail.isOk());
  EXPECT_FALSE(trail.value().acceptGenerationTip(gen2(3)).isOk()) << "no certificate held";
  ASSERT_TRUE(trail.value().acceptOutOfBand(rotation).isOk());
  EXPECT_FALSE(trail.value().acceptGenerationTip(gen1(3)).isOk()) << "not the held generation";
  ASSERT_EQ(trail.value().acceptGenerationTip(gen2(3)).value(), true);
  EXPECT_EQ(trail.value().acceptGenerationTip(gen2(4)).value(), false);
  EXPECT_FALSE(trail.value().verifyTip(gen1(3)).isOk());
  EXPECT_TRUE(trail.value().verifyTip(gen1(2)).isOk());
  trail.value().setSeenCertificate(std::nullopt);
  EXPECT_FALSE(trail.value().generationTip().has_value()) << "the tip goes with its certificate";

  // A takeover replacing the rotation (B039) drops the tip with it.
  auto& other = harness_.peer;
  ASSERT_EQ(other.offerCertificate(rotation).value(), Chain::CertificateOffer::Newer);
  ASSERT_EQ(other.offerGenerationTip(gen2(3)).value(), true);
  ASSERT_EQ(other.offerCertificate(certRecord(0, makeKeyPair().publicKey)).value(), Chain::CertificateOffer::Newer);
  EXPECT_FALSE(other.generationTip().has_value());

  // The block committing generation 2 keeps the tip: it is the generation in force's now.
  producer.setClockOverride(producer.getSlotStartTime(1));
  Ledger::ChainNode block1 = makeNextBlockAtSlot(producer, harness_.genesis, 1, {rotation});
  ASSERT_TRUE(producer.addBlock(block1).isOk());
  ASSERT_EQ(producer.getAuthority()->beacon.generation, 2u);
  EXPECT_FALSE(producer.seenCertificate().has_value());
  ASSERT_TRUE(producer.generationTip().has_value());
  EXPECT_EQ(producer.generationTip()->height, 3u);
  EXPECT_EQ(producer.offerGenerationTip(gen2(1)).value(), true) << "the beacon's own on the commit block, lower";
}

// beacon-authority bp2b: ranking upstreams. A tip is worth following only if this node could verify
// it — a generation in force or held, not past a held certificate's cutover — and the certificates'
// dial hints name where the beacon is reached.
TEST_F(ChainComposeTest, BeaconCert_RankingFollowsCertifiedGenerationsAndHints) {
  auto& producer = harness_.producer;
  const auto current = producer.getAuthority().value();
  const std::string net = producer.getNetworkId();
  auto tip = [&](uint64_t generation, uint64_t height) {
    Client::SignedTip t;
    t.networkId = net;
    t.generation = generation;
    t.height = height;
    t.blockHash = "block-" + std::to_string(height);
    return t; // unsigned: ranking only pre-checks, the sync verifies
  };
  EXPECT_TRUE(producer.mayFollowTip(tip(1, 9)));
  EXPECT_FALSE(producer.mayFollowTip(tip(2, 9))) << "no certificate here names generation 2: anyone can claim it";
  EXPECT_TRUE(producer.dialHints().empty());

  BeaconCertificate gen3 = nextCertificate(current);
  gen3.generation = 3;
  gen3.cutoverHeight = 4;
  gen3.cutoverHash = std::string(32, 'c');
  gen3.dialHints = {"/ip4/127.0.0.1/udp/9001/adp/2/p2p/gateway-a", "/ip4/127.0.0.1/udp/9002/adp/2/p2p/gateway-b"};
  ASSERT_EQ(
      producer
          .offerCertificate(makeBeaconCertRecord(gen3, harness_.genesisKey, net, 1, harness_.chainConfig.genesisTime))
          .value(),
      Chain::CertificateOffer::Newer);
  EXPECT_EQ(producer.dialHints(), gen3.dialHints);
  EXPECT_TRUE(producer.mayFollowTip(tip(3, 9))) << "the generation held";
  EXPECT_TRUE(producer.mayFollowTip(tip(2, 4))) << "an older one, up to the cutover";
  EXPECT_TRUE(producer.mayFollowTip(tip(1, 4)));
  EXPECT_FALSE(producer.mayFollowTip(tip(1, 5))) << "past the cutover";
  EXPECT_FALSE(producer.mayFollowTip(tip(4, 9))) << "above any certificate held";
}

// beacon-authority ba6 (B005): two tips of one generation and height naming different blocks are
// proof the beacon key signed twice. A node holding the evidence verifies no tip of that generation
// above its height — it commits nothing past it — until a later generation is certified, out of
// band or on chain.
TEST_F(ChainComposeTest, BeaconEquivocation_HaltsAboveItsHeightUntilALaterGeneration) {
  auto& producer = harness_.producer;
  const auto current = producer.getAuthority().value();
  const std::string net = producer.getNetworkId();
  auto tipBy = [&](const utl::MlDsaKeyPair& key, uint64_t generation, uint64_t height, const std::string& hash) {
    Client::SignedTip tip;
    tip.networkId = net;
    tip.generation = generation;
    tip.height = height;
    tip.blockHash = hash;
    tip.signature = utl::mlDsaSign(key.privateKey, tip.signingMessage()).value();
    return tip;
  };
  auto tipAt = [&](uint64_t height) { return tipBy(testBeaconKey(), 1, height, "block-" + std::to_string(height)); };
  using Offer = Chain::EquivocationOffer;

  // Shape: one network, generation and height, different blocks; a re-signed block is no evidence.
  const auto a = tipBy(testBeaconKey(), 1, 3, "block-3");
  EXPECT_FALSE(Client::Equivocation::of(a, tipBy(testBeaconKey(), 1, 3, "block-3")).has_value());
  EXPECT_FALSE(Client::Equivocation::of(a, tipBy(testBeaconKey(), 1, 4, "fork-3")).has_value());
  const auto fork = tipBy(testBeaconKey(), 1, 3, "fork-3");
  const auto evidence = Client::Equivocation::of(fork, a);
  ASSERT_TRUE(evidence.has_value());
  EXPECT_TRUE(Client::Equivocation::of(a, fork) == evidence) << "canonical order";

  // Refused: not the beacon's key; a generation no certificate here names.
  EXPECT_FALSE(producer.offerEquivocation(*Client::Equivocation::of(a, tipBy(makeKeyPair(), 1, 3, "fork-3"))).isOk());
  const auto gen2Key = makeKeyPair();
  auto unknown =
      producer.offerEquivocation(*Client::Equivocation::of(tipBy(gen2Key, 2, 3, "x"), tipBy(gen2Key, 2, 3, "y")));
  ASSERT_FALSE(unknown.isOk());
  EXPECT_NE(unknown.error().message.find("no certificate here names"), std::string::npos) << unknown.error().message;
  EXPECT_FALSE(producer.equivocation().has_value());

  // Kept: tips of generation 1 above block 3 no longer verify.
  EXPECT_TRUE(producer.verifySignedTip(tipAt(4)).isOk());
  ASSERT_EQ(producer.offerEquivocation(*evidence).value(), Offer::Newer);
  EXPECT_EQ(producer.offerEquivocation(*evidence).value(), Offer::Same);
  EXPECT_EQ(producer
                .offerEquivocation(
                    *Client::Equivocation::of(tipBy(testBeaconKey(), 1, 2, "x"), tipBy(testBeaconKey(), 1, 2, "y")))
                .value(),
            Offer::Ignored)
      << "one piece of evidence per generation";
  EXPECT_TRUE(producer.verifySignedTip(tipAt(3)).isOk()) << "at its height";
  auto halted = producer.verifySignedTip(tipAt(4));
  ASSERT_FALSE(halted.isOk());
  EXPECT_NE(halted.error().message.find("equivocation"), std::string::npos) << halted.error().message;

  // Resume out of band: a certificate of generation 2 supersedes it.
  BeaconCertificate next = nextCertificate(current);
  next.publicKey = gen2Key.publicKey;
  next.cutoverHeight = 5;
  next.cutoverHash = std::string(utl::SHA256_DIGEST_SIZE, '5'); // block 5 is not held here
  ASSERT_EQ(
      producer
          .offerCertificate(makeBeaconCertRecord(next, harness_.genesisKey, net, 1, harness_.chainConfig.genesisTime))
          .value(),
      Chain::CertificateOffer::Newer);
  EXPECT_FALSE(producer.equivocation().has_value()) << "resumed";
  EXPECT_TRUE(producer.verifySignedTip(tipAt(4)).isOk()) << "generation 1 up to the new cutover";
  EXPECT_EQ(producer.offerEquivocation(*evidence).value(), Offer::Ignored) << "superseded";

  // Evidence against the generation seen out of band verifies with its key.
  const auto gen2Evidence = Client::Equivocation::of(tipBy(gen2Key, 2, 6, "x"), tipBy(gen2Key, 2, 6, "y"));
  ASSERT_EQ(producer.offerEquivocation(*gen2Evidence).value(), Offer::Newer);
}

// ba6: committing a later certificate on chain resumes too.
TEST_F(ChainComposeTest, BeaconEquivocation_ResumesWhenALaterCertificateCommits) {
  auto& producer = harness_.producer;
  const std::string net = producer.getNetworkId();
  auto tipAt = [&](const std::string& hash) {
    Client::SignedTip tip;
    tip.networkId = net;
    tip.generation = 1;
    tip.height = 0;
    tip.blockHash = hash;
    tip.signature = utl::mlDsaSign(testBeaconKey().privateKey, tip.signingMessage()).value();
    return tip;
  };
  ASSERT_EQ(producer.offerEquivocation(*Client::Equivocation::of(tipAt("x"), tipAt("y"))).value(),
            Chain::EquivocationOffer::Newer);
  producer.setClockOverride(producer.getSlotStartTime(1));
  BeaconCertificate next = nextCertificate(producer.getAuthority().value());
  next.cutoverHeight = UINT64_MAX;
  Ledger::ChainNode block1 =
      makeNextBlockAtSlot(producer, harness_.genesis, 1,
                          {makeBeaconCertRecord(next, harness_.genesisKey, net, 1, harness_.chainConfig.genesisTime)});
  ASSERT_TRUE(producer.addBlock(block1).isOk());
  EXPECT_EQ(producer.getAuthority()->beacon.generation, 2u);
  EXPECT_FALSE(producer.equivocation().has_value());
}

namespace {

/** A T_RECOVERY naming `admins` (threshold `minSignatures`), signed by `signer`. */
Ledger::Record makeRecoveryRecord(const std::vector<utl::MlDsaKeyPair>& admins, uint8_t minSignatures,
                                  const utl::MlDsaKeyPair& signer, const std::string& networkId, uint64_t idem,
                                  int64_t genesisTime) {
  RecoveryAnnouncement announcement;
  announcement.networkId = networkId;
  for (const auto& admin : admins) {
    announcement.adminPublicKeys.push_back(admin.publicKey);
  }
  announcement.adminMinSignatures = minSignatures;
  Ledger::TxRecovery tx;
  tx.meta = announcement.ltsToString();
  tx.idempotentId = idem;
  tx.validationTsMin = genesisTime;
  tx.validationTsMax = genesisTime + 3600;
  return makeRecord(Ledger::T_RECOVERY, tx, signer, networkId);
}

} // namespace

// beacon-authority ba7 (B004 / B007): the recovery set announces a new admin set. While pending the
// admin set is frozen — no config update, no certificate, on chain or out of band — and the first
// block of the epoch `delayEpochs` later replaces it in place; from then on only the new admins sign.
TEST_F(ChainComposeTest, Recovery_FreezesTheAdminSetThenReplacesIt) {
  auto& producer = harness_.producer;
  const std::string net = producer.getNetworkId();
  const auto genesisTime = harness_.chainConfig.genesisTime;
  const auto oldKeys = producer.getAccount(AccountBuffer::ID_GENESIS).value().wallet.publicKeys;
  const std::vector<utl::MlDsaKeyPair> admins = {makeKeyPair(), makeKeyPair(), makeKeyPair()};
  ASSERT_EQ(producer.getAuthority()->recovery.delayEpochs, 3u);
  producer.setClockOverride(producer.getSlotStartTime(1));
  auto tryAdd = [&](const Ledger::Record& record) {
    AccountBuffer scratch;
    return producer.addBufferTransaction(scratch, record, kTestMinerId);
  };
  auto refusedWith = [&](const Ledger::Record& record, const std::string& why) {
    auto added = tryAdd(record);
    ASSERT_FALSE(added.isOk()) << why;
    EXPECT_NE(added.error().message.find(why), std::string::npos) << added.error().message;
  };

  // Only the recovery set announces; the new set must have the genesis shape.
  EXPECT_FALSE(tryAdd(makeRecoveryRecord(admins, 2, harness_.genesisKey, net, 1, genesisTime)).isOk())
      << "the admin set cannot announce";
  refusedWith(makeRecoveryRecord({admins[0], admins[1]}, 2, testRecoveryKey(), net, 2, genesisTime), "between 3 and");
  refusedWith(makeRecoveryRecord(admins, 1, testRecoveryKey(), net, 3, genesisTime), "minSignatures");

  // Announced in epoch 0: pending until epoch 3.
  Ledger::ChainNode block = makeNextBlockAtSlot(
      producer, harness_.genesis, 1, {makeRecoveryRecord(admins, 2, testRecoveryKey(), net, 4, genesisTime)});
  ASSERT_TRUE(producer.addBlock(block).isOk());
  ASSERT_TRUE(producer.getAuthority()->hasPendingRecovery);
  EXPECT_EQ(producer.getAuthority()->pendingRecovery.applyEpoch, 3u);
  EXPECT_EQ(producer.getAuthority()->pendingRecovery.announcedAt, 1u);
  EXPECT_EQ(producer.getAccount(AccountBuffer::ID_GENESIS).value().wallet.publicKeys, oldKeys) << "not yet";
  ASSERT_TRUE(producer.recoveryStatus().has_value()) << "STATUS shows it";
  EXPECT_EQ(producer.recoveryStatus()->applyEpoch, 3u);
  EXPECT_EQ(producer.recoveryStatus()->adminPublicKeys.size(), 3u);

  // Frozen: a second announcement, a config update, a certificate in a block or out of band.
  producer.setClockOverride(producer.getSlotStartTime(2));
  refusedWith(makeRecoveryRecord(admins, 2, testRecoveryKey(), net, 5, genesisTime), "already pending");
  ConfigUpdateProbe probe(harness_);
  auto config = probe.add([](auto& c) { c.maxTransactionsPerBlock += 1; });
  ASSERT_FALSE(config.isOk());
  EXPECT_NE(config.error().message.find("freezes the admin set"), std::string::npos) << config.error().message;
  const auto cert =
      makeBeaconCertRecord(nextCertificate(producer.getAuthority().value()), harness_.genesisKey, net, 6, genesisTime);
  refusedWith(cert, "freezes the admin set");
  EXPECT_FALSE(producer.offerCertificate(cert).isOk()) << "out of band too";

  // The first block of epoch 3 replaces the admin set before its records.
  producer.setClockOverride(producer.getSlotStartTime(30));
  block = makeNextBlockAtSlot(producer, block, 30, {makeReserveTransfer(harness_, 5, 7)});
  ASSERT_TRUE(producer.addBlock(block).isOk());
  EXPECT_FALSE(producer.getAuthority()->hasPendingRecovery);
  EXPECT_FALSE(producer.recoveryStatus().has_value());
  const auto admin = producer.getAccount(AccountBuffer::ID_GENESIS).value();
  ASSERT_EQ(admin.wallet.publicKeys.size(), 3u);
  EXPECT_EQ(admin.wallet.publicKeys[0], admins[0].publicKey);
  EXPECT_EQ(admin.wallet.minSignatures, 2u);

  // The old admin key signs nothing now; two of the new ones do.
  producer.setClockOverride(producer.getSlotStartTime(31));
  BeaconCertificate rotation = nextCertificate(producer.getAuthority().value());
  rotation.cutoverHeight = UINT64_MAX; // none
  auto byOldAdmin = tryAdd(makeBeaconCertRecord(rotation, harness_.genesisKey, net, 8, genesisTime));
  ASSERT_FALSE(byOldAdmin.isOk());
  EXPECT_NE(byOldAdmin.error().message.find("signature"), std::string::npos) << byOldAdmin.error().message;
  auto byNewAdmins = makeBeaconCertRecord(rotation, admins[0], net, 9, genesisTime);
  byNewAdmins.signatures.push_back(signMessage(admins[2], byNewAdmins.signingMessage(net)));
  auto accepted = tryAdd(byNewAdmins);
  EXPECT_TRUE(accepted.isOk()) << accepted.error().message;

  // A replay of the authority proof reaches the same: pending before epoch 3, replaced from it.
  auto proof = producer.authorityProof(block.block.index);
  ASSERT_TRUE(proof.isOk()) << proof.error().message;
  ASSERT_EQ(proof.value().steps.size(), 1u);
  auto before = AuthorityTrail::replayProof(harness_.genesis.block, proof.value(), 1, 2);
  ASSERT_TRUE(before.isOk()) << before.error().message;
  EXPECT_TRUE(before.value().authority().hasPendingRecovery);
  EXPECT_EQ(before.value().admin().publicKeys, oldKeys);
  auto after = AuthorityTrail::replayProof(harness_.genesis.block, proof.value(), block.block.index, 3);
  ASSERT_TRUE(after.isOk()) << after.error().message;
  EXPECT_TRUE(after.value().agrees(producer.getAuthority().value(), admin.wallet).isOk());
}

// beacon-authority bp1 (B023): a chain holding blocks above the cutover of a certificate it keeps
// out of band is ordered to rewind to the cutover; at or below it, nothing is ordered.
TEST_F(ChainComposeTest, BeaconCert_ACutoverBelowTheTipOrdersARewind) {
  auto& producer = harness_.producer;
  const auto current = producer.getAuthority().value();
  const std::string net = producer.getNetworkId();
  const auto genesisTime = harness_.chainConfig.genesisTime;
  producer.setClockOverride(producer.getSlotStartTime(1));
  Ledger::ChainNode block1 = makeNextBlockAtSlot(producer, harness_.genesis, 1, {makeReserveTransfer(harness_, 10, 1)});
  ASSERT_TRUE(producer.addBlock(block1).isOk());
  EXPECT_FALSE(producer.rewindOrder().has_value()) << "no certificate held out of band";

  uint64_t idem = 1;
  auto offer = [&](uint64_t generation, uint64_t cutover, const std::string& hash) {
    BeaconCertificate cert = nextCertificate(current);
    cert.generation = generation;
    cert.cutoverHeight = cutover;
    cert.cutoverHash = hash;
    return producer.offerCertificate(makeBeaconCertRecord(cert, harness_.genesisKey, net, idem++, genesisTime));
  };
  ASSERT_EQ(offer(2, 1, block1.hash).value(), Chain::CertificateOffer::Newer);
  EXPECT_FALSE(producer.rewindOrder().has_value()) << "the tip is at the cutover";
  EXPECT_FALSE(producer.cutoverForked());

  ASSERT_EQ(offer(3, 0, harness_.genesis.hash).value(), Chain::CertificateOffer::Newer); // block 1 is past it
  auto order = producer.rewindOrder();
  ASSERT_TRUE(order.has_value());
  EXPECT_EQ(order->keptUpTo, 0u);
  EXPECT_EQ(order->droppedUpTo, 1u);
  EXPECT_EQ(order->generation, 3u);
  EXPECT_FALSE(producer.cutoverForked());
  EXPECT_EQ(producer.rewindDepthSeconds(*order),
            std::optional<uint64_t>((block1.block.slot - harness_.genesis.block.slot) * producer.getSlotDuration()))
      << "slot time from the cutover block to the last block it drops";

  // bp2: a certificate vouching for another block 1 than this chain holds — a fork, or a mistake.
  ASSERT_EQ(offer(4, 1, std::string(utl::SHA256_DIGEST_SIZE, 'x')).value(), Chain::CertificateOffer::Newer);
  EXPECT_TRUE(producer.cutoverForked()) << "the node halts and alerts instead of rewinding";
}

// beacon-authority ba1: the recovery set and beacon certificate are not config — a config update
// must carry them unchanged (only their own records will change them).
TEST_F(ChainComposeTest, ConfigUpdate_CannotChangeTheAuthority) {
  auto& producer = harness_.producer;
  producer.setClockOverride(producer.getSlotStartTime(1));
  ConfigUpdateProbe probe(harness_);
  const std::string why = "cannot change the recovery set or beacon certificate";
  const std::vector<std::function<void(Chain::GenesisAccountMeta&)>> changes = {
      [](auto& gm) { gm.authority.recovery.delayEpochs += 1; },
      [](auto& gm) { gm.authority.recovery.publicKeys.push_back(makeKeyPair().publicKey); },
      [](auto& gm) { gm.authority.beacon.generation = 2; },
      [](auto& gm) { gm.authority.beacon.publicKey = makeKeyPair().publicKey; },
      [](auto& gm) { gm.authority = {}; },
  };
  for (size_t i = 0; i < changes.size(); ++i) {
    auto added = probe.addMeta(changes[i]);
    ASSERT_FALSE(added.isOk()) << "change " << i;
    EXPECT_NE(added.error().message.find(why), std::string::npos) << added.error().message;
  }
  auto unchanged = probe.addMeta([](auto& gm) { gm.config.maxTransactionsPerBlock += 1; });
  EXPECT_TRUE(unchanged.isOk()) << unchanged.error().message;
}

// Liveness settings in a config update (WIRE_SCHEMA § Config updates): heartbeats at least once an
// epoch; a miner due period of 0 or at least 12 hours of slots (5 s slots: 8640).
TEST_F(ChainComposeTest, ConfigUpdate_RefusesLivenessSettingsOutOfRange) {
  auto& producer = harness_.producer;
  ASSERT_EQ(harness_.chainConfig.slotDuration, 5u);
  ASSERT_EQ(harness_.chainConfig.slotsPerEpoch, 10u);
  producer.setClockOverride(producer.getSlotStartTime(1));
  ConfigUpdateProbe probe(harness_);
  auto tryConfig = [&](const std::function<void(Chain::BlockChainConfig&)>& change) { return probe.add(change); };
  auto refused = tryConfig([](auto& c) { c.heartbeatSlots = 11; });
  ASSERT_FALSE(refused.isOk());
  EXPECT_NE(refused.error().message.find("heartbeatSlots (11) cannot exceed slotsPerEpoch (10)"), std::string::npos)
      << refused.error().message;
  refused = tryConfig([](auto& c) { c.minerDueAfterSlots = 8639; });
  ASSERT_FALSE(refused.isOk());
  EXPECT_NE(refused.error().message.find("at least 8640"), std::string::npos) << refused.error().message;
  // The finality bound (projects/finality FN001): an hour to 30 days.
  for (uint64_t out : {uint64_t{0}, uint64_t{3599}, uint64_t{30 * 86400 + 1}}) {
    refused = tryConfig([out](auto& c) { c.finalitySeconds = out; });
    ASSERT_FALSE(refused.isOk()) << out;
    EXPECT_NE(refused.error().message.find("finalitySeconds must be between 3600 and 2592000"), std::string::npos)
        << refused.error().message;
  }
  for (const auto& ok : std::vector<std::function<void(Chain::BlockChainConfig&)>>{
           [](auto& c) { c.minerDueAfterSlots = 8640; }, [](auto& c) { c.minerDueAfterSlots = 0; },
           [](auto& c) { c.heartbeatSlots = 0; }, [](auto& c) { c.heartbeatSlots = 10; },
           [](auto& c) { c.finalitySeconds = 3600; }, [](auto& c) { c.finalitySeconds = 30 * 86400; }}) {
    auto added = tryConfig(ok);
    EXPECT_TRUE(added.isOk()) << added.error().message;
  }
}

TEST_F(ChainComposeTest, GenesisIssuance_CappedPerEpoch) {
  auto& producer = harness_.producer;
  auto issue = [&](uint64_t amount, uint64_t idem) {
    Ledger::TxDefault tx;
    tx.tokenId = AccountBuffer::ID_GENESIS;
    tx.fromWalletId = AccountBuffer::ID_GENESIS;
    tx.toWalletId = AccountBuffer::ID_RESERVE;
    tx.amount = amount;
    tx.fee = 1;
    tx.idempotentId = idem;
    tx.validationTsMin = harness_.chainConfig.genesisTime;
    tx.validationTsMax = harness_.chainConfig.genesisTime + 3600;
    return makeRecord(Ledger::T_DEFAULT, tx, harness_.genesisKey);
  };
  const int64_t reserveBefore =
      producer.getAccount(AccountBuffer::ID_RESERVE).value().wallet.mBalances.at(AccountBuffer::ID_GENESIS);

  // Epoch 0: 60 + 1 fee issued; another 50 + 1 would pass 100.
  Ledger::ChainNode block1 = makeNextBlockAtSlot(producer, harness_.genesis, 1, {issue(60, 1)});
  ASSERT_TRUE(producer.addBlock(block1).isOk());
  {
    auto leader = producer.getSlotLeader(2);
    ASSERT_TRUE(leader.isOk());
    auto block = producer.linkNextBlock(block1, 2, leader.value(), producer.getSlotEndTime(2), {issue(50, 2)});
    auto sealed = producer.sealBlock(block);
    ASSERT_FALSE(sealed.isOk());
    EXPECT_NE(sealed.error().message.find("maxIssuancePerEpoch"), std::string::npos) << sealed.error().message;
    producer.abandonSeal();
  }

  // Epoch 1: a fresh allowance.
  Ledger::ChainNode block2 = makeNextBlockAtSlot(producer, block1, harness_.chainConfig.slotsPerEpoch, {issue(90, 3)});
  ASSERT_TRUE(producer.addBlock(block2).isOk());
  EXPECT_EQ(producer.getAccount(AccountBuffer::ID_RESERVE).value().wallet.mBalances.at(AccountBuffer::ID_GENESIS),
            reserveBefore + 150);
}

// Miner state is chain-owned: an account cannot be created already registered (only genesis
// miners are, in the genesis block), and an update cannot change it — otherwise anyone could
// register without the fee and minimum stake, or reset its own missed-slot count.
TEST_F(ChainComposeTest, MinerStateCannotBeSetByAccountCreationOrUpdate) {
  auto& producer = harness_.producer;
  EXPECT_TRUE(producer.getAccount(kTestMinerId).value().wallet.miner.registered) << "genesis miner";
  const int64_t now = static_cast<int64_t>(std::time(nullptr)); // buffer admission checks wall time
  auto leader = producer.getSlotLeader(1);
  ASSERT_TRUE(leader.isOk());

  auto userKey = makeKeyPair();
  Client::UserAccount selfRegistered = makeUserAccount(userKey.publicKey, 10);
  selfRegistered.wallet.miner.registered = true;
  Ledger::TxNewUser nu;
  nu.fromWalletId = AccountBuffer::ID_RESERVE;
  nu.toWalletId = AccountBuffer::ID_FIRST_USER + 7;
  nu.amount = 10;
  nu.fee = 100;
  nu.meta = selfRegistered.ltsToString();
  nu.idempotentId = 1;
  nu.validationTsMin = now - 60;
  nu.validationTsMax = now + 60;
  {
    AccountBuffer scratch;
    auto added = producer.addBufferTransaction(
        scratch, makeRecord(Ledger::T_NEW_USER, nu, harness_.reserveKey, producer.getNetworkId()), leader.value());
    ASSERT_FALSE(added.isOk());
    EXPECT_NE(added.error().message.find("miner state"), std::string::npos) << added.error().message;
  }

  // The genesis miner tries to reset its own state through a self-update.
  Client::UserAccount update;
  update.wallet = producer.getAccount(kTestMinerId).value().wallet;
  update.wallet.miner.missedDue = 0;
  update.wallet.miner.lastProducedSlot = 999;
  update.wallet.mBalances[AccountBuffer::ID_GENESIS] -= 100; // pays its fee
  update.meta = AccountAttachment::emptySerialized();
  Ledger::TxUserUpdate uu;
  uu.walletId = kTestMinerId;
  uu.fee = 100;
  uu.meta = update.ltsToString();
  uu.idempotentId = 2;
  uu.validationTsMin = now - 60;
  uu.validationTsMax = now + 60;
  {
    AccountBuffer scratch;
    auto added = producer.addBufferTransaction(
        scratch, makeRecord(Ledger::T_USER_UPDATE, uu, harness_.reserveKey, producer.getNetworkId()), leader.value());
    ASSERT_FALSE(added.isOk());
    EXPECT_NE(added.error().message.find("miner state"), std::string::npos) << added.error().message;
  }
}

// A leader's draft checks each record against the keys the draft holds, as the seal does: after an
// update rotates an account's keys, a record signed with the old key is refused in the draft (the
// seal would refuse it and lose the slot), and one signed with the new key applies.
TEST_F(ChainComposeTest, ADraftChecksSignaturesAgainstTheKeysItHolds) {
  auto& producer = harness_.producer;
  auto leader = producer.getSlotLeader(1);
  ASSERT_TRUE(leader.isOk());
  const auto held = producer.getAccount(kTestMinerId).value();
  const auto nextKey = makeKeyPair();

  // The rotation, then a payment by the rotated account, valid around `at`.
  auto records = [&](int64_t at, const utl::MlDsaKeyPair& payKey) {
    Client::UserAccount update;
    update.wallet = held.wallet;
    update.wallet.publicKeys = {nextKey.publicKey};
    update.wallet.minSignatures = 1;
    update.meta = AccountAttachment::emptySerialized();
    Ledger::TxUserUpdate uu;
    uu.walletId = kTestMinerId;
    uu.fee = 100;
    uu.meta = update.ltsToString();
    uu.idempotentId = 3;
    uu.validationTsMin = at - 60;
    uu.validationTsMax = at + 60;
    Ledger::TxDefault pay;
    pay.tokenId = AccountBuffer::ID_GENESIS;
    pay.fromWalletId = kTestMinerId;
    pay.toWalletId = AccountBuffer::ID_RESERVE;
    pay.amount = 1;
    pay.fee = 1;
    pay.idempotentId = 4;
    pay.validationTsMin = at - 60;
    pay.validationTsMax = at + 60;
    return std::vector<Ledger::Record>{
        makeRecord(Ledger::T_USER_UPDATE, uu, harness_.reserveKey, producer.getNetworkId()),
        makeRecord(Ledger::T_DEFAULT, pay, payKey, producer.getNetworkId())};
  };

  // The draft runs on the wall clock.
  const int64_t now = static_cast<int64_t>(std::time(nullptr));
  const auto oldKey = records(now, harness_.reserveKey);
  const auto newKey = records(now, nextKey);
  AccountBuffer draft;
  ASSERT_TRUE(producer.addBufferTransaction(draft, oldKey[0], leader.value()).isOk());
  EXPECT_FALSE(producer.addBufferTransaction(draft, oldKey[1], leader.value()).isOk()) << "the rotated-out key";
  auto added = producer.addBufferTransaction(draft, newKey[1], leader.value());
  ASSERT_TRUE(added.isOk()) << added.error().message;

  // The seal (slot 1 of a chain starting at 0) agrees: the new key's payment applies.
  auto block = makeNextBlockAtSlot(producer, harness_.genesis, 1, records(5, nextKey));
  ASSERT_TRUE(producer.addBlock(block).isOk());
  EXPECT_EQ(producer.getAccount(kTestMinerId).value().wallet.publicKeys, std::vector<std::string>{nextKey.publicKey});
}

// An account update replaces keys and meta; the balances stay the chain's, whatever the update
// carries — they move while the account's holders sign it (transfers in, renewals, issuing).
TEST_F(ChainComposeTest, AnAccountUpdateKeepsTheChainsBalances) {
  auto& producer = harness_.producer;
  const int64_t now = static_cast<int64_t>(std::time(nullptr));
  auto leader = producer.getSlotLeader(1);
  ASSERT_TRUE(leader.isOk());
  const auto held = producer.getAccount(kTestMinerId).value();
  const auto nextKey = makeKeyPair();

  Client::UserAccount update;
  update.wallet = held.wallet;
  update.wallet.publicKeys = {nextKey.publicKey};
  update.wallet.minSignatures = 1;
  update.wallet.mBalances[AccountBuffer::ID_GENESIS] += 5000; // stale or wrong: not used
  update.wallet.mBalances[kTestMinerId] = -77;
  update.meta = AccountAttachment::emptySerialized();
  Ledger::TxUserUpdate uu;
  uu.walletId = kTestMinerId;
  uu.fee = 100;
  uu.meta = update.ltsToString();
  uu.idempotentId = 3;
  uu.validationTsMin = now - 60;
  uu.validationTsMax = now + 60;
  AccountBuffer scratch;
  auto added = producer.addBufferTransaction(
      scratch, makeRecord(Ledger::T_USER_UPDATE, uu, harness_.reserveKey, producer.getNetworkId()), leader.value());
  ASSERT_TRUE(added.isOk()) << added.error().message;
  auto after = scratch.getAccount(kTestMinerId);
  ASSERT_TRUE(after.isOk());
  EXPECT_EQ(after.value().wallet.publicKeys, std::vector<std::string>{nextKey.publicKey});
  EXPECT_EQ(after.value().wallet.mBalances.at(AccountBuffer::ID_GENESIS),
            held.wallet.mBalances.at(AccountBuffer::ID_GENESIS) - 100);
  EXPECT_EQ(after.value().wallet.mBalances.count(kTestMinerId), 0u);

  // Its fee is still paid: an update it cannot pay is refused.
  uu.fee = static_cast<uint64_t>(held.wallet.mBalances.at(AccountBuffer::ID_GENESIS)) + 1;
  uu.idempotentId = 4;
  AccountBuffer scratch2;
  EXPECT_FALSE(producer
                   .addBufferTransaction(
                       scratch2, makeRecord(Ledger::T_USER_UPDATE, uu, harness_.reserveKey, producer.getNetworkId()),
                       leader.value())
                   .isOk());
}

namespace {

/** A funded user account (block at `slot`), for miner-registration tests. */
struct FundedUser {
  uint64_t id = 0;
  utl::MlDsaKeyPair key;
  Ledger::ChainNode block;
};

FundedUser addFundedUser(ComposeHarness& h, const Ledger::ChainNode& previous, uint64_t slot, uint64_t id,
                         int64_t balance) {
  FundedUser user;
  user.id = id;
  user.key = makeKeyPair();
  testLeaderKeys()[id] = user.key; // it may lead slots once registered as a miner
  Ledger::TxNewUser nu;
  nu.fromWalletId = AccountBuffer::ID_RESERVE;
  nu.toWalletId = id;
  nu.amount = static_cast<uint64_t>(balance);
  nu.fee = 6; // meta fee 1 + newAccountFee 5
  nu.meta = makeUserAccount(user.key.publicKey, balance).ltsToString();
  nu.idempotentId = id;
  nu.validationTsMin = h.chainConfig.genesisTime;
  nu.validationTsMax = h.chainConfig.genesisTime + 3600;
  user.block = makeNextBlockAtSlot(h.producer, previous, slot,
                                   {makeRecord(Ledger::T_NEW_USER, nu, h.reserveKey, h.producer.getNetworkId())});
  EXPECT_TRUE(h.producer.addBlock(user.block).isOk());
  return user;
}

Ledger::Record minerTx(ComposeHarness& h, const FundedUser& user, uint16_t type, uint64_t fee, uint64_t idem) {
  Ledger::TxMinerRegister tx;
  tx.walletId = user.id;
  tx.fee = fee;
  tx.idempotentId = idem;
  tx.validationTsMin = h.chainConfig.genesisTime;
  tx.validationTsMax = h.chainConfig.genesisTime + 3600;
  Ledger::Record rec;
  rec.type = type;
  rec.data = utl::binaryPack(static_cast<const Ledger::TxMiner&>(tx));
  rec.signatures = {signMessage(user.key, rec.signingMessage(h.producer.getNetworkId()))};
  return rec;
}

/** T_MINER_PRODUCER_KEY for account `id`, certifying `producerKey` (empty: clearing it), signed by `signer`. */
Ledger::Record producerKeyTx(ComposeHarness& h, uint64_t id, const utl::MlDsaKeyPair& signer,
                             const std::string& producerKey, uint64_t fee, uint64_t idem) {
  Ledger::TxMinerProducerKey tx;
  tx.walletId = id;
  tx.producerKey = producerKey;
  tx.fee = fee;
  tx.idempotentId = idem;
  tx.validationTsMin = h.chainConfig.genesisTime;
  tx.validationTsMax = h.chainConfig.genesisTime + 3600;
  return makeRecord(Ledger::T_MINER_PRODUCER_KEY, tx, signer, h.producer.getNetworkId());
}

} // namespace

// Registration: the account opts in itself, pays the meta fee + minerRegistrationFee (7), keeps
// at least minerMinStake (50) after the fee; revoke opts out. System accounts never mine.
TEST_F(ChainComposeTest, MinerRegisterAndRevoke) {
  auto& producer = harness_.producer;
  FundedUser rich = addFundedUser(harness_, harness_.genesis, 1, AccountBuffer::ID_FIRST_USER + 1, 1000);
  FundedUser poor = addFundedUser(harness_, rich.block, 2, AccountBuffer::ID_FIRST_USER + 2, 55);
  producer.setClockOverride(producer.getSlotStartTime(3)); // the buffer path checks validity windows
  auto tryAdd = [&](const Ledger::Record& rec) {
    AccountBuffer scratch;
    return producer.addBufferTransaction(scratch, rec, producer.getSlotLeader(3).value());
  };
  auto refusedWith = [&](const Ledger::Record& rec, const std::string& why) {
    auto added = tryAdd(rec);
    ASSERT_FALSE(added.isOk()) << why;
    EXPECT_NE(added.error().message.find(why), std::string::npos) << added.error().message;
  };

  refusedWith(minerTx(harness_, rich, Ledger::T_MINER_REGISTER, 7, 10), "fee below minimum 8");
  refusedWith(minerTx(harness_, poor, Ledger::T_MINER_REGISTER, 8, 10), "minerMinStake"); // 55 - 8 < 50
  refusedWith(minerTx(harness_, rich, Ledger::T_MINER_REVOKE, 1, 11), "not a registered miner");
  FundedUser reserve{AccountBuffer::ID_RESERVE, harness_.reserveKey, {}};
  refusedWith(minerTx(harness_, reserve, Ledger::T_MINER_REGISTER, 8, 12), "System accounts");

  // Registered in a block: fee paid to the fee account, due clock starts at this slot.
  const int64_t feeBefore =
      producer.getAccount(AccountBuffer::ID_FEE).value().wallet.mBalances.at(AccountBuffer::ID_GENESIS);
  Ledger::ChainNode registered =
      makeNextBlockAtSlot(producer, poor.block, 3, {minerTx(harness_, rich, Ledger::T_MINER_REGISTER, 8, 20)});
  ASSERT_TRUE(producer.addBlock(registered).isOk());
  auto account = producer.getAccount(rich.id).value();
  EXPECT_TRUE(account.wallet.miner.registered);
  EXPECT_EQ(account.wallet.miner.lastProducedSlot, 3u);
  EXPECT_EQ(account.wallet.mBalances.at(AccountBuffer::ID_GENESIS), 1000 - 8);
  EXPECT_EQ(producer.getAccount(AccountBuffer::ID_FEE).value().wallet.mBalances.at(AccountBuffer::ID_GENESIS),
            feeBefore + 8);
  refusedWith(minerTx(harness_, rich, Ledger::T_MINER_REGISTER, 8, 21), "already a registered miner");

  // Revoke: meta fee only.
  Ledger::ChainNode revoked =
      makeNextBlockAtSlot(producer, registered, 4, {minerTx(harness_, rich, Ledger::T_MINER_REVOKE, 1, 22)});
  ASSERT_TRUE(producer.addBlock(revoked).isOk());
  EXPECT_FALSE(producer.getAccount(rich.id).value().wallet.miner.registered);
}

// Miner producer keys (WIRE_SCHEMA § Miner producer keys): the account certifies one public key, of its
// key type and none of its own keys, for a meta-size fee; certifying the key in force again, or
// clearing none, is refused; a system account has none. A miner's sign-in is checked against it, the
// account's own transactions still against the account's keys.
TEST_F(ChainComposeTest, MinerProducerKey_CertifiedCheckedAndCleared) {
  auto& producer = harness_.producer;
  FundedUser user = addFundedUser(harness_, harness_.genesis, 1, AccountBuffer::ID_FIRST_USER + 1, 1000);
  producer.setClockOverride(producer.getSlotStartTime(2));
  auto tryAdd = [&](const Ledger::Record& rec) {
    AccountBuffer scratch;
    return producer.addBufferTransaction(scratch, rec, producer.getSlotLeader(2).value());
  };
  auto refusedWith = [&](const Ledger::Record& rec, const std::string& why) {
    auto added = tryAdd(rec);
    ASSERT_FALSE(added.isOk()) << why;
    EXPECT_NE(added.error().message.find(why), std::string::npos) << added.error().message;
  };
  const auto hot = makeKeyPair();
  refusedWith(producerKeyTx(harness_, user.id, user.key, hot.publicKey, 0, 10), "fee below minimum 1");
  refusedWith(producerKeyTx(harness_, user.id, user.key, user.key.publicKey, 1, 11), "one of the account's own keys");
  refusedWith(producerKeyTx(harness_, user.id, user.key, "not a key", 1, 12), "ML-DSA-65 public key");
  refusedWith(producerKeyTx(harness_, user.id, user.key, "", 1, 13), "no producer key to clear");
  refusedWith(producerKeyTx(harness_, AccountBuffer::ID_RESERVE, harness_.reserveKey, hot.publicKey, 1, 14),
              "System accounts");
  EXPECT_FALSE(tryAdd(producerKeyTx(harness_, user.id, hot, hot.publicKey, 1, 15)).isOk())
      << "the producer key does not certify itself: the account's keys sign";

  Ledger::ChainNode certified =
      makeNextBlockAtSlot(producer, user.block, 2, {producerKeyTx(harness_, user.id, user.key, hot.publicKey, 1, 20)});
  ASSERT_TRUE(producer.addBlock(certified).isOk());
  auto account = producer.getAccount(user.id).value();
  EXPECT_EQ(account.wallet.miner.producerKey, hot.publicKey);
  EXPECT_FALSE(account.wallet.miner.registered) << "a key may be certified before the account registers";
  EXPECT_EQ(account.wallet.mBalances.at(AccountBuffer::ID_GENESIS), 1000 - 1);
  producer.setClockOverride(producer.getSlotStartTime(3));
  refusedWith(producerKeyTx(harness_, user.id, user.key, hot.publicKey, 1, 21), "already in force");

  // A sign-in is the producer key's; the account's transactions stay its own keys'.
  const std::string message = "a miner's sign-in";
  EXPECT_TRUE(producer.verifyProducerSignatures(user.id, message, {signMessage(hot, message)}).isOk());
  EXPECT_FALSE(producer.verifyProducerSignatures(user.id, message, {signMessage(user.key, message)}).isOk());
  EXPECT_TRUE(producer.verifyAccountSignatures(user.id, message, {signMessage(user.key, message)}).isOk());
  EXPECT_FALSE(producer.verifyAccountSignatures(user.id, message, {signMessage(hot, message)}).isOk());

  Ledger::ChainNode cleared =
      makeNextBlockAtSlot(producer, certified, 3, {producerKeyTx(harness_, user.id, user.key, "", 1, 22)});
  ASSERT_TRUE(producer.addBlock(cleared).isOk());
  EXPECT_FALSE(producer.getAccount(user.id).value().wallet.miner.hasProducerKey());
  EXPECT_TRUE(producer.verifyProducerSignatures(user.id, message, {signMessage(user.key, message)}).isOk())
      << "cleared: the account's keys sign again";
}

// A block is signed by its leader's signing keys as held before it: the block certifying a producer
// key by the account's keys, every later block by the producer key alone.
TEST_F(ChainComposeTest, MinerProducerKey_SignsBlocksFromTheNextBlock) {
  auto& producer = harness_.producer;
  auto& peer = harness_.peer;
  const utl::MlDsaKeyPair accountKey = testLeaderKeys().at(kTestMinerId);
  const auto hot = makeKeyPair();
  Ledger::ChainNode certified = makeNextBlockAtSlot(
      producer, harness_.genesis, 1, {producerKeyTx(harness_, kTestMinerId, accountKey, hot.publicKey, 1, 30)});
  ASSERT_TRUE(producer.addBlock(certified).isOk());
  auto taken = peer.addBlock(certified);
  ASSERT_TRUE(taken.isOk()) << "signed by the account's keys, in force before it: " << taken.error().message;

  Ledger::ChainNode next = makeNextBlockAtSlot(producer, certified, 2, {makeReserveTransfer(harness_, 10, 31)});
  auto refused = peer.addBlock(next); // signed by the account's key, as the fixture's leader keys are
  ASSERT_FALSE(refused.isOk()) << "the account's keys no longer sign its blocks";
  EXPECT_NE(refused.error().message.find("not signed by its slot leader"), std::string::npos)
      << refused.error().message;
  next.block.producerSignatures = {
      signMessage(hot, Ledger::Block::producerSigningMessage(peer.getNetworkId(), next.hash))};
  auto added = peer.addBlock(next);
  EXPECT_TRUE(added.isOk()) << added.error().message;
}

// Only registered miners are elected; a registration joins the committee of the epoch after the
// next (each epoch's committee is the snapshot taken at the previous epoch's first block), a revoke
// leaves it the same way. Funded accounts that never registered are never candidates (before: every
// funded account was, miner or not).
TEST_F(ChainComposeTest, OnlyRegisteredMinersAreElectedFromTheEpochAfterNext) {
  auto& producer = harness_.producer;
  auto committee = [&]() {
    std::set<uint64_t> ids;
    for (const auto& s : producer.getStakeholders()) {
      ids.insert(s.id);
    }
    return ids;
  };
  FundedUser miner = addFundedUser(harness_, harness_.genesis, 1, AccountBuffer::ID_FIRST_USER + 1, 1000);
  FundedUser idle = addFundedUser(harness_, miner.block, 2, AccountBuffer::ID_FIRST_USER + 2, 5000);
  Ledger::ChainNode registered =
      makeNextBlockAtSlot(producer, idle.block, 3, {minerTx(harness_, miner, Ledger::T_MINER_REGISTER, 8, 30)});
  ASSERT_TRUE(producer.addBlock(registered).isOk());
  EXPECT_EQ(committee(), std::set<uint64_t>{kTestMinerId}) << "epoch 0's committee predates the registration";

  // Epoch 1 (slots 10..19): its committee is epoch 0's snapshot (slot 1), before the registration;
  // its first block takes epoch 1's snapshot, with the new miner.
  Ledger::ChainNode epoch1 = makeNextBlockAtSlot(producer, registered, 10, {makeReserveTransfer(harness_, 5, 31)});
  ASSERT_TRUE(producer.addBlock(epoch1).isOk());
  EXPECT_EQ(committee(), std::set<uint64_t>{kTestMinerId}) << "fixed at epoch 0's start";

  Ledger::ChainNode revoked =
      makeNextBlockAtSlot(producer, epoch1, 11, {minerTx(harness_, miner, Ledger::T_MINER_REVOKE, 1, 32)});
  ASSERT_TRUE(producer.addBlock(revoked).isOk());
  // Epoch 2: epoch 1's snapshot, registered and not yet revoked.
  Ledger::ChainNode epoch2 = makeNextBlockAtSlot(producer, revoked, 20, {makeReserveTransfer(harness_, 5, 33)});
  ASSERT_TRUE(producer.addBlock(epoch2).isOk());
  EXPECT_EQ(committee(), (std::set<uint64_t>{kTestMinerId, miner.id}));
  EXPECT_FALSE(committee().contains(idle.id)) << "funded but never registered";
  // Epoch 3: epoch 2's snapshot, after the revoke.
  Ledger::ChainNode epoch3 = makeNextBlockAtSlot(producer, epoch2, 30, {makeReserveTransfer(harness_, 5, 34)});
  ASSERT_TRUE(producer.addBlock(epoch3).isOk());
  EXPECT_EQ(committee(), std::set<uint64_t>{kTestMinerId});
}

// Miner liveness (WIRE_SCHEMA § Miner registration and liveness): due after 3 slots, 2 misses in
// a row deregister, 2 epochs of cool-down.
class MinerLivenessTest : public ::testing::Test {
protected:
  void SetUp() override {
    harness_.SetUp([](Chain::BlockChainConfig& c) {
      c.minerDueAfterSlots = 3;
      c.minerMaxMissedSlots = 2;
      c.minerReregisterCooldownEpochs = 2;
    });
  }
  void TearDown() override { harness_.TearDown(); }

  void lead(uint64_t slot, uint64_t id) {
    harness_.producer.forceSlotLeader(slot, id);
    harness_.peer.forceSlotLeader(slot, id);
  }
  /** Seal on the producer, then admit on the peer (the full apply path) — both banks must agree. */
  Ledger::ChainNode commit(const Ledger::ChainNode& previous, uint64_t slot,
                           const std::vector<Ledger::Record>& records) {
    harness_.producer.setClockOverride(harness_.producer.getSlotStartTime(slot));
    harness_.peer.setClockOverride(harness_.peer.getSlotStartTime(slot));
    Ledger::ChainNode block = makeNextBlockAtSlot(harness_.producer, previous, slot, records);
    EXPECT_TRUE(harness_.producer.addBlock(block).isOk()) << "producer commit at slot " << slot;
    auto peerAdd = harness_.peer.addBlock(block);
    EXPECT_TRUE(peerAdd.isOk()) << "peer admit at slot " << slot << ": "
                                << (peerAdd.isOk() ? "" : peerAdd.error().message);
    return block;
  }
  Client::MinerState minerOf(uint64_t id) { return harness_.peer.getAccount(id).value().wallet.miner; }

  ComposeHarness harness_;
};

// A due miner's empty block is admitted however short the tip lag; a miner that is not due still
// needs the heartbeat lag.
TEST_F(MinerLivenessTest, DueMinerEmptyBlockAccepted) {
  auto& producer = harness_.producer;
  ASSERT_EQ(producer.getHeartbeatSlots(), 10u);
  ASSERT_EQ(minerOf(kTestMinerId).lastProducedSlot, 0u);

  // Slot 2: lag 2, last block 2 slots old — neither rule admits an empty block.
  lead(2, kTestMinerId);
  producer.setClockOverride(producer.getSlotStartTime(2));
  Ledger::ChainNode early = producer.linkNextBlock(harness_.genesis, 2, kTestMinerId, producer.getSlotEndTime(2), {});
  auto seal = producer.sealBlock(early);
  ASSERT_FALSE(seal.isOk()) << "not due yet";
  EXPECT_NE(seal.error().message.find("Empty heartbeat premature"), std::string::npos) << seal.error().message;
  EXPECT_FALSE(producer.isMinerDue(kTestMinerId, 2));

  // Slot 3: due (3 slots since slot 0): the empty block is accepted and resets the clock.
  lead(3, kTestMinerId);
  EXPECT_TRUE(producer.isMinerDue(kTestMinerId, 3));
  Ledger::ChainNode heartbeat = commit(harness_.genesis, 3, {});
  ASSERT_TRUE(heartbeat.block.records.empty());
  EXPECT_EQ(minerOf(kTestMinerId).lastProducedSlot, 3u);
  EXPECT_FALSE(producer.isMinerDue(kTestMinerId, 4));
}

// beacon-authority bp3: the block after a beacon outage commits the new beacon's certificate (with
// a cutover). Its skipped slots are the outage, not missed leaders: nobody is charged. And the
// certificate commits although its validity window ended long ago — it waited out of band for the
// new beacon; a certificate without a cutover still needs its window.
TEST_F(MinerLivenessTest, TheBlockAfterABeaconOutageChargesNoMisses) {
  auto& producer = harness_.producer;
  for (uint64_t slot = 1; slot < 40; ++slot) {
    lead(slot, kTestMinerId);
  }
  FundedUser user = addFundedUser(harness_, harness_.genesis, 1, AccountBuffer::ID_FIRST_USER + 1, 1000);
  harness_.peer.setClockOverride(harness_.peer.getSlotStartTime(1));
  ASSERT_TRUE(harness_.peer.addBlock(user.block).isOk());
  Ledger::ChainNode block = commit(user.block, 2, {minerTx(harness_, user, Ledger::T_MINER_REGISTER, 8, 50)});
  lead(4, user.id);
  lead(5, user.id); // due by then: a miss, were it charged

  const std::string net = producer.getNetworkId();
  auto expiredCertificate = [&](uint64_t cutover, const std::string& hash, uint64_t idem) {
    BeaconCertificate cert = nextCertificate(producer.getAuthority().value());
    cert.cutoverHeight = cutover;
    cert.cutoverHash = hash;
    Ledger::Record record = makeBeaconCertRecord(cert, harness_.genesisKey, net, idem, 0);
    auto tx = utl::binaryUnpack<Ledger::TxBeaconCert>(record.data).value();
    tx.validationTsMax = 10; // slots 0..2: over before slot 6
    record.data = utl::binaryPack(tx);
    record.signatures = {utl::mlDsaSign(harness_.genesisKey.privateKey, record.signingMessage(net)).value()};
    return record;
  };
  producer.setClockOverride(producer.getSlotStartTime(6));
  AccountBuffer scratch;
  auto stale =
      producer.addBufferTransaction(scratch, expiredCertificate(BeaconCertificate::kNoCutover, "", 51), kTestMinerId);
  ASSERT_FALSE(stale.isOk()) << "no cutover: its window still applies";
  EXPECT_NE(stale.error().message.find("outside validation window"), std::string::npos) << stale.error().message;

  block = commit(block, 6, {expiredCertificate(block.block.index, block.hash, 52)});
  EXPECT_EQ(harness_.peer.getAuthority()->beacon.generation, 2u) << "committed after its window";
  EXPECT_EQ(minerOf(user.id).missedDue, 0u) << "the outage is not the leaders'";
  EXPECT_TRUE(minerOf(user.id).registered);

  // The next block charges as usual: slots 7..8 skipped, the user due and elected for 8.
  lead(8, user.id);
  block = commit(block, 9, {makeReserveTransfer(harness_, 5, 53)});
  EXPECT_EQ(minerOf(user.id).missedDue, 1u);
}

// A skipped slot counts a miss only for a due elected leader; producing resets the count; the
// limit deregisters and the cool-down then refuses re-registration until it has passed.
TEST_F(MinerLivenessTest, DueMissesDeregisterAndCoolDownBlocksReregistration) {
  auto& producer = harness_.producer;
  for (uint64_t slot = 1; slot < 40; ++slot) {
    lead(slot, kTestMinerId);
  }
  FundedUser user = addFundedUser(harness_, harness_.genesis, 1, AccountBuffer::ID_FIRST_USER + 1, 1000);
  harness_.peer.setClockOverride(harness_.peer.getSlotStartTime(1));
  ASSERT_TRUE(harness_.peer.addBlock(user.block).isOk());
  Ledger::ChainNode block = commit(user.block, 2, {minerTx(harness_, user, Ledger::T_MINER_REGISTER, 8, 40)});
  ASSERT_EQ(minerOf(user.id).lastProducedSlot, 2u);

  // Slots 3..5 skipped: the user leads 4 (not due: 2 slots) and 5 (due: 3 slots) → one miss.
  lead(4, user.id);
  lead(5, user.id);
  block = commit(block, 6, {makeReserveTransfer(harness_, 5, 41)});
  EXPECT_EQ(minerOf(user.id).missedDue, 1u);
  EXPECT_EQ(minerOf(kTestMinerId).missedDue, 0u) << "the producer led slot 3 but was not due";

  // The user shows up: the count resets and its clock restarts.
  lead(7, user.id);
  block = commit(block, 7, {makeReserveTransfer(harness_, 5, 42)});
  EXPECT_EQ(minerOf(user.id).missedDue, 0u);
  EXPECT_EQ(minerOf(user.id).lastProducedSlot, 7u);

  // Epoch 1: two due misses in a row (slots 13, 14) deregister it, recording the epoch.
  block = commit(block, 10, {makeReserveTransfer(harness_, 5, 43)});
  lead(13, user.id);
  lead(14, user.id);
  block = commit(block, 15, {makeReserveTransfer(harness_, 5, 44)});
  const Client::MinerState dropped = minerOf(user.id);
  EXPECT_FALSE(dropped.registered);
  EXPECT_EQ(dropped.missedDue, 0u);
  EXPECT_EQ(dropped.autoDeregisteredEpoch, 1u);

  // Cool-down: 2 epochs from epoch 1 — refused in epoch 2, allowed from epoch 3.
  producer.setClockOverride(producer.getSlotStartTime(21));
  AccountBuffer scratch;
  auto refused =
      producer.addBufferTransaction(scratch, minerTx(harness_, user, Ledger::T_MINER_REGISTER, 8, 45), kTestMinerId);
  ASSERT_FALSE(refused.isOk());
  EXPECT_NE(refused.error().message.find("cool-down until epoch 3"), std::string::npos) << refused.error().message;
  block = commit(block, 30, {minerTx(harness_, user, Ledger::T_MINER_REGISTER, 8, 46)});
  EXPECT_TRUE(minerOf(user.id).registered);
  EXPECT_EQ(minerOf(user.id).autoDeregisteredEpoch, Client::MinerState::kNever);
}

// Producer statistics (WIRE_SCHEMA § Producer statistics): a range's blocks by producer, the fees in
// them, and the misses charged to due leaders — the same on the node that sealed and the one that
// admitted the blocks.
TEST_F(MinerLivenessTest, ProducerStatsCountBlocksFeesAndChargedMisses) {
  for (uint64_t slot = 1; slot < 40; ++slot) {
    lead(slot, kTestMinerId);
  }
  FundedUser user = addFundedUser(harness_, harness_.genesis, 1, AccountBuffer::ID_FIRST_USER + 1, 1000);
  harness_.peer.setClockOverride(harness_.peer.getSlotStartTime(1));
  ASSERT_TRUE(harness_.peer.addBlock(user.block).isOk());
  std::vector<Ledger::ChainNode> blocks = {user.block};
  blocks.push_back(commit(blocks.back(), 2, {minerTx(harness_, user, Ledger::T_MINER_REGISTER, 8, 40)}));
  lead(4, user.id);
  lead(5, user.id);
  blocks.push_back(commit(blocks.back(), 6, {makeReserveTransfer(harness_, 5, 41)})); // charges the user once
  lead(7, user.id);
  blocks.push_back(commit(blocks.back(), 7, {makeReserveTransfer(harness_, 5, 42)})); // the user produces

  uint64_t fees = 0;
  for (const auto& block : blocks) {
    for (const auto& record : block.block.records) {
      fees += std::visit(
          [](const auto& tx) -> uint64_t {
            if constexpr (std::is_base_of_v<Ledger::TxCommon, std::decay_t<decltype(tx)>>) {
              return tx.fee;
            } else {
              return 0;
            }
          },
          record.decode().value());
    }
  }
  const uint64_t next = blocks.back().block.index + 1;
  for (Chain* node : {&harness_.producer, &harness_.peer}) {
    auto stats = node->producerStats(0, next);
    ASSERT_TRUE(stats.isOk()) << stats.error().message;
    EXPECT_EQ(stats.value().blocks, blocks.size()) << "block 0 is not counted";
    EXPECT_EQ(stats.value().fees, fees);
    EXPECT_EQ(stats.value().nextBlockId, next);
    EXPECT_EQ(stats.value().firstSlot, 1u);
    EXPECT_EQ(stats.value().lastSlot, 7u);
    ASSERT_EQ(stats.value().producers.size(), 2u);
    const auto& miner = stats.value().producers[0];
    const auto& newcomer = stats.value().producers[1];
    EXPECT_EQ(miner.accountId, kTestMinerId);
    EXPECT_EQ(miner.blocks, blocks.size() - 1);
    EXPECT_EQ(miner.missesCharged, 0u) << "it led slot 3 but was not due";
    EXPECT_EQ(newcomer.accountId, user.id);
    EXPECT_EQ(newcomer.blocks, 1u);
    EXPECT_EQ(newcomer.missesCharged, 1u);
    EXPECT_EQ(miner.fees + newcomer.fees, fees);

    // A range of one block; a range past the tip stops at the tip.
    auto one = node->producerStats(blocks[2].block.index, blocks[2].block.index + 1);
    ASSERT_TRUE(one.isOk());
    EXPECT_EQ(one.value().blocks, 1u);
    ASSERT_EQ(one.value().producers.size(), 2u);
    EXPECT_EQ(one.value().producers[1].missesCharged, 1u);
    auto past = node->producerStats(next - 1, next + 100);
    ASSERT_TRUE(past.isOk());
    EXPECT_EQ(past.value().blocks, 1u);
    EXPECT_EQ(past.value().nextBlockId, next);
  }
}

// WIRE_SCHEMA § Account proofs: what a wallet checks so as to believe no node — from the genesis hash
// it pinned, block 0; the authority proof to the beacon key; the signed tip; the blocks under it; the
// account in the tip block's state root.
TEST_F(ChainComposeTest, AClientProvesAnAccountFromThePinnedGenesis) {
  auto& peer = harness_.peer;
  FundedUser user = addFundedUser(harness_, harness_.genesis, 1, AccountBuffer::ID_FIRST_USER + 1, 1000);
  peer.setClockOverride(peer.getSlotStartTime(1));
  ASSERT_TRUE(peer.addBlock(user.block).isOk());
  const uint64_t height = user.block.block.index;
  const Ledger::ChainNode genesis = peer.readBlock(0).value();
  const Ledger::ChainNode tipBlock = peer.readBlock(height).value();

  // Block 0 and the authority, from the pinned hash.
  EXPECT_FALSE(verify::checkGenesis(genesis, std::string(32, '\x01')).isOk()) << "not the pinned hash";
  auto authority = peer.authorityProof(height);
  ASSERT_TRUE(authority.isOk()) << authority.error().message;
  auto trail = verify::authorityAt(genesis, genesis.hash, authority.value(), height, tipBlock.block.epoch);
  ASSERT_TRUE(trail.isOk()) << trail.error().message;
  const Client::SignedTip tip = signTip(peer, height, 1, testBeaconKey());
  EXPECT_TRUE(trail.value().verifyTip(tip).isOk());
  EXPECT_FALSE(trail.value().verifyTip(signTip(peer, height, 1, makeKeyPair())).isOk()) << "not the beacon's";

  // The blocks under the tip, by their hashes.
  EXPECT_TRUE(verify::checkBlocksUnderTip(tip, {tipBlock, genesis}).isOk());
  Ledger::ChainNode altered = tipBlock;
  altered.block.stateRoot = std::string(32, '\x02');
  EXPECT_FALSE(verify::checkBlocksUnderTip(tip, {altered}).isOk()) << "its hash no longer matches";
  EXPECT_FALSE(verify::checkBlocksUnderTip(tip, {genesis}).isOk()) << "not the tip's block";

  // The account, in the tip block's state root.
  auto proof = peer.accountProof(user.id);
  ASSERT_TRUE(proof.isOk()) << proof.error().message;
  EXPECT_EQ(proof.value().blockId, height);
  EXPECT_LT(proof.value().siblings.size(), 16u) << "empty subtrees are left out";
  auto proven = verify::checkAccountProof(tipBlock.block, proof.value(), user.id);
  ASSERT_TRUE(proven.isOk()) << proven.error().message;
  ASSERT_TRUE(proven.value().wallet.has_value());
  EXPECT_EQ(proven.value().wallet->mBalances, peer.getAccount(user.id).value().wallet.mBalances);

  Client::AccountProof richer = proof.value();
  richer.wallet.mBalances[AccountBuffer::ID_GENESIS] += 1'000'000;
  EXPECT_FALSE(verify::checkAccountProof(tipBlock.block, richer, user.id).isOk()) << "a balance the root does not hold";
  Client::AccountProof hidden = proof.value();
  hidden.present = false;
  EXPECT_FALSE(verify::checkAccountProof(tipBlock.block, hidden, user.id).isOk()) << "the account is there";
  EXPECT_FALSE(verify::checkAccountProof(genesis.block, proof.value(), user.id).isOk()) << "another block";
  Client::AccountProof longer = proof.value();
  longer.siblings.push_back(std::string(32, '\x03'));
  EXPECT_FALSE(verify::checkAccountProof(tipBlock.block, longer, user.id).isOk());

  // An account nobody holds is proven absent.
  auto absent = peer.accountProof(user.id + 1000);
  ASSERT_TRUE(absent.isOk()) << absent.error().message;
  auto none = verify::checkAccountProof(tipBlock.block, absent.value(), user.id + 1000);
  ASSERT_TRUE(none.isOk()) << none.error().message;
  EXPECT_FALSE(none.value().wallet.has_value());

  // A genuine proof answers only for the account it is of: not another one, present or absent.
  EXPECT_FALSE(verify::checkAccountProof(tipBlock.block, proof.value(), user.id + 1000).isOk())
      << "the user's proof for another id";
  EXPECT_FALSE(verify::checkAccountProof(tipBlock.block, absent.value(), user.id).isOk())
      << "another id's absence for the user";
}

// projects/account-recovery: an account's recovery set stands above its keys. The keys name the first
// set; after that only the set changes itself. An announcement freezes the account (its keys sign
// nothing) until the first epoch starting at least the delay later applies it — on both nodes alike;
// only the set withdraws it.
TEST_F(MinerLivenessTest, AnAccountsRecoverySetStandsAboveItsKeys) {
  auto& producer = harness_.producer;
  auto& peer = harness_.peer;
  for (uint64_t slot = 1; slot < 40; ++slot) {
    lead(slot, kTestMinerId);
  }
  FundedUser user = addFundedUser(harness_, harness_.genesis, 1, AccountBuffer::ID_FIRST_USER + 3, 100000);
  peer.setClockOverride(peer.getSlotStartTime(1));
  ASSERT_TRUE(peer.addBlock(user.block).isOk());
  const auto guardian = makeKeyPair();
  const auto guardian2 = makeKeyPair();
  const auto nextKey = makeKeyPair();
  const int64_t from = harness_.chainConfig.genesisTime;
  // Slots of 5 s, epochs of 10 slots: half an epoch is 25 s.
  const uint64_t halfEpoch = chain_tx::minRecoveryDelaySeconds(harness_.chainConfig);
  ASSERT_EQ(halfEpoch, 25u);

  auto update = [&](const utl::MlDsaKeyPair& signer, uint64_t idem, const Client::AccountRecovery& recovery) {
    Client::UserAccount account{peer.getAccount(user.id).value().wallet, AccountAttachment::emptySerialized()};
    account.wallet.recovery = recovery;
    Ledger::TxUserUpdate uu;
    uu.walletId = user.id;
    uu.fee = 5000;
    uu.meta = account.ltsToString();
    uu.idempotentId = idem;
    uu.validationTsMin = from;
    uu.validationTsMax = from + 3600;
    return makeRecord(Ledger::T_USER_UPDATE, uu, signer, producer.getNetworkId());
  };
  auto act = [&](const utl::MlDsaKeyPair& signer, uint64_t idem, const AccountRecoveryAction& action) {
    Ledger::TxAccountRecovery tx;
    tx.walletId = user.id;
    tx.meta = action.ltsToString();
    tx.fee = minimumFeeFor(harness_.chainConfig, Ledger::TypedTx(tx)).value();
    tx.idempotentId = idem;
    tx.validationTsMin = from;
    tx.validationTsMax = from + 3600;
    return makeRecord(Ledger::T_ACCOUNT_RECOVERY, tx, signer, producer.getNetworkId());
  };
  AccountRecoveryAction announce;
  announce.kind = AccountRecoveryAction::ANNOUNCE;
  announce.publicKeys = {nextKey.publicKey};
  announce.minSignatures = 1;
  AccountRecoveryAction withdraw;
  withdraw.kind = AccountRecoveryAction::WITHDRAW;
  auto pay = [&](const utl::MlDsaKeyPair& signer, uint64_t idem) {
    Ledger::TxDefault tx;
    tx.tokenId = AccountBuffer::ID_GENESIS;
    tx.fromWalletId = user.id;
    tx.toWalletId = AccountBuffer::ID_FEE;
    tx.amount = 10;
    tx.fee = 1;
    tx.idempotentId = idem;
    tx.validationTsMin = from;
    tx.validationTsMax = from + 3600;
    return makeRecord(Ledger::T_DEFAULT, tx, signer, producer.getNetworkId());
  };
  auto refused = [&](const Ledger::Record& record) {
    AccountBuffer scratch;
    return !producer.addBufferTransaction(scratch, record, kTestMinerId).isOk();
  };
  auto recovery = [&] { return peer.getAccount(user.id).value().wallet.recovery; };
  // Blocks in every slot up to `slot` (the miner misses none: missing slots would deregister it).
  uint64_t filler = 100;
  auto upTo = [&](Ledger::ChainNode block, uint64_t slot) {
    for (uint64_t s = block.block.slot + 1; s < slot; ++s) {
      block = commit(block, s, {makeReserveTransfer(harness_, 5, filler++)});
    }
    return block;
  };

  // The account's keys name the first set: the guardian, a delay of half an epoch at least.
  Client::AccountRecovery set;
  set.publicKeys = {guardian.publicKey};
  set.minSignatures = 1;
  set.delaySeconds = halfEpoch - 1;
  EXPECT_TRUE(refused(update(user.key, 9, set))) << "less than half an epoch";
  set.delaySeconds = halfEpoch;
  EXPECT_TRUE(refused(act(guardian, 20, announce))) << "no recovery set yet";
  Ledger::ChainNode block = commit(user.block, 2, {update(user.key, 10, set)});
  ASSERT_EQ(recovery(), set);

  // From then on the account's keys cannot change it, nor remove it; the set changes itself.
  Client::AccountRecovery other = set;
  other.publicKeys = {guardian2.publicKey};
  EXPECT_TRUE(refused(update(user.key, 11, other))) << "only the set changes the set";
  EXPECT_TRUE(refused(update(user.key, 12, Client::AccountRecovery{}))) << "nor removes it";
  AccountRecoveryAction change;
  change.kind = AccountRecoveryAction::CHANGE;
  change.publicKeys = {guardian2.publicKey};
  change.minSignatures = 1;
  change.delaySeconds = halfEpoch;
  EXPECT_TRUE(refused(act(user.key, 21, change))) << "the account's key is not the set";
  block = commit(block, 3, {act(guardian, 22, change)});
  EXPECT_EQ(recovery().publicKeys, std::vector<std::string>{guardian2.publicKey});
  EXPECT_TRUE(refused(act(guardian, 23, announce))) << "the old set acts no more";

  // Announced at slot 8: epoch 1 starts 2 slots (10 s) later, too soon; epoch 2 it is.
  block = commit(upTo(block, 8), 8, {act(guardian2, 24, announce)});
  ASSERT_TRUE(recovery().pending);
  EXPECT_EQ(recovery().applyEpoch, 2u) << "the first epoch starting 25 s after slot 8";
  EXPECT_EQ(recovery().nextPublicKeys, std::vector<std::string>{nextKey.publicKey});
  // The owner's wallet sees it, proven.
  auto proof = peer.accountProof(user.id);
  ASSERT_TRUE(proof.isOk()) << proof.error().message;
  auto proven = verify::checkAccountProof(peer.readBlock(block.block.index).value().block, proof.value(), user.id);
  ASSERT_TRUE(proven.isOk()) << proven.error().message;
  EXPECT_TRUE(proven.value().wallet->recovery.pending);

  // Frozen: the account's keys sign nothing — no payment, no update; only the set withdraws it.
  EXPECT_TRUE(refused(pay(user.key, 30))) << "frozen";
  EXPECT_TRUE(refused(update(user.key, 13, recovery()))) << "frozen";
  EXPECT_TRUE(refused(act(guardian2, 25, announce))) << "one announcement at a time";
  EXPECT_TRUE(refused(act(guardian2, 26, change))) << "the set is not changed while it waits";
  EXPECT_TRUE(refused(act(user.key, 27, withdraw))) << "the account's key does not withdraw it";
  block = commit(block, 9, {act(guardian2, 28, withdraw)});
  EXPECT_FALSE(recovery().pending);
  // A producer key the account certifies (whoever holds its keys may): the recovery clears it below.
  const auto hot = makeKeyPair();
  block = commit(upTo(block, 11), 11,
                 {pay(user.key, 31), producerKeyTx(harness_, user.id, user.key, hot.publicKey, 1, 34)});
  ASSERT_EQ(peer.getAccount(user.id).value().wallet.miner.producerKey, hot.publicKey);

  // Announced again at slot 12 (earliest slot 17): the first block of epoch 2 applies it, on both nodes.
  block = commit(block, 12, {act(guardian2, 29, announce)});
  EXPECT_EQ(recovery().applyEpoch, 2u);
  EXPECT_TRUE(refused(producerKeyTx(harness_, user.id, user.key, makeKeyPair().publicKey, 1, 35)))
      << "frozen: its keys certify no producer key either";
  block = commit(upTo(block, 18), 18, {makeReserveTransfer(harness_, 5, 60)});
  EXPECT_EQ(peer.getAccount(user.id).value().wallet.publicKeys, std::vector<std::string>{user.key.publicKey})
      << "not yet: still epoch 1";
  block = commit(upTo(block, 21), 21, {makeReserveTransfer(harness_, 5, 61)});
  for (Chain* node : {&producer, &peer}) {
    const auto after = node->getAccount(user.id).value().wallet;
    EXPECT_EQ(after.publicKeys, std::vector<std::string>{nextKey.publicKey});
    EXPECT_EQ(after.minSignatures, 1u);
    EXPECT_FALSE(after.recovery.pending);
    EXPECT_EQ(after.recovery.publicKeys, std::vector<std::string>{guardian2.publicKey}) << "the set stays";
    EXPECT_FALSE(after.miner.hasProducerKey()) << "the new keys name the next producer key";
  }
  // The new key signs for the account; the old one no longer does.
  EXPECT_TRUE(refused(pay(user.key, 32)));
  block = commit(block, 22, {pay(nextKey, 33)});
}

TEST(AccountRecoveryPolicyTest, ASetHasKeysAThresholdAndHalfAnEpochOfDelay) {
  BlockChainConfig config;
  config.slotDuration = 5;
  config.slotsPerEpoch = 10;
  const std::optional<BlockChainConfig> withConfig = config;
  Client::AccountRecovery none;
  EXPECT_TRUE(chain_tx::validateRecoverySet(none, AccountBuffer::ID_FIRST_USER, withConfig).isOk());
  Client::AccountRecovery set;
  set.publicKeys = {makeKeyPair().publicKey, makeKeyPair().publicKey};
  set.minSignatures = 2;
  set.delaySeconds = 25;
  EXPECT_TRUE(chain_tx::validateRecoverySet(set, AccountBuffer::ID_FIRST_USER, withConfig).isOk());
  EXPECT_TRUE(chain_tx::validateRecoverySet(set, AccountBuffer::ID_FIRST_ISSUED, withConfig).isOk()) << "issuers too";
  for (uint64_t id :
       {AccountBuffer::ID_RESERVE, AccountBuffer::ID_REGISTRAR, AccountBuffer::ID_FEE, AccountBuffer::ID_RECYCLE}) {
    EXPECT_TRUE(chain_tx::validateRecoverySet(set, id, withConfig).isOk()) << "system account " << id;
  }
  EXPECT_FALSE(chain_tx::validateRecoverySet(set, AccountBuffer::ID_GENESIS, withConfig).isOk())
      << "genesis: its way back is the genesis recovery set";
  Client::AccountRecovery short_ = set;
  short_.delaySeconds = 24;
  EXPECT_FALSE(chain_tx::validateRecoverySet(short_, AccountBuffer::ID_FIRST_USER, withConfig).isOk());
  Client::AccountRecovery tooMany = set;
  tooMany.minSignatures = 3;
  EXPECT_FALSE(chain_tx::validateRecoverySet(tooMany, AccountBuffer::ID_FIRST_USER, withConfig).isOk());
  Client::AccountRecovery twice = set;
  twice.publicKeys[1] = twice.publicKeys[0];
  EXPECT_FALSE(chain_tx::validateRecoverySet(twice, AccountBuffer::ID_FIRST_USER, withConfig).isOk());
  Client::AccountRecovery announced = set;
  announced.pending = true;
  EXPECT_FALSE(chain_tx::validateRecoverySet(announced, AccountBuffer::ID_FIRST_USER, withConfig).isOk())
      << "an announcement is the chain's";
  Client::AccountRecovery stray;
  stray.delaySeconds = 30;
  EXPECT_FALSE(chain_tx::validateRecoverySet(stray, AccountBuffer::ID_FIRST_USER, withConfig).isOk());

  // The first epoch starting at least the delay after the slot: never the epoch's next start too soon.
  EXPECT_EQ(chain_tx::recoveryApplyEpoch(config, 8, 25), 2u);       // slot 8 + 5 = 13 → epoch 2 (slot 20)
  EXPECT_EQ(chain_tx::recoveryApplyEpoch(config, 5, 25), 1u);       // 5 + 5 = 10 → epoch 1, at the edge
  EXPECT_EQ(chain_tx::recoveryApplyEpoch(config, 0, 26), 1u);       // 26 s is 6 slots → epoch 1
  EXPECT_EQ(chain_tx::recoveryApplyEpoch(config, 3, 86400), 1729u); // a day: 17,280 slots on
}

// projects/domains: issued accounts get their domain from the registrar — at creation or later, once —
// and both directions are proven under the state root.
TEST_F(MinerLivenessTest, TheRegistrarGivesIssuedAccountsDomainsProvenBothWays) {
  auto& producer = harness_.producer;
  auto& peer = harness_.peer;
  for (uint64_t slot = 1; slot < 20; ++slot) {
    lead(slot, kTestMinerId);
  }
  const auto& registrarKey = harness_.recycleKey; // the harness's registrar signs with it
  const int64_t from = harness_.chainConfig.genesisTime;
  const uint64_t acme = AccountBuffer::ID_FIRST_ISSUED + 5;
  const uint64_t plain = AccountBuffer::ID_FIRST_ISSUED + 6;
  const uint64_t user = AccountBuffer::ID_FIRST_USER + 9;
  uint64_t idem = 500;

  auto newAccount = [&](uint64_t fromId, const utl::MlDsaKeyPair& signer, uint64_t id, const std::string& domain) {
    Client::UserAccount account = makeUserAccount(makeKeyPair().publicKey, 1000);
    account.wallet.domain = domain;
    Ledger::TxNewUser nu;
    nu.fromWalletId = fromId;
    nu.toWalletId = id;
    nu.amount = 1000;
    nu.meta = account.ltsToString();
    nu.fee = minimumFeeFor(harness_.chainConfig, Ledger::TypedTx(nu)).value();
    nu.idempotentId = ++idem;
    nu.validationTsMin = from;
    nu.validationTsMax = from + 3600;
    return makeRecord(Ledger::T_NEW_USER, nu, signer, producer.getNetworkId());
  };
  auto assign = [&](const utl::MlDsaKeyPair& signer, uint64_t id, const std::string& domain) {
    Ledger::TxDomainAssign tx;
    tx.walletId = id;
    tx.domain = domain;
    tx.fee = minimumFeeFor(harness_.chainConfig, Ledger::TypedTx(tx)).value();
    tx.idempotentId = ++idem;
    tx.validationTsMin = from;
    tx.validationTsMax = from + 3600;
    return makeRecord(Ledger::T_DOMAIN_ASSIGN, tx, signer, producer.getNetworkId());
  };
  auto refused = [&](const Ledger::Record& record) {
    AccountBuffer scratch;
    return !producer.addBufferTransaction(scratch, record, kTestMinerId).isOk();
  };

  // The reserve funds the registrar.
  Ledger::TxDefault fund;
  fund.tokenId = AccountBuffer::ID_GENESIS;
  fund.fromWalletId = AccountBuffer::ID_RESERVE;
  fund.toWalletId = AccountBuffer::ID_REGISTRAR;
  fund.amount = 100000;
  fund.fee = 1;
  fund.idempotentId = ++idem;
  fund.validationTsMin = from;
  fund.validationTsMax = from + 3600;
  Ledger::ChainNode block =
      commit(harness_.genesis, 1, {makeRecord(Ledger::T_DEFAULT, fund, harness_.reserveKey, producer.getNetworkId())});

  // Created with a domain: 4–7 capital letters, by the registrar; a user account has none.
  EXPECT_TRUE(refused(newAccount(AccountBuffer::ID_REGISTRAR, registrarKey, acme, "ABC"))) << "the system's length";
  EXPECT_TRUE(refused(newAccount(AccountBuffer::ID_REGISTRAR, registrarKey, acme, "Acme"))) << "capitals only";
  EXPECT_TRUE(refused(newAccount(AccountBuffer::ID_REGISTRAR, registrarKey, acme, "ACMECORP"))) << "7 at most";
  EXPECT_TRUE(refused(newAccount(AccountBuffer::ID_RESERVE, harness_.reserveKey, user, "BOBCO"))) << "users have none";
  block = commit(block, 2,
                 {newAccount(AccountBuffer::ID_REGISTRAR, registrarKey, acme, "ACME"),
                  newAccount(AccountBuffer::ID_REGISTRAR, registrarKey, plain, ""),
                  newAccount(AccountBuffer::ID_RESERVE, harness_.reserveKey, user, "")});
  for (Chain* node : {&producer, &peer}) {
    EXPECT_EQ(node->getAccount(acme).value().wallet.domain, "ACME");
    ASSERT_TRUE(node->findDomain("ACME").has_value());
    EXPECT_EQ(node->findDomain("ACME")->accountId, acme);
  }
  EXPECT_TRUE(
      refused(newAccount(AccountBuffer::ID_REGISTRAR, registrarKey, AccountBuffer::ID_FIRST_ISSUED + 7, "ACME")))
      << "taken";
  EXPECT_TRUE(refused(newAccount(AccountBuffer::ID_RESERVE, harness_.reserveKey, AccountIds::ID_LIMIT, "")))
      << "account ids stay below 2^63";

  // Given later, once, by the registrar only.
  EXPECT_TRUE(refused(assign(registrarKey, acme, "SHOPCO"))) << "it has one";
  EXPECT_TRUE(refused(assign(registrarKey, plain, "ACME"))) << "taken";
  EXPECT_TRUE(refused(assign(registrarKey, plain, "SHO"))) << "the system's length";
  EXPECT_TRUE(refused(assign(registrarKey, user, "BOBCO"))) << "a user account";
  EXPECT_TRUE(refused(assign(harness_.reserveKey, plain, "SHOPCO"))) << "the registrar signs";
  block = commit(block, 3, {assign(registrarKey, plain, "SHOPCO")});
  EXPECT_EQ(peer.getAccount(plain).value().wallet.domain, "SHOPCO");
  EXPECT_TRUE(refused(assign(registrarKey, plain, "OTHERCO"))) << "never changed";

  // Proven both ways on the peer: domain → account, and the account's leaf carries its domain.
  const Ledger::Block tip = peer.readBlock(block.block.index).value().block;
  auto proof = peer.domainProof("SHOPCO");
  ASSERT_TRUE(proof.isOk()) << proof.error().message;
  auto proven = verify::checkDomainProof(tip, proof.value(), "SHOPCO");
  ASSERT_TRUE(proven.isOk()) << proven.error().message;
  ASSERT_TRUE(proven.value().accountId.has_value());
  EXPECT_EQ(*proven.value().accountId, plain);
  Client::DomainProof lying = proof.value();
  lying.accountId = acme;
  EXPECT_FALSE(verify::checkDomainProof(tip, lying, "SHOPCO").isOk()) << "a node cannot point a domain elsewhere";
  Client::DomainProof hidden = proof.value();
  hidden.present = false;
  EXPECT_FALSE(verify::checkDomainProof(tip, hidden, "SHOPCO").isOk()) << "nor hide it";
  EXPECT_FALSE(verify::checkDomainProof(tip, proof.value(), "ACME").isOk()) << "nor answer for another domain";
  auto absent = peer.domainProof("NOBODY");
  ASSERT_TRUE(absent.isOk());
  auto none = verify::checkDomainProof(tip, absent.value(), "NOBODY");
  ASSERT_TRUE(none.isOk()) << none.error().message;
  EXPECT_FALSE(none.value().accountId.has_value());
  auto accountProof = peer.accountProof(plain);
  ASSERT_TRUE(accountProof.isOk());
  auto account = verify::checkAccountProof(tip, accountProof.value(), plain);
  ASSERT_TRUE(account.isOk()) << account.error().message;
  EXPECT_EQ(account.value().wallet->domain, "SHOPCO");
  EXPECT_FALSE(peer.domainProof("shopco").isOk()) << "stored as capitals";
}

TEST(DomainTest, LettersOnlyTheLengthTellsTheKindAndKeysNeverMeetAccounts) {
  using namespace chain_domain;
  EXPECT_TRUE(validateFor("PPL", AccountIds::ID_GENESIS).isOk());
  EXPECT_TRUE(validateFor("R", AccountIds::ID_RESERVE).isOk());
  EXPECT_FALSE(validateFor("ACME", AccountIds::ID_RESERVE).isOk()) << "4 letters is an issuer's";
  EXPECT_TRUE(validateFor("ACME", AccountIds::ID_FIRST_ISSUED).isOk());
  EXPECT_TRUE(validateFor("SHOPPER", AccountIds::ID_FIRST_USER - 1).isOk());
  EXPECT_FALSE(validateFor("ABC", AccountIds::ID_FIRST_ISSUED).isOk()) << "1-3 letters are the system's";
  EXPECT_FALSE(validateFor("SHOPPERS", AccountIds::ID_FIRST_ISSUED).isOk());
  EXPECT_FALSE(validateFor("ACME", AccountIds::ID_FIRST_USER).isOk()) << "users have none";
  EXPECT_FALSE(validateFor("AC1E", AccountIds::ID_FIRST_ISSUED).isOk());
  EXPECT_FALSE(validateFor("", AccountIds::ID_FIRST_ISSUED).isOk());
  EXPECT_EQ(normalize("acme").value_or(""), "ACME");
  EXPECT_FALSE(normalize("ac-me").has_value());
  EXPECT_EQ(treeKey("A"), AccountIds::ID_LIMIT + 1);
  EXPECT_NE(treeKey("A"), treeKey("AA"));
  EXPECT_LT(treeKey("ZZZZZZZ"), AccountIds::ID_LIMIT + (1ULL << 34));
  EXPECT_NE(leafHash("ACME", 5), leafHash("ACME", 6));

  chain_genesis::SystemNames names = chain_genesis::defaultSystemNames();
  EXPECT_TRUE(chain_genesis::checkNames(names).isOk());
  EXPECT_EQ(names.genesis, "PPL");
  names.fee = names.reserve;
  EXPECT_FALSE(chain_genesis::checkNames(names).isOk()) << "two the same";
  names = chain_genesis::defaultSystemNames();
  names.registrar = "REGS";
  EXPECT_FALSE(chain_genesis::checkNames(names).isOk()) << "4 letters";
}

TEST(DomainTest, AnEndedAccountsDomainIsFreeAgainAndTheRootFollows) {
  AccountBuffer bank;
  auto accountOf = [](uint64_t id, int64_t balance, const std::string& domain) {
    AccountBuffer::Account a;
    a.id = id;
    a.wallet = makeUserAccount(makeKeyPair().publicKey, balance).wallet;
    a.wallet.domain = domain;
    return a;
  };
  const uint64_t issuer = AccountBuffer::ID_FIRST_ISSUED + 1;
  ASSERT_TRUE(bank.add(accountOf(AccountBuffer::ID_REGISTRAR, 0, "REG")).isOk());
  ASSERT_TRUE(bank.add(accountOf(AccountBuffer::ID_RECYCLE, 0, "")).isOk());
  ASSERT_TRUE(bank.add(accountOf(issuer, 10, "ACME")).isOk());
  ASSERT_TRUE(bank.findDomain("ACME").has_value());
  EXPECT_EQ(bank.findDomain("ACME")->accountId, issuer);
  EXPECT_FALSE(chain_tx::validateNewDomain("ACME", issuer + 1, bank, nullptr).isOk()) << "taken";
  const std::string before = bank.calculateStateRoot();

  // The domain ends with its account: free again, for the registrar to give (or not).
  bank.beginOverlay();
  ASSERT_TRUE(bank.writeOff(issuer).isOk());
  EXPECT_FALSE(bank.findDomain("ACME").has_value());
  EXPECT_TRUE(chain_tx::validateNewDomain("ACME", issuer + 1, bank, nullptr).isOk());
  // The root is what the accounts alone give (a snapshot, a node joining from a checkpoint).
  AccountStateTree rebuilt;
  for (uint64_t id : {AccountBuffer::ID_REGISTRAR, AccountBuffer::ID_RECYCLE}) {
    AccountBuffer::setLeaves(rebuilt, bank.getAccount(id).value());
  }
  EXPECT_EQ(rebuilt.root(), bank.calculateStateRoot());

  bank.rollbackOverlay();
  ASSERT_TRUE(bank.findDomain("ACME").has_value());
  EXPECT_EQ(bank.findDomain("ACME")->accountId, issuer);
  EXPECT_EQ(bank.calculateStateRoot(), before);
}

// A genesis renewal is what a node starting from its checkpoint reads (BLOCK_PIPELINE open item
// E): it carries the config in force for its block and, separately, a config update still
// pending — never the pending update as if it were in force.
class GenesisRenewalConfigTest : public ::testing::Test {
protected:
  void SetUp() override {
    harness_.SetUp([](Chain::BlockChainConfig& c) {
      c.checkpoint.minBlocks = 2;
      c.checkpoint.minAgeSeconds = 0;
    });
  }
  void TearDown() override { harness_.TearDown(); }

  Ledger::Record signedByLeader(Ledger::Record r) {
    r.signatures = {signMessage(harness_.reserveKey, r.signingMessage(harness_.producer.getNetworkId()))};
    return r;
  }
  static Chain::GenesisAccountMeta genesisMetaOf(const Ledger::Record& r) {
    Chain::GenesisAccountMeta gm;
    EXPECT_TRUE(gm.ltsFromString(utl::binaryUnpack<Ledger::TxRenewal>(r.data).value().meta));
    return gm;
  }
  static bool isGenesisRenewal(const Ledger::Record& r) {
    return r.type == Ledger::T_RENEWAL &&
           utl::binaryUnpack<Ledger::TxRenewal>(r.data).value().walletId == AccountBuffer::ID_GENESIS;
  }

  ComposeHarness harness_;
};

TEST_F(GenesisRenewalConfigTest, CarriesConfigInForceAndPendingUpdate) {
  auto& producer = harness_.producer;
  const uint64_t before = producer.getMaxTransactionsPerBlock();
  // The update rotates genesis to 3 keys (a genesis renewal needs a valid genesis wallet).
  const std::vector<utl::MlDsaKeyPair> rotated = {makeKeyPair(), makeKeyPair(), makeKeyPair()};
  Chain::GenesisAccountMeta update;
  update.config = harness_.chainConfig;
  update.config.maxTransactionsPerBlock = before + 1;
  update.genesis.wallet = producer.getAccount(AccountBuffer::ID_GENESIS).value().wallet;
  update.genesis.wallet.publicKeys = {rotated[0].publicKey, rotated[1].publicKey, rotated[2].publicKey};
  update.genesis.wallet.minSignatures = 2;
  update.genesis.meta = AccountAttachment::emptySerialized();
  update.authority = producer.getAuthority().value();
  Ledger::TxConfig configTx;
  configTx.meta = update.ltsToString();
  configTx.idempotentId = 1;
  configTx.validationTsMin = harness_.chainConfig.genesisTime;
  configTx.validationTsMax = harness_.chainConfig.genesisTime + 3600;
  Ledger::ChainNode block =
      makeNextBlockAtSlot(producer, harness_.genesis, 1,
                          {makeRecord(Ledger::T_CONFIG, configTx, harness_.genesisKey, producer.getNetworkId())});
  ASSERT_TRUE(producer.addBlock(block).isOk());

  // Renew whatever falls due, slot by slot, until genesis does (still epoch 0: update pending).
  std::optional<Ledger::Record> genesisRenewal;
  for (uint64_t slot = 2; slot < 10 && !genesisRenewal; ++slot) {
    auto due = producer.collectRenewals(slot);
    ASSERT_TRUE(due.isOk()) << due.error().message;
    std::vector<Ledger::Record> records;
    for (const auto& r : due.value()) {
      records.push_back(signedByLeader(r));
      if (isGenesisRenewal(r)) {
        genesisRenewal = records.back();
      }
    }
    if (genesisRenewal) {
      // A renewal claiming the pending update is in force (the T_CONFIG's meta, as copied from
      // the latest genesis record) is refused.
      auto tampered = utl::binaryUnpack<Ledger::TxRenewal>(genesisRenewal->data).value();
      Chain::GenesisAccountMeta claimed = genesisMetaOf(*genesisRenewal);
      claimed.config = update.config;
      claimed.hasPending = false;
      claimed.pending = {};
      tampered.meta = claimed.ltsToString();
      Ledger::Record bad = *genesisRenewal;
      bad.data = utl::binaryPack(tampered);
      std::vector<Ledger::Record> badRecords;
      for (const auto& r : records) {
        badRecords.push_back(isGenesisRenewal(r) ? signedByLeader(bad) : r);
      }
      Ledger::ChainNode badBlock =
          producer.linkNextBlock(block, slot, kTestMinerId, producer.getSlotEndTime(slot), badRecords);
      auto seal = producer.sealBlock(badBlock);
      ASSERT_FALSE(seal.isOk());
      EXPECT_NE(seal.error().message.find("config in force"), std::string::npos) << seal.error().message;

      // It carries the recovery set and beacon certificate in force; one that alters them is refused.
      EXPECT_TRUE(genesisMetaOf(*genesisRenewal).authority == producer.getAuthority().value());
      auto altered = utl::binaryUnpack<Ledger::TxRenewal>(genesisRenewal->data).value();
      Chain::GenesisAccountMeta alteredMeta = genesisMetaOf(*genesisRenewal);
      alteredMeta.authority.recovery.delayEpochs += 1;
      altered.meta = alteredMeta.ltsToString();
      Ledger::Record badAuthority = *genesisRenewal;
      badAuthority.data = utl::binaryPack(altered);
      std::vector<Ledger::Record> badAuthorityRecords;
      for (const auto& r : records) {
        badAuthorityRecords.push_back(isGenesisRenewal(r) ? signedByLeader(badAuthority) : r);
      }
      Ledger::ChainNode badAuthorityBlock =
          producer.linkNextBlock(block, slot, kTestMinerId, producer.getSlotEndTime(slot), badAuthorityRecords);
      auto authoritySeal = producer.sealBlock(badAuthorityBlock);
      ASSERT_FALSE(authoritySeal.isOk());
      EXPECT_NE(authoritySeal.error().message.find("recovery set and beacon certificate in force"), std::string::npos)
          << authoritySeal.error().message;

      // The slot leader signs renewals: it cannot slip its own keys in as the admin set (ba7).
      auto seized = utl::binaryUnpack<Ledger::TxRenewal>(genesisRenewal->data).value();
      Chain::GenesisAccountMeta seizedMeta = genesisMetaOf(*genesisRenewal);
      seizedMeta.genesis.wallet.publicKeys = {makeKeyPair().publicKey, makeKeyPair().publicKey,
                                              makeKeyPair().publicKey};
      seized.meta = seizedMeta.ltsToString();
      Ledger::Record badKeys = *genesisRenewal;
      badKeys.data = utl::binaryPack(seized);
      std::vector<Ledger::Record> badKeysRecords;
      for (const auto& r : records) {
        badKeysRecords.push_back(isGenesisRenewal(r) ? signedByLeader(badKeys) : r);
      }
      Ledger::ChainNode badKeysBlock =
          producer.linkNextBlock(block, slot, kTestMinerId, producer.getSlotEndTime(slot), badKeysRecords);
      auto keysSeal = producer.sealBlock(badKeysBlock);
      ASSERT_FALSE(keysSeal.isOk()) << "a leader-signed renewal replaced the admin set";
      EXPECT_NE(keysSeal.error().message.find("admin set in force"), std::string::npos) << keysSeal.error().message;
    }
    block = makeNextBlockAtSlot(producer, block, slot, records);
    ASSERT_TRUE(producer.addBlock(block).isOk()) << "slot " << slot;
  }
  ASSERT_TRUE(genesisRenewal.has_value()) << "genesis never fell due";

  const Chain::GenesisAccountMeta carried = genesisMetaOf(*genesisRenewal);
  EXPECT_EQ(carried.config.maxTransactionsPerBlock, before) << "the config in force";
  ASSERT_TRUE(carried.hasPending);
  EXPECT_EQ(carried.pending.activationEpoch, 1u);
  EXPECT_EQ(carried.pending.config.maxTransactionsPerBlock, before + 1);
}

// The slot leader signs the genesis renewal: besides the admin set, it carries the genesis
// recovery and meta as the chain holds them. A renewal planting a pending recovery would hand the
// admin set to the leader's keys at the next epoch start (and freeze genesis until then).
TEST_F(GenesisRenewalConfigTest, RenewalCannotChangeTheGenesisRecoveryOrMeta) {
  auto& producer = harness_.producer;
  // A genesis renewal needs a valid genesis wallet: rotate genesis to 3 keys first.
  const std::vector<utl::MlDsaKeyPair> rotated = {makeKeyPair(), makeKeyPair(), makeKeyPair()};
  Chain::GenesisAccountMeta update;
  update.config = harness_.chainConfig;
  update.genesis.wallet = producer.getAccount(AccountBuffer::ID_GENESIS).value().wallet;
  update.genesis.wallet.publicKeys = {rotated[0].publicKey, rotated[1].publicKey, rotated[2].publicKey};
  update.genesis.wallet.minSignatures = 2;
  update.genesis.meta = AccountAttachment::emptySerialized();
  update.authority = producer.getAuthority().value();
  Ledger::TxConfig configTx;
  configTx.meta = update.ltsToString();
  configTx.idempotentId = 1;
  configTx.validationTsMin = harness_.chainConfig.genesisTime;
  configTx.validationTsMax = harness_.chainConfig.genesisTime + 3600;
  Ledger::ChainNode block =
      makeNextBlockAtSlot(producer, harness_.genesis, 1,
                          {makeRecord(Ledger::T_CONFIG, configTx, harness_.genesisKey, producer.getNetworkId())});
  ASSERT_TRUE(producer.addBlock(block).isOk());

  const std::vector<utl::MlDsaKeyPair> attacker = {makeKeyPair(), makeKeyPair(), makeKeyPair(), makeKeyPair()};
  bool sawGenesis = false;
  for (uint64_t slot = 2; slot < 10 && !sawGenesis; ++slot) {
    auto due = producer.collectRenewals(slot);
    ASSERT_TRUE(due.isOk()) << due.error().message;
    std::vector<Ledger::Record> records;
    for (const auto& r : due.value()) {
      records.push_back(signedByLeader(r));
    }
    auto sealWith = [&](const std::function<void(Chain::GenesisAccountMeta&)>& change) {
      std::vector<Ledger::Record> changed;
      for (const auto& r : records) {
        if (!isGenesisRenewal(r)) {
          changed.push_back(r);
          continue;
        }
        auto tx = utl::binaryUnpack<Ledger::TxRenewal>(r.data).value();
        Chain::GenesisAccountMeta gm = genesisMetaOf(r);
        change(gm);
        tx.meta = gm.ltsToString();
        Ledger::Record record = r;
        record.data = utl::binaryPack(tx);
        changed.push_back(signedByLeader(record));
      }
      Ledger::ChainNode candidate =
          producer.linkNextBlock(block, slot, kTestMinerId, producer.getSlotEndTime(slot), changed);
      return producer.sealBlock(candidate);
    };
    for (const auto& r : records) {
      sawGenesis = sawGenesis || isGenesisRenewal(r);
    }
    if (sawGenesis) {
      auto planted = sealWith([&](Chain::GenesisAccountMeta& gm) {
        Client::AccountRecovery& recovery = gm.genesis.wallet.recovery;
        recovery.publicKeys = {attacker[0].publicKey};
        recovery.minSignatures = 1;
        recovery.delaySeconds = 1;
        recovery.pending = true;
        recovery.nextPublicKeys = {attacker[1].publicKey, attacker[2].publicKey, attacker[3].publicKey};
        recovery.nextMinSignatures = 2;
        recovery.applyEpoch = 0;
      });
      ASSERT_FALSE(planted.isOk()) << "a leader-signed renewal planted a recovery on genesis";
      // The genesis wallet's shape refuses any recovery before the renewal is compared with the held one.
      EXPECT_NE(planted.error().message.find("no recovery of its own"), std::string::npos) << planted.error().message;

      auto meta = sealWith([](Chain::GenesisAccountMeta& gm) {
        AccountAttachment attachment;
        AccountAttachment::ProfileSlot profile;
        profile.data = "planted";
        profile.seq = 1;
        attachment.profiles[AccountBuffer::ID_RESERVE] = profile;
        gm.genesis.meta = attachment.ltsToString();
      });
      ASSERT_FALSE(meta.isOk()) << "a leader-signed renewal rewrote the genesis meta";
      EXPECT_NE(meta.error().message.find("cannot change the meta"), std::string::npos) << meta.error().message;
    }
    block = makeNextBlockAtSlot(producer, block, slot, records);
    ASSERT_TRUE(producer.addBlock(block).isOk()) << "slot " << slot;
  }
  ASSERT_TRUE(sawGenesis) << "genesis never fell due";
  // The honest renewal changes nothing: the rotated admin set still signs for genesis.
  const Client::Wallet held = producer.getAccount(AccountBuffer::ID_GENESIS).value().wallet;
  EXPECT_EQ(held.publicKeys, update.genesis.wallet.publicKeys);
  EXPECT_FALSE(held.recovery.pending);
}

// beacon-authority ba5b.2 — late join (BLOCK_PIPELINE): a node mounts at the producer's previous
// checkpoint and warms up on CheckpointReplay, trusting blocks blindly and without config until the
// genesis renewal installs it. Every account renews before the current checkpoint, so from there it
// validates Full blocks against the same state as a node from genesis — live and after a restart.
class CheckpointJoinTest : public ::testing::Test {
protected:
  void SetUp() override {
    harness_.SetUp([this](Chain::BlockChainConfig& c) {
      c.checkpoint.minBlocks = 3;
      c.checkpoint.minAgeSeconds = minAgeSeconds_;
      if (maxValidationTimespanSeconds_ > 0) {
        c.maxValidationTimespanSeconds = maxValidationTimespanSeconds_;
      }
    });
    joinerDir_ = pp::ledger::test::uniqueTempPath("pp-ledger-checkpoint-joiner");
    std::error_code ec;
    std::filesystem::remove_all(joinerDir_, ec);
  }
  void TearDown() override {
    joiner_.reset();
    harness_.TearDown();
    std::error_code ec;
    std::filesystem::remove_all(joinerDir_, ec);
  }

  /** The producer commits a block at `slot`: the renewals due (signed by the leader) and `records`. */
  Ledger::ChainNode produce(const Ledger::ChainNode& previous, uint64_t slot,
                            std::vector<Ledger::Record> records = {}) {
    auto& producer = harness_.producer;
    producer.setClockOverride(producer.getSlotEndTime(slot));
    auto due = producer.collectRenewals(slot);
    EXPECT_TRUE(due.isOk()) << due.error().message;
    std::vector<Ledger::Record> all;
    for (const auto& r : due.value()) {
      Ledger::Record signed_ = r;
      signed_.signatures = {signMessage(harness_.reserveKey, r.signingMessage(producer.getNetworkId()))};
      all.push_back(signed_);
    }
    all.insert(all.end(), records.begin(), records.end());
    Ledger::ChainNode block = makeNextBlockAtSlot(producer, previous, slot, all);
    auto added = producer.addBlock(block);
    EXPECT_TRUE(added.isOk()) << "producer, slot " << slot << ": " << added.error().message;
    return block;
  }

  /**
   * A funded user (slot 1), then a T_CONFIG rotating to a 3-key admin set (slot 2): a genesis
   * renewal needs one, as a real network's genesis has. Returns the tip.
   */
  Ledger::ChainNode startChain() {
    auto& producer = harness_.producer;
    producer.setClockOverride(producer.getSlotEndTime(1));
    user_ = addFundedUser(harness_, harness_.genesis, 1, AccountBuffer::ID_FIRST_USER, 500);
    Chain::GenesisAccountMeta gm;
    gm.config = harness_.chainConfig;
    if (configUpdate_) {
      configUpdate_(gm.config); // in force from the next epoch
    }
    gm.genesis.wallet = producer.getAccount(AccountBuffer::ID_GENESIS).value().wallet;
    adminKeys_ = {makeKeyPair(), makeKeyPair(), makeKeyPair()};
    gm.genesis.wallet.publicKeys = {adminKeys_[0].publicKey, adminKeys_[1].publicKey, adminKeys_[2].publicKey};
    gm.genesis.wallet.minSignatures = 2;
    gm.genesis.meta = AccountAttachment::emptySerialized();
    gm.authority = producer.getAuthority().value();
    Ledger::TxConfig config;
    config.meta = gm.ltsToString();
    config.idempotentId = 1;
    config.validationTsMin = harness_.chainConfig.genesisTime;
    config.validationTsMax = harness_.chainConfig.genesisTime + 3600;
    slot_ = 2;
    return produce(user_.block, slot_,
                   {makeRecord(Ledger::T_CONFIG, config, harness_.genesisKey, producer.getNetworkId())});
  }

  /** A record's validity window around `slot` (the helpers' windows end an hour after genesis). */
  template <typename Tx>
  void windowAt(Tx& tx, uint64_t slot) {
    const int64_t start = harness_.producer.getSlotStartTime(slot);
    tx.validationTsMin = start - 60;
    tx.validationTsMax = start + 3600;
  }

  /** Reserve → fee transfer valid at `slot`. */
  Ledger::Record transferAt(uint64_t slot) {
    Ledger::TxDefault tx;
    tx.tokenId = AccountBuffer::ID_GENESIS;
    tx.fromWalletId = AccountBuffer::ID_RESERVE;
    tx.toWalletId = AccountBuffer::ID_FEE;
    tx.amount = 10 + slot % 7;
    tx.fee = 1;
    tx.idempotentId = idem_++;
    windowAt(tx, slot);
    return makeRecord(Ledger::T_DEFAULT, tx, harness_.reserveKey, harness_.producer.getNetworkId());
  }

  /**
   * The reserve funds a new user account `id` with `balance`, valid at `slot`. `profileBytes` > 0
   * gives it a self-published profile that large (its renewal then costs more than the free meta).
   */
  Ledger::Record newUserAt(uint64_t slot, uint64_t id, const utl::MlDsaKeyPair& key, int64_t balance,
                           size_t profileBytes = 0) {
    Ledger::TxNewUser nu;
    nu.fromWalletId = AccountBuffer::ID_RESERVE;
    nu.toWalletId = id;
    nu.amount = static_cast<uint64_t>(balance);
    nu.fee = profileBytes == 0 ? 6 : 6 + profileBytes; // meta fee + newAccountFee 5, generously
    auto account = makeUserAccount(key.publicKey, balance);
    if (profileBytes > 0) {
      AccountAttachment attachment;
      attachment.profiles[id].data = std::string(profileBytes, 'p');
      account.meta = attachment.ltsToString();
    }
    nu.meta = account.ltsToString();
    nu.idempotentId = idem_++;
    windowAt(nu, slot);
    return makeRecord(Ledger::T_NEW_USER, nu, harness_.reserveKey, harness_.producer.getNetworkId());
  }

  /** Account `id` registers itself as a miner, valid at `slot`. */
  Ledger::Record registerMinerAt(uint64_t slot, uint64_t id, const utl::MlDsaKeyPair& key) {
    Ledger::TxMinerRegister tx;
    tx.walletId = id;
    tx.fee = 8; // meta fee 1 + minerRegistrationFee 7
    tx.idempotentId = idem_++;
    windowAt(tx, slot);
    Ledger::Record rec;
    rec.type = Ledger::T_MINER_REGISTER;
    rec.data = utl::binaryPack(static_cast<const Ledger::TxMiner&>(tx));
    rec.signatures = {signMessage(key, rec.signingMessage(harness_.producer.getNetworkId()))};
    return rec;
  }

  /** `renewals` as the leader signs them. */
  std::vector<Ledger::Record> signedRenewals(const std::vector<Ledger::Record>& renewals) {
    std::vector<Ledger::Record> out;
    for (const auto& r : renewals) {
      Ledger::Record signed_ = r;
      signed_.signatures = {signMessage(harness_.reserveKey, r.signingMessage(harness_.producer.getNetworkId()))};
      out.push_back(signed_);
    }
    return out;
  }

  /** The account a renewal record renews. */
  static uint64_t renewedAccount(const Ledger::Record& renewal) {
    auto tx = utl::binaryUnpack<Ledger::TxRenewal>(renewal.data);
    return tx ? tx.value().walletId : 0;
  }

  /** Blocks until the next slot is an eligible checkpoint (an epoch start minBlocks on). */
  Ledger::ChainNode advanceToEligibleSlot(Ledger::ChainNode tip) {
    auto& producer = harness_.producer;
    while (!((slot_ + 1) % harness_.chainConfig.slotsPerEpoch == 0 &&
             producer.getNextBlockId() >=
                 producer.getCheckpoint().currentId + harness_.chainConfig.checkpoint.minBlocks)) {
      tip = next(tip);
      if (HasFailure()) {
        break;
      }
    }
    return tip;
  }

  /** The next block, one slot on, with a reserve transfer (empty blocks wait for heartbeats). */
  Ledger::ChainNode next(const Ledger::ChainNode& tip) {
    ++slot_;
    return produce(tip, slot_, {transferAt(slot_)});
  }

  /** True when the genesis miner (the producer's key) leads `slot`. */
  bool genesisMinerLeads(uint64_t slot) {
    auto& producer = harness_.producer;
    producer.setClockOverride(producer.getSlotEndTime(slot));
    producer.refreshStakeholders(slot);
    if (!producer.ensureEpochSeed(producer.getEpochFromSlot(slot)).isOk()) {
      return false;
    }
    auto leader = producer.getSlotLeader(slot);
    return leader && leader.value() == kTestMinerId;
  }

  /** The next block in a slot the genesis miner leads; slots other miners lead are skipped. */
  Ledger::ChainNode nextLedByGenesisMiner(const Ledger::ChainNode& tip, std::vector<Ledger::Record> records = {}) {
    do {
      ++slot_;
    } while (!genesisMinerLeads(slot_));
    records.push_back(transferAt(slot_));
    return produce(tip, slot_, records);
  }

  /** Leaders forced on the producer (test hook); every joiner gets the same. */
  std::vector<std::pair<uint64_t, uint64_t>> forced_;
  void forceLeader(uint64_t slot, uint64_t id) {
    harness_.producer.forceSlotLeader(slot, id);
    forced_.emplace_back(slot, id);
  }

  /** A joiner as Miner::init makes one: consensus without config (it comes from the chain). */
  std::unique_ptr<Chain> openJoiner(uint64_t startingBlockId, bool fresh) {
    auto joiner = std::make_unique<Chain>();
    consensus::SlotCommittee::Config consensusConfig;
    consensusConfig.timeOffsetMs = 0;
    joiner->initConsensus(consensusConfig);
    for (const auto& [slot, id] : forced_) {
      joiner->forceSlotLeader(slot, id);
    }
    if (fresh) {
      Ledger::InitConfig ledger;
      ledger.workDir = joinerDir_.string();
      ledger.startingBlockId = startingBlockId;
      EXPECT_TRUE(joiner->initLedger(ledger).isOk());
    } else {
      EXPECT_TRUE(joiner->mountLedger(joinerDir_.string()).isOk());
    }
    auto loaded = joiner->loadFromLedger(startingBlockId);
    EXPECT_TRUE(loaded.isOk()) << loaded.error().message;
    return joiner;
  }

  /**
   * A fresh joiner starts at checkpoint `start`, takes every block to the producer's tip (Full from
   * the next checkpoint on) and ends with the producer's state for `accounts`.
   */
  void joinFrom(uint64_t start, const std::vector<uint64_t>& accounts) {
    joiner_.reset();
    std::error_code ec;
    std::filesystem::remove_all(joinerDir_, ec);
    joiner_ = openJoiner(start, /*fresh=*/true);
    feed(*joiner_, start, harness_.producer.getNextBlockId());
    ASSERT_FALSE(HasFailure()) << "joining at checkpoint " << start;
    for (uint64_t id : accounts) {
      auto ours = joiner_->getAccount(id);
      auto theirs = harness_.producer.getAccount(id);
      ASSERT_EQ(ours.isOk(), theirs.isOk()) << "account " << id << ", joining at " << start;
      if (theirs.isOk()) {
        EXPECT_TRUE(ours.value().wallet == theirs.value().wallet) << "account " << id << ", joining at " << start;
      }
    }
  }

  /** Every checkpoint the producer rotated to (oldest first). */
  std::vector<uint64_t> rotations_;

  /** produce(), recording checkpoint rotations. */
  Ledger::ChainNode produceTracked(const Ledger::ChainNode& previous, uint64_t slot,
                                   std::vector<Ledger::Record> records) {
    const uint64_t before = harness_.producer.getCheckpoint().currentId;
    auto block = produce(previous, slot, std::move(records));
    if (harness_.producer.getCheckpoint().currentId != before) {
      rotations_.push_back(harness_.producer.getCheckpoint().currentId);
    }
    return block;
  }

  /** The joiner takes the producer's blocks [from, to). */
  void feed(Chain& joiner, uint64_t from, uint64_t to) {
    for (uint64_t id = from; id < to; ++id) {
      auto block = harness_.producer.readBlock(id);
      ASSERT_TRUE(block.isOk());
      joiner.setClockOverride(harness_.producer.getSlotEndTime(block.value().block.slot));
      auto added = joiner.addBlock(block.value());
      ASSERT_TRUE(added.isOk()) << "joiner, block " << id << ": " << added.error().message;
    }
  }

  ComposeHarness harness_;
  std::filesystem::path joinerDir_;
  std::unique_ptr<Chain> joiner_;
  FundedUser user_;
  uint64_t slot_ = 0;
  uint64_t idem_ = 1;
  uint64_t minAgeSeconds_ = 0;
  /** When > 0, the chain's maxValidationTimespanSeconds (a node seals once its blocks span it). */
  uint64_t maxValidationTimespanSeconds_ = 0;
  /** Applied to the config the startChain T_CONFIG installs. */
  std::function<void(Chain::BlockChainConfig&)> configUpdate_;
  /** The 2-of-3 admin set startChain rotates to. */
  std::vector<utl::MlDsaKeyPair> adminKeys_;
};

// A checkpoint is where a node can start (beacon-authority ba5b): the first block of an epoch, at
// least checkpoint.minBlocks after the current one, opening with the genesis renewal. The newest
// two are kept (a joiner starts at the older and works from the newer).
TEST_F(CheckpointJoinTest, CheckpointsAreEpochStartsOpeningWithTheGenesisRenewal) {
  auto& producer = harness_.producer;
  const uint64_t slotsPerEpoch = harness_.chainConfig.slotsPerEpoch;
  Ledger::ChainNode tip = startChain();
  ASSERT_FALSE(HasFailure());
  std::vector<uint64_t> rotations;
  while (rotations.size() < 2) {
    const auto before = producer.getCheckpoint();
    tip = next(tip);
    ASSERT_FALSE(HasFailure()) << "slot " << slot_;
    ASSERT_LT(slot_, 200u);
    const auto after = producer.getCheckpoint();
    if (after.currentId == before.currentId) {
      continue;
    }
    rotations.push_back(after.currentId);
    EXPECT_EQ(after.currentId, tip.block.index);
    EXPECT_EQ(after.lastId, before.currentId) << "the older of the two kept";
    EXPECT_GE(tip.block.index, before.currentId + harness_.chainConfig.checkpoint.minBlocks);
    EXPECT_EQ(tip.block.slot % slotsPerEpoch, 0u) << "one block per slot here: the epoch's first slot";
    ASSERT_FALSE(tip.block.records.empty());
    EXPECT_TRUE(chain_block::isGenesisRenewal(tip.block.records.front()));
  }

  // At the next rotation point the genesis renewal opens the block or waits (B035): elsewhere in
  // the block it is refused; without it the block is an ordinary one, and the checkpoint waits
  // for the next epoch start.
  tip = advanceToEligibleSlot(tip);
  ASSERT_FALSE(HasFailure());
  ++slot_;
  producer.setClockOverride(producer.getSlotEndTime(slot_));
  auto due = producer.collectRenewals(slot_);
  ASSERT_TRUE(due.isOk());
  ASSERT_TRUE(!due.value().empty() && chain_block::isGenesisRenewal(due.value().front()));
  std::vector<Ledger::Record> genesisLast = signedRenewals(due.value());
  std::rotate(genesisLast.begin(), genesisLast.begin() + 1, genesisLast.end());
  genesisLast.push_back(transferAt(slot_));
  Ledger::ChainNode misplaced =
      producer.linkNextBlock(tip, slot_, kTestMinerId, producer.getSlotEndTime(slot_), genesisLast);
  auto refused = producer.sealBlock(misplaced);
  ASSERT_FALSE(refused.isOk());
  EXPECT_NE(refused.error().message.find("the genesis renewal opens it or waits"), std::string::npos)
      << refused.error().message;

  std::vector<Ledger::Record> withoutGenesis = signedRenewals(due.value());
  withoutGenesis.erase(withoutGenesis.begin());
  withoutGenesis.push_back(transferAt(slot_));
  const auto before = producer.getCheckpoint();
  tip = makeNextBlockAtSlot(producer, tip, slot_, withoutGenesis);
  ASSERT_FALSE(HasFailure());
  ASSERT_TRUE(producer.addBlock(tip).isOk());
  EXPECT_EQ(producer.getCheckpoint().currentId, before.currentId) << "not a checkpoint without the genesis renewal";
  tip = advanceToEligibleSlot(tip);
  tip = next(tip);
  ASSERT_FALSE(HasFailure());
  EXPECT_EQ(producer.getCheckpoint().currentId, tip.block.index) << "the next epoch start is";
}

// B035: due renewals may wait when they do not fit. A block that leaves any out holds renewals only,
// at least one; the rest go into later blocks.
TEST_F(CheckpointJoinTest, DueRenewalsMayWaitInABlockOfRenewalsOnly) {
  auto& producer = harness_.producer;
  Ledger::ChainNode tip = startChain();
  ASSERT_FALSE(HasFailure());
  std::vector<Ledger::Record> due;
  while (true) { // a slot with two renewals due, outside a checkpoint
    producer.setClockOverride(producer.getSlotEndTime(slot_ + 1));
    auto collected = producer.collectRenewals(slot_ + 1);
    ASSERT_TRUE(collected.isOk());
    due = signedRenewals(collected.value());
    if (due.size() >= 2 && !chain_block::isGenesisRenewal(due.front())) {
      break;
    }
    tip = next(tip);
    ASSERT_FALSE(HasFailure());
    ASSERT_LT(slot_, 200u);
  }
  ++slot_;
  auto refusedWith = [&](std::vector<Ledger::Record> records, const std::string& why) {
    Ledger::ChainNode block = producer.linkNextBlock(tip, slot_, kTestMinerId, producer.getSlotEndTime(slot_), records);
    auto sealed = producer.sealBlock(block);
    ASSERT_FALSE(sealed.isOk()) << why;
    EXPECT_NE(sealed.error().message.find(why), std::string::npos) << sealed.error().message;
  };
  refusedWith({due.front(), transferAt(slot_)}, "holds renewals only");
  refusedWith({transferAt(slot_)}, "holds renewals only");

  tip = makeNextBlockAtSlot(producer, tip, slot_, {due.front()}); // the rest wait
  ASSERT_FALSE(HasFailure());
  ASSERT_TRUE(producer.addBlock(tip).isOk());
  tip = next(tip); // the waiting ones go into the next block, with anything else
  ASSERT_FALSE(HasFailure());
}

// B035: a block becomes a checkpoint only once every account last written before the current one
// renewed, so a node starting at it meets every account. While one waits, the leader leaves the
// genesis renewal out and a block opening with it is refused; once it renews, the next epoch start
// rotates.
TEST_F(CheckpointJoinTest, ACheckpointWaitsForRenewalsOfAccountsWrittenBeforeTheCurrentOne) {
  auto& producer = harness_.producer;
  Ledger::ChainNode tip = startChain();
  ASSERT_FALSE(HasFailure());
  // Two users written in each of three consecutive blocks: with minBlocks 3, two renewals are due
  // in every block, so one can be held back and the block still renews the other.
  for (uint64_t i = 0; i < 3; ++i) {
    ++slot_;
    tip = produce(tip, slot_,
                  {newUserAt(slot_, AccountBuffer::ID_FIRST_USER + 10 + 2 * i, makeKeyPair(), 100),
                   newUserAt(slot_, AccountBuffer::ID_FIRST_USER + 11 + 2 * i, makeKeyPair(), 100)});
    ASSERT_FALSE(HasFailure());
  }
  const uint64_t startCheckpoint = producer.getCheckpoint().currentId;
  while (producer.getCheckpoint().currentId == startCheckpoint) {
    tip = next(tip);
    ASSERT_FALSE(HasFailure());
    ASSERT_LT(slot_, 200u);
  }
  const uint64_t current = producer.getCheckpoint().currentId;

  // Hold back the first account due after the rotation (last written before it) until the next
  // eligible block, renewing everything else.
  std::optional<uint64_t> heldBack;
  while (!(producer.getNextBlockId() >= current + harness_.chainConfig.checkpoint.minBlocks &&
           (slot_ + 1) % harness_.chainConfig.slotsPerEpoch == 0)) {
    ++slot_;
    producer.setClockOverride(producer.getSlotEndTime(slot_));
    auto collected = producer.collectRenewals(slot_);
    ASSERT_TRUE(collected.isOk());
    std::vector<Ledger::Record> records;
    for (const auto& r : signedRenewals(collected.value())) {
      const uint64_t id = renewedAccount(r);
      if (!heldBack && id != AccountBuffer::ID_GENESIS) {
        heldBack = id;
      }
      if (id != heldBack) {
        records.push_back(r);
      }
    }
    ASSERT_FALSE(records.empty()) << "slot " << slot_ << ": nothing but the held-back account due";
    tip = makeNextBlockAtSlot(producer, tip, slot_, records); // renewals only: one waits
    ASSERT_FALSE(HasFailure());
    ASSERT_TRUE(producer.addBlock(tip).isOk());
  }
  ASSERT_TRUE(heldBack.has_value());

  ++slot_;
  producer.setClockOverride(producer.getSlotEndTime(slot_));
  auto collected = producer.collectRenewals(slot_);
  ASSERT_TRUE(collected.isOk());
  std::vector<Ledger::Record> due = signedRenewals(collected.value());
  for (const auto& r : due) {
    EXPECT_FALSE(chain_block::isGenesisRenewal(r)) << "the genesis renewal waits with the checkpoint";
  }
  // A block opening with a genesis renewal anyway (the current checkpoint's), as a checkpoint
  // would: refused before its records are looked at.
  auto checkpointBlock = producer.readBlock(current);
  ASSERT_TRUE(checkpointBlock.isOk());
  std::vector<Ledger::Record> early = {checkpointBlock.value().block.records.front()};
  ASSERT_TRUE(chain_block::isGenesisRenewal(early.front()));
  early.insert(early.end(), due.begin(), due.end());
  Ledger::ChainNode premature = producer.linkNextBlock(tip, slot_, kTestMinerId, producer.getSlotEndTime(slot_), early);
  auto refused = producer.sealBlock(premature);
  ASSERT_FALSE(refused.isOk());
  EXPECT_NE(refused.error().message.find("still wait for their renewal"), std::string::npos) << refused.error().message;

  const auto before = producer.getCheckpoint();
  tip = produce(tip, slot_, {transferAt(slot_)}); // renews the held-back account too
  ASSERT_FALSE(HasFailure());
  EXPECT_EQ(producer.getCheckpoint().currentId, before.currentId) << "the checkpoint waited";
  tip = advanceToEligibleSlot(tip);
  tip = next(tip);
  ASSERT_FALSE(HasFailure());
  EXPECT_EQ(producer.getCheckpoint().currentId, tip.block.index) << "and came at the next epoch start";
}

// B034: a block larger than maxBlockBytes is refused, whatever it holds.
TEST_F(CheckpointJoinTest, ABlockLargerThanMaxBlockBytesIsRefused) {
  auto& producer = harness_.producer;
  Ledger::ChainNode tip = startChain();
  ASSERT_FALSE(HasFailure());
  ++slot_;
  producer.setClockOverride(producer.getSlotEndTime(slot_));
  auto collected = producer.collectRenewals(slot_);
  ASSERT_TRUE(collected.isOk());
  std::vector<Ledger::Record> records = signedRenewals(collected.value());
  Ledger::Record padded = transferAt(slot_);
  padded.signatures.push_back(std::string(harness_.chainConfig.maxBlockBytes, 's'));
  records.push_back(padded);
  Ledger::ChainNode block = producer.linkNextBlock(tip, slot_, kTestMinerId, producer.getSlotEndTime(slot_), records);
  auto sealed = producer.sealBlock(block);
  ASSERT_FALSE(sealed.isOk());
  EXPECT_NE(sealed.error().message.find("more than maxBlockBytes"), std::string::npos) << sealed.error().message;
}

// beacon-authority bp8 (re-genesis, B033): a state export is the account state after block H —
// every account with its leaf fields and full attachment — checked against block H's state root.
// It works on a copy: the node's ledger is left as it is.
TEST_F(CheckpointJoinTest, AStateExportIsTheStateAtItsHeightCheckedAgainstItsRoot) {
  auto& producer = harness_.producer;
  producer.setLedgerCommitPolicy(Ledger::CommitPolicy::everyBlock()); // on disk, as a stopped node's
  Ledger::ChainNode tip = startChain();
  ASSERT_FALSE(HasFailure());
  const uint64_t profiled = AccountBuffer::ID_FIRST_USER + 40;
  ++slot_;
  tip = produce(tip, slot_, {newUserAt(slot_, profiled, makeKeyPair(), 900, /*profileBytes=*/300)});
  ASSERT_FALSE(HasFailure());
  const uint64_t height = tip.block.index;
  for (int i = 0; i < 3; ++i) { // the state moves on past H
    tip = next(tip);
    ASSERT_FALSE(HasFailure());
  }
  const uint64_t nextBefore = producer.getNextBlockId();
  const auto scratch = pp::ledger::test::uniqueTempPath("pp-ledger-state-export-scratch");

  auto exported = state_export::exportState(harness_.producerDir.string(), height, scratch.string());
  ASSERT_TRUE(exported.isOk()) << exported.error().message;
  const StateSnapshot& snapshot = exported.value();
  const auto atHeight = producer.readBlock(height);
  ASSERT_TRUE(atHeight.isOk());
  EXPECT_EQ(snapshot.predecessor.networkId, producer.getNetworkId());
  EXPECT_EQ(snapshot.predecessor.height, height);
  EXPECT_EQ(snapshot.predecessor.blockHash, atHeight.value().hash);
  EXPECT_EQ(snapshot.predecessor.stateRoot, atHeight.value().block.stateRoot);
  EXPECT_EQ(snapshot.accountsRoot(), snapshot.predecessor.stateRoot);
  EXPECT_NE(snapshot.predecessor.stateRoot, tip.block.stateRoot) << "the state at H, not at the tip";
  EXPECT_EQ(snapshot.config.networkId, producer.getNetworkId());

  const auto found = std::find_if(snapshot.accounts.begin(), snapshot.accounts.end(),
                                  [&](const StateSnapshot::Account& a) { return a.id == profiled; });
  ASSERT_NE(found, snapshot.accounts.end());
  EXPECT_EQ(found->attachment, producer.getAccount(profiled).value().meta) << "the profile, in full";
  EXPECT_TRUE(std::is_sorted(snapshot.accounts.begin(), snapshot.accounts.end(),
                             [](const auto& a, const auto& b) { return a.id < b.id; }));

  StateSnapshot read;
  ASSERT_TRUE(read.ltsFromString(snapshot.ltsToString()));
  EXPECT_EQ(read.predecessor, snapshot.predecessor);
  EXPECT_EQ(read.accountsRoot(), snapshot.predecessor.stateRoot);

  StateSnapshot balance = snapshot; // any change to an account breaks the root
  balance.accounts.front().wallet.mBalances[AccountBuffer::ID_GENESIS] += 1;
  EXPECT_NE(balance.accountsRoot(), snapshot.predecessor.stateRoot);
  StateSnapshot profile = snapshot;
  auto& attachment =
      std::find_if(profile.accounts.begin(), profile.accounts.end(), [&](const StateSnapshot::Account& a) {
        return a.id == profiled;
      })->attachment;
  attachment.back() ^= 1;
  EXPECT_NE(profile.accountsRoot(), snapshot.predecessor.stateRoot);

  EXPECT_FALSE(std::filesystem::exists(scratch)) << "the scratch copy is removed";
  EXPECT_EQ(producer.getNextBlockId(), nextBefore);
  tip = next(tip); // the node's own ledger goes on
  ASSERT_FALSE(HasFailure());
  auto beyond = state_export::exportState(harness_.producerDir.string(), producer.getNextBlockId(), scratch.string());
  ASSERT_FALSE(beyond.isOk());
  EXPECT_NE(beyond.error().message.find("below height"), std::string::npos) << beyond.error().message;
  std::error_code ec;
  std::filesystem::remove_all(scratch, ec);
}

TEST_F(CheckpointJoinTest, JoinerAtThePreviousCheckpointValidatesFullBlocksLikeTheProducer) {
  auto& producer = harness_.producer;
  // Grow past two checkpoint rotations.
  Ledger::ChainNode tip = startChain();
  ASSERT_FALSE(HasFailure());
  while (producer.getCheckpoint().lastId == 0 || producer.getNextBlockId() < producer.getCheckpoint().currentId + 2) {
    tip = next(tip);
    ASSERT_FALSE(HasFailure()) << "producing slot " << slot_;
    ASSERT_LT(slot_, 200u) << "no second checkpoint rotation";
  }
  const auto checkpoint = producer.getCheckpoint();
  ASSERT_GT(checkpoint.lastId, 0u);
  const uint64_t start = checkpoint.lastId; // what STATUS serves a joining miner

  joiner_ = openJoiner(start, /*fresh=*/true);
  EXPECT_FALSE(joiner_->isChainConfigReady()) << "config comes from the warm-up blocks";
  feed(*joiner_, start, checkpoint.currentId);
  ASSERT_FALSE(HasFailure());
  auto warming = joiner_->sealReadiness(slot_ + 1);
  ASSERT_FALSE(warming.isOk());
  EXPECT_NE(warming.error().message.find("warming up"), std::string::npos) << warming.error().message;
  feed(*joiner_, checkpoint.currentId, producer.getNextBlockId());
  ASSERT_FALSE(HasFailure());
  // Validating Full now, but it seals only once its blocks span the transaction validity window:
  // before that, a transaction committed earlier could pass its idempotency check again.
  auto young = joiner_->sealReadiness(slot_ + 1);
  ASSERT_FALSE(young.isOk());
  EXPECT_NE(young.error().message.find("Cannot seal yet"), std::string::npos) << young.error().message;
  const uint64_t windowSlots = harness_.chainConfig.maxValidationTimespanSeconds / harness_.chainConfig.slotDuration;
  EXPECT_TRUE(joiner_->sealReadiness(producer.readBlock(start).value().block.slot + windowSlots + 1).isOk());
  EXPECT_TRUE(joiner_->isChainConfigReady());
  EXPECT_TRUE(joiner_->getAuthority() == producer.getAuthority()) << "authority from the genesis renewal";
  EXPECT_EQ(joiner_->getCheckpoint().currentId, checkpoint.currentId);

  // Past the current checkpoint the joiner checks everything, stateRoot included.
  for (int i = 0; i < 3; ++i) {
    tip = next(tip);
    feed(*joiner_, tip.block.index, tip.block.index + 1);
    ASSERT_FALSE(HasFailure());
  }
  for (uint64_t id :
       {AccountBuffer::ID_GENESIS, AccountBuffer::ID_RESERVE, AccountBuffer::ID_FEE, kTestMinerId, user_.id}) {
    auto ours = joiner_->getAccount(id);
    auto theirs = producer.getAccount(id);
    ASSERT_TRUE(ours.isOk() && theirs.isOk()) << "account " << id;
    EXPECT_TRUE(ours.value().wallet == theirs.value().wallet) << "account " << id;
  }

  // A restart replays the warm-up from disk the same way.
  joiner_.reset();
  joiner_ = openJoiner(start, /*fresh=*/false);
  EXPECT_TRUE(joiner_->isChainConfigReady());
  tip = next(tip);
  feed(*joiner_, tip.block.index, tip.block.index + 1);
}

// beacon-authority ba5b.3: the first block of each epoch carries the committee its
// stakeSnapshotHash commits to (a warming node takes the epoch's leaders from it); no other block
// carries one. A tampered committee is refused, by a node in warm-up too.
TEST_F(CheckpointJoinTest, EpochOpeningBlocksCarryTheirCommittee) {
  auto& producer = harness_.producer;
  Ledger::ChainNode tip = startChain();
  ASSERT_FALSE(HasFailure());
  while (producer.getCheckpoint().lastId == 0) {
    tip = next(tip);
    ASSERT_FALSE(HasFailure());
    ASSERT_LT(slot_, 200u);
  }
  for (uint64_t id = 1; id < producer.getNextBlockId(); ++id) {
    const auto block = producer.readBlock(id).value().block;
    const auto previous = producer.readBlock(id - 1).value().block;
    if (previous.epoch < block.epoch) {
      ASSERT_FALSE(block.committee.empty()) << "block " << id << " opens epoch " << block.epoch;
      EXPECT_EQ(chain_block::calculateStakeSnapshotHash(chain_block::fromCommittee(block.committee)),
                block.stakeSnapshotHash);
    } else {
      EXPECT_TRUE(block.committee.empty()) << "block " << id;
    }
  }

  const uint64_t start = producer.getCheckpoint().lastId;
  auto opening = producer.readBlock(start).value();
  ASSERT_FALSE(opening.block.committee.empty());
  auto tampered = opening;
  tampered.block.committee.front().stake += 1; // not in the block hash: only stakeSnapshotHash guards it
  joiner_ = openJoiner(start, /*fresh=*/true);
  auto refused = joiner_->addBlock(tampered);
  ASSERT_FALSE(refused.isOk());
  EXPECT_NE(refused.error().message.find("committee does not match"), std::string::npos) << refused.error().message;

  ASSERT_TRUE(joiner_->addBlock(opening).isOk());
  auto inner = producer.readBlock(start + 1).value();
  ASSERT_TRUE(inner.block.committee.empty());
  inner.block.committee = opening.block.committee;
  auto stray = joiner_->addBlock(inner);
  ASSERT_FALSE(stray.isOk());
  EXPECT_NE(stray.error().message.find("does not open its epoch"), std::string::npos) << stray.error().message;
}

// Warm-up applies every effect on the accounts a joiner holds, whoever else a transaction touches:
// users created before the joiner's checkpoint keep paying each other (and fees) while the joiner
// does not hold them yet — fees still reach the fee account, credits still reach known recipients.
TEST_F(CheckpointJoinTest, WarmUpAppliesEveryEffectOnHeldAccounts) {
  auto& producer = harness_.producer;
  Ledger::ChainNode tip = startChain();
  ASSERT_FALSE(HasFailure());
  // Users are created one every few blocks, so their renewals (and the joiner's knowledge of them)
  // fall at different blocks from each other and from the system accounts'.
  std::vector<std::pair<uint64_t, utl::MlDsaKeyPair>> users;
  auto addUser = [&]() {
    const uint64_t id = AccountBuffer::ID_FIRST_USER + 10 + users.size();
    users.emplace_back(id, makeKeyPair());
    return newUserAt(slot_, id, users.back().second, 100000);
  };
  // Two users created together, out of step with the system accounts' renewals: while warming up,
  // the joiner holds the fee account before it holds either of them, and they pay each other.
  ++slot_;
  tip = produce(tip, slot_, {transferAt(slot_)});
  ++slot_;
  {
    std::vector<Ledger::Record> pair{addUser()};
    pair.push_back(addUser());
    tip = produce(tip, slot_, pair);
  }
  ASSERT_FALSE(HasFailure());
  // Accounts too poor to renew (a large profile makes renewal cost more than their 5) are ended at
  // their renewal (T_END_USER), their balances recycled — some before the joiner's checkpoint, some
  // during its warm-up while it does not hold them.
  std::vector<uint64_t> poor;
  auto addPoorUser = [&]() {
    const uint64_t id = AccountBuffer::ID_FIRST_USER + 100 + poor.size();
    poor.push_back(id);
    return newUserAt(slot_, id, makeKeyPair(), 5, /*profileBytes=*/700);
  };
  auto userTransfer = [&](int from, uint64_t to, uint64_t amount) {
    Ledger::TxDefault tx;
    tx.tokenId = AccountBuffer::ID_GENESIS;
    tx.fromWalletId = users[static_cast<size_t>(from)].first;
    tx.toWalletId = to;
    tx.amount = amount;
    tx.fee = 2;
    tx.idempotentId = idem_++;
    windowAt(tx, slot_);
    return makeRecord(Ledger::T_DEFAULT, tx, users[static_cast<size_t>(from)].second, producer.getNetworkId());
  };
  // Every block: one user pays the next user, another pays the reserve; plus the usual transfer;
  // every third block a new user (up to eight).
  auto traffic = [&]() {
    const size_t n = users.size();
    const int a = static_cast<int>(slot_ % n);
    const int b = static_cast<int>((slot_ + 1) % n);
    std::vector<Ledger::Record> records{userTransfer(0, users[1].first, 5), userTransfer(1, users[0].first, 4),
                                        userTransfer(a, users[static_cast<size_t>(b)].first, 3 + slot_ % 5),
                                        userTransfer(b, AccountBuffer::ID_RESERVE, 1), transferAt(slot_)};
    if (slot_ % 3 == 0 && users.size() < 8) {
      records.push_back(addUser());
    }
    if (slot_ % 4 == 1 && poor.size() < 6) {
      records.push_back(addPoorUser());
    }
    return records;
  };
  // Long enough for several checkpoints; a joiner starts from each (each warm-up meets the
  // traffic at a different point of the accounts' renewal cycles).
  while (rotations_.size() < 6) {
    ++slot_;
    tip = produceTracked(tip, slot_, traffic());
    ASSERT_FALSE(HasFailure()) << "slot " << slot_;
    ASSERT_LT(slot_, 400u);
  }
  std::vector<uint64_t> ids = {AccountBuffer::ID_GENESIS, AccountBuffer::ID_RESERVE, AccountBuffer::ID_FEE,
                               AccountBuffer::ID_RECYCLE, kTestMinerId};
  for (const auto& user : users) {
    ids.push_back(user.first);
  }
  ids.insert(ids.end(), poor.begin(), poor.end());
  size_t ended = 0;
  for (uint64_t id : poor) {
    ended += producer.getAccount(id).isOk() ? 0 : 1;
  }
  EXPECT_GT(ended, 0u) << "some poor accounts were ended";
  EXPECT_GT(producer.getAccount(AccountBuffer::ID_RECYCLE).value().wallet.mBalances.at(AccountBuffer::ID_GENESIS), 0)
      << "their balances were recycled";
  for (size_t k = 0; k + 1 < rotations_.size(); ++k) {
    joinFrom(rotations_[k], ids);
    ASSERT_FALSE(HasFailure());
  }
}

// Renewal due-sets and checkpoint rotation read block slot times, never a node's clock: a node
// replaying the chain from genesis years later (Full, every renewal checked) agrees with the
// producer. With checkpointMinAgeSeconds > 0 a clock-based cut-off would ask other accounts to
// renew and refuse history.
class CheckpointClockTest : public CheckpointJoinTest {
protected:
  void SetUp() override {
    minAgeSeconds_ = 30; // six 5 s slots
    CheckpointJoinTest::SetUp();
  }
};

TEST_F(CheckpointClockTest, ReplayYearsLaterAgreesWithTheProducer) {
  auto& producer = harness_.producer;
  Ledger::ChainNode tip = startChain();
  ASSERT_FALSE(HasFailure());
  while (producer.getCheckpoint().lastId == 0) {
    tip = next(tip);
    ASSERT_FALSE(HasFailure()) << "slot " << slot_;
    ASSERT_LT(slot_, 300u) << "no second checkpoint rotation";
  }

  Chain replay;
  consensus::SlotCommittee::Config consensusConfig;
  replay.initConsensus(consensusConfig);
  Ledger::InitConfig ledger;
  ledger.workDir = joinerDir_.string();
  ASSERT_TRUE(replay.initLedger(ledger).isOk());
  const int64_t tenYears = 10LL * 365 * 24 * 3600;
  for (uint64_t id = 0; id < producer.getNextBlockId(); ++id) {
    auto block = producer.readBlock(id);
    ASSERT_TRUE(block.isOk());
    replay.setClockOverride(harness_.chainConfig.genesisTime + tenYears);
    auto added = replay.addBlock(block.value());
    ASSERT_TRUE(added.isOk()) << "block " << id << ": " << added.error().message;
  }
  EXPECT_EQ(replay.getCheckpoint().lastId, producer.getCheckpoint().lastId);
  EXPECT_EQ(replay.getCheckpoint().currentId, producer.getCheckpoint().currentId);
}

// beacon-authority ba5b.4: warm-up is exact although liveness charges depend on each epoch's
// committee. Miner B (large stake, registered long before the joiner's checkpoint) never produces;
// once due, every slot it leads is skipped and charged — in the joiner's first epoch too, when the
// joiner holds only the genesis account and could not compute the committee itself. Miner C
// registers during the warm-up. From the current checkpoint the joiner validates Full blocks.
class CheckpointLivenessTest : public CheckpointJoinTest {
protected:
  void SetUp() override {
    CheckpointJoinTest::SetUp();
    configUpdate_ = [](Chain::BlockChainConfig& c) {
      c.minerDueAfterSlots = 8640; // the least a config allows at 5 s slots (12 hours)
      c.minerMaxMissedSlots = 0;   // keep counting misses (no auto-deregistration)
    };
  }

  Client::MinerState minerOf(const Chain& chain, uint64_t id) {
    auto account = chain.getAccount(id);
    EXPECT_TRUE(account.isOk()) << "account " << id;
    return account ? account.value().wallet.miner : Client::MinerState{};
  }

  static constexpr uint64_t kMinerB = AccountBuffer::ID_FIRST_USER + 1;
  static constexpr uint64_t kMinerC = AccountBuffer::ID_FIRST_USER + 2;
};

TEST_F(CheckpointLivenessTest, WarmUpChargesSkippedSlotsExactly) {
  auto& producer = harness_.producer;
  Ledger::ChainNode tip = startChain();
  ASSERT_FALSE(HasFailure());
  const auto keyB = makeKeyPair();
  tip = nextLedByGenesisMiner(tip, {newUserAt(slot_ + 1, kMinerB, keyB, 2000000)});
  ASSERT_FALSE(HasFailure());
  tip = nextLedByGenesisMiner(tip, {registerMinerAt(slot_ + 1, kMinerB, keyB)});
  ASSERT_FALSE(HasFailure());
  ASSERT_TRUE(minerOf(producer, kMinerB).registered);

  // B becomes due 8640 slots after registering; jump past that and keep producing only in the
  // genesis miner's slots, so every slot B leads is skipped and charged. A new miner registers
  // after each checkpoint. Then a joiner starts from every checkpoint after the jump: each warm-up
  // meets the charges at a different point of the accounts' renewal cycles.
  slot_ += 8650;
  rotations_.clear();
  const uint64_t missedBefore = minerOf(producer, kMinerB).missedDue;
  std::vector<uint64_t> newMiners;
  size_t registeredFor = 0;
  while (rotations_.size() < 6) {
    std::vector<Ledger::Record> records;
    const auto key = makeKeyPair();
    const bool registerNow = rotations_.size() > registeredFor;
    const uint64_t id = kMinerC + newMiners.size();
    if (registerNow) {
      records.push_back(newUserAt(slot_ + 1, id, key, 900000));
    }
    do {
      ++slot_;
    } while (!genesisMinerLeads(slot_));
    records.push_back(transferAt(slot_));
    tip = produceTracked(tip, slot_, records);
    ASSERT_FALSE(HasFailure()) << "slot " << slot_;
    if (registerNow) {
      do {
        ++slot_;
      } while (!genesisMinerLeads(slot_));
      tip = produceTracked(tip, slot_, {registerMinerAt(slot_, id, key), transferAt(slot_)});
      ASSERT_FALSE(HasFailure()) << "slot " << slot_;
      newMiners.push_back(id);
      registeredFor = rotations_.size();
    }
    ASSERT_LT(slot_, 8650u + 20000u) << "too few checkpoints after the jump";
  }
  ASSERT_GT(minerOf(producer, kMinerB).missedDue, missedBefore) << "B charged after the jump";

  std::vector<uint64_t> ids = {kTestMinerId, kMinerB, AccountBuffer::ID_GENESIS, AccountBuffer::ID_RESERVE,
                               AccountBuffer::ID_FEE};
  ids.insert(ids.end(), newMiners.begin(), newMiners.end());
  for (size_t k = 0; k + 1 < rotations_.size(); ++k) {
    joinFrom(rotations_[k], ids);
    ASSERT_FALSE(HasFailure());
  }
}

// The checkpoint block's own liveness step, deterministically (leaders forced on the producer and
// every joiner): each epoch's first two slots are B's and skipped, so the epoch's first block — a
// checkpoint — charges B for them. Blocks per epoch are chosen so that every other checkpoint block
// also renews B: a joiner starting there holds B when that block's liveness runs (the block before
// it is not held; the charges start at the epoch's first slot all the same).
TEST_F(CheckpointLivenessTest, CheckpointBlockChargesExactly) {
  auto& producer = harness_.producer;
  const uint64_t slotsPerEpoch = harness_.chainConfig.slotsPerEpoch;
  const uint64_t minBlocks = harness_.chainConfig.checkpoint.minBlocks;
  Ledger::ChainNode tip = startChain();
  ASSERT_FALSE(HasFailure());
  auto produceLedByGenesisMiner = [&](uint64_t slot, std::vector<Ledger::Record> records) {
    forceLeader(slot, kTestMinerId);
    records.push_back(transferAt(slot));
    tip = produceTracked(tip, slot, records);
  };
  const auto keyB = makeKeyPair();
  ++slot_;
  produceLedByGenesisMiner(slot_, {newUserAt(slot_, kMinerB, keyB, 2000000)});
  ++slot_;
  produceLedByGenesisMiner(slot_, {registerMinerAt(slot_, kMinerB, keyB)});
  ASSERT_FALSE(HasFailure());
  // The block that last recorded B (its creation or a renewal): renewal falls due from it.
  auto lastRecordedB = [&]() -> uint64_t {
    for (uint64_t id = producer.getNextBlockId(); id-- > 0;) {
      const auto block = producer.readBlock(id);
      if (!block) {
        continue;
      }
      for (const auto& r : block.value().block.records) {
        if ((r.type == Ledger::T_RENEWAL && utl::binaryUnpack<Ledger::TxRenewal>(r.data).value().walletId == kMinerB) ||
            (r.type == Ledger::T_NEW_USER &&
             utl::binaryUnpack<Ledger::TxNewUser>(r.data).value().toWalletId == kMinerB)) {
          return id;
        }
      }
    }
    return 0;
  };

  slot_ += 8650; // B is due from here on
  rotations_.clear();
  std::vector<uint64_t> renewingB;
  const auto keyC = makeKeyPair();
  for (uint64_t round = 0; round < 8; ++round) {
    const uint64_t epoch = slot_ / slotsPerEpoch + 1;
    const uint64_t first = epoch * slotsPerEpoch;
    forceLeader(first, kMinerB);
    forceLeader(first + 1, kMinerB);
    // Pick how many blocks this epoch gets (at least minBlocks, so the next epoch's first block is
    // a checkpoint): renewals of B fall every minBlocks blocks; aim the next checkpoint at one of
    // them in even rounds, and away from them in odd rounds.
    const bool wantRenewal = round % 2 == 0;
    const uint64_t firstIndex = producer.getNextBlockId();
    uint64_t blocks = minBlocks;
    for (; blocks < minBlocks + 3; ++blocks) {
      uint64_t nextRenewal = std::max(lastRecordedB() + minBlocks, firstIndex);
      while (nextRenewal < firstIndex + blocks) {
        nextRenewal += minBlocks;
      }
      if ((nextRenewal == firstIndex + blocks) == wantRenewal) {
        break;
      }
    }
    for (uint64_t i = 0; i < blocks; ++i) {
      std::vector<Ledger::Record> records;
      if (round == 3 && i == 1) {
        records.push_back(newUserAt(first + 2 + i, kMinerC, keyC, 900000)); // a miner joins mid-window
      }
      if (round == 3 && i == 2) {
        records.push_back(registerMinerAt(first + 2 + i, kMinerC, keyC));
      }
      produceLedByGenesisMiner(first + 2 + i, records);
      ASSERT_FALSE(HasFailure()) << "round " << round << ", block " << i;
    }
    slot_ = first + 2 + blocks - 1;
    if (wantRenewal) {
      renewingB.push_back(firstIndex + blocks);
    }
  }
  // The next epoch's first block closes the last round.
  const uint64_t first = (slot_ / slotsPerEpoch + 1) * slotsPerEpoch;
  forceLeader(first, kMinerB);
  forceLeader(first + 1, kMinerB);
  produceLedByGenesisMiner(first + 2, {});
  ASSERT_FALSE(HasFailure());

  // Every even round's checkpoint block renewed B and charged it for the epoch's first two slots.
  for (uint64_t index : renewingB) {
    const auto block = producer.readBlock(index).value();
    ASSERT_TRUE(std::find(rotations_.begin(), rotations_.end(), index) != rotations_.end()) << "block " << index;
    bool renews = false;
    for (const auto& r : block.block.records) {
      renews = renews || (r.type == Ledger::T_RENEWAL &&
                          utl::binaryUnpack<Ledger::TxRenewal>(r.data).value().walletId == kMinerB);
    }
    EXPECT_TRUE(renews) << "checkpoint " << index << " renews B";
  }
  ASSERT_TRUE(minerOf(producer, kMinerC).registered);

  const std::vector<uint64_t> ids = {
      kTestMinerId, kMinerB, kMinerC, AccountBuffer::ID_GENESIS, AccountBuffer::ID_RESERVE, AccountBuffer::ID_FEE};
  for (size_t k = 0; k + 1 < rotations_.size(); ++k) {
    joinFrom(rotations_[k], ids);
    ASSERT_FALSE(HasFailure());
  }
}

// A transfer to the payer itself used to mint: transferBalance read both balances before writing
// them, so the payee's write (+amount) overwrote the payer's (-amount). It is refused.
TEST_F(ChainComposeTest, TransferToSelfIsRefused) {
  auto& producer = harness_.producer;
  producer.setClockOverride(producer.getSlotStartTime(1));
  const auto reserveBefore = producer.getAccount(AccountBuffer::ID_RESERVE).value().wallet.mBalances;
  Ledger::TxDefault tx;
  tx.tokenId = AccountBuffer::ID_GENESIS;
  tx.fromWalletId = AccountBuffer::ID_RESERVE;
  tx.toWalletId = AccountBuffer::ID_RESERVE;
  tx.amount = 1000;
  tx.fee = 1;
  tx.idempotentId = 1;
  tx.validationTsMin = harness_.chainConfig.genesisTime;
  tx.validationTsMax = harness_.chainConfig.genesisTime + 3600;
  AccountBuffer scratch;
  auto added = producer.addBufferTransaction(
      scratch, makeRecord(Ledger::T_DEFAULT, tx, harness_.reserveKey, producer.getNetworkId()), kTestMinerId);
  ASSERT_FALSE(added.isOk()) << "a self-transfer must not apply";
  EXPECT_NE(added.error().message.find("itself"), std::string::npos) << added.error().message;
  EXPECT_EQ(producer.getAccount(AccountBuffer::ID_RESERVE).value().wallet.mBalances, reserveBefore);
}

// ba7: the first block of a recovery's epoch carries the genesis renewal built for that epoch — the
// new admin set, nothing pending — and the slot leader's draft takes it, though the committed chain
// still holds the recovery as pending (found by L-SMOKE-RECOVERY: leaders could not produce).
TEST_F(GenesisRenewalConfigTest, RenewalInTheRecoveryEpochCarriesTheNewAdminSet) {
  auto& producer = harness_.producer;
  const std::string net = producer.getNetworkId();
  const std::vector<utl::MlDsaKeyPair> admins = {makeKeyPair(), makeKeyPair(), makeKeyPair()};
  producer.setClockOverride(producer.getSlotStartTime(1));
  Ledger::ChainNode block =
      makeNextBlockAtSlot(producer, harness_.genesis, 1,
                          {makeRecoveryRecord(admins, 2, testRecoveryKey(), net, 1, harness_.chainConfig.genesisTime)});
  ASSERT_TRUE(producer.addBlock(block).isOk());
  const uint64_t applyEpoch = producer.getAuthority()->pendingRecovery.applyEpoch;
  const uint64_t slot = applyEpoch * harness_.chainConfig.slotsPerEpoch;

  // The leader drafts once its slot has ended (its production slot is then this one).
  producer.setClockOverride(producer.getSlotEndTime(slot));
  auto due = producer.collectRenewals(slot);
  ASSERT_TRUE(due.isOk()) << due.error().message;
  std::vector<Ledger::Record> records;
  AccountBuffer draft;
  bool sawGenesis = false;
  for (const auto& r : due.value()) {
    records.push_back(signedByLeader(r));
    auto drafted = producer.addBufferTransaction(draft, records.back(), kTestMinerId);
    ASSERT_TRUE(drafted.isOk()) << "the leader's draft refused a renewal: " << drafted.error().message;
    if (isGenesisRenewal(r)) {
      sawGenesis = true;
      const auto gm = genesisMetaOf(r);
      EXPECT_FALSE(gm.authority.hasPendingRecovery);
      ASSERT_EQ(gm.genesis.wallet.publicKeys.size(), 3u);
      EXPECT_EQ(gm.genesis.wallet.publicKeys[0], admins[0].publicKey);
    }
  }
  ASSERT_TRUE(sawGenesis);
  block = makeNextBlockAtSlot(producer, block, slot, records);
  ASSERT_TRUE(producer.addBlock(block).isOk());
  EXPECT_FALSE(producer.getAuthority()->hasPendingRecovery);
  EXPECT_EQ(producer.getAccount(AccountBuffer::ID_GENESIS).value().wallet.publicKeys[0], admins[0].publicKey);
}

// The slot leader signs every renewal: it re-records an account as it is. A renewal that changes an
// account's keys (taking it over) or its meta is refused; only the fee leaves its balance.
TEST_F(GenesisRenewalConfigTest, RenewalCannotChangeAnAccountsKeysOrMeta) {
  auto& producer = harness_.producer;
  producer.setClockOverride(producer.getSlotStartTime(1));
  Ledger::ChainNode block = makeNextBlockAtSlot(producer, harness_.genesis, 1, {makeReserveTransfer(harness_, 5, 1)});
  ASSERT_TRUE(producer.addBlock(block).isOk());

  producer.setClockOverride(producer.getSlotEndTime(2));
  auto due = producer.collectRenewals(2);
  ASSERT_TRUE(due.isOk()) << due.error().message;
  std::optional<Ledger::Record> minerRenewal;
  for (const auto& r : due.value()) {
    if (r.type == Ledger::T_RENEWAL && utl::binaryUnpack<Ledger::TxRenewal>(r.data).value().walletId == kTestMinerId) {
      minerRenewal = r;
    }
  }
  ASSERT_TRUE(minerRenewal.has_value()) << "the genesis miner is due";
  auto tryRenewal = [&](const std::function<void(Client::UserAccount&)>& change) {
    auto tx = utl::binaryUnpack<Ledger::TxRenewal>(minerRenewal->data).value();
    Client::UserAccount account;
    EXPECT_TRUE(account.ltsFromString(tx.meta));
    change(account);
    tx.meta = account.ltsToString();
    Ledger::Record record = *minerRenewal;
    record.data = utl::binaryPack(tx);
    AccountBuffer draft;
    return producer.addBufferTransaction(draft, signedByLeader(record), kTestMinerId);
  };

  auto honest = tryRenewal([](Client::UserAccount&) {});
  EXPECT_TRUE(honest.isOk()) << honest.error().message;
  auto seized = tryRenewal([](Client::UserAccount& a) { a.wallet.publicKeys = {makeKeyPair().publicKey}; });
  ASSERT_FALSE(seized.isOk()) << "the leader took the account over";
  EXPECT_NE(seized.error().message.find("cannot change the keys"), std::string::npos) << seized.error().message;
  auto threshold = tryRenewal([](Client::UserAccount& a) { a.wallet.minSignatures += 1; });
  EXPECT_FALSE(threshold.isOk());
  auto meta = tryRenewal([](Client::UserAccount& a) {
    AccountAttachment attachment;
    AccountAttachment::ProfileSlot slot;
    slot.data = "planted";
    slot.seq = 1;
    attachment.profiles[AccountBuffer::ID_RESERVE] = slot;
    a.meta = attachment.ltsToString();
  });
  ASSERT_FALSE(meta.isOk());
  EXPECT_NE(meta.error().message.find("cannot change the meta"), std::string::npos) << meta.error().message;
}

// beacon epoch seed: during epoch E-1 the beacon publishes its hash-chain reveal for epoch E in a
// T_BEACON_SEED, signed by the beacon key and checked against the anchor in its certificate. The
// fixture's seed chain covers epochs 1..64 from epoch 0 (testBeaconSeedSecret()).
class BeaconSeedTest : public CheckpointJoinTest {
protected:
  std::string net() const { return harness_.producer.getNetworkId(); }
  Ledger::Record reveal(uint64_t epoch) const { return makeBeaconSeedRecord(epoch, net()); }

  /** What the producer's pool says of `record` while `slot` is produced. */
  Chain::Roe<void> admit(const Ledger::Record& record, uint64_t slot) {
    auto& producer = harness_.producer;
    producer.setClockOverride(producer.getSlotEndTime(slot));
    return producer.checkAdmission(record, producer.getSlotStartTime(slot), /*verifySignatures=*/true);
  }

  /** Seals a block at `slot` on `tip` (the renewals due, then `records`); a block that seals is abandoned. */
  Chain::Roe<void> trySeal(const Ledger::ChainNode& tip, uint64_t slot, const std::vector<Ledger::Record>& records) {
    auto& producer = harness_.producer;
    producer.setClockOverride(producer.getSlotEndTime(slot));
    auto due = producer.collectRenewals(slot);
    EXPECT_TRUE(due.isOk());
    std::vector<Ledger::Record> all = due.isOk() ? signedRenewals(due.value()) : std::vector<Ledger::Record>{};
    all.insert(all.end(), records.begin(), records.end());
    producer.refreshStakeholders(slot);
    EXPECT_TRUE(producer.ensureEpochSeed(producer.getEpochFromSlot(slot)).isOk());
    Ledger::ChainNode block = producer.linkNextBlock(tip, slot, kTestMinerId, producer.getSlotEndTime(slot), all);
    auto sealed = producer.sealBlock(block);
    if (sealed.isOk()) {
      producer.abandonSeal();
    }
    return sealed;
  }

  /** The renewals due at `slot` on `chain`, signed by the leader, then `records`. */
  std::vector<Ledger::Record> withRenewals(Chain& chain, uint64_t slot, std::vector<Ledger::Record> records) {
    auto due = chain.collectRenewals(slot);
    EXPECT_TRUE(due.isOk());
    std::vector<Ledger::Record> all = due.isOk() ? signedRenewals(due.value()) : std::vector<Ledger::Record>{};
    all.insert(all.end(), records.begin(), records.end());
    return all;
  }

  /** The peer checks every block the producer holds that it does not. */
  void syncPeer() {
    auto& producer = harness_.producer;
    auto& peer = harness_.peer;
    for (uint64_t index = peer.getNextBlockId(); index < producer.getNextBlockId(); ++index) {
      auto stored = producer.readBlock(index);
      ASSERT_TRUE(stored.isOk());
      peer.setClockOverride(producer.getSlotEndTime(stored->block.slot));
      auto added = peer.addBlock(stored.value());
      ASSERT_TRUE(added.isOk()) << "peer, block " << index << ": " << added.error().message;
    }
  }

  static void expectRefused(const Chain::Roe<void>& result, const std::string& why) {
    ASSERT_FALSE(result.isOk()) << why;
    EXPECT_NE(result.error().message.find(why), std::string::npos) << result.error().message;
  }
};

TEST_F(BeaconSeedTest, TheBeaconsRevealForTheNextEpochIsAdmitted) {
  auto& producer = harness_.producer;
  auto& peer = harness_.peer;
  auto admitted = admit(reveal(1), 1);
  EXPECT_TRUE(admitted.isOk()) << admitted.error().message;
  Ledger::ChainNode block = produce(harness_.genesis, 1, {reveal(1)});
  ASSERT_FALSE(HasFailure());
  EXPECT_EQ(producer.getBeaconReveal(1), std::optional<std::string>(testBeaconReveal(1)));
  EXPECT_FALSE(producer.getBeaconReveal(2).has_value());

  // A peer checking the block in full records the same.
  peer.setClockOverride(producer.getSlotEndTime(1));
  auto added = peer.addBlock(block);
  ASSERT_TRUE(added.isOk()) << added.error().message;
  EXPECT_EQ(peer.getBeaconReveal(1), std::optional<std::string>(testBeaconReveal(1)));

  // The next epoch's reveal checks against the last one.
  admitted = admit(reveal(2), 11);
  EXPECT_TRUE(admitted.isOk()) << admitted.error().message;
  block = produce(block, 11, {reveal(2)});
  ASSERT_FALSE(HasFailure());
  EXPECT_EQ(producer.getBeaconReveal(2), std::optional<std::string>(testBeaconReveal(2)));
}

TEST_F(BeaconSeedTest, RefusesAWrongSignerAWrongEpochOrAForgedReveal) {
  expectRefused(admit(makeBeaconSeedRecord(1, testBeaconReveal(1), harness_.genesisKey, net()), 1), "signature");
  Ledger::Record twice = reveal(1);
  twice.signatures.push_back(twice.signatures.front());
  expectRefused(admit(twice, 1), "exactly one signature");

  expectRefused(admit(reveal(2), 1), "epoch");
  expectRefused(admit(makeBeaconSeedRecord(0, std::string(32, 'r'), testBeaconKey(), net()), 1), "epoch");

  expectRefused(admit(makeBeaconSeedRecord(1, testBeaconReveal(2), testBeaconKey(), net()), 1), "does not match");
  expectRefused(admit(makeBeaconSeedRecord(1, testBeaconReveal(1).substr(1), testBeaconKey(), net()), 1),
                "does not match");

  // A leader is held to the same.
  expectRefused(trySeal(harness_.genesis, 1, {makeBeaconSeedRecord(1, testBeaconReveal(2), testBeaconKey(), net())}),
                "does not match");
  expectRefused(trySeal(harness_.genesis, 1, {reveal(2)}), "epoch");
  EXPECT_FALSE(
      trySeal(harness_.genesis, 1, {makeBeaconSeedRecord(1, testBeaconReveal(1), harness_.genesisKey, net())}).isOk());
}

TEST_F(BeaconSeedTest, OneRevealPerEpoch) {
  auto& producer = harness_.producer;
  producer.setClockOverride(producer.getSlotEndTime(1));
  AccountBuffer draft;
  auto first = producer.addBufferTransaction(draft, reveal(1), kTestMinerId);
  ASSERT_TRUE(first.isOk()) << first.error().message;
  expectRefused(producer.addBufferTransaction(draft, reveal(1), kTestMinerId), "one beacon seed reveal");

  expectRefused(trySeal(harness_.genesis, 1, {reveal(1), reveal(1)}), "already");
  Ledger::Block two;
  two.records = {reveal(1), reveal(1)};
  EXPECT_FALSE(chain_block::validateAuthorityRecordCount(two).isOk()) << "a peer refuses it before apply";

  Ledger::ChainNode block = produce(harness_.genesis, 1, {reveal(1)});
  ASSERT_FALSE(HasFailure());
  expectRefused(admit(reveal(1), 2), "already");
  expectRefused(trySeal(block, 2, {reveal(1)}), "already");
}

// Its own harnesses, not the fixture's: harnesses share their directories within a process, and on
// Windows a directory a live harness holds open cannot be removed for the next one.
TEST(BeaconSeedChainTest, NoChainOrAnExhaustedChainRefusesReveals) {
  auto expectRefused = [](const Chain::Roe<void>& result, const std::string& why) {
    ASSERT_FALSE(result.isOk()) << why;
    EXPECT_NE(result.error().message.find(why), std::string::npos) << result.error().message;
  };
  struct Guard {
    ComposeHarness& h;
    ~Guard() { h.TearDown(); }
  };
  {
    ComposeHarness h; // a beacon without a seed chain: every epoch takes the absent seed
    h.tweakGenesisMeta = [](Chain::GenesisAccountMeta& gm) {
      gm.authority.beacon.seedAnchor.clear();
      gm.authority.beacon.seedChainLength = 0;
    };
    h.SetUp();
    Guard guard{h};
    ASSERT_FALSE(HasFailure());
    h.producer.setClockOverride(h.producer.getSlotEndTime(1));
    expectRefused(h.producer.checkAdmission(makeBeaconSeedRecord(1, h.producer.getNetworkId()),
                                            h.producer.getSlotStartTime(1), true),
                  "no seed chain");
  }
  {
    const std::string secret(32, '\x33');
    ComposeHarness h; // a two-epoch chain: reveals for epochs 1 and 2, then none
    h.tweakGenesisMeta = [&](Chain::GenesisAccountMeta& gm) {
      gm.authority.beacon.seedAnchor = consensus::beaconSeedValue(secret, 2);
      gm.authority.beacon.seedAnchorEpoch = 0;
      gm.authority.beacon.seedChainLength = 2;
    };
    h.SetUp();
    Guard guard{h};
    ASSERT_FALSE(HasFailure());
    auto& producer = h.producer;
    const std::string network = producer.getNetworkId();
    producer.setClockOverride(producer.getSlotEndTime(1));
    Ledger::ChainNode block =
        makeNextBlockAtSlot(producer, h.genesis, 1,
                            {makeBeaconSeedRecord(1, consensus::beaconSeedValue(secret, 1), testBeaconKey(), network)});
    ASSERT_TRUE(producer.addBlock(block).isOk());
    producer.setClockOverride(producer.getSlotEndTime(11));
    block = makeNextBlockAtSlot(producer, block, 11, {makeBeaconSeedRecord(2, secret, testBeaconKey(), network)});
    ASSERT_TRUE(producer.addBlock(block).isOk());
    EXPECT_EQ(producer.getBeaconReveal(2), std::optional<std::string>(secret));
    producer.setClockOverride(producer.getSlotEndTime(21));
    expectRefused(producer.checkAdmission(makeBeaconSeedRecord(3, std::string(32, 'x'), testBeaconKey(), network),
                                          producer.getSlotStartTime(21), true),
                  "does not cover epoch 3");
  }
}

// B035: a block leaving due renewals out holds renewals only — and the beacon's reveal, which must
// land in its epoch.
TEST_F(BeaconSeedTest, ARenewalsOnlyBlockMayCarryTheReveal) {
  auto& producer = harness_.producer;
  Ledger::ChainNode tip = startChain();
  ASSERT_FALSE(HasFailure());
  std::vector<Ledger::Record> due;
  while (true) { // a slot with two renewals due, outside a checkpoint
    producer.setClockOverride(producer.getSlotEndTime(slot_ + 1));
    auto collected = producer.collectRenewals(slot_ + 1);
    ASSERT_TRUE(collected.isOk());
    due = signedRenewals(collected.value());
    if (due.size() >= 2 && !chain_block::isGenesisRenewal(due.front())) {
      break;
    }
    tip = next(tip);
    ASSERT_FALSE(HasFailure());
    ASSERT_LT(slot_, 200u);
  }
  ++slot_;
  const uint64_t epoch = producer.getEpochFromSlot(slot_);
  Ledger::ChainNode block = producer.linkNextBlock(tip, slot_, kTestMinerId, producer.getSlotEndTime(slot_),
                                                   {due.front(), reveal(epoch + 1)});
  auto sealed = producer.sealBlock(block);
  ASSERT_TRUE(sealed.isOk()) << sealed.error().message;
  signAsLeader(block, net());
  auto added = producer.addBlock(block);
  ASSERT_TRUE(added.isOk()) << added.error().message;
  EXPECT_EQ(producer.getBeaconReveal(epoch + 1), std::optional<std::string>(testBeaconReveal(epoch + 1)));
}

TEST_F(BeaconSeedTest, AFailedBlockLeavesNoReveal) {
  auto& producer = harness_.producer;
  auto& peer = harness_.peer;
  // A leader's draft failing on a record after the reveal.
  Ledger::TxDefault overdraft;
  overdraft.tokenId = AccountBuffer::ID_GENESIS;
  overdraft.fromWalletId = AccountBuffer::ID_FEE;
  overdraft.toWalletId = AccountBuffer::ID_RESERVE;
  overdraft.amount = 1'000'000;
  overdraft.fee = 1;
  overdraft.idempotentId = 1;
  windowAt(overdraft, 1);
  EXPECT_FALSE(
      trySeal(harness_.genesis, 1, {reveal(1), makeRecord(Ledger::T_DEFAULT, overdraft, harness_.feeKey, net())})
          .isOk());
  EXPECT_FALSE(producer.getBeaconReveal(1).has_value());

  // A peer's block failing after its records applied (a wrong state root).
  producer.setClockOverride(producer.getSlotEndTime(1));
  Ledger::ChainNode block = makeNextBlockAtSlot(producer, harness_.genesis, 1, {reveal(1)});
  ASSERT_FALSE(HasFailure());
  producer.abandonSeal();
  block.block.stateRoot = std::string(32, 'x');
  block.hash = chain_block::calculateBlockHash(block.block);
  signAsLeader(block, net());
  peer.setClockOverride(producer.getSlotEndTime(1));
  expectRefused(peer.addBlock(block), "stateRoot");
  EXPECT_FALSE(peer.getBeaconReveal(1).has_value());
  EXPECT_FALSE(producer.getBeaconReveal(1).has_value());
}

// A joiner starts at a checkpoint and turns Full at the next one; both are the first block of their
// epoch (checkpointEligible), so the warm-up replays every block of the epoch before the Full one,
// and the joiner holds the reveals a tip node holds: it refuses the same duplicates and has the
// same reveal for the next epoch.
TEST_F(BeaconSeedTest, ACheckpointJoinerHoldsTheRevealsItNeeds) {
  auto& producer = harness_.producer;
  Ledger::ChainNode tip = startChain();
  ASSERT_FALSE(HasFailure());
  // Every epoch's first block produced here carries the reveal for the next epoch.
  auto nextWithReveal = [&](const Ledger::ChainNode& previous) {
    ++slot_;
    std::vector<Ledger::Record> records = {transferAt(slot_)};
    const uint64_t epoch = producer.getEpochFromSlot(slot_);
    if (!producer.getBeaconReveal(epoch + 1).has_value()) {
      records.push_back(reveal(epoch + 1));
    }
    return produce(previous, slot_, records);
  };
  while (producer.getCheckpoint().lastId == 0 || producer.getNextBlockId() < producer.getCheckpoint().currentId + 2) {
    tip = nextWithReveal(tip);
    ASSERT_FALSE(HasFailure()) << "producing slot " << slot_;
    ASSERT_LT(slot_, 200u) << "no second checkpoint rotation";
  }
  const auto checkpoint = producer.getCheckpoint();
  const uint64_t fullEpoch = producer.readBlock(checkpoint.currentId).value().block.epoch;
  ASSERT_LT(producer.readBlock(checkpoint.lastId).value().block.epoch, fullEpoch);
  ASSERT_TRUE(producer.getBeaconReveal(fullEpoch).has_value()) << "recorded during the warm-up";

  joiner_ = openJoiner(checkpoint.lastId, /*fresh=*/true);
  feed(*joiner_, checkpoint.lastId, checkpoint.currentId);
  ASSERT_FALSE(HasFailure());
  EXPECT_EQ(joiner_->getBeaconReveal(fullEpoch), producer.getBeaconReveal(fullEpoch))
      << "the warm-up held the whole epoch before the Full one";
  feed(*joiner_, checkpoint.currentId, producer.getNextBlockId());
  ASSERT_FALSE(HasFailure());
  ASSERT_EQ(joiner_->getCheckpoint().currentId, checkpoint.currentId) << "validating Full";

  // Into the next epoch: its first block carries the reveal after it, which the joiner checks Full.
  slot_ = (slot_ / harness_.chainConfig.slotsPerEpoch + 1) * harness_.chainConfig.slotsPerEpoch - 1;
  tip = nextWithReveal(tip);
  ASSERT_FALSE(HasFailure());
  feed(*joiner_, tip.block.index, tip.block.index + 1);
  ASSERT_FALSE(HasFailure());
  const uint64_t tipEpoch = tip.block.epoch;
  for (uint64_t e = fullEpoch; e <= tipEpoch + 1; ++e) {
    ASSERT_TRUE(producer.getBeaconReveal(e).has_value()) << "epoch " << e;
    EXPECT_EQ(joiner_->getBeaconReveal(e), producer.getBeaconReveal(e)) << "epoch " << e;
  }

  // A second reveal for the next epoch: refused by both, for the same reason.
  ++slot_;
  for (Chain* node : {&producer, joiner_.get()}) {
    node->setClockOverride(producer.getSlotEndTime(slot_));
    expectRefused(node->checkAdmission(reveal(tipEpoch + 1), producer.getSlotStartTime(slot_), true),
                  "already recorded");
  }
}

// Epoch seed v2: the seed of epoch E is H(E, network, seed of E-1, the beacon's reveal for E), with
// no block hashes and no stake hash in it.
TEST_F(BeaconSeedTest, TheNextSeedMixesTheReveal) {
  auto& producer = harness_.producer;
  auto& peer = harness_.peer;
  Ledger::ChainNode block = startChain();
  ASSERT_FALSE(HasFailure());
  block = produce(block, 3, {transferAt(3), reveal(1)});
  block = produce(block, 11, {transferAt(11)});
  ASSERT_FALSE(HasFailure());
  const std::string expected =
      consensus::deriveEpochSeedV2(1, net(), harness_.genesis.block.epochSeed, testBeaconReveal(1));
  EXPECT_EQ(block.block.epochSeed, expected);
  ASSERT_TRUE(producer.ensureEpochSeed(1).isOk());
  EXPECT_EQ(producer.getEpochSeed(), expected);

  // A peer checking the blocks derives the same seed from its own state.
  syncPeer();
  ASSERT_FALSE(HasFailure());
  ASSERT_TRUE(peer.ensureEpochSeed(1).isOk());
  EXPECT_EQ(peer.getEpochSeed(), expected);
}

TEST_F(BeaconSeedTest, WithoutARevealTheSeedIsTheAbsentOne) {
  auto& producer = harness_.producer;
  Ledger::ChainNode block = startChain();
  ASSERT_FALSE(HasFailure());
  block = produce(block, 11, {transferAt(11)});
  ASSERT_FALSE(HasFailure());
  const std::string seed0 = harness_.genesis.block.epochSeed;
  const std::string seed1 = consensus::deriveEpochSeedV2(1, net(), seed0, std::nullopt);
  EXPECT_EQ(block.block.epochSeed, seed1);
  EXPECT_NE(seed1, consensus::deriveEpochSeedV2(1, net(), seed0, testBeaconReveal(1)));

  // An empty epoch 2 takes the absent seed too.
  block = produce(block, 31, {transferAt(31)});
  ASSERT_FALSE(HasFailure());
  const std::string seed2 = consensus::deriveEpochSeedV2(2, net(), seed1, std::nullopt);
  EXPECT_EQ(block.block.epochSeed, consensus::deriveEpochSeedV2(3, net(), seed2, std::nullopt));
  ASSERT_TRUE(producer.ensureEpochSeed(3).isOk());
  EXPECT_EQ(producer.getEpochSeed(), block.block.epochSeed);
}

// S2 regression: the leader of epoch E-1's last block used to pick among block variants until the
// seed of E (which hashed E-1's last block hashes) suited it. Two variants of that block, with
// different records, now give the same seed for E: on the chain deriving it and in the next
// epoch's first block.
TEST_F(BeaconSeedTest, TheLastLeaderCannotSteerTheNextSeed) {
  auto& producer = harness_.producer;
  auto& peer = harness_.peer;
  Ledger::ChainNode tip = startChain();
  ASSERT_FALSE(HasFailure());
  tip = produce(tip, 3, {transferAt(3), reveal(1)});
  ASSERT_FALSE(HasFailure());
  syncPeer();
  ASSERT_FALSE(HasFailure());

  // The last slot of epoch 0: one variant on each chain.
  const uint64_t last = harness_.chainConfig.slotsPerEpoch - 1;
  const Ledger::Record shared = transferAt(last);
  producer.setClockOverride(producer.getSlotEndTime(last));
  peer.setClockOverride(peer.getSlotEndTime(last));
  Ledger::ChainNode plain = makeNextBlockAtSlot(producer, tip, last, withRenewals(producer, last, {shared}));
  Ledger::ChainNode ground = makeNextBlockAtSlot(peer, tip, last, withRenewals(peer, last, {shared, transferAt(last)}));
  ASSERT_FALSE(HasFailure());
  ASSERT_TRUE(producer.addBlock(plain).isOk());
  auto added = peer.addBlock(ground);
  ASSERT_TRUE(added.isOk()) << added.error().message;
  // v1 hashed these into the seed of epoch 1.
  ASSERT_NE(plain.hash, ground.hash);

  ASSERT_TRUE(producer.ensureEpochSeed(1).isOk());
  const std::string producerSeed = producer.getEpochSeed();
  ASSERT_TRUE(peer.ensureEpochSeed(1).isOk());
  EXPECT_EQ(peer.getEpochSeed(), producerSeed);
  EXPECT_EQ(producerSeed,
            consensus::deriveEpochSeedV2(1, net(), harness_.genesis.block.epochSeed, testBeaconReveal(1)));

  // The first block of epoch 1 on each chain carries that seed.
  const uint64_t first = harness_.chainConfig.slotsPerEpoch;
  producer.setClockOverride(producer.getSlotEndTime(first));
  peer.setClockOverride(peer.getSlotEndTime(first));
  Ledger::ChainNode next1 =
      makeNextBlockAtSlot(producer, plain, first, withRenewals(producer, first, {transferAt(first)}));
  Ledger::ChainNode next2 = makeNextBlockAtSlot(peer, ground, first, withRenewals(peer, first, {transferAt(first)}));
  ASSERT_FALSE(HasFailure());
  EXPECT_EQ(next1.block.epochSeed, producerSeed);
  EXPECT_EQ(next2.block.epochSeed, producerSeed);
}

// Before epoch E's first block, a node elects E's leaders with a provisional seed. A reveal landing
// in E-1's last block, after that, changes the seed of E: the next refresh installs it.
TEST_F(BeaconSeedTest, ALateRevealCorrectsTheProvisionalSeed) {
  auto& producer = harness_.producer;
  Ledger::ChainNode tip = startChain();
  ASSERT_FALSE(HasFailure());

  const uint64_t last = harness_.chainConfig.slotsPerEpoch - 1;
  const std::string seed0 = harness_.genesis.block.epochSeed;
  producer.setClockOverride(producer.getSlotStartTime(last + 2));
  ASSERT_EQ(producer.getCurrentEpoch(), 1u);
  producer.refreshStakeholders();
  ASSERT_TRUE(producer.ensureEpochSeed(1).isOk()); // already installed: a no-op
  EXPECT_EQ(producer.getEpochSeed(), consensus::deriveEpochSeedV2(1, net(), seed0, std::nullopt))
      << "provisional: no reveal yet";

  Ledger::ChainNode lastBlock =
      makeNextBlockAtSlot(producer, tip, last, withRenewals(producer, last, {transferAt(last), reveal(1)}));
  ASSERT_FALSE(HasFailure());
  auto added = producer.addBlock(lastBlock);
  ASSERT_TRUE(added.isOk()) << added.error().message;
  producer.refreshStakeholders();
  ASSERT_TRUE(producer.ensureEpochSeed(1).isOk()); // a stale cached seed would stay
  EXPECT_EQ(producer.getEpochSeed(), consensus::deriveEpochSeedV2(1, net(), seed0, testBeaconReveal(1)));
}

// A seed walked across empty epochs mixes the reveal of the first of them, which pruning drops once
// the epoch's first block applies. The seed of an epoch already in a block is read from that block,
// so re-deriving it later (the single-seed cache evicted by the clock's next epoch) still agrees.
TEST_F(BeaconSeedTest, AnEpochsSeedOutlivesThePrunedReveal) {
  auto& producer = harness_.producer;
  Ledger::ChainNode tip = startChain();
  ASSERT_FALSE(HasFailure());
  tip = produce(tip, 3, {transferAt(3), reveal(1)});
  ASSERT_FALSE(HasFailure());
  // Epochs 1..4 pass without a block; epoch 5's first block walks the seed from epoch 0's.
  const uint64_t epoch = 5;
  const uint64_t slot = epoch * harness_.chainConfig.slotsPerEpoch + 1;
  tip = produce(tip, slot, {transferAt(slot)});
  ASSERT_FALSE(HasFailure());
  ASSERT_EQ(tip.block.epoch, epoch);
  std::string expected = consensus::deriveEpochSeedV2(1, net(), harness_.genesis.block.epochSeed, testBeaconReveal(1));
  for (uint64_t e = 2; e <= epoch; ++e) {
    expected = consensus::deriveEpochSeedV2(e, net(), expected, std::nullopt);
  }
  ASSERT_EQ(tip.block.epochSeed, expected);
  ASSERT_FALSE(producer.getBeaconReveal(1).has_value()) << "pruned with epoch 5's first block";

  // The clock in epoch 6 evicts epoch 5's seed; re-derived, it is still the header's.
  producer.setClockOverride(producer.getSlotStartTime(slot + harness_.chainConfig.slotsPerEpoch));
  producer.refreshStakeholders();
  ASSERT_TRUE(producer.ensureEpochSeed(epoch + 1).isOk());
  ASSERT_TRUE(producer.ensureEpochSeed(epoch).isOk());
  EXPECT_EQ(producer.getEpochSeed(), tip.block.epochSeed);
}

// Each epoch's committee is the state after the last block of the epochs two or more before it:
// the snapshot taken at the previous epoch's first block. The beacon's reveal for an epoch is public
// during the epoch before, so nothing a leader does after it can change who leads which slot.
class CommitteeLagTest : public CheckpointJoinTest {
protected:
  void SetUp() override {
    // Just above the helpers' record windows (an hour and a minute): a joiner may seal ~74 epochs on.
    maxValidationTimespanSeconds_ = 3700;
    CheckpointJoinTest::SetUp();
  }

  /** Account `id` revokes its miner registration, valid at `slot`. */
  Ledger::Record revokeMinerAt(uint64_t slot, uint64_t id, const utl::MlDsaKeyPair& key) {
    Ledger::TxMinerRegister tx;
    tx.walletId = id;
    tx.fee = 1;
    tx.idempotentId = idem_++;
    windowAt(tx, slot);
    Ledger::Record rec;
    rec.type = Ledger::T_MINER_REVOKE;
    rec.data = utl::binaryPack(static_cast<const Ledger::TxMiner&>(tx));
    rec.signatures = {signMessage(key, rec.signingMessage(harness_.producer.getNetworkId()))};
    return rec;
  }

  uint64_t epochOf(uint64_t slot) const { return slot / harness_.chainConfig.slotsPerEpoch; }

  /** The first block of epoch `epoch` (> the tip's), in a slot the genesis miner leads. */
  Ledger::ChainNode openEpoch(const Ledger::ChainNode& tip, uint64_t epoch, std::vector<Ledger::Record> records = {}) {
    slot_ = epoch * harness_.chainConfig.slotsPerEpoch - 1;
    auto block = nextLedByGenesisMiner(tip, std::move(records));
    EXPECT_EQ(block.block.epoch, epoch) << "no block in epoch " << epoch << "'s slots the genesis miner leads";
    EXPECT_FALSE(block.block.committee.empty()) << "block " << block.block.index << " opens its epoch";
    return block;
  }

  static std::set<uint64_t> idsOf(const std::vector<Ledger::CommitteeMember>& committee) {
    std::set<uint64_t> ids;
    for (const auto& m : committee) {
      ids.insert(m.id);
    }
    return ids;
  }
  static std::set<uint64_t> idsOf(const std::vector<consensus::Stakeholder>& stakeholders) {
    std::set<uint64_t> ids;
    for (const auto& s : stakeholders) {
      ids.insert(s.id);
    }
    return ids;
  }
};

TEST_F(CommitteeLagTest, AStakeMoveInTheLastBlockReachesTheCommitteeAnEpochLater) {
  Ledger::ChainNode tip = startChain();
  ASSERT_FALSE(HasFailure());
  tip = openEpoch(tip, 1);
  ASSERT_FALSE(HasFailure());
  // Epoch 1's last block (after the reveal for epoch 2 is known) registers a miner.
  const uint64_t last = 2 * harness_.chainConfig.slotsPerEpoch - 1;
  slot_ = last;
  tip = produce(tip, last, {transferAt(last), registerMinerAt(last, user_.id, user_.key)});
  ASSERT_FALSE(HasFailure());
  ASSERT_TRUE(harness_.producer.getAccount(user_.id).value().wallet.miner.registered);

  tip = openEpoch(tip, 2);
  ASSERT_FALSE(HasFailure());
  EXPECT_EQ(idsOf(tip.block.committee), std::set<uint64_t>{kTestMinerId}) << "fixed before the registration";
  tip = openEpoch(tip, 3);
  ASSERT_FALSE(HasFailure());
  EXPECT_EQ(idsOf(tip.block.committee), (std::set<uint64_t>{kTestMinerId, user_.id}));

  // A peer validating from genesis derives the same committees.
  feed(harness_.peer, 1, harness_.producer.getNextBlockId());
}

TEST_F(CommitteeLagTest, AnEmptyPreviousEpochUsesTheStateBeforeIt) {
  Ledger::ChainNode tip = startChain();
  ASSERT_FALSE(HasFailure());
  tip = openEpoch(tip, 1);
  ASSERT_FALSE(HasFailure());
  tip = nextLedByGenesisMiner(tip, {registerMinerAt(slot_ + 1, user_.id, user_.key)});
  ASSERT_FALSE(HasFailure());
  ASSERT_EQ(tip.block.epoch, 1u);

  // Epoch 2 has no block: epoch 3's committee is the state after epoch 1's last block, the state
  // its first block starts from. That block revokes the miner.
  tip = openEpoch(tip, 3, {revokeMinerAt(3 * harness_.chainConfig.slotsPerEpoch, user_.id, user_.key)});
  ASSERT_FALSE(HasFailure());
  EXPECT_EQ(idsOf(tip.block.committee), (std::set<uint64_t>{kTestMinerId, user_.id}));
  ASSERT_FALSE(harness_.producer.getAccount(user_.id).value().wallet.miner.registered);
  // Epoch 4's is the state at epoch 3's start, before the revoke; epoch 5's after it.
  tip = openEpoch(tip, 4);
  ASSERT_FALSE(HasFailure());
  EXPECT_EQ(idsOf(tip.block.committee), (std::set<uint64_t>{kTestMinerId, user_.id}));
  tip = openEpoch(tip, 5);
  ASSERT_FALSE(HasFailure());
  EXPECT_EQ(idsOf(tip.block.committee), std::set<uint64_t>{kTestMinerId});

  feed(harness_.peer, 1, harness_.producer.getNextBlockId());
}

TEST_F(CommitteeLagTest, AJoinersFirstFullEpochTakesTheBlocksCommittee) {
  auto& producer = harness_.producer;
  Ledger::ChainNode tip = startChain();
  ASSERT_FALSE(HasFailure());
  while (producer.getCheckpoint().lastId == 0) {
    tip = next(tip);
    ASSERT_FALSE(HasFailure());
    ASSERT_LT(slot_, 200u) << "no second checkpoint rotation";
  }
  // The joiner starts at the previous checkpoint and turns Full at the current one, which opens
  // epoch `full`: blocks after it are checked Full, but it never saw epoch `full`'s start state.
  const auto checkpoint = producer.getCheckpoint();
  const uint64_t full = producer.readBlock(checkpoint.currentId).value().block.epoch;
  ASSERT_EQ(tip.block.epoch, full);
  // A stake move after the checkpoint, in epoch `full`: it reaches epoch full + 2's committee.
  tip = nextLedByGenesisMiner(tip, {registerMinerAt(slot_ + 1, user_.id, user_.key)});
  ASSERT_FALSE(HasFailure());
  ASSERT_EQ(tip.block.epoch, full);

  joiner_ = openJoiner(checkpoint.lastId, /*fresh=*/true);
  feed(*joiner_, checkpoint.lastId, producer.getNextBlockId());
  ASSERT_FALSE(HasFailure());

  // Epoch full + 1: the joiner did not take full's snapshot (it was warming up), so it cannot
  // compute this committee itself; it takes it from the opening block.
  auto unknown = joiner_->refreshStakeholders((full + 1) * harness_.chainConfig.slotsPerEpoch);
  EXPECT_FALSE(unknown.isOk()) << "epoch " << full + 1 << "'s committee needs epoch " << full << "'s snapshot";
  tip = openEpoch(tip, full + 1);
  ASSERT_FALSE(HasFailure());
  EXPECT_EQ(idsOf(tip.block.committee), std::set<uint64_t>{kTestMinerId});
  feed(*joiner_, tip.block.index, tip.block.index + 1);
  ASSERT_FALSE(HasFailure());

  // Epoch full + 2: computed from the joiner's own state at full + 1's start, as the producer did.
  const uint64_t nextOpening = (full + 2) * harness_.chainConfig.slotsPerEpoch;
  joiner_->setClockOverride(producer.getSlotEndTime(nextOpening));
  auto computed = joiner_->refreshStakeholders(nextOpening);
  ASSERT_TRUE(computed.isOk()) << computed.error().message;
  EXPECT_EQ(idsOf(joiner_->getStakeholders()), (std::set<uint64_t>{kTestMinerId, user_.id}));
  tip = openEpoch(tip, full + 2);
  ASSERT_FALSE(HasFailure());
  EXPECT_EQ(chain_block::calculateStakeSnapshotHash(joiner_->getStakeholders()), tip.block.stakeSnapshotHash);
  feed(*joiner_, tip.block.index, tip.block.index + 1);
}

// A joiner restarted from its ledger after its checkpoint rotation replays the blocks it admitted
// Full as Full: it records the same epoch start snapshots as in its first run, so it can still
// compute, and seal under, the next epoch's committee itself.
TEST_F(CommitteeLagTest, AJoinerRestartedAfterItsRotationSealsTheNextEpochsFirstBlock) {
  auto& producer = harness_.producer;
  Ledger::ChainNode tip = startChain();
  ASSERT_FALSE(HasFailure());
  while (producer.getCheckpoint().lastId == 0) {
    tip = next(tip);
    ASSERT_FALSE(HasFailure());
    ASSERT_LT(slot_, 200u) << "no second checkpoint rotation";
  }
  const auto checkpoint = producer.getCheckpoint();
  const uint64_t full = tip.block.epoch;
  tip = nextLedByGenesisMiner(tip, {registerMinerAt(slot_ + 1, user_.id, user_.key)});
  ASSERT_FALSE(HasFailure());
  ASSERT_EQ(tip.block.epoch, full);
  // A node seals only once its blocks span the transaction validity window: the epoch sealed
  // starts past it. The epoch before it opens after the rotation, so the joiner admits that block
  // Full and snapshots its start.
  const uint64_t slotsPerEpoch = harness_.chainConfig.slotsPerEpoch;
  const uint64_t windowSlots = harness_.chainConfig.maxValidationTimespanSeconds / harness_.chainConfig.slotDuration;
  const uint64_t startSlot = producer.readBlock(checkpoint.lastId).value().block.slot;
  const uint64_t sealEpoch = (startSlot + windowSlots + 1) / slotsPerEpoch + 2;
  ASSERT_GT(sealEpoch - 1, full + 1);
  tip = openEpoch(tip, sealEpoch - 1);
  ASSERT_FALSE(HasFailure());
  tip = nextLedByGenesisMiner(tip);
  ASSERT_FALSE(HasFailure());
  ASSERT_EQ(tip.block.epoch, sealEpoch - 1);

  joiner_ = openJoiner(checkpoint.lastId, /*fresh=*/true);
  feed(*joiner_, checkpoint.lastId, producer.getNextBlockId());
  ASSERT_FALSE(HasFailure());
  joiner_.reset();
  joiner_ = openJoiner(checkpoint.lastId, /*fresh=*/false);
  ASSERT_FALSE(HasFailure());

  // The restarted joiner seals epoch sealEpoch's first block; the producer accepts it.
  slot_ = sealEpoch * slotsPerEpoch - 1;
  do {
    ++slot_;
  } while (!genesisMinerLeads(slot_));
  ASSERT_EQ(epochOf(slot_), sealEpoch);
  Chain& joiner = *joiner_;
  joiner.setClockOverride(joiner.getSlotEndTime(slot_));
  auto due = joiner.collectRenewals(slot_);
  ASSERT_TRUE(due.isOk()) << due.error().message;
  std::vector<Ledger::Record> records = signedRenewals(due.value());
  records.push_back(transferAt(slot_));
  auto committee = joiner.refreshStakeholders(slot_);
  ASSERT_TRUE(committee.isOk()) << committee.error().message;
  ASSERT_TRUE(joiner.ensureEpochSeed(sealEpoch).isOk());
  auto block = joiner.linkNextBlock(tip, slot_, kTestMinerId, joiner.getSlotEndTime(slot_), records);
  auto sealed = joiner.sealBlock(block);
  ASSERT_TRUE(sealed.isOk()) << sealed.error().message;
  signAsLeader(block, joiner.getNetworkId());
  ASSERT_TRUE(joiner.addBlock(block).isOk());
  EXPECT_EQ(idsOf(block.block.committee), (std::set<uint64_t>{kTestMinerId, user_.id}));
  auto accepted = producer.addBlock(block);
  EXPECT_TRUE(accepted.isOk()) << accepted.error().message;
}

// Accepted gap (final review F2): a miner restarted while its tip is in the epoch its checkpoint
// rotation opened (`full`) replays that rotation block as a checkpoint replay, so it holds no
// snapshot of `full`'s start and cannot open full + 1. It then elects no one there (no provisional
// committee from an earlier epoch). If full + 1 stays empty, full + 2's committee is the bank's own
// candidates (no block since full ended): the restarted miner seals full + 2's first block and the
// network accepts it.
TEST_F(CommitteeLagTest, AMinerRestartedInItsRotationEpochRecoversAnEpochLater) {
  auto& producer = harness_.producer;
  const uint64_t slotsPerEpoch = harness_.chainConfig.slotsPerEpoch;
  Ledger::ChainNode tip = startChain();
  ASSERT_FALSE(HasFailure());
  // Blocks thirty epochs apart: the rotation the joiner turns Full at is past the validity window
  // from its start (a node seals only once its blocks span it).
  while (producer.getCheckpoint().lastId == 0) {
    slot_ = (slot_ / slotsPerEpoch + 30) * slotsPerEpoch - 1;
    tip = next(tip);
    ASSERT_FALSE(HasFailure());
    ASSERT_LT(slot_, 100 * 30 * slotsPerEpoch) << "no second checkpoint rotation";
  }
  const auto checkpoint = producer.getCheckpoint();
  ASSERT_EQ(tip.block.index, checkpoint.currentId) << "the tip is the rotation block";
  const uint64_t full = tip.block.epoch;
  tip = next(tip);
  ASSERT_FALSE(HasFailure());
  ASSERT_EQ(tip.block.epoch, full);
  const uint64_t windowSlots = harness_.chainConfig.maxValidationTimespanSeconds / harness_.chainConfig.slotDuration;
  ASSERT_GT((full + 1) * slotsPerEpoch, producer.readBlock(checkpoint.lastId).value().block.slot + windowSlots);

  joiner_ = openJoiner(checkpoint.lastId, /*fresh=*/true);
  feed(*joiner_, checkpoint.lastId, producer.getNextBlockId());
  ASSERT_FALSE(HasFailure());
  joiner_.reset(); // restarted with its tip still in `full`
  joiner_ = openJoiner(checkpoint.lastId, /*fresh=*/false);
  ASSERT_FALSE(HasFailure());
  Chain& joiner = *joiner_;

  // Epoch full + 1: no committee, so no leader, and no opening block sealed.
  const uint64_t opening1 = (full + 1) * slotsPerEpoch;
  joiner.setClockOverride(joiner.getSlotEndTime(opening1));
  joiner.refreshStakeholders();
  EXPECT_TRUE(joiner.getStakeholders().empty()) << "no provisional committee kept from epoch " << full;
  EXPECT_FALSE(joiner.isStakeholderSlotLeader(kTestMinerId, opening1));
  EXPECT_FALSE(joiner.refreshStakeholders(opening1).isOk()) << "full + 1 needs full's start snapshot";
  {
    auto due = joiner.collectRenewals(opening1);
    ASSERT_TRUE(due.isOk()) << due.error().message;
    std::vector<Ledger::Record> records = signedRenewals(due.value());
    records.push_back(transferAt(opening1));
    auto block = joiner.linkNextBlock(tip, opening1, kTestMinerId, joiner.getSlotEndTime(opening1), records);
    auto sealed = joiner.sealBlock(block);
    EXPECT_FALSE(sealed.isOk()) << "the restarted miner cannot open epoch " << full + 1;
    if (sealed.isOk()) {
      joiner.abandonSeal();
    }
  }

  // Full + 1 stays empty. Epoch full + 2: the restarted miner elects and seals its first block.
  slot_ = (full + 2) * slotsPerEpoch - 1;
  do {
    ++slot_;
  } while (!genesisMinerLeads(slot_));
  ASSERT_EQ(epochOf(slot_), full + 2);
  joiner.setClockOverride(joiner.getSlotEndTime(slot_));
  joiner.refreshStakeholders();
  EXPECT_TRUE(joiner.isStakeholderSlotLeader(kTestMinerId, slot_)) << "the provisional committee is back";
  auto due = joiner.collectRenewals(slot_);
  ASSERT_TRUE(due.isOk()) << due.error().message;
  std::vector<Ledger::Record> records = signedRenewals(due.value());
  records.push_back(transferAt(slot_));
  auto committee = joiner.refreshStakeholders(slot_);
  ASSERT_TRUE(committee.isOk()) << committee.error().message;
  ASSERT_TRUE(joiner.ensureEpochSeed(full + 2).isOk());
  auto block = joiner.linkNextBlock(tip, slot_, kTestMinerId, joiner.getSlotEndTime(slot_), records);
  auto sealed = joiner.sealBlock(block);
  ASSERT_TRUE(sealed.isOk()) << sealed.error().message;
  signAsLeader(block, joiner.getNetworkId());
  ASSERT_TRUE(joiner.addBlock(block).isOk());
  auto accepted = producer.addBlock(block);
  EXPECT_TRUE(accepted.isOk()) << accepted.error().message;
  // A node validating from genesis accepts it too.
  feed(harness_.peer, 1, producer.getNextBlockId());
}

/**
 * Seed agreement across node types (final review F3): one chain, built on the producer, with
 * reveals in most epochs, an empty epoch, and two beacon re-certifications with new seed anchors
 * (one committed before its epoch's reveal lands, one after). Every kind of node that takes it must
 * derive, after every block it checks Full, the producer's epoch seed (this epoch's and the
 * provisional next), committee and recorded reveals.
 */
class SeedAgreementTest : public BeaconSeedTest {
protected:
  struct Observed {
    uint64_t epoch{0};
    std::string seed;
    std::string nextSeed;
    std::vector<std::pair<uint64_t, uint64_t>> committee;
    std::optional<std::string> reveal;
    std::optional<std::string> nextReveal;
  };

  static Observed observe(Chain& node, const Ledger::ChainNode& block) {
    Observed o;
    o.epoch = block.block.epoch;
    node.setClockOverride(node.getSlotEndTime(block.block.slot));
    for (const auto& s : node.getStakeholders()) {
      o.committee.emplace_back(s.id, s.stake);
    }
    o.reveal = node.getBeaconReveal(o.epoch);
    o.nextReveal = node.getBeaconReveal(o.epoch + 1);
    auto seed = node.ensureEpochSeed(o.epoch);
    EXPECT_TRUE(seed.isOk()) << seed.error().message;
    o.seed = node.getEpochSeed();
    auto next = node.ensureEpochSeed(o.epoch + 1);
    EXPECT_TRUE(next.isOk()) << next.error().message;
    o.nextSeed = node.getEpochSeed();
    return o;
  }

  void expectAgrees(Chain& node, uint64_t index, const std::string& who) {
    auto block = harness_.producer.readBlock(index);
    ASSERT_TRUE(block.isOk());
    const Observed got = observe(node, block.value());
    const Observed& want = expected_.at(index);
    const std::string where =
        who + ", after block " + std::to_string(index) + " (epoch " + std::to_string(want.epoch) + ")";
    EXPECT_EQ(utl::hexEncode(got.seed), utl::hexEncode(want.seed)) << where << ": epoch seed";
    EXPECT_EQ(utl::hexEncode(got.nextSeed), utl::hexEncode(want.nextSeed)) << where << ": next epoch's seed";
    EXPECT_EQ(got.committee, want.committee) << where << ": committee";
    EXPECT_EQ(got.reveal, want.reveal) << where << ": reveal for this epoch";
    EXPECT_EQ(got.nextReveal, want.nextReveal) << where << ": reveal for the next epoch";
    ++comparisons_;
  }

  /** A node as Miner::init makes one, on its own ledger in `dir`. */
  std::unique_ptr<Chain> openNode(const std::filesystem::path& dir, uint64_t start, bool fresh) {
    auto node = std::make_unique<Chain>();
    consensus::SlotCommittee::Config consensusConfig;
    consensusConfig.timeOffsetMs = 0;
    node->initConsensus(consensusConfig);
    if (fresh) {
      Ledger::InitConfig ledger;
      ledger.workDir = dir.string();
      ledger.startingBlockId = start;
      EXPECT_TRUE(node->initLedger(ledger).isOk());
    } else {
      EXPECT_TRUE(node->mountLedger(dir.string()).isOk());
    }
    auto loaded = node->loadFromLedger(start);
    EXPECT_TRUE(loaded.isOk()) << loaded.error().message;
    return node;
  }

  /** Admin-signed (2 of the 3 keys startChain set) T_BEACON_CERT for the next generation. */
  Ledger::Record recertify(const utl::MlDsaKeyPair& key, const std::string& secret, uint64_t anchorEpoch) {
    BeaconCertificate next = harness_.producer.getAuthority().value().beacon;
    next.generation += 1;
    next.publicKey = key.publicKey;
    next.cutoverHeight = BeaconCertificate::kNoCutover;
    next.cutoverHash.clear();
    next.seedAnchor = consensus::beaconSeedValue(secret, kTestBeaconSeedChainLength);
    next.seedAnchorEpoch = anchorEpoch;
    next.seedChainLength = kTestBeaconSeedChainLength;
    Ledger::Record rec = makeBeaconCertRecord(next, adminKeys_[0], net(), idem_++, harness_.chainConfig.genesisTime);
    rec.signatures.push_back(signMessage(adminKeys_[1], rec.signingMessage(net())));
    return rec;
  }

  static std::string revealOn(const std::string& secret, uint64_t anchorEpoch, uint64_t epoch) {
    return consensus::beaconSeedValue(secret, kTestBeaconSeedChainLength - (epoch - anchorEpoch));
  }

  std::map<uint64_t, Observed> expected_;
  size_t comparisons_ = 0;
};

TEST_F(SeedAgreementTest, EveryNodeTypeDerivesTheSameSeedsAcrossReCertifications) {
  auto& producer = harness_.producer;
  const uint64_t spe = harness_.chainConfig.slotsPerEpoch;
  const std::string secret2(32, '\x22');
  const std::string secret3(32, '\x33');
  const utl::MlDsaKeyPair key2 = makeKeyPair();
  const utl::MlDsaKeyPair key3 = makeKeyPair();
  constexpr uint64_t kEmptyEpoch = 3, kCert2Epoch = 4, kCert3Epoch = 6, kLastEpoch = 11;

  Ledger::ChainNode tip = startChain();
  ASSERT_FALSE(HasFailure());
  expected_[tip.block.index] = observe(producer, tip);
  std::map<uint64_t, uint64_t> openingOf; // epoch -> its first block
  auto at = [&](uint64_t epoch, uint64_t offset, std::vector<Ledger::Record> records) {
    slot_ = epoch * spe + offset;
    records.push_back(transferAt(slot_));
    tip = produceTracked(tip, slot_, records);
    openingOf.try_emplace(epoch, tip.block.index);
    expected_[tip.block.index] = observe(producer, tip);
  };
  for (uint64_t e = 0; e <= kLastEpoch && !HasFailure(); ++e) {
    if (e == kEmptyEpoch) {
      continue; // no block, so no reveal for the epoch after it either
    }
    if (e > 0) {
      at(e, 0, {});
    }
    if (e < kCert2Epoch) {
      at(e, 3, {reveal(e + 1)});
      at(e, 6, {});
    } else if (e == kCert2Epoch) { // re-certified before this epoch's reveal lands
      at(e, 3, {recertify(key2, secret2, kCert2Epoch)});
      at(e, 6, {makeBeaconSeedRecord(e + 1, revealOn(secret2, kCert2Epoch, e + 1), key2, net())});
    } else if (e < kCert3Epoch) {
      at(e, 3, {makeBeaconSeedRecord(e + 1, revealOn(secret2, kCert2Epoch, e + 1), key2, net())});
      at(e, 6, {});
    } else if (e == kCert3Epoch) { // re-certified after this epoch's reveal landed
      at(e, 3, {makeBeaconSeedRecord(e + 1, revealOn(secret2, kCert2Epoch, e + 1), key2, net())});
      at(e, 6, {recertify(key3, secret3, kCert3Epoch)});
    } else {
      at(e, 3, {makeBeaconSeedRecord(e + 1, revealOn(secret3, kCert3Epoch, e + 1), key3, net())});
      at(e, 6, {});
    }
  }
  ASSERT_FALSE(HasFailure());
  ASSERT_EQ(producer.getAuthority().value().beacon.generation, 3u);

  // The seeds the producer's blocks carry are the v2 seeds of the reveals each epoch got.
  auto seedOf = [&](uint64_t epoch) { return producer.readBlock(openingOf.at(epoch)).value().block.epochSeed; };
  const std::string emptySeed =
      consensus::deriveEpochSeedV2(kEmptyEpoch, net(), seedOf(kEmptyEpoch - 1), testBeaconReveal(kEmptyEpoch));
  EXPECT_EQ(seedOf(kEmptyEpoch + 1), consensus::deriveEpochSeedV2(kEmptyEpoch + 1, net(), emptySeed, std::nullopt))
      << "the empty epoch carried no reveal for the next";
  EXPECT_EQ(seedOf(kCert2Epoch + 1), consensus::deriveEpochSeedV2(kCert2Epoch + 1, net(), seedOf(kCert2Epoch),
                                                                  revealOn(secret2, kCert2Epoch, kCert2Epoch + 1)))
      << "the reveal on the new anchor, committed after the re-certification";
  EXPECT_EQ(seedOf(kCert3Epoch + 1), consensus::deriveEpochSeedV2(kCert3Epoch + 1, net(), seedOf(kCert3Epoch),
                                                                  revealOn(secret2, kCert2Epoch, kCert3Epoch + 1)))
      << "the reveal landed before the re-certification";
  EXPECT_EQ(seedOf(kCert3Epoch + 2), consensus::deriveEpochSeedV2(kCert3Epoch + 2, net(), seedOf(kCert3Epoch + 1),
                                                                  revealOn(secret3, kCert3Epoch, kCert3Epoch + 2)))
      << "the first reveal on the third anchor";
  const uint64_t end = producer.getNextBlockId();
  const uint64_t first = expected_.begin()->first;

  // (a) A node from genesis, checking every block Full.
  auto& peer = harness_.peer;
  for (uint64_t i = 1; i < end && !HasFailure(); ++i) {
    feed(peer, i, i + 1);
    if (i >= first) {
      expectAgrees(peer, i, "genesis node");
    }
  }

  // (b) A node restarted from its own ledger after every block (loadFromLedger from block 0).
  const auto reloadDir = joinerDir_.string() + "-reload";
  {
    std::error_code ec;
    std::filesystem::remove_all(reloadDir, ec);
    auto node = openNode(reloadDir, 0, /*fresh=*/true);
    for (uint64_t i = 0; i < end && !HasFailure(); ++i) {
      feed(*node, i, i + 1);
      node.reset();
      node = openNode(reloadDir, 0, /*fresh=*/false);
      if (i >= first) {
        expectAgrees(*node, i, "node reloaded from 0");
      }
    }
    node.reset();
    std::filesystem::remove_all(reloadDir, ec);
  }

  // (c) A checkpoint joiner from every checkpoint but the last, Full from the next one.
  ASSERT_GE(rotations_.size(), 3u);
  ASSERT_LE(rotations_.at(1), openingOf.at(kCert2Epoch)) << "a joiner is Full across both re-certifications";
  for (size_t k = 0; k + 1 < rotations_.size() && !HasFailure(); ++k) {
    const auto dir = joinerDir_.string() + "-" + std::to_string(k);
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    auto joiner = openNode(dir, rotations_[k], /*fresh=*/true);
    for (uint64_t i = rotations_[k]; i < end && !HasFailure(); ++i) {
      feed(*joiner, i, i + 1);
      if (i >= rotations_[k + 1]) {
        expectAgrees(*joiner, i, "joiner from checkpoint " + std::to_string(rotations_[k]));
      }
    }
    joiner.reset();
    std::filesystem::remove_all(dir, ec);
  }
  EXPECT_GT(comparisons_, 2 * (end - first));
}

// Every system account but genesis may name a recovery set of its own, as any account: lost or stolen
// keys of the fee, reserve, registrar or recycle account have a way back short of a re-genesis. (Genesis
// keeps its own: the genesis recovery set in the chain authority.)
TEST_F(MinerLivenessTest, ASystemAccountHasAWayBackOfItsOwn) {
  auto& producer = harness_.producer;
  auto& peer = harness_.peer;
  const uint64_t id = AccountBuffer::ID_FEE;
  const auto guardian = makeKeyPair();
  const auto nextKey = makeKeyPair();
  const int64_t from = harness_.chainConfig.genesisTime;
  const uint64_t halfEpoch = chain_tx::minRecoveryDelaySeconds(harness_.chainConfig);

  auto update = [&](const utl::MlDsaKeyPair& signer, uint64_t idem, const Client::AccountRecovery& recovery) {
    Client::UserAccount account{peer.getAccount(id).value().wallet, AccountAttachment::emptySerialized()};
    account.wallet.recovery = recovery;
    Ledger::TxUserUpdate uu;
    uu.walletId = id;
    uu.fee = 5000;
    uu.meta = account.ltsToString();
    uu.idempotentId = idem;
    uu.validationTsMin = from;
    uu.validationTsMax = from + 3600;
    return makeRecord(Ledger::T_USER_UPDATE, uu, signer, producer.getNetworkId());
  };
  auto announce = [&](const utl::MlDsaKeyPair& signer, uint64_t idem) {
    AccountRecoveryAction action;
    action.kind = AccountRecoveryAction::ANNOUNCE;
    action.publicKeys = {nextKey.publicKey};
    action.minSignatures = 1;
    Ledger::TxAccountRecovery tx;
    tx.walletId = id;
    tx.meta = action.ltsToString();
    tx.fee = minimumFeeFor(harness_.chainConfig, Ledger::TypedTx(tx)).value();
    tx.idempotentId = idem;
    tx.validationTsMin = from;
    tx.validationTsMax = from + 3600;
    return makeRecord(Ledger::T_ACCOUNT_RECOVERY, tx, signer, producer.getNetworkId());
  };
  auto pay = [&](const utl::MlDsaKeyPair& signer, uint64_t idem) {
    Ledger::TxDefault tx;
    tx.tokenId = AccountBuffer::ID_GENESIS;
    tx.fromWalletId = id;
    tx.toWalletId = AccountBuffer::ID_RESERVE;
    tx.amount = 10;
    tx.fee = 1;
    tx.idempotentId = idem;
    tx.validationTsMin = from;
    tx.validationTsMax = from + 3600;
    return makeRecord(Ledger::T_DEFAULT, tx, signer, producer.getNetworkId());
  };
  auto refused = [&](const Ledger::Record& record) {
    AccountBuffer scratch;
    return !producer.addBufferTransaction(scratch, record, kTestMinerId).isOk();
  };
  auto recovery = [&] { return peer.getAccount(id).value().wallet.recovery; };
  uint64_t filler = 100;
  auto upTo = [&](Ledger::ChainNode block, uint64_t slot) {
    for (uint64_t s = block.block.slot + 1; s < slot; ++s) {
      block = commit(block, s, {makeReserveTransfer(harness_, 5, filler++)});
    }
    return block;
  };

  // The fee account's own keys name its first set (funded first: the update pays its fee).
  Ledger::ChainNode block = commit(harness_.genesis, 1, {makeReserveTransfer(harness_, 100000, filler++)});
  Client::AccountRecovery set;
  set.publicKeys = {guardian.publicKey};
  set.minSignatures = 1;
  set.delaySeconds = halfEpoch;
  block = commit(block, 2, {update(harness_.feeKey, 10, set)});
  ASSERT_EQ(recovery(), set);

  // Announced at slot 3 (15 s): epoch 1 starts at 50 s, 35 s later — at least the delay.
  block = commit(block, 3, {announce(guardian, 20)});
  ASSERT_TRUE(recovery().pending);
  EXPECT_EQ(recovery().applyEpoch, 1u);
  EXPECT_TRUE(refused(pay(harness_.feeKey, 30))) << "frozen while announced";

  // Epoch 1's first block hands the account to the announced key.
  block = commit(upTo(block, 10), 10, {makeReserveTransfer(harness_, 5, filler++)});
  EXPECT_FALSE(recovery().pending);
  EXPECT_EQ(peer.getAccount(id).value().wallet.publicKeys, std::vector<std::string>{nextKey.publicKey});
  EXPECT_TRUE(refused(pay(harness_.feeKey, 31))) << "the old key signs no more";
  block = commit(block, 11, {pay(nextKey, 32)});
}

// A re-genesis gives the system accounts new keys, vouched for by the admin set: the old network's
// recovery set (and any announcement) does not come along to take them back. Other accounts keep theirs.
TEST(ImportTest, SystemAccountsEnterWithTheirNewKeysAndNoOldRecovery) {
  auto withRecovery = [](uint64_t id) {
    StateSnapshot::Account old;
    old.id = id;
    old.wallet.publicKeys = {"old-key"};
    old.wallet.minSignatures = 1;
    old.wallet.recovery.publicKeys = {"old-guardian"};
    old.wallet.recovery.minSignatures = 1;
    old.wallet.recovery.delaySeconds = 60;
    old.wallet.recovery.pending = true;
    old.wallet.recovery.nextPublicKeys = {"announced-key"};
    old.wallet.recovery.nextMinSignatures = 1;
    old.wallet.recovery.applyEpoch = 7;
    return old;
  };
  ImportProgress progress;
  progress.systemKeys = {{AccountBuffer::ID_REGISTRAR, {"new-registrar-key"}, 1}};
  BlockChainConfig config;
  config.slotDuration = 5;
  config.slotsPerEpoch = 10;

  auto registrar = ImportTxHandler::entering(withRecovery(AccountBuffer::ID_REGISTRAR), progress, config, 1);
  ASSERT_TRUE(registrar.isOk()) << registrar.error().message;
  EXPECT_EQ(registrar.value().wallet.publicKeys, std::vector<std::string>{"new-registrar-key"});
  EXPECT_EQ(registrar.value().wallet.recovery, Client::AccountRecovery{});

  auto user = ImportTxHandler::entering(withRecovery(AccountBuffer::ID_FIRST_USER), progress, config, 1);
  ASSERT_TRUE(user.isOk()) << user.error().message;
  EXPECT_EQ(user.value().wallet.publicKeys, std::vector<std::string>{"old-key"});
  EXPECT_EQ(user.value().wallet.recovery.publicKeys, std::vector<std::string>{"old-guardian"})
      << "the set carries over";
  EXPECT_TRUE(user.value().wallet.recovery.pending) << "and its announcement";
}

// A pending recovery's apply epoch counted the old network's epochs; the new network starts at epoch 0.
// Kept as it is, the takeover would wait about the old network's height again: it restarts its delay from
// the new network's start instead — never sooner than the owner was promised.
TEST(ImportTest, APendingRecoveryRestartsItsDelayOnTheNewNetwork) {
  StateSnapshot::Account old;
  old.id = AccountBuffer::ID_FIRST_USER;
  old.wallet.publicKeys = {"old-key"};
  old.wallet.minSignatures = 1;
  old.wallet.recovery.publicKeys = {"guardian"};
  old.wallet.recovery.minSignatures = 1;
  old.wallet.recovery.delaySeconds = 60;
  old.wallet.recovery.pending = true;
  old.wallet.recovery.nextPublicKeys = {"announced-key"};
  old.wallet.recovery.nextMinSignatures = 1;
  old.wallet.recovery.applyEpoch = 5000; // deep in the old network
  old.wallet.recovery.announcedAt = 49'990;
  BlockChainConfig config;
  config.slotDuration = 5; // epochs of 50 s
  config.slotsPerEpoch = 10;

  auto entered = ImportTxHandler::entering(old, ImportProgress{}, config, 3);
  ASSERT_TRUE(entered.isOk()) << entered.error().message;
  const Client::AccountRecovery& recovery = entered.value().wallet.recovery;
  EXPECT_TRUE(recovery.pending);
  EXPECT_EQ(recovery.nextPublicKeys, std::vector<std::string>{"announced-key"});
  // 60 s from slot 0 is slot 12: the first epoch starting there or later is epoch 2.
  EXPECT_EQ(recovery.applyEpoch, 2u);
  EXPECT_EQ(recovery.applyEpoch, chain_tx::recoveryApplyEpoch(config, 0, 60));
  EXPECT_EQ(recovery.announcedAt, 3u) << "announced, on the new chain, by its import block";

  // A set with nothing announced carries over as it is.
  StateSnapshot::Account quiet = old;
  quiet.wallet.recovery.pending = false;
  quiet.wallet.recovery.nextPublicKeys.clear();
  quiet.wallet.recovery.nextMinSignatures = 0;
  quiet.wallet.recovery.applyEpoch = 0;
  quiet.wallet.recovery.announcedAt = 0;
  auto kept = ImportTxHandler::entering(quiet, ImportProgress{}, config, 3);
  ASSERT_TRUE(kept.isOk()) << kept.error().message;
  EXPECT_EQ(kept.value().wallet.recovery, quiet.wallet.recovery);
}

// --- Startup replay reads to the ledger's end (review H2) ---

namespace {

/**
 * Overwrite block `index`'s bytes in a single block file (volumes/v000001/000001.dat) so it no
 * longer decodes, keeping its size: the file still mounts, only that block cannot be read. The
 * file is a 24-byte header, then for each block an 8-byte size and that many bytes.
 */
void spoilStoredBlock(const std::filesystem::path& ledgerDir, uint64_t index, uint64_t blockCount) {
  const auto path = ledgerDir / "volumes" / "v000001" / "000001.dat";
  std::fstream file(path, std::ios::in | std::ios::out | std::ios::binary);
  ASSERT_TRUE(file.is_open()) << path;
  const auto fileSize = static_cast<uint64_t>(std::filesystem::file_size(path));
  uint64_t offset = 24;
  uint64_t target = 0;
  uint64_t targetSize = 0;
  for (uint64_t i = 0; i < blockCount; ++i) {
    uint64_t size = 0;
    file.seekg(static_cast<std::streamoff>(offset));
    file.read(reinterpret_cast<char*>(&size), sizeof(size));
    ASSERT_TRUE(file.good());
    if (i == index) {
      target = offset + sizeof(size);
      targetSize = size;
    }
    offset += sizeof(size) + size;
  }
  ASSERT_EQ(offset, fileSize) << "the layout walks to the end of the file";
  file.seekp(static_cast<std::streamoff>(target));
  const std::string junk(targetSize, '\xff');
  file.write(junk.data(), static_cast<std::streamsize>(junk.size()));
}

} // namespace

// Replay must reach the block the ledger ends at. A block it cannot read before that is an error:
// stopping there would leave the state behind the ledger, and every block after would be applied
// to the wrong state.
TEST(ChainTest, LoadFromLedger_FailsOnAnUnreadableBlockBeforeTheEnd) {
  auto genesisKey = makeKeyPair();
  auto feeKey = makeKeyPair();
  auto reserveKey = makeKeyPair();
  auto recycleKey = makeKeyPair();
  Chain::BlockChainConfig chainConfig = makeChainConfig(1000);
  consensus::SlotCommittee::Config consensusConfig;
  consensusConfig.genesisTime = 0;
  consensusConfig.timeOffsetMs = 0;
  consensusConfig.slotDuration = 5;
  consensusConfig.slotsPerEpoch = 10;

  std::filesystem::path tempDir = pp::ledger::test::uniqueTempPath("pp-ledger-chain-test-replay-unreadable");
  std::error_code ec;
  std::filesystem::remove_all(tempDir, ec);
  {
    Chain validator;
    validator.initConsensus(consensusConfig);
    Ledger::InitConfig ledgerConfig;
    ledgerConfig.workDir = tempDir.string();
    ASSERT_TRUE(validator.initLedger(ledgerConfig).isOk());
    validator.setLedgerCommitPolicy(Ledger::CommitPolicy::everyBlock());
    Ledger::ChainNode genesis = makeGenesisBlock(validator, chainConfig, genesisKey, feeKey, reserveKey, recycleKey);
    ASSERT_TRUE(validator.addBlock(genesis).isOk());
    // Two blocks, each with a small RESERVE -> FEE transfer (an empty block would be a premature heartbeat).
    auto transfer = [&](uint64_t idempotentId) {
      Ledger::TxDefault tx;
      tx.tokenId = AccountBuffer::ID_GENESIS;
      tx.fromWalletId = AccountBuffer::ID_RESERVE;
      tx.toWalletId = AccountBuffer::ID_FEE;
      tx.amount = 0;
      tx.fee = 1;
      tx.idempotentId = idempotentId;
      tx.validationTsMin = chainConfig.genesisTime;
      tx.validationTsMax = chainConfig.genesisTime + 3600;
      return makeRecord(Ledger::T_DEFAULT, tx, reserveKey);
    };
    validator.refreshStakeholders();
    Ledger::ChainNode block1 = makeNextBlock(validator, genesis, {transfer(41)});
    auto added1 = validator.addBlock(block1);
    ASSERT_TRUE(added1.isOk()) << added1.error().message;
    Ledger::ChainNode block2 = makeNextBlock(validator, block1, {transfer(42)});
    auto added2 = validator.addBlock(block2);
    ASSERT_TRUE(added2.isOk()) << added2.error().message;
  }
  spoilStoredBlock(tempDir, 1, 3);

  Chain replay;
  replay.initConsensus(consensusConfig);
  ASSERT_TRUE(replay.mountLedger(tempDir.string()).isOk());
  auto loaded = replay.loadFromLedger(0);
  ASSERT_FALSE(loaded.isOk()) << "replay stopped at block " << loaded.value() << " of 3 without an error";
  EXPECT_NE(loaded.error().message.find("block 1"), std::string::npos) << loaded.error().message;
  std::filesystem::remove_all(tempDir, ec);
}
