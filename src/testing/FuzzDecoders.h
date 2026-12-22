// A list of decoders a fuzz target picks from by its input's first byte, and its seeds test walks.

#pragma once

#include <cstddef>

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

} // namespace pp::ledger::fuzz
