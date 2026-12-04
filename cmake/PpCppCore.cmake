# Fetch people-post/pp-cpp-core's card (pp-specs programs/cards SC010): pp-client writes and reads `.ppcard` and
# `.ppcert` files with pp_core_people_card. Only its sources are fetched; its cmake/PpCoreCard.cmake adds the card and
# what it links on top of pp-cpp-common and pp-cpp-crypto, with no pp-cpp-amp or pp-cpp-mesh code, curl or OpenSSL.
# Apps only (the root includes it with PP_LEDGER_BUILD_APPS): the libraries an embedder takes never link it.
#
# Prefer a local sibling checkout when present. Override with PP_CPP_CORE_SOURCE_DIR.

include(FetchContent)

set(PP_CPP_CORE_SOURCE_DIR "" CACHE PATH
  "Optional local checkout of pp-cpp-core (overrides FetchContent)")
set(PP_CPP_CORE_GIT_REPOSITORY "https://github.com/people-post/pp-cpp-core.git"
  CACHE STRING "Git remote for pp-cpp-core")
set(PP_CPP_CORE_GIT_TAG "v2.3.0"
  CACHE STRING "Release tag on pp-cpp-core main (not a branch name)")

set(_pp_core_sibling "${PROJECT_SOURCE_DIR}/../pp-cpp-core")
if(PP_CPP_CORE_SOURCE_DIR)
  set(_pp_core_src "${PP_CPP_CORE_SOURCE_DIR}")
elseif(EXISTS "${_pp_core_sibling}/cmake/PpCoreCard.cmake")
  set(_pp_core_src "${_pp_core_sibling}")
  message(STATUS "pp-ledger: using sibling pp-cpp-core at ${_pp_core_src}")
else()
  # Sources only: no folder of it is built as a project (SOURCE_SUBDIR names none).
  FetchContent_Declare(
    pp_cpp_core
    GIT_REPOSITORY ${PP_CPP_CORE_GIT_REPOSITORY}
    GIT_TAG ${PP_CPP_CORE_GIT_TAG}
    SOURCE_SUBDIR "pp-ledger-takes-the-card-alone"
  )
  FetchContent_MakeAvailable(pp_cpp_core)
  set(_pp_core_src "${pp_cpp_core_SOURCE_DIR}")
endif()

if(NOT EXISTS "${_pp_core_src}/cmake/PpCoreCard.cmake")
  message(FATAL_ERROR "pp-cpp-core at ${_pp_core_src} has no cmake/PpCoreCard.cmake (v2.3.0 or later)")
endif()
# After this tree's cmake/: pp-cpp-core's own PpCpp*.cmake never replace ours.
list(APPEND CMAKE_MODULE_PATH "${_pp_core_src}/cmake")
set(PP_WARNINGS_AS_ERRORS ${PP_LEDGER_WARNINGS_AS_ERRORS})
include(PpCoreCard)
