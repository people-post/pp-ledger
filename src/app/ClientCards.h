#pragma once
// pp-client's shared files (pp-specs contracts/sharing; programs/cards step 4), through pp-cpp-core's card alone:
// a key's `.ppcard`, signed by the key itself; reading a card for a person to check; the beacon certificate as a
// `.ppcert`; an operation file's envelope (`.ppop`, never a secret).

#include "ledger/ledger/Ledger.h"

#include "common/Error.h"

#include <cstdint>
#include <optional>
#include <string>

namespace pp::ledger::cards {

/** The roles a key card names (CARD.md § Roles): admin … producer, owner, operator. */
bool isRole(const std::string& role);

/**
 * A `.ppcard` named `name` holding `publicKey` (raw ML-DSA-65) as one `ledger-key` entry for `role`, signed with
 * `privateKey` (its pair) at `nowMs`. Refused when the name is not one a card carries (1 to 64 characters, no line
 * break), the role is unknown, or the keys are not a pair.
 */
pp::Roe<std::string> keyCardJson(const std::string& name, const std::string& role, const std::string& privateKey,
                                 const std::string& publicKey, int64_t nowMs);

/**
 * What a card file says, for a person: its name, each entry (a key's role and fingerprint, whether its holder signed
 * it), and each entry dropped with why. Refused as pp-cpp-core's reader refuses (no entry left, a secret, …). A
 * `messaging` entry carrying an account card is shown as one this tool cannot check.
 */
pp::Roe<std::string> describeCardFile(const std::string& text, int64_t nowMs);

/**
 * A signed T_BEACON_CERT record as a `.ppcert` file (kind `beacon-certificate`, FILES.md § The certificate file), its
 * note naming the network, generation and key. Refused for any other record, or one with no signature.
 */
pp::Roe<std::string> beaconCertificateFile(const Ledger::Record& record);

/**
 * The record a `.ppcert` `beacon-certificate` file holds. nullopt when `text` is not a certificate file (a packed
 * record, as mk-beacon-cert and sign-tx write); an error when it is one this tool cannot submit.
 */
std::optional<pp::Roe<Ledger::Record>> beaconCertificateFromFile(const std::string& text);

/**
 * An operation file's text passes the shared files' checks (FILES.md): a JSON object with `format` and `version`, and
 * no secret's field anywhere.
 */
pp::Roe<void> checkSharedFile(const std::string& text);

} // namespace pp::ledger::cards
