# GitHub Actions Workflows

This directory contains automated workflows for building, testing, and releasing the pp-ledger project. Path-dependent build logic lives in the **`scripts/`** directory at the repo root so CI and local use stay in sync.

## Workflows

### build-project.yml

**Main build and test workflow**

- **Triggers:** Push to `main` and `release/**`, pull requests to them, manual dispatch (the backport bot dispatches it on its branches)
- **Runners:**
  - `ubuntu-24.04` — full build + test (required)
  - `macos-15` — full build + test (required): on our Mac (the org's LocalMac runners, org variable `CI_MAC_BUILD_LABELS`; hosted `macos-15` when unset or for a fork PR), with a compiler cache on its disk
  - `windows-2022` — full build + test (required; MSVC + Ninja + Winsock)
  - `sanitizers` — Ubuntu, clang, `RelWithDebInfo` with AddressSanitizer (leaks included) and UndefinedBehaviorSanitizer, pp-ledger's own tests (required). Every library is built instrumented, the pinned dependencies too; their own tests run in their own repositories. Its compiler cache is restored on every run and saved from `main` alone. It runs whenever a build does.
  - `gcc12` — a `debian:12` container with Debian's GCC 12, Release, warnings as errors, the library and its whole suite (not required: the `required` check does not wait for it). It runs whenever a build does.
- **Purpose:** Build and test pp-ledger via `scripts/ci-build.sh`
- **What builds** (the `changes` job): docs alone build nothing (format still runs); a draft PR to `main`, or a PR to `main` that changes nothing under `src/`, `include/`, `cmake/`, `third_party/`, `CMakeLists.txt`, `scripts/ci-build.sh` or this workflow, builds on Ubuntu alone; pushes, PRs to a release branch and manual runs build all three. A newer push to a PR cancels its running build.

**Steps (per matrix leg):**
1. Checkout code
2. OS-specific deps (apt / Homebrew cmake if missing / Ninja on Windows + MSVC dev cmd)
3. `./scripts/ci-build.sh --build --with-tests`
4. `./scripts/ci-build.sh --run-tests`

### release.yml

**Release candidates, releases and dev images** ([docs/ops/RELEASE.md](../../docs/ops/RELEASE.md))

- **Triggers:** Push of a tag `vX.Y.Z-rc.<n>` or `vX.Y.Z` (on `release/X.Y`), or manual `workflow_dispatch` with a ref on main
- **Runner:** `ubuntu-24.04`
- **Candidate:** builds the `Dockerfile` once, pushes `ghcr.io/<owner>/pp-ledger:X.Y.Z-rc.<n>`, runs the image smoke on it, attests provenance, publishes a prerelease with the linux-x64 tarball
- **Release:** no build; re-tags the candidate's image `X.Y.Z` (and `latest` for the newest release) and releases its tarball
- **Dev image:** `<lib>-dev.<sha>` from main (`<lib>` the newest `lib-v*` tag it holds), untagged; attested after its smoke, as a candidate is

### deploy.yml

**Runs a network's chosen image on its nodes** ([deploy/README.md § Networks](../../deploy/README.md#networks))

- **Trigger:** push of a tag `deploy/devnet/YYYY-MM-DD.N` on a commit on main
- **Environment:** `devnet` (protected; deployment tags `deploy/devnet/*`). Its variables name the role, where the nodes read their image, their regions and their apply; the workflow names none of them
- **Steps:** reads `deploy/networks/devnet.json` at the tagged commit (`scripts/deploy/network_image.py`); checks the tag still names its digest and that release.yml attested the image; writes `{"tag","digest"}` where the nodes read it; starts the nodes' apply in each region and waits (`scripts/deploy/apply_associations.sh`)

### backport.yml, release-branch-pr.yml, release-issue.yml

The release branches' bots: a merged main PR labelled `backport release/X.Y` gets a cherry-pick PR to
that branch; a PR to a release branch must be a backport or carry `release-branch-only` with its reason; cutting
`release/X.Y` opens its release issue and label. [RELEASE.md § Release branches and backports](../../docs/ops/RELEASE.md#release-branches-and-backports).

See **[deploy/README.md](../../deploy/README.md)** for running the published image with Compose.

## Scripts (repo root)

- **`scripts/ci-build.sh`** — Configures CMake (`build/`), builds, and/or runs ctest.
  Honors `RUNNER_OS` (set in CI) for Windows Ninja + `cmake --build --config Release`
  and `ctest -C Release`. Flags:
  - `--build` — configure + build
  - `--with-tests` — enable `PP_LEDGER_BUILD_TESTS=ON`
  - `--run-tests` — ctest only
  - `--test` — shorthand for build + with-tests + run-tests (local convenience)

## Usage

### Running the main build locally

```bash
./scripts/ci-build.sh --test
# or separately:
./scripts/ci-build.sh --build --with-tests
./scripts/ci-build.sh --run-tests
```

### Manual workflow dispatch

1. Go to **Actions** → **Build pp-ledger**
2. **Run workflow** → pick branch

### Publishing a release

Cut `release/X.Y` from main, tag a candidate on it, then the release on the candidate's commit:
[docs/ops/RELEASE.md § Maintainer flow](../../docs/ops/RELEASE.md#maintainer-flow).

## Dependencies

Fetched at configure time via CMake FetchContent (pp-cpp-common, pp-cpp-crypto). System packages:

| OS | Packages |
|----|----------|
| Linux | `build-essential`, `cmake`, `ninja-build` (CI) |
| macOS | Xcode/clang; `cmake` via Homebrew if absent |
| Windows | MSVC (dev cmd), Ninja (CI); links `ws2_32`, `iphlpapi` |

## Troubleshooting

- **FetchContent failures:** Check the tags in `cmake/PpPins.cmake`.
- **Local repro:** `./scripts/ci-build.sh --test`
