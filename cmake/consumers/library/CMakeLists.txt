# A minimal project that adds pp-ledger the documented way (docs/architecture/PLATFORM_INTEGRATION.md § pp-ledger library
# shape), after its own googletest, as a project outside pp would (pp-specs cpp-source-layout CS019). CI configures and
# builds it; with -DPP_LEDGER_BUILD_TESTS=ON it also checks that pp-ledger's tests take this googletest instead of
# adding a second one.
#
#   cmake -S cmake/consumers/library -B build-consumer [-DPP_LEDGER_DIR=<checkout>]

cmake_minimum_required(VERSION 3.24)
project(pp_ledger_consumer LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# The consumer's own googletest, made available before pp-ledger.
include(FetchContent)
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
FetchContent_Declare(googletest GIT_REPOSITORY https://github.com/google/googletest.git GIT_TAG v1.14.0)
FetchContent_MakeAvailable(googletest)

get_filename_component(_default_dir "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(PP_LEDGER_DIR "${_default_dir}" CACHE PATH "The pp-ledger checkout to add")
add_subdirectory("${PP_LEDGER_DIR}" pp-ledger)

if(TARGET test_ledger AND NOT PP_LEDGER_BUILD_TESTS)
  message(FATAL_ERROR "pp-ledger added its tests inside another project's build")
endif()
foreach(_app pp-beacon pp-relay pp-miner pp-client pp-http)
  if(TARGET ${_app})
    message(FATAL_ERROR "pp-ledger added its app ${_app} inside another project's build")
  endif()
endforeach()
foreach(_dep_test pp_common_test pp_crypto_test pp_amp_link_test)
  if(TARGET ${_dep_test})
    message(FATAL_ERROR "a dependency of pp-ledger added its tests (${_dep_test}) inside another project's build")
  endif()
endforeach()

add_executable(pp_ledger_consumer main.cpp)
target_link_libraries(pp_ledger_consumer PRIVATE pp::client pp::server pp::operation)
