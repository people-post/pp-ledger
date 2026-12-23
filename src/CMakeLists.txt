# Source tree: libraries, servers, and apps.

if(MSVC)
  add_compile_options(/W4)
  if(PP_LEDGER_WARNINGS_AS_ERRORS)
    add_compile_options(/WX)
  endif()
else()
  add_compile_options(-Wall -Wextra)
  if(PP_LEDGER_WARNINGS_AS_ERRORS)
    add_compile_options(-Werror)
  endif()
endif()

# Private headers: src/<folder>/X.h, included as "<folder>/X.h" by this repo's targets only — a
# directory property, not a usage requirement, so an embedder sees include/ alone.
include_directories(${PROJECT_SOURCE_DIR}/src)

if(PP_LEDGER_BUILD_TESTS)
  add_subdirectory(testing)
endif()

# CLI11: the apps' only (pp-http included). A build that already has it keeps its own (pp-specs cpp-source-layout
# CS015).
if(PP_LEDGER_BUILD_APPS)
  if(NOT TARGET CLI11::CLI11 AND NOT TARGET CLI11)
    add_subdirectory(cli)
  elseif(NOT TARGET CLI11::CLI11)
    add_library(CLI11::CLI11 ALIAS CLI11)
  endif()
endif()
add_subdirectory(common)
add_subdirectory(consensus)
add_subdirectory(network)
add_subdirectory(client)
add_subdirectory(ledger)
add_subdirectory(program)
add_subdirectory(chain)
add_subdirectory(operation)
add_subdirectory(server)
if(PP_LEDGER_BUILD_TEST_CHAIN)
  add_subdirectory(test_chain)
endif()

if(PP_LEDGER_BUILD_APPS)
  add_subdirectory(app)
endif()
