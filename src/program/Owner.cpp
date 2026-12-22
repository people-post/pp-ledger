#include "ledger/program/Owner.h"

#include "ledger/common/Utilities.h"
#include "ledger/program/Bytes.h"

#include <algorithm>
#include <span>
#include <vector>

namespace pp::ledger::program {

namespace {

constexpr size_t kHashBytes = 32;
/** An ML-DSA-65 signature. */
constexpr size_t kSignatureBytes = 3309;

constexpr std::string_view kAuthIdTag = "pp-ledger/leaf-debit-id/v1";
constexpr std::string_view kOwnedLeafTag = "pp-ledger/owned-leaf/v1";
constexpr std::string_view kStateTag = "pp-ledger/salt-state/v1";
constexpr std::string_view kSaltTag = "pp-ledger/salt/v1";
constexpr std::string_view kCreditTag = "pp-ledger/credit/v1";
constexpr std::string_view kDepositIdTag = "pp-ledger/deposit-id/v1";
constexpr std::string_view kConsentDomain = "pp-ledger:credit-check";
constexpr std::string_view kDelegationDomain = "pp-ledger:credit-consent";

using Roe = ResultOrError<void, RoeErrorBase>;

RoeErrorBase refused(const std::string& why) {
  return RoeErrorBase(why);
}

void writeFields(Writer& out, const Authorization& a) {
  out.u64(a.series).lenUtf8(a.domain).lenBytes(a.key).u64(a.prevDebited).u64(a.decrease).raw(a.purpose);
  const std::vector<uint8_t> area = a.ext.Encode();
  out.raw(std::string_view(reinterpret_cast<const char*>(area.data()), area.size()));
}

} // namespace

Roe Authorization::checkShape() const {
  if (domain.empty() || domain.size() > MAX_DOMAIN_BYTES) {
    return refused("An authorization's domain takes 1 to " + std::to_string(MAX_DOMAIN_BYTES) + " bytes");
  }
  const Leaf leaf{key, owned::zeros(), 0};
  if (auto checked = leaf.check(); !checked) {
    return checked.error();
  }
  const auto kind = static_cast<uint8_t>(key[0]);
  if (kind != Leaf::KIND_CLAIM && kind != Leaf::KIND_HOLD) {
    return refused("An authorization lowers an owned leaf: a claimable leaf or a hold");
  }
  if (purpose.size() != kHashBytes) {
    return refused("An authorization's purpose takes 32 bytes");
  }
  if (decrease == 0) {
    return refused("An authorization lowers its leaf by more than 0");
  }
  if (prevDebited > kMaxAmount || decrease > kMaxAmount - prevDebited) {
    return refused("An authorization's debited passes 2^63 - 1");
  }
  return {};
}

std::string Authorization::signedBytes() const {
  Writer out;
  out.raw(SIGNED_DOMAIN).u8(0).u8(VERSION);
  writeFields(out, *this);
  return out.take();
}

std::string Authorization::encode() const {
  Writer out;
  out.u8(VERSION);
  writeFields(out, *this);
  out.lenBytes(signature);
  return out.take();
}

ResultOrError<Authorization, RoeErrorBase> Authorization::decode(std::string_view bytes) {
  Reader in(bytes);
  const uint8_t version = in.u8();
  if (!in.ok()) {
    return refused("An authorization is cut short");
  }
  if (version != VERSION) {
    return refused("An authorization of version " + std::to_string(version) + ": update needed");
  }
  Authorization a;
  a.series = in.u64();
  a.domain = in.lenUtf8(MAX_DOMAIN_BYTES);
  a.key = in.lenBytes(Leaf::MAX_KEY_BYTES);
  a.prevDebited = in.u64();
  a.decrease = in.u64();
  a.purpose = in.raw(kHashBytes);
  if (!in.ok()) {
    return refused("An authorization is cut short");
  }
  size_t offset = in.offset();
  auto ext = pp::ExtArea::DecodeAt(
      std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size()), &offset);
  if (!ext) {
    return refused("An authorization's ext area does not read: " + ext.error().message);
  }
  a.ext = std::move(ext).value();
  in.skip(offset - in.offset());
  a.signature = in.lenBytes(1 + kSignatureBytes);
  if (!in.done()) {
    return refused("An authorization does not read: cut short or bytes left over");
  }
  if (auto shape = a.checkShape(); !shape) {
    return shape.error();
  }
  return a;
}

Roe Authorization::sign(const std::string& secretKey) {
  if (auto shape = checkShape(); !shape) {
    return shape;
  }
  auto signedWith = utl::mlDsaSign(secretKey, signedBytes());
  if (!signedWith) {
    return refused("Signing an authorization failed: " + signedWith.error().message);
  }
  signature = std::string(1, static_cast<char>(ALG_ML_DSA_65)) + signedWith.value();
  return {};
}

Roe Authorization::verify(const std::string& publicKey) const {
  if (auto shape = checkShape(); !shape) {
    return shape;
  }
  if (signature.empty()) {
    return refused("An authorization carries no signature");
  }
  if (static_cast<uint8_t>(signature[0]) != ALG_ML_DSA_65) {
    return refused("An authorization signed by algorithm " + std::to_string(static_cast<uint8_t>(signature[0])) +
                   ": update needed");
  }
  if (!utl::mlDsaVerify(publicKey, signedBytes(), signature.substr(1))) {
    return refused("An authorization's signature is not that key's");
  }
  if (ext.HasUnknownCritical({})) {
    return refused("An authorization carries a critical extension this node doesn't know: update needed");
  }
  return {};
}

std::string Authorization::id() const {
  return taggedHash(kAuthIdTag, signedBytes());
}

namespace owned {

std::string zeros() {
  return std::string(kHashBytes, '\0');
}

std::string contentHash(uint64_t debited, std::string_view lastAuth, uint64_t creditedBefore,
                        std::string_view creditsRoot, std::string_view content) {
  Writer out;
  out.u64(debited).raw(lastAuth).u64(creditedBefore).raw(creditsRoot).raw(content);
  return taggedHash(kOwnedLeafTag, out.bytes());
}

Wide wideSum(uint64_t a, uint64_t b) {
  const uint64_t low = a + b;
  return Wide{low < a ? 1u : 0u, low};
}

bool keepsSumRule(uint64_t amount, uint64_t debited, uint64_t creditedBefore, uint64_t listTotal) {
  return wideSum(amount, debited) == wideSum(creditedBefore, listTotal);
}

std::optional<uint64_t> creditedBeforeFor(uint64_t amount, uint64_t debited, uint64_t listTotal) {
  const Wide all = wideSum(amount, debited);
  const uint64_t before = all.low - listTotal; // the one u64 that can fit, modulo 2^64
  if (wideSum(before, listTotal) != all) {
    return std::nullopt;
  }
  return before;
}

std::string nextState(std::string_view state) {
  return taggedHash(kStateTag, state);
}

std::string stateAfter(std::string_view state, uint64_t periods) {
  std::string at(state);
  for (uint64_t i = 0; i < periods; ++i) {
    at = nextState(at);
  }
  return at;
}

std::string saltOf(std::string_view state) {
  return taggedHash(kSaltTag, state);
}

std::string creditPurposeToClaim(std::string_view payeeId, uint64_t credited, std::string_view nonce) {
  Writer out;
  out.u8(PURPOSE_TO_CLAIM).raw(payeeId).u64(credited).raw(nonce);
  return taggedHash(kCreditTag, out.bytes());
}

std::string creditPurposeToHold(std::string_view payerId, std::string_view payeeId, uint64_t expirySlot,
                                uint64_t credited, std::string_view nonce) {
  Writer out;
  out.u8(PURPOSE_TO_HOLD).raw(payerId).raw(payeeId).u64(expirySlot).u64(credited).raw(nonce);
  return taggedHash(kCreditTag, out.bytes());
}

std::string authCreditId(std::string_view authorizationId) {
  return std::string(1, static_cast<char>(CREDIT_AUTH)) + std::string(authorizationId);
}

std::string depositCreditId(uint64_t vault, uint64_t number) {
  Writer out;
  out.u64(vault).u64(number);
  return std::string(1, static_cast<char>(CREDIT_DEPOSIT)) + taggedHash(kDepositIdTag, out.bytes());
}

std::string depositReference(std::string_view accountId, std::string_view refNonce) {
  return taggedHash("pp-ledger/deposit-ref/v1", std::string(accountId) + std::string(refNonce));
}

std::string payoutPurpose(uint64_t vault, uint64_t amount, uint64_t destination) {
  Writer out;
  out.u64(vault).u64(amount).u64(destination);
  return taggedHash("pp-ledger/payout/v1", out.take());
}

std::string debitOf(std::string_view key, uint64_t prevDebited) {
  Writer out;
  out.lenBytes(key).u64(prevDebited);
  return taggedHash("pp-ledger/payout-debit/v1", out.take());
}

std::string redirectBytes(uint64_t vault, std::string_view key, uint64_t prevDebited, uint64_t from, uint64_t to) {
  Writer out;
  out.raw("pp-ledger:payout-redirect").u8(0).u8(1).u64(vault).lenBytes(key).u64(prevDebited).u64(from).u64(to);
  return out.take();
}

Leaf creditEntry(std::string_view creditId, uint64_t amount) {
  return Leaf{std::string(creditId), zeros(), amount};
}

std::string ListOpening::encode() const {
  Writer out;
  out.u8(static_cast<uint8_t>(form));
  if (form == Form::One) {
    out.lenBytes(entry.key).raw(entry.contentHash).u64(entry.amount);
  } else if (form == Form::Two) {
    out.raw(left.hash).u64(left.sum).raw(right.hash).u64(right.sum);
  }
  return out.take();
}

ResultOrError<ListOpening, RoeErrorBase> ListOpening::decode(std::string_view bytes) {
  Reader in(bytes);
  ListOpening o;
  const uint8_t form = in.u8();
  if (form == static_cast<uint8_t>(Form::Empty)) {
    o.form = Form::Empty;
  } else if (form == static_cast<uint8_t>(Form::One)) {
    o.form = Form::One;
    o.entry.key = in.lenBytes(Leaf::MAX_KEY_BYTES);
    o.entry.contentHash = in.raw(kHashBytes);
    o.entry.amount = in.u64();
  } else if (form == static_cast<uint8_t>(Form::Two)) {
    o.form = Form::Two;
    o.left.hash = in.raw(kHashBytes);
    o.left.sum = in.u64();
    o.right.hash = in.raw(kHashBytes);
    o.right.sum = in.u64();
  } else {
    return refused("A credit list's opening of form " + std::to_string(form) + " is not one the ledger knows");
  }
  if (!in.done()) {
    return refused("A credit list's opening does not read: cut short or bytes left over");
  }
  return o;
}

ResultOrError<Node, RoeErrorBase> ListOpening::root() const {
  switch (form) {
    case Form::Empty:
      return Node::empty();
    case Form::One:
      if (auto checked = entry.check(); !checked) {
        return checked.error();
      }
      return Node{entry.hash(), entry.amount};
    case Form::Two:
      return Node::join(left, right);
  }
  return refused("A credit list's opening of an unknown form");
}

ResultOrError<Tree, RoeErrorBase> creditList(const std::vector<std::pair<std::string, uint64_t>>& credits) {
  std::vector<Leaf> leaves;
  leaves.reserve(credits.size());
  for (const auto& [id, amount] : credits) {
    leaves.push_back(creditEntry(id, amount));
  }
  std::sort(leaves.begin(), leaves.end(), [](const Leaf& a, const Leaf& b) { return a.key < b.key; });
  return Tree::build(std::move(leaves));
}

ListOpening openingOf(const Tree& credits) {
  ListOpening o;
  if (credits.leaves().size() == 1) {
    o.form = ListOpening::Form::One;
    o.entry = credits.leaves().front();
  } else if (credits.leaves().size() > 1) {
    const std::vector<Node>& children = credits.level(credits.depth() - 1);
    o.form = ListOpening::Form::Two;
    o.left = children.at(0);
    o.right = children.at(1);
  }
  return o;
}

std::string consentBytes(uint64_t series, std::string_view creditId) {
  Writer out;
  out.raw(kConsentDomain).u8(0).u8(1).u64(series).lenBytes(creditId);
  return out.take();
}

std::string delegationBytes(uint64_t series, std::string_view delegatePublicKey, uint64_t expirySlot) {
  Writer out;
  out.raw(kDelegationDomain).u8(0).u8(1).u64(series).lenBytes(delegatePublicKey).u64(expirySlot);
  return out.take();
}

std::string Ids::encode() const {
  Writer out;
  out.u8(kind).raw(accountId);
  if (kind == Leaf::KIND_HOLD) {
    out.raw(payerId).u64(expirySlot);
  }
  return out.take();
}

ResultOrError<Ids, RoeErrorBase> Ids::decode(std::string_view bytes) {
  Reader in(bytes);
  Ids ids;
  ids.kind = in.u8();
  if (ids.kind != Leaf::KIND_CLAIM && ids.kind != Leaf::KIND_HOLD) {
    return RoeErrorBase("Owner ids are a claimable leaf's or a hold's");
  }
  ids.accountId = in.raw(kHashBytes);
  if (ids.kind == Leaf::KIND_HOLD) {
    ids.payerId = in.raw(kHashBytes);
    ids.expirySlot = in.u64();
  }
  if (!in.done()) {
    return RoeErrorBase("Owner ids do not read");
  }
  return ids;
}

std::string Ids::keyFor(std::string_view salt) const {
  return kind == Leaf::KIND_HOLD ? Leaf::holdKey(salt, payerId, accountId, expirySlot)
                                 : Leaf::claimKey(salt, accountId);
}

bool Ids::ownedBy(std::string_view publicKey, uint64_t periodStart) const {
  const std::string id = utl::accountIdOf(std::string(publicKey));
  if (id == accountId) {
    return true;
  }
  return kind == Leaf::KIND_HOLD && id == payerId && periodStart > expirySlot;
}

std::vector<std::string> chainKeys(const Ids& ids, std::string_view state, uint64_t count) {
  std::vector<std::string> keys;
  std::string at(state);
  for (uint64_t i = 0; i < count; ++i) {
    keys.push_back(ids.keyFor(saltOf(at)));
    at = nextState(at);
  }
  return keys;
}

std::string PurposeOpening::encode() const {
  Writer out;
  out.lenBytes(payee.encode()).u64(credited).raw(nonce);
  return out.take();
}

ResultOrError<PurposeOpening, RoeErrorBase> PurposeOpening::decode(std::string_view bytes) {
  Reader in(bytes);
  PurposeOpening p;
  auto ids = Ids::decode(in.lenBytes(1 + 2 * kHashBytes + 8));
  if (!ids) {
    return ids.error();
  }
  p.payee = std::move(ids).value();
  p.credited = in.u64();
  p.nonce = in.raw(kHashBytes);
  if (!in.done()) {
    return RoeErrorBase("A credit purpose's opening does not read");
  }
  return p;
}

std::string PurposeOpening::purpose() const {
  return payee.kind == Leaf::KIND_HOLD
             ? creditPurposeToHold(payee.payerId, payee.accountId, payee.expirySlot, credited, nonce)
             : creditPurposeToClaim(payee.accountId, credited, nonce);
}

namespace {

constexpr uint8_t kConsentOwn = 1;
constexpr uint8_t kConsentDelegated = 2;
constexpr uint64_t kMaxSignatureBytes = 1 + 4096;

} // namespace

bool verifyTyped(const std::string& publicKey, const std::string& bytes, const std::string& signature) {
  return publicKey.size() == utl::kMlDsaPublicKeyBytes && !signature.empty() &&
         static_cast<uint8_t>(signature[0]) == Authorization::ALG_ML_DSA_65 &&
         utl::mlDsaVerify(publicKey, bytes, signature.substr(1));
}

ResultOrError<std::string, RoeErrorBase> signTyped(const std::string& secretKey, const std::string& bytes) {
  auto signedWith = utl::mlDsaSign(secretKey, bytes);
  if (!signedWith) {
    return RoeErrorBase("Signing failed: " + signedWith.error().message);
  }
  return std::string(1, static_cast<char>(Authorization::ALG_ML_DSA_65)) + signedWith.value();
}

std::string Consent::encode() const {
  Writer out;
  out.u8(delegate ? kConsentDelegated : kConsentOwn).lenBytes(publicKey).lenBytes(signature);
  if (delegate) {
    out.lenBytes(delegate->publicKey).u64(delegate->expirySlot).lenBytes(delegate->signature);
  }
  return out.take();
}

ResultOrError<Consent, RoeErrorBase> Consent::decode(std::string_view bytes) {
  Reader in(bytes);
  Consent c;
  const uint8_t form = in.u8();
  if (form != kConsentOwn && form != kConsentDelegated) {
    return RoeErrorBase("A consent of form " + std::to_string(form) + ": update needed");
  }
  c.publicKey = in.lenBytes(utl::kMlDsaPublicKeyBytes);
  c.signature = in.lenBytes(kMaxSignatureBytes);
  if (form == kConsentDelegated) {
    Delegate d;
    d.publicKey = in.lenBytes(utl::kMlDsaPublicKeyBytes);
    d.expirySlot = in.u64();
    d.signature = in.lenBytes(kMaxSignatureBytes);
    c.delegate = std::move(d);
  }
  if (!in.done()) {
    return RoeErrorBase("A consent does not read");
  }
  return c;
}

ResultOrError<void, RoeErrorBase> Consent::check(uint64_t series, std::string_view creditId, const Ids& payee,
                                                 uint64_t slot) const {
  // A party: a claimable leaf's owner, or either party of a hold.
  const std::string party = utl::accountIdOf(publicKey);
  if (party != payee.accountId && !(payee.kind == Leaf::KIND_HOLD && party == payee.payerId)) {
    return RoeErrorBase("The consent's key is not the payee's");
  }
  const std::string consent = consentBytes(series, creditId);
  if (!delegate) {
    if (!verifyTyped(publicKey, consent, signature)) {
      return RoeErrorBase("The payee's consent does not verify");
    }
    return {};
  }
  if (slot > delegate->expirySlot) {
    return RoeErrorBase("The delegation expired at slot " + std::to_string(delegate->expirySlot));
  }
  if (!verifyTyped(publicKey, delegationBytes(series, delegate->publicKey, delegate->expirySlot), signature)) {
    return RoeErrorBase("The payee's delegation does not verify");
  }
  if (!verifyTyped(delegate->publicKey, consent, delegate->signature)) {
    return RoeErrorBase("The delegate's consent does not verify");
  }
  return {};
}

} // namespace owned

} // namespace pp::ledger::program
