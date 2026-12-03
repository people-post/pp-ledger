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

add_subdirectory(cli)
add_subdirectory(common)
add_subdirectory(consensus)
add_subdirectory(network)
add_subdirectory(client)
add_subdirectory(ledger)
add_subdirectory(chain)
add_subdirectory(operation)
add_subdirectory(server)

# cpp-httplib: pp-http only. Nodes never link an HTTP library (docs/architecture/SERVER.md).
if(PP_LEDGER_BUILD_HTTP)
  add_subdirectory(http)
endif()

if(PP_LEDGER_BUILD_APPS)
  add_subdirectory(app)
endif()
