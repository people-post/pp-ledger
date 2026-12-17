# The network card (docs/contracts/NETWORK_CARD.md).
add_executable(test_network_card test_network_card.cpp)
target_link_libraries(test_network_card PRIVATE pp_client GTest::gtest_main)
gtest_discover_tests(test_network_card)

# TX_TO_ACCOUNT's two versions on the wire (projects/account-watch AW001, AW004).
add_executable(test_transfers_to test_transfers_to.cpp)
target_link_libraries(test_transfers_to PRIVATE pp_client GTest::gtest_main)
gtest_discover_tests(test_transfers_to)
