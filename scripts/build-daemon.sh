#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
#
# Cross compiles the root daemon and the mount worker for the Android ABIs and
# copies them into app/src/main/jniLibs/<abi>/.
#
# Both binaries are ELF executables shipped under the .so naming convention so
# the package manager extracts them into nativeLibraryDir, which is the only
# place an Android app may execute from.
#
# Requirements:
#   * ANDROID_NDK_HOME pointing at NDK 26+ (developed against 28.2.13676358)
#   * CMake 3.22+
#   * network access on the first run (protobuf is fetched by CMake)
#
# Environment overrides:
#   ANDROID_ABIS      space separated ABI list (default: arm64-v8a x86_64)
#   BUILD_ROOT        scratch directory (default: build/android)
#   SISOLATION_BUILD_TESTS=ON also builds the device test binaries

set -euo pipefail

script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
project_root="$(cd "${script_dir}/.." && pwd)"

: "${ANDROID_NDK_HOME:?ANDROID_NDK_HOME must point at the Android NDK}"
ANDROID_ABIS="${ANDROID_ABIS:-arm64-v8a x86_64}"
BUILD_ROOT="${BUILD_ROOT:-${project_root}/build/android}"

toolchain="${ANDROID_NDK_HOME}/build/cmake/android.toolchain.cmake"
if [[ ! -f "${toolchain}" ]]; then
    echo "toolchain file not found: ${toolchain}" >&2
    exit 1
fi

strip_tool="$(find "${ANDROID_NDK_HOME}/toolchains/llvm/prebuilt" -type f \( -name llvm-strip -o -name llvm-strip.exe \) -print -quit)"
[[ -n "${strip_tool}" ]] || { echo "NDK llvm-strip not found" >&2; exit 1; }

for abi in ${ANDROID_ABIS}; do
    build_dir="${BUILD_ROOT}/${abi}"
    echo "=== ${abi} ==="

    cmake -S "${project_root}/daemon" -B "${build_dir}" \
        -DCMAKE_TOOLCHAIN_FILE="${toolchain}" \
        -DANDROID_ABI="${abi}" \
        -DANDROID_PLATFORM=android-30 \
        -DCMAKE_BUILD_TYPE=Release

    cmake --build "${build_dir}" --target daemon mount-worker -j "$(nproc 2>/dev/null || echo 4)"

    destination="${project_root}/app/src/main/jniLibs/${abi}"
    mkdir -p "${destination}"
    cp "${build_dir}/libdaemon.so" "${destination}/libdaemon.so"
    cp "${build_dir}/mount-worker-build/libmountworker.so" "${destination}/libmountworker.so"
    "${strip_tool}" --strip-unneeded "${destination}/libdaemon.so" "${destination}/libmountworker.so"

    echo "packaged ${abi}:"
    ls -l "${destination}"
done

echo "done"
