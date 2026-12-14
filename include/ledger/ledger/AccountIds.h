#ifndef PP_LEDGER_ACCOUNT_IDS_H
#define PP_LEDGER_ACCOUNT_IDS_H

#include <cstdint>

namespace pp::ledger {

/**
 * Well-known ledger account ids, shared by the stored formats, the client's envelope validation and
 * AccountBuffer: in `ledger`, the lowest folder that names them.
 */
struct AccountIds {
  // System ids follow a token's life: minted (genesis), held (reserve), spent
  // on new issued accounts (registrar), collected (fee, recycle).
  constexpr static uint64_t ID_GENESIS = 0;
  constexpr static uint64_t ID_RESERVE = 1;
  constexpr static uint64_t ID_REGISTRAR = 2;
  constexpr static uint64_t ID_FEE = 3;
  constexpr static uint64_t ID_RECYCLE = 4;

  /**
   * Account id ranges:
   *   [0, ID_FIRST_ISSUED)              system accounts — protocol-owned, created only in
   *                                     the genesis block; never terminated, renew fee-free;
   *                                     [ID_FIRST_PROGRAM, ID_FIRST_ISSUED) are built-in
   *                                     programs' ids, which have no account
   *   [ID_FIRST_ISSUED, ID_FIRST_USER)  issued accounts — created by the registrar after
   *                                     genesis (e.g. token issuers, genesis miners)
   *   [ID_FIRST_USER, ID_LIMIT)         user accounts
   * Account ids stay below ID_LIMIT: the state tree's keys from there up are domains'
   * (projects/domains).
   */
  constexpr static uint64_t ID_FIRST_ISSUED = 1ULL << 20;

  /** User account ids are >= this value (~1e9). */
  constexpr static uint64_t ID_FIRST_USER = 1ULL << 30;

  /** Every account id is below this; state-tree keys from here up are domains' (projects/domains). */
  constexpr static uint64_t ID_LIMIT = 1ULL << 63;

  /**
   * Built-in program ids (projects/programs PG003): system ids with no account record, the program's
   * code being the node's. No rule creates an account there, so one never meets an account or a
   * token; system accounts stay below.
   */
  constexpr static uint64_t ID_FIRST_PROGRAM = 1ULL << 16;

  constexpr static bool isSystemAccount(uint64_t id) { return id < ID_FIRST_ISSUED; }
  constexpr static bool isBuiltInProgram(uint64_t id) { return id >= ID_FIRST_PROGRAM && id < ID_FIRST_ISSUED; }
  constexpr static bool isIssuedAccount(uint64_t id) { return id >= ID_FIRST_ISSUED && id < ID_FIRST_USER; }

  constexpr static uint64_t INITIAL_TOKEN_SUPPLY = 1ULL << 30;
};

} // namespace pp::ledger

#endif
