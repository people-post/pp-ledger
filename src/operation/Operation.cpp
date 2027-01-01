#include "ledger/operation/Operation.h"

#include "ledger/chain/Types.h"
#include "ledger/ledger/AccountIds.h"
#include "ledger/program/Bytes.h"
#include "ledger/program/Program.h"
#include "common/io/Json.h"
#include "ledger/common/BinaryPack.hpp"
#include "ledger/common/Utilities.h"

#include <sodium.h>

#include <algorithm>
#include <filesystem>
#include <map>
#include <fstream>
#include <sstream>
#include <type_traits>
#include <variant>

namespace pp::ledger::operation {

using pp::common::Object;
using pp::common::Value;

namespace {

const std::vector<std::pair<Kind, std::string>>& kindNames() {
  static const std::vector<std::pair<Kind, std::string>> names = {{Kind::Transfer, "transfer"},
                                                                  {Kind::Batch, "batch"},
                                                                  {Kind::Mint, "mint"},
                                                                  {Kind::NewAccount, "new-account"},
                                                                  {Kind::AccountUpdate, "account-update"},
                                                                  {Kind::AccountRecovery, "account-recovery"},
                                                                  {Kind::DomainAssign, "domain-assign"},
                                                                  {Kind::MinerProducerKey, "miner-producer-key"},
                                                                  {Kind::ProgramCreate, "program-create"},
                                                                  {Kind::ProgramCall, "program-call"},
                                                                  {Kind::ConfigUpdate, "config-update"},
                                                                  {Kind::BeaconCertificate, "beacon-certificate"},
                                                                  {Kind::Recovery, "recovery"},
                                                                  {Kind::Genesis, "genesis"},
                                                                  {Kind::Other, "record"}};
  return names;
}

std::string toBase64(const std::string& bytes) {
  std::string out(sodium_base64_encoded_len(bytes.size(), sodium_base64_VARIANT_ORIGINAL), '\0');
  sodium_bin2base64(out.data(), out.size(), reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size(),
                    sodium_base64_VARIANT_ORIGINAL);
  out.resize(out.find('\0'));
  return out;
}

std::optional<std::string> fromBase64(const std::string& text) {
  std::string out(text.size(), '\0');
  size_t length = 0;
  if (sodium_base642bin(reinterpret_cast<unsigned char*>(out.data()), out.size(), text.data(), text.size(), nullptr,
                        &length, nullptr, sodium_base64_VARIANT_ORIGINAL) != 0) {
    return std::nullopt;
  }
  out.resize(length);
  return out;
}

uint64_t randomNonZero() {
  uint64_t value = 0;
  while (value == 0) {
    randombytes_buf(&value, sizeof(value));
  }
  return value;
}

/** Each of `signatures` matched to the first of `keys` it verifies under (of `message`) not yet matched. */
std::vector<std::optional<size_t>> matchSignatures(const std::vector<std::string>& keys, const std::string& message,
                                                   const std::vector<std::string>& signatures) {
  std::vector<bool> used(keys.size(), false);
  std::vector<std::optional<size_t>> matched;
  for (const auto& signature : signatures) {
    std::optional<size_t> key;
    for (size_t i = 0; i < keys.size(); ++i) {
      if (!used[i] && utl::mlDsaVerify(keys[i], message, signature)) {
        key = i;
        used[i] = true;
        break;
      }
    }
    matched.push_back(key);
  }
  return matched;
}

/** The valid ones of `signatures`, one per key, in key order. */
std::vector<std::string> validSignatures(const std::vector<std::string>& keys, const std::string& message,
                                         const std::vector<std::string>& signatures) {
  const auto matched = matchSignatures(keys, message, signatures);
  std::vector<std::pair<size_t, std::string>> byKey;
  for (size_t i = 0; i < matched.size(); ++i) {
    if (matched[i]) {
      byKey.emplace_back(*matched[i], signatures[i]);
    }
  }
  std::sort(byKey.begin(), byKey.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  std::vector<std::string> out;
  for (auto& entry : byKey) {
    out.push_back(std::move(entry.second));
  }
  return out;
}

/** A record of an operation and the signatures collected for it. */
template <typename Signatures>
struct Part {
  const Ledger::Record* record;
  Signatures* signatures;
};

/** `record` with `signatures`, then each of `moreRecords` with its own (const as `op` is). */
template <typename Op>
auto partsOf(Op& op) {
  using Signatures = std::conditional_t<std::is_const_v<Op>, const std::vector<std::string>, std::vector<std::string>>;
  std::vector<Part<Signatures>> parts{{&op.record, &op.signatures}};
  for (auto& more : op.moreRecords) {
    parts.push_back({&more, &more.signatures});
  }
  return parts;
}

/** Every built-in key and its English template: the one place the library's summary words live. */
const std::vector<std::pair<std::string, std::string>> kTemplates = {
    // Accounts the chain names, and every other one by its number.
    {"op.account.genesis", "Genesis (admin)"},
    {"op.account.reserve", "Reserve"},
    {"op.account.registrar", "Registrar"},
    {"op.account.fee", "Fee"},
    {"op.account.recycle", "Recycle"},
    {"op.account.numbered", "Account {id}"},
    // Titles and headlines, by operation.
    {"op.transfer.title", "Transfer"},
    {"op.transfer.headline", "Send {amount} from {from} to {to}"},
    {"op.batch.title", "{count} transfers from {from}"},
    {"op.batch.headline", "Send {count} transfers from {from}, {sums} in all"},
    {"op.mint.title", "Mint new tokens to the reserve"},
    {"op.mint.headline", "Mint {amount} new tokens to the Reserve"},
    {"op.new_account.title", "Create an account"},
    {"op.new_account.headline", "Create {account}, with {amount} from {from}"},
    {"op.account_update.title", "Update an account: its keys, its recovery"},
    {"op.account_update.headline", "Set {account}'s keys to {keys}, with a recovery set of {recovery}"},
    {"op.account_update.headline_no_recovery", "Set {account}'s keys to {keys}, with no recovery set"},
    {"op.program_create.title", "Make a {program} account"},
    {"op.program_create.title_unknown", "Make an account that runs program {id}"},
    {"op.program_create.headline", "Make {account}, a {program} account, with {amount} from {from}"},
    {"op.program_create.headline_unknown", "Make {account}, running program {id}, with {amount} from {from}"},
    {"op.program_call.title", "Call a program account"},
    {"op.program_call.headline", "Call {account} from {from}: {method}, paying {amount} into it"},
    {"op.domain_assign.title", "Give an account its domain"},
    {"op.domain_assign.headline", "Give {account} the domain {domain}"},
    {"op.producer_clear.title", "Clear a miner's producer key"},
    {"op.producer_clear.headline", "Clear {account}'s producer key: its own keys sign its blocks again"},
    {"op.producer_set.title", "Certify a miner's producer key"},
    {"op.producer_set.headline", "Let one producer key sign {account}'s blocks and sign-ins"},
    {"op.recovery_announce.title", "Recover an account: new keys, the account frozen until then"},
    {"op.recovery_announce.headline", "Recover {account} with new keys, {keys}; the account is frozen until then"},
    {"op.recovery_withdraw.title", "Withdraw an account's recovery"},
    {"op.recovery_withdraw.headline", "Withdraw the recovery of {account}: its keys sign again"},
    {"op.recovery_change.title", "Change an account's recovery set"},
    {"op.recovery_change.headline", "Set {account}'s recovery set to {keys}"},
    {"op.recovery_change.headline_remove", "Remove {account}'s recovery set"},
    {"op.config.title", "Change the chain's config (from the next epoch)"},
    {"op.config.headline_unbased",
     "Change the chain's config from the next epoch: every setting it signs is listed; the file names no config to "
     "compare them with"},
    {"op.config.headline_file",
     "Change the chain's config from the next epoch: compared only against the config the file names (its creator's "
     "word, not checked); every setting it signs is listed"},
    {"op.config.headline_one", "Change the chain's config from the next epoch: 1 change against the config in force"},
    {"op.config.headline_one_keys",
     "Change the chain's config from the next epoch: 1 change against the config in force, which replaces the admin "
     "keys"},
    {"op.config.headline_many",
     "Change the chain's config from the next epoch: {count} changes against the config in force"},
    {"op.config.headline_many_keys",
     "Change the chain's config from the next epoch: {count} changes against the config in force, one replaces the "
     "admin keys"},
    {"op.beacon.title", "Certify a new beacon key"},
    {"op.beacon.headline", "Certify beacon key {key} as generation {generation}"},
    {"op.beacon.headline_cutover",
     "Certify beacon key {key} as generation {generation}, dropping the blocks after "
     "{height}"},
    {"op.admin_recovery.title", "Replace the admin keys (recovery)"},
    {"op.admin_recovery.headline", "Replace the admin keys with {keys} (the recovery set acting)"},
    {"op.genesis.title", "Start the chain (genesis)"},
    {"op.genesis.headline", "Start network {network} on {time}, with {count} accounts besides its own"},
    {"op.genesis.headline_one", "Start network {network} on {time}, with 1 account besides its own"},
    {"op.other.title", "Transaction of type {type}"},
    {"op.other.headline", "A transaction of type {type}, which this tool cannot read"},
    {"op.refused.title", "REFUSED: {title}"},
    {"op.refused.headline", "REFUSED, not for this network: {headline}"},
    // Line labels.
    {"op.line.network", "Network"},
    {"op.line.not_for_network", "NOT FOR THIS NETWORK"},
    {"op.line.from", "From"},
    {"op.line.to", "To"},
    {"op.line.to_account", "To {account}"},
    {"op.line.amount", "Amount"},
    {"op.line.fee", "Fee"},
    {"op.line.fee_from_account", "Fee (from the account)"},
    {"op.line.fee_from_registrar", "Fee (from the registrar)"},
    {"op.line.total", "Total"},
    {"op.line.fees_all", "Fees, all"},
    {"op.line.each_carries", "Each carries"},
    {"op.line.account", "Account"},
    {"op.line.funded_by", "Funded by"},
    {"op.line.its_keys", "Its keys"},
    {"op.line.its_keys_then", "Its keys from then on"},
    {"op.line.its_domain", "Its domain"},
    {"op.line.its_recovery_set", "Its recovery set"},
    {"op.line.its_recovery_set_then", "Its recovery set from then on"},
    {"op.line.program", "Program"},
    {"op.line.program_said", "Program (as the creator says)"},
    {"op.line.made_by", "Made and funded by"},
    {"op.line.held", "Of it held"},
    {"op.line.on_end", "If it ends, its balances go to"},
    {"op.line.capacity", "Capacity (bytes)"},
    {"op.line.terms", "Terms"},
    {"op.line.terms_of", "Terms: {label}"},
    {"op.line.called_by", "Called by"},
    {"op.line.method", "Method"},
    {"op.line.arguments", "Arguments"},
    {"op.line.paid_into", "Paid into it"},
    {"op.line.new_ids", "Ids for the accounts it may make"},
    {"op.line.from_then_on", "From then on"},
    {"op.line.producer_key", "Producer key"},
    {"op.line.take_over", "They take over"},
    {"op.line.meanwhile", "Meanwhile"},
    {"op.line.signed_by", "Signed by"},
    {"op.line.compared_against", "Compared against"},
    {"op.line.settings_changed", "Settings changed"},
    {"op.line.admin_keys", "Admin keys"},
    {"op.line.attachment", "Genesis account attachment"},
    {"op.line.generation", "Generation"},
    {"op.line.beacon_key", "Beacon key"},
    {"op.line.cutover", "Cutover"},
    {"op.line.dial_hints", "Dial hints"},
    {"op.line.seed_anchor", "Seed anchor"},
    {"op.line.new_admin_keys", "New admin keys"},
    {"op.line.starts", "Starts"},
    {"op.line.native_symbol", "The native token's symbol"},
    {"op.line.recovery_keys", "Recovery keys"},
    {"op.line.beacon_key_generation", "Beacon key (generation {generation})"},
    {"op.line.miner", "Miner {id}"},
    // The config's settings, every one (describeConfig).
    {"op.line.genesis_time", "Genesis time (Unix seconds)"},
    {"op.line.slot_seconds", "Slot (seconds)"},
    {"op.line.slots_per_epoch", "Slots per epoch"},
    {"op.line.transactions_per_block", "Transactions per block"},
    {"op.line.block_bytes", "Block bytes"},
    {"op.line.finality_seconds", "Finality (seconds)"},
    {"op.line.validity_seconds", "Transaction validity, longest (seconds)"},
    {"op.line.mint_per_epoch", "Mint per epoch, most"},
    {"op.line.new_account_fee", "New account fee"},
    {"op.line.fee_coefficients", "Fee coefficients"},
    {"op.line.free_meta_bytes", "Free meta bytes"},
    {"op.line.meta_bytes_most", "Meta bytes, most"},
    {"op.line.heartbeat_slots", "Heartbeat slots"},
    {"op.line.miner_stake", "Miner stake, least"},
    {"op.line.miner_registration_fee", "Miner registration fee"},
    {"op.line.miner_due_after", "Miner due after (slots)"},
    {"op.line.miner_missed_slots", "Miner missed slots, most"},
    {"op.line.miner_cooldown", "Miner re-registration cooldown (epochs)"},
    {"op.line.checkpoint_blocks", "Checkpoint, least blocks"},
    {"op.line.checkpoint_age", "Checkpoint, least age (seconds)"},
    {"op.line.programs_on", "Programs on"},
    {"op.line.programs_closed", "Programs closed to new accounts"},
    {"op.line.call_depth", "Program call depth, most"},
    {"op.line.max_pledges", "Reserved (maxPledges, unused)"},
    {"op.line.params_of", "Params, program {program}"},
    {"op.line.cost_of", "Cost, program {program} method {method}"},
    // Values that are words.
    {"op.value.none", "none"},
    {"op.value.none_bracketed", "(none)"},
    {"op.value.keys", "{min} of {count}: {fingerprints}"},
    {"op.value.no_keys", "{min} of 0, no keys"},
    {"op.value.key_count", "{min} of {count} keys"},
    {"op.value.key_count_one", "{min} of 1 key"},
    {"op.value.days", "{n} day(s)"},
    {"op.value.hours", "{n} hour(s)"},
    {"op.value.seconds", "{n} s"},
    {"op.value.recovery_set", "{keys}; new keys wait at least {delay}, to an epoch start"},
    {"op.value.bytes_hashed", "{size} bytes, sha256 {hash}…"},
    {"op.value.size_bytes", "{size} bytes"},
    {"op.value.terms_unread", "{size} bytes that do not read as its terms"},
    {"op.value.metadata_bytes", "{size} bytes of metadata"},
    {"op.value.and", "{first} and {second}"},
    {"op.value.domain", "{domain} (its token's symbol; never changed)"},
    {"op.value.account_unread", "(the account record does not decode)"},
    {"op.value.program_named", "{id}, {name}"},
    {"op.value.program_unknown", "{id} (not one this tool knows)"},
    {"op.value.method", "method {method}"},
    {"op.value.method_said", "method {method} (the file says: {program} {name})"},
    {"op.value.method_number_said", "{method} (the file says: {name})"},
    {"op.value.own_keys_sign_again", "the account's own keys sign its blocks and sign-ins again"},
    {"op.value.producer_alone",
     "it alone signs the account's blocks and sign-ins (from the next block); it cannot move funds or change the "
     "account"},
    {"op.value.take_over", "at the first epoch start after the account's recovery delay"},
    {"op.value.frozen", "the account is frozen: its keys sign nothing; only its recovery set can withdraw this"},
    {"op.value.keys_sign_again", "as they are: they sign again"},
    {"op.value.no_recovery", "none: if its keys are lost, so is the account"},
    {"op.value.by_recovery_set", "the account's recovery set"},
    {"op.value.whose_file", "the config its creator gives in the file (configBefore): not signed, not checked here"},
    {"op.value.compared_nothing",
     "nothing: run `op show FILE --genesis-hash H` with a node of your own to see it against the config in force"},
    {"op.value.changed", "{old} → {now}  [changed]"},
    {"op.value.not_compared", "{value} (not compared)"},
    {"op.value.as_in_force", "{value}, as in force"},
    {"op.value.cutover", "block {height} (blocks after it are dropped)"},
    {"op.value.seed_anchor", "{anchor}, epoch {epoch}, {length} epochs"},
    {"op.value.native_symbol", "{domain} (the genesis account's domain)"},
    {"op.value.recovery_keys", "{keys}; takes effect {epochs} epoch(s) after announcing"},
    {"op.value.funded_keys", "{amount}; keys {keys}"},
    {"op.value.staked_keys", "{amount} staked; keys {keys}"},
    {"op.value.domain_then", "{domain}; {rest}"},
    {"op.value.with_producer", "{rest}; producer key {key}"},
    {"op.value.wrong_network",
     "This config update names network '{config}', and the file is for '{file}': a config update keeps the network "
     "id; not signed or sent"},
};

const std::string* englishTemplate(const std::string& key) {
  static const std::map<std::string, std::string> byKey(kTemplates.begin(), kTemplates.end());
  const auto found = byKey.find(key);
  return found == byKey.end() ? nullptr : &found->second;
}

/** Data, said as it is: an amount, a number, a fingerprint, a name from the file, or a program's own line. */
Phrase data(std::string text) {
  return Phrase{"", {}, std::move(text)};
}

/** What a phrase's text is when its English does not render: words, never a key. */
constexpr const char* kNotSaid = "(not said: a fault in this library)";

/**
 * The phrase of `key` with `args`, its English text said now. A key missing from kTemplates, or arguments that are
 * not its template's, is a fault in this library (SummaryKeysTest says every summary's phrases); `summarize` refuses
 * a summary holding such a phrase, so its text is never shown as a summary.
 */
Phrase say(const std::string& key, std::vector<PhraseArg> args = {}) {
  Phrase phrase{key, std::move(args), ""};
  auto text = render(phrase, englishTemplate);
  phrase.text = text ? std::move(text.value()) : kNotSaid;
  return phrase;
}

SummaryLine line(const std::string& labelKey, Phrase value) {
  return SummaryLine{say(labelKey), std::move(value)};
}

Phrase accountName(uint64_t id) {
  switch (id) {
    case AccountIds::ID_GENESIS:
      return say("op.account.genesis");
    case AccountIds::ID_RESERVE:
      return say("op.account.reserve");
    case AccountIds::ID_REGISTRAR:
      return say("op.account.registrar");
    case AccountIds::ID_FEE:
      return say("op.account.fee");
    case AccountIds::ID_RECYCLE:
      return say("op.account.recycle");
    default:
      return say("op.account.numbered", {{"id", data(std::to_string(id))}});
  }
}

Phrase number(uint64_t value) {
  return data(std::to_string(value));
}

/** A key set in a headline: "2 of 3 keys". */
Phrase keyCount(size_t keys, uint32_t minSignatures) {
  return keys == 1 ? say("op.value.key_count_one", {{"min", number(minSignatures)}})
                   : say("op.value.key_count", {{"min", number(minSignatures)}, {"count", number(keys)}});
}

/** The last line added to `s` is detail (Summary::detail). */
void markDetail(Summary& s) {
  s.detail.push_back(s.keyed.lines.size() - 1);
}

/** A key set: how many sign, of how many, and each key's fingerprint. */
Phrase keysLine(const std::vector<std::string>& keys, uint32_t minSignatures) {
  if (keys.empty()) {
    return say("op.value.no_keys", {{"min", number(minSignatures)}});
  }
  std::string fingerprints;
  for (size_t i = 0; i < keys.size(); ++i) {
    fingerprints += (i == 0 ? "" : ", ") + fingerprint(keys[i]);
  }
  return say("op.value.keys",
             {{"min", number(minSignatures)}, {"count", number(keys.size())}, {"fingerprints", data(fingerprints)}});
}

/** A recovery set: its keys, how many act, and how long an announcement waits at least. */
Phrase recoveryLine(const std::vector<std::string>& keys, uint32_t minSignatures, uint64_t delaySeconds) {
  const Phrase delay = delaySeconds % 86400 == 0  ? say("op.value.days", {{"n", number(delaySeconds / 86400)}})
                       : delaySeconds % 3600 == 0 ? say("op.value.hours", {{"n", number(delaySeconds / 3600)}})
                                                  : say("op.value.seconds", {{"n", number(delaySeconds)}});
  return say("op.value.recovery_set", {{"keys", keysLine(keys, minSignatures)}, {"delay", delay}});
}

template <typename Tx>
void windowOf(const Tx& tx, Summary& summary) {
  if constexpr (std::is_base_of_v<Ledger::TxIdempotencyWindow, Tx>) {
    summary.validFrom = tx.validationTsMin;
    summary.validUntil = tx.validationTsMax;
  }
}

/** Bytes this build does not read, as people compare them: the size and a short SHA-256, so a same-size change shows. */
Phrase bytesLine(const std::string& bytes) {
  return say("op.value.bytes_hashed",
             {{"size", number(bytes.size())}, {"hash", data(utl::sha256(bytes).substr(0, 16))}});
}

/** Every field of the config, for people: "every signed setting" rests on this (OperationTest guards its count). */
void describeConfig(const BlockChainConfig& c, std::vector<SummaryLine>& lines, const AmountText& amount) {
  // A count, a size or a duration: digits grouped. An amount of the native token: the caller's text.
  auto count = [&lines](const std::string& key, uint64_t value) {
    lines.push_back(line(key, data(groupDigits(value))));
  };
  auto money = [&lines, &amount](const std::string& key, uint64_t value) {
    lines.push_back(line(key, data(amount(value, 0))));
  };
  lines.push_back(line("op.line.network", data(c.networkId)));
  lines.push_back(line("op.line.genesis_time", data(std::to_string(c.genesisTime)))); // a time, not a number to read
  count("op.line.slot_seconds", c.slotDuration);
  count("op.line.slots_per_epoch", c.slotsPerEpoch);
  count("op.line.transactions_per_block", c.maxTransactionsPerBlock);
  count("op.line.block_bytes", c.maxBlockBytes);
  count("op.line.finality_seconds", c.finalitySeconds);
  count("op.line.validity_seconds", c.maxValidationTimespanSeconds);
  money("op.line.mint_per_epoch", c.maxIssuancePerEpoch);
  money("op.line.new_account_fee", c.newAccountFee);
  // Each coefficient is an amount of the native token (per its unit of size).
  std::string fees;
  for (size_t i = 0; i < c.minFeeCoefficients.size(); ++i) {
    fees += (i ? "; " : "") + amount(c.minFeeCoefficients[i], 0); // a separator no amount's text holds
  }
  lines.push_back(line("op.line.fee_coefficients", data(fees)));
  count("op.line.free_meta_bytes", c.freeCustomMetaSize);
  count("op.line.meta_bytes_most", c.maxCustomMetaSize);
  count("op.line.heartbeat_slots", c.heartbeatSlots);
  money("op.line.miner_stake", c.minerMinStake);
  money("op.line.miner_registration_fee", c.minerRegistrationFee);
  count("op.line.miner_due_after", c.minerDueAfterSlots);
  count("op.line.miner_missed_slots", c.minerMaxMissedSlots);
  count("op.line.miner_cooldown", c.minerReregisterCooldownEpochs);
  count("op.line.checkpoint_blocks", c.checkpoint.minBlocks);
  count("op.line.checkpoint_age", c.checkpoint.minAgeSeconds);
  auto ids = [](const std::vector<uint64_t>& list) {
    std::string out;
    for (size_t i = 0; i < list.size(); ++i) {
      out += (i ? ", " : "") + std::to_string(list[i]);
    }
    return list.empty() ? say("op.value.none") : data(out);
  };
  lines.push_back(line("op.line.programs_on", ids(c.programs.enabled)));
  if (!c.programs.closed.empty()) {
    lines.push_back(line("op.line.programs_closed", ids(c.programs.closed)));
  }
  count("op.line.call_depth", c.programs.maxCallDepth);
  count("op.line.max_pledges", c.programs.maxPledges);
  for (const auto& entry : c.programs.params) {
    // Each program describes its own (PG030); bytes no program here reads show as their size.
    const program::Program* program = program::Registry::builtIn().find(entry.program);
    auto described = program ? program->describeParams(entry.bytes, amount) : program::Lines{};
    if (described.empty()) {
      lines.push_back(
          SummaryLine{say("op.line.params_of", {{"program", number(entry.program)}}), bytesLine(entry.bytes)});
    }
    for (auto& [name, value] : described) {
      lines.push_back(SummaryLine{data(std::move(name)), data(std::move(value))}); // a program's line: no key yet
    }
  }
  for (const auto& entry : c.programs.costs) {
    lines.push_back(
        SummaryLine{say("op.line.cost_of", {{"program", number(entry.program)}, {"method", number(entry.method)}}),
                    data(amount(entry.cost, 0))});
  }
}

} // namespace

std::string kindName(Kind kind) {
  for (const auto& [k, name] : kindNames()) {
    if (k == kind) {
      return name;
    }
  }
  return "record";
}

std::optional<Kind> kindFromName(const std::string& name) {
  for (const auto& [k, n] : kindNames()) {
    if (n == name) {
      return k;
    }
  }
  return std::nullopt;
}

Kind kindOf(const Ledger::Record& record) {
  switch (record.type) {
    case Ledger::T_DEFAULT: {
      auto tx = utl::binaryUnpack<Ledger::TxDefault>(record.data);
      if (tx && tx.value().fromWalletId == AccountIds::ID_GENESIS && tx.value().toWalletId == AccountIds::ID_RESERVE) {
        return Kind::Mint;
      }
      return Kind::Transfer;
    }
    case Ledger::T_NEW_USER:
      return Kind::NewAccount;
    case Ledger::T_USER_UPDATE:
      return Kind::AccountUpdate;
    case Ledger::T_ACCOUNT_RECOVERY:
      return Kind::AccountRecovery;
    case Ledger::T_DOMAIN_ASSIGN:
      return Kind::DomainAssign;
    case Ledger::T_MINER_PRODUCER_KEY:
      return Kind::MinerProducerKey;
    case Ledger::T_PROGRAM_CREATE:
      return Kind::ProgramCreate;
    case Ledger::T_PROGRAM_CALL:
      return Kind::ProgramCall;
    case Ledger::T_CONFIG:
      return Kind::ConfigUpdate;
    case Ledger::T_BEACON_CERT:
      return Kind::BeaconCertificate;
    case Ledger::T_RECOVERY:
      return Kind::Recovery;
    case Ledger::T_GENESIS:
      return Kind::Genesis;
    case Ledger::T_BEACON_SEED:
      return Kind::Other; // the beacon publishes it itself, never through an operation file
    default:
      return Kind::Other;
  }
}

Kind kindOf(const Operation& op) {
  const Kind kind = kindOf(op.record);
  return kind == Kind::Transfer && !op.moreRecords.empty() ? Kind::Batch : kind;
}

std::optional<uint64_t> signerAccountOf(const Ledger::Record& record) {
  switch (record.type) {
    case Ledger::T_DEFAULT: {
      auto tx = utl::binaryUnpack<Ledger::TxDefault>(record.data);
      return tx ? std::optional<uint64_t>(tx.value().fromWalletId) : std::nullopt;
    }
    case Ledger::T_NEW_USER: {
      auto tx = utl::binaryUnpack<Ledger::TxNewUser>(record.data);
      return tx ? std::optional<uint64_t>(tx.value().fromWalletId) : std::nullopt;
    }
    case Ledger::T_USER_UPDATE: {
      auto tx = utl::binaryUnpack<Ledger::TxUserUpdate>(record.data);
      return tx ? std::optional<uint64_t>(tx.value().walletId) : std::nullopt;
    }
    case Ledger::T_DOMAIN_ASSIGN:
      return AccountIds::ID_REGISTRAR; // the registrar signs and pays
    case Ledger::T_MINER_PRODUCER_KEY: {
      auto tx = utl::binaryUnpack<Ledger::TxMinerProducerKey>(record.data);
      return tx ? std::optional<uint64_t>(tx.value().walletId) : std::nullopt;
    }
    case Ledger::T_ACCOUNT_RECOVERY: {
      // The recovered account; its recovery set signs (the signers name that set's keys).
      auto tx = utl::binaryUnpack<Ledger::TxAccountRecovery>(record.data);
      return tx ? std::optional<uint64_t>(tx.value().walletId) : std::nullopt;
    }
    case Ledger::T_PROGRAM_CREATE: {
      auto tx = utl::binaryUnpack<Ledger::TxProgramCreate>(record.data);
      return tx ? std::optional<uint64_t>(tx.value().fromWalletId) : std::nullopt;
    }
    case Ledger::T_PROGRAM_CALL: {
      auto tx = utl::binaryUnpack<Ledger::TxProgramCall>(record.data);
      return tx ? std::optional<uint64_t>(tx.value().fromWalletId) : std::nullopt;
    }
    case Ledger::T_CONFIG:
    case Ledger::T_BEACON_CERT:
    case Ledger::T_GENESIS:
      return AccountIds::ID_GENESIS;
    case Ledger::T_BEACON_SEED:
      return std::nullopt; // the beacon key signs it, not an account
    default:
      return std::nullopt;
  }
}

std::string signingMessage(const Operation& op) {
  return op.record.signingMessage(op.networkId);
}

static std::vector<Value> base64All(const std::vector<std::string>& items) {
  std::vector<Value> out;
  for (const auto& item : items) {
    out.emplace_back(toBase64(item));
  }
  return out;
}

static pp::Roe<std::vector<std::string>> fromBase64All(const pp::common::Array* array, const std::string& what) {
  std::vector<std::string> out;
  if (!array) {
    return out;
  }
  for (const auto& value : array->elements) {
    auto bytes = fromBase64(pp::common::asString(value).value_or(""));
    if (!bytes) {
      return pp::Error("Operation file has a malformed " + what);
    }
    out.push_back(std::move(*bytes));
  }
  return out;
}

std::string toJson(const Operation& op) {
  Object record;
  record.setJsonUInt("type", op.record.type);
  record.set("data", toBase64(op.record.data));
  Object signers;
  if (op.signers.account) {
    signers.setJsonUInt("account", *op.signers.account);
  }
  signers.setJsonUInt("minSignatures", op.signers.minSignatures);
  std::vector<Value> keys;
  for (const auto& key : op.signers.publicKeys) {
    keys.emplace_back(toBase64(key));
  }
  signers.set("publicKeys", Object::array(std::move(keys)));
  std::vector<Value> signatures;
  for (const auto& signature : op.signatures) {
    signatures.emplace_back(toBase64(signature));
  }
  Object root;
  root.set("format", kFormat);
  root.setJsonUInt("version", kVersion);
  root.set("networkId", op.networkId);
  root.set("genesisHash", utl::hexEncode(op.genesisHash));
  root.set("kind", kindName(kindOf(op)));
  root.set("record", record);
  root.set("signers", signers);
  root.set("signatures", Object::array(std::move(signatures)));
  if (!op.moreRecords.empty()) {
    std::vector<Value> more;
    for (const auto& extra : op.moreRecords) {
      auto entry = std::make_shared<Object>();
      entry->setJsonUInt("type", extra.type);
      entry->set("data", toBase64(extra.data));
      entry->set("signatures", Object::array(base64All(extra.signatures)));
      more.emplace_back(std::move(entry));
    }
    root.set("moreRecords", Object::array(std::move(more)));
  }
  root.set("notes", op.notes);
  root.set("createdAt", static_cast<int64_t>(op.createdAt));
  if (op.program != 0) {
    root.setJsonUInt("program", op.program);
  }
  if (!op.configBefore.empty()) {
    root.set("configBefore", toBase64(op.configBefore));
  }
  return pp::common::io::objectToJsonString(root, 2) + "\n";
}

/** The signers' account must be the one the chain checks the signatures against. */
static pp::Roe<void> checkSignerAccount(const Ledger::Record& record, const std::optional<uint64_t>& account) {
  const Kind kind = kindOf(record);
  if (kind == Kind::Other) {
    return {};
  }
  const auto expected = signerAccountOf(record);
  if (account == expected) {
    return {};
  }
  return pp::Error("a " + kindName(kind) + " is signed by " +
                   (expected ? "account " + std::to_string(*expected) : std::string("a key set, not an account")) +
                   ", the signers name " +
                   (account ? "account " + std::to_string(*account) : std::string("no account")));
}

pp::Roe<Operation> fromJson(const std::string& json) {
  Object root;
  if (!pp::common::io::objectFromJsonString(root, json)) {
    return pp::Error("Not an operation file: not JSON");
  }
  if (root.getString("format").value_or("") != kFormat) {
    return pp::Error("Not an operation file: format is not " + std::string(kFormat));
  }
  const auto version = root.getNonNegInt("version");
  if (!version || *version != kVersion) {
    return pp::Error("Operation file version " + (version ? std::to_string(*version) : std::string("?")) +
                     " is not supported (this tool reads version " + std::to_string(kVersion) + ")");
  }
  Operation op;
  op.networkId = root.getString("networkId").value_or("");
  if (op.networkId.empty()) {
    return pp::Error("Operation file names no network");
  }
  if (const auto hash = root.getString("genesisHash"); hash && !hash->empty()) {
    op.genesisHash = utl::hexDecode(*hash);
    if (op.genesisHash.size() != utl::SHA256_DIGEST_SIZE) {
      return pp::Error("Operation file genesisHash is not a 32-byte hex hash");
    }
  }
  const Object* record = root.getObject("record");
  if (!record) {
    return pp::Error("Operation file has no record");
  }
  const auto type = record->getNonNegInt("type");
  const auto data = fromBase64(record->getString("data").value_or(""));
  if (!type || *type > UINT16_MAX || !data) {
    return pp::Error("Operation file record is malformed");
  }
  op.record.type = static_cast<uint16_t>(*type);
  op.record.data = *data;
  if (!op.record.decode()) {
    return pp::Error("Operation file record does not decode as a type " + std::to_string(*type) + " transaction");
  }
  const Object* signers = root.getObject("signers");
  if (!signers) {
    return pp::Error("Operation file names no signers");
  }
  if (signers->contains("account")) {
    op.signers.account = signers->getNonNegInt("account");
    if (!op.signers.account) {
      return pp::Error("Operation file signers.account is not an account id");
    }
  }
  const auto minSignatures = signers->getNonNegInt("minSignatures");
  const auto* keys = signers->getArray("publicKeys");
  if (!minSignatures || *minSignatures == 0 || !keys) {
    return pp::Error("Operation file signers are malformed");
  }
  op.signers.minSignatures = static_cast<uint32_t>(*minSignatures);
  for (const auto& value : keys->elements) {
    auto key = fromBase64(pp::common::asString(value).value_or(""));
    if (!key || key->size() != utl::kMlDsaPublicKeyBytes) {
      return pp::Error("Operation file has a signer key that is not an ML-DSA-65 public key");
    }
    op.signers.publicKeys.push_back(*key);
  }
  if (op.signers.minSignatures > op.signers.publicKeys.size()) {
    return pp::Error("Operation file needs more signatures than it has signers");
  }
  if (auto ok = checkSignerAccount(op.record, op.signers.account); !ok) {
    return pp::Error("Operation file: " + ok.error().message);
  }
  if (const auto* signatures = root.getArray("signatures")) {
    for (const auto& value : signatures->elements) {
      auto signature = fromBase64(pp::common::asString(value).value_or(""));
      if (!signature) {
        return pp::Error("Operation file has a malformed signature");
      }
      op.signatures.push_back(*signature);
    }
  }
  const Kind recordKind = kindOf(op.record);
  if (const auto* more = root.getArray("moreRecords")) {
    if (recordKind != Kind::Genesis && recordKind != Kind::Transfer) {
      return pp::Error("Operation file: only a genesis or a batch of transfers carries more records");
    }
    if (recordKind == Kind::Transfer && (more->elements.empty() || more->elements.size() >= kMaxBatchTransfers)) {
      return pp::Error("Operation file: a batch carries 2 to " + std::to_string(kMaxBatchTransfers) + " transfers");
    }
    for (const auto& value : more->elements) {
      const Object* entry = pp::common::asObject(value);
      const auto moreType = entry ? entry->getNonNegInt("type") : std::nullopt;
      const auto moreData = entry ? fromBase64(entry->getString("data").value_or("")) : std::nullopt;
      if (!moreType || *moreType > UINT16_MAX || !moreData) {
        return pp::Error("Operation file has a malformed record in moreRecords");
      }
      Ledger::Record extra;
      extra.type = static_cast<uint16_t>(*moreType);
      extra.data = *moreData;
      if (recordKind == Kind::Genesis) {
        // Block 0 creates the system accounts and miners, each signed by the genesis account.
        if (extra.type != Ledger::T_NEW_USER || !extra.decode() || signerAccountOf(extra) != AccountIds::ID_GENESIS) {
          return pp::Error("Operation file: a genesis's more records are accounts the genesis account creates");
        }
      } else {
        // A batch: transfers from the same account, each a distinct transaction.
        if (extra.type != Ledger::T_DEFAULT || !extra.decode() || kindOf(extra) != Kind::Transfer ||
            signerAccountOf(extra) != op.signers.account) {
          return pp::Error("Operation file: a batch's more records are transfers from its account");
        }
        const bool repeated = extra.data == op.record.data ||
                              std::any_of(op.moreRecords.begin(), op.moreRecords.end(),
                                          [&extra](const Ledger::Record& r) { return r.data == extra.data; });
        if (repeated) {
          return pp::Error("Operation file: a batch carries the same transfer twice");
        }
      }
      auto signatures = fromBase64All(entry->getArray("signatures"), "signature");
      if (!signatures) {
        return signatures.error();
      }
      extra.signatures = std::move(signatures.value());
      op.moreRecords.push_back(std::move(extra));
    }
  }
  op.kind = kindOf(op);
  if (const auto claimed = root.getString("kind"); !claimed || kindFromName(*claimed) != op.kind) {
    return pp::Error("Operation file says it is a " + claimed.value_or("?") + ", its records make a " +
                     kindName(op.kind));
  }
  op.notes = root.getString("notes").value_or("");
  op.createdAt = root.getOrDefault("createdAt", int64_t{0});
  op.program = root.getNonNegInt("program").value_or(0);
  if (op.program != 0 && op.kind != Kind::ProgramCall) {
    return pp::Error("Operation file: only a program call names a program");
  }
  if (auto before = root.getString("configBefore")) {
    auto bytes = fromBase64(*before);
    if (!bytes) {
      return pp::Error("Operation file: configBefore is not base64");
    }
    if (op.kind != Kind::ConfigUpdate) {
      return pp::Error("Operation file: only a config update names the config it replaces");
    }
    if (!utl::binaryUnpack<BlockChainConfig>(bytes.value())) {
      return pp::Error("Operation file: configBefore is not a config");
    }
    op.configBefore = std::move(bytes.value());
  }
  return op;
}

pp::Roe<Operation> load(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return pp::Error("Cannot read " + path);
  }
  std::ostringstream text;
  text << in.rdbuf();
  auto op = fromJson(text.str());
  if (!op) {
    return pp::Error(path + ": " + op.error().message);
  }
  return op;
}

pp::Roe<void> save(const Operation& op, const std::string& path, bool overwrite) {
  const std::string json = toJson(op);
  if (!overwrite) {
    return utl::writeToNewFile(path, json);
  }
  const std::string temp = path + ".tmp";
  std::error_code ec;
  std::filesystem::remove(temp, ec);
  if (auto written = utl::writeToNewFile(temp, json); !written) {
    return written;
  }
  std::filesystem::rename(temp, path, ec);
  if (ec) {
    return pp::Error("Cannot replace " + path + ": " + ec.message());
  }
  return {};
}

std::string fingerprint(const std::string& publicKey) {
  return program::fingerprintOf(publicKey);
}

SignatureCheck check(const Operation& op) {
  SignatureCheck result;
  result.needed = op.signers.minSignatures;
  const auto& keys = op.signers.publicKeys;
  std::vector<bool> signedAll(keys.size(), true);
  for (const auto& part : partsOf(op)) {
    const auto matched = matchSignatures(keys, part.record->signingMessage(op.networkId), *part.signatures);
    std::vector<bool> signedThis(keys.size(), false);
    for (const auto& key : matched) {
      if (key) {
        signedThis[*key] = true;
      } else {
        ++result.invalid;
      }
    }
    for (size_t i = 0; i < keys.size(); ++i) {
      signedAll[i] = signedAll[i] && signedThis[i];
    }
  }
  for (size_t i = 0; i < keys.size(); ++i) {
    if (signedAll[i]) {
      result.signedBy.push_back(keys[i]);
    }
  }
  return result;
}

pp::Roe<std::string> sign(Operation& op, const std::string& privateKey) {
  if (auto network = checkConfigNetwork(op); !network) {
    return network.error();
  }
  const std::string message = signingMessage(op);
  auto signature = utl::mlDsaSign(privateKey, message);
  if (!signature) {
    return pp::Error("Cannot sign: " + signature.error().message);
  }
  std::optional<size_t> key;
  for (size_t i = 0; i < op.signers.publicKeys.size() && !key; ++i) {
    if (utl::mlDsaVerify(op.signers.publicKeys[i], message, signature.value())) {
      key = i;
    }
  }
  if (!key) {
    return pp::Error("This key is not one of the operation's signers");
  }
  const std::string& publicKey = op.signers.publicKeys[*key];
  const auto already = check(op);
  if (std::find(already.signedBy.begin(), already.signedBy.end(), publicKey) != already.signedBy.end()) {
    return pp::Error("This key has signed already (" + fingerprint(publicKey) + ")");
  }
  // Every record this key has not signed yet.
  for (const auto& part : partsOf(op)) {
    const std::string partMessage = part.record->signingMessage(op.networkId);
    const auto matched = matchSignatures(op.signers.publicKeys, partMessage, *part.signatures);
    if (std::find(matched.begin(), matched.end(), std::optional<size_t>(*key)) != matched.end()) {
      continue;
    }
    auto partSignature = part.record == &op.record ? signature : utl::mlDsaSign(privateKey, partMessage);
    if (!partSignature) {
      return pp::Error("Cannot sign: " + partSignature.error().message);
    }
    part.signatures->push_back(partSignature.value());
  }
  return publicKey;
}

pp::Roe<Operation> merge(const std::vector<Operation>& copies) {
  if (copies.empty()) {
    return pp::Error("Nothing to merge");
  }
  auto sameRecords = [](const Operation& a, const Operation& b) {
    if (a.record.type != b.record.type || a.record.data != b.record.data ||
        a.moreRecords.size() != b.moreRecords.size()) {
      return false;
    }
    for (size_t i = 0; i < a.moreRecords.size(); ++i) {
      if (a.moreRecords[i].type != b.moreRecords[i].type || a.moreRecords[i].data != b.moreRecords[i].data) {
        return false;
      }
    }
    return true;
  };
  Operation merged = copies.front();
  for (size_t i = 1; i < copies.size(); ++i) {
    const Operation& other = copies[i];
    const std::string copy = "Copy " + std::to_string(i + 1);
    if (other.networkId != merged.networkId || other.genesisHash != merged.genesisHash || !sameRecords(other, merged) ||
        !(other.signers == merged.signers) || other.notes != merged.notes || other.createdAt != merged.createdAt) {
      return pp::Error(copy + " is a different operation: only signatures may differ");
    }
    // Unsigned, but what a signer is shown. A copy saved by a tool that does not read the field carries none.
    for (const auto& [field, differs] : {std::pair{"program", other.program != merged.program},
                                         std::pair{"configBefore", other.configBefore != merged.configBefore}}) {
      if (differs) {
        return pp::Error(copy + "'s " + field + " differs from copy 1's: only signatures may differ. A copy saved by " +
                         "a tool that does not read " + field + " carries none: sign the original with a current tool");
      }
    }
    merged.signatures.insert(merged.signatures.end(), other.signatures.begin(), other.signatures.end());
    for (size_t r = 0; r < merged.moreRecords.size(); ++r) {
      auto& into = merged.moreRecords[r].signatures;
      const auto& from = other.moreRecords[r].signatures;
      into.insert(into.end(), from.begin(), from.end());
    }
  }
  for (const auto& part : partsOf(merged)) {
    *part.signatures =
        validSignatures(merged.signers.publicKeys, part.record->signingMessage(merged.networkId), *part.signatures);
  }
  return merged;
}

/** A config update naming another network than the file's: what is wrong, as a phrase; none when it is not that. */
static pp::Roe<std::optional<Phrase>> wrongNetwork(const Operation& op) {
  if (op.kind != Kind::ConfigUpdate) {
    return std::optional<Phrase>{};
  }
  auto tx = utl::binaryUnpack<Ledger::TxConfig>(op.record.data);
  GenesisAccountMeta meta;
  if (!tx || !meta.ltsFromString(tx.value().meta)) {
    return pp::Error("The config update does not decode");
  }
  if (meta.config.networkId != op.networkId) {
    return std::optional<Phrase>{
        say("op.value.wrong_network", {{"config", data(meta.config.networkId)}, {"file", data(op.networkId)}})};
  }
  return std::optional<Phrase>{};
}

pp::Roe<void> checkConfigNetwork(const Operation& op) {
  auto wrong = wrongNetwork(op);
  if (!wrong) {
    return wrong.error();
  }
  if (wrong.value()) {
    return pp::Error(wrong.value()->text);
  }
  return {};
}

pp::Roe<std::vector<Ledger::Record>> signedRecords(const Operation& op) {
  if (auto network = checkConfigNetwork(op); !network) {
    return network.error();
  }
  const auto checked = check(op);
  if (!checked.complete()) {
    return pp::Error("Signed by " + std::to_string(checked.signedBy.size()) + " of the " +
                     std::to_string(checked.needed) + " needed");
  }
  std::vector<Ledger::Record> out;
  for (const auto& part : partsOf(op)) {
    Ledger::Record record = *part.record;
    record.signatures =
        validSignatures(op.signers.publicKeys, part.record->signingMessage(op.networkId), *part.signatures);
    out.push_back(std::move(record));
  }
  return out;
}

pp::Roe<Ledger::Record> signedRecord(const Operation& op) {
  auto records = signedRecords(op);
  if (!records) {
    return records.error();
  }
  return records.value().front();
}

const std::vector<std::pair<std::string, std::string>>& summaryKeys() {
  return kTemplates;
}

namespace {

/** render, `phrase` being at keyed level `depth` (1 at the top). */
std::optional<std::string> renderAt(const Phrase& phrase, const TemplateOf& templateOf, size_t depth) {
  if (phrase.key.empty()) {
    return phrase.text;
  }
  if (depth > kPhraseDepth) {
    return std::nullopt; // deeper than any built-in summary says: the header's bound holds for any caller's phrase
  }
  const std::string* tmpl = templateOf(phrase.key);
  if (!tmpl) {
    return std::nullopt;
  }
  std::vector<bool> used(phrase.args.size(), false);
  std::string out;
  size_t at = 0;
  while (at < tmpl->size()) {
    const size_t open = tmpl->find('{', at);
    if (open == std::string::npos) {
      out.append(*tmpl, at, std::string::npos);
      break;
    }
    const size_t close = tmpl->find('}', open);
    if (close == std::string::npos) {
      return std::nullopt; // a "{" opens a placeholder, always
    }
    out.append(*tmpl, at, open - at);
    const std::string name = tmpl->substr(open + 1, close - open - 1);
    const auto arg =
        std::find_if(phrase.args.begin(), phrase.args.end(), [&](const auto& a) { return a.name == name; });
    if (arg == phrase.args.end()) {
      return std::nullopt;
    }
    auto said = renderAt(arg->value, templateOf, depth + 1);
    if (!said) {
      return std::nullopt;
    }
    out += said.value(); // put in once; never read for placeholders again
    used[static_cast<size_t>(arg - phrase.args.begin())] = true;
    at = close + 1;
  }
  // Every argument said: a template that drops one (an amount, an account) would hide it from a signer.
  if (std::find(used.begin(), used.end(), false) != used.end()) {
    return std::nullopt;
  }
  return out;
}

} // namespace

std::optional<std::string> render(const Phrase& phrase, const TemplateOf& templateOf) {
  return renderAt(phrase, templateOf, 1);
}

std::string groupDigits(uint64_t value) {
  std::string digits = std::to_string(value);
  for (int i = static_cast<int>(digits.size()) - 3; i > 0; i -= 3) {
    digits.insert(static_cast<size_t>(i), ",");
  }
  return digits;
}

std::string baseUnitsText(uint64_t value, uint64_t tokenId) {
  return groupDigits(value) + (tokenId ? " of token " + std::to_string(tokenId) : "");
}

pp::Roe<Summary> summarize(const Operation& op, const std::optional<ConfigBaseline>& against,
                           const AmountText& amountText) {
  const AmountText amount = amountText ? amountText : AmountText(baseUnitsText);
  auto money = [&amount](uint64_t value, uint64_t tokenId) { return data(amount(value, tokenId)); };
  // Amounts by token (PG052): none reads as the native token's 0; more than one, as one argument of joined data.
  auto moneyAll = [&amount, &money](const TokenAmounts& amounts) {
    if (amounts.empty()) {
      return money(0, 0);
    }
    if (amounts.size() == 1) {
      return money(amounts.begin()->second, amounts.begin()->first);
    }
    std::string first;
    std::string last;
    for (auto it = amounts.begin(); it != amounts.end(); ++it) {
      const std::string text = amount(it->second, it->first);
      if (std::next(it) == amounts.end()) {
        last = text;
      } else {
        first += (first.empty() ? "" : ", ") + text;
      }
    }
    return say("op.value.and", {{"first", data(first)}, {"second", data(last)}});
  };
  auto typed = op.record.decode();
  if (!typed) {
    return pp::Error("The record does not decode: " + typed.error().message);
  }
  auto wrong = wrongNetwork(op);
  if (!wrong) {
    return wrong.error();
  }
  Summary s;
  Phrase& title = s.keyed.title;
  Phrase& headline = s.keyed.headline;
  std::vector<SummaryLine>& lines = s.keyed.lines;
  const Kind kind = kindOf(op);
  std::visit([&s](const auto& tx) { windowOf(tx, s); }, typed.value());
  switch (kind) {
    case Kind::Transfer: {
      const auto& tx = std::get<Ledger::TxDefault>(typed.value());
      title = say("op.transfer.title");
      headline = say("op.transfer.headline", {{"amount", money(tx.amount, tx.tokenId)},
                                              {"from", accountName(tx.fromWalletId)},
                                              {"to", accountName(tx.toWalletId)}});
      lines = {line("op.line.from", accountName(tx.fromWalletId)), line("op.line.to", accountName(tx.toWalletId)),
               line("op.line.amount", money(tx.amount, tx.tokenId)), line("op.line.fee", money(tx.fee, 0))};
      break;
    }
    case Kind::Batch: {
      std::vector<Ledger::TxDefault> all{std::get<Ledger::TxDefault>(typed.value())};
      for (const auto& extra : op.moreRecords) {
        auto tx = utl::binaryUnpack<Ledger::TxDefault>(extra.data);
        if (!tx) {
          return pp::Error("A transfer of the batch does not decode");
        }
        all.push_back(tx.value());
      }
      const Phrase from = accountName(all.front().fromWalletId);
      title = say("op.batch.title", {{"count", number(all.size())}, {"from", from}});
      std::map<uint64_t, uint64_t> totals;
      uint64_t fees = 0;
      for (const auto& tx : all) {
        lines.push_back(SummaryLine{say("op.line.to_account", {{"account", accountName(tx.toWalletId)}}),
                                    money(tx.amount, tx.tokenId)});
        totals[tx.tokenId] += tx.amount;
        fees += tx.fee;
      }
      // A list of any length is one argument of joined data, so no phrase nests deeper for more tokens.
      std::vector<std::string> sums;
      for (const auto& [token, total] : totals) {
        lines.push_back(line("op.line.total", money(total, token)));
        sums.push_back(amount(total, token));
      }
      std::string first;
      for (size_t i = 0; i + 1 < sums.size(); ++i) {
        first += (i ? ", " : "") + sums[i];
      }
      const Phrase inAll = sums.size() == 1
                               ? data(sums.front())
                               : say("op.value.and", {{"first", data(first)}, {"second", data(sums.back())}});
      headline = say("op.batch.headline", {{"count", number(all.size())}, {"from", from}, {"sums", inAll}});
      lines.push_back(line("op.line.fees_all", money(fees, 0)));
      if (!all.front().meta.empty()) {
        lines.push_back(
            line("op.line.each_carries", say("op.value.metadata_bytes", {{"size", number(all.front().meta.size())}})));
        markDetail(s);
      }
      break;
    }
    case Kind::Mint: {
      const auto& tx = std::get<Ledger::TxDefault>(typed.value());
      title = say("op.mint.title");
      // The record's own token: a file naming another is shown with it, never as the native one.
      headline = say("op.mint.headline", {{"amount", money(tx.amount, tx.tokenId)}});
      lines = {line("op.line.amount", money(tx.amount, tx.tokenId)), line("op.line.fee", money(tx.fee, 0))};
      break;
    }
    case Kind::NewAccount: {
      const auto& tx = std::get<Ledger::TxNewUser>(typed.value());
      title = say("op.new_account.title");
      headline = say("op.new_account.headline", {{"account", accountName(tx.toWalletId)},
                                                 {"amount", money(tx.amount, 0)},
                                                 {"from", accountName(tx.fromWalletId)}});
      lines = {line("op.line.account", accountName(tx.toWalletId)),
               line("op.line.funded_by", accountName(tx.fromWalletId)), line("op.line.amount", money(tx.amount, 0)),
               line("op.line.fee", money(tx.fee, 0))};
      UserAccount account;
      if (account.ltsFromString(tx.meta)) {
        lines.push_back(line("op.line.its_keys", keysLine(account.wallet.publicKeys, account.wallet.minSignatures)));
        if (!account.wallet.domain.empty()) {
          lines.push_back(
              line("op.line.its_domain", say("op.value.domain", {{"domain", data(account.wallet.domain)}})));
        }
      } else {
        lines.push_back(line("op.line.its_keys", say("op.value.account_unread")));
      }
      break;
    }
    case Kind::AccountUpdate: {
      const auto& tx = std::get<Ledger::TxUserUpdate>(typed.value());
      title = say("op.account_update.title");
      UserAccount account;
      if (!account.ltsFromString(tx.meta)) {
        return pp::Error("The account update does not decode");
      }
      const auto& r = account.wallet.recovery;
      const Phrase keys = keyCount(account.wallet.publicKeys.size(), account.wallet.minSignatures);
      headline =
          r.hasSet()
              ? say("op.account_update.headline", {{"account", accountName(tx.walletId)},
                                                   {"keys", keys},
                                                   {"recovery", keyCount(r.publicKeys.size(), r.minSignatures)}})
              : say("op.account_update.headline_no_recovery", {{"account", accountName(tx.walletId)}, {"keys", keys}});
      lines = {line("op.line.account", accountName(tx.walletId)),
               line("op.line.its_keys_then", keysLine(account.wallet.publicKeys, account.wallet.minSignatures))};
      if (r.hasSet()) {
        lines.push_back(line("op.line.its_recovery_set", recoveryLine(r.publicKeys, r.minSignatures, r.delaySeconds)));
      }
      lines.push_back(line("op.line.fee", money(tx.fee, 0)));
      break;
    }
    case Kind::ProgramCreate: {
      const auto& tx = std::get<Ledger::TxProgramCreate>(typed.value());
      const program::Program* program = program::Registry::builtIn().find(tx.program);
      const std::string name = program && !program->name().empty() ? program->name() : "";
      const Phrase id = number(tx.program);
      title = name.empty() ? say("op.program_create.title_unknown", {{"id", id}})
                           : say("op.program_create.title", {{"program", data(name)}});
      headline = name.empty() ? say("op.program_create.headline_unknown", {{"account", accountName(tx.toWalletId)},
                                                                           {"id", id},
                                                                           {"amount", moneyAll(tx.amounts)},
                                                                           {"from", accountName(tx.fromWalletId)}})
                              : say("op.program_create.headline", {{"account", accountName(tx.toWalletId)},
                                                                   {"program", data(name)},
                                                                   {"amount", moneyAll(tx.amounts)},
                                                                   {"from", accountName(tx.fromWalletId)}});
      lines = {
          line("op.line.account", accountName(tx.toWalletId)),
          line("op.line.program", name.empty() ? say("op.value.program_unknown", {{"id", id}})
                                               : say("op.value.program_named", {{"id", id}, {"name", data(name)}})),
          line("op.line.made_by", accountName(tx.fromWalletId)),
          line("op.line.amount", moneyAll(tx.amounts)),
          line("op.line.held", moneyAll(tx.held)),
          line("op.line.on_end", accountName(tx.onEnd)),
          line("op.line.capacity", data(groupDigits(tx.capacity))),
          line("op.line.fee", money(tx.fee, 0))};
      const program::Lines terms = program ? program->describeTerms(tx.meta, amount) : program::Lines{};
      if (terms.empty()) {
        const Phrase size = number(tx.meta.size());
        lines.push_back(line("op.line.terms", program ? say("op.value.terms_unread", {{"size", size}})
                                                      : say("op.value.size_bytes", {{"size", size}})));
      }
      for (const auto& [label, value] : terms) {
        // A program's own words: no key yet.
        lines.push_back(SummaryLine{say("op.line.terms_of", {{"label", data(label)}}), data(value)});
      }
      break;
    }
    case Kind::ProgramCall: {
      const auto& tx = std::get<Ledger::TxProgramCall>(typed.value());
      const program::Program* program = op.program ? program::Registry::builtIn().find(op.program) : nullptr;
      const program::Lines call = program ? program->describeCall(tx.method, tx.meta, amount) : program::Lines{};
      title = say("op.program_call.title");
      // The signed method number, always; a name only as the file's reading: the program is the creator's word,
      // unsigned, and method numbers overlap across programs.
      Phrase method = say("op.value.method", {{"method", number(tx.method)}});
      for (const auto& [label, value] : call) {
        if (label == "Method") {
          method = say("op.value.method_said",
                       {{"method", number(tx.method)}, {"program", data(program->name())}, {"name", data(value)}});
          break;
        }
      }
      headline = say("op.program_call.headline", {{"account", accountName(tx.toWalletId)},
                                                  {"from", accountName(tx.fromWalletId)},
                                                  {"method", method},
                                                  {"amount", moneyAll(tx.amounts)}});
      lines = {line("op.line.account", accountName(tx.toWalletId)),
               line("op.line.called_by", accountName(tx.fromWalletId))};
      if (call.empty()) {
        lines.push_back(line("op.line.method", number(tx.method)));
        lines.push_back(line("op.line.arguments", say("op.value.size_bytes", {{"size", number(tx.meta.size())}})));
      } else {
        // The creator's word for the program: checked against the node on submit.
        lines.push_back(line("op.line.program_said", say("op.value.program_named", {{"id", number(op.program)},
                                                                                    {"name", data(program->name())}})));
        for (const auto& [label, value] : call) {
          // The signed number beside the name read under the creator's program, so the line states no unsigned
          // reading as fact.
          lines.push_back(label == "Method"
                              ? line("op.line.method", say("op.value.method_number_said",
                                                           {{"method", number(tx.method)}, {"name", data(value)}}))
                              : SummaryLine{data(label), data(value)}); // a program's: no key yet
        }
      }
      lines.push_back(line("op.line.paid_into", moneyAll(tx.amounts)));
      if (!tx.newAccountIds.empty()) {
        std::string ids;
        for (uint64_t id : tx.newAccountIds) {
          ids += (ids.empty() ? "" : ", ") + std::to_string(id);
        }
        lines.push_back(line("op.line.new_ids", data(ids)));
        markDetail(s);
      }
      lines.push_back(line("op.line.fee", money(tx.fee, 0)));
      break;
    }
    case Kind::DomainAssign: {
      const auto& tx = std::get<Ledger::TxDomainAssign>(typed.value());
      title = say("op.domain_assign.title");
      headline = say("op.domain_assign.headline", {{"account", accountName(tx.walletId)}, {"domain", data(tx.domain)}});
      lines = {line("op.line.account", accountName(tx.walletId)),
               line("op.line.its_domain", say("op.value.domain", {{"domain", data(tx.domain)}})),
               line("op.line.fee_from_registrar", money(tx.fee, 0))};
      break;
    }
    case Kind::MinerProducerKey: {
      const auto& tx = std::get<Ledger::TxMinerProducerKey>(typed.value());
      if (tx.producerKey.empty()) {
        title = say("op.producer_clear.title");
        headline = say("op.producer_clear.headline", {{"account", accountName(tx.walletId)}});
        lines = {line("op.line.account", accountName(tx.walletId)),
                 line("op.line.from_then_on", say("op.value.own_keys_sign_again"))};
      } else {
        title = say("op.producer_set.title");
        headline = say("op.producer_set.headline", {{"account", accountName(tx.walletId)}});
        lines = {line("op.line.account", accountName(tx.walletId)),
                 line("op.line.producer_key", keysLine({tx.producerKey}, 1)),
                 line("op.line.from_then_on", say("op.value.producer_alone"))};
      }
      lines.push_back(line("op.line.fee_from_account", money(tx.fee, 0)));
      break;
    }
    case Kind::AccountRecovery: {
      const auto& tx = std::get<Ledger::TxAccountRecovery>(typed.value());
      AccountRecoveryAction action;
      if (!action.ltsFromString(tx.meta)) {
        return pp::Error("The account recovery does not decode");
      }
      const Phrase account = accountName(tx.walletId);
      lines = {line("op.line.account", account)};
      switch (action.kind) {
        case AccountRecoveryAction::ANNOUNCE:
          title = say("op.recovery_announce.title");
          headline = say("op.recovery_announce.headline",
                         {{"account", account}, {"keys", keyCount(action.publicKeys.size(), action.minSignatures)}});
          lines.push_back(line("op.line.its_keys_then", keysLine(action.publicKeys, action.minSignatures)));
          lines.push_back(line("op.line.take_over", say("op.value.take_over")));
          lines.push_back(line("op.line.meanwhile", say("op.value.frozen")));
          break;
        case AccountRecoveryAction::WITHDRAW:
          title = say("op.recovery_withdraw.title");
          headline = say("op.recovery_withdraw.headline", {{"account", account}});
          lines.push_back(line("op.line.its_keys", say("op.value.keys_sign_again")));
          break;
        case AccountRecoveryAction::CHANGE:
          title = say("op.recovery_change.title");
          headline =
              action.publicKeys.empty()
                  ? say("op.recovery_change.headline_remove", {{"account", account}})
                  : say("op.recovery_change.headline",
                        {{"account", account}, {"keys", keyCount(action.publicKeys.size(), action.minSignatures)}});
          lines.push_back(line("op.line.its_recovery_set_then",
                               action.publicKeys.empty()
                                   ? say("op.value.no_recovery")
                                   : recoveryLine(action.publicKeys, action.minSignatures, action.delaySeconds)));
          break;
        default:
          return pp::Error("Unknown account recovery action " + std::to_string(action.kind));
      }
      lines.push_back(line("op.line.signed_by", say("op.value.by_recovery_set")));
      markDetail(s);
      lines.push_back(line("op.line.fee_from_account", money(tx.fee, 0)));
      break;
    }
    case Kind::ConfigUpdate: {
      const auto& tx = std::get<Ledger::TxConfig>(typed.value());
      title = say("op.config.title");
      GenesisAccountMeta meta;
      if (!meta.ltsFromString(tx.meta)) {
        return pp::Error("The config update does not decode");
      }
      // Every setting it signs, always: a baseline only marks what differs from it, so nothing signed can hide.
      std::optional<ConfigBaseline> base = against;
      std::optional<Phrase> whose;
      if (base) {
        whose = data(base->whose); // the caller's own words
      } else if (!op.configBefore.empty()) {
        auto before = utl::binaryUnpack<BlockChainConfig>(op.configBefore);
        if (!before) {
          return pp::Error("The config it replaces does not decode");
        }
        base = ConfigBaseline{};
        base->meta.config = before.value();
        whose = say("op.value.whose_file");
      }
      // Each config twice, line for line: as shown (the caller's text) and exact (base units). What changed is
      // decided on the exact lines, so a caller whose text is the same for two values hides no change.
      std::vector<SummaryLine> will;
      describeConfig(meta.config, will, amount);
      std::vector<SummaryLine> willExact;
      describeConfig(meta.config, willExact, baseUnitsText);
      // Only a baseline from the chain (full) may fold a setting as detail: the file's own configBefore is its
      // author's word, and a changed value copied into it must not hide the change.
      const bool fromChain = base && base->full;
      size_t changed = 0;
      auto mark = [&changed](const Phrase& old, const Phrase& now) {
        ++changed;
        return say("op.value.changed", {{"old", old}, {"now", now}});
      };
      if (!base) {
        headline = say("op.config.headline_unbased");
        lines = std::move(will);
        lines.push_back(line("op.line.compared_against", say("op.value.compared_nothing")));
      } else {
        std::vector<SummaryLine> was;
        describeConfig(base->meta.config, was, amount);
        std::vector<SummaryLine> wasExact;
        describeConfig(base->meta.config, wasExact, baseUnitsText);
        // A setting is found by its label, as said in English (a program's params lines have no key).
        auto at = [](const std::vector<SummaryLine>& exact, const std::string& label) {
          const auto found =
              std::find_if(exact.begin(), exact.end(), [&](const auto& l) { return l.label.text == label; });
          return static_cast<size_t>(found - exact.begin());
        };
        for (size_t i = 0; i < will.size(); ++i) {
          const SummaryLine& now = will[i];
          const size_t old = at(wasExact, now.label.text);
          if (old == wasExact.size()) {
            lines.push_back(SummaryLine{now.label, mark(say("op.value.none_bracketed"), now.value)});
          } else {
            const bool same = wasExact[old].value.text == willExact[i].value.text;
            lines.push_back(SummaryLine{now.label, same ? now.value : mark(was[old].value, now.value)});
            if (fromChain && same) {
              markDetail(s); // as in force: nothing to decide on
            }
          }
        }
        for (size_t i = 0; i < was.size(); ++i) {
          if (at(willExact, wasExact[i].label.text) == willExact.size()) {
            lines.push_back(SummaryLine{was[i].label, mark(was[i].value, say("op.value.none_bracketed"))});
          }
        }
        lines.push_back(line("op.line.compared_against", *whose));
        lines.push_back(line("op.line.settings_changed", number(changed)));
      }
      bool keysChanged = false;
      bool attachmentChanged = false;
      const auto& wallet = meta.genesis.wallet;
      Phrase keys = keysLine(wallet.publicKeys, wallet.minSignatures);
      Phrase attachment = bytesLine(meta.genesis.meta);
      if (fromChain) {
        const auto& oldWallet = base->meta.genesis.wallet;
        if (oldWallet.publicKeys != wallet.publicKeys || oldWallet.minSignatures != wallet.minSignatures) {
          keys = say("op.value.changed",
                     {{"old", keysLine(oldWallet.publicKeys, oldWallet.minSignatures)}, {"now", keys}});
          keysChanged = true;
        }
        attachmentChanged = base->meta.genesis.meta != meta.genesis.meta;
        attachment = attachmentChanged
                         ? say("op.value.changed", {{"old", bytesLine(base->meta.genesis.meta)}, {"now", attachment}})
                         : say("op.value.as_in_force", {{"value", attachment}});
      } else {
        keys = say("op.value.not_compared", {{"value", keys}});
        attachment = say("op.value.not_compared", {{"value", attachment}});
      }
      // A config update replaces the admin keys and the genesis account's attachment too, not only the config.
      lines.push_back(line("op.line.admin_keys", keys));
      if (fromChain && !keysChanged) {
        markDetail(s);
      }
      lines.push_back(line("op.line.attachment", attachment));
      if (fromChain && !attachmentChanged) {
        markDetail(s);
      }
      if (fromChain) {
        const size_t all = changed + (keysChanged ? 1 : 0) + (attachmentChanged ? 1 : 0);
        // Who controls the chain is named, not only counted.
        headline = all == 1 ? say(keysChanged ? "op.config.headline_one_keys" : "op.config.headline_one")
                            : say(keysChanged ? "op.config.headline_many_keys" : "op.config.headline_many",
                                  {{"count", number(all)}});
      } else if (base) {
        headline = say("op.config.headline_file");
      }
      break;
    }
    case Kind::BeaconCertificate: {
      const auto& tx = std::get<Ledger::TxBeaconCert>(typed.value());
      title = say("op.beacon.title");
      BeaconCertificate cert;
      if (!cert.ltsFromString(tx.meta)) {
        return pp::Error("The beacon certificate does not decode");
      }
      const Phrase height = number(cert.cutoverHeight);
      lines = {line("op.line.generation", number(cert.generation)),
               line("op.line.beacon_key", data(fingerprint(cert.publicKey))),
               line("op.line.cutover",
                    cert.hasCutover() ? say("op.value.cutover", {{"height", height}}) : say("op.value.none")),
               line("op.line.dial_hints", number(cert.dialHints.size()))};
      markDetail(s);
      lines.push_back(line("op.line.seed_anchor",
                           cert.hasSeedChain()
                               ? say("op.value.seed_anchor", {{"anchor", data(utl::hexEncode(cert.seedAnchor))},
                                                              {"epoch", number(cert.seedAnchorEpoch)},
                                                              {"length", number(cert.seedChainLength)}})
                               : say("op.value.none")));
      const std::vector<PhraseArg> named{{"key", data(fingerprint(cert.publicKey))},
                                         {"generation", number(cert.generation)}};
      if (cert.hasCutover()) {
        auto args = named;
        args.push_back({"height", height});
        headline = say("op.beacon.headline_cutover", std::move(args));
      } else {
        headline = say("op.beacon.headline", named);
      }
      break;
    }
    case Kind::Recovery: {
      const auto& tx = std::get<Ledger::TxRecovery>(typed.value());
      title = say("op.admin_recovery.title");
      RecoveryAnnouncement announcement;
      if (!announcement.ltsFromString(tx.meta)) {
        return pp::Error("The recovery announcement does not decode");
      }
      lines = {line("op.line.new_admin_keys", keysLine(announcement.adminPublicKeys, announcement.adminMinSignatures))};
      headline = say("op.admin_recovery.headline",
                     {{"keys", keyCount(announcement.adminPublicKeys.size(), announcement.adminMinSignatures)}});
      break;
    }
    case Kind::Genesis: {
      const auto& tx = std::get<Ledger::TxGenesis>(typed.value());
      title = say("op.genesis.title");
      GenesisAccountMeta meta;
      if (!meta.ltsFromString(tx.meta)) {
        return pp::Error("The genesis record does not decode");
      }
      const Phrase starts = data(utl::formatTimestampLocal(meta.config.genesisTime));
      const size_t others = op.moreRecords.size();
      headline = others == 1
                     ? say("op.genesis.headline_one", {{"network", data(meta.config.networkId)}, {"time", starts}})
                     : say("op.genesis.headline",
                           {{"network", data(meta.config.networkId)}, {"time", starts}, {"count", number(others)}});
      lines.push_back(line("op.line.starts", starts));
      describeConfig(meta.config, lines, amount);
      lines.push_back(
          line("op.line.admin_keys", keysLine(meta.genesis.wallet.publicKeys, meta.genesis.wallet.minSignatures)));
      if (!meta.genesis.wallet.domain.empty()) {
        lines.push_back(line("op.line.native_symbol",
                             say("op.value.native_symbol", {{"domain", data(meta.genesis.wallet.domain)}})));
      }
      const auto& recovery = meta.authority.recovery;
      lines.push_back(
          line("op.line.recovery_keys",
               say("op.value.recovery_keys", {{"keys", keysLine(recovery.publicKeys, recovery.minSignatures)},
                                              {"epochs", number(recovery.delayEpochs)}})));
      lines.push_back(
          SummaryLine{say("op.line.beacon_key_generation", {{"generation", number(meta.authority.beacon.generation)}}),
                      data(fingerprint(meta.authority.beacon.publicKey))});
      for (const auto& extra : op.moreRecords) {
        auto account = utl::binaryUnpack<Ledger::TxNewUser>(extra.data);
        UserAccount created;
        if (!account || !created.ltsFromString(account.value().meta)) {
          return pp::Error("A genesis account record does not decode");
        }
        const uint64_t id = account.value().toWalletId;
        const bool miner = created.wallet.miner.registered;
        Phrase value = keysLine(created.wallet.publicKeys, created.wallet.minSignatures);
        if (account.value().amount > 0) {
          value = say(miner ? "op.value.staked_keys" : "op.value.funded_keys",
                      {{"amount", money(account.value().amount, 0)}, {"keys", value}});
        }
        if (!created.wallet.domain.empty()) {
          value = say("op.value.domain_then", {{"domain", data(created.wallet.domain)}, {"rest", value}});
        }
        if (created.wallet.miner.hasProducerKey()) {
          value = say("op.value.with_producer",
                      {{"rest", value}, {"key", keysLine({created.wallet.miner.producerKey}, 1)}});
        }
        lines.push_back(SummaryLine{miner ? say("op.line.miner", {{"id", number(id)}}) : accountName(id), value});
      }
      break;
    }
    case Kind::Other:
      title = say("op.other.title", {{"type", number(op.record.type)}});
      headline = say("op.other.headline", {{"type", number(op.record.type)}});
      break;
  }
  // The network first, said once: a genesis or a config update lists its config's network among the settings, and
  // when that is the file's own it moves up rather than being said twice. It never folds: the signature binds it.
  const auto own = std::find_if(lines.begin(), lines.end(), [&op](const SummaryLine& l) {
    return l.label.key == "op.line.network" && l.value.key.empty() && l.value.text == op.networkId;
  });
  size_t above = 0;
  if (own == lines.end()) {
    lines.insert(lines.begin(), line("op.line.network", data(op.networkId)));
    above = 1;
  } else {
    const size_t at = static_cast<size_t>(own - lines.begin());
    std::rotate(lines.begin(), own, own + 1);
    s.detail.erase(std::remove(s.detail.begin(), s.detail.end(), at), s.detail.end());
    for (auto& index : s.detail) {
      index += index < at ? 1 : 0;
    }
  }
  if (wrong.value()) {
    // First, above everything: this tool neither signs nor submits it.
    title = say("op.refused.title", {{"title", title}});
    headline = say("op.refused.headline", {{"headline", headline}});
    lines.insert(lines.begin(), line("op.line.not_for_network", *wrong.value()));
    ++above;
  }
  for (auto& index : s.detail) {
    index += above;
  }
  // Said whole or not at all: a phrase whose English does not render is a fault in this library, and a summary
  // holding one is refused rather than shown with a gap where an amount or an account would be.
  std::vector<const Phrase*> said{&title, &headline};
  for (const auto& l : lines) {
    said.push_back(&l.label);
    said.push_back(&l.value);
  }
  for (const Phrase* phrase : said) {
    if (!render(*phrase, englishTemplate)) {
      return pp::Error("This operation's summary could not be put in words: a fault in this library");
    }
  }
  // The English text, built from the phrases in this one place (kept until the next major).
  s.title = title.text;
  s.headline = headline.text;
  for (const auto& l : lines) {
    s.lines.emplace_back(l.label.text, l.value.text);
  }
  return s;
}

Window windowFrom(int64_t now, int64_t validForSeconds) {
  Window window;
  window.from = now - 60;
  window.until = window.from + validForSeconds;
  return window;
}

namespace {

Operation start(const Common& common) {
  Operation op;
  op.networkId = common.networkId;
  op.genesisHash = common.genesisHash;
  op.signers = common.signers;
  op.notes = common.notes;
  op.createdAt = common.createdAt;
  return op;
}

template <typename Tx>
void stamp(Tx& tx, const Common& common) {
  tx.idempotentId = common.idempotentId ? common.idempotentId : randomNonZero();
  tx.validationTsMin = common.window.from;
  tx.validationTsMax = common.window.until;
}

pp::Roe<void> checkCommon(const Common& common, bool needsAccount) {
  if (common.networkId.empty()) {
    return pp::Error("No network id");
  }
  if (common.signers.publicKeys.empty() || common.signers.minSignatures == 0 ||
      common.signers.minSignatures > common.signers.publicKeys.size()) {
    return pp::Error("The signers need at least one key, and no more signatures than keys");
  }
  if (needsAccount && !common.signers.account) {
    return pp::Error("The signers' account is not given");
  }
  if (common.window.until <= common.window.from) {
    return pp::Error("The validity window is empty");
  }
  return {};
}

} // namespace

pp::Roe<Operation> transfer(const Common& common, uint64_t to, uint64_t amount, uint64_t fee, uint64_t tokenId,
                            const std::string& meta) {
  if (auto ok = checkCommon(common, true); !ok) {
    return ok.error();
  }
  Ledger::TxDefault tx;
  tx.tokenId = tokenId;
  tx.fromWalletId = *common.signers.account;
  tx.toWalletId = to;
  tx.amount = amount;
  tx.fee = fee;
  tx.meta = meta;
  stamp(tx, common);
  Operation op = start(common);
  op.record.type = Ledger::T_DEFAULT;
  op.record.data = utl::binaryPack(tx);
  op.kind = kindOf(op.record);
  return op;
}

pp::Roe<Operation> transfers(const Common& common, const std::vector<Payment>& payments, uint64_t feeEach,
                             const std::string& meta) {
  if (auto ok = checkCommon(common, true); !ok) {
    return ok.error();
  }
  if (payments.size() < 2 || payments.size() > kMaxBatchTransfers) {
    return pp::Error("A batch carries 2 to " + std::to_string(kMaxBatchTransfers) + " transfers");
  }
  const uint64_t from = *common.signers.account;
  Operation op = start(common);
  for (size_t i = 0; i < payments.size(); ++i) {
    const Payment& p = payments[i];
    if (p.amount == 0 || p.to == from) {
      return pp::Error("Transfer " + std::to_string(i + 1) + " of the batch: " +
                       (p.amount == 0 ? "an amount above 0" : "it cannot go to the account it comes from"));
    }
    if (from == AccountIds::ID_GENESIS && p.to == AccountIds::ID_RESERVE) {
      return pp::Error("A mint is not batched");
    }
    Ledger::TxDefault tx;
    tx.tokenId = p.tokenId;
    tx.fromWalletId = from;
    tx.toWalletId = p.to;
    tx.amount = p.amount;
    tx.fee = feeEach;
    tx.meta = meta;
    Common each = common;
    each.idempotentId = common.idempotentId ? common.idempotentId + i : 0;
    stamp(tx, each);
    Ledger::Record record;
    record.type = Ledger::T_DEFAULT;
    record.data = utl::binaryPack(tx);
    if (i == 0) {
      op.record = std::move(record);
    } else {
      op.moreRecords.push_back(std::move(record));
    }
  }
  op.kind = Kind::Batch;
  return op;
}

pp::Roe<Operation> mint(const Common& common, uint64_t amount, uint64_t fee) {
  Common genesis = common;
  genesis.signers.account = AccountIds::ID_GENESIS;
  return transfer(genesis, AccountIds::ID_RESERVE, amount, fee);
}

pp::Roe<Operation> newAccount(const Common& common, uint64_t id, const UserAccount& account, uint64_t amount,
                              uint64_t fee) {
  if (auto ok = checkCommon(common, true); !ok) {
    return ok.error();
  }
  Ledger::TxNewUser tx;
  tx.fromWalletId = *common.signers.account;
  tx.toWalletId = id;
  tx.amount = amount;
  tx.fee = fee;
  tx.meta = account.ltsToString();
  stamp(tx, common);
  Operation op = start(common);
  op.record.type = Ledger::T_NEW_USER;
  op.record.data = utl::binaryPack(tx);
  op.kind = Kind::NewAccount;
  return op;
}

pp::Roe<Operation> assignDomain(const Common& common, uint64_t account, const std::string& domain, uint64_t fee) {
  if (auto ok = checkCommon(common, true); !ok) {
    return ok.error();
  }
  if (common.signers.account != AccountIds::ID_REGISTRAR) {
    return pp::Error("The registrar gives domains: its keys sign");
  }
  if (account < AccountIds::ID_FIRST_ISSUED || account >= AccountIds::ID_FIRST_USER) {
    return pp::Error("Only issued accounts get a domain from the registrar");
  }
  if (domain.size() < 4 || domain.size() > 7 ||
      !std::all_of(domain.begin(), domain.end(), [](char c) { return c >= 'A' && c <= 'Z'; })) {
    return pp::Error("An issued account's domain is 4 to 7 capital letters A-Z");
  }
  Ledger::TxDomainAssign tx;
  tx.walletId = account;
  tx.domain = domain;
  tx.fee = fee;
  stamp(tx, common);
  Operation op = start(common);
  op.record.type = Ledger::T_DOMAIN_ASSIGN;
  op.record.data = utl::binaryPack(tx);
  op.kind = Kind::DomainAssign;
  return op;
}

pp::Roe<Operation> minerProducerKey(const Common& common, const std::string& producerKey, uint64_t fee) {
  if (auto ok = checkCommon(common, true); !ok) {
    return ok.error();
  }
  if (AccountIds::isSystemAccount(*common.signers.account)) {
    return pp::Error("System accounts cannot be miners");
  }
  if (!producerKey.empty() && producerKey.size() != utl::kMlDsaPublicKeyBytes) {
    return pp::Error("A producer key is an ML-DSA-65 public key");
  }
  Ledger::TxMinerProducerKey tx;
  tx.walletId = *common.signers.account;
  tx.producerKey = producerKey;
  tx.fee = fee;
  stamp(tx, common);
  Operation op = start(common);
  op.record.type = Ledger::T_MINER_PRODUCER_KEY;
  op.record.data = utl::binaryPack(tx);
  op.kind = Kind::MinerProducerKey;
  return op;
}

pp::Roe<Operation> configUpdate(const Common& common, const GenesisAccountMeta& next,
                                const std::optional<BlockChainConfig>& before) {
  if (auto ok = checkCommon(common, true); !ok) {
    return ok.error();
  }
  if (*common.signers.account != AccountIds::ID_GENESIS) {
    return pp::Error("A config update is signed by the genesis account");
  }
  if (next.config.networkId != common.networkId) {
    return pp::Error("The config names network '" + next.config.networkId + "', not '" + common.networkId +
                     "': a config update keeps the network id");
  }
  Ledger::TxConfig tx;
  tx.meta = next.ltsToString();
  tx.fee = 0;
  stamp(tx, common);
  Operation op = start(common);
  op.record.type = Ledger::T_CONFIG;
  op.record.data = utl::binaryPack(tx);
  op.kind = Kind::ConfigUpdate;
  if (before) {
    op.configBefore = utl::binaryPack(*before);
  }
  return op;
}

pp::Roe<Operation> programCreate(const Common& common, const ProgramAccountSpec& spec, uint64_t fee) {
  if (auto ok = checkCommon(common, true); !ok) {
    return ok.error();
  }
  if (!AccountIds::isBuiltInProgram(spec.program)) {
    return pp::Error("Program " + std::to_string(spec.program) + " is not a built-in program's id");
  }
  if (!token_amounts::wellFormed(spec.amounts) || !token_amounts::wellFormed(spec.held)) {
    return pp::Error("Amounts by token are each above 0, at most " + std::to_string(token_amounts::kMaxEntries));
  }
  for (const auto& [tokenId, held] : spec.held) {
    if (held > token_amounts::of(spec.amounts, tokenId)) {
      return pp::Error("An account holds at most what it is funded with, token by token");
    }
  }
  Ledger::TxProgramCreate tx;
  tx.fromWalletId = *common.signers.account;
  tx.toWalletId = spec.id;
  tx.program = spec.program;
  tx.onEnd = spec.onEnd;
  tx.capacity = spec.capacity;
  tx.amounts = spec.amounts;
  tx.held = spec.held;
  tx.meta = spec.terms;
  tx.fee = fee;
  stamp(tx, common);
  Operation op = start(common);
  op.record.type = Ledger::T_PROGRAM_CREATE;
  op.record.data = utl::binaryPack(tx);
  op.kind = Kind::ProgramCreate;
  return op;
}

pp::Roe<Operation> programCall(const Common& common, uint64_t account, uint64_t program, uint16_t method,
                               const std::string& args, const TokenAmounts& amounts,
                               const std::vector<uint64_t>& newIds, uint64_t fee) {
  if (auto ok = checkCommon(common, true); !ok) {
    return ok.error();
  }
  if (!token_amounts::wellFormed(amounts)) {
    return pp::Error("Amounts by token are each above 0, at most " + std::to_string(token_amounts::kMaxEntries));
  }
  Ledger::TxProgramCall tx;
  tx.fromWalletId = *common.signers.account;
  tx.toWalletId = account;
  tx.method = method;
  tx.amounts = amounts;
  tx.newAccountIds = newIds;
  tx.meta = args;
  tx.fee = fee;
  stamp(tx, common);
  Operation op = start(common);
  op.record.type = Ledger::T_PROGRAM_CALL;
  op.record.data = utl::binaryPack(tx);
  op.kind = Kind::ProgramCall;
  op.program = program;
  return op;
}

pp::Roe<Operation> genesis(const std::vector<Ledger::Record>& records, const std::string& notes, int64_t createdAt) {
  if (records.empty() || records.front().type != Ledger::T_GENESIS) {
    return pp::Error("A genesis starts with the genesis record");
  }
  auto tx = utl::binaryUnpack<Ledger::TxGenesis>(records.front().data);
  GenesisAccountMeta meta;
  if (!tx || !meta.ltsFromString(tx.value().meta)) {
    return pp::Error("The genesis record does not decode");
  }
  Operation op;
  op.networkId = meta.config.networkId;
  op.signers.account = AccountIds::ID_GENESIS;
  op.signers.publicKeys = meta.genesis.wallet.publicKeys;
  op.signers.minSignatures = meta.genesis.wallet.minSignatures;
  op.record.type = records.front().type;
  op.record.data = records.front().data;
  op.kind = Kind::Genesis;
  for (size_t i = 1; i < records.size(); ++i) {
    const auto& extra = records[i];
    if (extra.type != Ledger::T_NEW_USER || !extra.decode() || signerAccountOf(extra) != AccountIds::ID_GENESIS) {
      return pp::Error("Record " + std::to_string(i) + " of the genesis is not an account the genesis account creates");
    }
    Ledger::Record unsigned_;
    unsigned_.type = extra.type;
    unsigned_.data = extra.data;
    op.moreRecords.push_back(std::move(unsigned_));
  }
  op.notes = notes;
  op.createdAt = createdAt;
  if (op.networkId.empty() || op.signers.publicKeys.empty() || op.signers.minSignatures == 0 ||
      op.signers.minSignatures > op.signers.publicKeys.size()) {
    return pp::Error("The genesis record names no network, or no admin keys to sign it");
  }
  return op;
}

namespace {

pp::Roe<void> checkKeySet(const std::vector<std::string>& keys, uint32_t minSignatures, const std::string& what) {
  if (keys.empty() || minSignatures == 0 || minSignatures > keys.size() || minSignatures > 255) {
    return pp::Error(what + ": at least one key, and between 1 and that many to sign");
  }
  for (const auto& key : keys) {
    if (key.size() != utl::kMlDsaPublicKeyBytes || std::count(keys.begin(), keys.end(), key) > 1) {
      return pp::Error(what + ": distinct ML-DSA-65 public keys");
    }
  }
  return {};
}

/**
 * An update of `next` (the account as it will be) paying `fee`: the update carries the balances as
 * they will be, the fee out of the native token.
 */
pp::Roe<Operation> updateOf(const Common& common, UserAccount next, uint64_t fee) {
  if (next.wallet.recovery.pending) {
    return pp::Error("The account is frozen: its recovery set announced new keys (only the set can withdraw it)");
  }
  int64_t& native = next.wallet.mBalances[AccountIds::ID_GENESIS];
  if (fee > static_cast<uint64_t>(std::max<int64_t>(native, 0))) {
    return pp::Error("The account cannot pay the fee (" + groupDigits(fee) + ")");
  }
  native -= static_cast<int64_t>(fee);
  Ledger::TxUserUpdate tx;
  tx.walletId = *common.signers.account;
  tx.fee = fee;
  tx.meta = next.ltsToString();
  stamp(tx, common);
  Operation op = start(common);
  op.record.type = Ledger::T_USER_UPDATE;
  op.record.data = utl::binaryPack(tx);
  op.kind = Kind::AccountUpdate;
  return op;
}

/** The recovery set's `action` on `account`, the account paying `fee`. */
pp::Roe<Operation> recoveryActionOf(const Common& common, uint64_t account, const AccountRecoveryAction& action,
                                    uint64_t fee) {
  if (auto ok = checkCommon(common, true); !ok) {
    return ok.error();
  }
  if (common.signers.account != account) {
    return pp::Error("The signers name the account (their keys are its recovery set's)");
  }
  Ledger::TxAccountRecovery tx;
  tx.walletId = account;
  tx.fee = fee;
  tx.meta = action.ltsToString();
  stamp(tx, common);
  Operation op = start(common);
  op.record.type = Ledger::T_ACCOUNT_RECOVERY;
  op.record.data = utl::binaryPack(tx);
  op.kind = Kind::AccountRecovery;
  return op;
}

} // namespace

pp::Roe<Operation> setRecovery(const Common& common, const UserAccount& current, const std::vector<std::string>& keys,
                               uint32_t minSignatures, uint64_t delaySeconds, uint64_t fee) {
  if (auto ok = checkCommon(common, true); !ok) {
    return ok.error();
  }
  if (current.wallet.recovery.hasSet()) {
    return pp::Error("The account has a recovery set: only that set changes it now");
  }
  if (auto ok = checkKeySet(keys, minSignatures, "The recovery set"); !ok) {
    return ok.error();
  }
  if (delaySeconds == 0) {
    return pp::Error("The recovery's delay: at least half an epoch");
  }
  UserAccount next = current;
  next.wallet.recovery.publicKeys = keys;
  next.wallet.recovery.minSignatures = static_cast<uint8_t>(minSignatures);
  next.wallet.recovery.delaySeconds = delaySeconds;
  return updateOf(common, std::move(next), fee);
}

pp::Roe<Operation> announceRecovery(const Common& common, uint64_t account, const std::vector<std::string>& keys,
                                    uint32_t minSignatures, uint64_t fee) {
  if (auto ok = checkKeySet(keys, minSignatures, "The new keys"); !ok) {
    return ok.error();
  }
  AccountRecoveryAction action;
  action.kind = AccountRecoveryAction::ANNOUNCE;
  action.publicKeys = keys;
  action.minSignatures = static_cast<uint8_t>(minSignatures);
  return recoveryActionOf(common, account, action, fee);
}

pp::Roe<Operation> withdrawRecovery(const Common& common, uint64_t account, uint64_t fee) {
  AccountRecoveryAction action;
  action.kind = AccountRecoveryAction::WITHDRAW;
  return recoveryActionOf(common, account, action, fee);
}

pp::Roe<Operation> changeRecovery(const Common& common, uint64_t account, const std::vector<std::string>& keys,
                                  uint32_t minSignatures, uint64_t delaySeconds, uint64_t fee) {
  AccountRecoveryAction action;
  action.kind = AccountRecoveryAction::CHANGE;
  if (!keys.empty()) {
    if (auto ok = checkKeySet(keys, minSignatures, "The recovery set"); !ok) {
      return ok.error();
    }
    if (delaySeconds == 0) {
      return pp::Error("The recovery's delay: at least half an epoch");
    }
    action.publicKeys = keys;
    action.minSignatures = static_cast<uint8_t>(minSignatures);
    action.delaySeconds = delaySeconds;
  }
  return recoveryActionOf(common, account, action, fee);
}

pp::Roe<Operation> replaceKeys(const Common& common, const UserAccount& current, const std::vector<std::string>& keys,
                               uint32_t minSignatures, uint64_t fee) {
  if (auto ok = checkCommon(common, true); !ok) {
    return ok.error();
  }
  if (auto ok = checkKeySet(keys, minSignatures, "The new keys"); !ok) {
    return ok.error();
  }
  UserAccount next = current;
  next.wallet.publicKeys = keys;
  next.wallet.minSignatures = static_cast<uint8_t>(minSignatures);
  return updateOf(common, std::move(next), fee);
}

pp::Roe<Operation> wrap(const Common& common, const Ledger::Record& record) {
  if (auto ok = checkCommon(common, false); !ok) {
    return ok.error();
  }
  if (!record.decode()) {
    return pp::Error("The record does not decode as a type " + std::to_string(record.type) + " transaction");
  }
  if (auto ok = checkSignerAccount(record, common.signers.account); !ok) {
    return pp::Error("Wrong signers: " + ok.error().message);
  }
  Operation op = start(common);
  op.record.type = record.type;
  op.record.data = record.data;
  op.kind = kindOf(op.record);
  return op;
}

} // namespace pp::ledger::operation
