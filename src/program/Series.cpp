#include "ledger/program/Series.h"

#include "ledger/program/Bond.h"
#include "ledger/program/BuiltIn.h"
#include "ledger/program/Bytes.h"
#include "ledger/program/Distribution.h"
#include "ledger/program/Statement.h"
#include "ledger/program/Tree.h"
#include "ledger/program/Vault.h"

#include <algorithm>
#include <limits>

namespace pp::ledger::program::series {

std::string termsHash(std::string_view terms) {
  return taggedHash("pp-ledger/series-terms/v1", terms);
}

namespace {

constexpr size_t kHashBytes = 32;
/** Any one span of slots a series states: about 35 000 years of 1 s slots. */
constexpr uint64_t kMaxSlots = uint64_t{1} << 40;
constexpr uint64_t kSecondsPerDay = 86'400;
constexpr uint32_t kPartsPerWhole = 10'000;
constexpr std::string_view kStateKey = "state";
constexpr std::string_view kRingKey = "ring";
constexpr uint64_t kStateBytes = 8 + 1 + 8;

Error refused(const std::string& why) {
  return Error(why);
}

std::optional<uint64_t> add(uint64_t a, uint64_t b) {
  if (b > std::numeric_limits<uint64_t>::max() - a) {
    return std::nullopt;
  }
  return a + b;
}

std::optional<uint64_t> mulDivUp(uint64_t a, uint64_t b, uint64_t c) {
  return mulDiv(a, b, c, true);
}

} // namespace

std::string Kept::encode() const {
  Writer out;
  out.u64(period).raw(root).u64(total).u8(depth).u64(lastSequence).u64(deposits).u64(height).u64(slot);
  return out.take();
}

ResultOrError<Kept, RoeErrorBase> Kept::decode(std::string_view bytes) {
  Reader in(bytes);
  Kept k;
  k.period = in.u64();
  k.root = in.raw(kHashBytes);
  k.total = in.u64();
  k.depth = in.u8();
  k.lastSequence = in.u64();
  k.deposits = in.u64();
  k.height = in.u64();
  k.slot = in.u64();
  if (!in.done()) {
    return RoeErrorBase("A commitment does not read");
  }
  return k;
}

std::string Terms::encode() const {
  Writer out;
  out.u8(VERSION)
      .u64(owner)
      .u64(startSlot)
      .u64(periodSlots)
      .u64(deadlineSlots)
      .u64(graceSlots)
      .u32(kept)
      .lenUtf8(domain)
      .u64(bond)
      .u32(lateFee)
      .u32(coverRatio)
      .u64(vault);
  return out.take();
}

ResultOrError<Terms, RoeErrorBase> Terms::decode(std::string_view bytes) {
  Reader in(bytes);
  if (in.u8() != VERSION) {
    return RoeErrorBase("A series' terms are of another version: update needed");
  }
  Terms t;
  t.owner = in.u64();
  t.startSlot = in.u64();
  t.periodSlots = in.u64();
  t.deadlineSlots = in.u64();
  t.graceSlots = in.u64();
  t.kept = in.u32();
  t.domain = in.lenUtf8(Statement::MAX_DOMAIN_BYTES);
  t.bond = in.u64();
  t.lateFee = in.u32();
  t.coverRatio = in.u32();
  t.vault = in.u64();
  if (!in.done()) {
    return RoeErrorBase("A series' terms do not read");
  }
  return t;
}

std::optional<uint64_t> Terms::endOf(uint64_t period) const {
  if (periodSlots == 0 || period >= kMaxSlots) {
    return std::nullopt;
  }
  const auto span = mulDivUp(period + 1, periodSlots, 1);
  return span ? add(startSlot, *span) : std::nullopt;
}

std::optional<uint64_t> Terms::startOf(uint64_t period) const {
  return period == 0 ? std::optional<uint64_t>(startSlot) : endOf(period - 1);
}

std::optional<uint64_t> Terms::deadlineOf(uint64_t period) const {
  const auto end = endOf(period);
  return end ? add(*end, deadlineSlots) : std::nullopt;
}

std::optional<uint64_t> Terms::graceEndOf(uint64_t period) const {
  const auto deadline = deadlineOf(period);
  return deadline ? add(*deadline, graceSlots) : std::nullopt;
}

uint64_t Terms::capacityNeeded(uint32_t maxPledges) const {
  const uint64_t state = ProgramAccount::kEntryOverhead + kStateKey.size() + kStateBytes;
  const uint64_t ring = ProgramAccount::kEntryOverhead + kRingKey.size() + uint64_t{kept} * Kept::BYTES;
  const uint64_t pledges = coverRatio > 0 ? uint64_t{maxPledges} * ProgramAccount::kPledgeBytes : 0;
  return state + ring + pledges;
}

std::string Commit::encode() const {
  Writer out;
  out.u8(VERSION).raw(root).u64(total).u8(depth).u64(lastSequence).u8(final ? 1 : 0).u64(deposits);
  return out.take();
}

ResultOrError<Commit, RoeErrorBase> Commit::decode(std::string_view bytes) {
  Reader in(bytes);
  if (in.u8() != VERSION) {
    return RoeErrorBase("A commitment of another version: update needed");
  }
  Commit c;
  c.root = in.raw(kHashBytes);
  c.total = in.u64();
  c.depth = in.u8();
  c.lastSequence = in.u64();
  const uint8_t final = in.u8();
  c.deposits = in.u64();
  if (!in.done() || final > 1) {
    return RoeErrorBase("A commitment does not read");
  }
  c.final = final == 1;
  if (c.total > kMaxAmount) {
    return RoeErrorBase("A commitment's total is out of range");
  }
  if (c.depth > Path::MAX_DEPTH) {
    return RoeErrorBase("A commitment's tree is deeper than any tree");
  }
  return c;
}

ResultOrError<State, RoeErrorBase> State::read(const Terms& terms, const ProgramAccount& account) {
  State state;
  const auto head = account.storage.find(std::string(kStateKey));
  if (head == account.storage.end()) {
    return state; // nothing committed yet
  }
  Reader in(head->second);
  state.next = in.u64();
  const uint8_t ended = in.u8();
  state.floor = in.u64();
  if (!in.done() || ended > 1) {
    return RoeErrorBase("A series' state does not read");
  }
  state.ended = ended == 1;
  const auto ring = account.storage.find(std::string(kRingKey));
  const uint64_t count = std::min<uint64_t>(state.next, terms.kept);
  if (count > 0 && ring == account.storage.end()) {
    return RoeErrorBase("A series' commitments do not read");
  }
  // The ring grows as it is written: entry `p % K` sits at `(p % K) × 65`.
  for (uint64_t period = state.next - count; period < state.next; ++period) {
    const uint64_t at = (period % terms.kept) * Kept::BYTES;
    if (ring->second.size() < at + Kept::BYTES) {
      return RoeErrorBase("A series' commitments do not read");
    }
    auto read = Kept::decode(std::string_view(ring->second).substr(static_cast<size_t>(at), Kept::BYTES));
    if (!read || read.value().period != period) {
      return RoeErrorBase("A series' commitments do not read");
    }
    state.kept.push_back(std::move(read).value());
  }
  return state;
}

std::optional<Kept> State::periodOf(uint64_t sequence) const {
  if (!kept.empty() && kept.front().period > 0 && sequence <= floor) {
    return std::nullopt; // a commitment no longer kept covered it
  }
  for (const Kept& k : kept) {
    if (k.lastSequence >= sequence) {
      return k;
    }
  }
  if (ended && !kept.empty()) {
    return kept.back(); // nothing later will cover it
  }
  return std::nullopt;
}

Standing standing(const Terms& terms, const State& state, uint64_t slot) {
  if (state.ended) {
    return Standing::Closed;
  }
  const auto deadline = terms.deadlineOf(state.next);
  const auto graceEnd = terms.graceEndOf(state.next);
  if (!deadline || slot <= *deadline) {
    return Standing::Current;
  }
  if (!graceEnd || slot <= *graceEnd) {
    return Standing::Late;
  }
  return Standing::Missed;
}

std::string_view toString(Standing standing) {
  switch (standing) {
    case Standing::Current:
      return "current";
    case Standing::Late:
      return "late";
    case Standing::Missed:
      return "missed";
    case Standing::Closed:
      return "closed";
  }
  return "unknown";
}

uint64_t lateFee(const Terms& terms, uint64_t held, uint64_t slotsLate, uint64_t slotDuration) {
  const uint64_t t = std::min(slotsLate, terms.periodSlots);
  // lateFee ≤ 10 000, t ≤ 2^40 slots, slotDuration small: the product fits.
  const auto perHeld = mulDivUp(uint64_t{terms.lateFee} * t, slotDuration, 1);
  if (!perHeld) {
    return kMaxAmount;
  }
  const auto fee = mulDivUp(held, *perHeld, uint64_t{kPartsPerWhole} * kSecondsPerDay);
  return fee ? std::min(*fee, kMaxAmount) : kMaxAmount;
}

Roe<void> Program::checkCreate(const Creation& creation) const {
  auto decoded = Terms::decode(creation.account.terms);
  if (!decoded) {
    return refused(decoded.error().message);
  }
  const Terms& t = decoded.value();
  const Network& net = creation.network;
  if (t.encode() != creation.account.terms) {
    return refused("A series' terms do not read");
  }
  if (t.owner != creation.creator) {
    return refused("A series is made by its owner");
  }
  if (t.periodSlots == 0 || t.periodSlots > kMaxSlots || t.deadlineSlots > kMaxSlots || t.graceSlots > kMaxSlots) {
    return refused("A series' period, deadline and grace are spans of at most 2^40 slots, the period at least one");
  }
  if (net.slotDuration == 0) {
    return refused("The network states no slot duration");
  }
  auto params = paramsOf<Params>(net, BuiltIn::SERIES);
  if (!params) {
    return params.error();
  }
  const Params& p = params.value();
  const uint64_t graceLeast = (p.graceMinSeconds + net.slotDuration - 1) / net.slotDuration;
  const uint64_t graceMost = (p.graceMaxSeconds + net.slotDuration - 1) / net.slotDuration;
  if (t.graceSlots < graceLeast || t.graceSlots > graceMost) {
    return refused("A series' grace is " + std::to_string(graceLeast) + " to " + std::to_string(graceMost) +
                   " slots on this network");
  }
  if (t.kept == 0 || t.kept > p.maxKept) {
    return refused("A series keeps 1 to " + std::to_string(p.maxKept) + " commitments on this network");
  }
  if (t.domain.empty()) {
    return refused("A series names the domain of its statements");
  }
  if (t.startSlot < creation.now.slot) {
    return refused("A series starts no earlier than the slot it is made in");
  }
  if (t.bond == 0) {
    if (t.lateFee != 0 || t.coverRatio != 0 || t.vault != 0) {
      return refused("A late fee, cover and a vault are a bond's: a series with none states none of them");
    }
  } else {
    if (t.bond < AccountIds::ID_FIRST_USER || t.bond >= AccountIds::ID_LIMIT) {
      return refused("A series' bond is a program account");
    }
    // A vault is the series' cover: the money behind its total is there, not pledged (PG047).
    if (t.vault != 0) {
      if (t.vault < AccountIds::ID_FIRST_USER || t.vault >= AccountIds::ID_LIMIT || t.vault == t.bond ||
          t.vault == creation.accountId || t.bond == creation.accountId) {
        return refused("A series' vault is a program account of its own");
      }
      if (t.coverRatio != 0) {
        return refused("A series with a vault has no cover ratio: the vault is its cover");
      }
    }
    if (t.lateFee < p.lateFeeMin || t.lateFee > kPartsPerWhole) {
      return refused("A series with a bond pays a late fee of " + std::to_string(p.lateFeeMin) + " to " +
                     std::to_string(kPartsPerWhole) + " parts in 10 000 a day");
    }
  }
  if (creation.account.capacity < t.capacityNeeded(net.maxPledges)) {
    return refused("A series needs a capacity of " + std::to_string(t.capacityNeeded(net.maxPledges)) + " bytes");
  }
  return {};
}

Roe<void> Program::call(Host& host, uint16_t method, std::string_view args) const {
  if (method == M_COMMIT) {
    return commit(host, args);
  }
  if (method == M_PLEDGE || method == M_UNPLEDGE) {
    return pledge(host, args, method == M_PLEDGE);
  }
  return refused("A series has no method " + std::to_string(method));
}

Roe<void> Program::pledge(Host& host, std::string_view args, bool pledged) const {
  if (!args.empty()) {
    return refused("A pledge takes no arguments");
  }
  // Only a series with cover counts pledges, and only its capacity has room for them. Lifting one is
  // always the pledger's to do.
  if (pledged) {
    auto terms = Terms::decode(host.state().terms);
    if (!terms) {
      return refused(terms.error().message);
    }
    if (terms.value().coverRatio == 0) {
      return refused("A series with no cover takes no pledges");
    }
  }
  // The host checks the rest: the signer's own call, an ordinary account, no other pledge that counts,
  // room in this account (PG021).
  return host.setPledge(pledged);
}

Roe<void> Program::commit(Host& host, std::string_view args) const {
  const ProgramAccount& account = host.state();
  auto terms = Terms::decode(account.terms);
  if (!terms) {
    return refused(terms.error().message);
  }
  const Terms& t = terms.value();
  if (host.caller() != t.owner) {
    return refused("Only a series' owner commits");
  }
  auto read = State::read(t, account);
  if (!read) {
    return refused(read.error().message);
  }
  const State& state = read.value();
  auto decoded = Commit::decode(args);
  if (!decoded) {
    return refused(decoded.error().message);
  }
  const Commit& c = decoded.value();

  const uint64_t slot = host.now().slot;
  const Standing standing = series::standing(t, state, slot);
  if (standing == Standing::Closed) {
    return refused("The series has ended");
  }
  if (standing == Standing::Missed) {
    return refused("Period " + std::to_string(state.next) + " was missed: the series commits no more");
  }
  const auto end = t.endOf(state.next);
  if (!end || slot < *end) {
    return refused("Period " + std::to_string(state.next) + " has not ended");
  }
  if (!state.kept.empty() && c.lastSequence < state.kept.back().lastSequence) {
    return refused("A commitment's last sequence never goes back");
  }
  if (t.vault == 0 && c.deposits != 0) {
    return refused("A series with no vault credits no deposits");
  }
  if (!state.kept.empty() && c.deposits < state.kept.back().deposits) {
    return refused("A commitment's deposits credited never go back");
  }
  if (t.bond != 0) {
    // A settlement pays the bond out over a commitment by splitting its tree into shards, in one call.
    // The owner states the depth and the root can't contradict it, so a deeper tree would make a bond
    // no settlement can pay out (PG042).
    distribution::Params shard; // a network that sets none: a new network's
    if (const std::string* bytes = host.network().paramsOf(BuiltIn::DISTRIBUTION)) {
      auto set = readParams<distribution::Params>(*bytes);
      if (!set) {
        return set.error();
      }
      shard = set.value();
    }
    const uint8_t deepest = shard.maxTreeDepth();
    if (c.depth > deepest) {
      return refused("A tree of depth " + std::to_string(c.depth) +
                     " is deeper than a settlement can split: " + std::to_string(deepest) + " at most on this network");
    }
  }

  // The bond: for cover, for a late fee, and to stop once it is slashed. A slash settles once every kept
  // commitment has stood the bond's check window (PG038): a series committing on would put it off.
  const bool late = standing == Standing::Late;
  uint64_t held = 0;
  uint64_t checkWindow = 0;
  uint64_t releaseDelay = 0;
  Roe<AccountView> bond = Error("no bond");
  Roe<AccountView> vault = Error("no vault");
  if (t.bond != 0) {
    bond = host.readAccount(t.bond);
    if (!bond || !bond.value().program || bond.value().program->program != BuiltIn::BOND) {
      return refused("The series' bond " + std::to_string(t.bond) + " is not there");
    }
    // The bond answers for this series only if it names it back.
    auto bondTerms = bond::Terms::decode(bond.value().program->terms);
    if (!bondTerms || bondTerms.value().series != host.self()) {
      return refused("The series' bond " + std::to_string(t.bond) + " answers for another series");
    }
    // And only if it is this owner's stake: a bond somebody else made at the id is not (PG045).
    if (bondTerms.value().owner != t.owner) {
      return refused("The series' bond " + std::to_string(t.bond) + " has another owner than the series");
    }
    auto bondState = bond::State::read(*bond.value().program);
    if (!bondState || bondState.value().status != bond::Status::Open) {
      return refused("The series' bond " + std::to_string(t.bond) + " was slashed: the series commits no more");
    }
    held = bond.value().program->held;
    checkWindow = bondTerms.value().checkWindowSlots;
    releaseDelay = bondTerms.value().releaseDelaySlots;
  }
  if (t.vault != 0) {
    // The vault the series names, naming it and its bond back, its owner's (PG047).
    vault = host.readAccount(t.vault);
    if (!vault || !vault.value().program || vault.value().program->program != BuiltIn::VAULT) {
      return refused("The series' vault " + std::to_string(t.vault) + " is not there");
    }
    const ProgramAccount& vaultAccount = *vault.value().program;
    auto vaultTerms = vault::Terms::decode(vaultAccount.terms);
    if (!vaultTerms || vaultTerms.value().series != host.self() || vaultTerms.value().bond != t.bond ||
        vaultTerms.value().owner != t.owner) {
      return refused("The series' vault " + std::to_string(t.vault) + " backs another series or bond");
    }
    auto vaultState = vault::State::read(vaultAccount);
    if (!vaultState) {
      return refused(vaultState.error().message);
    }
    // The deposits it credits (PG047 (9)): every one final before its period started, none not recorded.
    const uint64_t counted = state.kept.empty() ? 0 : state.kept.back().deposits;
    if (c.deposits > vaultState.value().deposits) {
      return refused("A commitment counts " + std::to_string(c.deposits) + " deposits; the vault has recorded " +
                     std::to_string(vaultState.value().deposits));
    }
    const Network& net = host.network();
    const uint64_t finality = (net.finalitySeconds + net.slotDuration - 1) / std::max<uint64_t>(net.slotDuration, 1);
    const auto start = t.startOf(state.next);
    auto due =
        vault::dueBefore(vaultAccount, vaultTerms.value(), vaultState.value(), counted, start.value_or(0), finality);
    if (!due) {
      return refused(due.error().message);
    }
    if (c.deposits < due.value()) {
      return refused("A commitment of period " + std::to_string(state.next) +
                     " counts every deposit final before it: " + std::to_string(due.value()) + " at least");
    }
    // The vault is its cover: the money behind its total is held there, less the payouts it owes, whose
    // debits are already out of the tree or whose deposits are going back (§ 9.6).
    const uint64_t owed = vault::owed(vaultAccount, vaultTerms.value(), vaultState.value());
    const uint64_t backing = vaultAccount.held > owed ? vaultAccount.held - owed : 0;
    if (c.total > backing) {
      return refused("A total of " + std::to_string(c.total) + " passes the " + std::to_string(backing) +
                     " the vault holds for it");
    }
  }
  if (t.coverRatio > 0) {
    // What a commitment owes is no more than the bond backs, nor what the accounts pledged to it hold.
    const auto backed = mulDivUp(held, t.coverRatio, 1); // none: past any total
    if (backed && c.total > *backed) {
      return refused("A total of " + std::to_string(c.total) + " passes " + std::to_string(t.coverRatio) +
                     " times the bond's " + std::to_string(held));
    }
    auto pledges = host.pledges();
    if (!pledges) {
      return pledges.error();
    }
    uint64_t pledged = 0;
    for (const Pledge& p : pledges.value()) {
      pledged = std::min(kMaxAmount, pledged + static_cast<uint64_t>(std::max<int64_t>(p.balance, 0)));
    }
    if (c.total > pledged) {
      return refused("A total of " + std::to_string(c.total) + " passes the " + std::to_string(pledged) +
                     " pledged to the series");
    }
  }

  // The call brings the fee; the rest goes back to whoever paid it in.
  uint64_t fee = 0;
  if (late && t.bond != 0) {
    fee = lateFee(t, held, slot - *t.deadlineOf(state.next), host.network().slotDuration);
  }
  if (host.value() < fee) {
    return refused("A commitment " + std::to_string(slot - *t.deadlineOf(state.next)) +
                   " slots late pays a late fee of " + std::to_string(fee));
  }
  if (fee > 0) {
    if (auto paid = host.transfer(AccountIds::ID_FEE, AccountIds::ID_GENESIS, fee); !paid) {
      return paid;
    }
  }
  if (host.value() > fee) {
    if (auto back = host.transfer(host.caller(), AccountIds::ID_GENESIS, host.value() - fee); !back) {
      return back;
    }
  }

  // A series with a bond lives through every window this commitment may need: the next period's
  // grace, its finality and a check window (PG046), or after a final one its bond's release delay and a
  // check window to close its vault in (PG047). Nothing but rent leaves its balance, so what this finds
  // stays. Its bond and its vault live as long.
  if (t.bond != 0) {
    const auto released = add(releaseDelay, checkWindow);
    const auto until = c.final ? (released ? add(slot, *released) : std::nullopt)
                               : livesThrough(t, state.next + 1, checkWindow, host.network());
    if (!until) {
      return refused("The series' windows run past any slot");
    }
    auto self = host.readAccount(host.self());
    if (!self) {
      return self.error();
    }
    const ProgramAccount& own = host.state();
    auto rent = host.rentOf(NewAccount{own.program, own.terms, own.onEnd, own.capacity, 0, own.held});
    if (!rent) {
      return rent.error();
    }
    if (auto paid =
            checkRentThrough("The series", *until, slot, rentBalanceOf(self.value()), rent.value(), host.network());
        !paid) {
      return paid;
    }
    const auto rentOf = [&host](const NewAccount& asked) { return host.rentOf(asked); };
    if (auto paid = checkAccountRentThrough("The bond", bond, *until, slot, rentOf, host.network()); !paid) {
      return paid;
    }
    if (t.vault != 0) {
      if (auto paid = checkAccountRentThrough("The vault", vault, *until, slot, rentOf, host.network()); !paid) {
        return paid;
      }
    }
  }

  Kept kept;
  kept.period = state.next;
  kept.root = c.root;
  kept.total = c.total;
  kept.depth = c.depth;
  kept.lastSequence = c.lastSequence;
  kept.deposits = c.deposits;
  kept.height = host.now().height;
  kept.slot = slot;
  if (auto wrote = host.writeStorage(kRingKey, (state.next % t.kept) * Kept::BYTES, kept.encode()); !wrote) {
    return wrote;
  }
  // The commitment this one drops from the ring bounds what the oldest kept covers.
  const uint64_t floor = state.next >= t.kept ? state.kept.front().lastSequence : state.floor;
  Writer head;
  head.u64(state.next + 1).u8(c.final ? 1 : 0).u64(floor);
  return host.writeStorage(kStateKey, 0, head.bytes());
}

std::optional<uint64_t> livesThrough(const Terms& terms, uint64_t next, uint64_t checkWindowSlots,
                                     const Network& network) {
  if (network.slotDuration == 0) {
    return std::nullopt;
  }
  const auto graceEnd = terms.graceEndOf(next);
  const uint64_t finality = (network.finalitySeconds + network.slotDuration - 1) / network.slotDuration;
  const auto final = graceEnd ? add(*graceEnd, finality) : std::nullopt;
  return final ? add(*final, checkWindowSlots) : std::nullopt;
}

uint64_t rentBalanceOf(const AccountView& account) {
  const auto it = account.wallet.mBalances.find(AccountIds::ID_GENESIS);
  if (it == account.wallet.mBalances.end() || it->second <= 0) {
    return 0;
  }
  const uint64_t native = static_cast<uint64_t>(it->second);
  const uint64_t held = account.program ? account.program->held : 0;
  return native > held ? native - held : 0;
}

std::optional<uint64_t> rentThrough(uint64_t until, uint64_t slot, uint64_t rent, const Network& network) {
  if (until <= slot || rent == 0) {
    return uint64_t{0};
  }
  // Renewals are at least this far apart, so k of them reach at least k intervals past now.
  const uint64_t interval = std::max<uint64_t>(network.renewalSeconds, network.slotDuration);
  const auto renewals = interval == 0 ? std::nullopt : mulDivUp(until - slot, network.slotDuration, interval);
  return renewals ? mulDivUp(*renewals, rent, 1) : std::nullopt;
}

Roe<void> checkRentThrough(std::string_view who, uint64_t until, uint64_t slot, uint64_t balance, uint64_t rent,
                           const Network& network) {
  const auto needed = rentThrough(until, slot, rent, network);
  if (!needed || balance < *needed) {
    return refused(std::string(who) + " needs " +
                   (needed ? std::to_string(*needed) : std::string("more than any balance")) +
                   " for its rent through slot " + std::to_string(until) + ", and has " + std::to_string(balance));
  }
  return {};
}

Roe<void> checkAccountRentThrough(std::string_view who, const Roe<AccountView>& account, uint64_t until, uint64_t slot,
                                  const std::function<Roe<uint64_t>(const NewAccount&)>& rentOf,
                                  const Network& network) {
  if (!account || !account.value().program) {
    return refused(std::string(who) + " is not there");
  }
  const ProgramAccount& p = *account.value().program;
  auto rent = rentOf(NewAccount{p.program, p.terms, p.onEnd, p.capacity, 0, p.held});
  if (!rent) {
    return rent.error();
  }
  return checkRentThrough(who, until, slot, rentBalanceOf(account.value()), rent.value(), network);
}

std::string Params::encode() const {
  Writer out;
  out.u8(VERSION).u32(maxKept).u64(graceMinSeconds).u64(graceMaxSeconds).u32(lateFeeMin);
  return out.take();
}

Roe<Params> Params::decode(std::string_view bytes) {
  Reader in(bytes);
  if (in.u8() != VERSION) {
    return refused("The series' parameters are of another version: update needed");
  }
  Params p;
  p.maxKept = in.u32();
  p.graceMinSeconds = in.u64();
  p.graceMaxSeconds = in.u64();
  p.lateFeeMin = in.u32();
  if (!in.done()) {
    return refused("The series' parameters do not read");
  }
  return p;
}

Roe<void> Params::check() const {
  if (maxKept < 1 || maxKept > MAX_KEPT) {
    return refused("A series keeps 1 to " + std::to_string(MAX_KEPT) + " commitments at most");
  }
  if (graceMinSeconds > graceMaxSeconds || graceMaxSeconds > MAX_GRACE_SECONDS) {
    return refused("A series' grace runs from its least to its most, at most " + std::to_string(MAX_GRACE_SECONDS) +
                   " s");
  }
  if (lateFeeMin > FEE_PARTS) {
    return refused("A series' least late fee is at most " + std::to_string(FEE_PARTS) + " parts");
  }
  return {};
}

Lines Params::describe() const {
  return {{"Commitments a series keeps, most", std::to_string(maxKept)},
          {"A series' grace, least (s)", std::to_string(graceMinSeconds)},
          {"A series' grace, most (s)", std::to_string(graceMaxSeconds)},
          {"A series' late fee, least (parts in 10 000 a day)", std::to_string(lateFeeMin)}};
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
  return "series";
}

Lines Program::describeTerms(std::string_view terms) const {
  auto read = Terms::decode(terms);
  if (!read) {
    return {};
  }
  const Terms& t = read.value();
  Lines lines = {{"Owner", std::to_string(t.owner)},
                 {"Domain", t.domain},
                 {"Period 0 starts at slot", std::to_string(t.startSlot)},
                 {"Period (slots)", std::to_string(t.periodSlots)},
                 {"Deadline after a period (slots)", std::to_string(t.deadlineSlots)},
                 {"Grace after the deadline (slots)", std::to_string(t.graceSlots)},
                 {"Commitments kept", std::to_string(t.kept)}};
  if (t.bond == 0) {
    lines.emplace_back("Bond", "none");
  } else {
    lines.emplace_back("Bond", std::to_string(t.bond));
    lines.emplace_back("Late fee (parts in 10 000 of the bond a day)", std::to_string(t.lateFee));
    lines.emplace_back("Cover", t.coverRatio == 0 ? "none" : std::to_string(t.coverRatio) + " × the bond");
  }
  return lines;
}

Lines Program::describeCall(uint16_t method, std::string_view args) const {
  if (method == M_PLEDGE || method == M_UNPLEDGE) {
    return {{"Method", method == M_PLEDGE ? "pledge" : "unpledge"}};
  }
  if (method != M_COMMIT) {
    return {};
  }
  auto read = Commit::decode(args);
  if (!read) {
    return {};
  }
  const Commit& c = read.value();
  return {{"Method", c.final ? "commit (its last)" : "commit"},
          {"Root", hexOf(c.root)},
          {"Total", std::to_string(c.total)},
          {"Depth", std::to_string(c.depth)},
          {"Last statement", std::to_string(c.lastSequence)},
          {"Deposits credited", std::to_string(c.deposits)}};
}

Lines Program::describeState(const ProgramAccount& account) const {
  auto terms = Terms::decode(account.terms);
  if (!terms) {
    return {};
  }
  auto read = State::read(terms.value(), account);
  if (!read) {
    return {};
  }
  const State& st = read.value();
  Lines lines = {{"Periods committed", std::to_string(st.next)}, {"Ended", st.ended ? "yes" : "no"}};
  if (!st.kept.empty()) {
    const Kept& k = st.kept.back();
    lines.emplace_back("Newest commitment", "period " + std::to_string(k.period) + ", total " +
                                                std::to_string(k.total) + ", statements to " +
                                                std::to_string(k.lastSequence) + ", slot " + std::to_string(k.slot));
    lines.emplace_back("Its root", hexOf(k.root));
  }
  return lines;
}

} // namespace pp::ledger::program::series
