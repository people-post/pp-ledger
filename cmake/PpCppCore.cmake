# Two narrow parts of pp-cpp-core, each with nothing else of it. Only its sources are fetched (FILES_ONLY, at the pin in
# cmake/PpPins.cmake); its own modules add each part on top of pp-cpp-common and pp-cpp-crypto, with no pp-cpp-amp or
# mesh code, curl or OpenSSL. The apps' only (the root includes this with PP_LEDGER_BUILD_APPS): the libraries an
# embedder takes never link either.
#
# - The card (pp-specs programs/cards SC010): pp-client writes and reads `.ppcard` and `.ppcert` files with
#   pp_core_people_card.
# - HTTP (pp-specs cpp-source-layout CS020), with PP_LEDGER_BUILD_HTTP only: pp-http's server, pp::http (cpp-httplib
#   0.32 as pp forked it), plain HTTP. Nodes never serve or link HTTP (docs/architecture/SERVER.md).

pp_pin_make_available(pp-cpp-core FILES_ONLY)
pp_pin_source_dir(pp-cpp-core _pp_core_src)
foreach(_pp_core_module PpCoreCard PpCoreHttp)
  if(NOT EXISTS "${_pp_core_src}/cmake/${_pp_core_module}.cmake")
    message(FATAL_ERROR "pp-cpp-core at ${_pp_core_src} has no cmake/${_pp_core_module}.cmake (v5.2.0 or later)")
  endif()
endforeach()
# After this tree's cmake/: pp-cpp-core's own modules never replace ours.
list(APPEND CMAKE_MODULE_PATH "${_pp_core_src}/cmake")

if(NOT TARGET pp_core_people_card)
  set(PP_WARNINGS_AS_ERRORS ${PP_LEDGER_WARNINGS_AS_ERRORS})
  include(PpCoreCard)
endif()
if(PP_LEDGER_BUILD_HTTP AND NOT TARGET pp::http)
  include(PpCoreHttp)
endif()
