# The network card (docs/contracts/NETWORK_CARD.md).
add_executable(test_network_card test_network_card.cpp)
target_link_libraries(test_network_card PRIVATE pp_client GTest::gtest_main)
gtest_discover_tests(test_network_card)
