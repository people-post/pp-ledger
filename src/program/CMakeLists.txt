# Programs (projects/programs): what a program is to the ledger, the host functions it reaches the ledger through,
# and the programs a node can run. It links the stored formats only, never the chain: the chain runs programs
# (src/chain: ProgramEngine, ProgramTxHandler), and a program reaches nothing but `program::Host`.
#
# The shared formats (PROGRAMS § 8) are their own library: statements, leaves and sum trees, owned leaves and their
# owners' bytes. A service that commits to the ledger builds on them without the programs or the chain, so they link
# common alone, and check_includes holds them to their own headers.
add_library(pp_program_formats STATIC
    Bytes.cpp
    Owner.cpp
    Statement.cpp
    Tree.cpp
)
target_include_directories(pp_program_formats PUBLIC $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>)
target_link_libraries(pp_program_formats PUBLIC pp_ledger_common)

add_library(pp_program STATIC
    Bond.cpp
    Challenge.cpp
    Distribution.cpp
    Program.cpp
    Series.cpp
    Vault.cpp
)
target_include_directories(pp_program PUBLIC $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>)
target_link_libraries(pp_program PUBLIC pp_program_formats pp_ledger_common pp_ledger)

if(PP_LEDGER_BUILD_TESTS)
  add_subdirectory(test)
  add_subdirectory(fuzz)
endif()
