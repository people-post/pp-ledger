#include "ledger/chain/ClientVerify.h"
#include "ledger/chain/Domains.h"

#include "ledger/chain/AccountBuffer.h"
#include "ledger/chain/AccountStateTree.h"
#include "chain/BlockValidation.h"
#include "ledger/chain/ErrorCodes.h"
#include "ledger/common/BinaryPack.hpp"

namespace pp::ledger::verify {

namespace {

chain_tx::TxError refused(const std::string& message) {
  return chain_tx::TxError(chain_err::E_TX_VALIDATION, message);
}

} // namespace

chain_tx::Roe<void> checkGenesis(const Ledger::ChainNode& genesis, const std::string& genesisHash) {
  if (genesis.block.index != 0) {
    return refused("Not block 0");
  }
  if (chain_block::calculateBlockHash(genesis.block) != genesis.hash || genesis.hash != genesisHash) {
    return refused("Block 0 is not the one the pinned genesis hash names");
  }
  return {};
}

chain_tx::Roe<AuthorityTrail> authorityAt(const Ledger::ChainNode& genesis, const std::string& genesisHash,
                                          const Client::AuthorityProof& proof, uint64_t upToBlockId,
                                          uint64_t upToEpoch) {
  if (auto ok = checkGenesis(genesis, genesisHash); !ok) {
    return ok.error();
  }
  return AuthorityTrail::replayProof(genesis.block, proof, upToBlockId, upToEpoch);
}

namespace {

/**
 * `blocks`' headers are the chain the tip signs: each hashes to its hash, links to the one below, the first is the
 * tip's. Bodies unchecked: for what reads headers only (finalUnderTip), never for what reads records.
 */
chain_tx::Roe<void> checkHeadersDownFrom(uint64_t height, const std::string& hash, const std::string& whose,
                                         const std::vector<Ledger::ChainNode>& blocks) {
  if (blocks.empty()) {
    return refused("No blocks to check");
  }
  if (blocks.front().block.index != height || blocks.front().hash != hash) {
    return refused("The first block is not " + whose);
  }
  for (size_t i = 0; i < blocks.size(); ++i) {
    const auto& node = blocks[i];
    if (chain_block::calculateBlockHash(node.block) != node.hash) {
      return refused("Block " + std::to_string(node.block.index) + " does not hash to its hash");
    }
    if (i + 1 < blocks.size()) {
      const auto& below = blocks[i + 1];
      if (below.block.index + 1 != node.block.index || node.block.previousHash != below.hash) {
        return refused("Block " + std::to_string(below.block.index) + " is not the one below block " +
                       std::to_string(node.block.index));
      }
    }
  }
  return {};
}

chain_tx::Roe<void> checkHeadersUnderTip(const Client::SignedTip& tip, const std::vector<Ledger::ChainNode>& blocks) {
  return checkHeadersDownFrom(tip.height, tip.blockHash, "the signed tip's", blocks);
}

/** The start of `slot`, Unix seconds: slot timing is fixed at genesis. */
int64_t slotStart(const BlockChainConfig& config, uint64_t slot) {
  return config.genesisTime + static_cast<int64_t>(slot * config.slotDuration);
}

/** `block`'s records are the ones its header commits. */
chain_tx::Roe<void> checkRecords(const Ledger::ChainNode& node) {
  if (chain_block::calculateTxRoot(node.block.records) != node.block.txRoot) {
    return refused("Block " + std::to_string(node.block.index) +
                   "'s records are not the ones its header commits (txRoot): one left out, added or changed");
  }
  return {};
}

/**
 * The transfer `listed` names in `block` (records checked already): a transfer to `accountId` at its index with every
 * listed field; its `finalAt` too when listed (0 in a version-1 listing).
 */
chain_tx::Roe<Client::TransferTo> listedIn(const Ledger::ChainNode& block, const Client::TransferTo& listed,
                                           uint64_t accountId) {
  if (block.block.index != listed.height) {
    return refused("The last block is " + std::to_string(block.block.index) + ", not the transfer's block " +
                   std::to_string(listed.height));
  }
  for (auto& t : transfersTo(block, accountId)) {
    if (t.index != listed.index) {
      continue;
    }
    if (t.type != listed.type || t.tokenId != listed.tokenId || t.fromAccountId != listed.fromAccountId ||
        t.amount != listed.amount || t.fee != listed.fee || t.meta != listed.meta ||
        (listed.finalAt != 0 && t.finalAt != listed.finalAt)) {
      return refused("Block " + std::to_string(listed.height) + "'s record " + std::to_string(listed.index) +
                     " is not the transfer listed");
    }
    return std::move(t);
  }
  return refused("Block " + std::to_string(listed.height) + " has no transfer to account " + std::to_string(accountId) +
                 " at record " + std::to_string(listed.index));
}

/** The transfer `listed` names in `block` (records checked already): a transfer from `accountId` at its index with
 * every listed field and its `finalAt`. */
chain_tx::Roe<Client::TransferFrom> listedFromIn(const Ledger::ChainNode& block, const Client::TransferFrom& listed,
                                                 uint64_t accountId) {
  if (block.block.index != listed.height) {
    return refused("The last block is " + std::to_string(block.block.index) + ", not the transfer's block " +
                   std::to_string(listed.height));
  }
  for (auto& t : transfersFrom(block, accountId)) {
    if (t.index != listed.index) {
      continue;
    }
    if (t.type != listed.type || t.tokenId != listed.tokenId || t.toAccountId != listed.toAccountId ||
        t.amount != listed.amount || t.fee != listed.fee || t.meta != listed.meta || t.finalAt != listed.finalAt) {
      return refused("Block " + std::to_string(listed.height) + "'s record " + std::to_string(listed.index) +
                     " is not the transfer listed");
    }
    return std::move(t);
  }
  return refused("Block " + std::to_string(listed.height) + " has no transfer from account " +
                 std::to_string(accountId) + " at record " + std::to_string(listed.index));
}

/**
 * A listed transfer's run from the tip: the tip checked by `trail`, `blocks` linked under it, the last one's records
 * the ones its header commits. Whether the last block is final under the tip.
 */
chain_tx::Roe<bool> runFromTip(const AuthorityTrail& trail, const Client::SignedTip& tip,
                               const std::vector<Ledger::ChainNode>& blocks) {
  if (auto signedTip = trail.verifyTip(tip); !signedTip) {
    return signedTip.error();
  }
  if (auto under = checkHeadersUnderTip(tip, blocks); !under) {
    return under.error();
  }
  if (auto records = checkRecords(blocks.back()); !records) {
    return records.error();
  }
  return blocks.back().block.finalAt <= slotStart(trail.config(), blocks.front().block.slot);
}

/**
 * A listed transfer's run from the final block `statement` names (FN010) down to block `height`, the last one's
 * records the ones its header commits: the transfer is final.
 */
chain_tx::Roe<void> runFromFinal(const AuthorityTrail& trail, const Client::SignedTip& tip,
                                 const Client::SignedFinal& statement, const std::vector<Ledger::ChainNode>& blocks,
                                 uint64_t height) {
  auto named = finalOfTip(trail, tip, statement);
  if (!named) {
    return named.error();
  }
  if (!named.value()) {
    return refused("The final block's statement names no final block yet: nothing is final under this tip");
  }
  if (named.value()->height < height) {
    return refused("Block " + std::to_string(height) + " is above the final block the statement names (" +
                   std::to_string(named.value()->height) + "): not final under this tip");
  }
  if (auto down = checkHeadersDownFrom(named.value()->height, named.value()->hash,
                                       "the final block the statement names", blocks);
      !down) {
    return down.error();
  }
  if (blocks.front().block.slot != named.value()->slot) {
    return refused("The final block's slot is not the one the statement names");
  }
  return checkRecords(blocks.back());
}

} // namespace

chain_tx::Roe<void> checkBlocksUnderTip(const Client::SignedTip& tip, const std::vector<Ledger::ChainNode>& blocks) {
  if (auto headers = checkHeadersUnderTip(tip, blocks); !headers) {
    return headers;
  }
  for (const auto& node : blocks) {
    if (auto records = checkRecords(node); !records) {
      return records;
    }
  }
  return {};
}

std::vector<Client::TransferTo> transfersTo(const Ledger::ChainNode& block, uint64_t accountId) {
  std::vector<Client::TransferTo> out;
  const auto& records = block.block.records;
  for (size_t i = 0; i < records.size(); ++i) {
    const auto& record = records[i];
    Client::TransferTo t;
    if (record.type == Ledger::T_DEFAULT) {
      auto tx = utl::binaryUnpack<Ledger::TxDefault>(record.data);
      if (!tx || tx.value().toWalletId != accountId) {
        continue;
      }
      t.tokenId = tx.value().tokenId;
      t.fromAccountId = tx.value().fromWalletId;
      t.amount = tx.value().amount;
      t.fee = tx.value().fee;
      t.meta = tx.value().meta;
    } else if (record.type == Ledger::T_NEW_USER) {
      auto tx = utl::binaryUnpack<Ledger::TxNewUser>(record.data);
      if (!tx || tx.value().toWalletId != accountId) {
        continue;
      }
      t.fromAccountId = tx.value().fromWalletId;
      t.amount = tx.value().amount;
      t.fee = tx.value().fee;
      t.meta = tx.value().meta;
    } else {
      continue;
    }
    t.height = block.block.index;
    t.index = i;
    t.type = record.type;
    t.finalAt = block.block.finalAt;
    out.push_back(std::move(t));
  }
  return out;
}

std::vector<Client::TransferFrom> transfersFrom(const Ledger::ChainNode& block, uint64_t accountId) {
  std::vector<Client::TransferFrom> out;
  const auto& records = block.block.records;
  for (size_t i = 0; i < records.size(); ++i) {
    const auto& record = records[i];
    Client::TransferFrom t;
    if (record.type == Ledger::T_DEFAULT) {
      auto tx = utl::binaryUnpack<Ledger::TxDefault>(record.data);
      // A transfer to the account itself (the chain refuses one) is listed among the transfers to it only: a record
      // is in one list at most, so a page's rows are never more bytes than its blocks.
      if (!tx || tx.value().fromWalletId != accountId || tx.value().toWalletId == accountId) {
        continue;
      }
      t.tokenId = tx.value().tokenId;
      t.toAccountId = tx.value().toWalletId;
      t.amount = tx.value().amount;
      t.fee = tx.value().fee;
      t.meta = tx.value().meta;
    } else if (record.type == Ledger::T_NEW_USER) {
      auto tx = utl::binaryUnpack<Ledger::TxNewUser>(record.data);
      if (!tx || tx.value().fromWalletId != accountId) {
        continue;
      }
      t.toAccountId = tx.value().toWalletId;
      t.amount = tx.value().amount;
      t.fee = tx.value().fee;
      t.meta = tx.value().meta;
    } else {
      continue;
    }
    t.height = block.block.index;
    t.index = i;
    t.type = record.type;
    t.finalAt = block.block.finalAt;
    out.push_back(std::move(t));
  }
  return out;
}

chain_tx::Roe<std::optional<FinalBlock>> finalUnderTip(const AuthorityTrail& trail, const Client::SignedTip& tip,
                                                       const std::vector<Ledger::ChainNode>& blocks) {
  if (auto signedTip = trail.verifyTip(tip); !signedTip) {
    return signedTip.error();
  }
  // Headers only: this reads `finalAt` and no record, so a caller may hand headers with their records cleared.
  if (auto under = checkHeadersUnderTip(tip, blocks); !under) {
    return under.error();
  }
  const int64_t tipTime = slotStart(trail.config(), blocks.front().block.slot);
  for (const auto& node : blocks) {
    if (node.block.finalAt <= tipTime) {
      return std::optional<FinalBlock>(FinalBlock{node.block.index, node.block.slot, node.hash, node.block.finalAt});
    }
  }
  return std::optional<FinalBlock>();
}

chain_tx::Roe<std::optional<NamedFinal>> finalOfTip(const AuthorityTrail& trail, const Client::SignedTip& tip,
                                                    const Client::SignedFinal& statement) {
  if (auto signedTip = trail.verifyTip(tip); !signedTip) {
    return signedTip.error();
  }
  if (!statement.names(tip)) {
    return refused("The final block's statement names another tip than the one checked");
  }
  if (!statement.verify(trail.beacon().publicKey)) {
    return chain_tx::TxError(chain_err::E_TX_SIGNATURE,
                             "The final block's statement is not signed by the beacon of "
                             "generation " +
                                 std::to_string(trail.beacon().generation));
  }
  if (!statement.hasFinal) {
    if (statement.finalHeight != 0 || !statement.finalHash.empty() || statement.finalSlot != 0) {
      return refused("The final block's statement names no block but carries one's fields");
    }
    return std::optional<NamedFinal>();
  }
  // The tip's own block is never final under it: its finalAt is its slot start plus the bound.
  constexpr size_t kBlockHashBytes = 32; // raw SHA-256, as a block's hash
  if (statement.finalHeight >= statement.tipHeight || statement.finalHash.size() != kBlockHashBytes) {
    return refused("The final block's statement names block " + std::to_string(statement.finalHeight) +
                   ", not one below its tip at block " + std::to_string(statement.tipHeight));
  }
  return std::optional<NamedFinal>(NamedFinal{statement.finalHeight, statement.finalSlot, statement.finalHash});
}

chain_tx::Roe<TipTime> tipTime(const AuthorityTrail& trail, const Client::SignedTip& tip,
                               const Ledger::ChainNode& tipBlock) {
  if (auto signedTip = trail.verifyTip(tip); !signedTip) {
    return signedTip.error();
  }
  if (auto block = checkHeadersUnderTip(tip, {tipBlock}); !block) {
    return block.error();
  }
  return TipTime{tipBlock.block.slot, slotStart(trail.config(), tipBlock.block.slot)};
}

chain_tx::Roe<CheckedTransfer> checkTransfer(const AuthorityTrail& trail, const Client::SignedTip& tip,
                                             const std::vector<Ledger::ChainNode>& blocks,
                                             const Client::TransferTo& listed, uint64_t accountId) {
  auto final = runFromTip(trail, tip, blocks);
  if (!final) {
    return final.error();
  }
  auto transfer = listedIn(blocks.back(), listed, accountId);
  if (!transfer) {
    return transfer.error();
  }
  return CheckedTransfer{std::move(transfer.value()), final.value()};
}

chain_tx::Roe<CheckedTransfer> checkTransfer(const AuthorityTrail& trail, const Client::SignedTip& tip,
                                             const Client::SignedFinal& statement,
                                             const std::vector<Ledger::ChainNode>& blocks,
                                             const Client::TransferTo& listed, uint64_t accountId) {
  if (auto run = runFromFinal(trail, tip, statement, blocks, listed.height); !run) {
    return run.error();
  }
  auto transfer = listedIn(blocks.back(), listed, accountId);
  if (!transfer) {
    return transfer.error();
  }
  return CheckedTransfer{std::move(transfer.value()), true};
}

chain_tx::Roe<CheckedTransferFrom> checkTransferFrom(const AuthorityTrail& trail, const Client::SignedTip& tip,
                                                     const std::vector<Ledger::ChainNode>& blocks,
                                                     const Client::TransferFrom& listed, uint64_t accountId) {
  auto final = runFromTip(trail, tip, blocks);
  if (!final) {
    return final.error();
  }
  auto transfer = listedFromIn(blocks.back(), listed, accountId);
  if (!transfer) {
    return transfer.error();
  }
  return CheckedTransferFrom{std::move(transfer.value()), final.value()};
}

chain_tx::Roe<CheckedTransferFrom> checkTransferFrom(const AuthorityTrail& trail, const Client::SignedTip& tip,
                                                     const Client::SignedFinal& statement,
                                                     const std::vector<Ledger::ChainNode>& blocks,
                                                     const Client::TransferFrom& listed, uint64_t accountId) {
  if (auto run = runFromFinal(trail, tip, statement, blocks, listed.height); !run) {
    return run.error();
  }
  auto transfer = listedFromIn(blocks.back(), listed, accountId);
  if (!transfer) {
    return transfer.error();
  }
  return CheckedTransferFrom{std::move(transfer.value()), true};
}

chain_tx::Roe<void> checkAttachment(const ProvenAccount& account, const std::string& attachment) {
  if (!account.wallet) {
    return refused("The proof shows no account " + std::to_string(account.accountId) + ": it has no attachment");
  }
  if (AccountBuffer::attachmentHashOf(attachment) != account.attachmentHash) {
    return refused("Account " + std::to_string(account.accountId) +
                   "'s attachment is not the one its proof commits (attachmentHash)");
  }
  return {};
}

namespace {

/** A proof's path: the siblings carried, the empty subtree's where the mask leaves them out. */
chain_tx::Roe<std::vector<std::string>> unpackPath(uint64_t mask, const std::vector<std::string>& carried) {
  std::vector<std::string> siblings(AccountStateTree::kDepth);
  size_t next = 0;
  for (int h = 0; h < AccountStateTree::kDepth; ++h) {
    if ((mask >> h) & 1ULL) {
      if (next >= carried.size()) {
        return refused("The proof's path is short");
      }
      siblings[static_cast<size_t>(h)] = carried[next++];
    } else {
      siblings[static_cast<size_t>(h)] = AccountStateTree::emptySubtree(h);
    }
  }
  if (next != carried.size()) {
    return refused("The proof's path is long");
  }
  return siblings;
}

} // namespace

chain_tx::Roe<ProvenAccount> checkAccountProof(const Ledger::Block& block, const Client::AccountProof& proof,
                                               uint64_t accountId) {
  if (proof.accountId != accountId) {
    return refused("The proof is of account " + std::to_string(proof.accountId) + ", not " + std::to_string(accountId));
  }
  if (proof.blockId != block.index || proof.stateRoot != block.stateRoot) {
    return refused("The proof is of another block");
  }
  if (proof.accountId >= AccountIds::ID_LIMIT) {
    return refused("Not an account id: the state tree's keys from 2^63 up are domains'");
  }
  auto siblings = unpackPath(proof.siblingMask, proof.siblings);
  if (!siblings) {
    return siblings.error();
  }
  std::string leaf = AccountStateTree::emptyLeaf();
  if (proof.present) {
    AccountBuffer::Account account;
    account.id = proof.accountId;
    account.wallet = proof.wallet;
    account.blockId = proof.lastWriteBlockId;
    account.attachmentHash = proof.attachmentHash;
    leaf = AccountBuffer::accountLeafHash(account);
  }
  if (AccountStateTree::rootFrom(proof.accountId, leaf, siblings.value()) != block.stateRoot) {
    return refused("The account is not in the block's state root as the proof says");
  }
  ProvenAccount out;
  out.accountId = proof.accountId;
  out.blockId = block.index;
  if (proof.present) {
    out.wallet = proof.wallet;
    out.lastWriteBlockId = proof.lastWriteBlockId;
    out.attachmentHash = proof.attachmentHash;
  }
  return out;
}

chain_tx::Roe<ProvenDomain> checkDomainProof(const Ledger::Block& block, const Client::DomainProof& proof,
                                             const std::string& domain) {
  if (proof.domain != domain) {
    return refused("The proof is of domain " + proof.domain + ", not " + domain);
  }
  if (proof.blockId != block.index || proof.stateRoot != block.stateRoot) {
    return refused("The proof is of another block");
  }
  if (!chain_domain::isWellFormed(proof.domain)) {
    return refused("Not a domain: " + proof.domain);
  }
  if (proof.present && proof.accountId >= AccountIds::ID_LIMIT) {
    return refused("Not an account id");
  }
  auto siblings = unpackPath(proof.siblingMask, proof.siblings);
  if (!siblings) {
    return siblings.error();
  }
  const std::string leaf =
      proof.present ? chain_domain::leafHash(proof.domain, proof.accountId) : AccountStateTree::emptyLeaf();
  if (AccountStateTree::rootFrom(chain_domain::treeKey(proof.domain), leaf, siblings.value()) != block.stateRoot) {
    return refused("The domain is not in the block's state root as the proof says");
  }
  ProvenDomain out;
  out.domain = proof.domain;
  out.blockId = block.index;
  if (proof.present) {
    out.accountId = proof.accountId;
  }
  return out;
}

} // namespace pp::ledger::verify
