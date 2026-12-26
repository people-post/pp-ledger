#ifndef PP_LEDGER_CHAIN_CHECKED_READ_H
#define PP_LEDGER_CHAIN_CHECKED_READ_H

// Reads from one node, checked back to the genesis hash the caller pinned (WIRE_SCHEMA § Account proofs): each fetches
// what it needs through `Client` and checks it with verify:: (ClientVerify.h). What stays the node's choice is which
// signed tip it shows.

#include "ledger/chain/AuthorityTrail.h"
#include "ledger/chain/ClientVerify.h"
#include "ledger/chain/TxError.h"
#include "ledger/client/Client.h"

#include <cstdint>
#include <string>

namespace pp::ledger::verify {

/** An account read and checked: the tip it was read under, when that tip is, and the account as its proof shows it. */
struct CheckedAccount {
  AuthorityTrail trail;
  Client::SignedTip tip;
  TipTime at;
  /** No wallet: the account does not exist (proven absent; an ended account's leaf is gone). */
  ProvenAccount account;
  /** Its attachment (`UserAccount.meta`), the one the proof commits; empty when there is no account. */
  std::string attachment;
};

/**
 * Account `accountId` from the node `client` asks, checked back to block 0 (`genesisHash`): block 0, the authority
 * trail to the signed tip, the tip, the blocks from it down to the proof's block, the account's proof in that block's
 * state root, and its attachment held to the proof's hash. A proof more than `mostBlocksBelowTip` below the tip, or
 * an attachment that changed between the two answers, is refused: ask again.
 *
 * What stays the node's choice: which signed tip it shows. Compare `at.time` with the caller's clock to bound how old
 * a state it takes.
 */
chain_tx::Roe<CheckedAccount> readAccount(Client& client, const std::string& genesisHash, uint64_t accountId,
                                          uint64_t mostBlocksBelowTip = 64);

} // namespace pp::ledger::verify

#endif // PP_LEDGER_CHAIN_CHECKED_READ_H
