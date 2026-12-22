# Fuzz targets of the programs' decoders of a caller's bytes (pp-specs cpp-source-layout CS027), built by
# pp-cpp-common's pp_fuzz_target() (its docs/FUZZ.md): with -DPP_FUZZ=ON (clang) libFuzzer runs each from a fixed
# seed; in every other build each replays its seeds as a test. docs/ops/FUZZ.md lists the decoders and their targets.

if(NOT COMMAND pp_fuzz_target)
  message(FATAL_ERROR "pp-ledger's fuzz targets need pp_fuzz_target() from pp-cpp-common >= v1.14.0")
endif()

# The shared formats link common alone, as their library does.
pp_fuzz_target(pp_ledger_fuzz_formats SOURCES formats_fuzz.cpp LINK pp_program_formats SEEDS seeds/formats)
pp_fuzz_target(pp_ledger_fuzz_programs SOURCES programs_fuzz.cpp LINK pp_program SEEDS seeds/programs)

# The seeds, made from code: a format change fails this test until they are made again (testing/FuzzSeeds.h).
include(GoogleTest)
add_executable(test_fuzz_seeds_program seeds_test.cpp)
target_link_libraries(test_fuzz_seeds_program PRIVATE pp_program pp_testing GTest::gtest_main)
target_compile_definitions(test_fuzz_seeds_program PRIVATE PP_LEDGER_FUZZ_SEEDS="${CMAKE_CURRENT_SOURCE_DIR}/seeds")
gtest_discover_tests(test_fuzz_seeds_program)
