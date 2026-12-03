#ifndef PP_LEDGER_TX_ERROR_H
#define PP_LEDGER_TX_ERROR_H

#include "common/ResultOrError.hpp"

namespace pp::ledger::chain_tx {

struct TxError : RoeErrorBase {
  using RoeErrorBase::RoeErrorBase;
};

template <typename T>
using Roe = ResultOrError<T, TxError>;

} // namespace pp::ledger::chain_tx

#endif
