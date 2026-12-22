#!/usr/bin/env bash
# The library layout (docs/architecture/FOLDER_DEPENDENCY.md § Includes):
#   public   include/ledger/<folder>/X.h   included as "ledger/<folder>/X.h" — by anyone
#   private  src/<folder>/X.h              included as "<folder>/X.h" — by this repo's sources only
# A quoted include is one of those, a dependency's ("common/…" "crypto/…" "amp/…" "core/…": pp-cpp-common /
# pp-cpp-crypto / pp-cpp-amp / pp-cpp-core, whose card pp-client links), a header the build writes ("generated/…": cmake/PpLedgerBuildInfo.cmake), or a file
# beside its includer (an app's or a test's own header). A
# public header includes public headers and dependencies only. pp-cpp-amp's internal headers
# (its docs/HOST_API.md; off a consumer's include path since v8) are included nowhere: pp-ledger uses Amp's supported surface, its guest view
# (platform-integration PI007). The vendored CLI11 (src/cli) is not checked; cpp-httplib is pp-cpp-core's
# (pp::http, `<httplib.h>`).
# The program folder (src/program, include/ledger/program) includes the stored formats only: its own headers, the
# ledger folder's and common's. A program reaches the ledger through program::Host and nothing else (projects/programs
# PG004), so no header of the chain, the network or a server is for it. Its tests are held to the same. The shared
# formats in it (Bytes, Owner, Statement, Tree, and their tests) are the pp_program_formats library, which links common
# alone: they include one another and common only, nothing of the ledger folder or the programs.
# The program folder's fuzz targets (src/program/fuzz) may also include the fuzz helpers ("testing/Fuzz…"): test-only
# checks and seeds, nothing of the chain. The shared formats' target and its list are held as the formats are, so the
# target moves with them.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"

python3 - "$ROOT" <<'PY'
import re
import sys
from pathlib import Path

root = Path(sys.argv[1])
external = ("common/", "crypto/", "amp/", "core/", "generated/")
# pp-cpp-amp's internal headers (docs/HOST_API.md § The headers; since v8 not on a consumer's include path), and
# the ones v8 removed (MeshPump.h, MeshRuntime.h).
amp_internal = {
    "amp/link/" + h
    for h in ("PeerLink.h", "PeerLinkManager.h", "RuntimeCore.h", "RuntimeAccess.h", "EndpointPump.h", "MeshPump.h",
              "MeshRuntime.h", "DriverThread.h", "DialBook.h", "LinkTable.h", "DualDialElector.h", "CarrierLane.h",
              "AmpAdpCarrier.h", "HostResolver.h", "MshAdpHandshake.h")
} | {"amp/L3/" + h for h in ("ChannelMux.h", "ChannelSessionAccess.h", "ChannelWire.h", "MessageReassembly.h")} | {
    "amp/L1/" + h
    for h in ("Connection.h", "Endpoint.h", "HmacBinder.h", "PacketProtection.h", "ReplayWindow.h", "WireCodec.h")
}
program_may = ("ledger/program/", "ledger/ledger/", "ledger/common/", "common/", "program/")
formats = ("Bytes", "Owner", "Statement", "Tree")
formats_may = tuple(f"ledger/program/{u}.h" for u in formats) + ("ledger/common/", "common/")
formats_files = {f"include/ledger/program/{u}.h" for u in formats} | {f"src/program/{u}.cpp" for u in formats} | {
    "src/program/test/test_formats.cpp", "src/program/test/test_owner.cpp", "src/program/fuzz/FormatDecoders.h",
    "src/program/fuzz/formats_fuzz.cpp"}
fail = 0
for base in (root / "include", root / "src"):
    for path in sorted(base.rglob("*")):
        if path.suffix not in (".h", ".hpp", ".cpp", ".cc"):
            continue
        rel = path.relative_to(root).as_posix()
        if rel.startswith("src/cli/"):
            continue
        public = rel.startswith("include/")
        in_program = rel.startswith(("include/ledger/program/", "src/program/"))
        in_formats = rel in formats_files
        for n, line in enumerate(path.read_text(errors="replace").splitlines(), 1):
            m = re.match(r'\s*#\s*include\s+"([^"]+)"', line)
            if not m:
                continue
            inc = m.group(1)
            fuzz_helper = rel.startswith("src/program/fuzz/") and inc.startswith("testing/Fuzz")
            if in_formats and "/" in inc and not inc.startswith(formats_may) and not fuzz_helper:
                print(f'FAIL: {rel}:{n}: "{inc}" — the shared formats include one another and common only')
                fail = 1
                continue
            may = program_may + ("testing/Fuzz",) if rel.startswith("src/program/fuzz/") else program_may
            if in_program and "/" in inc and not inc.startswith(may):
                print(f'FAIL: {rel}:{n}: "{inc}" — the program folder includes ledger/ledger, ledger/program and common only')
                fail = 1
                continue
            if inc.startswith("ledger/"):
                if not (root / "include" / inc).is_file():
                    print(f"FAIL: {rel}:{n}: {inc} is not a public header (include/)")
                    fail = 1
                continue
            if inc in amp_internal or inc.startswith("amp/L2/"):
                print(f'FAIL: {rel}:{n}: "{inc}" is internal to pp-cpp-amp — use its supported headers')
                fail = 1
                continue
            if inc.startswith(external):
                continue
            if public:
                print(f'FAIL: {rel}:{n}: "{inc}" — a public header includes public ones ("ledger/…") only')
                fail = 1
                continue
            if "/" in inc and (root / "src" / inc).is_file():
                continue  # private
            if "/" not in inc and (path.parent / inc).is_file():
                continue  # beside its includer
            print(f'FAIL: {rel}:{n}: "{inc}" — "ledger/<folder>/X.h" (public) or "<folder>/X.h" (private)')
            fail = 1
sys.exit(fail)
PY

echo "OK: includes follow the library layout"
