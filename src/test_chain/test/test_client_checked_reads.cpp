// Reads a client checks itself, on the test chain: an account's attachment held to its proof (verify::checkAttachment),
// when a checked tip is (verify::tipTime), a listed transfer checked against the chain (verify::checkTransfer, and
// verify::checkTransferFrom for one from an account), and
// the whole account read from a pinned genesis hash (verify::readAccount).

#include "ledger/chain/CheckedRead.h"
#include "ledger/chain/ClientVerify.h"
#include "ledger/chain/ErrorCodes.h"
#include "ledger/test_chain/TestChain.h"

#include "ledger/client/Client.h"
#include "ledger/common/Utilities.h"
#include "ledger/operation/Operation.h"

#include <gtest/gtest.h>

#include <chrono>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace pp;
using namespace pp::ledger;

namespace {

namespace op = operation;

/**
 * The test chain's transport with answers rewritten, as a node may give them: its STATUS's signed tip at `tipHeight`
 * (the signature left as it was), every account proof of block `proofBlock`, and an authority proof asked up to
 * `tipHeight` answered up to the real tip, so a reader gets past it.
 */
class RewritingTransport : public ILedgerTransport {
public:
  RewritingTransport(std::unique_ptr<ILedgerTransport> inner, uint64_t tipHeight, uint64_t proofBlock)
      : inner_(std::move(inner)), tipHeight_(tipHeight), proofBlock_(proofBlock) {}

  Roe<std::string> roundTrip(const std::string& requestBody, std::chrono::milliseconds timeout) override {
    auto request = utl::binaryUnpack<Client::Request>(requestBody);
    if (request && request.value().type == Client::T_REQ_AUTHORITY_PROOF &&
        request.value().payload == utl::binaryPack(tipHeight_)) {
      Client::Request real = request.value();
      real.payload = utl::binaryPack(realTip_);
      return inner_->roundTrip(utl::binaryPack(real), timeout);
    }
    auto reply = inner_->roundTrip(requestBody, timeout);
    if (!reply || !request) {
      return reply;
    }
    auto response = utl::binaryUnpack<Client::Response>(reply.value());
    if (!response || response.value().errorCode != 0) {
      return reply;
    }
    if (request.value().type == Client::T_REQ_STATUS) {
      auto meta = utl::binaryUnpack<Meta>(response.value().payload);
      Client::BeaconState state;
      if (meta && state.ltsFromMeta(meta.value()) && state.signedTip) {
        realTip_ = state.signedTip->height;
        state.signedTip->height = tipHeight_;
        response.value().payload = utl::binaryPack(state.ltsToMeta());
      }
    } else if (request.value().type == Client::T_REQ_ACCOUNT_PROOF) {
      auto proof = utl::binaryUnpack<Client::AccountProof>(response.value().payload);
      if (proof) {
        proof.value().blockId = proofBlock_;
        response.value().payload = utl::binaryPack(proof.value());
      }
    }
    return utl::binaryPack(response.value());
  }

private:
  std::unique_ptr<ILedgerTransport> inner_;
  uint64_t tipHeight_;
  uint64_t proofBlock_;
  uint64_t realTip_{0};
};

/** A checked tip: the trail to it, the tip, and the blocks from it down to block 0. */
struct Read {
  AuthorityTrail trail;
  Client::SignedTip tip;
  std::vector<Ledger::ChainNode> blocks;
  std::optional<Client::SignedFinal> signedFinal;

  /** The blocks from the tip's down to `height`. */
  std::vector<Ledger::ChainNode> downTo(uint64_t height) const {
    return {blocks.begin(), blocks.begin() + static_cast<std::ptrdiff_t>(tip.height - height + 1)};
  }
  /** The blocks from `top` down to `height`. */
  std::vector<Ledger::ChainNode> from(uint64_t top, uint64_t height) const {
    return {blocks.begin() + static_cast<std::ptrdiff_t>(tip.height - top),
            blocks.begin() + static_cast<std::ptrdiff_t>(tip.height - height + 1)};
  }
};

class ClientCheckedReadsTest : public ::testing::Test {
protected:
  std::unique_ptr<TestChain> chain;
  Client client;
  Ledger::ChainNode genesis;

  void SetUp() override {
    TestChain::Options options;
    options.programsOn = false;
    auto made = TestChain::create(options);
    ASSERT_TRUE(made) << made.error().message;
    chain = std::move(made.value());
    client.setTransport(chain->transport());
    auto block0 = client.fetchBlock(0);
    ASSERT_TRUE(block0) << block0.error().message;
    genesis = block0.value();
  }

  std::optional<Read> read() {
    auto state = client.fetchBeaconState();
    EXPECT_TRUE(state && state.value().signedTip) << "a signed tip";
    if (!state || !state.value().signedTip) {
      return std::nullopt;
    }
    const Client::SignedTip tip = *state.value().signedTip;
    std::vector<Ledger::ChainNode> blocks;
    for (uint64_t id = tip.height + 1; id-- > 0;) {
      auto block = client.fetchBlock(id);
      EXPECT_TRUE(block) << (block ? "" : block.error().message);
      if (!block) {
        return std::nullopt;
      }
      blocks.push_back(std::move(block.value()));
    }
    auto proof = client.fetchAuthorityProof(tip.height);
    EXPECT_TRUE(proof) << (proof ? "" : proof.error().message);
    if (!proof) {
      return std::nullopt;
    }
    auto trail =
        verify::authorityAt(genesis, chain->genesisHash(), proof.value(), tip.height, blocks.front().block.epoch);
    EXPECT_TRUE(trail) << (trail ? "" : trail.error().message);
    if (!trail) {
      return std::nullopt;
    }
    return Read{std::move(trail.value()), tip, std::move(blocks), state.value().signedFinal};
  }

  /** A transfer of `amount` from the chain's first account to its second, sealed into the next block. */
  Ledger::ChainNode transferSealed(uint64_t amount) {
    const auto& from = chain->accounts().at(0);
    op::Common common;
    common.networkId = chain->networkId();
    common.genesisHash = chain->genesisHash();
    common.signers.account = from.id;
    common.signers.publicKeys = {from.publicKey};
    common.window = op::windowFrom(chain->now(), 600);
    common.createdAt = chain->now();
    auto built = op::transfer(common, chain->accounts().at(1).id, amount, 10'000);
    EXPECT_TRUE(built && op::sign(built.value(), from.privateKey));
    auto record = op::signedRecord(built.value());
    EXPECT_TRUE(record);
    EXPECT_TRUE(client.submitTransaction(record.value(), std::chrono::seconds(5)));
    auto block = chain->step();
    EXPECT_TRUE(block) << (block ? "" : block.error().message);
    return block ? block.value() : Ledger::ChainNode{};
  }

  /** What a node lists for the second account from `height` on, through the tip (TX_TO_ACCOUNT, version 2). */
  std::vector<Client::TransferTo> listed(uint64_t height) {
    Client::TransfersToRequest request;
    request.accountId = chain->accounts().at(1).id;
    request.fromHeight = height;
    request.throughTip = true;
    auto reply = client.fetchTransfersTo(request);
    EXPECT_TRUE(reply) << (reply ? "" : reply.error().message);
    return reply ? reply.value().transfers : std::vector<Client::TransferTo>{};
  }
};

} // namespace

TEST_F(ClientCheckedReadsTest, AnAttachmentCountsOnlyWhenItIsTheOneTheProofCommits) {
  transferSealed(500);
  auto r = read();
  ASSERT_TRUE(r);
  const uint64_t id = chain->accounts().at(0).id;
  auto proof = client.fetchAccountProof(id);
  ASSERT_TRUE(proof) << proof.error().message;
  auto proven = verify::checkAccountProof(r->blocks.at(r->tip.height - proof.value().blockId).block, proof.value(), id);
  ASSERT_TRUE(proven) << proven.error().message;
  auto served = client.fetchUserAccount(id);
  ASSERT_TRUE(served) << served.error().message;

  EXPECT_TRUE(verify::checkAttachment(proven.value(), served.value().meta)) << "the node's attachment, as committed";
  EXPECT_FALSE(verify::checkAttachment(proven.value(), served.value().meta + "x")) << "one byte added";

  verify::ProvenAccount absent;
  absent.accountId = id;
  EXPECT_FALSE(verify::checkAttachment(absent, "")) << "no account, no attachment to hold";
}

TEST_F(ClientCheckedReadsTest, ATipsTimeIsItsBlocksSlotStartAndOnlyForTheBlockItSigns) {
  transferSealed(500);
  auto r = read();
  ASSERT_TRUE(r);
  auto at = verify::tipTime(r->trail, r->tip, r->blocks.front());
  ASSERT_TRUE(at) << at.error().message;
  const auto& config = r->trail.config();
  EXPECT_EQ(at.value().slot, r->blocks.front().block.slot);
  EXPECT_EQ(at.value().time,
            config.genesisTime + static_cast<int64_t>(r->blocks.front().block.slot * config.slotDuration));
  EXPECT_LE(at.value().time, chain->now()) << "never ahead of the chain's clock";

  EXPECT_FALSE(verify::tipTime(r->trail, r->tip, r->blocks.at(1))) << "a block below the tip's";
  Ledger::ChainNode moved = r->blocks.front();
  moved.block.slot += 1;
  EXPECT_FALSE(verify::tipTime(r->trail, r->tip, moved)) << "a slot changed: its hash no longer holds";
  Client::SignedTip forged = r->tip;
  forged.blockHash[0] = static_cast<char>(forged.blockHash[0] ^ 1);
  EXPECT_FALSE(verify::tipTime(r->trail, forged, r->blocks.front())) << "a tip the beacon did not sign";
}

TEST_F(ClientCheckedReadsTest, AListedTransferIsCheckedAgainstTheChainAndFinalOnlyOnceATipShowsIt) {
  const Ledger::ChainNode block = transferSealed(500);
  auto rows = listed(block.block.index);
  ASSERT_EQ(rows.size(), 1u);
  const Client::TransferTo row = rows.front();
  const uint64_t to = chain->accounts().at(1).id;

  auto r = read();
  ASSERT_TRUE(r);
  auto checked = verify::checkTransfer(r->trail, r->tip, r->downTo(row.height), row, to);
  ASSERT_TRUE(checked) << checked.error().message;
  EXPECT_EQ(checked.value().transfer.amount, 500u);
  EXPECT_EQ(checked.value().transfer.fromAccountId, chain->accounts().at(0).id);
  EXPECT_FALSE(checked.value().final) << "in a block, not final under this tip";

  // What a node could list that the chain does not show.
  Client::TransferTo more = row;
  more.amount = 5'000;
  EXPECT_FALSE(verify::checkTransfer(r->trail, r->tip, r->downTo(row.height), more, to)) << "another amount";
  Client::TransferTo elsewhere = row;
  elsewhere.index += 1;
  EXPECT_FALSE(verify::checkTransfer(r->trail, r->tip, r->downTo(row.height), elsewhere, to)) << "another record";
  EXPECT_FALSE(verify::checkTransfer(r->trail, r->tip, r->downTo(row.height), row, chain->accounts().at(0).id))
      << "to another account";
  Client::TransferTo earlier = row;
  earlier.finalAt -= 1;
  EXPECT_FALSE(verify::checkTransfer(r->trail, r->tip, r->downTo(row.height), earlier, to)) << "another finalAt";
  auto emptied = r->downTo(row.height);
  emptied.back().block.records.clear();
  EXPECT_FALSE(verify::checkTransfer(r->trail, r->tip, emptied, row, to)) << "its block's records not the committed";
  auto above = r->downTo(row.height);
  above.pop_back();
  if (!above.empty()) {
    EXPECT_FALSE(verify::checkTransfer(r->trail, r->tip, above, row, to)) << "the run stops above its block";
  }

  // A slot past its finalAt, a block sealed: final under that tip.
  ASSERT_TRUE(chain->finalize());
  ASSERT_TRUE(chain->advance(7));
  transferSealed(600);
  auto later = read();
  ASSERT_TRUE(later);
  auto now = verify::checkTransfer(later->trail, later->tip, later->downTo(row.height), row, to);
  ASSERT_TRUE(now) << now.error().message;
  EXPECT_TRUE(now.value().final);
}

TEST_F(ClientCheckedReadsTest, WithTheBeaconsStatementATransferAtOrBelowTheNamedBlockIsFinal) {
  const Ledger::ChainNode block = transferSealed(500);
  const Client::TransferTo row = listed(block.block.index).at(0);
  const uint64_t to = chain->accounts().at(1).id;

  auto first = read();
  ASSERT_TRUE(first && first->signedFinal);
  EXPECT_FALSE(verify::checkTransfer(first->trail, first->tip, *first->signedFinal, first->blocks, row, to))
      << "not final under this tip: the statement names no block at or above it";

  ASSERT_TRUE(chain->finalize());
  ASSERT_TRUE(chain->advance(7));
  transferSealed(600);
  auto r = read();
  ASSERT_TRUE(r && r->signedFinal);
  auto named = verify::finalOfTip(r->trail, r->tip, *r->signedFinal);
  ASSERT_TRUE(named && named.value()) << "a final block named";
  ASSERT_GE(named.value()->height, row.height);
  const auto run = r->from(named.value()->height, row.height);
  auto checked = verify::checkTransfer(r->trail, r->tip, *r->signedFinal, run, row, to);
  ASSERT_TRUE(checked) << checked.error().message;
  EXPECT_TRUE(checked.value().final);
  EXPECT_EQ(checked.value().transfer.amount, 500u);

  EXPECT_FALSE(verify::checkTransfer(r->trail, r->tip, *r->signedFinal, r->downTo(row.height), row, to))
      << "the run must start at the named block, not the tip";
  Client::TransferTo more = row;
  more.amount = 5'000;
  EXPECT_FALSE(verify::checkTransfer(r->trail, r->tip, *r->signedFinal, run, more, to)) << "another amount";
  Client::SignedFinal forged = *r->signedFinal;
  forged.finalSlot += 1;
  auto notSigned = verify::checkTransfer(r->trail, r->tip, forged, run, row, to);
  ASSERT_FALSE(notSigned) << "a statement the beacon did not sign";
  EXPECT_EQ(notSigned.error().code, chain_err::E_TX_SIGNATURE) << notSigned.error().message;

  // Signed by the beacon, but naming a slot its block does not have: the run is not the block it names.
  Client::SignedFinal wrongSlot = *r->signedFinal;
  wrongSlot.finalSlot += 1;
  const auto& key = chain->beaconKeys().back();
  auto resigned = utl::mlDsaSign(key.privateKey, wrongSlot.signingMessage());
  ASSERT_TRUE(resigned) << resigned.error().message;
  wrongSlot.signature = resigned.value();
  auto slotOff = verify::checkTransfer(r->trail, r->tip, wrongSlot, run, row, to);
  ASSERT_FALSE(slotOff) << "a final block's slot that is not its block's";
  EXPECT_NE(slotOff.error().message.find("slot"), std::string::npos) << slotOff.error().message;

  // A transfer in a block above the one named: not final under this tip, whatever run is given.
  const Ledger::ChainNode above = transferSealed(700);
  const Client::TransferTo aboveRow = listed(above.block.index).at(0);
  auto r2 = read();
  ASSERT_TRUE(r2 && r2->signedFinal);
  auto named2 = verify::finalOfTip(r2->trail, r2->tip, *r2->signedFinal);
  ASSERT_TRUE(named2 && named2.value());
  ASSERT_LT(named2.value()->height, aboveRow.height) << "the test needs the transfer above the named block";
  auto notYet = verify::checkTransfer(r2->trail, r2->tip, *r2->signedFinal, r2->downTo(aboveRow.height), aboveRow, to);
  ASSERT_FALSE(notYet);
  EXPECT_NE(notYet.error().message.find("above the final block"), std::string::npos) << notYet.error().message;
}

// AW005: the transfers from an account, listed beside those to it (version 3), checked as those to it are.
TEST_F(ClientCheckedReadsTest, ATransferFromAnAccountIsCheckedAsOneToItIs) {
  const Ledger::ChainNode block = transferSealed(500);
  const uint64_t payer = chain->accounts().at(0).id;
  const uint64_t payee = chain->accounts().at(1).id;
  Client::TransfersToRequest request;
  request.accountId = payer;
  request.fromHeight = block.block.index;
  request.throughTip = true;
  request.alsoFrom = true;
  auto reply = client.fetchTransfersTo(request);
  ASSERT_TRUE(reply) << reply.error().message;
  EXPECT_EQ(reply.value().version, 3u);
  EXPECT_TRUE(reply.value().transfers.empty()) << "nothing paid to the payer";
  ASSERT_EQ(reply.value().transfersFrom.size(), 1u);
  const Client::TransferFrom row = reply.value().transfersFrom.front();
  EXPECT_EQ(row.height, block.block.index);
  EXPECT_EQ(row.toAccountId, payee);
  EXPECT_EQ(row.amount, 500u);
  EXPECT_EQ(row.finalAt, block.block.finalAt);
  request.accountId = payee;
  auto other = client.fetchTransfersTo(request);
  ASSERT_TRUE(other) << other.error().message;
  EXPECT_EQ(other.value().transfers.size(), 1u) << "to the payee";
  EXPECT_TRUE(other.value().transfersFrom.empty()) << "the payee paid nothing";

  auto r = read();
  ASSERT_TRUE(r);
  auto checked = verify::checkTransferFrom(r->trail, r->tip, r->downTo(row.height), row, payer);
  ASSERT_TRUE(checked) << checked.error().message;
  EXPECT_EQ(checked.value().transfer.toAccountId, payee);
  EXPECT_FALSE(checked.value().final) << "in a block, not final under this tip";

  Client::TransferFrom more = row;
  more.amount = 5'000;
  EXPECT_FALSE(verify::checkTransferFrom(r->trail, r->tip, r->downTo(row.height), more, payer)) << "another amount";
  Client::TransferFrom elsewhere = row;
  elsewhere.toAccountId = payer;
  EXPECT_FALSE(verify::checkTransferFrom(r->trail, r->tip, r->downTo(row.height), elsewhere, payer))
      << "to another account";
  Client::TransferFrom later = row;
  later.finalAt += 1;
  EXPECT_FALSE(verify::checkTransferFrom(r->trail, r->tip, r->downTo(row.height), later, payer)) << "another finalAt";
  EXPECT_FALSE(verify::checkTransferFrom(r->trail, r->tip, r->downTo(row.height), row, payee))
      << "from another account";
  auto emptied = r->downTo(row.height);
  emptied.back().block.records.clear();
  EXPECT_FALSE(verify::checkTransferFrom(r->trail, r->tip, emptied, row, payer))
      << "its block's records not the committed";

  ASSERT_TRUE(chain->finalize());
  ASSERT_TRUE(chain->advance(7));
  transferSealed(600);
  auto r2 = read();
  ASSERT_TRUE(r2 && r2->signedFinal);
  auto now = verify::checkTransferFrom(r2->trail, r2->tip, r2->downTo(row.height), row, payer);
  ASSERT_TRUE(now) << now.error().message;
  EXPECT_TRUE(now.value().final);
  auto named = verify::finalOfTip(r2->trail, r2->tip, *r2->signedFinal);
  ASSERT_TRUE(named && named.value());
  ASSERT_GE(named.value()->height, row.height);
  auto stated = verify::checkTransferFrom(r2->trail, r2->tip, *r2->signedFinal,
                                          r2->from(named.value()->height, row.height), row, payer);
  ASSERT_TRUE(stated) << stated.error().message;
  EXPECT_TRUE(stated.value().final);
  EXPECT_FALSE(verify::checkTransferFrom(r2->trail, r2->tip, *r2->signedFinal, r2->downTo(row.height), row, payer))
      << "the run must start at the named block, not the tip";
}

TEST_F(ClientCheckedReadsTest, AnAccountIsReadFromThePinnedGenesisHashAndNothingElse) {
  transferSealed(500);
  const uint64_t id = chain->accounts().at(1).id;
  auto read = verify::readAccount(client, chain->genesisHash(), id);
  ASSERT_TRUE(read) << read.error().message;
  ASSERT_TRUE(read.value().account.wallet);
  EXPECT_EQ(read.value().account.accountId, id);
  auto served = client.fetchUserAccount(id);
  ASSERT_TRUE(served);
  EXPECT_EQ(read.value().account.wallet->publicKeys, served.value().wallet.publicKeys);
  EXPECT_EQ(read.value().attachment, served.value().meta);
  EXPECT_LE(read.value().at.time, chain->now()) << "when the tip is, to bound its age";

  auto absent = verify::readAccount(client, chain->genesisHash(), (1ULL << 40) + 12345);
  ASSERT_TRUE(absent) << absent.error().message;
  EXPECT_FALSE(absent.value().account.wallet) << "proven absent";
  EXPECT_TRUE(absent.value().attachment.empty());

  std::string other = chain->genesisHash();
  other[0] = static_cast<char>(other[0] ^ 1);
  EXPECT_FALSE(verify::readAccount(client, other, id)) << "another chain's genesis hash";
}

TEST_F(ClientCheckedReadsTest, ATipHeightAtTheTopOfTheRangeIsRefusedNotWrapped) {
  transferSealed(500);
  const uint64_t id = chain->accounts().at(1).id;
  constexpr uint64_t kTop = std::numeric_limits<uint64_t>::max();
  for (const uint64_t proofBlock : {kTop, kTop - 1, kTop - 64}) {
    Client rewritten;
    rewritten.setTransport(std::make_unique<RewritingTransport>(chain->transport(), kTop, proofBlock));
    auto read = verify::readAccount(rewritten, chain->genesisHash(), id);
    ASSERT_FALSE(read) << "a tip at height 2^64-1 with a proof of block " << proofBlock;
    EXPECT_EQ(read.error().code, chain_err::E_BLOCK_NOT_FOUND) << read.error().message;
  }
}
