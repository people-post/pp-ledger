include(GoogleTest)

add_executable(test_test_chain test_test_chain.cpp test_client_finality.cpp test_client_checked_reads.cpp
               test_beacon_key_change.cpp)
target_link_libraries(test_test_chain PRIVATE pp_ledger_test_chain pp_operation pp_program GTest::gtest_main)
gtest_discover_tests(test_test_chain PROPERTIES TIMEOUT 300)
