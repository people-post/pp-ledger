# Fuzz targets of what a node reads from any peer: a request and its payload, equivocation evidence (pp-specs cpp-source-layout CS027), built by
# pp-cpp-common's pp_fuzz_target() (its docs/FUZZ.md): with -DPP_FUZZ=ON (clang) libFuzzer runs each from a fixed
# seed; in every other build each replays its seeds as a test. docs/ops/FUZZ.md lists the decoders and their targets.

if(NOT COMMAND pp_fuzz_target)
  message(FATAL_ERROR "pp-ledger's fuzz targets need pp_fuzz_target() from pp-cpp-common >= v1.14.0")
endif()

foreach(_target IN ITEMS request equivocation reply)
  pp_fuzz_target(pp_ledger_fuzz_${_target}
    SOURCES ${_target}_fuzz.cpp
    LINK pp_client
    SEEDS seeds/${_target})
endforeach()

# The seeds, made from code: a format change fails this test until they are made again (testing/FuzzSeeds.h).
include(GoogleTest)
add_executable(test_fuzz_seeds_client seeds_test.cpp)
target_link_libraries(test_fuzz_seeds_client PRIVATE pp_client pp_testing GTest::gtest_main)
target_compile_definitions(test_fuzz_seeds_client PRIVATE PP_LEDGER_FUZZ_SEEDS="${CMAKE_CURRENT_SOURCE_DIR}/seeds")
gtest_discover_tests(test_fuzz_seeds_client)
