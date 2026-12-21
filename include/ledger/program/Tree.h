#ifndef PP_LEDGER_PROGRAM_TREE_H
#define PP_LEDGER_PROGRAM_TREE_H

#include "common/ResultOrError.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace pp::ledger::program {

class Reader;

/**
 * Leaves and the tree over them (projects/programs PG009, PG019; bytes in
 * docs/contracts/WIRE_SCHEMA.md § Programs: shared formats). One tree: every node carries the sum of
 * the amounts under it, so a path proves a leaf's amount and the root carries the total. A tree whose
 * leaves carry no amount sums to 0.
 */
struct Leaf {
  constexpr static size_t MAX_KEY_BYTES = 128;
  /** The kinds' first byte (PG019). 0x04–0x7F are the ledger's, kept; 0x00 is none. */
  constexpr static uint8_t KIND_STATEMENT = 0x01;
  constexpr static uint8_t KIND_CLAIM = 0x02;
  /** A hold (PG034): a payer's money set aside for a payee until an expiry. */
  constexpr static uint8_t KIND_HOLD = 0x03;
  /** 0x80–0xFF: a service's own leaves. */
  constexpr static uint8_t FIRST_SERVICE_KIND = 0x80;

  std::string key;
  /** 32 bytes. */
  std::string contentHash;
  /** At most 2^63 - 1; 0 for a kind that has none. */
  uint64_t amount{0};

  std::string hash() const;
  /** A key of a kind the ledger knows, of that kind's size; a hash of 32 bytes; an amount in range. */
  ResultOrError<void, RoeErrorBase> check() const;

  /** `0x01 ‖ H(tag ‖ LenUtf8 domain ‖ u64 sequence)`: where a statement goes in a tree. */
  static std::string statementKey(std::string_view domain, uint64_t sequence);
  /** `0x02 ‖ H(tag ‖ salt ‖ accountId)`, both 32 bytes: a leaf the account can claim. */
  static std::string claimKey(std::string_view salt, std::string_view accountId);
  /** `0x03 ‖ H(tag ‖ salt ‖ payerId ‖ payeeId ‖ u64 expirySlot)`: a hold (PG034). */
  static std::string holdKey(std::string_view salt, std::string_view payerId, std::string_view payeeId,
                             uint64_t expirySlot);
  /** A claimable leaf or a hold: lowered only by its owner (PG033). */
  bool owned() const;
  /**
   * The `contentHash` of a statement that names a leaf (PG020, PG033, PG040): "after this, leaf
   * `key` holds `amount`, lowered by `debited` in all, the last by the authorization `lastAuth`
   * (zeros for none)", `other` the service's 32 bytes.
   */
  static std::string leafStatementHash(std::string_view key, uint64_t amount, uint64_t debited,
                                       std::string_view lastAuth, std::string_view other);
};

/** A node: its hash and the sum under it. */
struct Node {
  std::string hash;
  uint64_t sum{0};

  bool operator==(const Node& other) const = default;
  /** The empty node, where a tree has no leaf. */
  static Node empty();
  /** The node over two, or an error when their sum passes 2^63 - 1. */
  static ResultOrError<Node, RoeErrorBase> join(const Node& left, const Node& right);
};

/** A leaf's way to the root: its place, and the node beside each node on the way up. */
struct Path {
  constexpr static size_t MAX_DEPTH = 63;

  uint64_t index{0};
  /** From the leaf's level up: as many as the tree is deep. */
  std::vector<Node> siblings;

  std::string encode() const;
  static ResultOrError<Path, RoeErrorBase> decode(std::string_view bytes);
  /** A path at `in`'s place, inside a longer record: its bytes are read and passed. */
  static ResultOrError<Path, RoeErrorBase> read(Reader& in);
  /**
   * The root this path reaches from `leaf`, or why it doesn't: a sum past range, an index past the
   * tree. A caller compares it with the root and depth it trusts.
   */
  ResultOrError<Node, RoeErrorBase> rootFrom(const Leaf& leaf) const;
};

/**
 * A tree over leaves sorted by key, strictly: `depth` is the least with 2^depth ≥ the number of
 * leaves, the leaves fill from the left and empty nodes the rest. No leaves: depth 0, the empty node.
 */
class Tree {
public:
  static ResultOrError<Tree, RoeErrorBase> build(std::vector<Leaf> leaves);

  const Node& root() const { return levels_.back().front(); }
  uint8_t depth() const { return static_cast<uint8_t>(levels_.size() - 1); }
  const std::vector<Leaf>& leaves() const { return leaves_; }
  /** The path of leaf `index`. */
  Path path(uint64_t index) const;
  /** The nodes `level` up from the leaves (0: the leaves), empty ones included. */
  const std::vector<Node>& level(size_t level) const { return levels_.at(level); }

private:
  std::vector<Leaf> leaves_;
  /** Leaves first, root last. */
  std::vector<std::vector<Node>> levels_;
};

} // namespace pp::ledger::program

#endif
