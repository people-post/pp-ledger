#include "ledger/ledger/ProgramAccount.h"

#include "common/Serialize.hpp"

#include <algorithm>
#include <limits>
#include <sstream>

namespace pp::ledger {

namespace {

/** The attachment's bytes beside its terms and its state: the tag, the fixed fields, the length prefixes. */
constexpr uint64_t kFixedBytes = 4 + 8 + 8 + 8 + 8 + 8 + 8 + 8;

} // namespace

std::string ProgramAccount::ltsToString() const {
  std::ostringstream oss(std::ios::binary);
  OutputArchive ar(oss);
  ar & TAG & *this;
  return oss.str();
}

bool ProgramAccount::ltsFromString(const std::string& str) {
  std::istringstream iss(str, std::ios::binary);
  InputArchive ar(iss);
  uint32_t tag = 0;
  ar & tag;
  if (ar.failed() || tag != TAG) {
    return false;
  }
  ar&* this;
  if (ar.failed()) {
    return false;
  }
  if (std::adjacent_find(pledges.begin(), pledges.end(), std::greater_equal<>()) != pledges.end()) {
    return false;
  }
  // The canonical bytes only: nothing after them, no second way to write the same account.
  return stateBytes() <= capacity && ltsToString() == str;
}

bool ProgramAccount::isAttachment(std::string_view raw) {
  if (raw.size() < sizeof(uint32_t)) {
    return false;
  }
  std::istringstream iss(std::string(raw.substr(0, sizeof(uint32_t))), std::ios::binary);
  InputArchive ar(iss);
  uint32_t tag = 0;
  ar & tag;
  return !ar.failed() && tag == TAG;
}

uint64_t ProgramAccount::stateBytes() const {
  uint64_t bytes = pledges.size() * kPledgeBytes;
  for (const auto& [key, value] : storage) {
    bytes += kEntryOverhead + key.size() + value.size();
  }
  return bytes;
}

uint64_t ProgramAccount::rentBytes() const {
  const uint64_t fixed = kFixedBytes + terms.size();
  return capacity > std::numeric_limits<uint64_t>::max() - fixed ? std::numeric_limits<uint64_t>::max()
                                                                 : fixed + capacity;
}

bool ProgramAccount::write(std::string_view key, uint64_t offset, std::string_view bytes) {
  if (offset > capacity || bytes.size() > capacity - offset) {
    return false; // past the capacity whatever the value holds, and no sum below can overflow
  }
  const uint64_t end = offset + bytes.size();
  auto it = storage.find(std::string(key));
  const uint64_t before = it == storage.end() ? 0 : kEntryOverhead + key.size() + it->second.size();
  const uint64_t length = it == storage.end() ? end : std::max<uint64_t>(it->second.size(), end);
  const uint64_t after = kEntryOverhead + key.size() + length;
  if (stateBytes() - before > capacity || after > capacity - (stateBytes() - before)) {
    return false;
  }
  if (it == storage.end()) {
    it = storage.emplace(std::string(key), std::string()).first;
  }
  std::string& value = it->second;
  if (value.size() < length) {
    value.resize(length, '\0');
  }
  std::copy(bytes.begin(), bytes.end(), value.begin() + static_cast<std::ptrdiff_t>(offset));
  return true;
}

bool ProgramAccount::hasPledge(uint64_t accountId) const {
  return std::binary_search(pledges.begin(), pledges.end(), accountId);
}

bool ProgramAccount::addPledge(uint64_t accountId) {
  const auto at = std::lower_bound(pledges.begin(), pledges.end(), accountId);
  if (at != pledges.end() && *at == accountId) {
    return false;
  }
  const uint64_t used = stateBytes();
  if (used > capacity || kPledgeBytes > capacity - used) {
    return false;
  }
  pledges.insert(at, accountId);
  return true;
}

bool ProgramAccount::removePledge(uint64_t accountId) {
  const auto at = std::lower_bound(pledges.begin(), pledges.end(), accountId);
  if (at == pledges.end() || *at != accountId) {
    return false;
  }
  pledges.erase(at);
  return true;
}

} // namespace pp::ledger
