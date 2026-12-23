#include "ledger/test_chain/TestChain.h"

#include "server/BeaconServer.h"
#include "server/Miner.h"
#include "ledger/client/AccountAttachment.h"
#include "ledger/client/Client.h"
#include "ledger/client/InProcessLedgerTransport.h"
#include "ledger/common/BinaryPack.hpp"
#include "ledger/common/Crypto.h"
#include "ledger/common/Meta.h"
#include "ledger/chain/Types.h"
#include "ledger/common/Utilities.h"
#include "ledger/ledger/AccountIds.h"
#include "ledger/operation/Operation.h"
#include "ledger/program/Program.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <optional>
#include <random>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace pp::ledger {

namespace {

namespace fs = std::filesystem;
namespace op = operation;

constexpr uint64_t kMinerId = AccountIds::ID_FIRST_ISSUED;
/** What the test chain pays for each record it sends: above any minimum its own config asks. */
constexpr uint64_t kFee = 100'000;
/** Slots tried for one the miner leads before step() gives up. */
constexpr uint64_t kMaxSlotsToLead = 1000;

pp::Error failed(const std::string& what, const std::string& why) {
  return pp::Error("TestChain: " + what + ": " + why);
}

fs::path freshDirectory() {
  static std::atomic<uint64_t> next{0};
#ifdef _WIN32
  const auto pid = _getpid();
#else
  const auto pid = getpid();
#endif
  std::random_device random;
  return fs::temp_directory_path() / ("pp-ledger-test-chain-" + std::to_string(pid) + "-" + std::to_string(next++) +
                                      "-" + std::to_string(random()));
}

pp::Roe<utl::MlDsaKeyPair> newKey() {
  auto key = utl::mlDsaGenerate();
  if (!key) {
    return failed("a key", key.error().message);
  }
  return key.value();
}

/** Init-config's key set: `keys`, `minSignatures` of them to sign. */
std::string keySet(const std::vector<utl::MlDsaKeyPair>& keys, uint32_t minSignatures = 1) {
  std::string out = R"({"publicKeys": [)";
  for (size_t i = 0; i < keys.size(); ++i) {
    out += (i ? R"(, ")" : R"(")") + utl::hexEncode(keys[i].publicKey) + R"(")";
  }
  return out + R"(], "minSignatures": )" + std::to_string(minSignatures) + "}";
}

std::string request(uint32_t type, const std::string& payload) {
  Client::Request r;
  r.type = type;
  r.payload = payload;
  return utl::binaryPack(r);
}

/** The payload of a packed reply, or its error. */
pp::Roe<std::string> payloadOf(const std::string& what, const std::string& reply) {
  auto response = utl::binaryUnpack<Client::Response>(reply);
  if (!response) {
    return failed(what, "no reply (" + response.error().message + ")");
  }
  if (response.value().errorCode != 0) {
    return failed(what, response.value().payload);
  }
  return response.value().payload;
}

} // namespace

struct TestChain::Impl {
  Options options;
  fs::path root;
  bool ownRoot{false};
  /** The admin (genesis) account: 3 keys, 2 to sign, the least a network has (AccountPolicy). */
  std::vector<utl::MlDsaKeyPair> adminKeys;
  utl::MlDsaKeyPair reserveKey, minerKey;
  std::unique_ptr<BeaconServer> beacon;
  std::unique_ptr<Miner> miner;
  /** The chain's own reads (block 0, the config), through the beacon's handlers. */
  Client client;
  std::string genesisHash;
  std::vector<Account> accounts;
  /** The generations the chain committed, generation 1 first. */
  std::vector<BeaconKey> beaconKeys;
  int64_t clock{0};

  ~Impl() {
    miner.reset();
    beacon.reset();
    if (ownRoot) {
      std::error_code ec;
      fs::remove_all(root, ec);
    }
  }

  void setClock(int64_t seconds) {
    clock = seconds;
    beacon->setClockForTest(seconds);
    miner->setClockOverride(seconds);
  }

  /** What STATUS serves as the final statement in place of the beacon's (serveFinal). */
  std::optional<Client::SignedFinal> servedFinal;

  std::string serve(const std::string& body) {
    std::string reply = beacon->serveNow(body);
    if (!servedFinal) {
      return reply;
    }
    auto asked = utl::binaryUnpack<Client::Request>(body);
    if (!asked || asked.value().type != Client::T_REQ_STATUS) {
      return reply;
    }
    auto response = utl::binaryUnpack<Client::Response>(reply);
    if (!response || response.value().errorCode != 0) {
      return reply;
    }
    auto meta = utl::binaryUnpack<Meta>(response.value().payload);
    Client::BeaconState state;
    if (!meta || !state.ltsFromMeta(meta.value())) {
      return reply;
    }
    state.signedFinal = servedFinal;
    response.value().payload = utl::binaryPack(state.ltsToMeta());
    return utl::binaryPack(response.value());
  }

  int64_t slotStart(uint64_t slot) const { return miner->getSlotStartTime(slot); }

  /** The slot `clock` is in. */
  uint64_t slotAt(int64_t seconds) const {
    const int64_t first = slotStart(0);
    return seconds <= first ? 0 : static_cast<uint64_t>(seconds - first) / options.slotDuration;
  }

  pp::Roe<Ledger::ChainNode> tip() const {
    auto block = miner->readBlock(miner->getNextBlockId() - 1);
    if (!block) {
      return failed("the tip", block.error().message);
    }
    return block.value();
  }

  /**
   * The next slot the miner leads, as it runs it: the beacon's reveal if due, what the pool holds, then
   * the seal at the slot's end. None when the miner has nothing to seal (an empty pool and no heartbeat
   * due), as on a network.
   */
  pp::Roe<std::optional<Ledger::ChainNode>> seal() {
    auto last = tip();
    if (!last) {
      return last.error();
    }
    uint64_t slot = std::max(slotAt(clock), last.value().block.slot + 1);
    // The middle of the slot: past the delivery window of the one before (at most a third of a slot),
    // so the miner collects for this one.
    auto collecting = [&](uint64_t s) {
      return std::max(clock, slotStart(s) + static_cast<int64_t>(options.slotDuration) / 2);
    };
    for (uint64_t tried = 0;; ++slot, ++tried) {
      if (tried == kMaxSlotsToLead) {
        return failed("a block", "the miner led none of " + std::to_string(kMaxSlotsToLead) + " slots");
      }
      setClock(collecting(slot));
      miner->refresh();
      if (miner->isSlotLeaderForSlot(slot)) {
        break;
      }
    }
    beacon->submitBeaconSeedIfDue();

    // As a leader does: what the beacon holds, from its pool (TX_PULL).
    auto pulled = payloadOf("the pool", serve(request(Client::T_REQ_TX_PULL, "")));
    if (!pulled) {
      return pulled.error();
    }
    auto records = utl::binaryUnpack<std::vector<Ledger::Record>>(pulled.value());
    if (!records) {
      return failed("the pool", records.error().message);
    }
    for (const auto& record : records.value()) {
      // One the leader refuses stays out of the block, as on a network; the beacon drops it later.
      (void)miner->addTransaction(record);
    }

    // Sealed at the slot's end, then delivered to the beacon (BLOCK_ADD), which commits and signs it.
    setClock(slotStart(slot + 1));
    Ledger::ChainNode block;
    auto produced = miner->produceBlock(block);
    if (!produced) {
      return failed("a block", produced.error().message);
    }
    if (!produced.value()) {
      return std::optional<Ledger::ChainNode>{};
    }
    if (auto added = payloadOf("block " + std::to_string(block.block.index),
                               serve(request(Client::T_REQ_BLOCK_ADD, block.ltsToString())));
        !added) {
      miner->abandonBlock(block);
      return added.error();
    }
    miner->markBlockProduction(block);
    if (auto kept = miner->addBlock(block); !kept) {
      return failed("the miner's copy of block " + std::to_string(block.block.index), kept.error().message);
    }
    return std::optional<Ledger::ChainNode>{std::move(block)};
  }

  pp::Roe<Ledger::ChainNode> step() {
    auto sealed = seal();
    if (!sealed) {
      return sealed.error();
    }
    if (!sealed.value()) {
      return pp::Error(TestChain::E_NOTHING_TO_SEAL,
                       "TestChain: a block: nothing to seal: no transaction pooled and no heartbeat due");
    }
    return std::move(*sealed.value());
  }

  pp::Roe<void> advance(uint64_t seconds) {
    const int64_t until = clock + static_cast<int64_t>(seconds);
    // The miner's turn every half epoch on the way, as a live chain has it: each epoch gets the beacon's
    // seed reveal, and a heartbeat when one is due.
    const int64_t hop = static_cast<int64_t>(options.slotDuration * std::max<uint64_t>(1, options.slotsPerEpoch / 2));
    while (until - clock > hop) {
      setClock(clock + hop);
      if (auto sealed = seal(); !sealed) {
        return sealed.error();
      }
    }
    setClock(std::max(clock, until));
    return {};
  }

  /** `record` to the beacon (TX_ADD), as a client sends it. */
  pp::Roe<void> send(const std::string& what, const Ledger::Record& record) {
    auto taken = payloadOf(what, serve(request(Client::T_REQ_TX_ADD, utl::binaryPack(record))));
    if (!taken) {
      return taken.error();
    }
    return {};
  }

  op::Common common(const std::vector<utl::MlDsaKeyPair>& keys, uint32_t minSignatures, uint64_t account) const {
    op::Common c;
    c.networkId = options.networkId;
    c.genesisHash = genesisHash;
    c.signers.account = account;
    c.signers.minSignatures = minSignatures;
    for (const auto& key : keys) {
      c.signers.publicKeys.push_back(key.publicKey);
    }
    c.window = op::windowFrom(clock, 3600);
    c.createdAt = clock;
    return c;
  }

  /** `built`, signed by the first `minSignatures` of `keys`. */
  pp::Roe<Ledger::Record> signed_(pp::Roe<op::Operation> built, const std::vector<utl::MlDsaKeyPair>& keys,
                                  uint32_t minSignatures) const {
    if (!built) {
      return built.error();
    }
    for (uint32_t i = 0; i < minSignatures && i < keys.size(); ++i) {
      if (auto signature = op::sign(built.value(), keys[i].privateKey); !signature) {
        return signature.error();
      }
    }
    return op::signedRecord(built.value());
  }

  pp::Roe<void> writeInitConfig() const {
    auto fee = newKey();
    auto registrar = newKey();
    auto recycle = newKey();
    auto recovery = newKey();
    for (const auto* key : {&fee, &registrar, &recycle, &recovery}) {
      if (!*key) {
        return key->error();
      }
    }
    std::ofstream out(root / "beacon" / "init-config.json");
    out << R"({"networkId": ")" << options.networkId << R"(", "systemAccounts": {)"
        << R"("genesis": )" << keySet(adminKeys, 2) << R"(, "fee": )" << keySet({fee.value()}) << R"(, "reserve": )"
        << keySet({reserveKey}) << R"(, "registrar": )" << keySet({registrar.value()}) << R"(, "recycle": )"
        << keySet({recycle.value()}) << "}"
        << R"(, "recovery": )" << keySet({recovery.value()}) << R"(, "slotDuration": )" << options.slotDuration
        << R"(, "slotsPerEpoch": )" << options.slotsPerEpoch << R"(, "heartbeatSlots": )"
        << options.heartbeatSlots.value_or(options.slotsPerEpoch) << R"(, "finalitySeconds": )"
        << options.finalitySeconds
        // Never due: a test's jumps in time are no missed slots.
        << R"(, "minerDueAfterSlots": 0)"
        << R"(, "genesisMiners": [{"id": )" << kMinerId << R"(, "publicKeys": [")" << utl::hexEncode(minerKey.publicKey)
        << R"("]}]})";
    out.close();
    if (!out) {
      return failed("init-config.json", "not written");
    }
    return {};
  }

  pp::Roe<void> start() {
    for (int i = 0; i < 5; ++i) {
      auto made = newKey();
      if (!made) {
        return made.error();
      }
      (i < 3 ? adminKeys.emplace_back() : i == 3 ? reserveKey : minerKey) = made.value();
    }
    std::error_code ec;
    fs::create_directories(root / "beacon", ec);
    if (ec) {
      return failed(root.string(), ec.message());
    }
    if (auto written = writeInitConfig(); !written) {
      return written.error();
    }
    // Genesis as an operator makes it (pp-beacon --init, two admin keys), then the beacon opened on the
    // test clock.
    std::vector<std::string> adminKeyFiles;
    for (size_t i = 0; i < 2; ++i) {
      adminKeyFiles.push_back((root / ("admin" + std::to_string(i) + ".key")).string());
      std::ofstream(adminKeyFiles.back()) << utl::hexEncode(adminKeys[i].privateKey) << "\n";
    }
    beacon = std::make_unique<BeaconServer>();
    auto beaconInit = beacon->init((root / "beacon").string(), adminKeyFiles);
    for (const auto& file : adminKeyFiles) {
      fs::remove(file, ec);
    }
    if (!beaconInit) {
      return failed("genesis", beaconInit.error().message);
    }
    auto first = readBeaconKey(BeaconServer::FILE_BEACON_SIGNING_KEY, BeaconServer::FILE_BEACON_SIGNING_PUB);
    if (!first) {
      return first.error();
    }
    beaconKeys.push_back(BeaconKey{1, first.value().publicKey, first.value().privateKey});
    clock = utl::getCurrentTime();
    if (auto opened = beacon->openForTest((root / "beacon").string(), clock); !opened) {
      return failed("the beacon", opened.error().message);
    }
    client.setTransport(
        std::make_unique<InProcessLedgerTransport>([this](const std::string& body) { return serve(body); }));
    auto genesis = client.fetchBlock(0);
    if (!genesis) {
      return failed("block 0", genesis.error().message);
    }
    const Ledger::ChainNode& block0 = genesis.value();
    genesisHash = block0.hash;

    miner = std::make_unique<Miner>();
    Miner::InitConfig config;
    config.workDir = (root / "miner").string();
    config.minerId = kMinerId;
    config.privateKeys.push_back(minerKey.privateKey);
    if (auto minerInit = miner->init(config); !minerInit) {
      return failed("the miner", minerInit.error().message);
    }
    if (auto added = miner->addBlock(block0); !added) {
      return failed("the miner's block 0", added.error().message);
    }
    // From genesis exactly: heights, slots and epochs then count the same on every run (TK003).
    setClock(slotStart(0));

    if (auto made = makeAccounts(); !made) {
      return made.error();
    }
    if (options.programsOn) {
      if (auto on = programsOn(); !on) {
        return on.error();
      }
    }
    return {};
  }

  pp::Roe<void> makeAccounts() {
    for (size_t i = 0; i < options.accounts; ++i) {
      auto key = newKey();
      if (!key) {
        return key.error();
      }
      Account account{AccountIds::ID_FIRST_USER + i, key.value().publicKey, key.value().privateKey};
      UserAccount user;
      user.wallet.publicKeys = {account.publicKey};
      user.wallet.minSignatures = 1;
      user.wallet.keyType = Crypto::TK_ML_DSA_65;
      user.wallet.mBalances[AccountIds::ID_GENESIS] = static_cast<int64_t>(options.balance);
      user.meta = AccountAttachment::emptySerialized();
      auto record = signed_(
          op::newAccount(common({reserveKey}, 1, AccountIds::ID_RESERVE), account.id, user, options.balance, kFee),
          {reserveKey}, 1);
      if (!record) {
        return failed("account " + std::to_string(account.id), record.error().message);
      }
      if (auto sent = send("account " + std::to_string(account.id), record.value()); !sent) {
        return sent.error();
      }
      accounts.push_back(std::move(account));
    }
    if (options.accounts > 0) {
      if (auto made = step(); !made) {
        return made.error();
      }
    }
    return {};
  }

  /** A beacon key file pair in the beacon's directory (hex, as --init writes them). */
  pp::Roe<utl::MlDsaKeyPair> readBeaconKey(const char* keyFile, const char* pubFile) const {
    utl::MlDsaKeyPair pair;
    for (auto [file, into] : {std::pair{keyFile, &pair.privateKey}, std::pair{pubFile, &pair.publicKey}}) {
      std::ifstream in(root / "beacon" / file);
      std::string hex;
      if (!(in >> hex)) {
        return failed(file, "not read");
      }
      *into = utl::hexDecode(hex);
    }
    return pair;
  }

  pp::Roe<void> writeBeaconKey(const char* keyFile, const char* pubFile, const BeaconKey& key) const {
    for (auto [file, bytes] : {std::pair{keyFile, &key.privateKey}, std::pair{pubFile, &key.publicKey}}) {
      std::ofstream out(root / "beacon" / file, std::ios::trunc);
      out << utl::hexEncode(*bytes) << "\n";
      out.close();
      if (!out) {
        return failed(file, "not written");
      }
    }
    return {};
  }

  pp::Roe<NextBeacon> certifyNextBeacon(std::optional<uint64_t> cutoverHeight) {
    auto key = newKey();
    if (!key) {
      return key.error();
    }
    BeaconCertificate cert;
    cert.networkId = options.networkId;
    cert.generation = beaconKeys.back().generation + 1;
    cert.publicKey = key.value().publicKey;
    cert.cutoverHeight = BeaconCertificate::kNoCutover;
    if (cutoverHeight) {
      auto block = miner->readBlock(*cutoverHeight);
      if (!block) {
        return failed("the cutover block " + std::to_string(*cutoverHeight), block.error().message);
      }
      cert.cutoverHeight = *cutoverHeight;
      cert.cutoverHash = block.value().hash;
    }
    Ledger::TxBeaconCert tx;
    tx.fee = 0;
    tx.meta = cert.ltsToString();
    NextBeacon out;
    out.key = BeaconKey{cert.generation, key.value().publicKey, key.value().privateKey};
    out.certificate.type = Ledger::T_BEACON_CERT;
    out.certificate.data = utl::binaryPack(tx);
    // The admin set: 2 of its 3 keys.
    for (size_t i = 0; i < 2; ++i) {
      auto signature = utl::mlDsaSign(adminKeys[i].privateKey, out.certificate.signingMessage(options.networkId));
      if (!signature) {
        return failed("the certificate", signature.error().message);
      }
      out.certificate.signatures.push_back(signature.value());
    }
    return out;
  }

  pp::Roe<Ledger::ChainNode> rotateBeacon() {
    auto next = certifyNextBeacon(std::nullopt);
    if (!next) {
      return next.error();
    }
    // Staged as an operator stages it: the key in force and the next one, then a restart.
    if (auto written = writeBeaconKey(BeaconServer::FILE_BEACON_SIGNING_KEY, BeaconServer::FILE_BEACON_SIGNING_PUB,
                                      beaconKeys.back());
        !written) {
      return written.error();
    }
    if (auto written = writeBeaconKey(BeaconServer::FILE_BEACON_SIGNING_NEXT_KEY,
                                      BeaconServer::FILE_BEACON_SIGNING_NEXT_PUB, next.value().key);
        !written) {
      return written.error();
    }
    beacon.reset();
    beacon = std::make_unique<BeaconServer>();
    if (auto opened = beacon->openForTest((root / "beacon").string(), clock); !opened) {
      return failed("the beacon with the next key", opened.error().message);
    }
    if (auto sent = send("the certificate", next.value().certificate); !sent) {
      return sent.error();
    }
    auto block = step();
    if (!block) {
      return block.error();
    }
    const auto& records = block.value().block.records;
    if (std::none_of(records.begin(), records.end(),
                     [](const Ledger::Record& r) { return r.type == Ledger::T_BEACON_CERT; })) {
      return failed("block " + std::to_string(block.value().block.index), "does not commit the certificate");
    }
    beaconKeys.push_back(next.value().key);
    return block;
  }

  pp::Roe<Client::SignedTip> signTip(const BeaconKey& key, uint64_t height,
                                     const std::optional<std::string>& blockHash) const {
    Client::SignedTip tip;
    if (blockHash) {
      tip.blockHash = *blockHash;
    } else {
      auto block = miner->readBlock(height);
      if (!block) {
        return failed("block " + std::to_string(height), block.error().message);
      }
      tip.blockHash = block.value().hash;
    }
    tip.networkId = options.networkId;
    tip.generation = key.generation;
    tip.height = height;
    auto signature = utl::mlDsaSign(key.privateKey, tip.signingMessage());
    if (!signature) {
      return failed("the tip", signature.error().message);
    }
    tip.signature = signature.value();
    return tip;
  }

  /**
   * A config update built like op::configUpdate, with `change` applied after the op library's checks (which refuse a
   * network id change), and signed record by record.
   */
  pp::Roe<void> sendConfigUpdate(const std::function<void(GenesisAccountMeta&)>& change) {
    auto current = client.fetchGenesisMeta();
    if (!current) {
      return failed("the config", current.error().message);
    }
    auto built = op::configUpdate(common(adminKeys, 2, AccountIds::ID_GENESIS), current.value());
    if (!built) {
      return failed("the config", built.error().message);
    }
    auto tx = utl::binaryUnpack<Ledger::TxConfig>(built.value().record.data);
    if (!tx) {
      return failed("the config", tx.error().message);
    }
    GenesisAccountMeta next = current.value();
    change(next);
    tx.value().meta = next.ltsToString();
    Ledger::Record record = built.value().record;
    record.data = utl::binaryPack(tx.value());
    for (size_t i = 0; i < 2 && i < adminKeys.size(); ++i) {
      auto signature = utl::mlDsaSign(adminKeys[i].privateKey, record.signingMessage(options.networkId));
      if (!signature) {
        return failed("the config", signature.error().message);
      }
      record.signatures.push_back(signature.value());
    }
    return send("the config", record);
  }

  pp::Roe<Ledger::ChainNode> changeAdminSet() {
    std::vector<utl::MlDsaKeyPair> next;
    for (size_t i = 0; i < adminKeys.size(); ++i) {
      auto key = newKey();
      if (!key) {
        return key.error();
      }
      next.push_back(key.value());
    }
    auto sent = sendConfigUpdate([&next](GenesisAccountMeta& meta) {
      meta.genesis.wallet.publicKeys.clear();
      for (const auto& key : next) {
        meta.genesis.wallet.publicKeys.push_back(key.publicKey);
      }
    });
    if (!sent) {
      return sent.error();
    }
    auto block = step();
    if (!block) {
      return block.error();
    }
    const auto& records = block.value().block.records;
    if (std::none_of(records.begin(), records.end(),
                     [](const Ledger::Record& r) { return r.type == Ledger::T_CONFIG; })) {
      return failed("block " + std::to_string(block.value().block.index), "does not commit the admin set change");
    }
    adminKeys = std::move(next);
    return block;
  }

  /** Every built-in program on from the next epoch, by a config update the admin key signs. */
  pp::Roe<void> programsOn() {
    auto current = client.fetchGenesisMeta();
    if (!current) {
      return failed("the config", current.error().message);
    }
    GenesisAccountMeta next = current.value();
    next.config.programs.enabled.clear();
    for (const uint64_t id : program::Registry::builtIn().ids()) {
      next.config.programs.enabled.push_back(id);
    }
    std::sort(next.config.programs.enabled.begin(), next.config.programs.enabled.end());
    auto record = signed_(op::configUpdate(common(adminKeys, 2, AccountIds::ID_GENESIS), next), adminKeys, 2);
    if (!record) {
      return failed("the programs", record.error().message);
    }
    if (auto sent = send("the programs", record.value()); !sent) {
      return sent.error();
    }
    auto made = step();
    if (!made) {
      return made.error();
    }
    // In force from the next epoch: a block there.
    const uint64_t epochSlots = options.slotsPerEpoch;
    const uint64_t nextEpochSlot = (made.value().block.slot / epochSlots + 1) * epochSlots;
    if (auto moved = advance(static_cast<uint64_t>(std::max<int64_t>(0, slotStart(nextEpochSlot) - clock))); !moved) {
      return moved.error();
    }
    return {};
  }
};

TestChain::TestChain(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

TestChain::~TestChain() = default;

pp::Roe<std::unique_ptr<TestChain>> TestChain::create(const Options& options) {
  auto impl = std::make_unique<Impl>();
  impl->options = options;
  impl->ownRoot = options.workDir.empty();
  impl->root = impl->ownRoot ? freshDirectory() : fs::path(options.workDir);
  if (auto started = impl->start(); !started) {
    return started.error();
  }
  return std::unique_ptr<TestChain>(new TestChain(std::move(impl)));
}

std::unique_ptr<ILedgerTransport> TestChain::transport() {
  Impl* impl = impl_.get();
  return std::make_unique<InProcessLedgerTransport>([impl](const std::string& body) { return impl->serve(body); });
}

const std::string& TestChain::networkId() const {
  return impl_->options.networkId;
}

const std::string& TestChain::genesisHash() const {
  return impl_->genesisHash;
}

const std::vector<TestChain::Account>& TestChain::accounts() const {
  return impl_->accounts;
}

int64_t TestChain::now() const {
  return impl_->clock;
}

pp::Roe<void> TestChain::advance(uint64_t seconds) {
  return impl_->advance(seconds);
}

pp::Roe<Ledger::ChainNode> TestChain::step() {
  return impl_->step();
}

pp::Roe<void> TestChain::finalize() {
  auto tip = impl_->tip();
  if (!tip) {
    return tip.error();
  }
  // The newest block's header says when it, and every block below it, is final (FN007); a node counts
  // a block final by its clock, so no later block is needed.
  const int64_t finalAt = tip.value().block.finalAt;
  return advance(static_cast<uint64_t>(std::max<int64_t>(0, finalAt - impl_->clock)));
}

const std::vector<TestChain::BeaconKey>& TestChain::beaconKeys() const {
  return impl_->beaconKeys;
}

pp::Roe<TestChain::NextBeacon> TestChain::certifyNextBeacon(std::optional<uint64_t> cutoverHeight) {
  return impl_->certifyNextBeacon(cutoverHeight);
}

pp::Roe<Ledger::ChainNode> TestChain::rotateBeacon() {
  return impl_->rotateBeacon();
}

pp::Roe<void> TestChain::sendConfigUpdate(const std::function<void(GenesisAccountMeta&)>& change) {
  return impl_->sendConfigUpdate(change);
}

pp::Roe<Client::SignedTip> TestChain::signTip(const BeaconKey& key, uint64_t height,
                                              const std::optional<std::string>& blockHash) const {
  return impl_->signTip(key, height, blockHash);
}

pp::Roe<Ledger::ChainNode> TestChain::changeAdminSet() {
  return impl_->changeAdminSet();
}

pp::Roe<Client::SignedFinal> TestChain::signFinal(const BeaconKey& key, Client::SignedFinal statement) const {
  auto signature = utl::mlDsaSign(key.privateKey, statement.signingMessage());
  if (!signature) {
    return failed("the final statement", signature.error().message);
  }
  statement.signature = signature.value();
  return statement;
}

void TestChain::serveFinal(std::optional<Client::SignedFinal> statement) {
  impl_->servedFinal = std::move(statement);
}

} // namespace pp::ledger
