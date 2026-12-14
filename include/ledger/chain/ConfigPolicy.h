#ifndef PP_LEDGER_CONFIG_POLICY_H
#define PP_LEDGER_CONFIG_POLICY_H

#include "ledger/chain/TxError.h"
#include "ledger/chain/Types.h"

#include <cstdint>

namespace pp::ledger::chain_tx {

/** Shortest miner due period (`minerDueAfterSlots × slotDuration`), in seconds: 12 hours. */
inline constexpr uint64_t kMinMinerDueSeconds = 12 * 3600;

/**
 * Liveness settings a chain config may hold, at genesis init and in every T_CONFIG
 * (WIRE_SCHEMA.md § Config updates):
 *  - `heartbeatSlots` ≤ `slotsPerEpoch` (0 = no heartbeats), so an idle chain still gets a
 *    block every epoch;
 *  - `minerDueAfterSlots` 0 (never due) or at least `kMinMinerDueSeconds` of slots, so miners
 *    are not due — owing an empty block — in nearly every slot they lead.
 */
Roe<void> validateLivenessSettings(const BlockChainConfig& config);

/** The most `maxBlockBytes` may be: what the ledger RPC carries in one message (B034). */
inline constexpr uint64_t kMaxBlockBytesCeiling = 4 * 1024 * 1024;
/** Room a record takes beyond its meta: the most keys and signatures an account may have, fields. */
inline constexpr uint64_t kRecordOverheadBytes = 256 * 1024;
/** Room a block takes beyond its records: header, committee. */
inline constexpr uint64_t kBlockOverheadBytes = 64 * 1024;

/**
 * Block size settings, at genesis init and in every T_CONFIG (B034): `maxBlockBytes` set, at most
 * `kMaxBlockBytesCeiling`, and room for the largest record (`maxCustomMetaSize` plus
 * `kRecordOverheadBytes`) in a block (plus `kBlockOverheadBytes`).
 */
Roe<void> validateBlockLimits(const BlockChainConfig& config);

/** The finality bound's range (projects/finality FN001): an hour to 30 days. */
inline constexpr uint64_t kMinFinalitySeconds = 3600;
inline constexpr uint64_t kMaxFinalitySeconds = 30ULL * 24 * 3600;

/**
 * The finality bound, at genesis init and in every T_CONFIG: from `kMinFinalitySeconds` — a change
 * cannot take the network's way back from a takeover — to `kMaxFinalitySeconds`, so "final" means
 * something.
 */
Roe<void> validateFinality(const BlockChainConfig& config);

/** The deepest a network may let calls chain, and the most pledges it may let one account take. */
inline constexpr uint32_t kMaxProgramCallDepth = 16;
inline constexpr uint32_t kMaxProgramPledges = 1024;
/** A series' ring is a storage value: 1024 commitments are about 66 KB. */
inline constexpr uint32_t kMaxSeriesKept = 1024;
/** A series' grace: a year at most, so a bond is never held up longer. */
inline constexpr uint64_t kMaxGraceSeconds = 365ULL * 24 * 3600;
/** A late fee's parts: 10 000 are all of `held`. */
inline constexpr uint32_t kLateFeeParts = 10'000;
/** A distribution's bitmap is one bit a leaf: 2^23 leaves are 1 MiB. */
inline constexpr uint64_t kMaxShardLeaves = uint64_t{1} << 23;
/** Rent periods a bond may be held to give a distribution, at least. */
inline constexpr uint32_t kMaxDistributionRentPeriods = 100;
/** A challenge's answer window: an hour to 30 days. */
inline constexpr uint64_t kMinAnswerWindowSeconds = 3600;
inline constexpr uint64_t kMaxAnswerWindowSeconds = 30ULL * 24 * 3600;
/** A bond's least release delay: a year at most. */
inline constexpr uint64_t kMaxReleaseDelaySeconds = 365ULL * 24 * 3600;

/**
 * Program settings, at genesis init and in every T_CONFIG (projects/programs): `enabled` ascending
 * without repeats, every id a built-in program's (`AccountIds::isBuiltInProgram`); `closed` likewise
 * and within `enabled`; the call depth from 1 to `kMaxProgramCallDepth`, the pledges up to
 * `kMaxProgramPledges`; `costs` ascending by program then method, each for a program that is on.
 */
Roe<void> validatePrograms(const ProgramsConfig& programs);

/**
 * A T_CONFIG's program settings against those in force: a program switched on stays on, and one
 * closed to new accounts stays closed (its accounts' terms were written against it).
 */
Roe<void> validateProgramsChange(const ProgramsConfig& next, const ProgramsConfig& current);

} // namespace pp::ledger::chain_tx

#endif
