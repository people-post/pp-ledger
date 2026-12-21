#include "ledger/program/Vault.h"

#include "ledger/program/BuiltIn.h"
#include "ledger/program/Bytes.h"
#include "ledger/program/Series.h"

namespace pp::ledger::program::vault {

namespace {

constexpr size_t kHashBytes = 32;
constexpr std::string_view kStateKey = "state";
constexpr std::string_view kDepositsKey = "deposits";
constexpr std::string_view kPayoutsKey = "payouts";
/** A payout record (step 5 of pg6 fills it in): state, covering sequence, amount, destination, the debit's hash, period, deposit. */
constexpr uint64_t kPayoutBytes = 1 + 8 + 8 + 8 + 32 + 8 + 8;

Error refused(const std::string& why) {
  return Error(why);
}

bool isUserId(uint64_t id) {
  return id >= AccountIds::ID_FIRST_USER && id < AccountIds::ID_LIMIT;
}

} // namespace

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
         uint64_t{t.payoutsKept} * kPayoutBytes;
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

Roe<void> Program::call(Host&, uint16_t method, std::string_view) const {
  return refused("A vault has no method " + std::to_string(method));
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
