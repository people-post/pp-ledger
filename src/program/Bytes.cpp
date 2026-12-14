#include "ledger/program/Bytes.h"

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

std::string taggedHash(std::string_view tag, std::string_view bytes) {
  std::string input;
  input.reserve(tag.size() + bytes.size());
  input.append(tag);
  input.append(bytes);
  return utl::sha256Raw(input);
}

} // namespace pp::ledger::program
