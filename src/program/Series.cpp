#include "ledger/program/Series.h"

#include "ledger/program/BuiltIn.h"
#include "ledger/program/Bytes.h"
#include "ledger/program/Statement.h"
#include "ledger/program/Tree.h"

#include <algorithm>
#include <limits>

namespace pp::ledger::program::series {

namespace {

constexpr size_t kHashBytes = 32;
constexpr uint64_t kMaxAmount = static_cast<uint64_t>(std::numeric_limits<int64_t>::max());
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

/** ⌈a · b / c⌉ in 128 bits, c > 0; none when it passes 64. */
std::optional<uint64_t> mulDivCeil(uint64_t a, uint64_t b, uint64_t c) {
  // a · b as hi:lo, from 32-bit halves.
  const uint64_t aLo = a & 0xFFFFFFFFu, aHi = a >> 32, bLo = b & 0xFFFFFFFFu, bHi = b >> 32;
  const uint64_t ll = aLo * bLo, lh = aLo * bHi, hl = aHi * bLo, hh = aHi * bHi;
  const uint64_t mid = (ll >> 32) + (lh & 0xFFFFFFFFu) + (hl & 0xFFFFFFFFu);
  uint64_t lo = (ll & 0xFFFFFFFFu) | (mid << 32);
  uint64_t hi = hh + (lh >> 32) + (hl >> 32) + (mid >> 32);
  if (hi >= c) {
    return std::nullopt; // the quotient passes 64 bits
  }
  // Long division, one bit at a time: the remainder stays below c.
  uint64_t quotient = 0, remainder = hi;
  for (int bit = 63; bit >= 0; --bit) {
    const bool carry = (remainder >> 63) != 0;
    remainder = (remainder << 1) | ((lo >> bit) & 1);
    quotient <<= 1;
    if (carry || remainder >= c) {
      remainder -= c;
      quotient |= 1;
    }
  }
  if (remainder != 0) {
    if (quotient == std::numeric_limits<uint64_t>::max()) {
      return std::nullopt;
    }
    ++quotient;
  }
  return quotient;
}

std::string encodeKept(const Kept& k) {
  Writer out;
  out.u64(k.period).raw(k.root).u64(k.total).u8(k.depth).u64(k.lastSequence).u64(k.height);
  return out.take();
}

Kept decodeKept(std::string_view bytes) {
  Reader in(bytes);
  Kept k;
  k.period = in.u64();
  k.root = in.raw(kHashBytes);
  k.total = in.u64();
  k.depth = in.u8();
  k.lastSequence = in.u64();
  k.height = in.u64();
  return k;
}

} // namespace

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
      .u32(coverRatio);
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
  if (!in.done()) {
    return RoeErrorBase("A series' terms do not read");
  }
  return t;
}

std::optional<uint64_t> Terms::endOf(uint64_t period) const {
  if (periodSlots == 0 || period >= kMaxSlots) {
    return std::nullopt;
  }
  const auto span = mulDivCeil(period + 1, periodSlots, 1);
  return span ? add(startSlot, *span) : std::nullopt;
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
  out.u8(VERSION).raw(root).u64(total).u8(depth).u64(lastSequence).u8(final ? 1 : 0);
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
    Kept kept = decodeKept(std::string_view(ring->second).substr(static_cast<size_t>(at), Kept::BYTES));
    if (kept.period != period) {
      return RoeErrorBase("A series' commitments do not read");
    }
    state.kept.push_back(std::move(kept));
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
  const auto perHeld = mulDivCeil(uint64_t{terms.lateFee} * t, slotDuration, 1);
  if (!perHeld) {
    return kMaxAmount;
  }
  const auto fee = mulDivCeil(held, *perHeld, uint64_t{kPartsPerWhole} * kSecondsPerDay);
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
  const uint64_t graceLeast = (net.graceMinSeconds + net.slotDuration - 1) / net.slotDuration;
  const uint64_t graceMost = (net.graceMaxSeconds + net.slotDuration - 1) / net.slotDuration;
  if (t.graceSlots < graceLeast || t.graceSlots > graceMost) {
    return refused("A series' grace is " + std::to_string(graceLeast) + " to " + std::to_string(graceMost) +
                   " slots on this network");
  }
  if (t.kept == 0 || t.kept > net.seriesMaxKept) {
    return refused("A series keeps 1 to " + std::to_string(net.seriesMaxKept) + " commitments on this network");
  }
  if (t.domain.empty()) {
    return refused("A series names the domain of its statements");
  }
  if (t.startSlot < creation.now.slot) {
    return refused("A series starts no earlier than the slot it is made in");
  }
  if (t.bond == 0) {
    if (t.lateFee != 0 || t.coverRatio != 0) {
      return refused("A late fee and cover are a bond's: a series with none states neither");
    }
  } else {
    if (t.bond < AccountIds::ID_FIRST_USER || t.bond >= AccountIds::ID_LIMIT) {
      return refused("A series' bond is a program account");
    }
    if (t.lateFee < net.lateFeeMin || t.lateFee > kPartsPerWhole) {
      return refused("A series with a bond pays a late fee of " + std::to_string(net.lateFeeMin) + " to " +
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
  return refused("A series has no method " + std::to_string(method));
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

  // The bond, read where it counts: for cover, and for a late fee.
  const bool late = standing == Standing::Late;
  uint64_t held = 0;
  if (t.bond != 0 && (late || t.coverRatio > 0)) {
    auto bond = host.readAccount(t.bond);
    if (!bond || !bond.value().program || bond.value().program->program != BuiltIn::BOND) {
      return refused("The series' bond " + std::to_string(t.bond) + " is not there");
    }
    held = bond.value().program->held;
  }
  if (t.coverRatio > 0) {
    // What a commitment owes is no more than the bond backs, nor what the accounts pledged to it hold.
    const auto backed = mulDivCeil(held, t.coverRatio, 1); // none: past any total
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

  Kept kept;
  kept.period = state.next;
  kept.root = c.root;
  kept.total = c.total;
  kept.depth = c.depth;
  kept.lastSequence = c.lastSequence;
  kept.height = host.now().height;
  if (auto wrote = host.writeStorage(kRingKey, (state.next % t.kept) * Kept::BYTES, encodeKept(kept)); !wrote) {
    return wrote;
  }
  // The commitment this one drops from the ring bounds what the oldest kept covers.
  const uint64_t floor = state.next >= t.kept ? state.kept.front().lastSequence : state.floor;
  Writer head;
  head.u64(state.next + 1).u8(c.final ? 1 : 0).u64(floor);
  return host.writeStorage(kStateKey, 0, head.bytes());
}

} // namespace pp::ledger::program::series
