#include "ledger/chain/AuthorityTrail.h"
#include "ledger/chain/AccountPolicy.h"
#include "chain/BlockValidation.h"
#include "chain/BeaconCertTxHandler.h"
#include "chain/RecoveryTxHandler.h"
#include "ledger/chain/ErrorCodes.h"
#include "ledger/chain/TxSignatures.h"
#include "ledger/common/BinaryPack.hpp"

namespace pp::ledger {

AuthorityTrail::AuthorityTrail(ChainAuthority authority, Client::Wallet admin, BlockChainConfig config,
                               std::optional<PendingChainConfig> pending)
    : networkId_(config.networkId),
      authority_(std::move(authority)),
      admin_(std::move(admin)),
      config_(std::move(config)),
      pending_(std::move(pending)),
      logger_(logging::getLogger("AuthorityTrail")) {}

chain_tx::Roe<AuthorityTrail> AuthorityTrail::fromGenesis(const Ledger::Block& genesis) {
  if (genesis.index != 0 || genesis.records.empty() || genesis.records[0].type != Ledger::T_GENESIS) {
    return chain_tx::TxError(chain_err::E_BLOCK_GENESIS, "Not a genesis block");
  }
  auto tx = utl::binaryUnpack<Ledger::TxGenesis>(genesis.records[0].data);
  GenesisAccountMeta gm;
  if (!tx || !gm.ltsFromString(tx.value().meta)) {
    return chain_tx::TxError(chain_err::E_BLOCK_GENESIS, "Unreadable genesis meta");
  }
  return AuthorityTrail(gm.authority, gm.genesis.wallet, gm.config, std::nullopt);
}

chain_tx::Roe<AuthorityTrail> AuthorityTrail::fromStartingBlock(const Ledger::Block& block) {
  if (block.index == 0) {
    return fromGenesis(block);
  }
  if (block.records.empty() || !chain_block::isGenesisRenewal(block.records.front())) {
    return chain_tx::TxError(
        chain_err::E_BLOCK_VALIDATION,
        "Block " + std::to_string(block.index) + " is not a checkpoint: it does not open with the genesis renewal");
  }
  auto tx = utl::binaryUnpack<Ledger::TxRenewal>(block.records.front().data);
  GenesisAccountMeta gm;
  if (!tx || !gm.ltsFromString(tx.value().meta)) {
    return chain_tx::TxError(chain_err::E_TX_VALIDATION, "Unreadable genesis renewal");
  }
  return AuthorityTrail(gm.authority, gm.genesis.wallet, gm.config,
                        gm.hasPending ? std::optional<PendingChainConfig>(gm.pending) : std::nullopt);
}

bool AuthorityTrail::changesAuthority(const Ledger::Record& record) {
  return record.type == Ledger::T_CONFIG || record.type == Ledger::T_BEACON_CERT || record.type == Ledger::T_RECOVERY;
}

void AuthorityTrail::enterEpoch(uint64_t epoch) {
  chain_tx::advanceAuthorityToEpoch(authority_, admin_, epoch);
  if (pending_.has_value() && epoch >= pending_->activationEpoch) {
    config_ = std::move(pending_->config);
    pending_.reset();
  }
}

chain_tx::Roe<void> AuthorityTrail::observe(const Ledger::Block& block) {
  enterEpoch(block.epoch);
  for (const auto& record : block.records) {
    if (auto observed = observeRecord(record, block.index, block.epoch); !observed) {
      return observed;
    }
    // A certificate with a cutover commits right after the block it vouches for (bp2).
    // (observeRecord read the certificate already.)
    if (record.type != Ledger::T_BEACON_CERT) {
      continue;
    }
    auto tx = utl::binaryUnpack<Ledger::TxBeaconCert>(record.data);
    if (!tx) {
      continue;
    }
    if (auto cert = BeaconCertTxHandler::decodeCertificate(tx.value()); cert) {
      if (auto same = chain_tx::validateCutoverBlock(cert.value(), block.previousHash); !same) {
        return chain_tx::TxError(same.error().code,
                                 "Block " + std::to_string(block.index) + ": " + same.error().message);
      }
    }
  }
  return {};
}

chain_tx::Roe<void> AuthorityTrail::observeRecord(const Ledger::Record& record, uint64_t blockId, uint64_t epoch) {
  chain_tx::Roe<void> observed;
  if (record.type == Ledger::T_CONFIG) {
    observed = observeConfig(record, epoch);
  } else if (record.type == Ledger::T_BEACON_CERT) {
    observed = observeCertificate(record, blockId, epoch);
  } else if (record.type == Ledger::T_RECOVERY) {
    observed = observeRecovery(record, blockId, epoch);
  } else if (chain_block::isGenesisRenewal(record)) {
    observed = observeGenesisRenewal(record);
  }
  if (!observed) {
    return chain_tx::TxError(observed.error().code,
                             "Block " + std::to_string(blockId) + ": " + observed.error().message);
  }
  return {};
}

chain_tx::Roe<AuthorityTrail> AuthorityTrail::replayProof(const Ledger::Block& genesis,
                                                          const Client::AuthorityProof& proof, uint64_t upToBlockId,
                                                          uint64_t upToEpoch) {
  auto trail = fromGenesis(genesis);
  if (!trail) {
    return trail.error();
  }
  uint64_t lastBlockId = 0;
  uint64_t lastEpoch = 0;
  for (const auto& step : proof.steps) {
    if (step.blockId == 0 || step.blockId < lastBlockId || step.blockId > upToBlockId || step.epoch < lastEpoch ||
        step.epoch > upToEpoch) {
      return chain_tx::TxError(chain_err::E_TX_VALIDATION,
                               "Authority proof step at block " + std::to_string(step.blockId) +
                                   " is out of order or beyond block " + std::to_string(upToBlockId));
    }
    if (!changesAuthority(step.record)) {
      return chain_tx::TxError(chain_err::E_TX_VALIDATION, "Authority proof carries an unrelated record");
    }
    // A recovery applies at the first block of its epoch, before any record there.
    trail.value().enterEpoch(step.epoch);
    if (auto observed = trail.value().observeRecord(step.record, step.blockId, step.epoch); !observed) {
      return observed.error();
    }
    lastBlockId = step.blockId;
    lastEpoch = step.epoch;
  }
  trail.value().enterEpoch(upToEpoch);
  return trail.value();
}

chain_tx::Roe<void> AuthorityTrail::agrees(const ChainAuthority& authority, const Client::Wallet& admin) const {
  if (authority != authority_) {
    return chain_tx::TxError(chain_err::E_TX_VALIDATION, "Its beacon authority is not the one the proof reaches");
  }
  if (admin.publicKeys != admin_.publicKeys || admin.minSignatures != admin_.minSignatures ||
      admin.keyType != admin_.keyType) {
    return chain_tx::TxError(chain_err::E_TX_VALIDATION, "Its admin set is not the one the proof reaches");
  }
  return {};
}

chain_tx::Roe<void> AuthorityTrail::verifyAdminSigned(const Ledger::Record& record) const {
  AccountBuffer::Account admin;
  admin.id = AccountBuffer::ID_GENESIS;
  admin.wallet = admin_;
  return chain_tx::verifySignaturesAgainstAccount(record.signingMessage(networkId_), record.signatures, admin, crypto_,
                                                  logger_);
}

chain_tx::Roe<void> AuthorityTrail::observeConfig(const Ledger::Record& record, uint64_t epoch) {
  // A config update replaces the admin set at once and its config from the next epoch; only the
  // admin set in force may sign it, and only while no other update is pending.
  auto tx = utl::binaryUnpack<Ledger::TxConfig>(record.data);
  GenesisAccountMeta gm;
  if (!tx || !gm.ltsFromString(tx.value().meta)) {
    return chain_tx::TxError(chain_err::E_TX_VALIDATION, "Unreadable config update");
  }
  if (gm.config.networkId != networkId_) {
    return chain_tx::TxError(chain_err::E_TX_VALIDATION, "The network id is fixed at genesis"); // B040
  }
  if (pending_.has_value() && epoch < pending_->activationEpoch) {
    return chain_tx::TxError(chain_err::E_TX_VALIDATION, "A config update is already pending (applies from epoch " +
                                                             std::to_string(pending_->activationEpoch) + ")");
  }
  if (auto frozen = chain_tx::requireAdminSetNotFrozen(authority_, "Config update", epoch); !frozen) {
    return frozen;
  }
  if (auto signed_ = verifyAdminSigned(record); !signed_) {
    return chain_tx::TxError(chain_err::E_TX_SIGNATURE,
                             "Config update not signed by the admin set: " + signed_.error().message);
  }
  admin_ = gm.genesis.wallet;
  pending_ = PendingChainConfig{epoch + 1, std::move(gm.config)};
  return {};
}

chain_tx::Roe<void> AuthorityTrail::observeGenesisRenewal(const Ledger::Record& record) {
  // A renewal re-records the genesis meta in force: it changes nothing, so it must agree.
  auto tx = utl::binaryUnpack<Ledger::TxRenewal>(record.data);
  GenesisAccountMeta gm;
  if (!tx || !gm.ltsFromString(tx.value().meta)) {
    return chain_tx::TxError(chain_err::E_TX_VALIDATION, "Unreadable genesis renewal");
  }
  if (auto same = agrees(gm.authority, gm.genesis.wallet); !same) {
    return chain_tx::TxError(
        chain_err::E_TX_VALIDATION,
        "Genesis renewal disagrees with the authority and admin set followed: " + same.error().message);
  }
  GenesisAccountMeta followed;
  followed.config = config_;
  followed.hasPending = pending_.has_value();
  followed.pending = pending_.value_or(PendingChainConfig{});
  if (!gm.sameConfigState(followed)) {
    return chain_tx::TxError(chain_err::E_TX_VALIDATION, "Genesis renewal disagrees with the config followed");
  }
  return {};
}

chain_tx::Roe<void> AuthorityTrail::observeCertificate(const Ledger::Record& record, uint64_t blockId, uint64_t epoch) {
  if (auto frozen = chain_tx::requireAdminSetNotFrozen(authority_, "Beacon certificate", epoch); !frozen) {
    return frozen;
  }
  auto tx = utl::binaryUnpack<Ledger::TxBeaconCert>(record.data);
  if (!tx) {
    return chain_tx::TxError(chain_err::E_TX_VALIDATION, "Unreadable beacon certificate");
  }
  auto cert = BeaconCertTxHandler::decodeCertificate(tx.value());
  if (!cert) {
    return cert.error();
  }
  if (lastCertificateBlock_ == blockId) {
    return chain_tx::TxError(chain_err::E_TX_VALIDATION, "A block holds at most one beacon certificate");
  }
  if (auto signed_ = verifyAdminSigned(record); !signed_) {
    return chain_tx::TxError(chain_err::E_TX_SIGNATURE,
                             "Beacon certificate not signed by the admin set: " + signed_.error().message);
  }
  if (auto valid = chain_tx::validateNextBeaconCertificate(cert.value(), authority_, admin_, networkId_, blockId);
      !valid) {
    return valid.error();
  }
  lastCertificateBlock_.emplace(blockId);
  authority_.beacon = chain_tx::certificateInForce(cert.value(), blockId);
  return {};
}

bool AuthorityTrail::replaces(const BeaconCertificate& held, const BeaconCertificate& offered) {
  return offered.generation == held.generation && held.cutoverHeight == UINT64_MAX &&
         offered.cutoverHeight != UINT64_MAX;
}

chain_tx::Roe<BeaconCertificate> AuthorityTrail::acceptOutOfBand(const Ledger::Record& record) {
  if (record.type != Ledger::T_BEACON_CERT) {
    return chain_tx::TxError(chain_err::E_TX_VALIDATION, "Not a beacon certificate record");
  }
  auto tx = utl::binaryUnpack<Ledger::TxBeaconCert>(record.data);
  if (!tx) {
    return chain_tx::TxError(chain_err::E_TX_VALIDATION, "Unreadable beacon certificate");
  }
  auto cert = BeaconCertTxHandler::decodeCertificate(tx.value());
  if (!cert) {
    return cert.error();
  }
  // As a node checks one (Chain::verifyBeaconCertificateRecord): none while a recovery is pending.
  if (auto frozen = chain_tx::requireAdminSetNotFrozen(authority_, "Beacon certificate"); !frozen) {
    return frozen.error();
  }
  if (auto signed_ = verifyAdminSigned(record); !signed_) {
    return chain_tx::TxError(chain_err::E_TX_SIGNATURE,
                             "Beacon certificate not signed by the admin set: " + signed_.error().message);
  }
  if (auto valid = chain_tx::validateNextBeaconCertificate(cert.value(), authority_, admin_, networkId_, std::nullopt);
      !valid) {
    return valid.error();
  }
  if (!seen_ || cert.value().generation > seen_->generation || replaces(*seen_, cert.value())) {
    setSeenCertificate(cert.value());
  }
  return cert;
}

void AuthorityTrail::setSeenCertificate(std::optional<BeaconCertificate> seen) {
  const bool same = seen && seen_ && seen->ltsToString() == seen_->ltsToString();
  if (!same) {
    generationTip_.reset(); // a tip of the held generation goes with its certificate
  }
  seen_ = std::move(seen);
}

chain_tx::Roe<bool> AuthorityTrail::acceptGenerationTip(const Client::SignedTip& tip) {
  if (!seen_ || seen_->generation <= authority_.beacon.generation) {
    return chain_tx::TxError(chain_err::E_TX_VALIDATION, "No beacon certificate held above the generation in force");
  }
  if (tip.networkId != networkId_) {
    return chain_tx::TxError(chain_err::E_TX_VALIDATION, "Signed tip is for network '" + tip.networkId + "'");
  }
  if (tip.generation != seen_->generation) {
    return chain_tx::TxError(chain_err::E_TX_VALIDATION, "Signed tip is from beacon generation " +
                                                             std::to_string(tip.generation) + ", not generation " +
                                                             std::to_string(seen_->generation) + " held");
  }
  if (!tip.verify(seen_->publicKey)) {
    return chain_tx::TxError(chain_err::E_TX_SIGNATURE, "Signed tip is not signed by the beacon of generation " +
                                                            std::to_string(seen_->generation) + " held");
  }
  if (generationTip_ && generationTip_->height <= tip.height) {
    return false;
  }
  generationTip_ = tip;
  return true;
}

chain_tx::Roe<void> AuthorityTrail::verifyTip(const Client::SignedTip& tip) const {
  const auto& beacon = authority_.beacon;
  if (tip.networkId != networkId_) {
    return chain_tx::TxError(chain_err::E_TX_VALIDATION, "Signed tip is for network '" + tip.networkId + "'");
  }
  if (tip.generation < beacon.generation) {
    return chain_tx::TxError(chain_err::E_TX_VALIDATION,
                             "Signed tip is from beacon generation " + std::to_string(tip.generation) +
                                 ", superseded by generation " + std::to_string(beacon.generation) +
                                 " (cutover at block " + std::to_string(beacon.cutoverHeight) + ")");
  }
  if (tip.generation > beacon.generation) {
    return chain_tx::TxError(chain_err::E_TX_VALIDATION, "Signed tip is from beacon generation " +
                                                             std::to_string(tip.generation) +
                                                             ", which no certificate here names (generation " +
                                                             std::to_string(beacon.generation) + " is in force)");
  }
  if (seen_ && tip.generation < seen_->generation && tip.height > seen_->cutoverHeight) {
    return chain_tx::TxError(
        chain_err::E_TX_VALIDATION,
        "Signed tip at block " + std::to_string(tip.height) + " is past block " + std::to_string(seen_->cutoverHeight) +
            ", the last one generation " + std::to_string(tip.generation) + " may sign: generation " +
            std::to_string(seen_->generation) + " is certified (seen out of band, not on chain here yet)");
  }
  if (generationTip_ && seen_ && tip.generation < seen_->generation && tip.height >= generationTip_->height) {
    return chain_tx::TxError(chain_err::E_TX_VALIDATION,
                             "Signed tip at block " + std::to_string(tip.height) + " is at or above block " +
                                 std::to_string(generationTip_->height) + ", which beacon generation " +
                                 std::to_string(seen_->generation) + " signed (its certificate held, not on chain " +
                                 "here yet): generation " + std::to_string(tip.generation) + " signs below it only");
  }
  if (equivocation_ && tip.generation == equivocation_->generation() && tip.height > equivocation_->height()) {
    return chain_tx::TxError(chain_err::E_TX_VALIDATION,
                             "Signed tip at block " + std::to_string(tip.height) + " is past block " +
                                 std::to_string(equivocation_->height()) + ", where beacon generation " +
                                 std::to_string(tip.generation) +
                                 " signed two blocks (equivocation): halted until a later generation is certified");
  }
  if (!tip.verify(beacon.publicKey)) {
    return chain_tx::TxError(chain_err::E_TX_SIGNATURE, "Signed tip is not signed by the beacon of generation " +
                                                            std::to_string(beacon.generation));
  }
  return {};
}

chain_tx::Roe<void> AuthorityTrail::observeRecovery(const Ledger::Record& record, uint64_t blockId, uint64_t epoch) {
  // Only the recovery set in force may announce; the admin set it replaces cannot (B004).
  auto tx = utl::binaryUnpack<Ledger::TxRecovery>(record.data);
  if (!tx) {
    return chain_tx::TxError(chain_err::E_TX_VALIDATION, "Unreadable recovery announcement");
  }
  auto announcement = RecoveryTxHandler::decodeAnnouncement(tx.value());
  if (!announcement) {
    return announcement.error();
  }
  if (auto signed_ = chain_tx::verifyRecoverySigned(record, authority_.recovery, networkId_, crypto_, logger_);
      !signed_) {
    return chain_tx::TxError(chain_err::E_TX_SIGNATURE,
                             "Recovery announcement not signed by the recovery set: " + signed_.error().message);
  }
  if (auto valid = chain_tx::validateRecoveryAnnouncement(announcement.value(), authority_, networkId_); !valid) {
    return valid;
  }
  authority_.hasPendingRecovery = true;
  authority_.pendingRecovery.announcement = announcement.value();
  authority_.pendingRecovery.announcedAt = blockId;
  authority_.pendingRecovery.applyEpoch = epoch + authority_.recovery.delayEpochs;
  return {};
}

} // namespace pp::ledger
