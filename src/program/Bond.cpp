#include "ledger/program/Bond.h"

#include "ledger/common/Utilities.h"
#include "ledger/program/BuiltIn.h"
#include "ledger/program/Bytes.h"
#include "ledger/program/Challenge.h"
#include "ledger/program/Distribution.h"
#include "ledger/program/Owner.h"
#include "ledger/program/Series.h"

#include <algorithm>
#include <limits>
#include <optional>

namespace pp::ledger::program::bond {

namespace {

constexpr std::string_view kStateKey = "state";
/**
 * Status, the two counts, the bad period and the commitment before it, each with its flag; then the
 * latest timely deadline, the slash's slot and the late items (PG043).
 */
constexpr uint64_t kStateBytes = 1 + 4 + 4 + 1 + 8 + 1 + series::Kept::BYTES + 8 + 8 + 4;
constexpr uint32_t kPartsPerWhole = 10'000;
constexpr uint64_t kNative = AccountIds::ID_GENESIS;
constexpr uint64_t kMaxSlots = uint64_t{1} << 40;
/** A bond may give its distributions this many renewal periods of rent at most. */
constexpr uint32_t kMaxRentPeriods = 100;
/** Statements, as a slash carries them: a signature, a domain, an ext area. */
constexpr uint64_t kMaxStatementBytes = 16 * 1024;
/** The most levels a settlement splits a tree over, and so the shard nodes it may carry (PG042). */
constexpr uint8_t kMaxShardLevels = distribution::Params::MAX_SHARD_LEVELS;

Error refused(const std::string& why) {
  return Error(why);
}

/** The series a bond answers for, which must name the bond back. */
struct SeriesView {
  series::Terms terms;
  series::State state;
};

Roe<SeriesView> readSeries(Host& host, const Terms& t) {
  auto account = host.readAccount(t.series);
  if (!account || !account.value().program || account.value().program->program != BuiltIn::SERIES) {
    return refused("The bond's series " + std::to_string(t.series) + " is not there");
  }
  auto terms = series::Terms::decode(account.value().program->terms);
  if (!terms || terms.value().bond != host.self()) {
    return refused("Series " + std::to_string(t.series) + " names another bond");
  }
  auto state = series::State::read(terms.value(), *account.value().program);
  if (!state) {
    return refused(state.error().message);
  }
  return SeriesView{std::move(terms).value(), std::move(state).value()};
}

/** A challenge's answer window, in slots, as the network sets it now. */
Roe<uint64_t> answerWindowSlots(Host& host) {
  const Network& net = host.network();
  auto params = paramsOf<challenge::Params>(net, BuiltIn::CHALLENGE);
  if (!params) {
    return params.error();
  }
  return (params.value().answerWindowSeconds + net.slotDuration - 1) / std::max<uint64_t>(net.slotDuration, 1);
}

/**
 * The slot after which a slashed bond's last good commitment can no longer move (PG043): every kept
 * commitment has stood the check window, every timely challenge is past its deadline, and the bond was
 * slashed. Set-asides are proven, and challenges refused, after it.
 */
uint64_t fixSlot(const State& state, const Terms& t, const std::vector<series::Kept>& kept) {
  const uint64_t window = kept.empty() ? 0 : kept.back().slot + t.checkWindowSlots;
  return std::max({window, state.timelyUntil, state.slashedAt});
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

Roe<void> writeState(Host& host, const State& state) {
  return host.writeStorage(kStateKey, 0, state.encode());
}

/**
 * `rest` into distributions over `good` (§ 9.3, PG016): one over the whole tree when it fits a
 * shard, else one per non-empty node at the shard level, each given its rent for the bond's window
 * first and a pot pro rata to its sum. Too little to pay the rents: all of it to the recycle account,
 * as are what rounding leaves and, through their `onEnd`, what holders leave unclaimed (PG029).
 */
Roe<void> distribute(Host& host, const Terms& t, const series::Kept& good, const std::vector<Node>& shards,
                     uint64_t rest) {
  auto shardParams = paramsOf<distribution::Params>(host.network(), BuiltIn::DISTRIBUTION);
  if (!shardParams) {
    return shardParams.error();
  }
  const uint8_t shardDepth = shardParams.value().shardDepth();
  std::vector<Node> nodes;
  uint8_t depth = good.depth;
  if (good.depth <= shardDepth) {
    if (!shards.empty()) {
      return refused("The tree fits one distribution: a slash carries no shard nodes for it");
    }
    nodes.push_back(Node{good.root, good.total});
  } else {
    const uint8_t levels = static_cast<uint8_t>(good.depth - shardDepth);
    if (levels > kMaxShardLevels || shards.size() != (size_t{1} << levels)) {
      return refused("A tree of depth " + std::to_string(good.depth) + " is split into " +
                     std::to_string(uint64_t{1} << std::min<uint8_t>(levels, 63)) + " shard nodes");
    }
    std::vector<Node> level = shards;
    while (level.size() > 1) {
      std::vector<Node> above;
      above.reserve(level.size() / 2);
      for (size_t i = 0; i < level.size(); i += 2) {
        auto joined = Node::join(level[i], level[i + 1]);
        if (!joined) {
          return refused(joined.error().message);
        }
        above.push_back(std::move(joined).value());
      }
      level = std::move(above);
    }
    if (level.front().hash != good.root || level.front().sum != good.total) {
      return refused("The shard nodes do not make the commitment's root");
    }
    nodes = shards;
    depth = shardDepth;
  }

  // Each shard's rent for the window first: its size doesn't depend on its pot.
  struct Shard {
    NewAccount account;
    distribution::Terms terms;
    uint64_t rent{0};
  };
  std::vector<Shard> made;
  uint64_t rents = 0;
  for (const Node& node : nodes) {
    if (node.sum == 0) {
      continue; // padding, or statements only: nothing to claim
    }
    Shard shard;
    shard.terms = distribution::Terms{node.hash, node.sum, depth, 0};
    shard.account.program = BuiltIn::DISTRIBUTION;
    shard.account.terms = shard.terms.encode();
    shard.account.onEnd = AccountIds::ID_RECYCLE;
    shard.account.capacity = shard.terms.capacityNeeded();
    auto rent = host.rentOf(shard.account);
    if (!rent) {
      return rent.error();
    }
    const auto window = mulDiv(rent.value(), t.rentPeriods, 1, false);
    if (!window || *window > kMaxAmount - rents) {
      return refused("The distributions' rent is out of range");
    }
    shard.rent = *window;
    rents += shard.rent;
    made.push_back(std::move(shard));
  }
  if (made.empty() || rents >= rest) {
    return host.transfer(AccountIds::ID_RECYCLE, kNative, rest);
  }
  const uint64_t pots = rest - rents;
  uint64_t left = rest;
  for (Shard& shard : made) {
    const uint64_t pot = mulDiv(pots, shard.terms.total, good.total, false).value_or(0);
    left -= pot + shard.rent;
    shard.terms.pot = pot;
    shard.account.terms = shard.terms.encode();
    shard.account.held = pot;
    shard.account.amount = pot + shard.rent;
    if (auto created = host.create(shard.account); !created) {
      return created.error();
    }
  }
  return left == 0 ? Roe<void>{} : host.transfer(AccountIds::ID_RECYCLE, kNative, left); // rounding
}

} // namespace

std::string Terms::encode() const {
  Writer out;
  out.u8(VERSION).u64(owner).u64(series).u8(static_cast<uint8_t>(keys.size()));
  for (const std::string& key : keys) {
    out.lenBytes(key);
  }
  out.u8(faults).u32(proverShare).u64(payTo).u64(releaseDelaySlots).u32(rentPeriods).u64(checkWindowSlots);
  return out.take();
}

ResultOrError<Terms, RoeErrorBase> Terms::decode(std::string_view bytes) {
  Reader in(bytes);
  if (in.u8() != VERSION) {
    return RoeErrorBase("A bond's terms are of another version: update needed");
  }
  Terms t;
  t.owner = in.u64();
  t.series = in.u64();
  const uint8_t count = in.u8();
  if (count < 1 || count > MAX_KEYS) {
    return RoeErrorBase("A bond answers for 1 to " + std::to_string(MAX_KEYS) + " keys");
  }
  for (uint8_t i = 0; i < count; ++i) {
    t.keys.push_back(in.lenBytes(utl::kMlDsaPublicKeyBytes));
  }
  t.faults = in.u8();
  t.proverShare = in.u32();
  t.payTo = in.u64();
  t.releaseDelaySlots = in.u64();
  t.rentPeriods = in.u32();
  t.checkWindowSlots = in.u64();
  if (!in.done()) {
    return RoeErrorBase("A bond's terms do not read");
  }
  for (const std::string& key : t.keys) {
    if (key.size() != utl::kMlDsaPublicKeyBytes) {
      return RoeErrorBase("A bond's keys are ML-DSA-65 public keys");
    }
  }
  return t;
}

const std::string* Terms::signerOf(const Statement& statement) const {
  for (const std::string& key : keys) {
    if (statement.verify(key)) {
      return &key;
    }
  }
  return nullptr;
}

ResultOrError<State, RoeErrorBase> State::read(const ProgramAccount& account) {
  State state;
  const auto it = account.storage.find(std::string(kStateKey));
  if (it == account.storage.end()) {
    return state;
  }
  Reader in(it->second);
  const uint8_t status = in.u8();
  state.openChallenges = in.u32();
  state.openTimely = in.u32();
  const uint8_t hasBad = in.u8();
  const uint64_t badPeriod = in.u64();
  const uint8_t hasBefore = in.u8();
  const std::string before = in.raw(series::Kept::BYTES);
  state.timelyUntil = in.u64();
  state.slashedAt = in.u64();
  state.lateItems = in.u32();
  if (!in.done() || status > static_cast<uint8_t>(Status::Settled) || hasBad > 1 || hasBefore > hasBad ||
      state.openTimely > state.openChallenges) {
    return RoeErrorBase("A bond's state does not read");
  }
  state.status = static_cast<Status>(status);
  if (hasBad == 1) {
    state.badPeriod = badPeriod;
  }
  if (hasBefore == 1) {
    auto kept = series::Kept::decode(before);
    if (!kept) {
      return RoeErrorBase("A bond's state does not read");
    }
    state.beforeBad = std::move(kept).value();
  }
  return state;
}

std::string State::encode() const {
  Writer out;
  out.u8(static_cast<uint8_t>(status)).u32(openChallenges).u32(openTimely);
  out.u8(badPeriod ? 1 : 0).u64(badPeriod.value_or(0));
  out.u8(beforeBad ? 1 : 0).raw(beforeBad ? beforeBad->encode() : std::string(series::Kept::BYTES, '\0'));
  out.u64(timelyUntil).u64(slashedAt).u32(lateItems);
  return out.take();
}

uint64_t capacityNeeded() {
  return ProgramAccount::kEntryOverhead + kStateKey.size() + kStateBytes;
}

std::string Slash::encode() const {
  Writer out;
  out.u8(VERSION).u8(static_cast<uint8_t>(fault));
  if (fault == Fault::Equivocation) {
    out.lenBytes(first.encode()).lenBytes(second.encode());
  } else if (fault == Fault::Unanswered) {
    out.u64(challenge);
  }
  return out.take();
}

ResultOrError<Slash, RoeErrorBase> Slash::decode(std::string_view bytes) {
  Reader in(bytes);
  if (in.u8() != VERSION) {
    return RoeErrorBase("A slash of another version: update needed");
  }
  Slash s;
  const uint8_t fault = in.u8();
  if (fault == static_cast<uint8_t>(Fault::Equivocation)) {
    s.fault = Fault::Equivocation;
    auto first = Statement::decode(in.lenBytes(kMaxStatementBytes));
    auto second = Statement::decode(in.lenBytes(kMaxStatementBytes));
    if (!first || !second) {
      return RoeErrorBase("A slash's statements do not read");
    }
    s.first = std::move(first).value();
    s.second = std::move(second).value();
  } else if (fault == static_cast<uint8_t>(Fault::Missed)) {
    s.fault = Fault::Missed;
  } else if (fault == static_cast<uint8_t>(Fault::Unanswered)) {
    s.fault = Fault::Unanswered;
    s.challenge = in.u64();
  } else {
    return RoeErrorBase("A slash for fault " + std::to_string(fault) + ": update needed");
  }
  if (!in.done()) {
    return RoeErrorBase("A slash does not read");
  }
  return s;
}

std::string Settlement::encode() const {
  Writer out;
  out.u8(VERSION).u32(static_cast<uint32_t>(shards.size()));
  for (const Node& node : shards) {
    out.raw(node.hash).u64(node.sum);
  }
  return out.take();
}

ResultOrError<Settlement, RoeErrorBase> Settlement::decode(std::string_view bytes) {
  Reader in(bytes);
  if (in.u8() != VERSION) {
    return RoeErrorBase("A settlement of another version: update needed");
  }
  Settlement s;
  const uint32_t count = in.u32();
  if (count > (uint32_t{1} << kMaxShardLevels)) {
    return RoeErrorBase("A settlement carries too many shard nodes");
  }
  for (uint32_t i = 0; i < count && in.ok(); ++i) {
    Node node;
    node.hash = in.raw(32);
    node.sum = in.u64();
    s.shards.push_back(std::move(node));
  }
  if (!in.done()) {
    return RoeErrorBase("A settlement does not read");
  }
  return s;
}

Roe<void> Program::checkCreate(const Creation& creation) const {
  auto decoded = Terms::decode(creation.account.terms);
  if (!decoded) {
    return refused(decoded.error().message);
  }
  const Terms& t = decoded.value();
  const Network& net = creation.network;
  if (t.encode() != creation.account.terms) {
    return refused("A bond's terms do not read");
  }
  if (t.owner != creation.creator) {
    return refused("A bond is made by its owner");
  }
  // Its stake leaves only by a slash or by release, after the delay: a bond left unable to pay its rent
  // would otherwise end and hand the stake to its onEnd at once, past the delay and any slash (PG029).
  if (creation.account.onEnd != AccountIds::ID_RECYCLE) {
    return refused("A bond's balances go to the recycle account if it ends");
  }
  if (creation.account.held == 0) {
    return refused("A bond holds what it stakes: its held is above 0");
  }
  if (t.series < AccountIds::ID_FIRST_USER || t.series >= AccountIds::ID_LIMIT) {
    return refused("A bond answers for a series account");
  }
  if (t.faults == 0 || (t.faults & ~Terms::ALL_FAULTS) != 0) {
    return refused("A bond is slashed for at least one of the three faults, and no other");
  }
  if (t.payTo >= AccountIds::ID_LIMIT) {
    return refused("A bond pays the rest to an account, or to distributions (0)");
  }
  if (net.slotDuration == 0) {
    return refused("The network states no slot duration");
  }
  auto params = paramsOf<Params>(net, BuiltIn::BOND);
  if (!params) {
    return params.error();
  }
  const Params& p = params.value();
  const uint64_t delayLeast = (p.releaseDelayMinSeconds + net.slotDuration - 1) / net.slotDuration;
  if (t.releaseDelaySlots < delayLeast || t.releaseDelaySlots > kMaxSlots) {
    return refused("A bond's release delay is at least " + std::to_string(delayLeast) + " slots on this network");
  }
  if (t.proverShare > p.proverShareMax) {
    return refused("A prover's share is at most " + std::to_string(p.proverShareMax) +
                   " parts in 10 000 on this network");
  }
  const uint64_t windowLeast = (p.checkWindowMinSeconds + net.slotDuration - 1) / net.slotDuration;
  if (t.checkWindowSlots < windowLeast || t.checkWindowSlots > kMaxSlots) {
    return refused("A bond's check window is at least " + std::to_string(windowLeast) + " slots on this network");
  }
  if (t.rentPeriods < p.minRentPeriods || t.rentPeriods > kMaxRentPeriods) {
    return refused("A bond gives its distributions " + std::to_string(p.minRentPeriods) + " to " +
                   std::to_string(kMaxRentPeriods) + " periods of rent on this network");
  }
  if (creation.account.capacity < capacityNeeded()) {
    return refused("A bond needs a capacity of " + std::to_string(capacityNeeded()) + " bytes");
  }
  return {};
}

Roe<void> Program::call(Host& host, uint16_t method, std::string_view args) const {
  switch (method) {
    case M_SLASH:
      return slash(host, args);
    case M_RELEASE:
      return release(host);
    case M_CHALLENGE:
      return challenge(host, args);
    case M_ANSWERED:
      return answered(host);
    case M_SETTLE:
      return settle(host, args);
    default:
      return refused("A bond has no method " + std::to_string(method));
  }
}

Roe<void> Program::slash(Host& host, std::string_view args) const {
  const ProgramAccount& account = host.state();
  auto terms = Terms::decode(account.terms);
  if (!terms) {
    return refused(terms.error().message);
  }
  const Terms& t = terms.value();
  auto read = State::read(account);
  if (!read) {
    return refused(read.error().message);
  }
  State state = read.value();
  auto decoded = Slash::decode(args);
  if (!decoded) {
    return refused(decoded.error().message);
  }
  const Slash& s = decoded.value();
  if (!t.slashableFor(s.fault)) {
    return refused("The bond is not slashed for fault " + std::to_string(static_cast<uint8_t>(s.fault)));
  }
  // Once slashed, an unanswered challenge still settles through it (PG038), with no share paid.
  const bool slashing = state.status == Status::Open;
  if (state.status == Status::Released || (!slashing && s.fault != Fault::Unanswered)) {
    return refused(state.status == Status::Released ? "The bond was released" : "The bond was slashed");
  }

  // The proof, and who brought it: the caller, or the account that opened the challenge.
  uint64_t prover = host.caller();
  if (s.fault == Fault::Equivocation) {
    auto series = readSeries(host, t);
    if (!series) {
      return series.error();
    }
    const std::string* key = t.signerOf(s.first);
    if (key == nullptr || !s.second.verify(*key)) {
      return refused("The two statements are not signed by one of the bond's keys");
    }
    if (s.first.domain != series.value().terms.domain || s.second.domain != s.first.domain ||
        s.first.sequence != s.second.sequence || s.first.contentHash == s.second.contentHash) {
      return refused("The two statements are not one sequence of the series' domain with two contents");
    }
  } else if (s.fault == Fault::Missed) {
    auto series = readSeries(host, t);
    if (!series) {
      return series.error();
    }
    const SeriesView& view = series.value();
    if (view.state.ended) {
      return refused("The series ended: nothing is due");
    }
    auto finalized = host.finalizedSlot();
    if (!finalized) {
      return finalized.error();
    }
    const auto graceEnd = view.terms.graceEndOf(view.state.next);
    if (!graceEnd || finalized.value() <= *graceEnd) {
      return refused("Period " + std::to_string(view.state.next) + " is not missed at the finalized slot " +
                     std::to_string(finalized.value()));
    }
  } else {
    auto challenged = host.readAccount(s.challenge);
    if (!challenged || !challenged.value().program || challenged.value().program->program != BuiltIn::CHALLENGE) {
      return refused("Account " + std::to_string(s.challenge) + " is not a challenge");
    }
    const ProgramAccount& c = *challenged.value().program;
    auto ct = challenge::Terms::decode(c.terms);
    if (!ct || ct.value().bond != host.self()) {
      return refused("Challenge " + std::to_string(s.challenge) + " is another bond's");
    }
    const challenge::Status status = challenge::statusOf(c);
    if (status != challenge::Status::Open) {
      return refused("Challenge " + std::to_string(s.challenge) +
                     (status == challenge::Status::Answered ? " was answered" : " was settled"));
    }
    auto finalized = host.finalizedSlot();
    if (!finalized) {
      return finalized.error();
    }
    if (finalized.value() <= ct.value().deadlineSlot) {
      return refused("Challenge " + std::to_string(s.challenge) + "'s deadline is not past at the finalized slot " +
                     std::to_string(finalized.value()));
    }
    if (state.openChallenges == 0 || (ct.value().timely && state.openTimely == 0)) {
      return refused("The bond counts no such challenge open");
    }
    // The challenge was right: it is closed and its deposit goes back. A timely one moves the last good
    // commitment back to the one before its period; a late one never does.
    state.openChallenges -= 1;
    if (ct.value().timely) {
      state.openTimely -= 1;
      if (!state.badPeriod || ct.value().commitment.period < *state.badPeriod) {
        state.badPeriod = ct.value().commitment.period;
        state.beforeBad = ct.value().before;
      }
    } else if (ct.value().opening.kind == challenge::Kind::Holds && state.status != Status::Settled) {
      // A late `holds` left unanswered: its owner's lost credits wait to be proven against the base (PG043).
      state.lateItems += 1;
    }
    if (auto settled = host.call(s.challenge, challenge::M_SETTLE, {}, 0); !settled) {
      return settled;
    }
    prover = ct.value().challenger;
  }

  // The prover's share now; the rest stays held until `settle`.
  uint64_t share = 0;
  if (slashing) {
    state.status = Status::Slashed;
    state.slashedAt = host.now().slot;
    share = mulDiv(account.held, t.proverShare, kPartsPerWhole, false).value_or(0);
  }
  if (auto wrote = writeState(host, state); !wrote) {
    return wrote;
  }
  if (share == 0) {
    return {};
  }
  if (auto kept = host.setHeld(account.held - share); !kept) {
    return kept;
  }
  return host.transfer(prover, kNative, share);
}

Roe<void> Program::settle(Host& host, std::string_view args) const {
  const ProgramAccount& account = host.state();
  auto terms = Terms::decode(account.terms);
  if (!terms) {
    return refused(terms.error().message);
  }
  const Terms& t = terms.value();
  auto read = State::read(account);
  if (!read) {
    return refused(read.error().message);
  }
  State state = read.value();
  if (state.status != Status::Slashed) {
    return refused(state.status == Status::Settled ? "The bond was settled" : "The bond is not slashed");
  }
  auto decoded = Settlement::decode(args);
  if (!decoded) {
    return refused(decoded.error().message);
  }
  if (state.openTimely > 0) {
    return refused("The bond has " + std::to_string(state.openTimely) + " timely challenge(s) open");
  }
  auto series = readSeries(host, t);
  if (!series) {
    return series.error();
  }
  const std::vector<series::Kept>& kept = series.value().state.kept;
  if (!kept.empty() && host.now().slot <= kept.back().slot + t.checkWindowSlots) {
    return refused("The newest commitment's check window runs to slot " +
                   std::to_string(kept.back().slot + t.checkWindowSlots));
  }
  // The base is fixed after this slot; with a late item, its owners get two answer windows more to
  // prove what it set aside: a late challenge opened before the fix is past its deadline after one (PG043).
  uint64_t from = fixSlot(state, t, kept);
  if (state.lateItems > 0 || state.openChallenges > state.openTimely) {
    auto window = answerWindowSlots(host);
    if (!window) {
      return window.error();
    }
    from += 2 * window.value();
  }
  if (host.now().slot <= from) {
    return refused("Set-asides are proven until slot " + std::to_string(from) + ": the bond settles after it");
  }

  // The last good commitment: the one before the earliest period a timely challenge was left unanswered
  // on, or else the newest, which every owner had time to check.
  std::optional<series::Kept> good;
  if (state.badPeriod) {
    good = state.beforeBad;
  } else if (!kept.empty()) {
    good = kept.back();
  }
  const uint64_t rest = account.held;
  state.status = Status::Settled;
  if (auto wrote = writeState(host, state); !wrote) {
    return wrote;
  }
  if (auto freed = host.setHeld(0); !freed) {
    return freed;
  }
  if (rest == 0) {
    return {};
  }
  if (t.payTo != 0) {
    // An account that ended since the terms named it is the owner's doing, not a reason to refuse
    // the settlement: the rest is recycled, as with no tree to pay against (PG029, PG042).
    const auto payee = host.readAccount(t.payTo);
    return host.transfer(payee ? t.payTo : AccountIds::ID_RECYCLE, kNative, rest);
  }
  if (!good || good->total == 0) {
    return host.transfer(AccountIds::ID_RECYCLE, kNative, rest); // no tree to pay against
  }
  return distribute(host, t, *good, decoded.value().shards, rest);
}

Roe<void> Program::release(Host& host) const {
  const ProgramAccount& account = host.state();
  auto terms = Terms::decode(account.terms);
  if (!terms) {
    return refused(terms.error().message);
  }
  const Terms& t = terms.value();
  if (host.caller() != t.owner) {
    return refused("Only a bond's owner releases it");
  }
  auto read = State::read(account);
  if (!read) {
    return refused(read.error().message);
  }
  State state = read.value();
  if (state.status != Status::Open) {
    return refused(state.status == Status::Released ? "The bond was released" : "The bond was slashed");
  }
  if (state.openChallenges > 0) {
    return refused("The bond has " + std::to_string(state.openChallenges) + " challenge(s) open");
  }
  auto series = readSeries(host, t);
  if (!series) {
    return series.error();
  }
  const SeriesView& view = series.value();
  if (!view.state.ended || view.state.kept.empty()) {
    return refused("The series has made no final commitment");
  }
  const uint64_t finalSlot = view.state.kept.back().slot;
  const uint64_t slot = host.now().slot;
  if (slot < finalSlot || slot - finalSlot < t.releaseDelaySlots) {
    return refused("The release delay runs to slot " + std::to_string(finalSlot + t.releaseDelaySlots));
  }
  state.status = Status::Released;
  if (auto wrote = writeState(host, state); !wrote) {
    return wrote;
  }
  if (auto freed = host.setHeld(0); !freed) {
    return freed;
  }
  auto balance = nativeBalance(host, host.self());
  if (!balance) {
    return balance.error();
  }
  return balance.value() > 0 ? host.transfer(t.owner, kNative, balance.value()) : Roe<void>{};
}

Roe<void> Program::challenge(Host& host, std::string_view args) const {
  const ProgramAccount& account = host.state();
  auto terms = Terms::decode(account.terms);
  if (!terms) {
    return refused(terms.error().message);
  }
  const Terms& t = terms.value();
  auto read = State::read(account);
  if (!read) {
    return refused(read.error().message);
  }
  State state = read.value();
  // Slashed, it still answers challenges until it settles: a timely one can move its base back (PG038).
  if (state.status != Status::Open && state.status != Status::Slashed) {
    return refused(state.status == Status::Settled ? "The bond was settled" : "The bond was released");
  }
  if (!t.slashableFor(Fault::Unanswered)) {
    return refused("The bond is not slashed for an unanswered challenge: it takes none");
  }
  auto decoded = challenge::Opening::decode(args);
  if (!decoded) {
    return refused(decoded.error().message);
  }
  const challenge::Opening& opening = decoded.value();
  auto series = readSeries(host, t);
  if (!series) {
    return series.error();
  }
  const SeriesView& view = series.value();
  if (state.status == Status::Slashed && host.now().slot > fixSlot(state, t, view.state.kept)) {
    return refused("The bond's last good commitment is fixed: it takes no more challenges");
  }
  // The period it holds the holder to: the statement's, or (a credit applied by a leaf) the leaf's.
  std::optional<series::Kept> period;
  if (opening.hasStatement()) {
    if (t.signerOf(opening.statement) == nullptr) {
      return refused("The statement is not signed by one of the bond's keys");
    }
    if (opening.statement.domain != view.terms.domain) {
      return refused("The statement is not of the series' domain");
    }
    period = view.state.periodOf(opening.statement.sequence);
    if (!period) {
      return refused("Statement " + std::to_string(opening.statement.sequence) +
                     " has no period in the series: not committed yet, or no longer kept");
    }
  } else {
    const uint64_t wanted = opening.credit->period;
    for (const series::Kept& k : view.state.kept) {
      if (k.period == wanted) {
        period = k;
      }
    }
    if (!period) {
      return refused("Period " + std::to_string(wanted) + " is not one the series keeps");
    }
  }
  if (opening.credit) {
    // A genuine debit for a credit (PG039): the payer's own authorization, applied in that period, and
    // the payee's consent to show its leaf.
    const challenge::Opening::Credit& c = *opening.credit;
    const auto start = view.terms.startOf(period->period);
    if (!start) {
      return refused("The period is out of range");
    }
    if (auto owner = challenge::checkOwner(c.payer, t.series, view.terms.domain, *start); !owner) {
      return refused(owner.error().message);
    }
    if (c.byLeaf) {
      auto list = c.credits.root();
      if (!list || c.content.size() != 32) {
        return refused("The payer's leaf does not read");
      }
      const Leaf leaf{
          opening.key,
          owned::contentHash(opening.debited, opening.lastAuth, c.creditedBefore, list.value().hash, c.content),
          opening.amount};
      auto root = c.path.rootFrom(leaf);
      if (c.path.siblings.size() != period->depth || !root || root.value().hash != period->root ||
          root.value().sum != period->total) {
        return refused("The payer's leaf, its last authorization this one, is not in period " +
                       std::to_string(period->period));
      }
    }
    if (auto consent =
            c.consent.check(t.series, owned::authCreditId(opening.lastAuth), c.purpose.payee, host.now().slot);
        !consent) {
      return refused(consent.error().message);
    }
  }

  challenge::Terms ct;
  ct.bond = host.self();
  ct.challenger = host.caller();
  ct.opening = opening;
  ct.statementPeriod = period->period;
  ct.commitment = *period;
  if (opening.target) {
    // Held to the leaf in a later period the series still keeps (PG036).
    const uint64_t target = opening.target->period;
    const auto kept = std::find_if(view.state.kept.begin(), view.state.kept.end(),
                                   [&](const series::Kept& k) { return k.period == target; });
    if (target <= period->period || kept == view.state.kept.end()) {
      return refused("Target period " + std::to_string(target) + " is not a later one the series keeps");
    }
    ct.commitment = *kept;
  }
  for (const series::Kept& k : view.state.kept) {
    if (ct.commitment.period > 0 && k.period == ct.commitment.period - 1) {
      ct.before = k;
    }
  }
  const Network& net = host.network();
  auto params = paramsOf<challenge::Params>(net, BuiltIn::CHALLENGE);
  if (!params) {
    return params.error();
  }
  const challenge::Params& p = params.value();
  const uint64_t window = (p.answerWindowSeconds + net.slotDuration - 1) / std::max<uint64_t>(net.slotDuration, 1);
  ct.deadlineSlot = host.now().slot + window;
  ct.timely = host.now().slot <= ct.commitment.slot + t.checkWindowSlots;

  // The deposit, and the challenge's rent for every renewal its window can meet.
  NewAccount made;
  made.program = BuiltIn::CHALLENGE;
  made.terms = ct.encode();
  made.onEnd = ct.challenger;
  made.capacity = challenge::capacityNeeded();
  auto rent = host.rentOf(made);
  if (!rent) {
    return rent.error();
  }
  const uint64_t renewal = std::max<uint64_t>(net.renewalSeconds, 1);
  const uint64_t periods = (p.answerWindowSeconds + renewal - 1) / renewal + 1;
  const auto rents = mulDiv(rent.value(), periods, 1, false);
  const uint64_t value = host.value();
  if (!rents || *rents > kMaxAmount - p.minDeposit || value < *rents + p.minDeposit) {
    return refused("A challenge pays a deposit of at least " + std::to_string(p.minDeposit) + " and its rent of " +
                   std::to_string(rents.value_or(kMaxAmount)));
  }
  made.amount = value;
  made.held = value - *rents;
  if (auto created = host.create(made); !created) {
    return created.error();
  }
  state.openChallenges += 1;
  if (ct.timely) {
    state.openTimely += 1;
    state.timelyUntil = std::max(state.timelyUntil, ct.deadlineSlot);
  }
  return writeState(host, state);
}

Roe<void> Program::answered(Host& host) const {
  auto caller = host.readAccount(host.caller());
  if (!caller || !caller.value().program || caller.value().program->program != BuiltIn::CHALLENGE) {
    return refused("Only a challenge tells a bond it was answered");
  }
  auto ct = challenge::Terms::decode(caller.value().program->terms);
  if (!ct || ct.value().bond != host.self() ||
      challenge::statusOf(*caller.value().program) != challenge::Status::Answered) {
    return refused("Not an answered challenge of this bond");
  }
  auto read = State::read(host.state());
  if (!read) {
    return refused(read.error().message);
  }
  State state = read.value();
  if (state.openChallenges == 0 || (ct.value().timely && state.openTimely == 0)) {
    return refused("The bond counts no such challenge open");
  }
  state.openChallenges -= 1;
  state.openTimely -= ct.value().timely ? 1 : 0;
  return writeState(host, state);
}

std::string Params::encode() const {
  Writer out;
  out.u8(VERSION).u64(releaseDelayMinSeconds).u32(minRentPeriods).u64(checkWindowMinSeconds).u32(proverShareMax);
  return out.take();
}

Roe<Params> Params::decode(std::string_view bytes) {
  Reader in(bytes);
  // A network made before PG038 states version 1, which every config it updates carries on.
  const uint8_t version = in.u8();
  if (version != VERSION && version != 1) {
    return refused("The bond's parameters are of another version: update needed");
  }
  Params p;
  p.releaseDelayMinSeconds = in.u64();
  p.minRentPeriods = in.u32();
  if (version == VERSION) {
    p.checkWindowMinSeconds = in.u64();
    p.proverShareMax = in.u32();
  }
  if (!in.done()) {
    return refused("The bond's parameters do not read");
  }
  return p;
}

Roe<void> Params::check() const {
  if (releaseDelayMinSeconds > MAX_RELEASE_DELAY_SECONDS) {
    return refused("A bond's least release delay is at most " + std::to_string(MAX_RELEASE_DELAY_SECONDS) + " s");
  }
  if (minRentPeriods < 1 || minRentPeriods > MAX_MIN_RENT_PERIODS) {
    return refused("The least rent periods for a distribution are 1 to " + std::to_string(MAX_MIN_RENT_PERIODS));
  }
  if (checkWindowMinSeconds > MAX_CHECK_WINDOW_SECONDS) {
    return refused("A bond's least check window is at most " + std::to_string(MAX_CHECK_WINDOW_SECONDS) + " s");
  }
  if (proverShareMax > kPartsPerWhole) {
    return refused("A prover's share is at most 10 000 parts in 10 000");
  }
  return {};
}

Lines Params::describe() const {
  return {{"A bond's release delay, least (s)", std::to_string(releaseDelayMinSeconds)},
          {"Rent periods a bond gives a distribution, least", std::to_string(minRentPeriods)},
          {"A bond's check window, least (s)", std::to_string(checkWindowMinSeconds)},
          {"A prover's share, most (parts in 10 000)", std::to_string(proverShareMax)}};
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
  return "bond";
}

namespace {

std::string faultName(Fault fault) {
  switch (fault) {
    case Fault::Equivocation:
      return "equivocation";
    case Fault::Missed:
      return "missed";
    case Fault::Unanswered:
      return "unanswered";
  }
  return "unknown";
}

} // namespace

Lines Program::describeTerms(std::string_view terms) const {
  auto read = Terms::decode(terms);
  if (!read) {
    return {};
  }
  const Terms& t = read.value();
  std::string keys;
  for (const auto& key : t.keys) {
    keys += (keys.empty() ? "" : ", ") + fingerprintOf(key);
  }
  std::string faults;
  for (Fault f : {Fault::Equivocation, Fault::Missed, Fault::Unanswered}) {
    if (t.slashableFor(f)) {
      faults += (faults.empty() ? "" : ", ") + faultName(f);
    }
  }
  return {{"Owner", std::to_string(t.owner)},
          {"Series", std::to_string(t.series)},
          {"Statement keys", keys},
          {"Slashed for", faults.empty() ? "nothing" : faults},
          {"Prover's share (parts in 10 000)", std::to_string(t.proverShare)},
          {"The rest goes to", t.payTo == 0 ? "distributions over the last good commitment" : std::to_string(t.payTo)},
          {"Release delay (slots)", std::to_string(t.releaseDelaySlots)},
          {"Rent periods for each distribution", std::to_string(t.rentPeriods)},
          {"Check window (slots)", std::to_string(t.checkWindowSlots)}};
}

Lines Program::describeCall(uint16_t method, std::string_view args) const {
  switch (method) {
    case M_SLASH: {
      auto read = Slash::decode(args);
      if (!read) {
        return {};
      }
      const Slash& s = read.value();
      Lines lines = {{"Method", "slash"}, {"Fault", faultName(s.fault)}};
      if (s.fault == Fault::Equivocation) {
        lines.emplace_back("Statements", s.first.domain + " #" + std::to_string(s.first.sequence) + ", twice");
      } else if (s.fault == Fault::Unanswered) {
        lines.emplace_back("Challenge", std::to_string(s.challenge));
      }
      return lines;
    }
    case M_RELEASE:
      return {{"Method", "release"}};
    case M_CHALLENGE: {
      auto read = challenge::Opening::decode(args);
      if (!read) {
        return {};
      }
      Lines lines = {{"Method", "challenge"}};
      for (auto& line : read.value().describe()) {
        lines.push_back(std::move(line));
      }
      return lines;
    }
    case M_ANSWERED:
      return {{"Method", "answered (from its challenge)"}};
    case M_SETTLE: {
      auto read = Settlement::decode(args);
      if (!read) {
        return {};
      }
      Lines lines = {{"Method", "settle"}};
      if (!read.value().shards.empty()) {
        lines.emplace_back("Shard nodes", std::to_string(read.value().shards.size()));
      }
      return lines;
    }
    default:
      return {};
  }
}

Lines Program::describeState(const ProgramAccount& account) const {
  auto read = State::read(account);
  if (!read) {
    return {};
  }
  const State& st = read.value();
  const char* status = st.status == Status::Open      ? "open"
                       : st.status == Status::Slashed ? "slashed"
                       : st.status == Status::Settled ? "settled"
                                                      : "released";
  Lines lines = {{"Status", status},
                 {"Challenges open", std::to_string(st.openChallenges)},
                 {"Timely challenges open", std::to_string(st.openTimely)},
                 {"Stake held", std::to_string(account.held)}};
  if (st.badPeriod) {
    lines.emplace_back("Earliest period left unanswered", std::to_string(*st.badPeriod));
    lines.emplace_back("Last good commitment",
                       st.beforeBad ? "period " + std::to_string(st.beforeBad->period) : "none");
  }
  if (st.timelyUntil > 0) {
    lines.emplace_back("Timely challenges run to slot", std::to_string(st.timelyUntil));
  }
  if (st.status != Status::Open && st.status != Status::Released) {
    lines.emplace_back("Slashed at slot", std::to_string(st.slashedAt));
    lines.emplace_back("Late items to prove", std::to_string(st.lateItems));
  }
  return lines;
}

} // namespace pp::ledger::program::bond
