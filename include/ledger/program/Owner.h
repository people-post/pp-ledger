#ifndef PP_LEDGER_PROGRAM_OWNER_H
#define PP_LEDGER_PROGRAM_OWNER_H

#include "ledger/program/Tree.h"

#include "common/ExtArea.h"
#include "common/ResultOrError.hpp"

#include <compare>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

/**
 * What an owned leaf's owner signs and what the ledger rebuilds from it (projects/programs PG033,
 * PG034, PG036, PG039–PG041; bytes in docs/contracts/WIRE_SCHEMA.md § Programs: owned leaves).
 * Claimable (`0x02`) and hold (`0x03`) leaves are owned: lowered only by their owner's
 * authorization, each listing the credits of its period.
 */
namespace pp::ledger::program {

/**
 * An owner's authorization (PG033): "my leaf `key` in `series`, lowered by `prevDebited` so far, is
 * lowered by `decrease` more, for `purpose`". Signed by the key whose Account ID, with the leaf's
 * salt, rebuilds `key`.
 */
struct Authorization {
  constexpr static uint8_t VERSION = 1;
  constexpr static std::string_view SIGNED_DOMAIN = "pp-ledger:leaf-debit";
  constexpr static size_t MAX_DOMAIN_BYTES = 128;
  constexpr static uint8_t ALG_ML_DSA_65 = 1;

  uint64_t series{0};
  /** The series' statement domain. */
  std::string domain;
  /** The leaf's key in the period it is lowered in. */
  std::string key;
  uint64_t prevDebited{0};
  uint64_t decrease{0};
  /** 32 bytes: the service's, a payout's or a credit's (`creditPurpose…`). */
  std::string purpose;
  pp::ExtArea ext;
  /** `u8 alg ‖ signature`. */
  std::string signature;

  std::string signedBytes() const;
  std::string encode() const;
  static ResultOrError<Authorization, RoeErrorBase> decode(std::string_view bytes);
  ResultOrError<void, RoeErrorBase> sign(const std::string& secretKey);
  /** Signed by `publicKey` (raw ML-DSA-65), and no critical ext entry this version doesn't know. */
  ResultOrError<void, RoeErrorBase> verify(const std::string& publicKey) const;
  /** Domain and key sizes, a 32-byte purpose, `prevDebited + decrease` in range. */
  ResultOrError<void, RoeErrorBase> checkShape() const;

  /** What the leaf's `debited` is once this is applied. */
  uint64_t debitedAfter() const { return prevDebited + decrease; }
  /**
   * `H("pp-ledger/leaf-debit-id/v1" ‖ signed bytes)`: what a leaf's or a statement's `lastAuth`
   * names, and a credit id's body. Over the signed bytes, so a second signature of the same fields
   * is the same authorization.
   */
  std::string id() const;
};

namespace owned {

/** 32 bytes of zeros: `lastAuth` before the first authorization, and a credit entry's content. */
std::string zeros();

/**
 * An owned leaf's `contentHash` (PG033, PG039): `H("pp-ledger/owned-leaf/v1" ‖ u64 debited ‖
 * Bytes32 lastAuth ‖ u64 creditedBefore ‖ Bytes32 creditsRoot ‖ Bytes32 content)`.
 */
std::string contentHash(uint64_t debited, std::string_view lastAuth, uint64_t creditedBefore,
                        std::string_view creditsRoot, std::string_view content);

/** A sum of two u64s, which never wraps: `high` is its carry (no `__int128`: MSVC has none). */
struct Wide {
  uint64_t high{0};
  uint64_t low{0};

  auto operator<=>(const Wide&) const = default;
};
Wide wideSum(uint64_t a, uint64_t b);

/** The sum rule (PG039): `amount + debited = creditedBefore + listTotal`, with no sum wrapping. */
bool keepsSumRule(uint64_t amount, uint64_t debited, uint64_t creditedBefore, uint64_t listTotal);
/** The `creditedBefore` that keeps the sum rule, when one fits in a u64. */
std::optional<uint64_t> creditedBeforeFor(uint64_t amount, uint64_t debited, uint64_t listTotal);

/** The chain of states (PG041): `H("pp-ledger/salt-state/v1" ‖ state)`, the next period's state. */
std::string nextState(std::string_view state);
/** `periods` steps on from `state`. */
std::string stateAfter(std::string_view state, uint64_t periods);
/** A period's salt from its state: `H("pp-ledger/salt/v1" ‖ state)`. */
std::string saltOf(std::string_view state);

/** Credit purposes (PG039): what a payer's authorization moves money to. */
constexpr uint8_t PURPOSE_TO_CLAIM = 0x02;
constexpr uint8_t PURPOSE_TO_HOLD = 0x03;
/**
 * `H("pp-ledger/credit/v1" ‖ u8 0x02 ‖ Bytes32 payeeId ‖ u64 credited ‖ Bytes32 nonce)`: to any
 * claimable leaf of the payee's key.
 */
std::string creditPurposeToClaim(std::string_view payeeId, uint64_t credited, std::string_view nonce);
/**
 * `H("pp-ledger/credit/v1" ‖ u8 0x03 ‖ Bytes32 payerId ‖ Bytes32 payeeId ‖ u64 expirySlot ‖ u64
 * credited ‖ Bytes32 nonce)`: to a hold of those parties and expiry.
 */
std::string creditPurposeToHold(std::string_view payerId, std::string_view payeeId, uint64_t expirySlot,
                                uint64_t credited, std::string_view nonce);

/** Credit ids (PG039): a 1-byte kind, then 32 bytes. */
constexpr uint8_t CREDIT_AUTH = 0x01;
constexpr uint8_t CREDIT_DEPOSIT = 0x02;
/** `0x01 ‖ authorization id`. */
std::string authCreditId(std::string_view authorizationId);
/** `0x02 ‖ H("pp-ledger/deposit-id/v1" ‖ u64 vault ‖ u64 number)`. */
std::string depositCreditId(uint64_t vault, uint64_t number);
/** A credit list's entry: the id as its key, zeros as its content, the amount credited. */
Leaf creditEntry(std::string_view creditId, uint64_t amount);

/*
 * The vault's bytes a leaf's owner and its holder make apart from the ledger (PROGRAMS § 9.6), here with the
 * shared formats rather than with the vault program so they build without it.
 */
/** `H("pp-ledger/deposit-ref/v1" ‖ accountId ‖ refNonce)`: 32 bytes each in, 32 out. */
std::string depositReference(std::string_view accountId, std::string_view refNonce);
/** `H("pp-ledger/payout/v1" ‖ u64 vault ‖ u64 amount ‖ u64 destination)`: a withdrawal's authorization purpose. */
std::string payoutPurpose(uint64_t vault, uint64_t amount, uint64_t destination);
/** `H("pp-ledger/payout-debit/v1" ‖ LenBytes key ‖ u64 prevDebited)`: the debit a withdrawal pays. */
std::string debitOf(std::string_view key, uint64_t prevDebited);
/**
 * What a leaf's owner signs to re-point its owed payout from `from` to `to`:
 * `"pp-ledger:payout-redirect" ‖ 00 ‖ u8 1 ‖ u64 vault ‖ LenBytes key ‖ u64 prevDebited ‖ u64 from ‖ u64 to`.
 */
std::string redirectBytes(uint64_t vault, std::string_view key, uint64_t prevDebited, uint64_t from, uint64_t to);

/**
 * A credit list's root opened one level (PG039), which gives its total: the empty list, its one
 * entry, or the root's two children.
 */
struct ListOpening {
  enum class Form : uint8_t { Empty = 0, One = 1, Two = 2 };

  Form form{Form::Empty};
  Leaf entry;
  Node left;
  Node right;

  std::string encode() const;
  static ResultOrError<ListOpening, RoeErrorBase> decode(std::string_view bytes);
  /** The root this opens to (hash and total), or why it doesn't. */
  ResultOrError<Node, RoeErrorBase> root() const;
};

/**
 * What a payee's key signs to let a `credited` challenge show its leaf (PG039):
 * `"pp-ledger:credit-check" ‖ 00 ‖ u8 1 ‖ u64 series ‖ LenBytes creditId`.
 */
std::string consentBytes(uint64_t series, std::string_view creditId);
/**
 * What a payee's key signs to hand that consent to a delegate until `expirySlot` (PG039):
 * `"pp-ledger:credit-consent" ‖ 00 ‖ u8 1 ‖ u64 series ‖ LenBytes delegatePublicKey ‖ u64 expirySlot`.
 */
std::string delegationBytes(uint64_t series, std::string_view delegatePublicKey, uint64_t expirySlot);

/**
 * What rebuilds an owned leaf's key with a salt (design § 8): a claimable leaf's Account ID, or a
 * hold's payee, payer and expiry. Bytes: `u8 kind ‖ Bytes32 accountId ‖ (hold) Bytes32 payerId ‖ u64
 * expirySlot`.
 */
struct Ids {
  uint8_t kind{Leaf::KIND_CLAIM};
  /** A claimable leaf's owner, or a hold's payee: 32 bytes. */
  std::string accountId;
  /** A hold's payer: 32 bytes. */
  std::string payerId;
  uint64_t expirySlot{0};

  std::string encode() const;
  static ResultOrError<Ids, RoeErrorBase> decode(std::string_view bytes);
  /** The leaf's key with `salt`. */
  std::string keyFor(std::string_view salt) const;
  /**
   * `publicKey` owns the leaf, for an authorization in a period starting at `periodStart` (PG034): a
   * claimable leaf's owner; a hold's payee, or its payer in a period that starts after it expires.
   */
  bool ownedBy(std::string_view publicKey, uint64_t periodStart) const;
};

/**
 * The keys an owned leaf takes from period `from` through `from + count - 1`, from its chain state in
 * `from` (PG041).
 */
std::vector<std::string> chainKeys(const Ids& ids, std::string_view state, uint64_t count);

/**
 * A credit purpose opened (PG039): the payee's leaf ids (a claimable leaf's Account ID, or a hold's),
 * what that leaf gains, and the payer's nonce. Bytes: `LenBytes ids ‖ u64 credited ‖ Bytes32 nonce`.
 */
struct PurposeOpening {
  Ids payee;
  uint64_t credited{0};
  std::string nonce;

  std::string encode() const;
  static ResultOrError<PurposeOpening, RoeErrorBase> decode(std::string_view bytes);
  /** The purpose it opens: `creditPurposeToClaim` or `creditPurposeToHold`. */
  std::string purpose() const;
};

/** A credit list's tree (PG039) from its entries, credit id and amount, in any order. */
ResultOrError<Tree, RoeErrorBase> creditList(const std::vector<std::pair<std::string, uint64_t>>& credits);
/** A credit list's root opened one level, as a leaf's owner shows it. */
ListOpening openingOf(const Tree& credits);

/**
 * A payee's consent to a `credited` challenge of one credit (PG039): a party's own signature over
 * `consentBytes`, or a delegate's under the party's delegation, until its expiry. Signatures are
 * `u8 alg ‖ bytes` (1 = ML-DSA-65). Bytes: `u8 form (1 own, 2 delegated) ‖ LenBytes publicKey ‖
 * LenBytes signature ‖ (2) LenBytes delegatePublicKey ‖ u64 expirySlot ‖ LenBytes delegateSignature`.
 */
struct Consent {
  /** The party's key, and its signature: over the consent, or over the delegation. */
  std::string publicKey;
  std::string signature;
  struct Delegate {
    std::string publicKey;
    uint64_t expirySlot{0};
    /** Over the consent. */
    std::string signature;
  };
  std::optional<Delegate> delegate;

  std::string encode() const;
  static ResultOrError<Consent, RoeErrorBase> decode(std::string_view bytes);
  /**
   * Given for `creditId` in `series` at `slot` by a party of `payee` (a claimable leaf's owner, or
   * either party of a hold), or by its delegate.
   */
  ResultOrError<void, RoeErrorBase> check(uint64_t series, std::string_view creditId, const Ids& payee,
                                          uint64_t slot) const;
};

/** `u8 1 ‖ ML-DSA-65 signature` over `bytes` by `secretKey`, as consents and delegations carry it. */
ResultOrError<std::string, RoeErrorBase> signTyped(const std::string& secretKey, const std::string& bytes);
/** `signature` (`u8 alg ‖ bytes`) is `publicKey`'s (raw ML-DSA-65) over `bytes`. */
bool verifyTyped(const std::string& publicKey, const std::string& bytes, const std::string& signature);

} // namespace owned

} // namespace pp::ledger::program

#endif
