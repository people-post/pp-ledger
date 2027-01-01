#include "ledger/program/Challenge.h"

#include "ledger/common/Utilities.h"
#include "ledger/program/Bond.h"
#include "ledger/program/BuiltIn.h"
#include "ledger/program/Bytes.h"

#include <algorithm>

namespace pp::ledger::program::challenge {

namespace {

constexpr size_t kHashBytes = 32;
constexpr std::string_view kStateKey = "state";
constexpr uint64_t kNative = AccountIds::ID_GENESIS;
constexpr uint64_t kMaxStatementBytes = 16 * 1024;
/** An authorization: its fields, a domain and an ext area, and a signature. */
constexpr uint64_t kMaxAuthorizationBytes = 16 * 1024;
constexpr uint64_t kMaxIdsBytes = 1 + 32 + 32 + 8;
/** A credit list opened one level: at most its one entry, with a key past any credit id. */
constexpr uint64_t kMaxListOpeningBytes = 2 * (32 + 8) + 1 + 4 + Leaf::MAX_KEY_BYTES;

Error refused(const std::string& why) {
  return Error(why);
}

/** `path` reaches `commitment`'s root and total from `leaf`. */
bool reaches(const Path& path, const Leaf& leaf, const series::Kept& commitment) {
  if (path.siblings.size() != commitment.depth ||
      (commitment.depth < 64 && path.index >= (uint64_t{1} << commitment.depth))) {
    return false;
  }
  auto root = path.rootFrom(leaf);
  return root && root.value().hash == commitment.root && root.value().sum == commitment.total;
}

/** A path, read from the front of `bytes`: its length follows from its count. */
Roe<uint64_t> nativeBalance(Host& host, uint64_t id) {
  auto account = host.readAccount(id);
  if (!account) {
    return account.error();
  }
  const auto it = account.value().wallet.mBalances.find(kNative);
  const int64_t balance = it == account.value().wallet.mBalances.end() ? 0 : it->second;
  return static_cast<uint64_t>(std::max<int64_t>(balance, 0));
}

/** Everything the account holds to `to`, and the challenge's new status. */
Roe<void> payOut(Host& host, uint64_t to, Status status) {
  if (auto wrote = host.writeStorage(kStateKey, 0, std::string(1, static_cast<char>(status))); !wrote) {
    return wrote;
  }
  if (auto freed = host.setHeld(0); !freed) {
    return freed;
  }
  auto balance = nativeBalance(host, host.self());
  if (!balance) {
    return balance.error();
  }
  return balance.value() > 0 ? host.transfer(to, kNative, balance.value()) : Roe<void>{};
}

/** An owner's say, as an answer or a credit carries it. */
std::string proofBytes(const OwnerProof& owner) {
  Writer out;
  out.lenBytes(owner.authorization.encode()).lenBytes(owner.publicKey).raw(owner.salt).lenBytes(owner.ids.encode());
  return out.take();
}

ResultOrError<OwnerProof, RoeErrorBase> readProof(std::string_view bytes) {
  Reader in(bytes);
  OwnerProof owner;
  auto authorization = Authorization::decode(in.lenBytes(kMaxAuthorizationBytes));
  if (!authorization) {
    return RoeErrorBase("An authorization does not read: " + authorization.error().message);
  }
  owner.authorization = std::move(authorization).value();
  owner.publicKey = in.lenBytes(utl::kMlDsaPublicKeyBytes);
  owner.salt = in.raw(kHashBytes);
  auto ids = owned::Ids::decode(in.lenBytes(kMaxIdsBytes));
  if (!ids) {
    return ids.error();
  }
  owner.ids = std::move(ids).value();
  if (!in.done()) {
    return RoeErrorBase("An owner's say does not read");
  }
  return owner;
}

constexpr uint64_t kMaxProofBytes = 4 + kMaxAuthorizationBytes + 4 + utl::kMlDsaPublicKeyBytes + 32 + 4 + kMaxIdsBytes;
constexpr uint64_t kMaxConsentBytes = 2 * (4 + utl::kMlDsaPublicKeyBytes) + 3 * (4 + 1 + 4096) + 1 + 8;
constexpr uint64_t kMaxPurposeBytes = 4 + kMaxIdsBytes + 8 + 32;

void writeOwner(Writer& out, const std::optional<OwnerProof>& owner) {
  out.u8(owner ? 1 : 0);
  if (owner) {
    out.lenBytes(proofBytes(*owner));
  }
}

ResultOrError<std::optional<OwnerProof>, RoeErrorBase> readOwner(Reader& in) {
  const uint8_t has = in.u8();
  if (has == 0) {
    return std::optional<OwnerProof>{};
  }
  if (has != 1) {
    return RoeErrorBase("An answer does not read");
  }
  auto owner = readProof(in.lenBytes(kMaxProofBytes));
  if (!owner) {
    return owner.error();
  }
  return std::optional<OwnerProof>(std::move(owner).value());
}

} // namespace

std::string OwnerProof::encode() const {
  return proofBytes(*this);
}

ResultOrError<OwnerProof, RoeErrorBase> OwnerProof::decode(std::string_view bytes) {
  return readProof(bytes);
}

uint64_t OwnerProof::maxBytes() {
  return kMaxProofBytes;
}

std::string Opening::encode() const {
  Writer out;
  out.u8(VERSION).u8(static_cast<uint8_t>(kind));
  if (kind == Kind::Deposit) {
    const DepositCredit& d = *deposit;
    out.u64(d.vault).u64(d.number).raw(d.accountId).raw(d.refNonce).u64(amount).lenBytes(d.consent.encode());
    return out.take();
  }
  if (kind == Kind::Credited) {
    const Credit& c = *credit;
    out.lenBytes(proofBytes(c.payer)).u8(c.byLeaf ? 2 : 1);
    if (c.byLeaf) {
      out.u64(c.period).u64(amount).u64(debited).u64(c.creditedBefore).lenBytes(c.credits.encode()).raw(c.content);
      out.raw(c.path.encode());
    } else {
      out.lenBytes(statement.encode()).u64(amount).u64(debited).raw(other);
    }
    out.lenBytes(c.purpose.encode()).lenBytes(c.consent.encode());
    return out.take();
  }
  out.lenBytes(statement.encode());
  if (kind == Kind::Holds) {
    out.lenBytes(key).u64(amount).u64(debited).raw(lastAuth).raw(other).u8(target ? 1 : 0);
    if (target) {
      out.u64(target->period).raw(target->state).lenBytes(target->ids.encode());
    }
  }
  return out.take();
}

ResultOrError<Opening, RoeErrorBase> Opening::decode(std::string_view bytes) {
  Reader in(bytes);
  if (in.u8() != VERSION) {
    return RoeErrorBase("A challenge of another version: update needed");
  }
  Opening o;
  const uint8_t kind = in.u8();
  if (kind == static_cast<uint8_t>(Kind::Deposit)) {
    o.kind = Kind::Deposit;
    DepositCredit d;
    d.vault = in.u64();
    d.number = in.u64();
    d.accountId = in.raw(kHashBytes);
    d.refNonce = in.raw(kHashBytes);
    o.amount = in.u64();
    auto consent = owned::Consent::decode(in.lenBytes(kMaxConsentBytes));
    if (!consent) {
      return consent.error();
    }
    d.consent = std::move(consent).value();
    if (!in.done()) {
      return RoeErrorBase("A challenge does not read");
    }
    o.deposit = std::move(d);
    return o;
  }
  if (kind == static_cast<uint8_t>(Kind::Credited)) {
    o.kind = Kind::Credited;
    Credit c;
    auto payer = readProof(in.lenBytes(kMaxProofBytes));
    if (!payer) {
      return payer.error();
    }
    c.payer = std::move(payer).value();
    o.key = c.payer.authorization.key;
    o.lastAuth = c.payer.authorization.id();
    const uint8_t applied = in.u8();
    if (applied == 2) {
      c.byLeaf = true;
      c.period = in.u64();
      o.amount = in.u64();
      o.debited = in.u64();
      c.creditedBefore = in.u64();
      auto credits = owned::ListOpening::decode(in.lenBytes(kMaxListOpeningBytes));
      if (!credits) {
        return credits.error();
      }
      c.credits = std::move(credits).value();
      c.content = in.raw(kHashBytes);
      auto path = Path::read(in);
      if (!path) {
        return path.error();
      }
      c.path = std::move(path).value();
    } else if (applied == 1) {
      auto statement = Statement::decode(in.lenBytes(kMaxStatementBytes));
      if (!statement) {
        return RoeErrorBase("A challenge's statement does not read: " + statement.error().message);
      }
      o.statement = std::move(statement).value();
      o.amount = in.u64();
      o.debited = in.u64();
      o.other = in.raw(kHashBytes);
      // The debit statement names the authorization it applied (PG040).
      if (o.statement.contentHash != Leaf::leafStatementHash(o.key, o.amount, o.debited, o.lastAuth, o.other)) {
        return RoeErrorBase("The statement does not name the authorization's leaf and the authorization");
      }
    } else {
      return RoeErrorBase("A credit applied by form " + std::to_string(applied) + ": update needed");
    }
    auto purpose = owned::PurposeOpening::decode(in.lenBytes(kMaxPurposeBytes));
    auto consent = owned::Consent::decode(in.lenBytes(kMaxConsentBytes));
    if (!purpose || !consent) {
      return !purpose ? purpose.error() : consent.error();
    }
    c.purpose = std::move(purpose).value();
    c.consent = std::move(consent).value();
    if (c.purpose.purpose() != c.payer.authorization.purpose) {
      return RoeErrorBase("The purpose opened is not the authorization's");
    }
    if (!in.done()) {
      return RoeErrorBase("A challenge does not read");
    }
    o.credit = std::move(c);
    return o;
  }
  auto statement = Statement::decode(in.lenBytes(kMaxStatementBytes));
  if (!statement) {
    return RoeErrorBase("A challenge's statement does not read: " + statement.error().message);
  }
  o.statement = std::move(statement).value();
  if (kind == static_cast<uint8_t>(Kind::Included)) {
    o.kind = Kind::Included;
  } else if (kind == static_cast<uint8_t>(Kind::Holds)) {
    o.kind = Kind::Holds;
    o.key = in.lenBytes(Leaf::MAX_KEY_BYTES);
    o.amount = in.u64();
    o.debited = in.u64();
    o.lastAuth = in.raw(kHashBytes);
    o.other = in.raw(kHashBytes);
    const uint8_t hasTarget = in.u8();
    if (hasTarget > 1) {
      return RoeErrorBase("A challenge does not read");
    }
    if (hasTarget == 1) {
      Opening::Target target;
      target.period = in.u64();
      target.state = in.raw(kHashBytes);
      auto ids = owned::Ids::decode(in.lenBytes(kMaxIdsBytes));
      if (!ids) {
        return ids.error();
      }
      target.ids = std::move(ids).value();
      // The state and ids open the statement's leaf: the chain from it is the owner's (PG041).
      if (target.state.size() != kHashBytes || target.ids.keyFor(owned::saltOf(target.state)) != o.key) {
        return RoeErrorBase("The state and ids do not rebuild the statement's leaf");
      }
      o.target = std::move(target);
    }
    if (auto leaf = Leaf{o.key, o.other, o.amount}.check(); !leaf) {
      return leaf.error();
    }
    if (o.statement.contentHash != Leaf::leafStatementHash(o.key, o.amount, o.debited, o.lastAuth, o.other)) {
      return RoeErrorBase("The statement does not name that leaf");
    }
  } else {
    return RoeErrorBase("A challenge of kind " + std::to_string(kind) + ": update needed");
  }
  if (!in.done()) {
    return RoeErrorBase("A challenge does not read");
  }
  return o;
}

std::string Terms::encode() const {
  Writer out;
  out.u8(VERSION).u64(bond).u64(challenger).lenBytes(opening.encode()).raw(commitment.encode());
  out.u8(before ? 1 : 0);
  if (before) {
    out.raw(before->encode());
  }
  out.u64(statementPeriod).u64(deadlineSlot).u8(timely ? 1 : 0);
  return out.take();
}

ResultOrError<Terms, RoeErrorBase> Terms::decode(std::string_view bytes) {
  Reader in(bytes);
  if (in.u8() != VERSION) {
    return RoeErrorBase("A challenge's terms are of another version: update needed");
  }
  Terms t;
  t.bond = in.u64();
  t.challenger = in.u64();
  auto opening = Opening::decode(in.lenBytes(2 * kMaxStatementBytes));
  if (!opening) {
    return opening.error();
  }
  t.opening = std::move(opening).value();
  auto commitment = series::Kept::decode(in.raw(series::Kept::BYTES));
  const uint8_t hasBefore = in.u8();
  if (!commitment || hasBefore > 1) {
    return RoeErrorBase("A challenge's terms do not read");
  }
  t.commitment = std::move(commitment).value();
  if (hasBefore == 1) {
    auto before = series::Kept::decode(in.raw(series::Kept::BYTES));
    if (!before) {
      return RoeErrorBase("A challenge's terms do not read");
    }
    t.before = std::move(before).value();
  }
  t.statementPeriod = in.u64();
  t.deadlineSlot = in.u64();
  const uint8_t timely = in.u8();
  if (!in.done() || timely > 1) {
    return RoeErrorBase("A challenge's terms do not read");
  }
  t.timely = timely == 1;
  return t;
}

Status statusOf(const ProgramAccount& account) {
  const auto it = account.storage.find(std::string(kStateKey));
  if (it == account.storage.end() || it->second.empty()) {
    return Status::Open;
  }
  const auto status = static_cast<uint8_t>(it->second[0]);
  return status <= static_cast<uint8_t>(Status::Settled) ? static_cast<Status>(status) : Status::Open;
}

uint64_t capacityNeeded() {
  return ProgramAccount::kEntryOverhead + kStateKey.size() + 1;
}

std::string Answer::encode() const {
  Writer out;
  out.u8(VERSION).u8(static_cast<uint8_t>(form));
  if (form == Form::Path) {
    out.raw(contentHash).u64(amount).raw(path.encode());
  } else if (form == Form::Owned) {
    out.u64(amount).u64(debited).raw(lastAuth).u64(creditedBefore).lenBytes(credits.encode()).raw(content);
    out.raw(path.encode());
    writeOwner(out, owner);
  } else if (form == Form::Credited) {
    out.raw(salt).u64(amount).u64(debited).raw(lastAuth).u64(creditedBefore).raw(content).raw(path.encode());
    out.u64(creditAmount).raw(creditPath.encode());
  } else {
    out.lenBytes(later.encode()).lenBytes(laterKey).u64(laterAmount).u64(laterDebited).raw(laterLastAuth);
    out.raw(laterOther);
    writeOwner(out, owner);
  }
  return out.take();
}

ResultOrError<Answer, RoeErrorBase> Answer::decode(std::string_view bytes) {
  Reader in(bytes);
  if (in.u8() != VERSION) {
    return RoeErrorBase("An answer of another version: update needed");
  }
  Answer a;
  const uint8_t form = in.u8();
  if (form == static_cast<uint8_t>(Form::Path)) {
    a.form = Form::Path;
    a.contentHash = in.raw(kHashBytes);
    a.amount = in.u64();
    auto path = Path::read(in);
    if (!path) {
      return path.error();
    }
    a.path = std::move(path).value();
  } else if (form == static_cast<uint8_t>(Form::Owned)) {
    a.form = Form::Owned;
    a.amount = in.u64();
    a.debited = in.u64();
    a.lastAuth = in.raw(kHashBytes);
    a.creditedBefore = in.u64();
    auto credits = owned::ListOpening::decode(in.lenBytes(kMaxListOpeningBytes));
    if (!credits) {
      return RoeErrorBase("An answer's credit list does not read: " + credits.error().message);
    }
    a.credits = std::move(credits).value();
    a.content = in.raw(kHashBytes);
    auto path = Path::read(in);
    if (!path) {
      return path.error();
    }
    a.path = std::move(path).value();
    auto owner = readOwner(in);
    if (!owner) {
      return owner.error();
    }
    a.owner = std::move(owner).value();
  } else if (form == static_cast<uint8_t>(Form::Credited)) {
    a.form = Form::Credited;
    a.salt = in.raw(kHashBytes);
    a.amount = in.u64();
    a.debited = in.u64();
    a.lastAuth = in.raw(kHashBytes);
    a.creditedBefore = in.u64();
    a.content = in.raw(kHashBytes);
    auto path = Path::read(in);
    if (!path) {
      return path.error();
    }
    a.path = std::move(path).value();
    a.creditAmount = in.u64();
    auto creditPath = Path::read(in);
    if (!creditPath) {
      return creditPath.error();
    }
    a.creditPath = std::move(creditPath).value();
  } else if (form == static_cast<uint8_t>(Form::Later)) {
    a.form = Form::Later;
    auto later = Statement::decode(in.lenBytes(kMaxStatementBytes));
    if (!later) {
      return RoeErrorBase("An answer's statement does not read: " + later.error().message);
    }
    a.later = std::move(later).value();
    a.laterKey = in.lenBytes(Leaf::MAX_KEY_BYTES);
    a.laterAmount = in.u64();
    a.laterDebited = in.u64();
    a.laterLastAuth = in.raw(kHashBytes);
    a.laterOther = in.raw(kHashBytes);
    auto owner = readOwner(in);
    if (!owner) {
      return owner.error();
    }
    a.owner = std::move(owner).value();
  } else {
    return RoeErrorBase("An answer of form " + std::to_string(form) + ": update needed");
  }
  if (!in.done()) {
    return RoeErrorBase("An answer does not read");
  }
  return a;
}

Roe<void> Program::checkCreate(const Creation& creation) const {
  auto decoded = Terms::decode(creation.account.terms);
  if (!decoded) {
    return refused(decoded.error().message);
  }
  if (decoded.value().encode() != creation.account.terms) {
    return refused("A challenge's terms do not read");
  }
  // Only its bond opens one: a bond counts what it opened, and what it opened is what may close.
  if (creation.creatorIsSigner || creation.creator != decoded.value().bond) {
    return refused("A challenge is opened through its bond");
  }
  if (creation.account.capacity < capacityNeeded()) {
    return refused("A challenge needs a capacity of " + std::to_string(capacityNeeded()) + " bytes");
  }
  return {};
}

Roe<void> Program::call(Host& host, uint16_t method, std::string_view args) const {
  if (method == M_ANSWER) {
    return answer(host, args);
  }
  if (method == M_SETTLE) {
    return settle(host);
  }
  return refused("A challenge has no method " + std::to_string(method));
}

namespace {

/** The bond's terms and its series' terms, which an answer of `holds` reads. */
struct Readings {
  bond::Terms bond;
  series::Terms series;
};

Roe<Readings> readTerms(Host& host, uint64_t bondId) {
  auto bond = host.readAccount(bondId);
  if (!bond || !bond.value().program) {
    return refused("The challenge's bond is not there");
  }
  auto bondTerms = bond::Terms::decode(bond.value().program->terms);
  if (!bondTerms) {
    return refused(bondTerms.error().message);
  }
  auto series = host.readAccount(bondTerms.value().series);
  if (!series || !series.value().program) {
    return refused("The bond's series is not there");
  }
  auto seriesTerms = series::Terms::decode(series.value().program->terms);
  if (!seriesTerms) {
    return refused(seriesTerms.error().message);
  }
  return Readings{std::move(bondTerms).value(), std::move(seriesTerms).value()};
}

/**
 * The owner's test (design § 9.4; PG033): what the answer shows of an owned leaf (`amount`, `debited`,
 * `lastAuth`) holds the leaf to the statement, lowered only as its owner signed. `keys` are the leaf's
 * keys from the statement's period on, the first in `firstPeriod`.
 */
Roe<void> ownerTest(const Terms& t, const Readings& r, const std::vector<std::string>& keys, uint64_t amount,
                    uint64_t debited, const std::string& lastAuth, const std::optional<OwnerProof>& owner) {
  const Opening& o = t.opening;
  if (debited < o.debited) {
    return refused("The leaf's debited is below the statement's: debited never goes back");
  }
  if (owned::wideSum(amount, debited) < owned::wideSum(o.amount, o.debited)) {
    return refused("The leaf holds less than the statement says, past what its owner lowered it by");
  }
  if (debited == o.debited) {
    return {};
  }
  if (!owner) {
    return refused("The leaf was lowered since the statement: the owner's authorization answers for it");
  }
  const Authorization& auth = owner->authorization;
  if (auth.debitedAfter() != debited || auth.id() != lastAuth) {
    return refused("The authorization is not the one that brought debited to " + std::to_string(debited));
  }
  const auto at = std::find(keys.begin(), keys.end(), auth.key);
  if (at == keys.end()) {
    return refused("The authorization lowers another leaf");
  }
  const auto start = r.series.startOf(t.statementPeriod + static_cast<uint64_t>(at - keys.begin()));
  if (!start) {
    return refused("The authorization's period is out of range");
  }
  if (auto ok = checkOwner(*owner, r.bond.series, r.series.domain, *start); !ok) {
    return refused(ok.error().message);
  }
  return {};
}

} // namespace

ResultOrError<void, RoeErrorBase> checkOwner(const OwnerProof& owner, uint64_t series, const std::string& domain,
                                             uint64_t periodStart) {
  const Authorization& auth = owner.authorization;
  if (auto shape = auth.checkShape(); !shape) {
    return shape;
  }
  if (auth.series != series || auth.domain != domain) {
    return RoeErrorBase("The authorization is for another series");
  }
  if (owner.ids.kind != static_cast<uint8_t>(auth.key.front()) || owner.salt.size() != kHashBytes ||
      owner.ids.keyFor(owner.salt) != auth.key) {
    return RoeErrorBase("The salt and ids do not rebuild the authorization's leaf");
  }
  if (!owner.ids.ownedBy(owner.publicKey, periodStart)) {
    return RoeErrorBase("The authorization's key does not own the leaf in its period");
  }
  if (auto signedOk = auth.verify(owner.publicKey); !signedOk) {
    return RoeErrorBase("The authorization's signature does not verify");
  }
  return {};
}

Roe<void> Program::answer(Host& host, std::string_view args) const {
  const ProgramAccount& account = host.state();
  auto terms = Terms::decode(account.terms);
  if (!terms) {
    return refused(terms.error().message);
  }
  const Terms& t = terms.value();
  if (statusOf(account) != Status::Open) {
    return refused("The challenge is closed");
  }
  if (host.now().slot > t.deadlineSlot) {
    return refused("The challenge's deadline, slot " + std::to_string(t.deadlineSlot) + ", has passed");
  }
  auto decoded = Answer::decode(args);
  if (!decoded) {
    return refused(decoded.error().message);
  }
  const Answer& a = decoded.value();
  const Statement& s = t.opening.statement;

  if (t.opening.kind == Kind::Credited || t.opening.kind == Kind::Deposit) {
    // The credit in the payee's leaf of the commitment held to, by its id, at least as the purpose or
    // the deposit's record says.
    const bool isDeposit = t.opening.kind == Kind::Deposit;
    if (a.form != Answer::Form::Credited) {
      return refused("A credited challenge is answered by the payee's leaf and the credit's path");
    }
    const uint64_t least = isDeposit ? t.opening.amount : t.opening.credit->purpose.credited;
    if (a.creditAmount < least) {
      return refused(isDeposit ? "The credit is less than the deposit has left"
                               : "The credit is less than the purpose says");
    }
    owned::Ids payee;
    std::string creditId;
    if (isDeposit) {
      payee.accountId = t.opening.deposit->accountId;
      creditId = owned::depositCreditId(t.opening.deposit->vault, t.opening.deposit->number);
    } else {
      payee = t.opening.credit->purpose.payee;
      creditId = owned::authCreditId(t.opening.lastAuth);
    }
    auto list = a.creditPath.rootFrom(owned::creditEntry(creditId, a.creditAmount));
    if (!list || a.salt.size() != kHashBytes || a.lastAuth.size() != kHashBytes || a.content.size() != kHashBytes) {
      return refused("The credit's path does not read");
    }
    const Leaf leaf{payee.keyFor(a.salt),
                    owned::contentHash(a.debited, a.lastAuth, a.creditedBefore, list.value().hash, a.content),
                    a.amount};
    if (!reaches(a.path, leaf, t.commitment)) {
      return refused("The path does not reach the period's root from the payee's leaf");
    }
    if (!owned::keepsSumRule(a.amount, a.debited, a.creditedBefore, list.value().sum)) {
      return refused("The leaf breaks the sum rule: amount and debited are not creditedBefore and its credits");
    }
  } else if (t.opening.kind == Kind::Included) {
    if (a.form != Answer::Form::Path) {
      return refused("A challenge that a statement is included is answered by its leaf's path");
    }
    const Leaf leaf{Leaf::statementKey(s.domain, s.sequence), s.contentHash, 0};
    if (!reaches(a.path, leaf, t.commitment)) {
      return refused("The path does not reach the period's root from the statement's leaf");
    }
  } else if (!Leaf{t.opening.key, {}, 0}.owned()) {
    // A service's own leaf: in the statement's period, as it holds or as a later statement names it.
    if (a.form == Answer::Form::Path) {
      if (a.amount < t.opening.amount) {
        return refused("The leaf holds less than the statement says");
      }
      const Leaf leaf{t.opening.key, a.contentHash, a.amount};
      if (auto ok = leaf.check(); !ok) {
        return refused(ok.error().message);
      }
      if (!reaches(a.path, leaf, t.commitment)) {
        return refused("The path does not reach the period's root from that leaf");
      }
    } else if (a.form == Answer::Form::Later) {
      if (a.later.domain != s.domain || a.later.sequence <= s.sequence ||
          a.later.sequence > t.commitment.lastSequence) {
        return refused("The later statement is not a later one of the same period");
      }
      if (a.laterKey != t.opening.key ||
          a.later.contentHash !=
              Leaf::leafStatementHash(a.laterKey, a.laterAmount, a.laterDebited, a.laterLastAuth, a.laterOther)) {
        return refused("The later statement does not name the same leaf");
      }
      auto read = readTerms(host, t.bond);
      if (!read) {
        return read.error();
      }
      if (read.value().bond.signerOf(a.later) == nullptr) {
        return refused("The later statement is not signed by one of the bond's keys");
      }
    } else {
      return refused("A service's own leaf is answered by its path or a later statement");
    }
  } else {
    // An owned leaf: in the target period (or the statement's), passing the owner's test.
    auto read = readTerms(host, t.bond);
    if (!read) {
      return read.error();
    }
    const Readings& r = read.value();
    const Opening& o = t.opening;
    const std::vector<std::string> keys =
        o.target ? owned::chainKeys(o.target->ids, o.target->state, t.commitment.period - t.statementPeriod + 1)
                 : std::vector<std::string>{o.key};
    const std::string& key = keys.back();
    if (a.form == Answer::Form::Owned) {
      auto list = a.credits.root();
      if (!list) {
        return refused(list.error().message);
      }
      const Leaf leaf{key, owned::contentHash(a.debited, a.lastAuth, a.creditedBefore, list.value().hash, a.content),
                      a.amount};
      if (a.lastAuth.size() != kHashBytes || a.content.size() != kHashBytes || !leaf.check()) {
        return refused("The leaf's content does not read");
      }
      if (!reaches(a.path, leaf, t.commitment)) {
        return refused("The path does not reach the period's root from that leaf");
      }
      // The sum rule, and the floor across periods (PG039).
      if (!owned::keepsSumRule(a.amount, a.debited, a.creditedBefore, list.value().sum)) {
        return refused("The leaf breaks the sum rule: amount and debited are not creditedBefore and its credits");
      }
      if (t.commitment.period > t.statementPeriod &&
          owned::wideSum(a.creditedBefore, 0) < owned::wideSum(o.amount, o.debited)) {
        return refused("The leaf breaks the floor: creditedBefore is below the statement's amount and debited");
      }
      if (auto test = ownerTest(t, r, keys, a.amount, a.debited, a.lastAuth, a.owner); !test) {
        return test;
      }
    } else if (a.form == Answer::Form::Later) {
      const Statement& later = a.later;
      if (later.domain != s.domain || later.sequence <= s.sequence || later.sequence > t.commitment.lastSequence) {
        return refused("The later statement is not a later one up to the period's last");
      }
      if (later.contentHash !=
          Leaf::leafStatementHash(a.laterKey, a.laterAmount, a.laterDebited, a.laterLastAuth, a.laterOther)) {
        return refused("The later statement does not name that leaf");
      }
      if (r.bond.signerOf(later) == nullptr) {
        return refused("The later statement is not signed by one of the bond's keys");
      }
      // The leaf of the period answered for, or an earlier one of its chain emptied: an account its
      // owner emptied needn't keep a leaf.
      if (a.laterKey != key) {
        if (std::find(keys.begin(), keys.end(), a.laterKey) == keys.end() || a.laterAmount != 0) {
          return refused("The later statement does not name the same leaf");
        }
      }
      if (auto test = ownerTest(t, r, keys, a.laterAmount, a.laterDebited, a.laterLastAuth, a.owner); !test) {
        return test;
      }
    } else {
      return refused("An owned leaf is answered by its content opened, or a later statement");
    }
  }

  // Answered: the deposit to whoever answered, and the bond told.
  if (auto paid = payOut(host, host.caller(), Status::Answered); !paid) {
    return paid;
  }
  return host.call(t.bond, bond::M_ANSWERED, {}, 0);
}

Roe<void> Program::settle(Host& host) const {
  const ProgramAccount& account = host.state();
  auto terms = Terms::decode(account.terms);
  if (!terms) {
    return refused(terms.error().message);
  }
  // Its bond settles it, counting it closed (PG038): settled past the bond, the bond would count it open.
  if (host.caller() != terms.value().bond) {
    return refused("A challenge is settled through its bond");
  }
  if (statusOf(account) != Status::Open) {
    return refused("The challenge is closed");
  }
  auto finalized = host.finalizedSlot();
  if (!finalized) {
    return finalized.error();
  }
  if (finalized.value() <= terms.value().deadlineSlot) {
    return refused("The challenge's deadline is not past at the finalized slot " + std::to_string(finalized.value()));
  }
  return payOut(host, terms.value().challenger, Status::Settled);
}

std::string Params::encode() const {
  Writer out;
  out.u8(VERSION).u64(minDeposit).u64(answerWindowSeconds);
  return out.take();
}

Roe<Params> Params::decode(std::string_view bytes) {
  Reader in(bytes);
  if (in.u8() != VERSION) {
    return refused("The challenge's parameters are of another version: update needed");
  }
  Params p;
  p.minDeposit = in.u64();
  p.answerWindowSeconds = in.u64();
  if (!in.done()) {
    return refused("The challenge's parameters do not read");
  }
  return p;
}

Roe<void> Params::check() const {
  if (minDeposit < 1 || minDeposit > kMaxAmount) {
    return refused("A challenge's least deposit is 1 to " + std::to_string(kMaxAmount));
  }
  if (answerWindowSeconds < MIN_ANSWER_WINDOW_SECONDS || answerWindowSeconds > MAX_ANSWER_WINDOW_SECONDS) {
    return refused("A challenge's answer window is " + std::to_string(MIN_ANSWER_WINDOW_SECONDS) + " to " +
                   std::to_string(MAX_ANSWER_WINDOW_SECONDS) + " s");
  }
  return {};
}

Lines Params::describe(const AmountText& amount) const {
  return {{"A challenge's deposit, least", amount(minDeposit, kNative)},
          {"A challenge's answer window (s)", std::to_string(answerWindowSeconds)}};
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

Lines Program::describeParams(std::string_view params, const AmountText& amount) const {
  auto read = readParams<Params>(params);
  return read ? read.value().describe(amount) : Lines{};
}

std::string Program::name() const {
  return "challenge";
}

Lines Program::describeTerms(std::string_view terms, const AmountText& amount) const {
  auto read = Terms::decode(terms);
  if (!read) {
    return {};
  }
  const Terms& t = read.value();
  Lines lines = {{"Bond", std::to_string(t.bond)}, {"Challenger", std::to_string(t.challenger)}};
  for (auto& line : t.opening.describe(amount)) {
    lines.push_back(std::move(line));
  }
  lines.emplace_back("Commitment",
                     "period " + std::to_string(t.commitment.period) + ", root " + hexOf(t.commitment.root));
  lines.emplace_back("Answer by slot", std::to_string(t.deadlineSlot));
  lines.emplace_back("Opened", t.timely ? "within the check window" : "late, after the check window");
  return lines;
}

Lines Opening::describe(const AmountText& amountText) const {
  Lines lines;
  if (kind == Kind::Included) {
    lines.emplace_back("Claim", "the statement is in its commitment");
  } else if (kind == Kind::Holds) {
    lines.emplace_back("Claim", "the leaf holds");
  } else if (kind == Kind::Deposit) {
    lines.emplace_back("Claim", "the deposit is in its payee's leaf");
  } else {
    lines.emplace_back("Claim", "the credit is in the payee's leaf");
  }
  if (hasStatement()) {
    lines.emplace_back("Statement", statement.domain + " #" + std::to_string(statement.sequence));
  }
  if (kind == Kind::Holds) {
    lines.emplace_back("Leaf", hexOf(key));
    // A leaf's amount is in the series' statement unit: native only with a vault behind the series, which nothing
    // here says. A plain number, never shown in a token's units.
    lines.emplace_back("At least", std::to_string(amount));
    if (target) {
      lines.emplace_back("Held to period", std::to_string(target->period));
    }
  } else if (kind == Kind::Credited) {
    lines.emplace_back("Credited", std::to_string(credit->purpose.credited)); // a leaf's unit, as above
    lines.emplace_back("Payee's leaf", credit->purpose.payee.kind == Leaf::KIND_HOLD ? "a hold" : "claimable");
    lines.emplace_back("Applied by", credit->byLeaf ? "the payer's leaf in period " + std::to_string(credit->period)
                                                    : "the debit statement");
  } else if (kind == Kind::Deposit) {
    lines.emplace_back("Vault", std::to_string(deposit->vault));
    lines.emplace_back("Deposit", std::to_string(deposit->number));
    lines.emplace_back("At least", amountText(amount, kNative));
  }
  return lines;
}

Lines Program::describeCall(uint16_t method, std::string_view args, const AmountText&) const {
  if (method == M_SETTLE) {
    return {{"Method", "settle"}};
  }
  if (method != M_ANSWER) {
    return {};
  }
  auto read = Answer::decode(args);
  if (!read) {
    return {};
  }
  const Answer& a = read.value();
  if (a.form == Answer::Form::Path) {
    return {{"Method", "answer"}, {"With", "the leaf's path, at " + std::to_string(a.path.index)}};
  }
  return {{"Method", "answer"}, {"With", "a later statement, #" + std::to_string(a.later.sequence)}};
}

Lines Program::describeState(const ProgramAccount& account, const AmountText& amount) const {
  const Status st = statusOf(account);
  return {{"Status", st == Status::Open       ? "open"
                     : st == Status::Answered ? "answered"
                                              : "settled"},
          {"Deposit held", amount(account.nativeHeld(), kNative)}};
}

} // namespace pp::ledger::program::challenge
