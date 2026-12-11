# Third-party dependencies

Nothing is vendored here any more. The one copy pp-ledger keeps is CLI11, under `src/cli/`, built only
with the apps (`PP_LEDGER_BUILD_APPS`).

The rest are pinned in `cmake/PpPins.cmake`: googletest (v1.14.0) comes from pp-cpp-third-party with the
tests, cpp-httplib from pp-cpp-core (`pp::http`) with pp-http, and libsodium and the PQ natives from
pp-cpp-crypto.
