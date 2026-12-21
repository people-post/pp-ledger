# Programs (projects/programs): what a program is to the ledger, the host functions it reaches the ledger through,
# and the programs a node can run. It links the stored formats only, never the chain: the chain runs programs
# (src/chain: ProgramEngine, ProgramTxHandler), and a program reaches nothing but `program::Host`.
add_library(pp_program STATIC
    Bond.cpp
    Bytes.cpp
    Challenge.cpp
    Distribution.cpp
    Owner.cpp
    Program.cpp
    Series.cpp
    Statement.cpp
    Tree.cpp
    Vault.cpp
)
target_include_directories(pp_program PUBLIC $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>)
target_link_libraries(pp_program PUBLIC pp_ledger_common pp_ledger)

if(PP_LEDGER_BUILD_TESTS)
  add_subdirectory(test)
endif()
