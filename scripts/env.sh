#!/usr/bin/env bash
# Source this file from your shell: source scripts/env.sh
# Exports paths for the macOS-native pi32v2 toolchain, SDK and tools.
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]:-$0}")/.." && pwd)"
export RE_ROOT="$ROOT"
export PI32_DIR="$ROOT/toolchains/pi32v2"
export JL_TOOLCHAIN="${JL_TOOLCHAIN:-$ROOT/toolchains/jl-toolchain}"
export PI32_TOOLCHAIN_BIN="${PI32_TOOLCHAIN_BIN:-$JL_TOOLCHAIN/pi32v2/bin}"
export JL_SDK="${JL_SDK:-$ROOT/third_party/fw-AC63_BT_SDK}"
export PATH="$PI32_DIR:$PI32_TOOLCHAIN_BIN:$PATH"
echo "RE_ROOT=$RE_ROOT"
echo "pi32 tools: $PI32_DIR"
echo "pi32v2 compiler: $PI32_TOOLCHAIN_BIN/pi32v2-clang"
echo "JieLi SDK: $JL_SDK"
