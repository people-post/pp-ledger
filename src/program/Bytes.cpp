#include "ledger/program/Bytes.h"

#include <limits>

#include "ledger/common/Utilities.h"

namespace pp::ledger::program {

Writer& Writer::u8(uint8_t value) {
  out_.push_back(static_cast<char>(value));
  return *this;
}

Writer& Writer::u32(uint32_t value) {
  for (int shift = 24; shift >= 0; shift -= 8) {
    out_.push_back(static_cast<char>((value >> shift) & 0xFF));
  }
  return *this;
}

Writer& Writer::u64(uint64_t value) {
  for (int shift = 56; shift >= 0; shift -= 8) {
    out_.push_back(static_cast<char>((value >> shift) & 0xFF));
  }
  return *this;
}

Writer& Writer::lenBytes(std::string_view bytes) {
  u64(bytes.size());
  return raw(bytes);
}

Writer& Writer::raw(std::string_view bytes) {
  out_.append(bytes);
  return *this;
}

bool Reader::take(size_t size) {
  if (failed_ || size > in_.size() - at_) {
    failed_ = true;
    return false;
  }
  return true;
}

uint8_t Reader::u8() {
  if (!take(1)) {
    return 0;
  }
  return static_cast<uint8_t>(in_[at_++]);
}

uint32_t Reader::u32() {
  if (!take(4)) {
    return 0;
  }
  uint32_t value = 0;
  for (int i = 0; i < 4; ++i) {
    value = (value << 8) | static_cast<uint8_t>(in_[at_++]);
  }
  return value;
}

uint64_t Reader::u64() {
  if (!take(8)) {
    return 0;
  }
  uint64_t value = 0;
  for (int i = 0; i < 8; ++i) {
    value = (value << 8) | static_cast<uint8_t>(in_[at_++]);
  }
  return value;
}

std::string Reader::lenBytes(uint64_t maxBytes) {
  const uint64_t size = u64();
  if (failed_ || size > maxBytes) {
    failed_ = true;
    return {};
  }
  return raw(static_cast<size_t>(size));
}

std::string Reader::raw(size_t size) {
  if (!take(size)) {
    return {};
  }
  std::string out(in_.substr(at_, size));
  at_ += size;
  return out;
}

bool Reader::skip(size_t size) {
  if (!take(size)) {
    return false;
  }
  at_ += size;
  return true;
}

std::optional<uint64_t> mulDiv(uint64_t a, uint64_t b, uint64_t c, bool up) {
  // a · b as hi:lo, from 32-bit halves (no __int128: MSVC has none).
  const uint64_t aLo = a & 0xFFFFFFFFu, aHi = a >> 32, bLo = b & 0xFFFFFFFFu, bHi = b >> 32;
  const uint64_t ll = aLo * bLo, lh = aLo * bHi, hl = aHi * bLo, hh = aHi * bHi;
  const uint64_t mid = (ll >> 32) + (lh & 0xFFFFFFFFu) + (hl & 0xFFFFFFFFu);
  const uint64_t lo = (ll & 0xFFFFFFFFu) | (mid << 32);
  const uint64_t hi = hh + (lh >> 32) + (hl >> 32) + (mid >> 32);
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
  if (up && remainder != 0) {
    if (quotient == std::numeric_limits<uint64_t>::max()) {
      return std::nullopt;
    }
    ++quotient;
  }
  return quotient;
}

std::string taggedHash(std::string_view tag, std::string_view bytes) {
  std::string input;
  input.reserve(tag.size() + bytes.size());
  input.append(tag);
  input.append(bytes);
  return utl::sha256Raw(input);
}

std::string hexOf(std::string_view bytes) {
  return utl::hexEncode(std::string(bytes));
}

std::string fingerprintOf(std::string_view publicKey) {
  const std::string hex = hexOf(utl::accountIdOf(std::string(publicKey)).substr(0, 8));
  return hex.substr(0, 4) + "-" + hex.substr(4, 4) + "-" + hex.substr(8, 4) + "-" + hex.substr(12, 4);
}

} // namespace pp::ledger::program
