#!/usr/bin/env bash
# cmake/PpFetchPin.cmake is a copy of pp-cpp-common's, the canonical one (pp-specs cpp-source-layout CS012 as amended
# by CS016): byte for byte pp-cpp-common's file at the pinned tag (cmake/PpPins.cmake). A fix goes to pp-cpp-common
# first.
#
#   ./scripts/check/check_common_cmake_copies.sh                                       # against the pinned tag (fetched)
#   PP_CPP_COMMON_DIR=../pp-cpp-common ./scripts/check/check_common_cmake_copies.sh     # against a checkout's working tree
set -euo pipefail
cd "$(dirname "$0")/../.."
modules=(PpFetchPin)

tmp=""
if [ -n "${PP_CPP_COMMON_DIR:-}" ]; then
  common_file() { cat "${PP_CPP_COMMON_DIR}/cmake/$1.cmake"; }
  where="${PP_CPP_COMMON_DIR}"
else
  tag=$(sed -nE 's/^pp_pin\(pp-cpp-common +TAG +([^ )]+).*/\1/p' cmake/PpPins.cmake)
  if [ -z "$tag" ]; then
    echo "FAIL: no pp-cpp-common pin in cmake/PpPins.cmake" >&2
    exit 1
  fi
  tmp=$(mktemp -d)
  trap 'rm -rf "$tmp"' EXIT
  git -C "$tmp" init -q
  git -C "$tmp" -c core.autocrlf=false fetch -q --depth 1 https://github.com/people-post/pp-cpp-common.git "refs/tags/${tag}"
  common_file() { git -C "$tmp" show "FETCH_HEAD:cmake/$1.cmake"; }
  where="pp-cpp-common ${tag}"
fi

failed=0
for m in "${modules[@]}"; do
  if ! diff -u <(common_file "$m") "cmake/$m.cmake" > /dev/null; then
    echo "FAIL: cmake/$m.cmake differs from ${where}'s:"
    diff -u <(common_file "$m") "cmake/$m.cmake" | head -40 || true
    failed=1
  fi
done
[ "$failed" -eq 0 ] && echo "common cmake copies: ok (${where})"
exit "$failed"
