#include "ledger/program/Bond.h"

#include "ledger/common/Utilities.h"
#include "ledger/program/BuiltIn.h"
#include "ledger/program/Bytes.h"
#include "ledger/program/Challenge.h"
#include "ledger/program/Distribution.h"
#include "ledger/program/Series.h"

#include <algorithm>
#include <limits>
#include <optional>

namespace pp::ledger::program::bond {

namespace {

constexpr std::string_view kStateKey = "state";
constexpr uint64_t kStateBytes = 1 + 4;
constexpr uint32_t kPartsPerWhole = 10'000;
constexpr uint64_t kNative = AccountIds::ID_GENESIS;
constexpr uint64_t kMaxSlots = uint64_t{1} << 40;
/** A bond may give its distributions this many renewal periods of rent at most. */
constexpr uint32_t kMaxRentPeriods = 100;
/** Statements, as a slash carries them: a signature, a domain, an ext area. */
constexpr uint64_t kMaxStatementBytes = 16 * 1024;
/** The most levels a slash splits a tree over, and so the shard nodes it may carry (PG042). */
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
  // An id is its creator's choice, and free again once its account ends: whoever holds the id the
  // bond names, the series it answers for is its owner's own (PG045).
  if (terms.value().owner != t.owner) {
    return refused("Series " + std::to_string(t.series) + " has another owner than the bond");
  }
  auto state = series::State::read(terms.value(), *account.value().program);
  if (!state) {
    return refused(state.error().message);
  }
  return SeriesView{std::move(terms).value(), std::move(state).value()};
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
  out.u8(faults).u32(proverShare).u64(payTo).u64(releaseDelaySlots).u32(rentPeriods);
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
  if (!in.done() || status > static_cast<uint8_t>(Status::Released)) {
    return RoeErrorBase("A bond's state does not read");
  }
  state.status = static_cast<Status>(status);
  return state;
}

std::string State::encode() const {
  Writer out;
  out.u8(static_cast<uint8_t>(status)).u32(openChallenges);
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
  out.u32(static_cast<uint32_t>(shards.size()));
  for (const Node& node : shards) {
    out.raw(node.hash).u64(node.sum);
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
  const uint32_t count = in.u32();
  if (count > (uint32_t{1} << kMaxShardLevels)) {
    return RoeErrorBase("A slash carries too many shard nodes");
  }
  for (uint32_t i = 0; i < count && in.ok(); ++i) {
    Node node;
    node.hash = in.raw(32);
    node.sum = in.u64();
    s.shards.push_back(std::move(node));
  }
  if (!in.done()) {
    return RoeErrorBase("A slash does not read");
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
  if (t.proverShare > kPartsPerWhole) {
    return refused("A prover's share is at most 10 000 parts in 10 000");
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
  if (state.status != Status::Open) {
    return refused(state.status == Status::Slashed ? "The bond was slashed" : "The bond was released");
  }
  auto decoded = Slash::decode(args);
  if (!decoded) {
    return refused(decoded.error().message);
  }
  const Slash& s = decoded.value();
  if (!t.slashableFor(s.fault)) {
    return refused("The bond is not slashed for fault " + std::to_string(static_cast<uint8_t>(s.fault)));
  }

  // The proof, and the last good commitment the rest is paid against.
  std::optional<series::Kept> good;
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
    if (!series.value().state.kept.empty()) {
      good = series.value().state.kept.back();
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
    if (!view.state.kept.empty()) {
      good = view.state.kept.back();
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
    if (status == challenge::Status::Answered) {
      return refused("Challenge " + std::to_string(s.challenge) + " was answered");
    }
    auto finalized = host.finalizedSlot();
    if (!finalized) {
      return finalized.error();
    }
    if (finalized.value() <= ct.value().deadlineSlot) {
      return refused("Challenge " + std::to_string(s.challenge) + "'s deadline is not past at the finalized slot " +
                     std::to_string(finalized.value()));
    }
    good = ct.value().before;
    if (status == challenge::Status::Open) {
      // The challenger's deposit goes back: the challenge was right.
      if (auto settled = host.call(s.challenge, challenge::M_SETTLE, {}, 0); !settled) {
        return settled;
      }
    }
  }

  // The stake: the prover's share, then the rest as the terms say.
  const uint64_t stake = account.held;
  state.status = Status::Slashed;
  if (auto wrote = writeState(host, state); !wrote) {
    return wrote;
  }
  if (auto freed = host.setHeld(0); !freed) {
    return freed;
  }
  const uint64_t share = mulDiv(stake, t.proverShare, kPartsPerWhole, false).value_or(0);
  if (share > 0) {
    if (auto paid = host.transfer(host.caller(), kNative, share); !paid) {
      return paid;
    }
  }
  const uint64_t rest = stake - share;
  if (rest == 0) {
    return {};
  }
  if (t.payTo != 0) {
    // An account that ended since the terms named it is the owner's doing, not a reason to refuse
    // the slash: the rest is recycled, as with no tree to pay against (PG029, PG042).
    const auto payee = host.readAccount(t.payTo);
    return host.transfer(payee ? t.payTo : AccountIds::ID_RECYCLE, kNative, rest);
  }
  if (!good || good->total == 0) {
    return host.transfer(AccountIds::ID_RECYCLE, kNative, rest); // no tree to pay against
  }
  return distribute(host, t, *good, s.shards, rest);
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
    return refused(state.status == Status::Slashed ? "The bond was slashed" : "The bond was released");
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
  if (state.status != Status::Open) {
    return refused(state.status == Status::Slashed ? "The bond was slashed" : "The bond was released");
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
  if (t.signerOf(opening.statement) == nullptr) {
    return refused("The statement is not signed by one of the bond's keys");
  }
  if (opening.statement.domain != view.terms.domain) {
    return refused("The statement is not of the series' domain");
  }
  const auto period = view.state.periodOf(opening.statement.sequence);
  if (!period) {
    return refused("Statement " + std::to_string(opening.statement.sequence) +
                   " has no period in the series: not committed yet, or no longer kept");
  }

  challenge::Terms ct;
  ct.bond = host.self();
  ct.challenger = host.caller();
  ct.opening = opening;
  ct.commitment = *period;
  for (const series::Kept& k : view.state.kept) {
    if (period->period > 0 && k.period == period->period - 1) {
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
  if (state.openChallenges == 0) {
    return refused("The bond has no challenge open");
  }
  state.openChallenges -= 1;
  return writeState(host, state);
}

std::string Params::encode() const {
  Writer out;
  out.u8(VERSION).u64(releaseDelayMinSeconds).u32(minRentPeriods);
  return out.take();
}

Roe<Params> Params::decode(std::string_view bytes) {
  Reader in(bytes);
  if (in.u8() != VERSION) {
    return refused("The bond's parameters are of another version: update needed");
  }
  Params p;
  p.releaseDelayMinSeconds = in.u64();
  p.minRentPeriods = in.u32();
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
  return {};
}

Lines Params::describe() const {
  return {{"A bond's release delay, least (s)", std::to_string(releaseDelayMinSeconds)},
          {"Rent periods a bond gives a distribution, least", std::to_string(minRentPeriods)}};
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
          {"Rent periods for each distribution", std::to_string(t.rentPeriods)}};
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
      if (!s.shards.empty()) {
        lines.emplace_back("Shard nodes", std::to_string(s.shards.size()));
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
      const challenge::Opening& o = read.value();
      Lines lines = {
          {"Method", "challenge"},
          {"Claim", o.kind == challenge::Kind::Included ? "the statement is in its commitment" : "the leaf holds"},
          {"Statement", o.statement.domain + " #" + std::to_string(o.statement.sequence)}};
      if (o.kind == challenge::Kind::Holds) {
        lines.emplace_back("Leaf", hexOf(o.key));
        lines.emplace_back("At least", std::to_string(o.amount));
      }
      return lines;
    }
    case M_ANSWERED:
      return {{"Method", "answered (from its challenge)"}};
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
  const char* status = st.status == Status::Open ? "open" : st.status == Status::Slashed ? "slashed" : "released";
  return {{"Status", status},
          {"Challenges open", std::to_string(st.openChallenges)},
          {"Stake held", std::to_string(account.held)}};
}

} // namespace pp::ledger::program::bond
