# pp-cpp-common, pp-cpp-crypto and pp-cpp-amp at the pins in cmake/PpPins.cmake, or local checkouts
# (PP_CPP_<NAME>_SOURCE_DIR, PP_SIBLINGS_DIR). A build that already has their targets keeps its own, and a build that
# pinned them first keeps its tags (pp-specs cpp-source-layout CS016). There is no implicit sibling fallback: ../<repo>
# is another project's root when this repository is nested, and a stale checkout must not build silently.

# By path: a consumer's own PpPins on the module path is not this one.
include("${PP_LEDGER_SOURCE_ROOT}/cmake/PpPins.cmake")

if(NOT TARGET pp_common)
  pp_pin_make_available(pp-cpp-common)
endif()
if(NOT TARGET pp_crypto)
  pp_pin_make_available(pp-cpp-crypto)
endif()
if(NOT TARGET pp_amp_l1)
  pp_pin_make_available(pp-cpp-amp)
endif()

if(NOT TARGET pp_common)
  message(FATAL_ERROR "pp-ledger requires target pp_common (pp-cpp-common)")
endif()
foreach(_pp_needed pp_crypto sodium mldsa_native mlkem_native)
  if(NOT TARGET ${_pp_needed})
    message(FATAL_ERROR "pp-ledger requires target ${_pp_needed} (pp-cpp-crypto)")
  endif()
endforeach()
foreach(_pp_needed pp_amp_l1 pp_amp_l2 pp_amp_l3 pp_amp_link)
  if(NOT TARGET ${_pp_needed})
    message(FATAL_ERROR "pp-ledger requires target ${_pp_needed} (pp-cpp-amp)")
  endif()
endforeach()
