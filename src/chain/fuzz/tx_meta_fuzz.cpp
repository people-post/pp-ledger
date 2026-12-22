// The meta a transaction carries, as the chain's handlers read it from a submitted record or a block: an account's
// meta (new user, user update, renewal: UserAccount::ltsFromString), an account recovery (AccountRecoveryAction), a
// recovery announcement (RecoveryAnnouncement), a beacon certificate (BeaconCertificate), the chain's meta (genesis,
// config, checkpoint: GenesisAccountMeta) and an ended account's balances (EndUserTxHandler::WrittenOff). The first
// byte picks the decoder. What reads writes back the same.

#include "chain/EndUserTxHandler.h"
#include "ledger/chain/Types.h"
#include "ledger/ledger/Account.h"
#include "testing/FuzzChecks.h"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  using namespace pp::ledger;
  if (size == 0) {
    return 0;
  }
  const std::string meta = fuzz::bytesOf(data + 1, size - 1);
  switch (data[0] % 6) {
    case 0:
      fuzz::ltsChecked<UserAccount>(meta);
      break;
    case 1:
      fuzz::ltsChecked<AccountRecoveryAction>(meta);
      break;
    case 2:
      fuzz::ltsChecked<RecoveryAnnouncement>(meta);
      break;
    case 3:
      fuzz::ltsChecked<BeaconCertificate>(meta);
      break;
    case 4:
      fuzz::ltsChecked<GenesisAccountMeta>(meta);
      break;
    default:
      fuzz::unpackChecked<EndUserTxHandler::WrittenOff>(meta);
      break;
  }
  return 0;
}
