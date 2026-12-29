# Root CMake options and library layout for pp-ledger.

cmake_minimum_required(VERSION 3.24)

project(pp-ledger VERSION 2.0.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Added by another project (FetchContent / add_subdirectory / pp_pin_make_available): the libraries only, by default.
# Apps, tests and warnings as errors are this repository's own CI's (pp-specs cpp-source-layout CS013, CS014):
# docs/architecture/PLATFORM_INTEGRATION.md § pp-ledger library shape.
option(PP_LEDGER_BUILD_APPS "Build pp-beacon, pp-miner, pp-client, pp-relay" ${PROJECT_IS_TOP_LEVEL})
option(PP_LEDGER_BUILD_HTTP "Build HTTP API server (pp-http)" OFF)
option(PP_LEDGER_BUILD_TESTS "Build the testing tree" ${PROJECT_IS_TOP_LEVEL})
# The in-process test chain (pp::ledger_test_chain, projects/test-chain): a test helper for this repository's tests
# and a consumer's, never for a product. On with this repository's own tests.
option(PP_LEDGER_BUILD_TEST_CHAIN "Build the in-process test chain (pp::ledger_test_chain)" ${PP_LEDGER_BUILD_TESTS})
# Compiler warnings fail the build at the top level (CI), and inside another project only when its root asks for it
# with the shared PP_WARNINGS_AS_ERRORS. GCC 12 (Debian 12) builds with it on: its one false warning (GCC bug 105651)
# is off for GCC before 13 (src/CMakeLists.txt), and CI builds and tests with it (the gcc12 job).
if(DEFINED PP_WARNINGS_AS_ERRORS)
  set(_pp_ledger_werror_default ${PP_WARNINGS_AS_ERRORS})
else()
  set(_pp_ledger_werror_default ${PROJECT_IS_TOP_LEVEL})
endif()
option(PP_LEDGER_WARNINGS_AS_ERRORS "Treat compiler warnings as errors for pp-ledger's targets"
       ${_pp_ledger_werror_default})

list(APPEND CMAKE_MODULE_PATH "${PROJECT_SOURCE_DIR}/cmake")
set(PP_LEDGER_SOURCE_ROOT "${PROJECT_SOURCE_DIR}")
include(PpLedgerDeps)

if(PP_LEDGER_BUILD_TESTS)
  enable_testing()
  # Tests are listed when ctest starts, one binary after another, not after each link: CMake 4.4.0's
  # post-build listing gives every test binary of a directory one JSON file, and a parallel build
  # races on it (an empty file: "Syntax error: value, object or array expected").
  set(CMAKE_GTEST_DISCOVER_TESTS_DISCOVERY_MODE PRE_TEST)
  # googletest is pp-cpp-third-party's (CS020); a build that already has one keeps it (CS015).
  # Its googletest module alone (pp-cpp-third-party v1.1.0+): another module may have fetched the repository already.
  if(NOT TARGET GTest::gtest)
    pp_pin_make_available(pp-cpp-third-party FILES_ONLY)
    pp_pin_source_dir(pp-cpp-third-party _pp_ledger_third_party)
    include("${_pp_ledger_third_party}/cmake/PpThirdPartyGoogletest.cmake")
  endif()
endif()

# pp-client's cards (.ppcard, .ppcert): pp-cpp-core's card alone, apps only.
if(PP_LEDGER_BUILD_APPS)
  include(PpCppCore)
endif()
include(PpLedgerBuildInfo)

set(PP_SRC_DIR "${PROJECT_SOURCE_DIR}/src")

add_subdirectory(src)

include(PpLedgerTargets)
pp_ledger_define_aliases()
