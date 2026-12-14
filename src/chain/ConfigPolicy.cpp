#include "ledger/chain/ConfigPolicy.h"
#include "ledger/chain/ErrorCodes.h"

#include "ledger/ledger/AccountIds.h"

#include <algorithm>
#include <limits>
#include <string>
#include <utility>

namespace pp::ledger::chain_tx {

Roe<void> validateLivenessSettings(const BlockChainConfig& config) {
  if (config.heartbeatSlots > config.slotsPerEpoch) {
    return TxError(chain_err::E_TX_VALIDATION, "heartbeatSlots (" + std::to_string(config.heartbeatSlots) +
                                                   ") cannot exceed slotsPerEpoch (" +
                                                   std::to_string(config.slotsPerEpoch) + ")");
  }
  if (config.minerDueAfterSlots > 0) {
    const uint64_t minSlots =
        config.slotDuration > 0 ? (kMinMinerDueSeconds + config.slotDuration - 1) / config.slotDuration : 0;
    if (config.minerDueAfterSlots < minSlots) {
      return TxError(chain_err::E_TX_VALIDATION,
                     "minerDueAfterSlots must be 0 or at least " + std::to_string(minSlots) +
                         " (12 hours of slots): " + std::to_string(config.minerDueAfterSlots));
    }
  }
  return {};
}

Roe<void> validateFinality(const BlockChainConfig& config) {
  if (config.finalitySeconds < kMinFinalitySeconds || config.finalitySeconds > kMaxFinalitySeconds) {
    return TxError(chain_err::E_TX_VALIDATION,
                   "finalitySeconds must be between " + std::to_string(kMinFinalitySeconds) + " and " +
                       std::to_string(kMaxFinalitySeconds) + ": " + std::to_string(config.finalitySeconds));
  }
  return {};
}

Roe<void> validateBlockLimits(const BlockChainConfig& config) {
  if (config.maxBlockBytes == 0 || config.maxBlockBytes > kMaxBlockBytesCeiling) {
    return TxError(chain_err::E_TX_VALIDATION, "maxBlockBytes must be between 1 and " +
                                                   std::to_string(kMaxBlockBytesCeiling) + ": " +
                                                   std::to_string(config.maxBlockBytes));
  }
  if (config.maxCustomMetaSize + kRecordOverheadBytes + kBlockOverheadBytes > config.maxBlockBytes) {
    return TxError(chain_err::E_TX_VALIDATION, "maxBlockBytes (" + std::to_string(config.maxBlockBytes) +
                                                   ") must hold the largest record: " + "maxCustomMetaSize (" +
                                                   std::to_string(config.maxCustomMetaSize) + ") + " +
                                                   std::to_string(kRecordOverheadBytes + kBlockOverheadBytes) +
                                                   " bytes of keys, signatures and header");
  }
  return {};
}

Roe<void> validatePrograms(const ProgramsConfig& programs) {
  auto invalid = [](const std::string& why) { return TxError(chain_err::E_TX_VALIDATION, "Programs: " + why); };
  auto ascending = [](const std::vector<uint64_t>& ids) {
    return std::adjacent_find(ids.begin(), ids.end(), std::greater_equal<>()) == ids.end();
  };
  if (!ascending(programs.enabled) || !ascending(programs.closed)) {
    return invalid("program ids are listed ascending, each once");
  }
  for (uint64_t id : programs.enabled) {
    if (!AccountIds::isBuiltInProgram(id)) {
      return invalid(std::to_string(id) + " is not a built-in program id");
    }
  }
  for (uint64_t id : programs.closed) {
    if (!programs.isEnabled(id)) {
      return invalid("program " + std::to_string(id) + " is closed but not on");
    }
  }
  if (programs.maxCallDepth < 1 || programs.maxCallDepth > kMaxProgramCallDepth) {
    return invalid("maxCallDepth must be between 1 and " + std::to_string(kMaxProgramCallDepth));
  }
  if (programs.maxPledges > kMaxProgramPledges) {
    return invalid("maxPledges must be at most " + std::to_string(kMaxProgramPledges));
  }
  if (programs.seriesMaxKept < 1 || programs.seriesMaxKept > kMaxSeriesKept) {
    return invalid("seriesMaxKept must be between 1 and " + std::to_string(kMaxSeriesKept));
  }
  if (programs.graceMinSeconds > programs.graceMaxSeconds || programs.graceMaxSeconds > kMaxGraceSeconds) {
    return invalid("the grace's least must be at most its most, and its most at most " +
                   std::to_string(kMaxGraceSeconds) + " s");
  }
  if (programs.lateFeeMin > kLateFeeParts) {
    return invalid("lateFeeMin must be at most " + std::to_string(kLateFeeParts) + " (all of `held` a day)");
  }
  const uint64_t shard = programs.distributionShardLeaves;
  if (shard < 1 || shard > kMaxShardLeaves || (shard & (shard - 1)) != 0) {
    return invalid("distributionShardLeaves must be a power of two from 1 to " + std::to_string(kMaxShardLeaves));
  }
  if (programs.distributionMinRentPeriods < 1 || programs.distributionMinRentPeriods > kMaxDistributionRentPeriods) {
    return invalid("distributionMinRentPeriods must be between 1 and " + std::to_string(kMaxDistributionRentPeriods));
  }
  if (programs.challengeMinDeposit < 1 ||
      programs.challengeMinDeposit > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
    return invalid("challengeMinDeposit must be at least 1 and within int64_t");
  }
  if (programs.answerWindowSeconds < kMinAnswerWindowSeconds ||
      programs.answerWindowSeconds > kMaxAnswerWindowSeconds) {
    return invalid("answerWindowSeconds must be between " + std::to_string(kMinAnswerWindowSeconds) + " and " +
                   std::to_string(kMaxAnswerWindowSeconds));
  }
  if (programs.releaseDelayMinSeconds > kMaxReleaseDelaySeconds) {
    return invalid("releaseDelayMinSeconds must be at most " + std::to_string(kMaxReleaseDelaySeconds));
  }
  for (size_t i = 0; i < programs.costs.size(); ++i) {
    const ProgramMethodCost& entry = programs.costs[i];
    if (!programs.isEnabled(entry.program)) {
      return invalid("a cost names program " + std::to_string(entry.program) + ", which is not on");
    }
    if (entry.cost > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
      return invalid("a cost is out of range");
    }
    if (i > 0) {
      const ProgramMethodCost& before = programs.costs[i - 1];
      if (std::pair(before.program, before.method) >= std::pair(entry.program, entry.method)) {
        return invalid("costs are listed by program then method, each once");
      }
    }
  }
  return {};
}

Roe<void> validateProgramsChange(const ProgramsConfig& next, const ProgramsConfig& current) {
  for (uint64_t id : current.enabled) {
    if (!next.isEnabled(id)) {
      return TxError(chain_err::E_TX_VALIDATION, "Program " + std::to_string(id) + " is on and stays on");
    }
  }
  for (uint64_t id : current.closed) {
    if (!next.isClosed(id)) {
      return TxError(chain_err::E_TX_VALIDATION,
                     "Program " + std::to_string(id) + " is closed to new accounts and stays closed");
    }
  }
  return {};
}

} // namespace pp::ledger::chain_tx
