#pragma once
// pp-client program …: the built-in programs (projects/programs) from the command line. Every command
// that changes something builds its record as an operation (docs/contracts/OPERATION_FILE.md):
// with -k it is signed with that key and sent, with -o it is written for the account's signers.

#include <cli11.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace pp::ledger {
class Client;
}

class ProgramCommands {
public:
  explicit ProgramCommands(CLI::App& app);

  bool parsed() const;
  /** Whether the command reads the chain: all but statement, tree and the owner's tools. */
  bool needsNode() const;
  /** Run the parsed command; `client` is null when it needs no node. */
  int run(pp::ledger::Client* client);

private:
  /** A command that makes a record: who signs, the fee, and where it goes. */
  struct Send {
    CLI::App* cmd{nullptr};
    uint64_t from{0};
    uint64_t fee{0};
    std::string key;
    std::string output;
    int64_t validFor{3600};
    std::string notes;
  };
  void addSendOptions(Send& send, const std::string& fromHelp);
  const Send* parsedSend() const;
  int runSend(const Send& send, pp::ledger::Client& client);
  /** The owner's tools (PG033, PG039, PG041): keys, leaves, authorizations, consents; no node. */
  int runOwner();

  CLI::App* program_{nullptr};
  CLI::App* show_{nullptr};
  CLI::App* statement_{nullptr};
  CLI::App* tree_{nullptr};
  CLI::App* owner_{nullptr};
  CLI::App* ownerKey_{nullptr};
  CLI::App* ownerLeaf_{nullptr};
  CLI::App* ownerAuthorize_{nullptr};
  CLI::App* ownerDelegate_{nullptr};
  CLI::App* ownerConsent_{nullptr};
  Send seriesCreate_;
  Send seriesCommit_;
  Send bondCreate_;
  Send bondRelease_;
  Send bondSlash_;
  Send bondSettle_;
  Send challengeOpen_;
  Send challengeAnswer_;
  Send distributionCreate_;
  Send claim_;
  Send vaultCreate_;
  Send vaultDeposit_;
  Send vaultWithdraw_;
  Send vaultReturn_;
  Send vaultPay_;
  Send vaultRedirect_;
  Send vaultRefund_;
  Send vaultClose_;

  // show
  uint64_t account_{0};
  // statement
  std::string statementKey_;
  std::string domain_;
  uint64_t sequence_{0};
  std::string contentHash_;
  std::string namesLeaf_;
  uint64_t leafAmount_{0};
  uint64_t leafDebited_{0};
  std::string leafLastAuth_;
  std::string leafOther_;
  std::string out_;
  // tree
  std::string leavesFile_;
  // series
  uint64_t newId_{0};
  int64_t startSlot_{-1};
  uint64_t periodSeconds_{0};
  uint64_t deadlineSeconds_{0};
  uint64_t graceSeconds_{0};
  uint32_t kept_{0};
  uint64_t bond_{0};
  uint32_t lateFee_{0};
  uint64_t amount_{0};
  uint64_t series_{0};
  std::string treeFile_;
  uint64_t lastSequence_{0};
  /** The period a commitment is for; unset: the one the series has due, as the node says. */
  std::optional<uint64_t> commitPeriod_;
  std::optional<uint64_t> returnKeep_;
  std::optional<uint64_t> returnAmount_;
  bool final_{false};
  uint64_t pay_{0};
  // bond
  std::vector<std::string> statementKeys_;
  uint64_t stake_{0};
  std::vector<std::string> faults_;
  uint32_t proverShare_{0};
  uint64_t payTo_{0};
  uint64_t releaseDelaySeconds_{0};
  uint32_t rentPeriods_{1};
  uint64_t checkWindowSeconds_{0};
  std::vector<std::string> equivocation_;
  bool missed_{false};
  uint64_t unanswered_{0};
  std::vector<std::string> debitedSlash_;
  std::vector<std::string> names_;
  std::string linkState_;
  std::string linkIds_;
  std::string sumRuleLeaf_;
  std::vector<std::string> chainLeaves_;
  std::vector<std::string> treeFiles_;
  std::vector<uint64_t> periods_;
  // challenge
  std::string statementFile_;
  std::string holdsKey_;
  uint64_t holdsAmount_{0};
  uint64_t holdsDebited_{0};
  std::string holdsLastAuth_;
  std::string holdsOther_;
  uint64_t deposit_{0};
  uint64_t challenge_{0};
  std::string laterFile_;
  int64_t targetPeriod_{-1};
  bool credited_{false};
  std::string payerSay_;
  std::string purposeFile_;
  std::string consentFile_;
  std::string payerLeaf_;
  int64_t period_{-1};
  std::string ownedFile_;
  std::string ownerSay_;
  // distribution, claim
  uint64_t pot_{0};
  uint64_t distribution_{0};
  std::string salt_;
  int64_t keyIndex_{-1};
  std::string claimKey_;
  std::string claimPub_;
  uint64_t to_{0};
  std::string holdPayee_;
  uint64_t holdExpiry_{0};
  std::string contentOf_;
  // owner
  std::string ids_;
  std::string state_;
  uint64_t count_{1};
  std::string ownedSalt_;
  uint64_t ownedAmount_{0};
  uint64_t debited_{0};
  std::string lastAuth_;
  int64_t creditedBefore_{-1};
  std::vector<std::string> credits_;
  std::string content_;
  std::string signingKey_;
  std::string pub_;
  std::string ownerDomain_;
  uint64_t prevDebited_{0};
  uint64_t decrease_{0};
  std::string purpose_;
  std::string creditTo_;
  uint64_t creditAmount_{0};
  std::string nonce_;
  std::string purposeOut_;
  std::string creditId_;
  std::string delegatePub_;
  uint64_t expirySlot_{0};
  std::string delegation_;
  // vault
  uint64_t vault_{0};
  uint64_t deposits_{0};
  uint32_t depositsKept_{0};
  uint32_t payoutsKept_{0};
  uint64_t minDeposit_{0};
  std::string payout_;
  std::string payeeFor_;
  std::string refNonce_;
  std::string reference_;
  uint64_t depositNumber_{0};
  uint64_t payoutNumber_{0};
  int64_t vaultDepositNumber_{-1};
  std::string redirectKey_;
  std::string redirectPub_;
};
