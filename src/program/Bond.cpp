#include "ledger/program/Bond.h"

#include "ledger/common/Utilities.h"
#include "ledger/program/BuiltIn.h"
#include "ledger/program/Bytes.h"
#include "ledger/program/Challenge.h"
#include "ledger/program/Distribution.h"
#include "ledger/program/Owner.h"
#include "ledger/program/Series.h"
#include "ledger/program/Vault.h"

#include <algorithm>
#include <limits>
#include <optional>

namespace pp::ledger::program::bond {

namespace {

constexpr std::string_view kStateKey = "state";
/** With a vault, its timely challenges open by period (PG047). */
constexpr std::string_view kTimelyKey = "timely";
/**
 * Status, the two counts, the bad period and the commitment before it, and the newest commitment at
 * the slash, each with its flag.
 */
constexpr uint64_t kStateBytes = 1 + 4 + 4 + 1 + 8 + 1 + series::Kept::BYTES + 1 + series::Kept::BYTES;
constexpr size_t kTermsHashBytes = 32;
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

/** The series at `t.series`, as `account` reads, for bond `bondId`: the one its terms bind (PG045, PG046). */
Roe<SeriesView> seriesOf(const Roe<AccountView>& account, const Terms& t, uint64_t bondId) {
  if (!account || !account.value().program || account.value().program->program != BuiltIn::SERIES) {
    return refused("The bond's series " + std::to_string(t.series) + " is not there");
  }
  auto terms = series::Terms::decode(account.value().program->terms);
  if (!terms || terms.value().bond != bondId || terms.value().vault != t.vault) {
    return refused("Series " + std::to_string(t.series) + " names another bond or vault");
  }
  // An id is its creator's choice, and free again once its account ends: whoever holds the id the
  // bond names, the series it answers for is its owner's own (PG045).
  if (terms.value().owner != t.owner) {
    return refused("Series " + std::to_string(t.series) + " has another owner than the bond");
  }
  // And it is the series the bond was made for: one made again at the id has other terms (PG046).
  if (series::termsHash(account.value().program->terms) != t.seriesTerms) {
    return refused("Series " + std::to_string(t.series) + " is not the one the bond was made for");
  }
  auto state = series::State::read(terms.value(), *account.value().program);
  if (!state) {
    return refused(state.error().message);
  }
  return SeriesView{std::move(terms).value(), std::move(state).value()};
}

Roe<SeriesView> readSeries(Host& host, const Terms& t) {
  return seriesOf(host.readAccount(t.series), t, host.self());
}

/** The commitment the series keeps for `period`, or none. */
std::optional<series::Kept> keptFor(const series::State& state, uint64_t period) {
  for (const series::Kept& k : state.kept) {
    if (k.period == period) {
      return k;
    }
  }
  return std::nullopt;
}

/**
 * An equivocation's proof (§ 9.3): two contents for one sequence; or, of an owned leaf (PG033, PG039),
 * `debited` going down between two statements or two committed leaves, a leaf breaking the sum rule,
 * or a later leaf of its chain below the floor the earlier one set.
 */
Roe<void> checkEquivocation(const Terms& t, const SeriesView& view, const Slash& s) {
  const std::string& domain = view.terms.domain;
  if (s.form == Equivocation::Contents || s.form == Equivocation::Debited) {
    if (t.signerOf(s.first) == nullptr || t.signerOf(s.second) == nullptr) {
      return refused("The two statements are not signed by one of the bond's keys");
    }
    if (s.first.domain != domain || s.second.domain != domain) {
      return refused("The two statements are not of the series' domain");
    }
  }
  switch (s.form) {
    case Equivocation::Contents: {
      const std::string* key = t.signerOf(s.first);
      if (!s.second.verify(*key) || s.first.sequence != s.second.sequence ||
          s.first.contentHash == s.second.contentHash) {
        return refused("The two statements are not one sequence of the series' domain with two contents");
      }
      return {};
    }
    case Equivocation::Debited: {
      const Named& a = s.firstNames;
      const Named& b = s.secondNames;
      if (s.first.sequence >= s.second.sequence) {
        return refused("The first statement is not the earlier in sequence");
      }
      if (s.first.contentHash != Leaf::leafStatementHash(a.key, a.amount, a.debited, a.lastAuth, a.other) ||
          s.second.contentHash != Leaf::leafStatementHash(b.key, b.amount, b.debited, b.lastAuth, b.other)) {
        return refused("A statement does not name the leaf the slash says");
      }
      if (!Leaf{a.key, std::string(32, '\0'), 0}.owned()) {
        return refused("The leaf is not an owned leaf: a service's own keeps no running total");
      }
      if (!s.link) {
        if (a.key != b.key) {
          return refused("The two statements name two leaves: across periods, the chain links them");
        }
      } else {
        // Across periods: the earlier one's chain state and its owner's ids give both keys (PG036).
        const auto from = view.state.periodOf(s.first.sequence);
        const auto to = view.state.periodOf(s.second.sequence);
        if (!from || !to || from->period >= to->period) {
          return refused("The statements are not of two periods the series keeps, the first the earlier");
        }
        const auto keys = owned::chainKeys(s.link->ids, s.link->state, to->period - from->period + 1);
        if (s.link->state.size() != 32 || keys.front() != a.key || keys.back() != b.key) {
          return refused("The chain does not link the two statements' leaves");
        }
      }
      if (b.debited >= a.debited) {
        return refused("The later statement's debited is not below the earlier one's");
      }
      return {};
    }
    case Equivocation::SumRule: {
      if (auto ok = checkOpened(view.state, s.leaf); !ok) {
        return ok;
      }
      const OpenedLeaf& l = s.leaf;
      const uint64_t listTotal = l.credits.root().value().sum;
      if (owned::keepsSumRule(l.amount, l.debited, l.creditedBefore, listTotal)) {
        return refused("The leaf keeps the sum rule");
      }
      return {};
    }
    case Equivocation::Chain: {
      const OpenedLeaf& a = s.leaf;
      const OpenedLeaf& b = s.laterLeaf;
      if (!s.link || a.period >= b.period) {
        return refused("Two leaves of one chain, the first in the earlier period, and what links them");
      }
      const auto keys = owned::chainKeys(s.link->ids, s.link->state, b.period - a.period + 1);
      if (s.link->state.size() != 32 || keys.front() != a.key || keys.back() != b.key) {
        return refused("The chain does not link the two leaves");
      }
      if (auto ok = checkOpened(view.state, a); !ok) {
        return ok;
      }
      if (auto ok = checkOpened(view.state, b); !ok) {
        return ok;
      }
      if (b.debited >= a.debited && owned::wideSum(b.creditedBefore, 0) >= owned::wideSum(a.amount, a.debited)) {
        return refused("The later leaf keeps the earlier one's debited and floor");
      }
      return {};
    }
  }
  return refused("An equivocation of an unknown form");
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

/** What a slash keeps of the stake for rent: the bond's own, freed from `held`, and its vault's, paid to it. */
struct RentKept {
  uint64_t own{0};
  uint64_t vault{0};
  uint64_t total() const { return own + vault; }
};

/**
 * At a slash, what of the stake pays the bond's rent and its vault's through the slot `settle` may be
 * needed by (PG047): the later of the first slot it can run (the newest commitment's slot plus the check
 * window, an answer window and the finality lag) and the slash's, plus a check window to call it in. What
 * each already has above `held` counts first; where the stake can't cover the rest, it keeps what there is.
 */
Roe<RentKept> rentToSettle(Host& host, const Terms& t, const State& state) {
  const Network& net = host.network();
  const uint64_t now = host.now().slot;
  const uint64_t slot = std::max<uint64_t>(net.slotDuration, 1);
  const uint64_t finality = (net.finalitySeconds + slot - 1) / slot;
  const uint64_t from = state.newestAtSlash ? state.newestAtSlash->slot : now;
  uint64_t until = from;
  for (const uint64_t part : {t.checkWindowSlots, answerWindowSlots(net), finality}) {
    until = part > std::numeric_limits<uint64_t>::max() - until ? std::numeric_limits<uint64_t>::max() : until + part;
  }
  until = std::max(until, now);
  until = t.checkWindowSlots > std::numeric_limits<uint64_t>::max() - until ? std::numeric_limits<uint64_t>::max()
                                                                            : until + t.checkWindowSlots;

  // What `account` still needs through `until`, past what it has above `held`.
  auto short_ = [&](const AccountView& view) -> Roe<uint64_t> {
    const ProgramAccount& p = *view.program;
    auto rent = host.rentOf(NewAccount{p.program, p.terms, p.onEnd, p.capacity, 0, p.nativeHeld()});
    if (!rent) {
      return rent.error();
    }
    const uint64_t needed = series::rentThrough(until, now, rent.value(), net).value_or(kMaxAmount);
    const uint64_t has = series::rentBalanceOf(view);
    return needed > has ? needed - has : 0;
  };
  const uint64_t stake = host.state().nativeHeld();
  RentKept kept;
  auto self = host.readAccount(host.self());
  if (!self) {
    return self.error();
  }
  auto own = short_(self.value());
  if (!own) {
    return own.error();
  }
  kept.own = std::min(stake, own.value());
  if (t.vault != 0) {
    // A vault already gone needs nothing kept.
    if (auto vault = host.readAccount(t.vault); vault && vault.value().program) {
      auto needs = short_(vault.value());
      if (!needs) {
        return needs.error();
      }
      kept.vault = std::min(stake - kept.own, needs.value());
    }
  }
  return kept;
}

/**
 * With a vault, a timely challenge of `period` opened (`opened`) or ended in the count by period
 * (PG047). Without one, nothing is counted by period.
 */
Roe<void> countTimely(Host& host, const Terms& t, uint64_t period, bool opened) {
  if (t.vault == 0) {
    return {};
  }
  auto read = Timely::read(host.state(), t.timelyPeriods);
  if (!read) {
    return refused(read.error().message);
  }
  Timely timely = std::move(read).value();
  if (opened) {
    timely.open(period);
  } else if (!timely.close(period)) {
    return refused("The bond counts no timely challenge of period " + std::to_string(period) + " open");
  }
  return host.writeStorage(kTimelyKey, 0, timely.encode());
}

} // namespace

/**
 * `rest` into distributions over `good` (§ 9.3, PG016), each with `rentPeriods` of rent: one over the whole tree when it fits a
 * shard, else one per non-empty node at the shard level, each given its rent for the bond's window
 * first and a pot pro rata to its sum. Too little to pay the rents: all of it to the recycle account,
 * as are what rounding leaves and, through their `onEnd`, what holders leave unclaimed (PG029).
 */
Roe<void> distribute(Host& host, uint32_t rentPeriods, const series::Kept& good, const std::vector<Node>& shards,
                     uint64_t rest, uint64_t tokenId) {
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
    shard.terms.tokenId = tokenId;
    shard.terms.root = node.hash;
    shard.terms.total = node.sum;
    shard.terms.depth = depth;
    shard.account.program = BuiltIn::DISTRIBUTION;
    shard.account.terms = shard.terms.encode();
    shard.account.onEnd = AccountIds::ID_RECYCLE;
    shard.account.capacity = shard.terms.capacityNeeded();
    auto rent = host.rentOf(shard.account);
    if (!rent) {
      return rent.error();
    }
    const auto window = mulDiv(rent.value(), rentPeriods, 1, false);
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

Roe<void> checkOpened(const series::State& state, const OpenedLeaf& l) {
  const auto kept = keptFor(state, l.period);
  if (!kept) {
    return refused("Period " + std::to_string(l.period) + " is not one the series keeps");
  }
  auto list = l.credits.root();
  if (!list) {
    return refused(list.error().message);
  }
  const Leaf leaf{l.key, owned::contentHash(l.debited, l.lastAuth, l.creditedBefore, list.value().hash, l.content),
                  l.amount};
  if (l.lastAuth.size() != 32 || l.content.size() != 32 || !leaf.check() || !leaf.owned()) {
    return refused("The leaf is not an owned leaf that reads");
  }
  auto root = l.path.rootFrom(leaf);
  if (l.path.siblings.size() != kept->depth || !root || root.value().hash != kept->root ||
      root.value().sum != kept->total) {
    return refused("The leaf is not in period " + std::to_string(l.period) + "'s commitment");
  }
  return {};
}

std::string Terms::encode() const {
  Writer out;
  out.u8(VERSION).u64(tokenId).u64(owner).u64(series).u8(static_cast<uint8_t>(keys.size()));
  for (const std::string& key : keys) {
    out.lenBytes(key);
  }
  out.u8(faults).u32(proverShare).u64(payTo).u64(releaseDelaySlots).u32(rentPeriods).u64(checkWindowSlots);
  out.raw(seriesTerms).u64(vault).u32(timelyPeriods);
  return out.take();
}

ResultOrError<Terms, RoeErrorBase> Terms::decode(std::string_view bytes) {
  Reader in(bytes);
  if (in.u8() != VERSION) {
    return RoeErrorBase("A bond's terms are of another version: update needed");
  }
  Terms t;
  t.tokenId = in.u64();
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
  t.seriesTerms = in.raw(kTermsHashBytes);
  t.vault = in.u64();
  t.timelyPeriods = in.u32();
  if (!in.done()) {
    return RoeErrorBase("A bond's terms do not read");
  }
  if (!isTokenId(t.tokenId)) {
    return RoeErrorBase("A bond's terms name no token: " + std::to_string(t.tokenId));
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
  const uint8_t hasNewest = in.u8();
  const std::string newest = in.raw(series::Kept::BYTES);
  if (!in.done() || status > static_cast<uint8_t>(Status::Settled) || hasBad > 1 || hasBefore > hasBad ||
      hasNewest > 1 || state.openTimely > state.openChallenges) {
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
  if (hasNewest == 1) {
    auto kept = series::Kept::decode(newest);
    if (!kept) {
      return RoeErrorBase("A bond's state does not read");
    }
    state.newestAtSlash = std::move(kept).value();
  }
  return state;
}

std::string State::encode() const {
  Writer out;
  out.u8(static_cast<uint8_t>(status)).u32(openChallenges).u32(openTimely);
  out.u8(badPeriod ? 1 : 0).u64(badPeriod.value_or(0));
  out.u8(beforeBad ? 1 : 0).raw(beforeBad ? beforeBad->encode() : std::string(series::Kept::BYTES, '\0'));
  out.u8(newestAtSlash ? 1 : 0).raw(newestAtSlash ? newestAtSlash->encode() : std::string(series::Kept::BYTES, '\0'));
  return out.take();
}

uint64_t capacityNeeded(const Terms& terms) {
  const uint64_t state = ProgramAccount::kEntryOverhead + kStateKey.size() + kStateBytes;
  if (terms.timelyPeriods == 0) {
    return state;
  }
  return state + ProgramAccount::kEntryOverhead + kTimelyKey.size() + Timely::ENTRY_BYTES +
         uint64_t{terms.timelyPeriods} * Timely::ENTRY_BYTES;
}

ResultOrError<Timely, RoeErrorBase> Timely::read(const ProgramAccount& account, uint32_t periods) {
  Timely t;
  t.ring.assign(periods, {0, 0});
  const auto it = account.storage.find(std::string(kTimelyKey));
  if (it == account.storage.end()) {
    return t;
  }
  Reader in(it->second);
  t.stuckPeriod = in.u64();
  t.stuckCount = in.u32();
  for (auto& [period, count] : t.ring) {
    period = in.u64();
    count = in.u32();
  }
  if (!in.done()) {
    return RoeErrorBase("A bond's count of timely challenges does not read");
  }
  return t;
}

std::string Timely::encode() const {
  Writer out;
  out.u64(stuckPeriod).u32(stuckCount);
  for (const auto& [period, count] : ring) {
    out.u64(period).u32(count);
  }
  return out.take();
}

void Timely::open(uint64_t period) {
  if (ring.empty()) {
    return;
  }
  auto& [held, count] = ring[period % ring.size()];
  if (count > 0 && held != period) {
    // Its challenges are past answering: they end only in a slash, and the lowest of them holds.
    stuckPeriod = stuckCount == 0 ? held : std::min(stuckPeriod, held);
    stuckCount += count;
    count = 0;
  }
  held = period;
  count += 1;
}

bool Timely::close(uint64_t period) {
  if (ring.empty()) {
    return true;
  }
  auto& [held, count] = ring[period % ring.size()];
  if (count > 0 && held == period) {
    count -= 1;
    return true;
  }
  if (stuckCount == 0) {
    return false;
  }
  stuckCount -= 1;
  if (stuckCount == 0) {
    stuckPeriod = 0;
  }
  return true;
}

std::optional<uint64_t> Timely::lowest() const {
  std::optional<uint64_t> low;
  if (stuckCount > 0) {
    low = stuckPeriod;
  }
  for (const auto& [period, count] : ring) {
    if (count > 0 && (!low || period < *low)) {
      low = period;
    }
  }
  return low;
}

uint64_t answerWindowSlots(const Network& net) {
  challenge::Params p; // a network that sets none: a new network's
  if (const std::string* bytes = net.paramsOf(BuiltIn::CHALLENGE)) {
    if (auto set = readParams<challenge::Params>(*bytes)) {
      p = set.value();
    }
  }
  const uint64_t slot = std::max<uint64_t>(net.slotDuration, 1);
  return (p.answerWindowSeconds + slot - 1) / slot;
}

std::optional<uint64_t> timelyPeriodsNeeded(const series::Terms& s, uint64_t checkWindowSlots, const Network& net) {
  if (s.periodSlots == 0) {
    return std::nullopt;
  }
  uint64_t span = 0;
  for (const uint64_t part : {s.deadlineSlots, s.graceSlots, checkWindowSlots, answerWindowSlots(net)}) {
    if (part > std::numeric_limits<uint64_t>::max() - span) {
      return std::nullopt;
    }
    span += part;
  }
  return span / s.periodSlots + 1;
}

namespace {

constexpr size_t kHashBytes = 32;
constexpr uint64_t kMaxIdsBytes = 1 + 32 + 32 + 8;
constexpr uint64_t kMaxListOpeningBytes = 2 * (32 + 8) + 1 + 4 + Leaf::MAX_KEY_BYTES;

void writeNamed(Writer& out, const Named& n) {
  out.lenBytes(n.key).u64(n.amount).u64(n.debited).raw(n.lastAuth).raw(n.other);
}

Named readNamed(Reader& in) {
  Named n;
  n.key = in.lenBytes(Leaf::MAX_KEY_BYTES);
  n.amount = in.u64();
  n.debited = in.u64();
  n.lastAuth = in.raw(kHashBytes);
  n.other = in.raw(kHashBytes);
  return n;
}

void writeOpened(Writer& out, const OpenedLeaf& l) {
  out.u64(l.period).lenBytes(l.key).u64(l.amount).u64(l.debited).raw(l.lastAuth).u64(l.creditedBefore);
  out.lenBytes(l.credits.encode()).raw(l.content).raw(l.path.encode());
}

ResultOrError<OpenedLeaf, RoeErrorBase> readOpened(Reader& in) {
  OpenedLeaf l;
  l.period = in.u64();
  l.key = in.lenBytes(Leaf::MAX_KEY_BYTES);
  l.amount = in.u64();
  l.debited = in.u64();
  l.lastAuth = in.raw(kHashBytes);
  l.creditedBefore = in.u64();
  auto credits = owned::ListOpening::decode(in.lenBytes(kMaxListOpeningBytes));
  if (!credits) {
    return RoeErrorBase("A slash's credit list does not read: " + credits.error().message);
  }
  l.credits = std::move(credits).value();
  l.content = in.raw(kHashBytes);
  auto path = Path::read(in);
  if (!path) {
    return path.error();
  }
  l.path = std::move(path).value();
  return l;
}

void writeLink(Writer& out, const Link& link) {
  out.raw(link.state).lenBytes(link.ids.encode());
}

ResultOrError<Link, RoeErrorBase> readLink(Reader& in) {
  Link link;
  link.state = in.raw(kHashBytes);
  auto ids = owned::Ids::decode(in.lenBytes(kMaxIdsBytes));
  if (!ids) {
    return RoeErrorBase("A slash's owner ids do not read");
  }
  link.ids = std::move(ids).value();
  return link;
}

} // namespace

std::string Slash::encode() const {
  Writer out;
  out.u8(VERSION).u8(static_cast<uint8_t>(fault));
  if (fault == Fault::Equivocation) {
    out.u8(static_cast<uint8_t>(form));
    if (form == Equivocation::Contents) {
      out.lenBytes(first.encode()).lenBytes(second.encode());
    } else if (form == Equivocation::Debited) {
      out.lenBytes(first.encode());
      writeNamed(out, firstNames);
      out.lenBytes(second.encode());
      writeNamed(out, secondNames);
      out.u8(link ? 1 : 0);
      if (link) {
        writeLink(out, *link);
      }
    } else if (form == Equivocation::SumRule) {
      writeOpened(out, leaf);
    } else {
      writeOpened(out, leaf);
      writeOpened(out, laterLeaf);
      writeLink(out, link.value_or(Link{}));
    }
  } else if (fault == Fault::Unanswered) {
    out.u64(challenge);
  }
  return out.take();
}

ResultOrError<Slash, RoeErrorBase> Slash::decode(std::string_view bytes) {
  Reader in(bytes);
  const uint8_t version = in.u8();
  if (version != VERSION && version != 1) {
    return RoeErrorBase("A slash of another version: update needed");
  }
  Slash s;
  const uint8_t fault = in.u8();
  if (fault == static_cast<uint8_t>(Fault::Equivocation)) {
    s.fault = Fault::Equivocation;
    const uint8_t form = version == 1 ? static_cast<uint8_t>(Equivocation::Contents) : in.u8();
    auto statement = [&in]() { return Statement::decode(in.lenBytes(kMaxStatementBytes)); };
    if (form == static_cast<uint8_t>(Equivocation::Contents)) {
      auto first = statement();
      auto second = statement();
      if (!first || !second) {
        return RoeErrorBase("A slash's statements do not read");
      }
      s.first = std::move(first).value();
      s.second = std::move(second).value();
    } else if (form == static_cast<uint8_t>(Equivocation::Debited)) {
      s.form = Equivocation::Debited;
      auto first = statement();
      s.firstNames = readNamed(in);
      auto second = statement();
      s.secondNames = readNamed(in);
      if (!first || !second) {
        return RoeErrorBase("A slash's statements do not read");
      }
      s.first = std::move(first).value();
      s.second = std::move(second).value();
      const uint8_t linked = in.u8();
      if (linked > 1) {
        return RoeErrorBase("A slash does not read");
      }
      if (linked == 1) {
        auto link = readLink(in);
        if (!link) {
          return link.error();
        }
        s.link = std::move(link).value();
      }
    } else if (form == static_cast<uint8_t>(Equivocation::SumRule) ||
               form == static_cast<uint8_t>(Equivocation::Chain)) {
      s.form = static_cast<Equivocation>(form);
      auto leaf = readOpened(in);
      if (!leaf) {
        return leaf.error();
      }
      s.leaf = std::move(leaf).value();
      if (s.form == Equivocation::Chain) {
        auto later = readOpened(in);
        if (!later) {
          return later.error();
        }
        s.laterLeaf = std::move(later).value();
        auto link = readLink(in);
        if (!link) {
          return link.error();
        }
        s.link = std::move(link).value();
      }
    } else {
      return RoeErrorBase("An equivocation of form " + std::to_string(form) + ": update needed");
    }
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
  // The series comes first, its owner's, naming this bond, with the terms the bond binds (PG045, PG046).
  if (!creation.readAccount || !creation.rentOf) {
    return refused("A bond's creation reads its series, and nothing reads accounts here");
  }
  const auto seriesAccount = creation.readAccount(t.series);
  auto series = seriesOf(seriesAccount, t, creation.accountId);
  if (!series) {
    return series.error();
  }
  if (t.faults == 0 || (t.faults & ~Terms::ALL_FAULTS) != 0) {
    return refused("A bond is slashed for at least one of the three faults, and no other");
  }
  // With a vault the bond comes last (PG047): the vault is there, the series' owner's, naming the series
  // and this bond; and the holders' money is never at a named account's mercy.
  if (t.vault != 0) {
    auto vaultAccount = creation.readAccount(t.vault);
    if (!vaultAccount || !vaultAccount.value().program || vaultAccount.value().program->program != BuiltIn::VAULT) {
      return refused("The bond's vault " + std::to_string(t.vault) + " is not there");
    }
    auto vaultTerms = vault::Terms::decode(vaultAccount.value().program->terms);
    if (!vaultTerms || vaultTerms.value().series != t.series || vaultTerms.value().bond != creation.accountId ||
        vaultTerms.value().owner != t.owner) {
      return refused("Vault " + std::to_string(t.vault) + " backs another series or bond, or has another owner");
    }
    if (t.faults != Terms::ALL_FAULTS || t.payTo != 0) {
      return refused("A bond with a vault is slashed for all three faults and pays its rest into distributions");
    }
    if (vaultTerms.value().tokenId != t.tokenId) {
      return refused("Vault " + std::to_string(t.vault) + " is of another token than the bond");
    }
  }
  // One token per set (PG052): the stake, a slash and the late fee are in the series' token.
  if (series.value().terms.tokenId != t.tokenId) {
    return refused("Series " + std::to_string(t.series) + " is of another token than the bond");
  }
  if (!tokenTaken(t.tokenId)) {
    return refused("A bond's token is not taken under the rules in force: " + std::to_string(t.tokenId));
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
  // With a vault, a count of its timely challenges by period over every period that can still have one
  // answerable (PG047); without, none.
  if (t.vault == 0 && t.timelyPeriods != 0) {
    return refused("A bond counts its timely challenges by period only with a vault");
  }
  if (t.vault != 0) {
    const auto needed = timelyPeriodsNeeded(series.value().terms, t.checkWindowSlots, net);
    if (!needed || *needed > Timely::MAX_PERIODS || t.timelyPeriods < *needed ||
        t.timelyPeriods > Timely::MAX_PERIODS) {
      return refused("A bond with a vault counts its timely challenges over " +
                     (needed ? std::to_string(*needed) : std::string("too many")) + " to " +
                     std::to_string(Timely::MAX_PERIODS) + " periods");
    }
  }
  if (creation.account.capacity < capacityNeeded(t)) {
    return refused("A bond needs a capacity of " + std::to_string(capacityNeeded(t)) + " bytes");
  }
  // Its series lives through period 0's grace, its finality and a check window, as after a
  // commitment of the period before it (PG046).
  const auto until = series::livesThrough(series.value().terms, 0, t.checkWindowSlots, net);
  if (!until) {
    return refused("The series' windows run past any slot");
  }
  const uint64_t now = creation.now.slot;
  if (auto paid = series::checkAccountRentThrough("The series", seriesAccount, *until, now, creation.rentOf, net);
      !paid) {
    return paid;
  }
  // So does the bond itself, from what it is made with above its stake, and its vault (PG047).
  auto ownRent = creation.rentOf(creation.account);
  if (!ownRent) {
    return ownRent.error();
  }
  if (auto paid = series::checkRentThrough(
          "The bond", *until, now, creation.account.amount - std::min(creation.account.amount, creation.account.held),
          ownRent.value(), net);
      !paid) {
    return paid;
  }
  if (t.vault != 0) {
    return series::checkAccountRentThrough("The vault", creation.readAccount(t.vault), *until, now, creation.rentOf,
                                           net);
  }
  return {};
}

std::optional<uint64_t> Program::tokenOf(std::string_view terms) const {
  auto decoded = Terms::decode(terms);
  return decoded ? std::optional<uint64_t>(decoded.value().tokenId) : std::nullopt;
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
    if (auto proven = checkEquivocation(t, series.value(), s); !proven) {
      return proven;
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
      if (auto counted = countTimely(host, t, ct.value().commitment.period, false); !counted) {
        return counted;
      }
      if (!state.badPeriod || ct.value().commitment.period < *state.badPeriod) {
        state.badPeriod = ct.value().commitment.period;
        state.beforeBad = ct.value().before;
      }
    }
    if (auto settled = host.call(s.challenge, challenge::M_SETTLE, {}, 0); !settled) {
      return settled;
    }
    prover = ct.value().challenger;
  }

  // The prover's share now; the rest stays held until `settle`.
  uint64_t share = 0;
  RentKept rent;
  if (slashing) {
    state.status = Status::Slashed;
    // The series commits no more: what `settle` needs of it is kept now, so a series gone later takes
    // nothing with it (PG046). With no series to read, nothing was committed that a slash pays over.
    if (auto series = readSeries(host, t); series && !series.value().state.kept.empty()) {
      state.newestAtSlash = series.value().state.kept.back();
    }
    // Nothing after a slash depends on the owner paying: the stake pays the rent through `settle`
    // first, its own and its vault's (PG047).
    auto kept = rentToSettle(host, t, state);
    if (!kept) {
      return kept.error();
    }
    rent = kept.value();
    share = mulDiv(account.nativeHeld() - rent.total(), t.proverShare, kPartsPerWhole, false).value_or(0);
  }
  if (auto wrote = writeState(host, state); !wrote) {
    return wrote;
  }
  if (share == 0 && rent.total() == 0) {
    return {};
  }
  if (auto kept = host.setHeld(account.nativeHeld() - rent.total() - share); !kept) {
    return kept;
  }
  if (rent.vault > 0) {
    if (auto paid = host.transfer(t.vault, kNative, rent.vault); !paid) {
      return paid;
    }
  }
  return share > 0 ? host.transfer(prover, kNative, share) : Roe<void>{};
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
  // The newest commitment as the slash kept it: the series is not read (PG046).
  const std::optional<series::Kept>& newest = state.newestAtSlash;
  if (newest) {
    const uint64_t windowEnd = newest->slot + t.checkWindowSlots;
    if (host.now().slot <= windowEnd) {
      return refused("The newest commitment's check window runs to slot " + std::to_string(windowEnd));
    }
  }

  // The last good commitment: the one before the earliest period a timely challenge was left unanswered
  // on, or else the newest, which every owner had time to check.
  std::optional<series::Kept> good;
  if (state.badPeriod) {
    good = state.beforeBad;
  } else {
    good = newest;
  }
  uint64_t rest = account.nativeHeld();
  state.status = Status::Settled;
  if (auto wrote = writeState(host, state); !wrote) {
    return wrote;
  }
  if (auto freed = host.setHeld(0); !freed) {
    return freed;
  }
  if (t.vault != 0) {
    // The vault gives up what the good tree's leaves hold: it keeps the payouts that tree covers, the
    // deposits it doesn't count and its own rent, and pays the rest here (§ 9.6, PG047). One already
    // gone holds nothing.
    if (auto vaultAccount = host.readAccount(t.vault); vaultAccount && vaultAccount.value().program) {
      const auto nativeNow = [&host]() -> Roe<uint64_t> {
        auto self = host.readAccount(host.self());
        if (!self) {
          return self.error();
        }
        const auto it = self.value().wallet.mBalances.find(kNative);
        return it == self.value().wallet.mBalances.end() || it->second < 0 ? uint64_t{0}
                                                                           : static_cast<uint64_t>(it->second);
      };
      auto before = nativeNow();
      if (!before) {
        return before.error();
      }
      const vault::DrainArgs drain{good.has_value(), good ? good->period : 0, good ? good->deposits : 0};
      if (auto drained = host.call(t.vault, vault::M_DRAIN, drain.encode(), 0); !drained) {
        return drained;
      }
      auto after = nativeNow();
      if (!after) {
        return after.error();
      }
      rest += after.value() > before.value() ? after.value() - before.value() : 0;
    }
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
  return distribute(host, t.rentPeriods, *good, decoded.value().shards, rest, t.tokenId);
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
  // The holders' money goes out before the owner's stake: its vault is closed first, which anyone may
  // do once the release delay has passed (PG047).
  if (t.vault != 0) {
    auto vaultAccount = host.readAccount(t.vault);
    if (!vaultAccount || !vaultAccount.value().program) {
      return refused("The bond's vault " + std::to_string(t.vault) + " is not there");
    }
    auto vaultState = vault::State::read(*vaultAccount.value().program);
    if (!vaultState || vaultState.value().phase == vault::Phase::Open) {
      return refused("The bond's vault " + std::to_string(t.vault) + " is not closed yet");
    }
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
  // The period it holds the holder to: the statement's, or (a credit applied by a leaf) the leaf's.
  std::optional<series::Kept> period;
  if (opening.deposit) {
    // A deposit of the bond's vault, for the Account ID its reference opens to, held to the commitment
    // that first counts it (PG039, PG047 (9)), with the payee's consent to show its leaf.
    const challenge::Opening::DepositCredit& d = *opening.deposit;
    if (t.vault == 0 || d.vault != t.vault) {
      return refused("The deposit is not of the bond's vault");
    }
    auto vaultAccount = host.readAccount(t.vault);
    if (!vaultAccount || !vaultAccount.value().program) {
      return refused("The bond's vault " + std::to_string(t.vault) + " is not there");
    }
    const ProgramAccount& v = *vaultAccount.value().program;
    auto vaultTerms = vault::Terms::decode(v.terms);
    auto vaultState = vault::State::read(v);
    if (!vaultTerms || !vaultState) {
      return refused("The bond's vault does not read");
    }
    auto record = vault::depositAt(v, vaultTerms.value(), vaultState.value(), d.number);
    if (!record) {
      return refused(record.error().message);
    }
    if (d.accountId.size() != 32 || d.refNonce.size() != 32 ||
        vault::depositReference(d.accountId, d.refNonce) != record.value().reference) {
      return refused("The reference does not open to that Account ID");
    }
    const uint64_t left = record.value().left - record.value().returning;
    if (opening.amount == 0 || opening.amount > left) {
      return refused("Deposit " + std::to_string(d.number) + " has " + std::to_string(left) +
                     " left: a challenge holds the holder to 1 to that");
    }
    for (const series::Kept& k : view.state.kept) {
      if (k.deposits > d.number) {
        period = k;
        break;
      }
    }
    if (!period) {
      return refused("No commitment the series keeps counts deposit " + std::to_string(d.number) + " first");
    }
    if (period->period > 0 && period->period == view.state.kept.front().period) {
      // A commitment the ring dropped may have counted it first: that one is no longer kept to answer for.
      return refused("The commitment that first counts deposit " + std::to_string(d.number) +
                     " may be one the series no longer keeps");
    }
    owned::Ids payee;
    payee.accountId = d.accountId;
    if (auto consent = d.consent.check(t.series, owned::depositCreditId(t.vault, d.number), payee, host.now().slot);
        !consent) {
      return refused(consent.error().message);
    }
  } else if (opening.hasStatement()) {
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
  state.openTimely += ct.timely ? 1 : 0;
  if (ct.timely) {
    if (auto counted = countTimely(host, t, ct.commitment.period, true); !counted) {
      return counted;
    }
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
  if (ct.value().timely) {
    auto terms = Terms::decode(host.state().terms);
    if (!terms) {
      return refused(terms.error().message);
    }
    if (auto counted = countTimely(host, terms.value(), ct.value().commitment.period, false); !counted) {
      return counted;
    }
  }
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

Lines Program::describeParams(std::string_view params, const AmountText&) const {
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

Lines Program::describeTerms(std::string_view terms, const AmountText&) const {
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
          {"Check window (slots)", std::to_string(t.checkWindowSlots)},
          {"Series' terms (hash)", hexOf(t.seriesTerms)},
          {"Vault", t.vault == 0 ? "none" : std::to_string(t.vault)},
          {"Timely challenges counted over (periods)", std::to_string(t.timelyPeriods)}};
}

Lines Program::describeCall(uint16_t method, std::string_view args, const AmountText& amount) const {
  switch (method) {
    case M_SLASH: {
      auto read = Slash::decode(args);
      if (!read) {
        return {};
      }
      const Slash& s = read.value();
      Lines lines = {{"Method", "slash"}, {"Fault", faultName(s.fault)}};
      if (s.fault == Fault::Equivocation) {
        switch (s.form) {
          case Equivocation::Contents:
            lines.emplace_back("Statements", s.first.domain + " #" + std::to_string(s.first.sequence) + ", twice");
            break;
          case Equivocation::Debited:
            lines.emplace_back("Statements", s.first.domain + " #" + std::to_string(s.first.sequence) + " and #" +
                                                 std::to_string(s.second.sequence) + ", debited lowered");
            break;
          case Equivocation::SumRule:
            lines.emplace_back("Leaf", "in period " + std::to_string(s.leaf.period) + ", breaking the sum rule");
            break;
          case Equivocation::Chain:
            lines.emplace_back("Leaves", "in periods " + std::to_string(s.leaf.period) + " and " +
                                             std::to_string(s.laterLeaf.period) + ", debited or floor broken");
            break;
        }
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
      for (auto& line : read.value().describe(amount)) {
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

Lines Program::describeState(const ProgramAccount& account, const AmountText& amount) const {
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
                 {"Stake held", amount(account.nativeHeld(), kNative)}};
  if (st.badPeriod) {
    lines.emplace_back("Earliest period left unanswered", std::to_string(*st.badPeriod));
    lines.emplace_back("Last good commitment",
                       st.beforeBad ? "period " + std::to_string(st.beforeBad->period) : "none");
  }
  if (st.newestAtSlash) {
    lines.emplace_back("Newest commitment at the slash", "period " + std::to_string(st.newestAtSlash->period));
  }
  return lines;
}

} // namespace pp::ledger::program::bond
