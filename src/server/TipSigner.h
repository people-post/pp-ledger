#ifndef PP_LEDGER_TIP_SIGNER_H
#define PP_LEDGER_TIP_SIGNER_H

#include "ledger/chain/Types.h"
#include "ledger/client/Client.h"
#include "common/Module.h"
#include "common/ResultOrError.hpp"
#include "ledger/common/Utilities.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace pp::ledger {

/**
 * The beacon's signed tip (beacon-authority ba3, B009): signs each block the beacon commits and
 * keeps only the latest, written to disk before it is served. It never signs a different block at
 * or below the last signed height, so a crash between signing and storing cannot make an honest
 * beacon sign two tips at one height. It holds one or more keys (the current one, and a next one
 * for a rotation) and signs with the one the certificate in force names (beacon-authority ba5).
 * Server thread only.
 */
class TipSigner : public Module {
public:
  struct Error : RoeErrorBase {
    using RoeErrorBase::RoeErrorBase;
  };
  template <typename T>
  using Roe = ResultOrError<T, Error>;

  static constexpr const int32_t E_IO = 1;
  /** The certificate in force names another key: this beacon may not sign. */
  static constexpr const int32_t E_NOT_CERTIFIED = 2;
  /** Signing would put a second tip at or below the last signed height. */
  static constexpr const int32_t E_CONFLICT = 3;

  /** `finalPath`: where the statement of the final block under the tip goes (FN010); empty: none kept. */
  TipSigner(std::string path, std::vector<utl::MlDsaKeyPair> keys, std::string finalPath = {});

  /** Read the persisted tip (none yet on a fresh beacon) and the statement for it, if one names it. */
  Roe<void> load();

  const std::optional<Client::SignedTip>& latest() const { return latest_; }
  /** The statement of the final block under latest() (projects/finality FN010); none yet. */
  const std::optional<Client::SignedFinal>& latestFinal() const { return latestFinal_; }
  /** True when one of this signer's keys is `publicKey`. */
  bool holdsKey(const std::string& publicKey) const;

  /**
   * Sign block `height` (hash `blockHash`) of `cert`'s chain as `cert`'s generation, then persist
   * it. Signing the latest again is a no-op.
   */
  Roe<void> sign(const BeaconCertificate& cert, uint64_t height, const std::string& blockHash);
  /**
   * `message` signed with the key `cert` names (a record the beacon authors, such as its seed
   * reveal). E_NOT_CERTIFIED when this signer does not hold it.
   */
  Roe<std::string> signMessage(const BeaconCertificate& cert, const std::string& message) const;
  /**
   * Sign `statement` (all but its signature, for latest()) as `cert`'s generation, then persist it after
   * the tip. One tip has one statement: the same one again is a no-op, another one E_CONFLICT (a final
   * equivocation an honest beacon never makes).
   */
  Roe<void> signFinal(const BeaconCertificate& cert, Client::SignedFinal statement);

private:
  Roe<void> persist(const Client::SignedTip& tip) const;
  /** The held key `cert` names; E_NOT_CERTIFIED when none is. */
  Roe<const utl::MlDsaKeyPair*> certifiedKey(const BeaconCertificate& cert) const;

  std::string path_;
  std::vector<utl::MlDsaKeyPair> keys_;
  std::optional<Client::SignedTip> latest_;
  std::string finalPath_;
  std::optional<Client::SignedFinal> latestFinal_;
};

} // namespace pp::ledger

#endif // PP_LEDGER_TIP_SIGNER_H
