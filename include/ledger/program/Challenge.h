#ifndef PP_LEDGER_PROGRAM_CHALLENGE_H
#define PP_LEDGER_PROGRAM_CHALLENGE_H

#include "ledger/program/Owner.h"
#include "ledger/program/Program.h"
#include "ledger/program/Series.h"
#include "ledger/program/Statement.h"
#include "ledger/program/Tree.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

/**
 * The challenge (projects/programs § 9.4): "show me this is in your commitment", opened through a
 * bond with a deposit, answered by a path (or a later statement) before its deadline, or the proof
 * for a slash after it. Bytes in docs/contracts/WIRE_SCHEMA.md § Programs: the challenge.
 */
namespace pp::ledger::program::challenge {

constexpr uint16_t M_ANSWER = 1;
/** From its bond, after an unanswered deadline is final: the deposit goes back to the challenger. */
constexpr uint16_t M_SETTLE = 2;

/**
 * The challenge's network parameters (PG030), read by the bond that opens one. A member's initial
 * value is a new network's default.
 */
struct Params {
  constexpr static uint8_t VERSION = 1;
  /** An answer window of an hour to 30 days. */
  constexpr static uint64_t MIN_ANSWER_WINDOW_SECONDS = 3600;
  constexpr static uint64_t MAX_ANSWER_WINDOW_SECONDS = 30ULL * 24 * 3600;

  /** The least deposit a challenge holds, beside its rent, in the native token (§ 12). */
  uint64_t minDeposit{100};
  /** How long a challenge waits for its answer, in seconds: the same for every challenge (PG026). */
  uint64_t answerWindowSeconds{72ULL * 3600};

  std::string encode() const;
  /** Exactly these bytes. */
  static Roe<Params> decode(std::string_view bytes);
  /** Within the bounds above. */
  Roe<void> check() const;
  /** A name and a value a line, as a person reads them, each amount `amount`'s text. */
  Lines describe(const AmountText& amount) const;
};

enum class Kind : uint8_t {
  /** "This statement is in your commitment." */
  Included = 1,
  /** "Leaf `key` holds at least `amount`": the statement names the leaf. */
  Holds = 2,
  /** "This credit is in the payee's leaf, in the commitment that applied the debit" (PG039). */
  Credited = 3,
  /**
   * "This vault deposit is in its payee's claimable leaf, in the commitment that first counts it"
   * (PG039, PG047 (9)).
   */
  Deposit = 4,
};

/**
 * The owner's say for a lowering (PG033): the authorization that brought `debited` to what an answer
 * shows, its public key, and the salt and ids that rebuild the key it names.
 */
struct OwnerProof {
  Authorization authorization;
  std::string publicKey;
  std::string salt;
  owned::Ids ids;

  /** `LenBytes authorization ‖ LenBytes publicKey ‖ Bytes32 salt ‖ LenBytes ids`. */
  std::string encode() const;
  static ResultOrError<OwnerProof, RoeErrorBase> decode(std::string_view bytes);
  /** The most bytes one encodes to, for a record that carries one as `LenBytes`. */
  static uint64_t maxBytes();
};

/** What a challenge says, as its challenger asks the bond. */
/**
 * `owner` is the owner's own say (PG033, PG034): its authorization is for `series` and `domain`, the
 * salt and ids rebuild the leaf it names, the key owns that leaf in a period starting at `periodStart`,
 * and it signed. Whether it is the authorization an answer needs is the caller's to check.
 */
ResultOrError<void, RoeErrorBase> checkOwner(const OwnerProof& owner, uint64_t series, const std::string& domain,
                                             uint64_t periodStart);

struct Opening {
  constexpr static uint8_t VERSION = 1;

  Kind kind{Kind::Included};
  Statement statement;
  /**
   * `Holds`: the leaf the statement names (its content hash is
   * `leafStatementHash(key, amount, debited, lastAuth, other)`).
   */
  std::string key;
  uint64_t amount{0};
  uint64_t debited{0};
  /** 32 bytes: the authorization the statement applied, zeros for none (PG040). */
  std::string lastAuth;
  std::string other;

  /**
   * `Holds` of an owned leaf, optionally: a later period to hold the holder to the leaf in (PG036),
   * with the leaf's chain state in the statement's period and its owner's ids, which rebuild `key`.
   */
  struct Target {
    uint64_t period{0};
    std::string state;
    owned::Ids ids;
  };
  std::optional<Target> target;

  /**
   * `Credited`: the payer's authorization with its owner's say (its key, salt and ids), how it was
   * applied, the purpose opened and the payee's consent. `key` is the authorization's leaf, `lastAuth`
   * its id; `amount`, `debited` and `other` are the debit statement's (`statement`), or else the
   * payer's leaf in `period`, opened, with its path.
   */
  struct Credit {
    OwnerProof payer;
    bool byLeaf{false};
    uint64_t period{0};
    uint64_t creditedBefore{0};
    owned::ListOpening credits;
    std::string content;
    Path path;
    owned::PurposeOpening purpose;
    owned::Consent consent;
  };
  std::optional<Credit> credit;

  /**
   * `Deposit`: the bond's vault and the deposit's number, its reference opened (the payee's Account
   * ID and the nonce the holder gave), and the payee's consent. `amount` is what the payee's leaf
   * lists at least: at most the record's amount left, less returns queued.
   */
  struct DepositCredit {
    uint64_t vault{0};
    uint64_t number{0};
    std::string accountId;
    std::string refNonce;
    owned::Consent consent;
  };
  std::optional<DepositCredit> deposit;

  std::string encode() const;
  static ResultOrError<Opening, RoeErrorBase> decode(std::string_view bytes);
  /** It carries a statement: every kind but a credit applied by a leaf and a deposit. */
  bool hasStatement() const { return !deposit && (!credit || !credit->byLeaf); }
  /** What it claims, a line a part, as a person reads it, each amount `amount`'s text. */
  Lines describe(const AmountText& amount) const;
};

/** Set by the bond at creation, never changed. */
struct Terms {
  constexpr static uint8_t VERSION = 1;

  uint64_t bond{0};
  uint64_t challenger{0};
  Opening opening;
  /**
   * The commitment it holds the holder to (the statement's period's, or the target's), and the one
   * before it while the series kept it.
   */
  series::Kept commitment;
  std::optional<series::Kept> before;
  /** The statement's period: `commitment`'s, or before the target. */
  uint64_t statementPeriod{0};
  /** The last slot an answer can be in. */
  uint64_t deadlineSlot{0};
  /**
   * Opened within the bond's check window of `commitment` (PG038): unanswered, it moves the bond's last
   * good commitment back to `before`. A late one never does.
   */
  bool timely{false};

  std::string encode() const;
  static ResultOrError<Terms, RoeErrorBase> decode(std::string_view bytes);
};

enum class Status : uint8_t {
  Open = 0,
  Answered = 1,
  /** Unanswered past a final deadline, its deposit back with the challenger. */
  Settled = 2,
};

Status statusOf(const ProgramAccount& account);
/** What a challenge's account needs for its state. */
uint64_t capacityNeeded();

/**
 * An answer: a leaf and its path, or (for `Holds`) a later statement naming the leaf. An owned leaf
 * is answered by its content opened (`Owned`) or a later statement, passing the owner's test.
 */
struct Answer {
  constexpr static uint8_t VERSION = 1;

  enum class Form : uint8_t { Path = 1, Later = 2, Owned = 3, Credited = 4 };

  Form form{Form::Path};
  /** `Path`: the leaf's content hash (for `Included` the leaf is the statement's). */
  std::string contentHash;
  /** `Path` and `Owned`: the leaf's amount and its path. */
  uint64_t amount{0};
  Path path;
  /** `Owned` and `Credited`: the leaf's content opened (design § 8); `Owned` opens its list one level. */
  uint64_t debited{0};
  std::string lastAuth;
  uint64_t creditedBefore{0};
  owned::ListOpening credits;
  std::string content;
  /** `Credited`: the salt that rebuilds the payee's leaf, the credit's amount and its path in the list. */
  std::string salt;
  uint64_t creditAmount{0};
  Path creditPath;
  /** `Later`: the statement, and the leaf it names, with its amount, debited, authorization and other hash. */
  Statement later;
  std::string laterKey;
  uint64_t laterAmount{0};
  uint64_t laterDebited{0};
  std::string laterLastAuth;
  std::string laterOther;
  /** `Owned` and `Later`, of an owned leaf lowered since the statement: the owner's say. */
  std::optional<OwnerProof> owner;

  std::string encode() const;
  static ResultOrError<Answer, RoeErrorBase> decode(std::string_view bytes);
};

class Program final : public program::Program {
public:
  Roe<void> checkCreate(const Creation& creation) const override;
  Roe<void> call(Host& host, uint16_t method, std::string_view args) const override;
  std::string defaultParams() const override;
  Roe<void> checkParams(std::string_view params) const override;
  Lines describeParams(std::string_view params, const AmountText& amount) const override;
  std::string name() const override;
  Lines describeTerms(std::string_view terms, const AmountText& amount) const override;
  Lines describeCall(uint16_t method, std::string_view args, const AmountText& amount) const override;
  Lines describeState(const ProgramAccount& account, const AmountText& amount) const override;

private:
  Roe<void> answer(Host& host, std::string_view args) const;
  Roe<void> settle(Host& host) const;
};

} // namespace pp::ledger::program::challenge

#endif
