# The build's identity header (cmake/GenBuildInfo.cmake), regenerated at every build. A node reports it on HEALTH;
# pp-http renders it as pp_ledger_build_info. Link pp_ledger_build_info to include `generated/BuildInfo.h` (written by
# the build, never in the tree: scripts/check/check_includes.sh takes `generated/` as such).
set(PP_LEDGER_BUILD_INFO_DIR "${CMAKE_CURRENT_BINARY_DIR}/pp-ledger-build")
add_custom_target(pp_ledger_build_info_gen
  COMMAND ${CMAKE_COMMAND} -DOUT=${PP_LEDGER_BUILD_INFO_DIR}/generated/BuildInfo.h -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
          -DVERSION=${PROJECT_VERSION} -P ${PROJECT_SOURCE_DIR}/cmake/GenBuildInfo.cmake
  BYPRODUCTS ${PP_LEDGER_BUILD_INFO_DIR}/generated/BuildInfo.h
  COMMENT "pp-ledger build identity"
  VERBATIM)
add_library(pp_ledger_build_info INTERFACE)
target_include_directories(pp_ledger_build_info INTERFACE $<BUILD_INTERFACE:${PP_LEDGER_BUILD_INFO_DIR}>)
add_dependencies(pp_ledger_build_info pp_ledger_build_info_gen)
