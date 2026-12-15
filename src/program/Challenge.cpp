#include "ledger/program/Challenge.h"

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
ResultOrError<Path, RoeErrorBase> readPath(Reader& in) {
  const std::string_view rest = in.rest();
  if (rest.size() < 9) {
    return RoeErrorBase("A path does not read");
  }
  const size_t bytes = 9 + size_t{static_cast<uint8_t>(rest[8])} * (kHashBytes + 8);
  auto path = Path::decode(rest.substr(0, std::min(bytes, rest.size())));
  if (!path || !in.skip(bytes)) {
    return RoeErrorBase("A path does not read");
  }
  return path;
}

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

} // namespace

std::string Opening::encode() const {
  Writer out;
  out.u8(VERSION).u8(static_cast<uint8_t>(kind)).lenBytes(statement.encode());
  if (kind == Kind::Holds) {
    out.lenBytes(key).u64(amount).u64(debited).raw(lastAuth).raw(other);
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
  out.u64(deadlineSlot).u8(timely ? 1 : 0);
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
  } else {
    out.lenBytes(later.encode()).u64(laterAmount).u64(laterDebited).raw(laterLastAuth).raw(laterOther);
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
    auto path = readPath(in);
    if (!path) {
      return path.error();
    }
    a.path = std::move(path).value();
  } else if (form == static_cast<uint8_t>(Form::Later)) {
    a.form = Form::Later;
    auto later = Statement::decode(in.lenBytes(kMaxStatementBytes));
    if (!later) {
      return RoeErrorBase("An answer's statement does not read: " + later.error().message);
    }
    a.later = std::move(later).value();
    a.laterAmount = in.u64();
    a.laterDebited = in.u64();
    a.laterLastAuth = in.raw(kHashBytes);
    a.laterOther = in.raw(kHashBytes);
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

  if (t.opening.kind == Kind::Included) {
    if (a.form != Answer::Form::Path) {
      return refused("A challenge that a statement is included is answered by its leaf's path");
    }
    const Leaf leaf{Leaf::statementKey(s.domain, s.sequence), s.contentHash, 0};
    if (!reaches(a.path, leaf, t.commitment)) {
      return refused("The path does not reach the period's root from the statement's leaf");
    }
  } else if (a.form == Answer::Form::Path) {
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
  } else {
    // A later statement in the same period, by one of the bond's keys, naming the same leaf.
    const Statement& later = a.later;
    if (later.domain != s.domain || later.sequence <= s.sequence || later.sequence > t.commitment.lastSequence) {
      return refused("The later statement is not a later one of the same period");
    }
    if (later.contentHash !=
        Leaf::leafStatementHash(t.opening.key, a.laterAmount, a.laterDebited, a.laterLastAuth, a.laterOther)) {
      return refused("The later statement does not name the same leaf");
    }
    auto bond = host.readAccount(t.bond);
    if (!bond || !bond.value().program) {
      return refused("The challenge's bond is not there");
    }
    auto bondTerms = bond::Terms::decode(bond.value().program->terms);
    if (!bondTerms || bondTerms.value().signerOf(later) == nullptr) {
      return refused("The later statement is not signed by one of the bond's keys");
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

Lines Params::describe() const {
  return {{"A challenge's deposit, least", std::to_string(minDeposit)},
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

Lines Program::describeParams(std::string_view params) const {
  auto read = readParams<Params>(params);
  return read ? read.value().describe() : Lines{};
}

std::string Program::name() const {
  return "challenge";
}

Lines Program::describeTerms(std::string_view terms) const {
  auto read = Terms::decode(terms);
  if (!read) {
    return {};
  }
  const Terms& t = read.value();
  Lines lines = {{"Bond", std::to_string(t.bond)},
                 {"Challenger", std::to_string(t.challenger)},
                 {"Claim", t.opening.kind == Kind::Included ? "the statement is in its commitment" : "the leaf holds"},
                 {"Statement", t.opening.statement.domain + " #" + std::to_string(t.opening.statement.sequence)},
                 {"Commitment", "period " + std::to_string(t.commitment.period) + ", root " + hexOf(t.commitment.root)},
                 {"Answer by slot", std::to_string(t.deadlineSlot)},
                 {"Opened", t.timely ? "within the check window" : "late, after the check window"}};
  if (t.opening.kind == Kind::Holds) {
    lines.emplace_back("Leaf", hexOf(t.opening.key));
    lines.emplace_back("At least", std::to_string(t.opening.amount));
  }
  return lines;
}

Lines Program::describeCall(uint16_t method, std::string_view args) const {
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

Lines Program::describeState(const ProgramAccount& account) const {
  const Status st = statusOf(account);
  return {{"Status", st == Status::Open       ? "open"
                     : st == Status::Answered ? "answered"
                                              : "settled"},
          {"Deposit held", std::to_string(account.held)}};
}

} // namespace pp::ledger::program::challenge
