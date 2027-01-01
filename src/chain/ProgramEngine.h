#ifndef PP_LEDGER_PROGRAM_ENGINE_H
#define PP_LEDGER_PROGRAM_ENGINE_H

#include "ledger/chain/AccountBuffer.h"
#include "ledger/program/Program.h"
#include "ledger/chain/TxError.h"
#include "ledger/chain/Types.h"
#include "ledger/ledger/Ledger.h"

#include <cstdint>
#include <functional>
#include <string_view>
#include <vector>

/**
 * Runs program transactions on an AccountBuffer (projects/programs DESIGN § 5–6): the host functions
 * behind `program::Host`, chained calls, and the effects a call leaves. Owns no state: a run changes
 * the buffer it is given, inside whatever overlay its caller opened — a failed run is undone by
 * rolling that back, never here.
 */
namespace pp::ledger::program {

/** Where a program transaction applies. */
struct Scope {
  const BlockChainConfig& config;
  const Registry& programs;
  /** The state it changes. */
  AccountBuffer& bank;
  /**
   * A draft's committed state: `bank` then holds only the accounts the draft touched, and the rest
   * are taken from here as they are needed. None when `bank` is the chain's own state.
   */
  const AccountBuffer* committed{nullptr};
  Now now;
  /**
   * The finalized slot for `now` (`Host::finalizedSlot`), read from the chain's headers when a
   * program asks. None where there is no chain: the host refuses.
   */
  std::function<chain_tx::Roe<uint64_t>()> finalizedSlot{};
  /** Whether `publicKey` signed the transaction (`Host::signerKey`). None: no key did. */
  std::function<bool(const std::string& publicKey)> signedBy{};
};

/** Account `id` is in `scope.bank`, taken from the committed state first if the draft lacks it. */
bool holdAccount(const Scope& scope, uint64_t id);

/**
 * A new program account, checked: a free user id, a program that is on, open and known to this node,
 * funding that covers `held`, an attachment within the network's size limit, and the program's own
 * say on its terms (`Program::checkCreate`). Its attachment as it starts, with no state.
 */
chain_tx::Roe<ProgramAccount> checkNewAccount(const Scope& scope, const NewAccount& account, uint64_t id,
                                              uint64_t creator, bool creatorIsSigner,
                                              std::function<Roe<AccountView>(uint64_t)> readAccount);

/**
 * Account `id` as a program reads it (`Host::readAccount`), from `scope.bank`; `current` is its
 * program state as the running transaction left it, when that differs from the bank's.
 */
Roe<AccountView> readAccountIn(const Scope& scope, uint64_t id, const ProgramAccount* current);

/** What making `account` costs: its first period's rent and the network's new-account fee. */
chain_tx::Roe<uint64_t> newAccountCharge(const BlockChainConfig& config, const ProgramAccount& account);

/** Adds the account to `scope.bank`, unfunded, written in block `scope.now.height`; its whole first record. */
chain_tx::Roe<std::string> addNewAccount(const Scope& scope, uint64_t id, const ProgramAccount& account);

/** A call as its transaction makes it. */
struct CallInput {
  uint64_t signer{0};
  uint64_t account{0};
  uint16_t method{0};
  std::string_view args;
  /** Native tokens the signer pays into the account first. */
  uint64_t amount{0};
  /** The ids the call's new accounts take, in order; any it does not use stay free (PG051). */
  const std::vector<uint64_t>& newAccountIds;
};

struct CallOutput {
  Ledger::ProgramEffects effects;
  /** What the call owes beside its size fee: its methods' costs and its new accounts' charges. */
  uint64_t charges{0};
};

/**
 * What a create or a call pays in (PG052): in the token of the instance, the one program `programId` reads from
 * `terms`, and in the native token for rent and a challenge's deposit; only in tokens the rules in force take
 * (`tokenTaken`). With `held` (a create): it holds only the instance's token, no more than it pays in.
 */
chain_tx::Roe<void> checkPayment(const Scope& scope, uint64_t programId, std::string_view terms,
                                 const TokenAmounts& amounts, const TokenAmounts* held);

/** Runs the call on `scope.bank`. On an error the buffer is left part-changed: the caller rolls back. */
chain_tx::Roe<CallOutput> runCall(const Scope& scope, const CallInput& call);

/**
 * A call's recorded effects applied to the accounts `bank` holds, as a node warming up from a
 * checkpoint applies them (PG007): an account the call created is added, one not held is skipped,
 * and an effect that does not fit a held account is an error (this node's state diverged).
 */
chain_tx::Roe<void> applyEffects(AccountBuffer& bank, const Ledger::ProgramEffects& effects, uint64_t blockId);

} // namespace pp::ledger::program

#endif
