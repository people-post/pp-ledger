#pragma once
// pp-client program …: the files its commands read and write, and the arguments that name program
// bytes. Statement files hold a statement's bytes in hex; tree files (`program tree`) a tree with its
// leaves; owned-leaf files one owned leaf of one period, opened (PG033, PG039); owner's-say files an
// owner's authorization with what opens the leaf it names. Bytes in docs/contracts/WIRE_SCHEMA.md.

#include "ledger/program/Bond.h"
#include "ledger/program/Challenge.h"
#include "ledger/program/Owner.h"
#include "ledger/program/Series.h"
#include "ledger/program/Statement.h"
#include "ledger/program/Tree.h"

#include "common/ResultOrError.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>
#include <utility>
#include <vector>

namespace program_files {

namespace prog = pp::ledger::program;

/** `text` without whitespace and without a leading `0x`. */
std::string trimmed(std::string text);
pp::Roe<std::string> readText(const std::string& path);
pp::Roe<void> writeText(const std::string& path, const std::string& text);
/** Bytes given as hex: exactly `size` of them when `size` is not 0. */
pp::Roe<std::string> hexArg(const std::string& arg, size_t size, const std::string& option);
/** An ML-DSA-65 public key: hex, or a .pub file. */
pp::Roe<std::string> publicKeyArg(const std::string& arg, const std::string& option);
/** A key file's secret and its public key: `pubArg`, or the .pub beside a .key file (keygen writes both). */
struct KeyPair {
  std::string secret;
  std::string publicKey;
};
pp::Roe<KeyPair> keyPairArg(const std::string& keyArg, const std::string& pubArg, const std::string& option);
/** An Account ID: 32 bytes in hex, or a public key (hex or .pub) whose id it is. */
pp::Roe<std::string> accountIdArg(const std::string& arg, const std::string& option);

/** A statement file: the carried bytes in hex. */
pp::Roe<prog::Statement> readStatement(const std::string& path);

std::string treeJson(const prog::Tree& tree);
pp::Roe<prog::Tree> readTree(const std::string& path);
/** The index of the leaf with `key`, or none. */
std::optional<uint64_t> indexOf(const prog::Tree& tree, const std::string& key);
/**
 * One line of a leaves file: `statement,FILE`, `claim,SALT,ID,AMOUNT[,CONTENT]`, `owned,FILE` (an
 * owned-leaf file) or `leaf,KEY,CONTENT,AMOUNT`.
 */
pp::Roe<prog::Leaf> leafOf(const std::string& line);

/** An owned leaf's ids: `claim:ID` (an Account ID, or a public key) or `hold:PAYER:PAYEE:EXPIRY_SLOT`. */
pp::Roe<prog::owned::Ids> idsArg(const std::string& spec);
std::string idsSpec(const prog::owned::Ids& ids);

/** What a statement naming a leaf says of it: `KEY,AMOUNT,DEBITED,LAST_AUTH,OTHER`, the hashes in hex. */
pp::Roe<prog::bond::Named> namedArg(const std::string& spec);

/**
 * One owned leaf of one period, opened (PG033, PG039): its ids and salt (or the chain state the salt
 * comes from, PG041), its amount, `debited`, `lastAuth`, `creditedBefore`, the credits of its period
 * and the service's content. A JSON file, format `pp-ledger-owned-leaf`.
 */
struct OwnedLeafFile {
  prog::owned::Ids ids;
  /** The leaf's chain state in its period: 32 bytes, or empty when only the salt is known. */
  std::string state;
  /** 32 bytes: the state's salt when a state is given. */
  std::string salt;
  uint64_t amount{0};
  uint64_t debited{0};
  /** 32 bytes. */
  std::string lastAuth;
  uint64_t creditedBefore{0};
  /** Credit id (33 bytes) and amount. */
  std::vector<std::pair<std::string, uint64_t>> credits;
  /** 32 bytes. */
  std::string content;

  std::string key() const { return ids.keyFor(salt); }
  pp::Roe<prog::Tree> creditTree() const;
  /** The leaf as a tree holds it. */
  pp::Roe<prog::Leaf> leaf() const;
  /** Opened for a slash, with its path in `tree`, the commitment of `period`. */
  pp::Roe<prog::bond::OpenedLeaf> opened(const prog::Tree& tree, uint64_t period) const;
  std::string json() const;
  static pp::Roe<OwnedLeafFile> read(const std::string& path);
};

/**
 * An owner's say (PG033): its authorization, the public key that signed it, and the salt and ids that
 * rebuild the leaf key it names. A JSON file, format `pp-ledger-owner-say`.
 */
std::string ownerSayJson(const prog::challenge::OwnerProof& say);
pp::Roe<prog::challenge::OwnerProof> readOwnerSay(const std::string& path);

/** Bytes kept in a file as hex: a credit purpose opened, a consent. */
pp::Roe<std::string> readHexFile(const std::string& path);

/**
 * The id of the bond `owner` makes for a series with `terms`, `requested` if one was asked (0: none): the series
 * must be the owner's and name a bond, that one (PG045).
 */
pp::Roe<uint64_t> bondIdFor(const prog::series::Terms& terms, uint64_t owner, uint64_t requested);

/**
 * A settlement's shard nodes for `tree` (a bond's `settle`, a vault's `close`): the nodes `shardDepth` levels up from
 * the leaves, 2^(depth − shardDepth) of them, each the root of a shard; none when the tree is no deeper than a shard.
 */
std::vector<prog::Node> shardNodes(const prog::Tree& tree, uint8_t shardDepth);

} // namespace program_files
