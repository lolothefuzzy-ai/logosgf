#!/bin/sh
# Build the browser decoder (needs Emscripten: emcc on PATH). Output in web/static:
#   lgfdec.js + lgfdec.wasm        one thread (any page)
#   lgfdec_mt.js + lgfdec_mt.wasm  slice threads (pthreads; the page must be cross-origin isolated: COOP + COEP headers)
set -e
cd "$(dirname "$0")/../.."
COMMON="-O3 -msimd128 -std=c11 -D_GNU_SOURCE -Iinclude src/logos_pack.c src/lgf.c src/lowpair.c src/lowpair4.c web/wasm/lgf_wasm.c -sALLOW_MEMORY_GROWTH=1
  -sMAXIMUM_MEMORY=4GB -sMODULARIZE=1 -sFILESYSTEM=0 -sEXPORTED_RUNTIME_METHODS=HEAPU8,wasmMemory"
emcc $COMMON -o web/static/lgfdec.js -sEXPORT_NAME=LgfDecoder -sENVIRONMENT=web,worker,node
# pool: up to 7 helper threads, started with the module (the decoding worker is the 8th)
emcc $COMMON -pthread -DLP_THREADS=1 -o web/static/lgfdec_mt.js -sEXPORT_NAME=LgfDecoderMT -sENVIRONMENT=web,worker \
  -sPTHREAD_POOL_SIZE='Math.max(1,Math.min(7,(self.navigator.hardwareConcurrency||4)-1))' -Wno-pthreads-mem-growth
echo "built web/static/lgfdec{,_mt}.{js,wasm}"
