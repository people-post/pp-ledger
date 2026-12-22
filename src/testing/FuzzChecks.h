// What every fuzz target checks of a decoder (pp-specs cpp-source-layout CS027): beyond no crash, no sanitizer report
// and no hang, what decodes encodes back the same. A decoder may take more than one encoding of a value (a format with
// a version, a map read in any order), so the check is on the encoder's bytes: they decode, and encode back to
// themselves. A failed check aborts, which libFuzzer and the replay both report with the input.

#pragma once

#include "ledger/common/BinaryPack.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>

namespace pp::ledger::fuzz {

/** The input's bytes, as the decoder's caller holds them. */
inline std::string bytesOf(const uint8_t* data, size_t size) {
  return std::string(reinterpret_cast<const char*>(data), size);
}

/** `value` came from utl::binaryUnpack<T>: its packed bytes unpack and pack back to themselves. */
template <typename T>
void checkPackRoundTrip(const T& value) {
  const std::string once = utl::binaryPack(value);
  auto again = utl::binaryUnpack<T>(once);
  if (!again || utl::binaryPack(again.value()) != once) {
    std::abort();
  }
}

/** utl::binaryUnpack<T>(bytes), checked as above when it succeeds; true if it did. */
template <typename T>
bool unpackChecked(const std::string& bytes) {
  auto value = utl::binaryUnpack<T>(bytes);
  if (value) {
    checkPackRoundTrip(value.value());
  }
  return static_cast<bool>(value);
}

/** `value` came from T::ltsFromString: its ltsToString() reads back and writes the same bytes. */
template <typename T>
void checkLtsRoundTrip(const T& value) {
  const std::string once = value.ltsToString();
  T again;
  if (!again.ltsFromString(once) || again.ltsToString() != once) {
    std::abort();
  }
}

/** T::ltsFromString(bytes), checked as above when it succeeds; true if it did. */
template <typename T>
bool ltsChecked(const std::string& bytes) {
  T value;
  if (!value.ltsFromString(bytes)) {
    return false;
  }
  checkLtsRoundTrip(value);
  return true;
}

/**
 * T::decode(bytes) (a format with its own decode / encode, as the programs' formats), checked when it succeeds: the
 * value's encode() decodes and encodes back to itself. True if it decoded.
 */
template <typename T>
bool decodeChecked(std::string_view bytes) {
  auto value = T::decode(bytes);
  if (!value) {
    return false;
  }
  const std::string once = value.value().encode();
  auto again = T::decode(once);
  if (!again || again.value().encode() != once) {
    std::abort();
  }
  return true;
}

} // namespace pp::ledger::fuzz
