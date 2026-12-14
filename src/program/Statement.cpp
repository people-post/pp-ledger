#include "ledger/program/Statement.h"

#include "ledger/common/Utilities.h"
#include "ledger/program/Bytes.h"

#include <span>
#include <vector>

namespace pp::ledger::program {

namespace {

constexpr size_t kHashBytes = 32;
/** An ML-DSA-65 signature. */
constexpr size_t kSignatureBytes = 3309;

using Roe = ResultOrError<void, RoeErrorBase>;

RoeErrorBase refused(const std::string& why) {
  return RoeErrorBase(why);
}

void writeFields(Writer& out, const Statement& s) {
  out.lenUtf8(s.domain).u64(s.sequence).raw(s.contentHash);
  const std::vector<uint8_t> area = s.ext.Encode();
  out.raw(std::string_view(reinterpret_cast<const char*>(area.data()), area.size()));
}

} // namespace

Roe Statement::checkShape() const {
  if (domain.empty() || domain.size() > MAX_DOMAIN_BYTES) {
    return refused("A statement's domain takes 1 to " + std::to_string(MAX_DOMAIN_BYTES) + " bytes");
  }
  if (contentHash.size() != kHashBytes) {
    return refused("A statement's content hash takes 32 bytes");
  }
  return {};
}

std::string Statement::signedBytes() const {
  Writer out;
  out.raw(SIGNED_DOMAIN).u8(0).u8(VERSION);
  writeFields(out, *this);
  return out.take();
}

std::string Statement::encode() const {
  Writer out;
  out.u8(VERSION);
  writeFields(out, *this);
  out.lenBytes(signature);
  return out.take();
}

ResultOrError<Statement, RoeErrorBase> Statement::decode(std::string_view bytes) {
  Reader in(bytes);
  const uint8_t version = in.u8();
  if (!in.ok()) {
    return refused("A statement is cut short");
  }
  if (version != VERSION) {
    return refused("A statement of version " + std::to_string(version) + ": update needed");
  }
  Statement s;
  s.domain = in.lenUtf8(MAX_DOMAIN_BYTES);
  s.sequence = in.u64();
  s.contentHash = in.raw(kHashBytes);
  if (!in.ok()) {
    return refused("A statement is cut short");
  }
  size_t offset = in.offset();
  const std::string_view whole = bytes;
  auto ext = pp::ExtArea::DecodeAt(
      std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(whole.data()), whole.size()), &offset);
  if (!ext) {
    return refused("A statement's ext area does not read: " + ext.error().message);
  }
  s.ext = std::move(ext).value();
  in.skip(offset - in.offset());
  s.signature = in.lenBytes(1 + kSignatureBytes);
  if (!in.done()) {
    return refused("A statement does not read: cut short or bytes left over");
  }
  if (auto shape = s.checkShape(); !shape) {
    return shape.error();
  }
  return s;
}

Roe Statement::sign(const std::string& secretKey) {
  if (auto shape = checkShape(); !shape) {
    return shape;
  }
  auto signedWith = utl::mlDsaSign(secretKey, signedBytes());
  if (!signedWith) {
    return refused("Signing a statement failed: " + signedWith.error().message);
  }
  signature = std::string(1, static_cast<char>(ALG_ML_DSA_65)) + signedWith.value();
  return {};
}

Roe Statement::verify(const std::string& publicKey) const {
  if (auto shape = checkShape(); !shape) {
    return shape;
  }
  if (signature.empty()) {
    return refused("A statement carries no signature");
  }
  if (static_cast<uint8_t>(signature[0]) != ALG_ML_DSA_65) {
    return refused("A statement signed by algorithm " + std::to_string(static_cast<uint8_t>(signature[0])) +
                   ": update needed");
  }
  if (!utl::mlDsaVerify(publicKey, signedBytes(), signature.substr(1))) {
    return refused("A statement's signature is not that key's");
  }
  // Signed and read: a critical entry this version doesn't know means it can't act on it.
  if (ext.HasUnknownCritical({})) {
    return refused("A statement carries a critical extension this node doesn't know: update needed");
  }
  return {};
}

} // namespace pp::ledger::program
