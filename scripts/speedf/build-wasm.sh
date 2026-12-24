#!/usr/bin/env bash
# license:BSD-3-Clause
# copyright-holders:Marcos Hernandez
#
# Compiles this tree with only the Speed Fight driver to WebAssembly, the way the
# program that runs at https://speed-fight.com/play is built. It leaves
# speedfweb.js and speedfweb.wasm at the root of the tree. The ROM is not here.
#
# Needs Emscripten 6.0.2 active in the shell (`. emsdk/emsdk_env.sh`): with a much
# older one the build ends, but the program has no SDL3 and aborts on start.
#
# usage: scripts/speedf/build-wasm.sh    (env JOBS: parallel compilers)
set -euo pipefail

cd "$(dirname "$0")/../.."
command -v emmake >/dev/null || { echo "build-wasm: Emscripten is not on the PATH" >&2; exit 3; }

# NOWERROR: Emscripten's clang warns about code vendored in 3rdparty/.
# GROWABLE_ARRAYBUFFERS: on by default, and browsers refuse to decode text from the
# resizable memory it gives.
emmake make SUBTARGET=speedfweb SOURCES=src/mame/misc/speedf.cpp NOWERROR=1 \
	LDOPTS="-s GROWABLE_ARRAYBUFFERS=0" \
	-j"${JOBS:-$(getconf _NPROCESSORS_ONLN)}"
