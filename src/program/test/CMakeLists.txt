include(GoogleTest)

# The registry and a program behind a host made in the test: no chain, no ledger on disk.
add_executable(test_program test_program.cpp)
target_link_libraries(test_program PRIVATE pp_program GTest::gtest_main)
gtest_discover_tests(test_program)
