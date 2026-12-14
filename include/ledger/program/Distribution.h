#ifndef PP_LEDGER_PROGRAM_DISTRIBUTION_H
#define PP_LEDGER_PROGRAM_DISTRIBUTION_H

#include "ledger/program/Program.h"
#include "ledger/program/Tree.h"

#include <cstdint>
#include <string>
#include <string_view>

/**
 * The distribution (projects/programs § 9.5): a pot paid out pro rata against a tree's root, each
 * claimable leaf once. Bytes in docs/contracts/WIRE_SCHEMA.md § Programs: the distribution.
 */
namespace pp::ledger::program::distribution {

constexpr uint16_t M_CLAIM = 1;

/** Set at creation, never changed. */
struct Terms {
  constexpr static uint8_t VERSION = 1;

  /** 32 bytes: the tree (or the subtree, for a shard) it pays against. */
  std::string root;
  /** The tree's sum: what all its leaves' amounts add to. */
  uint64_t total{0};
  uint8_t depth{0};
  /** What it pays out in all: its `held` when made. */
  uint64_t pot{0};

  std::string encode() const;
  static ResultOrError<Terms, RoeErrorBase> decode(std::string_view bytes);
  /** The capacity its bitmap takes: one bit a leaf. */
  uint64_t capacityNeeded() const;
};

/** A leaf's share: `pot × amount / total`, rounded down. */
uint64_t shareOf(const Terms& terms, uint64_t amount);

/** How a claim proves the leaf is the claimant's. */
enum class ClaimForm : uint8_t {
  /** One of the signer's keys, which signed the transaction: paid to the signer's account. */
  Account = 1,
  /** The key itself and its signature: paid to the destination it names. */
  Key = 2,
};

struct Claim {
  constexpr static uint8_t VERSION = 1;

  ClaimForm form{ClaimForm::Account};
  /** 32 bytes, the claimant's own: the leaf's key is `0x02 ‖ H(tag ‖ salt ‖ accountId)`. */
  std::string salt;
  /** The leaf's content hash and amount. */
  std::string contentHash;
  uint64_t amount{0};
  Path path;
  /** `Account`: which of the signer's keys. */
  uint32_t keyIndex{0};
  /** `Key`: the raw public key, the account paid, and the key's signature over `signedBytes`. */
  std::string publicKey;
  uint64_t destination{0};
  std::string signature;

  std::string encode() const;
  static ResultOrError<Claim, RoeErrorBase> decode(std::string_view bytes);
  /** What the key signs for a `Key` claim: the network, the distribution, the leaf and the destination. */
  static std::string signedBytes(std::string_view networkId, uint64_t distribution, uint64_t index,
                                 uint64_t destination);
};

class Program final : public program::Program {
public:
  Roe<void> checkCreate(const Creation& creation) const override;
  Roe<void> call(Host& host, uint16_t method, std::string_view args) const override;

private:
  Roe<void> claim(Host& host, std::string_view args) const;
};

} // namespace pp::ledger::program::distribution

#endif
