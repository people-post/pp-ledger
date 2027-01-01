#include "ledger/program/Vault.h"

#include "ledger/common/Utilities.h"
#include "ledger/program/Bond.h"
#include "ledger/program/BuiltIn.h"
#include "ledger/program/Bytes.h"
#include "ledger/program/Series.h"

#include <algorithm>
#include <optional>

namespace pp::ledger::program::vault {

namespace {

constexpr size_t kHashBytes = 32;
constexpr uint64_t kNative = AccountIds::ID_GENESIS;
constexpr uint64_t kMaxStatementBytes = 16 * 1024;
constexpr uint64_t kMaxIdsBytes = 1 + 32 + 32 + 8;
constexpr uint64_t kMaxSignatureBytes = 1 + 4096;
/** A credit list opened one level: at most its one entry, with a key past any credit id. */
constexpr uint64_t kMaxListOpeningBytes = 2 * (32 + 8) + 1 + 4 + Leaf::MAX_KEY_BYTES;
constexpr std::string_view kStateKey = "state";
constexpr std::string_view kDepositsKey = "deposits";
constexpr std::string_view kPayoutsKey = "payouts";

Error refused(const std::string& why) {
  return Error(why);
}

bool isUserId(uint64_t id) {
  return id >= AccountIds::ID_FIRST_USER && id < AccountIds::ID_LIMIT;
}

/** Record `number` of a ring of `kept` records of `size` bytes, if the ring still holds it. */
ResultOrError<std::string_view, RoeErrorBase> recordAt(const ProgramAccount& account, std::string_view key,
                                                       uint64_t count, uint32_t kept, size_t size, uint64_t number) {
  if (number >= count || kept == 0 || count - number > kept) {
    return RoeErrorBase("Record " + std::to_string(number) + " is not kept");
  }
  const auto it = account.storage.find(std::string(key));
  const uint64_t at = (number % kept) * size;
  if (it == account.storage.end() || it->second.size() < at + size) {
    return RoeErrorBase("Record " + std::to_string(number) + " does not read");
  }
  return std::string_view(it->second).substr(static_cast<size_t>(at), size);
}

/** The series the vault backs, its terms bound by hash (PG046, PG047). */
struct SeriesView {
  series::Terms terms;
  series::State state;
};

Roe<SeriesView> readSeries(Host& host, const Terms& t) {
  auto account = host.readAccount(t.series);
  if (!account || !account.value().program || account.value().program->program != BuiltIn::SERIES ||
      series::termsHash(account.value().program->terms) != t.seriesTerms) {
    return refused("The vault's series " + std::to_string(t.series) + " is not there");
  }
  auto terms = series::Terms::decode(account.value().program->terms);
  if (!terms) {
    return refused(terms.error().message);
  }
  auto state = series::State::read(terms.value(), *account.value().program);
  if (!state) {
    return refused(state.error().message);
  }
  return SeriesView{std::move(terms).value(), std::move(state).value()};
}

/** The vault's bond: there, naming this vault and its series, its owner's (PG047). */
struct BondView {
  bond::Terms terms;
  bond::State state;
  /** The lowest period with a timely challenge open, exactly; none when none is. */
  std::optional<uint64_t> lowestTimely;
};

Roe<BondView> readBond(Host& host, const Terms& t) {
  auto account = host.readAccount(t.bond);
  if (!account || !account.value().program || account.value().program->program != BuiltIn::BOND) {
    return refused("The vault's bond " + std::to_string(t.bond) + " is not there");
  }
  const ProgramAccount& p = *account.value().program;
  auto terms = bond::Terms::decode(p.terms);
  if (!terms || terms.value().vault != host.self() || terms.value().series != t.series ||
      terms.value().owner != t.owner) {
    return refused("Bond " + std::to_string(t.bond) + " is not this vault's");
  }
  auto state = bond::State::read(p);
  if (!state) {
    return refused(state.error().message);
  }
  auto timely = bond::Timely::read(p, terms.value().timelyPeriods);
  if (!timely) {
    return refused(timely.error().message);
  }
  return BondView{std::move(terms).value(), std::move(state).value(), timely.value().lowest()};
}

Roe<State> readState(const ProgramAccount& account) {
  auto read = State::read(account);
  if (!read) {
    return refused(read.error().message);
  }
  return read.value();
}

/**
 * Whether deposit `number`'s record may go (§ 9.6, PG047 (9)): the commitment that first counts it has
 * stood the check window with no timely challenge open against it or an earlier period, and no return
 * of it is pending.
 */
Roe<void> checkDroppable(const Deposit& d, uint64_t number, const SeriesView& series, const BondView& bond,
                         uint64_t slot) {
  if (d.returning > 0) {
    return refused("The deposit ring is full: deposit " + std::to_string(number) + " has a return pending");
  }
  const auto& kept = series.state.kept;
  const auto first = std::find_if(kept.begin(), kept.end(), [&](const series::Kept& k) { return k.deposits > number; });
  if (first == kept.end()) {
    return refused("The deposit ring is full: deposit " + std::to_string(number) + " is not counted yet");
  }
  // A commitment the ring dropped counted it earlier still: the oldest kept stands for it, a bound later.
  if (slot <= first->slot + bond.terms.checkWindowSlots) {
    return refused("The deposit ring is full: deposit " + std::to_string(number) +
                   "'s commitment stands its check window to slot " +
                   std::to_string(first->slot + bond.terms.checkWindowSlots));
  }
  if (bond.lowestTimely && *bond.lowestTimely <= first->period) {
    return refused("The deposit ring is full: a timely challenge of period " + std::to_string(*bond.lowestTimely) +
                   " is open");
  }
  return {};
}

/** The series and the bond as a payout reads them: the vault open, its bond not slashed (PG047 (4)). */
struct Live {
  SeriesView series;
  BondView bond;
};

Roe<Live> readLive(Host& host, const Terms& t, const State& state) {
  if (state.phase != Phase::Open) {
    return refused("The vault was drained or closed");
  }
  auto bond = readBond(host, t);
  if (!bond) {
    return bond.error();
  }
  if (bond.value().state.status != bond::Status::Open) {
    return refused("The vault's bond was slashed: nothing moves until its settlement drains the vault");
  }
  auto series = readSeries(host, t);
  if (!series) {
    return series.error();
  }
  return Live{std::move(series).value(), std::move(bond).value()};
}

/**
 * The commitment statement `sequence` falls in: the oldest kept whose `lastSequence` reaches it. One a
 * dropped commitment covered gives none, as does one not committed yet; `dropped` tells which.
 */
std::optional<series::Kept> coveringOf(const series::State& s, uint64_t sequence, bool* dropped) {
  *dropped = !s.kept.empty() && s.kept.front().period > 0 && sequence <= s.floor;
  if (*dropped) {
    return std::nullopt;
  }
  for (const series::Kept& k : s.kept) {
    if (k.lastSequence >= sequence) {
      return k;
    }
  }
  return std::nullopt;
}

Roe<void> writeDeposit(Host& host, const Terms& t, uint64_t number, const Deposit& d) {
  return host.writeStorage(kDepositsKey, (number % t.depositsKept) * Deposit::BYTES, d.encode());
}

Roe<void> writePayout(Host& host, const Terms& t, uint64_t number, const Payout& p) {
  return host.writeStorage(kPayoutsKey, (number % t.payoutsKept) * Payout::BYTES, p.encode());
}

/**
 * Records payout `p` as the next, the ring dropping its oldest only once nothing can still name it: paid
 * or cancelled, and a withdrawal's period gone from the series' ring, so no proof of its debit is left
 * to withdraw it twice with (§ 9.6).
 */
Roe<void> recordPayout(Host& host, const Terms& t, State& state, const series::State& series, const Payout& p) {
  const uint64_t number = state.payouts;
  if (number >= t.payoutsKept) {
    const uint64_t oldest = number - t.payoutsKept;
    auto old = payoutAt(host.state(), t, state, oldest);
    if (!old) {
      return refused(old.error().message);
    }
    if (old.value().status == PayoutStatus::Owed) {
      return refused("The payout ring is full: payout " + std::to_string(oldest) + " is still owed");
    }
    if (old.value().deposit == 0 && !series.kept.empty() && old.value().period >= series.kept.front().period) {
      return refused("The payout ring is full: payout " + std::to_string(oldest) + "'s period " +
                     std::to_string(old.value().period) + " is still in the series' ring");
    }
  }
  if (auto wrote = writePayout(host, t, number, p); !wrote) {
    return wrote;
  }
  state.payouts = number + 1;
  return host.writeStorage(kStateKey, 0, state.encode());
}

/**
 * A drain or a close over the last good commitment, of `period` counting `deposits` (none: nothing was
 * good). Payouts of later periods are cancelled: their money is still in that tree's leaves. It keeps
 * what it owes, the deposits that tree doesn't count (for refunds), and its own rent for `rentPeriods`
 * from its balance above `held` first (PG047 (6), (9)). What is left is free for the distributions.
 */
Roe<uint64_t> cut(Host& host, const Terms& t, State& state, std::optional<uint64_t> period, uint64_t deposits,
                  uint32_t rentPeriods, Phase phase) {
  uint64_t owed = 0;
  const uint64_t first = state.payouts > t.payoutsKept ? state.payouts - t.payoutsKept : 0;
  for (uint64_t n = first; n < state.payouts; ++n) {
    auto p = payoutAt(host.state(), t, state, n);
    if (!p || p.value().status != PayoutStatus::Owed) {
      continue;
    }
    Payout payout = p.value();
    if (period && payout.period <= *period) {
      owed = std::min(kMaxAmount, owed + payout.amount);
      continue;
    }
    if (payout.deposit > 0) {
      if (auto d = depositAt(host.state(), t, state, payout.deposit - 1); d) {
        Deposit deposit = d.value();
        deposit.returning -= std::min(deposit.returning, payout.amount);
        if (auto wrote = writeDeposit(host, t, payout.deposit - 1, deposit); !wrote) {
          return wrote.error();
        }
      }
    }
    payout.status = PayoutStatus::Cancelled;
    if (auto wrote = writePayout(host, t, n, payout); !wrote) {
      return wrote.error();
    }
  }
  // A deposit the good tree doesn't count can't have been dropped: dropping waits for a commitment
  // that counts it to stand the check window, which makes that commitment good.
  uint64_t refunds = 0;
  for (uint64_t n = deposits; n < state.deposits; ++n) {
    if (auto d = depositAt(host.state(), t, state, n); d) {
      refunds = std::min(kMaxAmount, refunds + (d.value().left - d.value().returning));
    }
  }
  const uint64_t held = host.state().nativeHeld();
  const uint64_t keep = std::min(held, std::min(kMaxAmount, owed + refunds));
  auto self = host.readAccount(host.self());
  if (!self) {
    return self.error();
  }
  const ProgramAccount& account = host.state();
  auto rent = host.rentOf(NewAccount{account.program, account.terms, account.onEnd, account.capacity, 0, keep});
  if (!rent) {
    return rent.error();
  }
  const uint64_t needed = mulDiv(rent.value(), rentPeriods, 1, false).value_or(kMaxAmount);
  const uint64_t above = series::rentBalanceOf(self.value());
  const uint64_t fromHeld = needed > above ? std::min(needed - above, held - keep) : 0;
  state.phase = phase;
  state.refundFrom = deposits;
  if (auto wrote = host.writeStorage(kStateKey, 0, state.encode()); !wrote) {
    return wrote.error();
  }
  if (auto set = host.setHeld(keep); !set) {
    return set.error();
  }
  return held - keep - fromHeld;
}

} // namespace

std::string WithdrawArgs::encode() const {
  Writer out;
  out.u8(VERSION).lenBytes(owner.encode()).u64(amount).u64(destination).u8(static_cast<uint8_t>(proof));
  out.u64(leafAmount);
  if (proof == Proof::Statement) {
    out.lenBytes(statement.encode()).raw(other);
  } else {
    out.u64(period).u64(creditedBefore).lenBytes(credits.encode()).raw(content).raw(path.encode());
  }
  return out.take();
}

ResultOrError<WithdrawArgs, RoeErrorBase> WithdrawArgs::decode(std::string_view bytes) {
  Reader in(bytes);
  if (in.u8() != VERSION) {
    return RoeErrorBase("A withdrawal of another version: update needed");
  }
  WithdrawArgs a;
  auto owner = challenge::OwnerProof::decode(in.lenBytes(challenge::OwnerProof::maxBytes()));
  if (!owner) {
    return RoeErrorBase("A withdrawal's authorization does not read: " + owner.error().message);
  }
  a.owner = std::move(owner).value();
  a.amount = in.u64();
  a.destination = in.u64();
  const uint8_t proof = in.u8();
  a.leafAmount = in.u64();
  if (proof == static_cast<uint8_t>(Proof::Statement)) {
    a.proof = Proof::Statement;
    auto statement = Statement::decode(in.lenBytes(kMaxStatementBytes));
    if (!statement) {
      return RoeErrorBase("A withdrawal's statement does not read: " + statement.error().message);
    }
    a.statement = std::move(statement).value();
    a.other = in.raw(kHashBytes);
  } else if (proof == static_cast<uint8_t>(Proof::Leaf)) {
    a.proof = Proof::Leaf;
    a.period = in.u64();
    a.creditedBefore = in.u64();
    auto credits = owned::ListOpening::decode(in.lenBytes(kMaxListOpeningBytes));
    if (!credits) {
      return RoeErrorBase("A withdrawal's credit list does not read: " + credits.error().message);
    }
    a.credits = std::move(credits).value();
    a.content = in.raw(kHashBytes);
    auto path = Path::read(in);
    if (!path) {
      return path.error();
    }
    a.path = std::move(path).value();
  } else {
    return RoeErrorBase("A withdrawal's proof is of no form this version knows");
  }
  if (!in.done()) {
    return RoeErrorBase("A withdrawal does not read");
  }
  return a;
}

std::string ReturnArgs::encode() const {
  Writer out;
  out.u8(VERSION).u64(deposit).u64(keep);
  return out.take();
}

ResultOrError<ReturnArgs, RoeErrorBase> ReturnArgs::decode(std::string_view bytes) {
  Reader in(bytes);
  if (in.u8() != VERSION) {
    return RoeErrorBase("A return of another version: update needed");
  }
  ReturnArgs a;
  a.deposit = in.u64();
  a.keep = in.u64();
  if (!in.done()) {
    return RoeErrorBase("A return does not read");
  }
  return a;
}

std::string PayArgs::encode() const {
  Writer out;
  out.u8(VERSION).u64(payout);
  return out.take();
}

ResultOrError<PayArgs, RoeErrorBase> PayArgs::decode(std::string_view bytes) {
  Reader in(bytes);
  if (in.u8() != VERSION) {
    return RoeErrorBase("A payment of another version: update needed");
  }
  PayArgs a;
  a.payout = in.u64();
  if (!in.done()) {
    return RoeErrorBase("A payment does not read");
  }
  return a;
}

std::string RedirectArgs::encode() const {
  Writer out;
  out.u8(VERSION).u64(payout).u64(destination).lenBytes(key).u64(prevDebited).lenBytes(publicKey).raw(salt);
  out.lenBytes(ids.encode()).lenBytes(signature);
  return out.take();
}

ResultOrError<RedirectArgs, RoeErrorBase> RedirectArgs::decode(std::string_view bytes) {
  Reader in(bytes);
  if (in.u8() != VERSION) {
    return RoeErrorBase("A redirect of another version: update needed");
  }
  RedirectArgs a;
  a.payout = in.u64();
  a.destination = in.u64();
  a.key = in.lenBytes(Leaf::MAX_KEY_BYTES);
  a.prevDebited = in.u64();
  a.publicKey = in.lenBytes(utl::kMlDsaPublicKeyBytes);
  a.salt = in.raw(kHashBytes);
  auto ids = owned::Ids::decode(in.lenBytes(kMaxIdsBytes));
  if (!ids) {
    return ids.error();
  }
  a.ids = std::move(ids).value();
  a.signature = in.lenBytes(kMaxSignatureBytes);
  if (!in.done()) {
    return RoeErrorBase("A redirect does not read");
  }
  return a;
}

std::string DrainArgs::encode() const {
  Writer out;
  out.u8(VERSION).u8(hasGood ? 1 : 0).u64(period).u64(deposits);
  return out.take();
}

ResultOrError<DrainArgs, RoeErrorBase> DrainArgs::decode(std::string_view bytes) {
  Reader in(bytes);
  if (in.u8() != VERSION) {
    return RoeErrorBase("A drain of another version: update needed");
  }
  DrainArgs a;
  const uint8_t hasGood = in.u8();
  a.period = in.u64();
  a.deposits = in.u64();
  if (!in.done() || hasGood > 1) {
    return RoeErrorBase("A drain does not read");
  }
  a.hasGood = hasGood == 1;
  return a;
}

std::string RefundArgs::encode() const {
  Writer out;
  out.u8(VERSION).u64(deposit);
  return out.take();
}

ResultOrError<RefundArgs, RoeErrorBase> RefundArgs::decode(std::string_view bytes) {
  Reader in(bytes);
  if (in.u8() != VERSION) {
    return RoeErrorBase("A refund of another version: update needed");
  }
  RefundArgs a;
  a.deposit = in.u64();
  if (!in.done()) {
    return RoeErrorBase("A refund does not read");
  }
  return a;
}

std::string DepositArgs::encode() const {
  Writer out;
  out.u8(VERSION).raw(reference);
  return out.take();
}

ResultOrError<DepositArgs, RoeErrorBase> DepositArgs::decode(std::string_view bytes) {
  Reader in(bytes);
  if (in.u8() != VERSION) {
    return RoeErrorBase("A deposit of another version: update needed");
  }
  DepositArgs a;
  a.reference = in.raw(kHashBytes);
  if (!in.done()) {
    return RoeErrorBase("A deposit does not read");
  }
  return a;
}

std::string Payout::encode() const {
  Writer out;
  out.u8(static_cast<uint8_t>(status)).u64(amount).u64(destination).raw(debit).u64(period).u64(deposit);
  return out.take();
}

ResultOrError<Payout, RoeErrorBase> Payout::decode(std::string_view bytes) {
  Reader in(bytes);
  Payout p;
  const uint8_t status = in.u8();
  p.amount = in.u64();
  p.destination = in.u64();
  p.debit = in.raw(kHashBytes);
  p.period = in.u64();
  p.deposit = in.u64();
  if (!in.done() || status > static_cast<uint8_t>(PayoutStatus::Cancelled)) {
    return RoeErrorBase("A vault's payout record does not read");
  }
  p.status = static_cast<PayoutStatus>(status);
  return p;
}

ResultOrError<Deposit, RoeErrorBase> depositAt(const ProgramAccount& account, const Terms& terms, const State& state,
                                               uint64_t number) {
  auto bytes = recordAt(account, kDepositsKey, state.deposits, terms.depositsKept, Deposit::BYTES, number);
  if (!bytes) {
    return bytes.error();
  }
  return Deposit::decode(bytes.value());
}

ResultOrError<Payout, RoeErrorBase> payoutAt(const ProgramAccount& account, const Terms& terms, const State& state,
                                             uint64_t number) {
  auto bytes = recordAt(account, kPayoutsKey, state.payouts, terms.payoutsKept, Payout::BYTES, number);
  if (!bytes) {
    return bytes.error();
  }
  return Payout::decode(bytes.value());
}

uint64_t owed(const ProgramAccount& account, const Terms& terms, const State& state) {
  uint64_t owed = 0;
  const uint64_t first = state.payouts > terms.payoutsKept ? state.payouts - terms.payoutsKept : 0;
  for (uint64_t n = first; n < state.payouts; ++n) {
    auto p = payoutAt(account, terms, state, n);
    if (p && p.value().status == PayoutStatus::Owed) {
      owed = std::min(kMaxAmount, owed + p.value().amount);
    }
  }
  return owed;
}

ResultOrError<uint64_t, RoeErrorBase> dueBefore(const ProgramAccount& account, const Terms& terms, const State& state,
                                                uint64_t from, uint64_t periodStart, uint64_t finalitySlots) {
  // Deposits are recorded in slot order: count on while each is final before the period starts.
  uint64_t n = from;
  for (; n < state.deposits; ++n) {
    auto d = depositAt(account, terms, state, n);
    if (!d) {
      return d.error();
    }
    if (d.value().slot >= periodStart || periodStart - d.value().slot <= finalitySlots) {
      break;
    }
  }
  return n;
}

std::string Terms::encode() const {
  Writer out;
  out.u8(VERSION)
      .u64(tokenId)
      .u64(owner)
      .u64(series)
      .u64(bond)
      .raw(seriesTerms)
      .u32(depositsKept)
      .u32(payoutsKept)
      .u64(minDeposit);
  return out.take();
}

ResultOrError<Terms, RoeErrorBase> Terms::decode(std::string_view bytes) {
  Reader in(bytes);
  if (in.u8() != VERSION) {
    return RoeErrorBase("A vault's terms are of another version: update needed");
  }
  Terms t;
  t.tokenId = in.u64();
  t.owner = in.u64();
  t.series = in.u64();
  t.bond = in.u64();
  t.seriesTerms = in.raw(kHashBytes);
  t.depositsKept = in.u32();
  t.payoutsKept = in.u32();
  t.minDeposit = in.u64();
  if (!in.done()) {
    return RoeErrorBase("A vault's terms do not read");
  }
  if (!isTokenId(t.tokenId)) {
    return RoeErrorBase("A vault's terms name no token: " + std::to_string(t.tokenId));
  }
  return t;
}

uint64_t Terms::capacityNeeded() const {
  return vault::capacityNeeded(*this);
}

uint64_t capacityNeeded(const Terms& t) {
  const uint64_t overhead = ProgramAccount::kEntryOverhead;
  return overhead + kStateKey.size() + State::BYTES + overhead + kDepositsKey.size() +
         uint64_t{t.depositsKept} * Deposit::BYTES + overhead + kPayoutsKey.size() +
         uint64_t{t.payoutsKept} * Payout::BYTES;
}

std::string Deposit::encode() const {
  Writer out;
  out.u64(sender).u64(left).u64(returning).u64(slot).raw(reference);
  return out.take();
}

ResultOrError<Deposit, RoeErrorBase> Deposit::decode(std::string_view bytes) {
  Reader in(bytes);
  Deposit d;
  d.sender = in.u64();
  d.left = in.u64();
  d.returning = in.u64();
  d.slot = in.u64();
  d.reference = in.raw(kHashBytes);
  if (!in.done() || d.returning > d.left) {
    return RoeErrorBase("A vault's deposit record does not read");
  }
  return d;
}

ResultOrError<State, RoeErrorBase> State::read(const ProgramAccount& account) {
  const auto it = account.storage.find(std::string(kStateKey));
  if (it == account.storage.end()) {
    return State{}; // nothing recorded yet
  }
  Reader in(it->second);
  State s;
  s.deposits = in.u64();
  s.payouts = in.u64();
  const uint8_t phase = in.u8();
  s.refundFrom = in.u64();
  if (!in.done() || phase > static_cast<uint8_t>(Phase::Closed)) {
    return RoeErrorBase("A vault's state does not read");
  }
  s.phase = static_cast<Phase>(phase);
  return s;
}

std::string State::encode() const {
  Writer out;
  out.u64(deposits).u64(payouts).u8(static_cast<uint8_t>(phase)).u64(refundFrom);
  return out.take();
}

Roe<void> Program::checkCreate(const Creation& creation) const {
  auto decoded = Terms::decode(creation.account.terms);
  if (!decoded) {
    return refused(decoded.error().message);
  }
  const Terms& t = decoded.value();
  if (t.encode() != creation.account.terms) {
    return refused("A vault's terms do not read");
  }
  if (t.owner != creation.creator) {
    return refused("A vault is made by its owner");
  }
  // Its money is others': if it ends, it goes nowhere anyone chose (PG029, PG035).
  if (creation.account.onEnd != AccountIds::ID_RECYCLE) {
    return refused("A vault's balances go to the recycle account if it ends");
  }
  // Money comes in only as deposits, each recorded; what it is made with pays its rent.
  if (creation.account.held != 0) {
    return refused("A vault is made holding nothing: money comes in as deposits");
  }
  if (!isUserId(t.series) || !isUserId(t.bond) || t.series == t.bond || t.series == creation.accountId ||
      t.bond == creation.accountId) {
    return refused("A vault backs a series account and its bond, other accounts than itself");
  }
  if (t.depositsKept == 0 || t.depositsKept > Terms::MAX_KEPT || t.payoutsKept == 0 ||
      t.payoutsKept > Terms::MAX_KEPT) {
    return refused("A vault keeps 1 to " + std::to_string(Terms::MAX_KEPT) + " deposit records and payouts");
  }
  auto params = paramsOf<Params>(creation.network, BuiltIn::VAULT);
  if (!params) {
    return params.error();
  }
  if (t.minDeposit < params.value().minDeposit || t.minDeposit > kMaxAmount) {
    return refused("A vault's least deposit is at least " + std::to_string(params.value().minDeposit) +
                   " on this network");
  }
  if (creation.account.capacity < capacityNeeded(t)) {
    return refused("A vault needs a capacity of " + std::to_string(capacityNeeded(t)) + " bytes");
  }

  // The series comes first, its owner's, naming this vault and the bond, with the terms the vault
  // binds; the bond comes last and checks the rest (PG047).
  if (!creation.readAccount) {
    return refused("A vault's creation reads its series, and nothing reads accounts here");
  }
  auto account = creation.readAccount(t.series);
  if (!account || !account.value().program || account.value().program->program != BuiltIn::SERIES) {
    return refused("The vault's series " + std::to_string(t.series) + " is not there");
  }
  auto terms = series::Terms::decode(account.value().program->terms);
  if (!terms || terms.value().vault != creation.accountId || terms.value().bond != t.bond) {
    return refused("Series " + std::to_string(t.series) + " names another vault or bond");
  }
  if (terms.value().owner != t.owner) {
    return refused("Series " + std::to_string(t.series) + " has another owner than the vault");
  }
  if (series::termsHash(account.value().program->terms) != t.seriesTerms) {
    return refused("Series " + std::to_string(t.series) + " is not the one the vault was made for");
  }
  // One token per set (PG052): the vault holds what the series counts.
  if (terms.value().tokenId != t.tokenId) {
    return refused("Series " + std::to_string(t.series) + " is of another token than the vault");
  }
  if (!tokenTaken(t.tokenId)) {
    return refused("A vault's token is not taken under the rules in force: " + std::to_string(t.tokenId));
  }
  return {};
}

std::optional<uint64_t> Program::tokenOf(std::string_view terms) const {
  auto decoded = Terms::decode(terms);
  return decoded ? std::optional<uint64_t>(decoded.value().tokenId) : std::nullopt;
}

Roe<void> Program::call(Host& host, uint16_t method, std::string_view args) const {
  switch (method) {
    case M_DEPOSIT:
      return deposit(host, args);
    case M_WITHDRAW:
      return withdraw(host, args);
    case M_RETURN:
      return giveBack(host, args);
    case M_PAY:
      return pay(host, args);
    case M_REDIRECT:
      return redirect(host, args);
    case M_DRAIN:
      return drain(host, args);
    case M_REFUND:
      return refund(host, args);
    case M_CLOSE:
      return close(host, args);
    default:
      return refused("A vault has no method " + std::to_string(method));
  }
}

Roe<void> Program::deposit(Host& host, std::string_view args) const {
  const ProgramAccount& account = host.state();
  auto terms = Terms::decode(account.terms);
  if (!terms) {
    return refused(terms.error().message);
  }
  const Terms& t = terms.value();
  auto decoded = DepositArgs::decode(args);
  if (!decoded) {
    return refused(decoded.error().message);
  }
  auto read = readState(account);
  if (!read) {
    return read.error();
  }
  State state = read.value();
  if (state.phase != Phase::Open) {
    return refused("The vault takes no deposit: it was drained or closed");
  }
  const uint64_t value = host.value();
  if (value < t.minDeposit) {
    return refused("A deposit is at least " + std::to_string(t.minDeposit));
  }
  // Its bond is there, naming it, and open: after a slash the vault takes nothing until the drain (PG047).
  auto bond = readBond(host, t);
  if (!bond) {
    return bond.error();
  }
  if (bond.value().state.status != bond::Status::Open) {
    return refused("The vault's bond was slashed or released: it takes no deposit");
  }
  // Its series can still credit it.
  auto series = readSeries(host, t);
  if (!series) {
    return series.error();
  }
  const uint64_t slot = host.now().slot;
  const series::Standing standing = series::standing(series.value().terms, series.value().state, slot);
  if (standing == series::Standing::Closed || standing == series::Standing::Missed) {
    return refused("The vault's series commits no more: nothing would credit a deposit");
  }
  // A full ring drops its oldest record only once nothing can still name it.
  const uint64_t number = state.deposits;
  if (number >= t.depositsKept) {
    auto oldest = depositAt(account, t, state, number - t.depositsKept);
    if (!oldest) {
      return refused(oldest.error().message);
    }
    if (auto ok = checkDroppable(oldest.value(), number - t.depositsKept, series.value(), bond.value(), slot); !ok) {
      return ok;
    }
  }
  const Deposit record{host.caller(), value, 0, slot, decoded.value().reference};
  if (auto wrote = host.writeStorage(kDepositsKey, (number % t.depositsKept) * Deposit::BYTES, record.encode());
      !wrote) {
    return wrote;
  }
  state.deposits = number + 1;
  if (auto wrote = host.writeStorage(kStateKey, 0, state.encode()); !wrote) {
    return wrote;
  }
  // The deposit came with the call (PG023): all of it is held.
  return host.setHeld(account.nativeHeld() + value);
}

Roe<void> Program::withdraw(Host& host, std::string_view args) const {
  const ProgramAccount& account = host.state();
  auto terms = Terms::decode(account.terms);
  if (!terms) {
    return refused(terms.error().message);
  }
  const Terms& t = terms.value();
  auto decoded = WithdrawArgs::decode(args);
  if (!decoded) {
    return refused(decoded.error().message);
  }
  const WithdrawArgs& a = decoded.value();
  const Authorization& auth = a.owner.authorization;
  auto read = readState(account);
  if (!read) {
    return read.error();
  }
  State state = read.value();
  auto live = readLive(host, t, state);
  if (!live) {
    return live.error();
  }
  const SeriesView& series = live.value().series;
  const BondView& bond = live.value().bond;

  // A claimable leaf's owner asked for exactly this payout, inside what it signed (§ 9.6).
  if (auth.key.empty() || static_cast<uint8_t>(auth.key.front()) != Leaf::KIND_CLAIM) {
    return refused(
        "A withdrawal lowers a claimable leaf: a hold pays out from the leaf its capture or release credits");
  }
  if (a.amount == 0 || a.amount > auth.decrease) {
    return refused("A withdrawal is 1 to the authorization's decrease, " + std::to_string(auth.decrease));
  }
  if (auth.purpose != payoutPurpose(host.self(), a.amount, a.destination)) {
    return refused("The authorization is not for this payout");
  }
  if (!host.readAccount(a.destination)) {
    return refused("The destination " + std::to_string(a.destination) + " is not there");
  }

  // The leaf was lowered by it, in a period the series keeps: the debit's period is the key's (PG040).
  std::optional<series::Kept> period;
  if (a.proof == WithdrawArgs::Proof::Statement) {
    const Statement& s = a.statement;
    if (s.domain != series.terms.domain) {
      return refused("The statement is not of the series' domain");
    }
    bool dropped = false;
    period = coveringOf(series.state, s.sequence, &dropped);
    if (!period) {
      return refused(dropped ? "Statement " + std::to_string(s.sequence) + "'s period has left the series' ring"
                             : "Statement " + std::to_string(s.sequence) +
                                   " is not committed yet: withdraw once a commitment covers it");
    }
    if (a.other.size() != kHashBytes ||
        s.contentHash != Leaf::leafStatementHash(auth.key, a.leafAmount, auth.debitedAfter(), auth.id(), a.other)) {
      return refused("The statement does not name the leaf as lowered by this authorization");
    }
    if (bond.terms.signerOf(s) == nullptr) {
      return refused("The statement is not signed by one of the bond's keys");
    }
  } else {
    for (const series::Kept& k : series.state.kept) {
      if (k.period == a.period) {
        period = k;
      }
    }
    if (!period) {
      return refused("Period " + std::to_string(a.period) + " is not one the series keeps");
    }
    bond::OpenedLeaf leaf;
    leaf.period = a.period;
    leaf.key = auth.key;
    leaf.amount = a.leafAmount;
    leaf.debited = auth.debitedAfter();
    leaf.lastAuth = auth.id();
    leaf.creditedBefore = a.creditedBefore;
    leaf.credits = a.credits;
    leaf.content = a.content;
    leaf.path = a.path;
    if (auto ok = bond::checkOpened(series.state, leaf); !ok) {
      return refused("The leaf, lowered by this authorization, is not in period " + std::to_string(a.period) +
                     "'s commitment");
    }
  }
  const auto start = series.terms.startOf(period->period);
  if (!start) {
    return refused("The period is out of range");
  }
  if (auto owner = challenge::checkOwner(a.owner, t.series, series.terms.domain, *start); !owner) {
    return refused(owner.error().message);
  }

  // One payout a debit: its record stays while a proof of it can still be shown.
  const std::string debit = debitOf(auth.key, auth.prevDebited);
  const uint64_t first = state.payouts > t.payoutsKept ? state.payouts - t.payoutsKept : 0;
  for (uint64_t n = first; n < state.payouts; ++n) {
    auto p = payoutAt(account, t, state, n);
    if (p && p.value().deposit == 0 && p.value().debit == debit) {
      return refused("This debit was withdrawn already, as payout " + std::to_string(n));
    }
  }
  const Payout payout{PayoutStatus::Owed, a.amount, a.destination, debit, period->period, 0};
  return recordPayout(host, t, state, series.state, payout);
}

Roe<void> Program::giveBack(Host& host, std::string_view args) const {
  const ProgramAccount& account = host.state();
  auto terms = Terms::decode(account.terms);
  if (!terms) {
    return refused(terms.error().message);
  }
  const Terms& t = terms.value();
  auto decoded = ReturnArgs::decode(args);
  if (!decoded) {
    return refused(decoded.error().message);
  }
  const ReturnArgs& a = decoded.value();
  if (host.caller() != t.owner) {
    return refused("Only the vault's owner returns a deposit");
  }
  auto read = readState(account);
  if (!read) {
    return read.error();
  }
  State state = read.value();
  auto live = readLive(host, t, state);
  if (!live) {
    return live.error();
  }
  const SeriesView& series = live.value().series;
  const series::Standing standing = series::standing(series.terms, series.state, host.now().slot);
  if (standing == series::Standing::Closed || standing == series::Standing::Missed) {
    return refused("The vault's series commits no more: no commitment would cover a return");
  }
  auto d = depositAt(account, t, state, a.deposit);
  if (!d) {
    return refused(d.error().message);
  }
  Deposit deposit = d.value();
  const uint64_t open = deposit.left - deposit.returning;
  if (a.keep >= open) {
    return refused("Deposit " + std::to_string(a.deposit) + " has " + std::to_string(open) + " not returned: keeping " +
                   std::to_string(a.keep) + " returns nothing");
  }
  const uint64_t amount = open - a.keep;
  deposit.returning += amount;
  if (auto wrote = writeDeposit(host, t, a.deposit, deposit); !wrote) {
    return wrote;
  }
  // Covered by the next commitment, whose cover counts it: money both credited and returned leaves it short.
  const Payout payout{PayoutStatus::Owed, amount, deposit.sender, owned::zeros(), series.state.next, a.deposit + 1};
  return recordPayout(host, t, state, series.state, payout);
}

Roe<void> Program::pay(Host& host, std::string_view args) const {
  const ProgramAccount& account = host.state();
  auto terms = Terms::decode(account.terms);
  if (!terms) {
    return refused(terms.error().message);
  }
  const Terms& t = terms.value();
  auto decoded = PayArgs::decode(args);
  if (!decoded) {
    return refused(decoded.error().message);
  }
  const uint64_t number = decoded.value().payout;
  auto read = readState(account);
  if (!read) {
    return read.error();
  }
  const State state = read.value();
  auto p = payoutAt(account, t, state, number);
  if (!p) {
    return refused(p.error().message);
  }
  Payout payout = p.value();
  if (payout.status != PayoutStatus::Owed) {
    return refused("Payout " + std::to_string(number) + " is not owed");
  }
  // After a drain or a close every window has passed: what is still owed is payable (PG047 (4)).
  if (state.phase == Phase::Open) {
    auto live = readLive(host, t, state);
    if (!live) {
      return live.error();
    }
    const SeriesView& series = live.value().series;
    const BondView& bond = live.value().bond;
    const uint64_t slot = host.now().slot;
    const series::Standing standing = series::standing(series.terms, series.state, slot);
    if (standing != series::Standing::Current && standing != series::Standing::Closed) {
      return refused("Payouts wait while the vault's series is " + std::string(series::toString(standing)));
    }
    // Its period's commitment has stood the check window, and no timely challenge that could move the
    // last good commitment behind it is open (PG047 (7)).
    const series::State& ss = series.state;
    if (payout.period >= ss.next || ss.kept.empty()) {
      return refused("Payout " + std::to_string(number) + " waits for period " + std::to_string(payout.period) +
                     "'s commitment");
    }
    // One the ring dropped was made before the ring's oldest, and by its own grace's end.
    uint64_t made = ss.kept.front().slot;
    if (const auto kept = std::find_if(ss.kept.begin(), ss.kept.end(),
                                       [&](const series::Kept& k) { return k.period == payout.period; });
        kept != ss.kept.end()) {
      made = kept->slot;
    } else if (const auto graceEnd = series.terms.graceEndOf(payout.period)) {
      made = std::min(made, *graceEnd);
    }
    if (slot <= made + bond.terms.checkWindowSlots) {
      return refused("Payout " + std::to_string(number) + "'s commitment stands its check window to slot " +
                     std::to_string(made + bond.terms.checkWindowSlots));
    }
    if (bond.lowestTimely && *bond.lowestTimely <= payout.period) {
      return refused("Payout " + std::to_string(number) + " waits: a timely challenge of period " +
                     std::to_string(*bond.lowestTimely) + " is open");
    }
  }
  if (payout.deposit > 0) {
    auto d = depositAt(account, t, state, payout.deposit - 1);
    if (!d) {
      return refused(d.error().message);
    }
    Deposit deposit = d.value();
    deposit.left -= payout.amount;
    deposit.returning -= payout.amount;
    if (auto wrote = writeDeposit(host, t, payout.deposit - 1, deposit); !wrote) {
      return wrote;
    }
  }
  payout.status = PayoutStatus::Paid;
  if (auto wrote = writePayout(host, t, number, payout); !wrote) {
    return wrote;
  }
  if (account.nativeHeld() < payout.amount) {
    return refused("The vault holds less than payout " + std::to_string(number));
  }
  if (auto held = host.setHeld(account.nativeHeld() - payout.amount); !held) {
    return held;
  }
  // A destination the ledger refuses leaves the payout owed, the others unblocked (§ 9.6).
  return host.transfer(payout.destination, kNative, payout.amount);
}

Roe<void> Program::redirect(Host& host, std::string_view args) const {
  const ProgramAccount& account = host.state();
  auto terms = Terms::decode(account.terms);
  if (!terms) {
    return refused(terms.error().message);
  }
  const Terms& t = terms.value();
  auto decoded = RedirectArgs::decode(args);
  if (!decoded) {
    return refused(decoded.error().message);
  }
  const RedirectArgs& a = decoded.value();
  auto read = readState(account);
  if (!read) {
    return read.error();
  }
  auto p = payoutAt(account, t, read.value(), a.payout);
  if (!p) {
    return refused(p.error().message);
  }
  Payout payout = p.value();
  if (payout.status != PayoutStatus::Owed || payout.deposit != 0) {
    return refused("Payout " + std::to_string(a.payout) + " is not an owed withdrawal");
  }
  if (debitOf(a.key, a.prevDebited) != payout.debit) {
    return refused("Payout " + std::to_string(a.payout) + " pays another debit");
  }
  // The leaf's owner: a claimable leaf's, whatever the period (withdrawals lower only those).
  if (a.ids.kind != Leaf::KIND_CLAIM || a.salt.size() != kHashBytes || a.ids.keyFor(a.salt) != a.key ||
      !a.ids.ownedBy(a.publicKey, 0)) {
    return refused("The key does not own the payout's leaf");
  }
  if (!owned::verifyTyped(a.publicKey,
                          redirectBytes(host.self(), a.key, a.prevDebited, payout.destination, a.destination),
                          a.signature)) {
    return refused("The redirect's signature does not verify");
  }
  if (!host.readAccount(a.destination)) {
    return refused("The destination " + std::to_string(a.destination) + " is not there");
  }
  payout.destination = a.destination;
  return writePayout(host, t, a.payout, payout);
}

Roe<void> Program::drain(Host& host, std::string_view args) const {
  const ProgramAccount& account = host.state();
  auto terms = Terms::decode(account.terms);
  if (!terms) {
    return refused(terms.error().message);
  }
  const Terms& t = terms.value();
  if (host.caller() != t.bond) {
    return refused("Only the vault's bond drains it, as it settles");
  }
  auto decoded = DrainArgs::decode(args);
  if (!decoded) {
    return refused(decoded.error().message);
  }
  const DrainArgs& a = decoded.value();
  auto read = readState(account);
  if (!read) {
    return read.error();
  }
  State state = read.value();
  if (state.phase != Phase::Open) {
    return {}; // closed before the slash: what it held went out then
  }
  auto bond = readBond(host, t);
  if (!bond) {
    return bond.error();
  }
  auto free = cut(host, t, state, a.hasGood ? std::optional<uint64_t>(a.period) : std::nullopt, a.deposits,
                  bond.value().terms.rentPeriods, Phase::Drained);
  if (!free) {
    return refused(free.error().message);
  }
  // The rest is the good tree's: the bond pays it into the distributions with what is left of its stake.
  return free.value() > 0 ? host.transfer(t.bond, kNative, free.value()) : Roe<void>{};
}

Roe<void> Program::refund(Host& host, std::string_view args) const {
  const ProgramAccount& account = host.state();
  auto terms = Terms::decode(account.terms);
  if (!terms) {
    return refused(terms.error().message);
  }
  const Terms& t = terms.value();
  auto decoded = RefundArgs::decode(args);
  if (!decoded) {
    return refused(decoded.error().message);
  }
  const uint64_t number = decoded.value().deposit;
  auto read = readState(account);
  if (!read) {
    return read.error();
  }
  const State& state = read.value();
  if (state.phase == Phase::Open) {
    return refused("A deposit is refunded only once the vault is drained or closed");
  }
  if (number < state.refundFrom) {
    return refused("Deposit " + std::to_string(number) + " was credited: its money is in the leaves");
  }
  auto d = depositAt(account, t, state, number);
  if (!d) {
    return refused(d.error().message);
  }
  Deposit deposit = d.value();
  const uint64_t amount = deposit.left - deposit.returning;
  if (amount == 0) {
    return refused("Deposit " + std::to_string(number) + " has nothing left to refund");
  }
  deposit.left = deposit.returning;
  if (auto wrote = writeDeposit(host, t, number, deposit); !wrote) {
    return wrote;
  }
  if (account.nativeHeld() < amount) {
    return refused("The vault holds less than deposit " + std::to_string(number) + " has left");
  }
  if (auto held = host.setHeld(account.nativeHeld() - amount); !held) {
    return held;
  }
  return host.transfer(deposit.sender, kNative, amount);
}

Roe<void> Program::close(Host& host, std::string_view args) const {
  const ProgramAccount& account = host.state();
  auto terms = Terms::decode(account.terms);
  if (!terms) {
    return refused(terms.error().message);
  }
  const Terms& t = terms.value();
  auto decoded = bond::Settlement::decode(args);
  if (!decoded) {
    return refused(decoded.error().message);
  }
  auto read = readState(account);
  if (!read) {
    return read.error();
  }
  State state = read.value();
  auto live = readLive(host, t, state);
  if (!live) {
    return live.error();
  }
  const SeriesView& series = live.value().series;
  const BondView& bond = live.value().bond;
  if (!series.state.ended || series.state.kept.empty()) {
    return refused("The vault's series has made no final commitment");
  }
  // The final commitment has stood the release delay and its check window, with nothing open against it.
  const series::Kept& final = series.state.kept.back();
  const uint64_t slot = host.now().slot;
  const uint64_t wait = std::max(bond.terms.releaseDelaySlots, bond.terms.checkWindowSlots + 1);
  if (slot < final.slot || slot - final.slot < wait) {
    return refused("The vault closes from slot " + std::to_string(final.slot + wait));
  }
  if (bond.state.openChallenges > 0) {
    return refused("The vault's bond has " + std::to_string(bond.state.openChallenges) + " challenge(s) open");
  }
  auto free = cut(host, t, state, final.period, final.deposits, bond.terms.rentPeriods, Phase::Closed);
  if (!free) {
    return refused(free.error().message);
  }
  if (free.value() == 0) {
    return {};
  }
  // As a settlement over the final commitment, the vault making the distributions itself. Nothing pays the owner.
  if (final.total == 0) {
    return host.transfer(AccountIds::ID_RECYCLE, kNative, free.value());
  }
  return bond::distribute(host, bond.terms.rentPeriods, final, decoded.value().shards, free.value(), t.tokenId);
}

Lines Program::describeCall(uint16_t method, std::string_view args, const AmountText& amount) const {
  if (method == M_DEPOSIT) {
    auto read = DepositArgs::decode(args);
    if (!read) {
      return {};
    }
    return {{"Method", "deposit"}, {"Reference", hexOf(read.value().reference)}};
  }
  if (method == M_WITHDRAW) {
    auto read = WithdrawArgs::decode(args);
    if (!read) {
      return {};
    }
    const WithdrawArgs& a = read.value();
    return {{"Method", "withdraw"},
            {"Amount", amount(a.amount, kNative)},
            {"Destination", std::to_string(a.destination)},
            {"Proof", a.proof == WithdrawArgs::Proof::Statement ? "statement " + std::to_string(a.statement.sequence)
                                                                : "the leaf in period " + std::to_string(a.period)}};
  }
  if (method == M_RETURN) {
    auto read = ReturnArgs::decode(args);
    if (!read) {
      return {};
    }
    return {{"Method", "return"},
            {"Deposit", std::to_string(read.value().deposit)},
            {"Keep", amount(read.value().keep, kNative)}};
  }
  if (method == M_PAY) {
    auto read = PayArgs::decode(args);
    if (!read) {
      return {};
    }
    return {{"Method", "pay"}, {"Payout", std::to_string(read.value().payout)}};
  }
  if (method == M_DRAIN) {
    auto read = DrainArgs::decode(args);
    if (!read) {
      return {};
    }
    const DrainArgs& a = read.value();
    return {{"Method", "drain"},
            {"Last good commitment", a.hasGood ? "period " + std::to_string(a.period) : "none"},
            {"Deposits it counted", std::to_string(a.deposits)}};
  }
  if (method == M_REFUND) {
    auto read = RefundArgs::decode(args);
    if (!read) {
      return {};
    }
    return {{"Method", "refund"}, {"Deposit", std::to_string(read.value().deposit)}};
  }
  if (method == M_CLOSE) {
    return {{"Method", "close"}};
  }
  if (method == M_REDIRECT) {
    auto read = RedirectArgs::decode(args);
    if (!read) {
      return {};
    }
    return {{"Method", "redirect"},
            {"Payout", std::to_string(read.value().payout)},
            {"Destination", std::to_string(read.value().destination)}};
  }
  return {};
}

std::string Params::encode() const {
  Writer out;
  out.u8(VERSION).u64(minDeposit);
  return out.take();
}

Roe<Params> Params::decode(std::string_view bytes) {
  Reader in(bytes);
  if (in.u8() != VERSION) {
    return refused("The vault's parameters are of another version: update needed");
  }
  Params p;
  p.minDeposit = in.u64();
  if (!in.done()) {
    return refused("The vault's parameters do not read");
  }
  return p;
}

Roe<void> Params::check() const {
  if (minDeposit < 1 || minDeposit > kMaxAmount) {
    return refused("A vault's least deposit is 1 to " + std::to_string(kMaxAmount));
  }
  return {};
}

Lines Params::describe(const AmountText& amount) const {
  return {{"A vault's least deposit, least", amount(minDeposit, kNative)}};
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
  return "vault";
}

Lines Program::describeTerms(std::string_view terms, const AmountText& amount) const {
  auto read = Terms::decode(terms);
  if (!read) {
    return {};
  }
  const Terms& t = read.value();
  return {{"Owner", std::to_string(t.owner)},
          {"Series", std::to_string(t.series)},
          {"Bond", std::to_string(t.bond)},
          {"Series' terms (hash)", hexOf(t.seriesTerms)},
          {"Deposit records kept", std::to_string(t.depositsKept)},
          {"Payouts kept", std::to_string(t.payoutsKept)},
          {"Least deposit", amount(t.minDeposit, kNative)}};
}

Lines Program::describeState(const ProgramAccount& account, const AmountText& amount) const {
  auto read = State::read(account);
  if (!read) {
    return {};
  }
  const State& s = read.value();
  const char* phase = s.phase == Phase::Open ? "open" : s.phase == Phase::Drained ? "drained" : "closed";
  Lines lines{{"Phase", phase},
              {"Deposits recorded", std::to_string(s.deposits)},
              {"Payouts recorded", std::to_string(s.payouts)},
              {"Held", amount(account.nativeHeld(), kNative)}};
  if (s.phase != Phase::Open) {
    lines.emplace_back("Refunded from deposit", std::to_string(s.refundFrom));
  }
  return lines;
}

} // namespace pp::ledger::program::vault
