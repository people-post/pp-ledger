#include "ledger/program/Vault.h"

#include "ledger/program/Bond.h"
#include "ledger/program/BuiltIn.h"
#include "ledger/program/Bytes.h"
#include "ledger/program/Series.h"

#include <algorithm>
#include <optional>

namespace pp::ledger::program::vault {

namespace {

constexpr size_t kHashBytes = 32;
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

} // namespace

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

std::string depositReference(std::string_view accountId, std::string_view refNonce) {
  return taggedHash("pp-ledger/deposit-ref/v1", std::string(accountId) + std::string(refNonce));
}

std::string Payout::encode() const {
  Writer out;
  out.u8(static_cast<uint8_t>(status)).u64(sequence).u64(amount).u64(destination).raw(debit).u64(period).u64(deposit);
  return out.take();
}

ResultOrError<Payout, RoeErrorBase> Payout::decode(std::string_view bytes) {
  Reader in(bytes);
  Payout p;
  const uint8_t status = in.u8();
  p.sequence = in.u64();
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

uint64_t owedThrough(const ProgramAccount& account, const Terms& terms, const State& state, uint64_t sequence) {
  uint64_t owed = 0;
  const uint64_t first = state.payouts > terms.payoutsKept ? state.payouts - terms.payoutsKept : 0;
  for (uint64_t n = first; n < state.payouts; ++n) {
    auto p = payoutAt(account, terms, state, n);
    if (p && p.value().status == PayoutStatus::Owed && p.value().sequence <= sequence) {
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
  out.u8(VERSION).u64(owner).u64(series).u64(bond).raw(seriesTerms).u32(depositsKept).u32(payoutsKept).u64(minDeposit);
  return out.take();
}

ResultOrError<Terms, RoeErrorBase> Terms::decode(std::string_view bytes) {
  Reader in(bytes);
  if (in.u8() != VERSION) {
    return RoeErrorBase("A vault's terms are of another version: update needed");
  }
  Terms t;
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
  if (!in.done() || phase > static_cast<uint8_t>(Phase::Closed)) {
    return RoeErrorBase("A vault's state does not read");
  }
  s.phase = static_cast<Phase>(phase);
  return s;
}

std::string State::encode() const {
  Writer out;
  out.u64(deposits).u64(payouts).u8(static_cast<uint8_t>(phase));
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
  return {};
}

Roe<void> Program::call(Host& host, uint16_t method, std::string_view args) const {
  switch (method) {
    case M_DEPOSIT:
      return deposit(host, args);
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
  return host.setHeld(account.held + value);
}

Lines Program::describeCall(uint16_t method, std::string_view args) const {
  if (method == M_DEPOSIT) {
    auto read = DepositArgs::decode(args);
    if (!read) {
      return {};
    }
    return {{"Method", "deposit"}, {"Reference", hexOf(read.value().reference)}};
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

Lines Params::describe() const {
  return {{"A vault's least deposit, least", std::to_string(minDeposit)}};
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
  return "vault";
}

Lines Program::describeTerms(std::string_view terms) const {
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
          {"Least deposit", std::to_string(t.minDeposit)}};
}

Lines Program::describeState(const ProgramAccount& account) const {
  auto read = State::read(account);
  if (!read) {
    return {};
  }
  const State& s = read.value();
  const char* phase = s.phase == Phase::Open ? "open" : s.phase == Phase::Drained ? "drained" : "closed";
  return {{"Phase", phase},
          {"Deposits recorded", std::to_string(s.deposits)},
          {"Payouts recorded", std::to_string(s.payouts)},
          {"Held", std::to_string(account.held)}};
}

} // namespace pp::ledger::program::vault
