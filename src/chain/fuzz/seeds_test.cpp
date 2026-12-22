// Seeds of the tx_meta target: each meta a handler reads, after the byte that picks its decoder
// (testing/FuzzSeeds.h).

#include "chain/EndUserTxHandler.h"
#include "ledger/chain/Types.h"
#include "ledger/ledger/Account.h"
#include "testing/FuzzSeeds.h"

#include <gtest/gtest.h>

#include <string>

namespace {

using namespace pp::ledger;

const std::filesystem::path kSeeds = PP_LEDGER_FUZZ_SEEDS;

void metaSeed(const std::string& name, char decoder, const std::string& meta) {
  fuzz::seed(kSeeds / "tx_meta", name, std::string(1, decoder) + meta);
}

TEST(FuzzSeeds, TxMeta) {
  UserAccount account;
  account.wallet.mBalances = {{0, 1000}, {5, 20}};
  account.wallet.publicKeys = {std::string(32, 'k')};
  account.wallet.minSignatures = 1;
  account.wallet.keyType = 1;
  account.wallet.domain = "example";
  account.meta = "account meta";
  metaSeed("user_account", 0, account.ltsToString());

  AccountRecoveryAction action;
  action.kind = AccountRecoveryAction::ANNOUNCE;
  action.publicKeys = {std::string(32, 'r'), std::string(32, 'q')};
  action.minSignatures = 2;
  metaSeed("account_recovery", 1, action.ltsToString());

  RecoveryAnnouncement announcement;
  announcement.networkId = "fuzz-net";
  announcement.adminPublicKeys = {std::string(32, 'a')};
  announcement.adminMinSignatures = 1;
  metaSeed("recovery_announcement", 2, announcement.ltsToString());

  BeaconCertificate certificate;
  certificate.networkId = "fuzz-net";
  certificate.generation = 2;
  certificate.publicKey = std::string(32, 'b');
  certificate.cutoverHeight = 40;
  certificate.cutoverHash = std::string(32, 'c');
  metaSeed("beacon_certificate", 3, certificate.ltsToString());

  metaSeed("genesis_account_meta", 4, GenesisAccountMeta{}.ltsToString());

  metaSeed("written_off", 5, utl::binaryPack(EndUserTxHandler::WrittenOff{{{0, 1000}, {5, 20}}, 9}));
}

} // namespace
