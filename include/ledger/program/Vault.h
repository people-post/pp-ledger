#ifndef PP_LEDGER_PROGRAM_VAULT_H
#define PP_LEDGER_PROGRAM_VAULT_H

#include "ledger/program/Challenge.h"
#include "ledger/program/Owner.h"
#include "ledger/program/Program.h"
#include "ledger/program/Statement.h"
#include "ledger/program/Tree.h"

#include <cstdint>
#include <string>
#include <string_view>

/**
 * The vault (projects/programs § 9.6, PG035, PG047): money held for others in `held`, which comes in
 * from anyone and leaves only as a leaf's owner signed, back to whoever paid it in, or at a settlement
 * or the end. Bytes in docs/contracts/WIRE_SCHEMA.md § Programs: the vault.
 */
namespace pp::ledger::program::vault {

constexpr uint16_t M_DEPOSIT = 1;
constexpr uint16_t M_WITHDRAW = 2;
constexpr uint16_t M_RETURN = 3;
constexpr uint16_t M_PAY = 4;
constexpr uint16_t M_REDIRECT = 5;
constexpr uint16_t M_DRAIN = 6;
constexpr uint16_t M_REFUND = 7;
constexpr uint16_t M_CLOSE = 8;

/** The vault's network parameters (PG030). A member's initial value is a new network's default. */
struct Params {
  constexpr static uint8_t VERSION = 1;

  /** The least deposit a vault's terms may state, in the native token (§ 12). */
  uint64_t minDeposit{100};

  std::string encode() const;
  /** Exactly these bytes. */
  static Roe<Params> decode(std::string_view bytes);
  /** Within the bounds above. */
  Roe<void> check() const;
  /** A name and a value a line, as a person reads them, each amount `amount`'s text. */
  Lines describe(const AmountText& amount) const;
};

/** Set at creation, never changed. */
struct Terms {
  constexpr static uint8_t VERSION = 2;
  /** Each ring a storage value: 2^20 records at most, whatever the network's size limit allows. */
  constexpr static uint32_t MAX_KEPT = uint32_t{1} << 20;

  /**
   * The token every amount inside the instance is in (PG052): the native token (0) or an issued token's id. The
   * rules in force take the native token only (`tokenTaken`); an instance it links to names the same token.
   */
  uint64_t tokenId{0};

  /** The series' owner, who makes it. */
  uint64_t owner{0};
  /** The series it backs, which names it back, and the bond that series names (PG047). */
  uint64_t series{0};
  uint64_t bond{0};
  /** 32 bytes: the series' terms it was made for, `series::termsHash` (PG046, PG047). */
  std::string seriesTerms;
  /** How many deposit records and payouts its rings keep: its capacity follows. */
  uint32_t depositsKept{0};
  uint32_t payoutsKept{0};
  /** The least deposit it takes: at least the network's. */
  uint64_t minDeposit{0};

  std::string encode() const;
  /** Exactly these bytes. */
  static ResultOrError<Terms, RoeErrorBase> decode(std::string_view bytes);
  /** The capacity its state and both rings take. */
  uint64_t capacityNeeded() const;
};

/** A deposit as the vault records it, numbered in order from 0. */
struct Deposit {
  constexpr static size_t BYTES = 8 + 8 + 8 + 8 + 32;

  /** Who paid it in: a return and a refund go back there. */
  uint64_t sender{0};
  /** What is left of it, less what a return has taken. */
  uint64_t left{0};
  /** What returns of it have queued and not yet paid: its record stays while above 0. */
  uint64_t returning{0};
  /** The slot it was recorded in: when it is due follows (PG047). */
  uint64_t slot{0};
  /** 32 bytes: `H("pp-ledger/deposit-ref/v1" ‖ accountId ‖ refNonce)`. */
  std::string reference;

  bool operator==(const Deposit& other) const = default;
  /** `BYTES` bytes, as the ring holds it. */
  std::string encode() const;
  /** Exactly `BYTES` bytes. */
  static ResultOrError<Deposit, RoeErrorBase> decode(std::string_view bytes);
};

/** `deposit`'s arguments: the call's amount is the deposit. */
struct DepositArgs {
  constexpr static uint8_t VERSION = 1;

  /** 32 bytes: `H("pp-ledger/deposit-ref/v1" ‖ accountId ‖ refNonce)`, the leaf owner it is for, hidden. */
  std::string reference;

  std::string encode() const;
  static ResultOrError<DepositArgs, RoeErrorBase> decode(std::string_view bytes);
};

/** The deposit reference: with the shared formats (`owned::depositReference`). */
using owned::depositReference;

enum class PayoutStatus : uint8_t {
  None = 0,
  /** Waiting to come due, or due and not yet paid. */
  Owed = 1,
  Paid = 2,
  /** A drain found it covered past the last good commitment: its money is still in the owner's leaf. */
  Cancelled = 3,
};

/** A payout as the vault records it, numbered in order from 0: a withdrawal, or a deposit's return. */
struct Payout {
  constexpr static size_t BYTES = 1 + 8 + 8 + 32 + 8 + 8;

  PayoutStatus status{PayoutStatus::None};
  uint64_t amount{0};
  uint64_t destination{0};
  /** 32 bytes: the debit it pays, `debitOf(key, prevDebited)`; zeros for a return. */
  std::string debit;
  /**
   * The period whose commitment covers it: a withdrawal's, its debit's (its record stays, once paid,
   * until that period leaves the series' ring); a return's, the next the series commits after it.
   */
  uint64_t period{0};
  /** A return's deposit number plus one; 0 for a withdrawal. */
  uint64_t deposit{0};

  bool operator==(const Payout& other) const = default;
  std::string encode() const;
  static ResultOrError<Payout, RoeErrorBase> decode(std::string_view bytes);
};

/** A withdrawal's purpose, its debit and a redirect's signed bytes: with the shared formats (`ledger/program/Owner.h`). */
using owned::debitOf;
using owned::payoutPurpose;
using owned::redirectBytes;

/**
 * `withdraw`'s arguments (§ 9.6): the owner's authorization with its say, the payout, and the proof its
 * leaf was lowered by it, a debit statement or the leaf in its period's commitment.
 */
struct WithdrawArgs {
  constexpr static uint8_t VERSION = 1;

  enum class Proof : uint8_t {
    /** A statement by one of the bond's keys naming the leaf, `debited` and `lastAuth` the authorization's (PG040). */
    Statement = 1,
    /** The leaf in its period's commitment, `debited` and `lastAuth` the same, with its path. */
    Leaf = 2,
  };

  /** Its key, salt and ids rebuild the claimable leaf the authorization lowers. */
  challenge::OwnerProof owner;
  uint64_t amount{0};
  uint64_t destination{0};
  Proof proof{Proof::Statement};
  /** The leaf's amount after the debit, as the statement or the commitment shows it. */
  uint64_t leafAmount{0};
  /** `Statement`: the statement and the service's 32 bytes it names. */
  Statement statement;
  std::string other;
  /** `Leaf`: its period and its content opened, with its path. */
  uint64_t period{0};
  uint64_t creditedBefore{0};
  owned::ListOpening credits;
  std::string content;
  Path path;

  std::string encode() const;
  static ResultOrError<WithdrawArgs, RoeErrorBase> decode(std::string_view bytes);
};

/**
 * `return`'s arguments: a deposit's amount not yet returned (`left - returning`) is lowered to `keep`, the difference
 * going back to its sender. Naming what stays rather than what goes makes it count once: sent again, before or after
 * the payout is paid, it returns nothing more (PG050).
 */
struct ReturnArgs {
  constexpr static uint8_t VERSION = 2;

  uint64_t deposit{0};
  uint64_t keep{0};

  std::string encode() const;
  static ResultOrError<ReturnArgs, RoeErrorBase> decode(std::string_view bytes);
};

/** `pay`'s arguments. */
struct PayArgs {
  constexpr static uint8_t VERSION = 1;

  uint64_t payout{0};

  std::string encode() const;
  static ResultOrError<PayArgs, RoeErrorBase> decode(std::string_view bytes);
};

/** `redirect`'s arguments: an owed withdrawal re-pointed by its leaf's owner. */
struct RedirectArgs {
  constexpr static uint8_t VERSION = 1;

  uint64_t payout{0};
  uint64_t destination{0};
  /** The debit it pays: its leaf's key and `prevDebited`. */
  std::string key;
  uint64_t prevDebited{0};
  /** The owner's key (raw ML-DSA-65), the salt and ids that rebuild `key`, and its signature over `redirectBytes`. */
  std::string publicKey;
  std::string salt;
  owned::Ids ids;
  std::string signature;

  std::string encode() const;
  static ResultOrError<RedirectArgs, RoeErrorBase> decode(std::string_view bytes);
};

/**
 * `drain`'s arguments, from its bond's `settle` (§ 9.6, PG047): the last good commitment's period and
 * the deposits it counted, or none.
 */
struct DrainArgs {
  constexpr static uint8_t VERSION = 1;

  bool hasGood{false};
  uint64_t period{0};
  uint64_t deposits{0};

  std::string encode() const;
  static ResultOrError<DrainArgs, RoeErrorBase> decode(std::string_view bytes);
};

/** `refund`'s arguments. */
struct RefundArgs {
  constexpr static uint8_t VERSION = 1;

  uint64_t deposit{0};

  std::string encode() const;
  static ResultOrError<RefundArgs, RoeErrorBase> decode(std::string_view bytes);
};

/** Where the vault is in its life. */
enum class Phase : uint8_t {
  /** Taking deposits and paying payouts as they come due. */
  Open = 0,
  /** Its bond's settlement drained it: only owed payouts and refunds leave. */
  Drained = 1,
  /** Closed after the series' final commitment and the release delay: the same. */
  Closed = 2,
};

/** The vault's state, read from its account's `"state"`. */
struct State {
  constexpr static size_t BYTES = 8 + 8 + 1 + 8;

  /** How many deposits and payouts it has recorded: the next of each takes this number. */
  uint64_t deposits{0};
  uint64_t payouts{0};
  Phase phase{Phase::Open};
  /**
   * Drained or closed: the deposits the last good commitment counted. Those from this number on are
   * in no good tree, and are refunded (PG047 (9)).
   */
  uint64_t refundFrom{0};

  static ResultOrError<State, RoeErrorBase> read(const ProgramAccount& account);
  std::string encode() const;
};

/** The capacity a vault with `terms` needs. */
uint64_t capacityNeeded(const Terms& terms);

/** Deposit `number` as `account` keeps it; an error when it was never recorded or its record was dropped. */
ResultOrError<Deposit, RoeErrorBase> depositAt(const ProgramAccount& account, const Terms& terms, const State& state,
                                               uint64_t number);
/** Payout `number` as `account` keeps it; the same. */
ResultOrError<Payout, RoeErrorBase> payoutAt(const ProgramAccount& account, const Terms& terms, const State& state,
                                             uint64_t number);
/**
 * What the vault owes in payouts. Each is covered by a period committed or the next to commit: a
 * withdrawal's debit is out of the tree and a return's deposit is going back, so a commitment's cover
 * is the vault's `held` less all of them (§ 9.6).
 */
uint64_t owed(const ProgramAccount& account, const Terms& terms, const State& state);
/**
 * The fewest deposits a commitment of a period starting at `periodStart` counts (PG047 (9)): every one
 * final before that period starts, `finalitySlots` after its own slot. `from` is a count already
 * counted; deposits below it are not read.
 */
ResultOrError<uint64_t, RoeErrorBase> dueBefore(const ProgramAccount& account, const Terms& terms, const State& state,
                                                uint64_t from, uint64_t periodStart, uint64_t finalitySlots);

class Program final : public program::Program {
public:
  Roe<void> checkCreate(const Creation& creation) const override;
  std::optional<uint64_t> tokenOf(std::string_view terms) const override;
  Roe<void> call(Host& host, uint16_t method, std::string_view args) const override;
  Lines describeCall(uint16_t method, std::string_view args, const AmountText& amount) const override;
  std::string defaultParams() const override;
  Roe<void> checkParams(std::string_view params) const override;
  Lines describeParams(std::string_view params, const AmountText& amount) const override;
  std::string name() const override;
  Lines describeTerms(std::string_view terms, const AmountText& amount) const override;
  Lines describeState(const ProgramAccount& account, const AmountText& amount) const override;

private:
  Roe<void> deposit(Host& host, std::string_view args) const;
  Roe<void> withdraw(Host& host, std::string_view args) const;
  Roe<void> giveBack(Host& host, std::string_view args) const;
  Roe<void> pay(Host& host, std::string_view args) const;
  Roe<void> redirect(Host& host, std::string_view args) const;
  Roe<void> drain(Host& host, std::string_view args) const;
  Roe<void> refund(Host& host, std::string_view args) const;
  /** Its arguments are a bond's `Settlement`: the shard nodes of a deep final tree. */
  Roe<void> close(Host& host, std::string_view args) const;
};

} // namespace pp::ledger::program::vault

#endif
