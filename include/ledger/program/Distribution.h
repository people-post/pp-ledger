#ifndef PP_LEDGER_PROGRAM_DISTRIBUTION_H
#define PP_LEDGER_PROGRAM_DISTRIBUTION_H

#include "ledger/program/Program.h"
#include "ledger/program/Tree.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

/**
 * The distribution (projects/programs § 9.5): a pot paid out pro rata against a tree's root, each
 * claimable leaf once. Bytes in docs/contracts/WIRE_SCHEMA.md § Programs: the distribution.
 */
namespace pp::ledger::program::distribution {

constexpr uint16_t M_CLAIM = 1;

/** The distribution's network parameters (PG030). A member's initial value is a new network's default. */
struct Params {
  constexpr static uint8_t VERSION = 1;
  /** A bitmap is one bit a leaf: 2^23 leaves are 1 MiB. */
  constexpr static uint64_t MAX_SHARD_LEAVES = uint64_t{1} << 23;
  /**
   * The most levels a tree is split over. Whoever pays a pot out over a deeper tree (a bond's settlement)
   * carries every node at the shard level and makes a distribution of each, in one call: 2^10 nodes
   * are 40 KiB, and a tree of 2^30 leaves at the default shard (PG016, PG042).
   */
  constexpr static uint8_t MAX_SHARD_LEVELS = 10;

  /** The most leaves one distribution covers, a power of two: a deeper tree is split into shards. A 128 KiB bitmap (PG016). */
  uint64_t shardLeaves{uint64_t{1} << 20};

  /** The depth of a tree of `shardLeaves` leaves. */
  uint8_t shardDepth() const;
  /** The deepest tree a pot is paid out over: `MAX_SHARD_LEVELS` below a shard (PG042). */
  uint8_t maxTreeDepth() const;
  std::string encode() const;
  /** Exactly these bytes. */
  static Roe<Params> decode(std::string_view bytes);
  /** Within the bounds above. */
  Roe<void> check() const;
  /** A name and a value a line, as a person reads them. */
  Lines describe() const;
};

/** Set at creation, never changed. */
struct Terms {
  constexpr static uint8_t VERSION = 2;

  /**
   * The token every amount inside the instance is in (PG052): the native token (0) or an issued token's id. The
   * rules in force take the native token only (`tokenTaken`); an instance it links to names the same token.
   */
  uint64_t tokenId{0};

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
  /**
   * The leaf's kind: a claimable leaf, its claimant's; or a hold (PG034), its payer's, the claim
   * carrying the payee's Account ID and the expiry that rebuild its key.
   */
  uint8_t kind{Leaf::KIND_CLAIM};
  std::string payeeId;
  uint64_t expirySlot{0};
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
  std::optional<uint64_t> tokenOf(std::string_view terms) const override;
  Roe<void> call(Host& host, uint16_t method, std::string_view args) const override;
  std::string defaultParams() const override;
  Roe<void> checkParams(std::string_view params) const override;
  Lines describeParams(std::string_view params, const AmountText& amount) const override;
  std::string name() const override;
  Lines describeTerms(std::string_view terms, const AmountText& amount) const override;
  Lines describeCall(uint16_t method, std::string_view args, const AmountText& amount) const override;
  Lines describeState(const ProgramAccount& account, const AmountText& amount) const override;

private:
  Roe<void> claim(Host& host, std::string_view args) const;
};

} // namespace pp::ledger::program::distribution

#endif
