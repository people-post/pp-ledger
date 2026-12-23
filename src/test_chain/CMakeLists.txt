# The in-process test chain (projects/test-chain): a beacon's handlers and a miner on a clock the test
# moves. A test helper, never in a product: built with PP_LEDGER_BUILD_TEST_CHAIN only.
add_library(pp_ledger_test_chain STATIC
    TestChain.cpp
)
target_include_directories(pp_ledger_test_chain PUBLIC $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>)
target_link_libraries(pp_ledger_test_chain PUBLIC pp_client pp_ledger pp_ledger_common PRIVATE pp_server pp_operation)

if(PP_LEDGER_BUILD_TESTS)
    add_subdirectory(test)
endif()
