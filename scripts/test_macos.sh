#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
[[ "$(uname -s)" == Darwin ]]
[[ "$(xcodebuild -version)" == "Xcode 26"* ]]
arch="$(uname -m)"
[[ "$arch" == arm64 || "$arch" == x86_64 ]]
mkdir -p build/macos/tests
out="build/macos/tests"
flags=(-std=c++20 -Wall -Wextra -Wpedantic -Werror -arch "$arch" -mmacosx-version-min=11.0)
sources=(tests/reverse_pcm_tests.cpp tests/pcm_cache_tests.cpp tests/reverse_stream_tests.cpp)
xcrun clang++ "${flags[@]}" -O2 "${sources[@]}" -o "$out/core"
xcrun clang++ "${flags[@]}" -O2 tests/macos_fs_tests.cpp -o "$out/fs"
"$out/core"
"$out/fs"
diagnostics=(-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer)
xcrun clang++ "${flags[@]}" "${diagnostics[@]}" "${sources[@]}" -o "$out/core_sanitized"
xcrun clang++ "${flags[@]}" "${diagnostics[@]}" tests/macos_fs_tests.cpp -o "$out/fs_sanitized"
# Apple ASan does not consistently expose LSan across Xcode/architecture;
# use Darwin leaks independently and keep the existing Linux LSan job.
export ASAN_OPTIONS=detect_leaks=0:halt_on_error=1
export UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1
"$out/core_sanitized"
"$out/fs_sanitized"
/usr/bin/leaks -atExit -- "$out/core"
/usr/bin/leaks -atExit -- "$out/fs"
