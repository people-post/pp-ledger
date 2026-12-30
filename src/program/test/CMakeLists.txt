include(GoogleTest)

# The registry and a program behind a host made in the test: no chain, no ledger on disk.
add_executable(test_program test_program.cpp)
target_link_libraries(test_program PRIVATE pp_program GTest::gtest_main)
gtest_discover_tests(test_program)

# The shared formats (statements, leaves, the tree) and the series, each run alone.
add_executable(test_program_formats test_formats.cpp)
target_link_libraries(test_program_formats PRIVATE pp_program_formats GTest::gtest_main)
gtest_discover_tests(test_program_formats)

add_executable(test_series test_series.cpp)
target_link_libraries(test_series PRIVATE pp_program GTest::gtest_main)
gtest_discover_tests(test_series)

# The bond, the challenge and the distribution, run together without a chain (TestWorld.h).
add_executable(test_bond test_bond.cpp)
target_link_libraries(test_bond PRIVATE pp_program GTest::gtest_main)
gtest_discover_tests(test_bond)

add_executable(test_owner test_owner.cpp)
target_link_libraries(test_owner PRIVATE pp_program_formats GTest::gtest_main)
gtest_discover_tests(test_owner)

# The vault with its series and bond, without a chain (TestWorld.h).
add_executable(test_vault test_vault.cpp)
target_link_libraries(test_vault PRIVATE pp_program GTest::gtest_main)
gtest_discover_tests(test_vault)

# What each program shows a person: every amount through the caller's text, with its token.
add_executable(test_program_describe test_describe.cpp)
target_link_libraries(test_program_describe PRIVATE pp_program GTest::gtest_main)
gtest_discover_tests(test_program_describe)
