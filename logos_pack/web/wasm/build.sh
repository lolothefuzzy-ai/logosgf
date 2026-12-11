#!/bin/sh
# Build the browser decoder (needs Emscripten: emcc on PATH). Output: web/static/lgfdec.js + lgfdec.wasm
set -e
cd "$(dirname "$0")/../.."
emcc -O3 -msimd128 -std=c11 -D_GNU_SOURCE -Iinclude src/logos_pack.c web/wasm/lgf_wasm.c \
  -o web/static/lgfdec.js -sALLOW_MEMORY_GROWTH=1 -sMAXIMUM_MEMORY=4GB -sMODULARIZE=1 -sEXPORT_NAME=LgfDecoder \
  -sENVIRONMENT=web,worker,node -sEXPORTED_RUNTIME_METHODS=HEAPU8 -sFILESYSTEM=0
echo "built web/static/lgfdec.js + lgfdec.wasm"
