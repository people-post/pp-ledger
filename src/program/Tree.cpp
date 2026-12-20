#include "ledger/program/Tree.h"

#include "ledger/program/Bytes.h"

#include <algorithm>
#include <limits>

namespace pp::ledger::program {

namespace {

constexpr size_t kHashBytes = 32;

constexpr std::string_view kLeafTag = "pp-ledger/tree-leaf/v1";
constexpr std::string_view kNodeTag = "pp-ledger/tree-node/v1";
constexpr std::string_view kEmptyTag = "pp-ledger/tree-empty/v1";
constexpr std::string_view kStatementLeafTag = "pp-ledger/statement-leaf/v1";
constexpr std::string_view kClaimLeafTag = "pp-ledger/claim-leaf/v1";
constexpr std::string_view kHoldLeafTag = "pp-ledger/hold-leaf/v1";
constexpr std::string_view kLeafStatementTag = "pp-ledger/leaf-statement/v1";

RoeErrorBase refused(const std::string& why) {
  return RoeErrorBase(why);
}

} // namespace

std::string Leaf::hash() const {
  Writer out;
  out.lenBytes(key).raw(contentHash).u64(amount);
  return taggedHash(kLeafTag, out.bytes());
}

ResultOrError<void, RoeErrorBase> Leaf::check() const {
  if (key.empty() || key.size() > MAX_KEY_BYTES) {
    return refused("A leaf's key takes 1 to " + std::to_string(MAX_KEY_BYTES) + " bytes");
  }
  const auto kind = static_cast<uint8_t>(key[0]);
  const bool ledgers = kind == KIND_STATEMENT || kind == KIND_CLAIM || kind == KIND_HOLD;
  if (ledgers && key.size() != 1 + kHashBytes) {
    return refused("A statement's, a claimable leaf's or a hold's key takes 33 bytes");
  }
  if (!ledgers && kind < FIRST_SERVICE_KIND) {
    return refused("Leaf kind " + std::to_string(kind) + " is not one the ledger knows");
  }
  if (contentHash.size() != kHashBytes) {
    return refused("A leaf's content hash takes 32 bytes");
  }
  if (amount > kMaxAmount) {
    return refused("A leaf's amount is out of range");
  }
  return {};
}

std::string Leaf::statementKey(std::string_view domain, uint64_t sequence) {
  Writer out;
  out.lenUtf8(domain).u64(sequence);
  return std::string(1, static_cast<char>(KIND_STATEMENT)) + taggedHash(kStatementLeafTag, out.bytes());
}

std::string Leaf::claimKey(std::string_view salt, std::string_view accountId) {
  Writer out;
  out.raw(salt).raw(accountId);
  return std::string(1, static_cast<char>(KIND_CLAIM)) + taggedHash(kClaimLeafTag, out.bytes());
}

std::string Leaf::holdKey(std::string_view salt, std::string_view payerId, std::string_view payeeId,
                          uint64_t expirySlot) {
  Writer out;
  out.raw(salt).raw(payerId).raw(payeeId).u64(expirySlot);
  return std::string(1, static_cast<char>(KIND_HOLD)) + taggedHash(kHoldLeafTag, out.bytes());
}

bool Leaf::owned() const {
  return !key.empty() && (static_cast<uint8_t>(key[0]) == KIND_CLAIM || static_cast<uint8_t>(key[0]) == KIND_HOLD);
}

std::string Leaf::leafStatementHash(std::string_view key, uint64_t amount, uint64_t debited, std::string_view lastAuth,
                                    std::string_view other) {
  Writer out;
  out.lenBytes(key).u64(amount).u64(debited).raw(lastAuth).raw(other);
  return taggedHash(kLeafStatementTag, out.bytes());
}

Node Node::empty() {
  return Node{taggedHash(kEmptyTag, {}), 0};
}

ResultOrError<Node, RoeErrorBase> Node::join(const Node& left, const Node& right) {
  if (left.sum > kMaxAmount || right.sum > kMaxAmount - left.sum) {
    return refused("A tree's sum passes 2^63 - 1");
  }
  Writer out;
  out.raw(left.hash).u64(left.sum).raw(right.hash).u64(right.sum);
  return Node{taggedHash(kNodeTag, out.bytes()), left.sum + right.sum};
}

std::string Path::encode() const {
  Writer out;
  out.u64(index).u8(static_cast<uint8_t>(siblings.size()));
  for (const Node& node : siblings) {
    out.raw(node.hash).u64(node.sum);
  }
  return out.take();
}

ResultOrError<Path, RoeErrorBase> Path::read(Reader& in) {
  // A path's length is its byte 8 (the sibling count, after the u64 index).
  const std::string_view rest = in.rest();
  if (rest.size() < 9) {
    return RoeErrorBase("A path does not read");
  }
  const size_t bytes = 9 + size_t{static_cast<uint8_t>(rest[8])} * (32 + 8);
  auto path = decode(rest.substr(0, std::min(bytes, rest.size())));
  if (!path || !in.skip(bytes)) {
    return RoeErrorBase("A path does not read");
  }
  return path;
}

ResultOrError<Path, RoeErrorBase> Path::decode(std::string_view bytes) {
  Reader in(bytes);
  Path path;
  path.index = in.u64();
  const uint8_t count = in.u8();
  if (!in.ok() || count > MAX_DEPTH) {
    return refused("A path does not read");
  }
  for (uint8_t i = 0; i < count; ++i) {
    Node node;
    node.hash = in.raw(kHashBytes);
    node.sum = in.u64();
    path.siblings.push_back(std::move(node));
  }
  if (!in.done()) {
    return refused("A path does not read: cut short or bytes left over");
  }
  return path;
}

ResultOrError<Node, RoeErrorBase> Path::rootFrom(const Leaf& leaf) const {
  if (auto checked = leaf.check(); !checked) {
    return checked.error();
  }
  if (siblings.size() > MAX_DEPTH) {
    return refused("A path is deeper than any tree");
  }
  if (siblings.size() < 64 && (index >> siblings.size()) != 0) {
    return refused("A path's index is past its tree");
  }
  Node node{leaf.hash(), leaf.amount};
  for (size_t level = 0; level < siblings.size(); ++level) {
    const Node& beside = siblings[level];
    if (beside.hash.size() != kHashBytes) {
      return refused("A path's node takes a 32-byte hash");
    }
    auto up = ((index >> level) & 1) == 0 ? Node::join(node, beside) : Node::join(beside, node);
    if (!up) {
      return up.error();
    }
    node = std::move(up).value();
  }
  return node;
}

ResultOrError<Tree, RoeErrorBase> Tree::build(std::vector<Leaf> leaves) {
  for (size_t i = 0; i < leaves.size(); ++i) {
    if (auto checked = leaves[i].check(); !checked) {
      return checked.error();
    }
    if (i > 0 && !(leaves[i - 1].key < leaves[i].key)) {
      return refused("A tree's leaves go by key, each key once");
    }
  }
  size_t depth = 0;
  while ((uint64_t{1} << depth) < leaves.size()) {
    ++depth;
  }
  if (depth > Path::MAX_DEPTH) {
    return refused("A tree is too deep");
  }
  Tree tree;
  std::vector<Node> level;
  level.reserve(size_t{1} << depth);
  for (const Leaf& leaf : leaves) {
    level.push_back(Node{leaf.hash(), leaf.amount});
  }
  level.resize(size_t{1} << depth, Node::empty());
  tree.levels_.push_back(std::move(level));
  while (tree.levels_.back().size() > 1) {
    const std::vector<Node>& below = tree.levels_.back();
    std::vector<Node> above;
    above.reserve(below.size() / 2);
    for (size_t i = 0; i < below.size(); i += 2) {
      auto joined = Node::join(below[i], below[i + 1]);
      if (!joined) {
        return joined.error();
      }
      above.push_back(std::move(joined).value());
    }
    tree.levels_.push_back(std::move(above));
  }
  tree.leaves_ = std::move(leaves);
  return tree;
}

Path Tree::path(uint64_t index) const {
  Path path;
  path.index = index;
  for (size_t level = 0; level + 1 < levels_.size(); ++level) {
    path.siblings.push_back(levels_[level][(index >> level) ^ 1]);
  }
  return path;
}

} // namespace pp::ledger::program
