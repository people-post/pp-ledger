#ifndef PP_LEDGER_PROGRAM_BYTES_H
#define PP_LEDGER_PROGRAM_BYTES_H

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace pp::ledger::program {

/**
 * The encodings of the formats programs check (docs/contracts/WIRE_SCHEMA.md § Programs: shared
 * formats), as pp's signed formats write them: big-endian integers, `LenUtf8` and `LenBytes` with a
 * u64 length, fixed-size fields raw.
 */
class Writer {
public:
  Writer& u8(uint8_t value);
  Writer& u32(uint32_t value);
  Writer& u64(uint64_t value);
  /** u64 byte length, then the bytes. */
  Writer& lenBytes(std::string_view bytes);
  /** The same for text: its UTF-8 bytes as given. */
  Writer& lenUtf8(std::string_view text) { return lenBytes(text); }
  /** Bytes as they are, no length: a field whose size the format fixes. */
  Writer& raw(std::string_view bytes);

  const std::string& bytes() const { return out_; }
  std::string take() { return std::move(out_); }

private:
  std::string out_;
};

/**
 * Reads what a `Writer` wrote. The first failure sticks: every later read gives a zero value, and
 * `done()` is false. A length is checked against the bytes left before anything is taken.
 */
class Reader {
public:
  explicit Reader(std::string_view bytes) : in_(bytes) {}

  uint8_t u8();
  uint32_t u32();
  uint64_t u64();
  std::string lenBytes(uint64_t maxBytes);
  std::string lenUtf8(uint64_t maxBytes) { return lenBytes(maxBytes); }
  std::string raw(size_t size);
  /** Where the next read starts. */
  size_t offset() const { return at_; }
  /** Moves past `size` bytes read some other way (an ext area). */
  bool skip(size_t size);
  std::string_view rest() const { return failed_ ? std::string_view() : in_.substr(at_); }

  bool ok() const { return !failed_; }
  /** Every read worked and nothing is left over. */
  bool done() const { return !failed_ && at_ == in_.size(); }

private:
  bool take(size_t size);

  std::string_view in_;
  size_t at_{0};
  bool failed_{false};
};

/** SHA-256 of `tag` then `bytes`: every hash of these formats starts with its own tag. */
std::string taggedHash(std::string_view tag, std::string_view bytes);

/** The most a native amount or a sum is: 2^63 - 1. */
constexpr uint64_t kMaxAmount = (uint64_t{1} << 63) - 1;

/** `a · b / c` in 128 bits, rounded down, or up with `up`; `c` > 0. None when it passes 64 bits. */
std::optional<uint64_t> mulDiv(uint64_t a, uint64_t b, uint64_t c, bool up);

/** Bytes as lowercase hex, for a person: a hash, a root. */
std::string hexOf(std::string_view bytes);
/** A public key as a person compares it: the first 8 bytes of its account id, `xxxx-xxxx-xxxx-xxxx`. */
std::string fingerprintOf(std::string_view publicKey);

} // namespace pp::ledger::program

#endif
