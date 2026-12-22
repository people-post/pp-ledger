# Fuzz targets of the meta a transaction carries, as the chain's handlers read it (pp-specs cpp-source-layout CS027), built by
# pp-cpp-common's pp_fuzz_target() (its docs/FUZZ.md): with -DPP_FUZZ=ON (clang) libFuzzer runs each from a fixed
# seed; in every other build each replays its seeds as a test. docs/ops/FUZZ.md lists the decoders and their targets.

if(NOT COMMAND pp_fuzz_target)
  message(FATAL_ERROR "pp-ledger's fuzz targets need pp_fuzz_target() from pp-cpp-common >= v1.14.0")
endif()

foreach(_target IN ITEMS tx_meta)
  pp_fuzz_target(pp_ledger_fuzz_${_target}
    SOURCES ${_target}_fuzz.cpp
    LINK pp_chain
    SEEDS seeds/${_target})
endforeach()

# The seeds, made from code: a format change fails this test until they are made again (testing/FuzzSeeds.h).
include(GoogleTest)
add_executable(test_fuzz_seeds_chain seeds_test.cpp)
target_link_libraries(test_fuzz_seeds_chain PRIVATE pp_chain pp_testing GTest::gtest_main)
target_compile_definitions(test_fuzz_seeds_chain PRIVATE PP_LEDGER_FUZZ_SEEDS="${CMAKE_CURRENT_SOURCE_DIR}/seeds")
gtest_discover_tests(test_fuzz_seeds_chain)
