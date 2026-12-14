# Operation files (docs/contracts/OPERATION_FILE.md): no network code — an offline signer links this
# library alone.
add_library(pp_operation STATIC
    Operation.cpp
    KeyBackup.cpp
)
target_include_directories(pp_operation PUBLIC $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>)
target_link_libraries(pp_operation PUBLIC pp_chain_types pp_program pp_ledger pp_ledger_common)

if(PP_LEDGER_BUILD_TESTS)
    add_subdirectory(test)
endif()
