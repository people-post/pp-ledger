#include "ProgramFiles.h"

#include "ledger/common/Utilities.h"

#include "common/io/Json.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>

namespace program_files {

namespace utl = pp::ledger::utl;
using pp::common::Object;
using pp::common::Value;

namespace {

constexpr const char* kTreeFormat = "pp-ledger-tree";
constexpr const char* kOwnedLeafFormat = "pp-ledger-owned-leaf";
constexpr const char* kOwnerSayFormat = "pp-ledger-owner-say";

/** A JSON file of `format`, version 1. */
pp::Roe<Object> readFormatted(const std::string& path, const char* format, const char* what) {
  auto text = readText(path);
  if (!text) {
    return text.error();
  }
  Object root;
  if (!pp::common::io::objectFromJsonString(root, text.value()) || root.getString("format").value_or("") != format ||
      root.getNonNegInt("version").value_or(0) != 1) {
    return pp::Error(path + ": not " + what);
  }
  return root;
}

pp::Roe<std::string> hexField(const Object& o, const char* name, size_t size, const std::string& path) {
  auto bytes = hexArg(o.getString(name).value_or(""), size, path + ": " + name);
  if (!bytes) {
    return bytes.error();
  }
  return bytes.value();
}

} // namespace

std::string trimmed(std::string text) {
  text.erase(std::remove_if(text.begin(), text.end(), [](unsigned char c) { return std::isspace(c); }), text.end());
  return text.rfind("0x", 0) == 0 ? text.substr(2) : text;
}

pp::Roe<std::string> readText(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return pp::Error("cannot read " + path);
  }
  std::ostringstream text;
  text << in.rdbuf();
  return text.str();
}

pp::Roe<void> writeText(const std::string& path, const std::string& text) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out || !(out << text)) {
    return pp::Error("cannot write " + path);
  }
  return {};
}

pp::Roe<std::string> hexArg(const std::string& arg, size_t size, const std::string& option) {
  const std::string bytes = utl::hexDecode(trimmed(arg));
  if ((bytes.empty() && !arg.empty()) || (size != 0 && bytes.size() != size)) {
    return pp::Error(option + ": not " + (size ? std::to_string(size) + " bytes" : std::string("bytes")) + " in hex");
  }
  return bytes;
}

pp::Roe<std::string> publicKeyArg(const std::string& arg, const std::string& option) {
  std::string text = arg;
  if (auto file = readText(arg)) {
    text = file.value();
  }
  const std::string key = utl::hexDecode(trimmed(text));
  if (key.size() != utl::kMlDsaPublicKeyBytes) {
    return pp::Error(option + " " + arg + ": not an ML-DSA-65 public key (hex or a .pub file)");
  }
  return key;
}

pp::Roe<prog::Statement> readStatement(const std::string& path) {
  auto text = readText(path);
  if (!text) {
    return text.error();
  }
  auto read = prog::Statement::decode(utl::hexDecode(trimmed(text.value())));
  if (!read) {
    return pp::Error(path + ": not a statement: " + read.error().message);
  }
  return read.value();
}

/** A tree file: its leaves, from which the tree, its root and every path are built again. */
std::string treeJson(const prog::Tree& tree) {
  Object root;
  root.set("format", kTreeFormat);
  root.setJsonUInt("version", 1);
  root.set("root", utl::hexEncode(tree.root().hash));
  root.setJsonUInt("total", tree.root().sum);
  root.setJsonUInt("depth", tree.depth());
  std::vector<Value> leaves;
  for (const auto& leaf : tree.leaves()) {
    auto entry = std::make_shared<Object>();
    entry->set("key", utl::hexEncode(leaf.key));
    entry->set("contentHash", utl::hexEncode(leaf.contentHash));
    entry->setJsonUInt("amount", leaf.amount);
    leaves.emplace_back(std::move(entry));
  }
  root.set("leaves", Object::array(std::move(leaves)));
  return pp::common::io::objectToJsonString(root, 2) + "\n";
}

pp::Roe<prog::Tree> readTree(const std::string& path) {
  auto text = readText(path);
  if (!text) {
    return text.error();
  }
  Object root;
  if (!pp::common::io::objectFromJsonString(root, text.value()) ||
      root.getString("format").value_or("") != kTreeFormat || root.getNonNegInt("version").value_or(0) != 1) {
    return pp::Error(path + ": not a tree file (pp-client program tree writes one)");
  }
  std::vector<prog::Leaf> leaves;
  if (const auto* array = root.getArray("leaves")) {
    for (const auto& value : array->elements) {
      const Object* entry = pp::common::asObject(value);
      if (!entry) {
        return pp::Error(path + ": a leaf is not an object");
      }
      prog::Leaf leaf;
      leaf.key = utl::hexDecode(entry->getString("key").value_or(""));
      leaf.contentHash = utl::hexDecode(entry->getString("contentHash").value_or(""));
      leaf.amount = static_cast<uint64_t>(entry->getNonNegInt("amount").value_or(0));
      leaves.push_back(std::move(leaf));
    }
  }
  auto tree = prog::Tree::build(std::move(leaves));
  if (!tree) {
    return pp::Error(path + ": " + tree.error().message);
  }
  if (utl::hexEncode(tree.value().root().hash) != root.getString("root").value_or("")) {
    return pp::Error(path + ": its leaves do not make the root it names");
  }
  return tree.value();
}

std::optional<uint64_t> indexOf(const prog::Tree& tree, const std::string& key) {
  const auto& leaves = tree.leaves();
  for (size_t i = 0; i < leaves.size(); ++i) {
    if (leaves[i].key == key) {
      return i;
    }
  }
  return std::nullopt;
}

pp::Roe<prog::Leaf> leafOf(const std::string& line) {
  std::vector<std::string> f;
  std::stringstream in(line);
  for (std::string field; std::getline(in, field, ',');) {
    f.push_back(trimmed(field));
  }
  prog::Leaf leaf;
  if (f.size() == 2 && f[0] == "statement") {
    auto s = readStatement(f[1]);
    if (!s) {
      return s.error();
    }
    leaf = {prog::Leaf::statementKey(s.value().domain, s.value().sequence), s.value().contentHash, 0};
  } else if ((f.size() == 4 || f.size() == 5) && f[0] == "claim") {
    auto salt = hexArg(f[1], 32, "salt");
    if (!salt) {
      return salt.error();
    }
    auto accountId = accountIdArg(f[2], "claim");
    if (!accountId) {
      return accountId.error();
    }
    const std::string id = accountId.value();
    auto content = hexArg(f.size() == 5 ? f[4] : std::string(64, '0'), 32, "content hash");
    if (!content) {
      return content.error();
    }
    leaf = {prog::Leaf::claimKey(salt.value(), id), content.value(), std::stoull(f[3])};
  } else if (f.size() == 2 && f[0] == "owned") {
    auto owned = OwnedLeafFile::read(f[1]);
    if (!owned) {
      return owned.error();
    }
    auto made = owned.value().leaf();
    if (!made) {
      return made.error();
    }
    leaf = made.value();
  } else if (f.size() == 4 && f[0] == "leaf") {
    auto key = hexArg(f[1], 0, "key");
    auto content = hexArg(f[2], 32, "content hash");
    if (!key || !content) {
      return pp::Error("a leaf line is leaf,KEY_HEX,CONTENT_HEX,AMOUNT");
    }
    leaf = {key.value(), content.value(), std::stoull(f[3])};
  } else {
    return pp::Error(
        "a leaves line is statement,FILE | claim,SALT,ID,AMOUNT[,CONTENT] | owned,FILE | leaf,KEY,CONTENT,AMOUNT");
  }
  if (auto ok = leaf.check(); !ok) {
    return pp::Error(ok.error().message);
  }
  return leaf;
}

pp::Roe<KeyPair> keyPairArg(const std::string& keyArg, const std::string& pubArg, const std::string& option) {
  auto secret = utl::readPrivateKey(keyArg, "");
  if (!secret) {
    return pp::Error(option + ": " + secret.error().message);
  }
  std::string pub = pubArg;
  if (pub.empty() && keyArg.size() > 4 && keyArg.compare(keyArg.size() - 4, 4, ".key") == 0) {
    pub = keyArg.substr(0, keyArg.size() - 4) + ".pub";
  }
  if (pub.empty()) {
    return pp::Error(option + ": give its public key too (--pub), or a .key file with its .pub beside it");
  }
  auto publicKey = publicKeyArg(pub, option);
  if (!publicKey) {
    return publicKey.error();
  }
  return KeyPair{secret.value(), publicKey.value()};
}

pp::Roe<std::string> accountIdArg(const std::string& arg, const std::string& option) {
  const std::string id = utl::hexDecode(trimmed(arg));
  if (id.size() == 32) {
    return id;
  }
  auto key = publicKeyArg(arg, option);
  if (!key) {
    return pp::Error(option + " " + arg + ": not an Account ID (32 bytes in hex) or a public key");
  }
  return utl::accountIdOf(key.value());
}

pp::Roe<prog::owned::Ids> idsArg(const std::string& spec) {
  std::vector<std::string> f;
  std::stringstream in(spec);
  for (std::string field; std::getline(in, field, ':');) {
    f.push_back(field);
  }
  prog::owned::Ids ids;
  if (f.size() == 2 && f[0] == "claim") {
    auto id = accountIdArg(f[1], "claim");
    if (!id) {
      return id.error();
    }
    ids.kind = prog::Leaf::KIND_CLAIM;
    ids.accountId = id.value();
    return ids;
  }
  if (f.size() == 4 && f[0] == "hold") {
    auto payer = accountIdArg(f[1], "hold payer");
    auto payee = accountIdArg(f[2], "hold payee");
    if (!payer || !payee) {
      return !payer ? payer.error() : payee.error();
    }
    ids.kind = prog::Leaf::KIND_HOLD;
    ids.payerId = payer.value();
    ids.accountId = payee.value();
    try {
      ids.expirySlot = std::stoull(f[3]);
    } catch (const std::exception&) {
      return pp::Error("a hold's expiry slot is a number: " + f[3]);
    }
    return ids;
  }
  return pp::Error("ids are claim:ACCOUNT_ID or hold:PAYER:PAYEE:EXPIRY_SLOT, not " + spec);
}

std::string idsSpec(const prog::owned::Ids& ids) {
  if (ids.kind == prog::Leaf::KIND_HOLD) {
    return "hold:" + utl::hexEncode(ids.payerId) + ":" + utl::hexEncode(ids.accountId) + ":" +
           std::to_string(ids.expirySlot);
  }
  return "claim:" + utl::hexEncode(ids.accountId);
}

pp::Roe<prog::bond::Named> namedArg(const std::string& spec) {
  std::vector<std::string> f;
  std::stringstream in(spec);
  for (std::string field; std::getline(in, field, ',');) {
    f.push_back(trimmed(field));
  }
  if (f.size() != 5) {
    return pp::Error("what a statement names is KEY,AMOUNT,DEBITED,LAST_AUTH,OTHER, not " + spec);
  }
  auto key = hexArg(f[0], 0, "key");
  auto lastAuth = hexArg(f[3], 32, "last auth");
  auto other = hexArg(f[4], 32, "other");
  if (!key || !lastAuth || !other) {
    return pp::Error("what a statement names is KEY,AMOUNT,DEBITED,LAST_AUTH,OTHER (hex), not " + spec);
  }
  prog::bond::Named n;
  n.key = key.value();
  try {
    n.amount = std::stoull(f[1]);
    n.debited = std::stoull(f[2]);
  } catch (const std::exception&) {
    return pp::Error("an amount and a debited are numbers: " + spec);
  }
  n.lastAuth = lastAuth.value();
  n.other = other.value();
  return n;
}

pp::Roe<prog::Tree> OwnedLeafFile::creditTree() const {
  auto tree = prog::owned::creditList(credits);
  if (!tree) {
    return pp::Error("its credits: " + tree.error().message);
  }
  return tree.value();
}

pp::Roe<prog::Leaf> OwnedLeafFile::leaf() const {
  auto credited = creditTree();
  if (!credited) {
    return credited.error();
  }
  const prog::Leaf made{
      key(), prog::owned::contentHash(debited, lastAuth, creditedBefore, credited.value().root().hash, content),
      amount};
  if (auto ok = made.check(); !ok) {
    return pp::Error(ok.error().message);
  }
  return made;
}

pp::Roe<prog::bond::OpenedLeaf> OwnedLeafFile::opened(const prog::Tree& tree, uint64_t period) const {
  auto credited = creditTree();
  if (!credited) {
    return credited.error();
  }
  const auto index = indexOf(tree, key());
  if (!index) {
    return pp::Error("the tree has no such leaf");
  }
  prog::bond::OpenedLeaf l;
  l.period = period;
  l.key = key();
  l.amount = amount;
  l.debited = debited;
  l.lastAuth = lastAuth;
  l.creditedBefore = creditedBefore;
  l.credits = prog::owned::openingOf(credited.value());
  l.content = content;
  l.path = tree.path(*index);
  return l;
}

std::string OwnedLeafFile::json() const {
  Object root;
  root.set("format", kOwnedLeafFormat);
  root.setJsonUInt("version", 1);
  root.set("ids", idsSpec(ids));
  if (!state.empty()) {
    root.set("state", utl::hexEncode(state));
  }
  root.set("salt", utl::hexEncode(salt));
  root.set("key", utl::hexEncode(key()));
  root.setJsonUInt("amount", amount);
  root.setJsonUInt("debited", debited);
  root.set("lastAuth", utl::hexEncode(lastAuth));
  root.setJsonUInt("creditedBefore", creditedBefore);
  std::vector<Value> list;
  for (const auto& [id, credited] : credits) {
    auto entry = std::make_shared<Object>();
    entry->set("id", utl::hexEncode(id));
    entry->setJsonUInt("amount", credited);
    list.emplace_back(std::move(entry));
  }
  root.set("credits", Object::array(std::move(list)));
  root.set("content", utl::hexEncode(content));
  return pp::common::io::objectToJsonString(root, 2) + "\n";
}

pp::Roe<OwnedLeafFile> OwnedLeafFile::read(const std::string& path) {
  auto root = readFormatted(path, kOwnedLeafFormat, "an owned-leaf file (pp-client program owner leaf writes one)");
  if (!root) {
    return root.error();
  }
  const Object& o = root.value();
  OwnedLeafFile f;
  auto ids = idsArg(o.getString("ids").value_or(""));
  if (!ids) {
    return pp::Error(path + ": " + ids.error().message);
  }
  f.ids = ids.value();
  if (o.getString("state")) {
    auto state = hexField(o, "state", 32, path);
    if (!state) {
      return state.error();
    }
    f.state = state.value();
    f.salt = prog::owned::saltOf(f.state);
  } else {
    auto salt = hexField(o, "salt", 32, path);
    if (!salt) {
      return salt.error();
    }
    f.salt = salt.value();
  }
  auto lastAuth = hexField(o, "lastAuth", 32, path);
  auto content = hexField(o, "content", 32, path);
  if (!lastAuth || !content) {
    return !lastAuth ? lastAuth.error() : content.error();
  }
  f.lastAuth = lastAuth.value();
  f.content = content.value();
  f.amount = static_cast<uint64_t>(o.getNonNegInt("amount").value_or(0));
  f.debited = static_cast<uint64_t>(o.getNonNegInt("debited").value_or(0));
  f.creditedBefore = static_cast<uint64_t>(o.getNonNegInt("creditedBefore").value_or(0));
  if (const auto* array = o.getArray("credits")) {
    for (const auto& value : array->elements) {
      const Object* entry = pp::common::asObject(value);
      if (!entry) {
        return pp::Error(path + ": a credit is not an object");
      }
      auto id = hexField(*entry, "id", 33, path);
      if (!id) {
        return id.error();
      }
      f.credits.emplace_back(id.value(), static_cast<uint64_t>(entry->getNonNegInt("amount").value_or(0)));
    }
  }
  if (auto key = o.getString("key"); key && *key != utl::hexEncode(f.key())) {
    return pp::Error(path + ": its ids and salt do not make the key it names");
  }
  return f;
}

std::string ownerSayJson(const prog::challenge::OwnerProof& say) {
  Object root;
  root.set("format", kOwnerSayFormat);
  root.setJsonUInt("version", 1);
  root.set("authorization", utl::hexEncode(say.authorization.encode()));
  root.set("authorizationId", utl::hexEncode(say.authorization.id()));
  root.set("publicKey", utl::hexEncode(say.publicKey));
  root.set("salt", utl::hexEncode(say.salt));
  root.set("ids", idsSpec(say.ids));
  return pp::common::io::objectToJsonString(root, 2) + "\n";
}

pp::Roe<prog::challenge::OwnerProof> readOwnerSay(const std::string& path) {
  auto root = readFormatted(path, kOwnerSayFormat, "an owner's say (pp-client program owner authorize writes one)");
  if (!root) {
    return root.error();
  }
  const Object& o = root.value();
  prog::challenge::OwnerProof say;
  auto auth = prog::Authorization::decode(utl::hexDecode(o.getString("authorization").value_or("")));
  if (!auth) {
    return pp::Error(path + ": its authorization does not read: " + auth.error().message);
  }
  say.authorization = auth.value();
  auto key = hexField(o, "publicKey", utl::kMlDsaPublicKeyBytes, path);
  auto salt = hexField(o, "salt", 32, path);
  auto ids = idsArg(o.getString("ids").value_or(""));
  if (!key || !salt || !ids) {
    return !key ? key.error() : (!salt ? salt.error() : pp::Error(path + ": " + ids.error().message));
  }
  say.publicKey = key.value();
  say.salt = salt.value();
  say.ids = ids.value();
  return say;
}

pp::Roe<std::string> readHexFile(const std::string& path) {
  auto text = readText(path);
  if (!text) {
    return text.error();
  }
  const std::string bytes = utl::hexDecode(trimmed(text.value()));
  if (bytes.empty()) {
    return pp::Error(path + ": no bytes in hex");
  }
  return bytes;
}

pp::Roe<uint64_t> bondIdFor(const prog::series::Terms& terms, uint64_t owner, uint64_t requested) {
  if (terms.owner != owner) {
    return pp::Error("the series is account " + std::to_string(terms.owner) + "'s, not the bond's owner's");
  }
  if (terms.bond == 0) {
    return pp::Error("the series names no bond");
  }
  if (requested != 0 && requested != terms.bond) {
    return pp::Error("the series names bond " + std::to_string(terms.bond) + ", not " + std::to_string(requested));
  }
  return terms.bond;
}

std::vector<prog::Node> shardNodes(const prog::Tree& tree, uint8_t shardDepth) {
  if (tree.depth() <= shardDepth) {
    return {};
  }
  return tree.level(shardDepth);
}

} // namespace program_files
