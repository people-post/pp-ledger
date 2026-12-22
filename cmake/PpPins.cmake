# pp-ledger's pin list: the repositories it builds against, at one release tag each (pp-specs cpp-source-layout
# CS016). A build that pinned one of these first keeps its own tag; -D<PREFIX>_GIT_TAG=… overrides one tag,
# -D<PREFIX>_SOURCE_DIR=… one repository's source, -DPP_SIBLINGS_DIR=.. all of them.

include(PpFetchPin)

#      repo                 tag             used by
pp_pin(pp-cpp-common        TAG v1.14.1)    # the runtime, Value / Meta / JSON, logging, Roe, serialization; tests: pp_fuzz_target (CS027)
pp_pin(pp-cpp-crypto        TAG v2.1.2)     # sodium, ML-KEM / ML-DSA, SHA-256
pp_pin(pp-cpp-amp           TAG v9.9.1)     # the Amp links the RPC runs on (docs/contracts/AMP_TRANSPORT.md)
pp_pin(pp-cpp-core          TAG v7.4.1)     # apps: the card alone, and pp-http's HTTP (cmake/PpCppCore.cmake)
pp_pin(pp-cpp-third-party   TAG v1.2.1)     # tests: googletest
