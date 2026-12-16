# Third-party dependencies

Nothing is vendored here any more. The one copy pp-ledger keeps is CLI11 2.6.2, under `src/cli/` with upstream's
`LICENSE`, built only with the apps (`PP_LEDGER_BUILD_APPS`).

The rest are pinned in `cmake/PpPins.cmake`: googletest comes from pp-cpp-third-party with the tests, cpp-httplib from
pp-cpp-core (`pp::http`) with pp-http, and libsodium and the PQ natives from pp-cpp-crypto. Each of those repositories
lists what it carries in its own `THIRD_PARTY_NOTICES.md`.

What pp-ledger carries itself is listed in [`UPSTREAM.json`](../UPSTREAM.json) and, with its authors' licence texts,
in [`THIRD_PARTY_NOTICES.md`](../THIRD_PARTY_NOTICES.md); `scripts/check/check_third_party_notices.py` keeps the two in
step (pp-specs cpp-source-layout CS023). A component enters or changes version in the same pull request as its entry.
