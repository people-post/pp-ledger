// Each built-in program's decoders of a caller's bytes (its parameters, terms and call arguments), in the order the
// programs target's first byte picks them. The target and its seeds read this list, so a decoder added here is fuzzed
// and seeded.

#pragma once

#include "ledger/program/Bond.h"
#include "ledger/program/Challenge.h"
#include "ledger/program/Distribution.h"
#include "ledger/program/Series.h"
#include "ledger/program/Vault.h"
#include "testing/FuzzDecoders.h"

#include <array>
#include <string_view>

namespace pp::ledger::fuzz {

namespace pr = pp::ledger::program;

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
