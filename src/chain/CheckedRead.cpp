#include "ledger/chain/CheckedRead.h"

#include "ledger/chain/ErrorCodes.h"

#include <utility>
#include <vector>

namespace pp::ledger::verify {

namespace {

chain_tx::TxError refused(const std::string& message) {
  return chain_tx::TxError(chain_err::E_TX_VALIDATION, message);
}

/** A node that did not answer: not a check failed. */
chain_tx::TxError unanswered(const std::string& what, const std::string& message) {
  return chain_tx::TxError(chain_err::E_BLOCK_NOT_FOUND, what + ": " + message);
}

} // namespace

chain_tx::Roe<CheckedAccount> readAccount(Client& client, const std::string& genesisHash, uint64_t accountId,
                                          uint64_t mostBlocksBelowTip) {
  auto genesis = client.fetchBlock(0);
  if (!genesis) {
    return unanswered("Block 0", genesis.error().message);
  }
  auto state = client.fetchBeaconState();
  if (!state) {
    return unanswered("The node's status", state.error().message);
  }
  if (!state.value().signedTip) {
    return refused("The node shows no signed tip");
  }
  const Client::SignedTip tip = *state.value().signedTip;
  auto proof = client.fetchAccountProof(accountId);
  if (!proof) {
    return unanswered("Account " + std::to_string(accountId) + "'s proof", proof.error().message);
  }
  if (proof.value().blockId > tip.height) {
    return refused("The proof is above the signed tip: ask again");
  }
  if (tip.height - proof.value().blockId > mostBlocksBelowTip) {
    return refused("The proof is of block " + std::to_string(proof.value().blockId) + ", more than " +
                   std::to_string(mostBlocksBelowTip) + " below the signed tip: ask again");
  }
  // The tip's block down to the proof's: counted down from the tip's height, which is the node's word until the tip
  // is checked, so nothing here may wrap (blockId <= tip.height, held above).
  std::vector<Ledger::ChainNode> blocks;
  for (uint64_t id = tip.height;; --id) {
    auto block = client.fetchBlock(id);
    if (!block) {
      return unanswered("Block " + std::to_string(id), block.error().message);
    }
    blocks.push_back(std::move(block.value()));
    if (id == proof.value().blockId) {
      break;
    }
  }
  auto authority = client.fetchAuthorityProof(tip.height);
  if (!authority) {
    return unanswered("The authority proof", authority.error().message);
  }
  auto trail = authorityAt(genesis.value(), genesisHash, authority.value(), tip.height, blocks.front().block.epoch);
  if (!trail) {
    return trail.error();
  }
  auto at = tipTime(trail.value(), tip, blocks.front());
  if (!at) {
    return at.error();
  }
  if (auto under = checkBlocksUnderTip(tip, blocks); !under) {
    return under.error();
  }
  auto proven = checkAccountProof(blocks.back().block, proof.value(), accountId);
  if (!proven) {
    return proven.error();
  }
  std::string attachment;
  if (proven.value().wallet) {
    auto served = client.fetchUserAccount(accountId);
    if (!served) {
      return unanswered("Account " + std::to_string(accountId), served.error().message);
    }
    if (auto held = checkAttachment(proven.value(), served.value().meta); !held) {
      return refused(held.error().message + " (it may have changed since the proof: ask again)");
    }
    attachment = std::move(served.value().meta);
  }
  return CheckedAccount{std::move(trail.value()), tip, at.value(), std::move(proven.value()), std::move(attachment)};
}

} // namespace pp::ledger::verify
