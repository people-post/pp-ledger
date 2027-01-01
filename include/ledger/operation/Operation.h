#pragma once
// Operation files (docs/contracts/OPERATION_FILE.md): a transaction that needs several signatures,
// carried between its signers as a file — what it is, who must sign it, the signatures so far. The
// admin apps and pp-client read, build, sign, merge and submit them. No network code: an offline
// signer links this library alone.

#include "ledger/chain/Types.h"
#include "ledger/ledger/Account.h"
#include "ledger/ledger/AccountIds.h"
#include "ledger/ledger/Ledger.h"
#include "ledger/program/Program.h"
#include "common/ResultOrError.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace pp::ledger::operation {

inline constexpr const char* kFormat = "pp-ledger-operation";
inline constexpr uint32_t kVersion = 1;

/** What an operation does, as its record says (never as the file claims). */
enum class Kind {
  Transfer,
  /** Several transfers from one account (record, then moreRecords), signed together. */
  Batch,
  Mint,
  NewAccount,
  AccountUpdate,
  /** An account's recovery set announcing its next keys (T_ACCOUNT_RECOVERY). */
  AccountRecovery,
  /** The registrar giving an issued account its domain (T_DOMAIN_ASSIGN). */
  DomainAssign,
  /** An account certifying (or clearing) its miner producer key (T_MINER_PRODUCER_KEY). */
  MinerProducerKey,
  /** An account making a program account (T_PROGRAM_CREATE). */
  ProgramCreate,
  /** An account calling a program account's method (T_PROGRAM_CALL). */
  ProgramCall,
  ConfigUpdate,
  BeaconCertificate,
  Recovery,
  Genesis,
  Other
};

std::string kindName(Kind kind);
std::optional<Kind> kindFromName(const std::string& name);
/** The kind of `record`, from its type and fields: a transfer from genesis to the reserve mints. */
Kind kindOf(const Ledger::Record& record);
/**
 * The account whose keys sign `record`, as the chain resolves it: the payer of a transfer or new
 * account, the account an update replaces, the genesis (admin) account of a config update, beacon certificate or genesis. None for a
 * recovery (the recovery key set signs it) or a kind the operation file does not know (Other).
 */
std::optional<uint64_t> signerAccountOf(const Ledger::Record& record);

/** Who must sign: `minSignatures` distinct keys of `publicKeys` (an account's, or a key set's). */
struct SignerSet {
  /** The account that pays or acts (none for a key set: the recovery set). */
  std::optional<uint64_t> account;
  uint32_t minSignatures{1};
  /** Raw ML-DSA-65 public keys. */
  std::vector<std::string> publicKeys;

  bool operator==(const SignerSet& other) const = default;
};

struct Operation {
  std::string networkId;
  /** Raw 32 bytes of the chain's block 0 hash; empty when the creator did not know it. */
  std::string genesisHash;
  /** Set from the record (kindOf) when built or read. */
  Kind kind{Kind::Other};
  /** The record without its signatures: type and data, what is signed. */
  Ledger::Record record;
  SignerSet signers;
  /** Raw signatures of `record` collected, in any order (each by a distinct key of `signers`). */
  std::vector<std::string> signatures;
  /**
   * The records after `record`, signed by the same keys, each carrying its own signatures in
   * `signatures`: a genesis's (block 0's system accounts and genesis miners), or a batch's (its
   * other transfers). A key has signed the operation once it has signed every record.
   */
  std::vector<Ledger::Record> moreRecords;
  /** The creator's free text: shown as theirs, never as what the operation does. */
  std::string notes;
  int64_t createdAt{0};
  /**
   * A program call's: the program its creator says the called account runs, or 0. Unsigned: tools show
   * the call's arguments as that program's, and `submit` checks it against the node first.
   */
  uint64_t program{0};
  /**
   * A config update's: the config it replaces (a packed `BlockChainConfig`), as its creator read it under a
   * checked tip; empty when not given. Unsigned: tools show the update against it, each changed setting old → new.
   */
  std::string configBefore;
};

/** The operation's kind: its record's, but a transfer with more transfers after it is a batch. */
Kind kindOf(const Operation& op);

/** The most transfers a batch carries. */
inline constexpr size_t kMaxBatchTransfers = 1000;

/** What is signed: the record's signing message for the operation's network. */
std::string signingMessage(const Operation& op);

/** The JSON file. */
std::string toJson(const Operation& op);
/**
 * Read a file's JSON: format and version known, fields well formed, `kind` as the record says.
 * Signatures are not checked here (check()).
 */
pp::Roe<Operation> fromJson(const std::string& json);
pp::Roe<Operation> load(const std::string& path);
/** Write `op` to `path`; replaces an existing file atomically when `overwrite`, else refuses one. */
pp::Roe<void> save(const Operation& op, const std::string& path, bool overwrite = false);

/**
 * A public key as people compare it: the first 8 bytes of BLAKE2b-256 of the raw key, as 16 hex
 * digits in groups of four — the same 8 bytes an Account ID starts with (pp-specs sharing/CARD.md).
 */
std::string fingerprint(const std::string& publicKey);

struct SignatureCheck {
  /** The keys that signed (a valid signature of every record), in `signers.publicKeys` order. */
  std::vector<std::string> signedBy;
  /** Signatures (of any record) that verify under no listed key, or repeat a key already counted. */
  size_t invalid{0};
  uint32_t needed{0};
  bool complete() const { return signedBy.size() >= needed; }
};

SignatureCheck check(const Operation& op);

/**
 * Sign `op` (every record) with `privateKey`: the key must be one of the signers', and not have
 * signed already. Returns the public key that signed.
 */
pp::Roe<std::string> sign(Operation& op, const std::string& privateKey);

/**
 * Copies of one operation signed apart, as one: everything but the signatures must be the same,
 * the unsigned `program` and `configBefore` included (a copy that would show otherwise is refused);
 * the valid signatures of all, each key once.
 */
pp::Roe<Operation> merge(const std::vector<Operation>& copies);

/** The record as a node takes it: with the valid signatures. Refused short of the quorum. */
pp::Roe<Ledger::Record> signedRecord(const Operation& op);
/** Every record (`record`, then `moreRecords`) with its valid signatures. Refused short of the quorum. */
pp::Roe<std::vector<Ledger::Record>> signedRecords(const Operation& op);

/**
 * Refused when `op` is a config update whose config names another network than the file's `networkId`: a config
 * update keeps the network id. `sign` and `signedRecords` refuse such a file; `summarize` shows it, first.
 */
pp::Roe<void> checkConfigNetwork(const Operation& op);

struct PhraseArg;

/**
 * A piece of a summary as words an app can say in its own language: a key naming an English template, the template's
 * arguments, and the English text. `key` empty: `text` is data (an amount from the caller's AmountText, a number, a
 * key's fingerprint, a domain, a network id) or a program's line, which has no key yet; it is shown as it is.
 *
 * Keys and their placeholder names are an interface for apps: a key's English template may be reworded; its
 * placeholders and its meaning never change. A different meaning is a new key. `summaryKeys()` lists every key with
 * its template.
 *
 * A keyed phrase's `text` is `render(phrase, English)`, said by the same code an app uses. How deep phrases nest is
 * fixed by this library's code, never by the operation's data (at most four levels): a list of any length (the keys
 * of a set, the totals of a batch) is one argument of data the library joins. Where a word has a singular and a
 * plural, the key picks the form ("op.value.key_count_one" and "op.value.key_count"); that covers English and Chinese.
 * A language with more forms needs the count itself, a later change.
 */
struct Phrase {
  std::string key;
  std::vector<PhraseArg> args;
  std::string text;
};

/** An argument of a phrase: `{name}` in its template. Its own phrase is said first, then put in once. */
struct PhraseArg {
  // A constructor, not an aggregate: GCC 12 and 13 at -O3 warn -Wmaybe-uninitialized falsely on a brace list of
  // aggregates that hold strings ({{"n", phrase}}); built through a constructor, the same lists compile clean.
  PhraseArg(std::string name, Phrase value) : name(std::move(name)), value(std::move(value)) {}

  std::string name;
  Phrase value;
};

/** A line of a summary: what it is about (`label`) and what the operation does to it (`value`). */
struct SummaryLine {
  Phrase label;
  Phrase value;
};

/** Every key a built-in summary can hold, with its English template ("op.transfer.headline", "Send {amount} …"). */
const std::vector<std::pair<std::string, std::string>>& summaryKeys();

/** How deep keyed phrases nest, at most: the deepest a built-in summary says, and the most `render` says. */
inline constexpr size_t kPhraseDepth = 4;

/** The template for a key, in some language; null when that language has none. */
using TemplateOf = std::function<const std::string*(const std::string& key)>;

/**
 * `phrase` in the language of `templateOf`: each `{name}` of the key's template replaced by its argument, said the
 * same way. What an argument says is put in as it is and never read for placeholders again, so a name from an
 * operation file holding "{amount}" shows as typed. Empty when a key, or a key of an argument, has no template, when
 * a template's placeholders are not exactly the phrase's arguments, or when keyed phrases nest deeper than
 * kPhraseDepth: the caller then shows the library's English (`text`) for the whole summary, not a mix within one
 * sentence.
 */
std::optional<std::string> render(const Phrase& phrase, const TemplateOf& templateOf);

/** What an operation does, for people: recomputed from the record, every time. */
struct Summary {
  std::string title;
  /**
   * One sentence read before anything else: what it does, with what decides it (amounts, accounts, keys)
   * ("Send 500 from Reserve to Account 1048626").
   */
  std::string headline;
  std::vector<std::pair<std::string, std::string>> lines;
  /**
   * Indexes into `lines` that are detail: a screen may show them on request. Every other line decides and is always
   * shown. A line is detail only when nothing a signer decides on is in it (a setting a config update leaves as in
   * force, compared against the chain's own config, not the file's word; a beacon certificate's dial hints); a
   * warning never is. Empty: every line decides.
   */
  std::vector<size_t> detail;
  /** The record's validity window (Unix seconds); 0 when it has none. */
  int64_t validFrom{0};
  int64_t validUntil{0};
  /**
   * The summary as phrases: the one source. `title`, `headline` and `lines` are its English text, built from it (each
   * phrase's `text`); they stay until the next major version and then go. `detail` indexes these lines as it does
   * `lines`. A program's own lines (terms, call arguments, params) have no key yet and say their English.
   *
   * All or nothing: an app says a summary in another language only when `render` gives text for the title, the
   * headline and every line's label and value; else it shows the whole summary in the library's English.
   */
  struct Keyed {
    Phrase title;
    Phrase headline;
    std::vector<SummaryLine> lines;
  };
  Keyed keyed;
};

/**
 * What a config update is shown against: a genesis meta in force as someone read it, and whose reading that is.
 * `full`: the admin keys and the genesis account's attachment were read too (a checked read); else the config only
 * (a file's configBefore).
 */
struct ConfigBaseline {
  GenesisAccountMeta meta;
  bool full{false};
  std::string whose;
};

/**
 * How an amount reads: `value` in base units of token `tokenId` (0: the native token, which every fee is in), the
 * whole phrase (with the token when it is not the native one). The caller decides the units; this library holds none.
 * The programs' own type: their lines take the same text.
 */
using AmountText = program::AmountText;

/** The amount in base units, digits grouped, with its token when it is not the native one ("1,000 of token 5"). */
std::string baseUnitsText(uint64_t value, uint64_t tokenId);

/**
 * A config update lists every setting it signs, always; against a baseline (`against`, else the file's configBefore)
 * each line that differs shows old → new, and the summary says whose baseline it is. Every amount it writes into the
 * title, headline or lines is `amount`'s text (`baseUnitsText` when empty), the built-in programs' own lines (terms,
 * call arguments, params) included; counts, heights, sizes and times are not amounts.
 */
pp::Roe<Summary> summarize(const Operation& op, const std::optional<ConfigBaseline>& against = std::nullopt,
                           const AmountText& amount = {});

/** A number as people read it: digits grouped by thousands ("1,000,000"). */
std::string groupDigits(uint64_t value);

// ---- Builders ----

struct Window {
  int64_t from{0};
  int64_t until{0};
};
/** A window opening a minute before `now` and lasting `validForSeconds` (the chain caps it). */
Window windowFrom(int64_t now, int64_t validForSeconds);

struct Common {
  std::string networkId;
  std::string genesisHash;
  SignerSet signers;
  Window window;
  /** 0: a random one. */
  uint64_t idempotentId{0};
  std::string notes;
  int64_t createdAt{0};
};

/**
 * A transfer of `amount` of `tokenId` (0: the native token) from the signers' account to `to`,
 * carrying `meta` (none by default).
 */
pp::Roe<Operation> transfer(const Common& common, uint64_t to, uint64_t amount, uint64_t fee, uint64_t tokenId = 0,
                            const std::string& meta = "");
/** One transfer of a batch: `amount` of `tokenId` (0: the native token) to `to`. */
struct Payment {
  uint64_t to{0};
  uint64_t amount{0};
  uint64_t tokenId{0};
};
/**
 * A batch: a transfer from the signers' account for each of `payments` (two or more, at most
 * kMaxBatchTransfers), each paying `feeEach` and carrying `meta` (the same for all: e.g. what the
 * batch is for). One validity window; each its own idempotency id.
 */
pp::Roe<Operation> transfers(const Common& common, const std::vector<Payment>& payments, uint64_t feeEach,
                             const std::string& meta = "");
/** New native tokens: a transfer from the genesis account to the reserve (the only way to mint). */
pp::Roe<Operation> mint(const Common& common, uint64_t amount, uint64_t fee);
/**
 * Give issued account `account` its domain `domain` (T_DOMAIN_ASSIGN, projects/domains): signed by
 * the registrar (`common.signers.account`), which pays `fee`.
 */
pp::Roe<Operation> assignDomain(const Common& common, uint64_t account, const std::string& domain, uint64_t fee);
/**
 * Certify `producerKey` (raw ML-DSA-65 public key; empty: clear it) as the miner producer key of the
 * signers' account (T_MINER_PRODUCER_KEY, WIRE_SCHEMA § Miner producer keys), which pays `fee`.
 */
pp::Roe<Operation> minerProducerKey(const Common& common, const std::string& producerKey, uint64_t fee);
/** A new account `id` funded with `amount` by the signers' account (the registrar for issued ids). */
pp::Roe<Operation> newAccount(const Common& common, uint64_t id, const UserAccount& account, uint64_t amount,
                              uint64_t fee);
/**
 * Replace account `current`'s keys (T_USER_UPDATE, signed by the keys in force — `common.signers`):
 * the account as it is, with `keys` and `minSignatures`, its native balance less the fee. The chain
 * keeps its own balances (renewals and transfers in between do not void it): only the fee leaves the
 * native balance as it is then.
 */
pp::Roe<Operation> replaceKeys(const Common& common, const UserAccount& current, const std::vector<std::string>& keys,
                               uint32_t minSignatures, uint64_t fee);
/**
 * Name account `current`'s first recovery set (projects/account-recovery; T_USER_UPDATE, signed by the
 * keys in force): `keys`, `minSignatures` of them to act, `delaySeconds` (at least half an epoch) from
 * an announcement to the earliest its keys take over. Its keys stay. Refused once it has a set: only
 * the set changes itself then (changeRecovery).
 */
pp::Roe<Operation> setRecovery(const Common& common, const UserAccount& current, const std::vector<std::string>& keys,
                               uint32_t minSignatures, uint64_t delaySeconds, uint64_t fee);
/**
 * The recovery set's actions on account `account` (T_ACCOUNT_RECOVERY), signed by that set
 * (`common.signers`: its keys and threshold, `account` the account); the account pays `fee`.
 * Announce its next `keys`: the account is frozen until they take over.
 */
pp::Roe<Operation> announceRecovery(const Common& common, uint64_t account, const std::vector<std::string>& keys,
                                    uint32_t minSignatures, uint64_t fee);
/** Withdraw the recovery announced: the account's keys sign again. */
pp::Roe<Operation> withdrawRecovery(const Common& common, uint64_t account, uint64_t fee);
/** Replace the recovery set with `keys` (none: remove it), `minSignatures` and `delaySeconds`. */
pp::Roe<Operation> changeRecovery(const Common& common, uint64_t account, const std::vector<std::string>& keys,
                                  uint32_t minSignatures, uint64_t delaySeconds, uint64_t fee);
/**
 * The chain's next config and genesis account (T_CONFIG, applied from the next epoch), signed by the
 * admin keys (`common.signers`, the genesis account). No fee.
 */
/**
 * A config update to `next`, signed by the admin keys. `before`, the config it replaces as the caller read it under
 * a checked tip, rides unsigned (Operation::configBefore) so the signers see what changes.
 */
pp::Roe<Operation> configUpdate(const Common& common, const GenesisAccountMeta& next,
                                const std::optional<BlockChainConfig>& before = std::nullopt);
/** A program account to make (T_PROGRAM_CREATE, projects/programs § 4). */
struct ProgramAccountSpec {
  /** Its id: a user-range id not yet taken. */
  uint64_t id{0};
  uint64_t program{0};
  /** In the program's format; `program::Program::describeTerms` shows them. */
  std::string terms;
  /** Where its balances go if it ends. */
  uint64_t onEnd{AccountIds::ID_RECYCLE};
  uint64_t capacity{0};
  /**
   * Funding from the signers' account, by token, and how much of it starts held (PG052): in the account's
   * token, beside native for its rent; each held at most what is paid in of its token.
   */
  TokenAmounts amounts;
  TokenAmounts held;
};
/** The signers' account makes program account `spec` and pays `fee`. */
pp::Roe<Operation> programCreate(const Common& common, const ProgramAccountSpec& spec, uint64_t fee);
/**
 * The signers' account calls `method` of program account `account` with `args`, paying `amounts` into it by
 * token (PG052); `newIds` are the ids for the accounts the call may make. `program` is the program the
 * caller takes `account` to run: kept in the file (unsigned) so tools show the call, checked on submit.
 */
pp::Roe<Operation> programCall(const Common& common, uint64_t account, uint64_t program, uint16_t method,
                               const std::string& args, const TokenAmounts& amounts,
                               const std::vector<uint64_t>& newIds, uint64_t fee);
/** A record built elsewhere (pp-client mk-beacon-cert, mk-recovery, mk-tx), its signatures dropped. */
pp::Roe<Operation> wrap(const Common& common, const Ledger::Record& record);
/**
 * Block 0 to sign offline (chain_genesis::records): the genesis record first. Its network and
 * signers (the genesis account's keys) come from the genesis record; no genesis hash (there is no
 * block 0 yet).
 */
pp::Roe<Operation> genesis(const std::vector<Ledger::Record>& records, const std::string& notes, int64_t createdAt);

} // namespace pp::ledger::operation
