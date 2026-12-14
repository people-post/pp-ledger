#ifndef PP_LEDGER_PROGRAM_STATEMENT_H
#define PP_LEDGER_PROGRAM_STATEMENT_H

#include "common/ExtArea.h"
#include "common/ResultOrError.hpp"

#include <cstdint>
#include <string>
#include <string_view>

namespace pp::ledger::program {

/**
 * A signed statement (projects/programs PG009; bytes in docs/contracts/WIRE_SCHEMA.md § Programs:
 * shared formats): "statement `sequence` of `domain` is `contentHash`", signed by one key. Two
 * statements by one key with one domain and sequence and different `contentHash` are equivocation,
 * whatever they mean.
 */
struct Statement {
  constexpr static uint8_t VERSION = 1;
  /** The signed shape's domain, before `00 ‖ version`. */
  constexpr static std::string_view SIGNED_DOMAIN = "pp-ledger:statement";
  constexpr static size_t MAX_DOMAIN_BYTES = 128;
  /** The signature's algorithm id (pp-cpp-crypto's registry): ML-DSA-65. */
  constexpr static uint8_t ALG_ML_DSA_65 = 1;

  /** The service's name for what it states, as UTF-8 bytes: 1 to 128 of them. */
  std::string domain;
  uint64_t sequence{0};
  /** 32 bytes: what the statement says, hashed by the service. */
  std::string contentHash;
  pp::ExtArea ext;
  /** `u8 alg ‖ signature`. */
  std::string signature;

  /** What the key signs. */
  std::string signedBytes() const;
  /** The statement as carried: its version, fields, ext area and signature. */
  std::string encode() const;
  /** Exactly these bytes, or why not. A statement of another version is refused ("update needed"). */
  static ResultOrError<Statement, RoeErrorBase> decode(std::string_view bytes);

  /** Signs with an ML-DSA-65 secret key: sets `signature`. */
  ResultOrError<void, RoeErrorBase> sign(const std::string& secretKey);
  /**
   * The signature is `publicKey`'s (raw ML-DSA-65 key) over these fields, and the ext area holds no
   * critical entry this version doesn't know. An unknown algorithm or critical entry is "update
   * needed", not a forgery.
   */
  ResultOrError<void, RoeErrorBase> verify(const std::string& publicKey) const;

  /** The fields' shape alone: domain size, hash size. */
  ResultOrError<void, RoeErrorBase> checkShape() const;
};

} // namespace pp::ledger::program

#endif
