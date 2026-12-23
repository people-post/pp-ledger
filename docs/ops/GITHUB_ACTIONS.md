# GitHub Actions Setup

This document describes how to set up and use GitHub Actions for the pp-ledger project.

## Overview

The project uses GitHub Actions for continuous integration and Docker image releases.

**Build matrix:**

| Runner | Status |
|--------|--------|
| `ubuntu-24.04` | Required — full build + test |
| `macos-15` | Required — full build + test |
| `windows-2022` | Required — full build + test (MSVC + Winsock network stack) |

Release Docker builds remain **Ubuntu 24.04** only.

## Workflow Configuration

### Build Workflow (`build-project.yml`)

The main workflow handles, on each matrix runner:

1. Installing OS-specific build tools
2. Configuring CMake (FetchContent for pp-cpp-common / pp-cpp-crypto)
3. Building the project
4. Running tests (`ctest`) when invoked with `--test`

### Release Workflow (`release.yml`)

On a candidate tag `vX.Y.Z-rc.<n>` (on `release/X.Y`), the workflow builds the multi-stage `Dockerfile`
(`ubuntu:24.04`) once, pushes `ghcr.io/<owner>/pp-ledger:X.Y.Z-rc.<n>`, runs the image smoke on it, attests its
provenance and publishes a prerelease with a linux-x64 tarball. A release tag `vX.Y.Z` on the candidate's commit
re-tags that image (`X.Y.Z`, and `latest` for the newest release) and releases its tarball, without a rebuild.
Run by hand on main, it pushes a dev image `<lib>-dev.<sha>` (`<lib>` the newest `lib-v*` tag on the commit). The process: [RELEASE.md](RELEASE.md).

Release branches also run the build workflow, and have the backport bot (`backport.yml`), the release-branch PR check
(`release-branch-pr.yml`) and the release issue (`release-issue.yml`): [RELEASE.md § Release branches and
backports](RELEASE.md#release-branches-and-backports).

See `.github/workflows/README.md` and `deploy/README.md` for details.

### Required Dependencies

The workflow installs:
- **build-essential**: GCC, make, and other build tools
- **cmake**: Build system generator

Value/Meta JSON IO lives in **pp-cpp-common** (`common/io/Json.h`). Crypto is provided by pp-cpp-crypto (FetchContent).

## Running Locally

To build the project locally:

```bash
# Install dependencies (Ubuntu/Debian)
sudo apt-get update
sudo apt-get install -y \
    build-essential \
    cmake

# Configure and build
mkdir build && cd build
cmake -DCMAKE_BUILD_TYPE=Release ..
make -j$(nproc)

# Run tests
ctest --output-on-failure
```

## Triggering Workflows

### Automatic Triggers
- Push to `main` branch
- Pull requests to `main` branch

### Manual Trigger
1. Go to the Actions tab in GitHub
2. Select "Build pp-ledger"
3. Click "Run workflow"
4. Select branch and confirm

## Troubleshooting

### Common Issues

1. **Missing dependencies**: Ensure all system packages are installed
2. **CMake errors**: Check CMakeLists.txt for syntax errors
3. **Build failures**: Review compiler error messages in logs
4. **Test failures**: Check test output for specific failure reasons

### Getting Help

- Check the workflow logs in GitHub Actions
- Review recent commits for potentially breaking changes
- Open an issue with detailed error information
