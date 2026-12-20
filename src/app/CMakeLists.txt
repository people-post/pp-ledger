# Keep historical artifact path: build/app/<binary>
set(PP_APP_OUTPUT_DIR "${PROJECT_BINARY_DIR}/app")

# pp-client's shared files (.ppcard, .ppcert, .ppop's checks): pp-cpp-core's card alone (cmake/PpCppCore.cmake).
add_library(pp_client_cards STATIC
    ClientCards.cpp
    ClientCards.h
)
target_link_libraries(pp_client_cards PUBLIC
    pp_ledger_common
    pp_ledger
    pp_chain
    pp_operation
    pp_core_people_card
)

# pp-client program's files (statement, tree, owned-leaf and owner's-say files) and the arguments naming program bytes.
add_library(pp_client_program_files STATIC
    ProgramFiles.cpp
    ProgramFiles.h
)
target_link_libraries(pp_client_program_files PUBLIC
    pp_ledger_common
    pp_program
)

# Client executable
add_executable(pp-client
    client.cpp
    ClientOp.cpp
    ClientOp.h
    ClientProgram.cpp
    ClientProgram.h
)

target_link_libraries(pp-client PRIVATE
    pp_ledger_common
    pp_client
    pp_ledger
    pp_chain
    pp_operation
    pp_client_cards
    pp_client_program_files
    CLI11::CLI11
)
set_target_properties(pp-client PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PP_APP_OUTPUT_DIR}")

# Beacon executable
add_executable(pp-beacon
    beacon.cpp
)

target_link_libraries(pp-beacon PRIVATE
    pp_ledger_common
    pp_server
    CLI11::CLI11
)
set_target_properties(pp-beacon PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PP_APP_OUTPUT_DIR}")

# Relay executable
add_executable(pp-relay
    relay.cpp
)

target_link_libraries(pp-relay PRIVATE
    pp_ledger_common
    pp_server
    CLI11::CLI11
)
set_target_properties(pp-relay PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PP_APP_OUTPUT_DIR}")

# Miner executable
add_executable(pp-miner
    miner.cpp
)

target_link_libraries(pp-miner PRIVATE
    pp_ledger_common
    pp_server
    CLI11::CLI11
)
set_target_properties(pp-miner PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PP_APP_OUTPUT_DIR}")

# HTTP API server (client interfaces over HTTP): pp-cpp-core's pp::http, cmake/PpCppCore.cmake
if(PP_LEDGER_BUILD_HTTP)
  add_executable(pp-http
      http.cpp
      http_chain.cpp
  )

  target_include_directories(pp-http PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
  target_link_libraries(pp-http PRIVATE
      pp_ledger_common
      pp_client
      pp_ledger
      pp_chain
      pp::http
      CLI11::CLI11
  )
  set_target_properties(pp-http PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PP_APP_OUTPUT_DIR}")
endif()

if(PP_LEDGER_BUILD_TESTS)
  add_subdirectory(test)
endif()
