# Third-party notices: pp-ledger

The third-party code pp-ledger carries itself, and its authors' licences and notices (pp-specs cpp-source-layout
CS023). pp-ledger's own code is under [LICENSE](LICENSE).

What reaches a build through the repositories pp-ledger pins (`cmake/PpPins.cmake`) is listed in each of those
repositories' own `THIRD_PARTY_NOTICES.md`: libsodium and the post-quantum natives in pp-cpp-crypto, cpp-httplib (with
pp-http) in pp-cpp-core, googletest for the tests in pp-cpp-third-party. A product that pins pp-ledger joins this file
to its own notices, with those of every other repository it pins.

`UPSTREAM.json` lists the components below, and `scripts/check/check_third_party_notices.py` (pp-cpp-common's, copied
unchanged) keeps this file in step with it and with what the build fetches.

## Shipped

### CLI11

- **Version:** 2.6.2 (tag `v2.6.2`)
- **Source:** https://github.com/CLIUtils/CLI11
- **Licence:** `BSD-3-Clause`
- **In this repository:** `src/cli`: the command lines of pp-beacon, pp-relay, pp-miner, pp-client and pp-http (built with the apps only, `PP_LEDGER_BUILD_APPS`)
- **Changed by pp:** no: upstream's `include/CLI` and `src/Precompile.cpp` at v2.6.2, every file as released, with their copyright headers. pp adds `src/cli/CMakeLists.txt` (its own build of it) and `src/cli/cli11.hpp` (one include)

#### `src/cli/LICENSE`

```text
CLI11 2.6.2 Copyright (c) 2017-2026 University of Cincinnati, developed by Henry
Schreiner under NSF AWARD 1414736. All rights reserved.

Redistribution and use in source and binary forms of CLI11, with or without
modification, are permitted provided that the following conditions are met:

1. Redistributions of source code must retain the above copyright notice, this
   list of conditions and the following disclaimer.
2. Redistributions in binary form must reproduce the above copyright notice,
   this list of conditions and the following disclaimer in the documentation
   and/or other materials provided with the distribution.
3. Neither the name of the copyright holder nor the names of its contributors
   may be used to endorse or promote products derived from this software without
   specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND
ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR
ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
(INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON
ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```

## Build and test only

### GoogleTest

- **Version:** 1.14.0 (tag `v1.14.0`)
- **Source:** https://github.com/google/googletest
- **Licence:** `BSD-3-Clause`
- **In this repository:** `cmake/consumers/library/CMakeLists.txt`: the CI check that pp-ledger builds inside another project, which brings its own googletest as such a project would
- **Changed by pp:** no
