#include "ledger/program/Distribution.h"

#include "ledger/common/Utilities.h"
#include "ledger/program/BuiltIn.h"
#include "ledger/program/Bytes.h"

#include <algorithm>

namespace pp::ledger::program::distribution {

namespace {

constexpr size_t kHashBytes = 32;
constexpr std::string_view kClaimedKey = "claimed";
constexpr std::string_view kClaimSignedDomain = "pp-ledger:claim";
constexpr uint64_t kNative = AccountIds::ID_GENESIS;

Error refused(const std::string& why) {
  return Error(why);
}

uint8_t shardDepthOf(uint64_t shardLeaves) {
  uint8_t depth = 0;
  while ((uint64_t{1} << depth) < shardLeaves && depth < 63) {
    ++depth;
  }
  return depth;
}

} // namespace

std::string Terms::encode() const {
  Writer out;
  out.u8(VERSION).u64(tokenId).raw(root).u64(total).u8(depth).u64(pot);
  return out.take();
}

ResultOrError<Terms, RoeErrorBase> Terms::decode(std::string_view bytes) {
  Reader in(bytes);
  if (in.u8() != VERSION) {
    return RoeErrorBase("A distribution's terms are of another version: update needed");
  }
  Terms t;
  t.tokenId = in.u64();
  t.root = in.raw(kHashBytes);
  t.total = in.u64();
  t.depth = in.u8();
  t.pot = in.u64();
  if (!in.done()) {
    return RoeErrorBase("A distribution's terms do not read");
  }
  if (!isTokenId(t.tokenId)) {
    return RoeErrorBase("A distribution's terms name no token: " + std::to_string(t.tokenId));
  }
  if (t.total == 0 || t.total > kMaxAmount || t.pot > kMaxAmount || t.depth > Path::MAX_DEPTH) {
    return RoeErrorBase("A distribution's total, pot or depth is out of range");
  }
  return t;
}

uint64_t Terms::capacityNeeded() const {
  const uint64_t leaves = uint64_t{1} << depth;
  return ProgramAccount::kEntryOverhead + kClaimedKey.size() + (leaves + 7) / 8;
}

uint64_t shareOf(const Terms& terms, uint64_t amount) {
  // amount ≤ total, so the share is at most the pot and always fits.
  return mulDiv(terms.pot, amount, terms.total, false).value_or(0);
}

std::string Claim::encode() const {
  Writer out;
  out.u8(VERSION).u8(static_cast<uint8_t>(form)).raw(salt).u8(kind);
  if (kind == Leaf::KIND_HOLD) {
    out.raw(payeeId).u64(expirySlot);
  }
  out.raw(contentHash).u64(amount).raw(path.encode());
  if (form == ClaimForm::Account) {
    out.u32(keyIndex);
  } else {
    out.lenBytes(publicKey).u64(destination).lenBytes(signature);
  }
  return out.take();
}

ResultOrError<Claim, RoeErrorBase> Claim::decode(std::string_view bytes) {
  Reader in(bytes);
  if (in.u8() != VERSION) {
    return RoeErrorBase("A claim of another version: update needed");
  }
  Claim c;
  const uint8_t form = in.u8();
  c.salt = in.raw(kHashBytes);
  c.kind = in.u8();
  if (c.kind == Leaf::KIND_HOLD) {
    c.payeeId = in.raw(kHashBytes);
    c.expirySlot = in.u64();
  } else if (c.kind != Leaf::KIND_CLAIM) {
    return RoeErrorBase("A claim is of a claimable leaf or a hold");
  }
  c.contentHash = in.raw(kHashBytes);
  c.amount = in.u64();
  if (!in.ok()) {
    return RoeErrorBase("A claim does not read");
  }
  // The path is its own format: read it from what is left, then move past its bytes.
  const std::string_view rest = in.rest();
  if (rest.size() < 9) {
    return RoeErrorBase("A claim does not read");
  }
  const uint8_t count = static_cast<uint8_t>(rest[8]);
  const size_t pathBytes = 9 + size_t{count} * (kHashBytes + 8);
  auto path = Path::decode(rest.substr(0, std::min(pathBytes, rest.size())));
  if (!path || !in.skip(pathBytes)) {
    return RoeErrorBase("A claim's path does not read");
  }
  c.path = std::move(path).value();
  if (form == static_cast<uint8_t>(ClaimForm::Account)) {
    c.form = ClaimForm::Account;
    c.keyIndex = in.u32();
  } else if (form == static_cast<uint8_t>(ClaimForm::Key)) {
    c.form = ClaimForm::Key;
    c.publicKey = in.lenBytes(utl::kMlDsaPublicKeyBytes);
    c.destination = in.u64();
    c.signature = in.lenBytes(1 + 4096);
  } else {
    return RoeErrorBase("A claim of form " + std::to_string(form) + ": update needed");
  }
  if (!in.done()) {
    return RoeErrorBase("A claim does not read");
  }
  return c;
}

std::string Claim::signedBytes(std::string_view networkId, uint64_t distribution, uint64_t index,
                               uint64_t destination) {
  Writer out;
  out.raw(kClaimSignedDomain).u8(0).u8(VERSION).lenUtf8(networkId).u64(distribution).u64(index).u64(destination);
  return out.take();
}

Roe<void> Program::checkCreate(const Creation& creation) const {
  auto decoded = Terms::decode(creation.account.terms);
  if (!decoded) {
    return refused(decoded.error().message);
  }
  const Terms& t = decoded.value();
  if (t.encode() != creation.account.terms) {
    return refused("A distribution's terms do not read");
  }
  auto params = paramsOf<Params>(creation.network, BuiltIn::DISTRIBUTION);
  if (!params) {
    return params.error();
  }
  const uint8_t most = params.value().shardDepth();
  if (t.depth > most) {
    return refused("A distribution covers a tree of depth " + std::to_string(most) +
                   " at most on this network: a deeper one is split into shards");
  }
  if (creation.account.held != t.pot) {
    return refused("A distribution holds its pot: held " + std::to_string(creation.account.held) + ", pot " +
                   std::to_string(t.pot));
  }
  if (creation.account.capacity < t.capacityNeeded()) {
    return refused("A distribution needs a capacity of " + std::to_string(t.capacityNeeded()) + " bytes");
  }
  // One a program account makes (a bond's settlement, a vault's close) is in its maker's token (PG052).
  if (!creation.creatorIsSigner) {
    if (!creation.readAccount) {
      return refused("A distribution's creation reads its maker, and nothing reads accounts here");
    }
    auto maker = creation.readAccount(creation.creator);
    const program::Program* makerProgram =
        maker && maker.value().program ? Registry::builtIn().find(maker.value().program->program) : nullptr;
    const auto makerToken = makerProgram ? makerProgram->tokenOf(maker.value().program->terms) : std::nullopt;
    if (!makerToken || *makerToken != t.tokenId) {
      return refused("A distribution is in its maker's token");
    }
  }
  if (!tokenTaken(t.tokenId)) {
    return refused("A distribution's token is not taken under the rules in force: " + std::to_string(t.tokenId));
  }
  return {};
}

std::optional<uint64_t> Program::tokenOf(std::string_view terms) const {
  auto decoded = Terms::decode(terms);
  return decoded ? std::optional<uint64_t>(decoded.value().tokenId) : std::nullopt;
}

Roe<void> Program::call(Host& host, uint16_t method, std::string_view args) const {
  if (method == M_CLAIM) {
    return claim(host, args);
  }
  return refused("A distribution has no method " + std::to_string(method));
}

Roe<void> Program::claim(Host& host, std::string_view args) const {
  const ProgramAccount& account = host.state();
  auto terms = Terms::decode(account.terms);
  if (!terms) {
    return refused(terms.error().message);
  }
  const Terms& t = terms.value();
  auto decoded = Claim::decode(args);
  if (!decoded) {
    return refused(decoded.error().message);
  }
  const Claim& c = decoded.value();
  if (c.path.siblings.size() != t.depth || (t.depth < 64 && c.path.index >= (uint64_t{1} << t.depth))) {
    return refused("A claim's path is not one of this distribution's leaves");
  }

  // The key, and who is paid.
  std::string publicKey;
  uint64_t payee = 0;
  if (c.form == ClaimForm::Account) {
    if (!host.callerIsSigner()) {
      return refused("A claim from an account is made by the account's own transaction");
    }
    auto key = host.signerKey(c.keyIndex);
    if (!key) {
      return key.error();
    }
    publicKey = key.value();
    payee = host.caller();
  } else {
    const std::string message = Claim::signedBytes(host.network().networkId, host.self(), c.path.index, c.destination);
    if (c.signature.size() != 1 + utl::kMlDsaSignatureBytes || static_cast<uint8_t>(c.signature[0]) != 1 ||
        !utl::mlDsaVerify(c.publicKey, message, c.signature.substr(1))) {
      return refused("A claim's signature is not that key's");
    }
    publicKey = c.publicKey;
    payee = c.destination;
  }

  // The leaf: the claimant's key (a hold's payer's, PG034), the amount, a path to the root.
  const std::string claimant = utl::accountIdOf(publicKey);
  const Leaf leaf{c.kind == Leaf::KIND_HOLD ? Leaf::holdKey(c.salt, claimant, c.payeeId, c.expirySlot)
                                            : Leaf::claimKey(c.salt, claimant),
                  c.contentHash, c.amount};
  if (auto ok = leaf.check(); !ok) {
    return refused(ok.error().message);
  }
  auto reached = c.path.rootFrom(leaf);
  if (!reached || reached.value().hash != t.root || reached.value().sum != t.total) {
    return refused("The leaf is not in this distribution's tree");
  }

  // Once per leaf: a bit by its index.
  const auto claimed = account.storage.find(std::string(kClaimedKey));
  const uint64_t byteAt = c.path.index / 8;
  const uint8_t bit = static_cast<uint8_t>(1u << (c.path.index % 8));
  uint8_t current = 0;
  if (claimed != account.storage.end() && byteAt < claimed->second.size()) {
    current = static_cast<uint8_t>(claimed->second[static_cast<size_t>(byteAt)]);
  }
  if ((current & bit) != 0) {
    return refused("Leaf " + std::to_string(c.path.index) + " was claimed");
  }
  if (auto wrote = host.writeStorage(kClaimedKey, byteAt, std::string(1, static_cast<char>(current | bit))); !wrote) {
    return wrote;
  }

  const uint64_t share = shareOf(t, c.amount);
  if (share == 0) {
    return {};
  }
  if (auto held = host.setHeld(account.nativeHeld() - std::min(account.nativeHeld(), share)); !held) {
    return held;
  }
  return host.transfer(payee, kNative, share);
}

uint8_t Params::shardDepth() const {
  return shardDepthOf(shardLeaves);
}

uint8_t Params::maxTreeDepth() const {
  return static_cast<uint8_t>(std::min<size_t>(Path::MAX_DEPTH, size_t{shardDepth()} + MAX_SHARD_LEVELS));
}

std::string Params::encode() const {
  Writer out;
  out.u8(VERSION).u64(shardLeaves);
  return out.take();
}

Roe<Params> Params::decode(std::string_view bytes) {
  Reader in(bytes);
  if (in.u8() != VERSION) {
    return refused("The distribution's parameters are of another version: update needed");
  }
  Params p;
  p.shardLeaves = in.u64();
  if (!in.done()) {
    return refused("The distribution's parameters do not read");
  }
  return p;
}

Roe<void> Params::check() const {
  if (shardLeaves < 1 || shardLeaves > MAX_SHARD_LEAVES || (shardLeaves & (shardLeaves - 1)) != 0) {
    return refused("A distribution covers a power of two of leaves, 1 to " + std::to_string(MAX_SHARD_LEAVES));
  }
  return {};
}

Lines Params::describe() const {
  return {{"Leaves one distribution covers, most", std::to_string(shardLeaves)}};
}

std::string Program::defaultParams() const {
  return Params{}.encode();
}

Roe<void> Program::checkParams(std::string_view params) const {
  auto read = readParams<Params>(params);
  if (!read) {
    return read.error();
  }
  return {};
}

Lines Program::describeParams(std::string_view params, const AmountText&) const {
  auto read = readParams<Params>(params);
  return read ? read.value().describe() : Lines{};
}

std::string Program::name() const {
  return "distribution";
}

Lines Program::describeTerms(std::string_view terms, const AmountText& amount) const {
  auto read = Terms::decode(terms);
  if (!read) {
    return {};
  }
  const Terms& t = read.value();
  return {{"Root", hexOf(t.root)},
          {"Total", amount(t.total, kNative)},
          {"Depth", std::to_string(t.depth)},
          {"Pot", amount(t.pot, kNative)}};
}

Lines Program::describeCall(uint16_t method, std::string_view args, const AmountText& amount) const {
  if (method != M_CLAIM) {
    return {};
  }
  auto read = Claim::decode(args);
  if (!read) {
    return {};
  }
  const Claim& c = read.value();
  Lines lines = {{"Method", "claim"}, {"Leaf", std::to_string(c.path.index)}, {"Amount", amount(c.amount, kNative)}};
  if (c.form == ClaimForm::Account) {
    lines.emplace_back("Paid to", "the signer, by its key " + std::to_string(c.keyIndex));
  } else {
    lines.emplace_back("Paid to", std::to_string(c.destination) + ", by the key " + fingerprintOf(c.publicKey));
  }
  return lines;
}

Lines Program::describeState(const ProgramAccount& account, const AmountText& amount) const {
  uint64_t claimed = 0;
  if (const auto it = account.storage.find(std::string(kClaimedKey)); it != account.storage.end()) {
    for (unsigned char byte : it->second) {
      for (; byte != 0; byte &= static_cast<unsigned char>(byte - 1)) {
        ++claimed;
      }
    }
  }
  return {{"Leaves claimed", std::to_string(claimed)}, {"Left in the pot", amount(account.nativeHeld(), kNative)}};
}

} // namespace pp::ledger::program::distribution
