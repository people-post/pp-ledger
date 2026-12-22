// The programs' decoders of bytes a caller writes, in the order the fuzz targets' first byte picks them: the shared
// formats (pp_program_formats) and each built-in program's parameters, terms and call arguments. The targets and their
// seeds read these lists, so a decoder added here is fuzzed and seeded.

#pragma once

#include "ledger/program/Bond.h"
#include "ledger/program/Challenge.h"
#include "ledger/program/Distribution.h"
#include "ledger/program/Owner.h"
#include "ledger/program/Series.h"
#include "ledger/program/Statement.h"
#include "ledger/program/Tree.h"
#include "ledger/program/Vault.h"

#include <array>
#include <cstddef>
#include <string_view>

namespace pp::ledger::fuzz {

template <typename... T>
struct Decoders {
  static constexpr size_t size = sizeof...(T);

  /** Calls f.template operator()<T>(index) for each decoder. */
  template <typename F>
  static void each(F&& f) {
    size_t index = 0;
    (f.template operator()<T>(index++), ...);
  }

  /** Calls f.template operator()<T>() for the decoder `pick` names (mod size). */
  template <typename F>
  static void pick(size_t pick, F&& f) {
    const size_t want = pick % size;
    size_t index = 0;
    ((index++ == want ? f.template operator()<T>() : void()), ...);
  }
};

namespace pr = pp::ledger::program;

/** The shared formats: what a caller and a service sign and prove with. */
using FormatDecoders = Decoders<pr::Authorization, pr::owned::ListOpening, pr::owned::Ids, pr::owned::PurposeOpening,
                                pr::owned::Consent, pr::Statement, pr::Path>;
inline constexpr std::array<std::string_view, FormatDecoders::size> kFormatNames = {
    "authorization", "list_opening", "ids", "purpose_opening", "consent", "statement", "path"};

/** Each program's parameters (a creation's), terms (an account's) and call arguments. */
using ProgramDecoders =
    Decoders<pr::series::Params, pr::series::Terms, pr::series::Commit, pr::series::Kept, pr::bond::Params,
             pr::bond::Terms, pr::bond::Slash, pr::bond::Settlement, pr::challenge::Params, pr::challenge::OwnerProof,
             pr::challenge::Opening, pr::challenge::Terms, pr::challenge::Answer, pr::distribution::Params,
             pr::distribution::Terms, pr::distribution::Claim, pr::vault::Params, pr::vault::Terms, pr::vault::Deposit,
             pr::vault::DepositArgs, pr::vault::Payout, pr::vault::WithdrawArgs, pr::vault::ReturnArgs,
             pr::vault::PayArgs, pr::vault::RedirectArgs, pr::vault::DrainArgs, pr::vault::RefundArgs>;
inline constexpr std::array<std::string_view, ProgramDecoders::size> kProgramNames = {
    "series_params",      "series_terms",        "series_commit",     "series_kept",         "bond_params",
    "bond_terms",         "bond_slash",          "bond_settlement",   "challenge_params",    "challenge_owner",
    "challenge_opening",  "challenge_terms",     "challenge_answer",  "distribution_params", "distribution_terms",
    "distribution_claim", "vault_params",        "vault_terms",       "vault_deposit",       "vault_deposit_args",
    "vault_payout",       "vault_withdraw_args", "vault_return_args", "vault_pay_args",      "vault_redirect_args",
    "vault_drain_args",   "vault_refund_args"};

} // namespace pp::ledger::fuzz
