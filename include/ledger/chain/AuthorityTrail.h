#ifndef PP_LEDGER_AUTHORITY_TRAIL_H
#define PP_LEDGER_AUTHORITY_TRAIL_H

#include "ledger/chain/TxError.h"
#include "ledger/chain/Types.h"
#include "ledger/client/Client.h"
#include "ledger/ledger/Ledger.h"
#include "common/Logger.h"
#include "ledger/common/Crypto.h"

#include <cstdint>
#include <optional>
#include <string>

namespace pp::ledger {

/**
 * The beacon authority along a run of blocks that are not committed yet (beacon-authority ba5),
 * starting from what a node holds: its network, the certificate in force, the admin set (genesis
 * account wallet) and the config state.
 *
 * observe() follows each block's authority changes — a config update replacing the admin set (and
 * its config pending to the next epoch), a beacon certificate raising the generation — and takes
 * one only if the admin set in force at that point signed it; a genesis renewal must agree with
 * what it followed. The chain of signatures starts at the node's own state, so blocks from an
 * untrusted upstream cannot move the trail to a key the admin set did not certify. verifyTip()
 * then checks a signed tip against the generation in force at the trail's end: the tip's own
 * generation, its key; an older generation is superseded.
 */
class AuthorityTrail {
public:
  /**
   * From a node's own state: its authority and admin set, the config in force and any update
   * pending (the network is the config's).
   */
  AuthorityTrail(ChainAuthority authority, Client::Wallet admin, BlockChainConfig config,
                 std::optional<PendingChainConfig> pending);

  /** The authority genesis sets: its certificate and recovery set, its admin set, its config. */
  static chain_tx::Roe<AuthorityTrail> fromGenesis(const Ledger::Block& genesis);
  /**
   * The authority a node with no blocks learns from its first one (beacon-authority ba5b):
   * genesis (its T_GENESIS) or a checkpoint (its opening genesis renewal, with the config state it
   * carries). Call observe() on the same block next, for the rest of its records.
   */
  static chain_tx::Roe<AuthorityTrail> fromStartingBlock(const Ledger::Block& block);

  /** Follow `block` (the next one after the last observed): a recovery due at its epoch first. */
  chain_tx::Roe<void> observe(const Ledger::Block& block);
  /**
   * Follow one record of block `blockId` in `epoch`; records that do not change the authority are
   * ignored. Call enterEpoch(epoch) first.
   */
  chain_tx::Roe<void> observeRecord(const Ledger::Record& record, uint64_t blockId, uint64_t epoch);
  /**
   * A pending recovery whose epoch has come replaces the admin set (ba7), and a pending config
   * update whose epoch has come is in force, as the chain does.
   */
  void enterEpoch(uint64_t epoch);
  /** True for the records that change the authority (what an AuthorityProof carries). */
  static bool changesAuthority(const Ledger::Record& record);

  /**
   * Replay `proof` from `genesis` up to block `upToBlockId` (beacon-authority ba5b): steps in chain
   * order, each signed by the admin set in force at its point. Returns the trail there: the
   * authority, admin set and config state a checkpoint at that block must carry.
   */
  static chain_tx::Roe<AuthorityTrail> replayProof(const Ledger::Block& genesis, const Client::AuthorityProof& proof,
                                                   uint64_t upToBlockId, uint64_t upToEpoch);

  /** Whether a starting block's authority and admin set are the ones this trail reached. */
  chain_tx::Roe<void> agrees(const ChainAuthority& authority, const Client::Wallet& admin) const;

  /**
   * A later certificate the node holds out of band (beacon-authority ba5c): the admin set signed
   * it, but no block followed here commits it yet. verifyTip() then refuses a tip of an older
   * generation above its cutover, whatever key signed it.
   */
  void setSeenCertificate(std::optional<BeaconCertificate> seen);
  /**
   * A certificate from outside the blocks, checked against this trail's admin set and authority
   * (bp2: a node with no blocks has no chain to check it against): admin-signed, a higher
   * generation, valid as out of band. Kept as the seen certificate, bounding verifyTip, when it is
   * above the one held, or at its generation with a cutover where the held one has none (B039).
   * Refuses one of the generation in force or below: a STATUS `certificate` is often the latest on
   * chain, so a reader skips one whose generation is not above beacon().generation.
   */
  chain_tx::Roe<BeaconCertificate> acceptOutOfBand(const Ledger::Record& record);
  /** Whether `offered` replaces `held` at one generation: a cutover over none (beacon-authority B039). */
  static bool replaces(const BeaconCertificate& held, const BeaconCertificate& offered);
  /**
   * A tip of the generation held out of band (beacon-authority B038): for this network, of the held
   * certificate's generation, signed by its key; the block it names is not checked. Kept when lower
   * than the one kept (true: the bound went down). Until a block commits the held generation,
   * verifyTip() then refuses a tip of an older generation at its height and above. Dropped with the
   * certificate (a higher one, a replacement at its generation, none). Like the certificate, the
   * caller keeps it and hands it to every new trail.
   */
  chain_tx::Roe<bool> acceptGenerationTip(const Client::SignedTip& tip);
  /** The tip acceptGenerationTip() kept, while a certificate is held. */
  const std::optional<Client::SignedTip>& generationTip() const { return generationTip_; }
  /** The certificate held out of band: above the generation in force when kept. */
  const std::optional<BeaconCertificate>& seenCertificate() const { return seen_; }
  /**
   * Equivocation evidence the node holds (beacon-authority ba6): verifyTip() then refuses a tip of
   * its generation above its height.
   */
  void setEquivocation(std::optional<Client::Equivocation> evidence) { equivocation_ = std::move(evidence); }

  /**
   * A tip signed by the generation in force at the trail's end, for this network, and not above
   * the cutover of a later certificate seen out of band, nor at or above the height of a tip of
   * that later generation (acceptGenerationTip).
   */
  chain_tx::Roe<void> verifyTip(const Client::SignedTip& tip) const;

  const BeaconCertificate& beacon() const { return authority_.beacon; }
  const ChainAuthority& authority() const { return authority_; }
  const Client::Wallet& admin() const { return admin_; }
  /**
   * The config in force at the last epoch the trail entered (`T_CONFIG` applies at the next epoch
   * boundary): genesis's, or the latest update whose epoch has come.
   */
  const BlockChainConfig& config() const { return config_; }
  /** An update accepted but not in force yet, with the epoch it applies from (one at a time). */
  const std::optional<PendingChainConfig>& pending() const { return pending_; }

private:
  chain_tx::Roe<void> verifyAdminSigned(const Ledger::Record& record) const;
  chain_tx::Roe<void> observeConfig(const Ledger::Record& record, uint64_t epoch);
  chain_tx::Roe<void> observeGenesisRenewal(const Ledger::Record& record);
  chain_tx::Roe<void> observeCertificate(const Ledger::Record& record, uint64_t blockId, uint64_t epoch);
  chain_tx::Roe<void> observeRecovery(const Ledger::Record& record, uint64_t blockId, uint64_t epoch);

  std::string networkId_;
  ChainAuthority authority_;
  Client::Wallet admin_;
  BlockChainConfig config_;
  std::optional<PendingChainConfig> pending_;
  std::optional<BeaconCertificate> seen_;
  /** The lowest tip of seen_'s generation taken (B038). */
  std::optional<Client::SignedTip> generationTip_;
  /** Block of the last certificate followed: a block holds at most one. */
  std::optional<uint64_t> lastCertificateBlock_;
  std::optional<Client::Equivocation> equivocation_;
  Crypto crypto_;
  mutable logging::Logger logger_;
};

} // namespace pp::ledger

#endif // PP_LEDGER_AUTHORITY_TRAIL_H
