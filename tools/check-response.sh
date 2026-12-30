#!/usr/bin/env bash
set -eu
cd "$(dirname "$0")/.."
sdk=${DELIRIUM_DIR:-"../gta iv/delirium-physics"}
lib="$sdk/target/release"
mkdir -p plugin/build
"${CXX:-c++}" -std=c++23 -O2 -Wall -Wextra -Iplugin/src/core -I"$sdk/crates/delirium-sdk/include" \
  plugin/tests/response_check.cpp -L"$lib" -Wl,-rpath,"$(realpath "$lib")" -ldelirium_physics -o plugin/build/response_check
plugin/build/response_check plugin/data/skyrim_character.json
