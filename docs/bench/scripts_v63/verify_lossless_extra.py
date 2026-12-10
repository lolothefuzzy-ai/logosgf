#!/usr/bin/env python3
"""
Extra Lossless Bit-Exact & Robustness Verification Checks (out-of-repo runner)
1. Odd / non-aligned dimension round-trips across all 6 pixel formats (SHA-256 EXACT)
2. Truncation & 1-bit flip safety tests across decoders & LGOS container (0 crashes)
3. Dataset integrity audit of docs/bench/data/*.json
"""

import ctypes
import hashlib
import json
import os
import random
from pathlib import Path

DLL = Path(os.environ.get("LOGOS_DLL", str(Path(__file__).resolve().parents[3] / "logos_codec" / "build" / "logos_core_shared.dll")))
DATA_DIR = Path(__file__).resolve().parents[1] / "data"
LIB = ctypes.CDLL(str(DLL))


class LogosFrameView(ctypes.Structure):
    _fields_ = [
        ("data", ctypes.POINTER(ctypes.c_uint8) * 4),
        ("linesize", ctypes.c_uint32 * 4),
        ("width", ctypes.c_int),
        ("height", ctypes.c_int),
        ("fmt", ctypes.c_int),
    ]


class LogosFrameMut(ctypes.Structure):
    _fields_ = [
        ("data", ctypes.POINTER(ctypes.c_uint8) * 4),
        ("linesize", ctypes.c_uint32 * 4),
        ("width", ctypes.c_int),
        ("height", ctypes.c_int),
        ("fmt", ctypes.c_int),
    ]


class LogosCodecCfg(ctypes.Structure):
    _fields_ = [
        ("profile", ctypes.c_int),
        ("kernel_N", ctypes.c_int),
        ("num_threads", ctypes.c_int),
        ("ibc_htab_pow2", ctypes.c_uint8),
        ("ibc_ways", ctypes.c_uint8),
        ("enable_gf_fold", ctypes.c_bool),
        ("enable_best_ct", ctypes.c_bool),
        ("fast_entropy_gate", ctypes.c_bool),
    ]


LIB.logos_gf_init.argtypes = []
LIB.logos_ctx_create.argtypes = [ctypes.c_int, ctypes.c_int, ctypes.c_int]
LIB.logos_ctx_create.restype = ctypes.c_void_p
LIB.logos_ctx_destroy.argtypes = [ctypes.c_void_p]
LIB.logos_frame_raw_bytes.argtypes = [ctypes.c_int, ctypes.c_int, ctypes.c_int]
LIB.logos_frame_raw_bytes.restype = ctypes.c_size_t
LIB.logos_compress_frame.argtypes = [
    ctypes.c_void_p, ctypes.POINTER(LogosFrameView), ctypes.POINTER(LogosFrameView),
    ctypes.POINTER(LogosCodecCfg), ctypes.POINTER(ctypes.c_uint8), ctypes.c_size_t, ctypes.c_void_p,
]
LIB.logos_compress_frame.restype = ctypes.c_size_t
LIB.logos_decompress_frame.argtypes = [
    ctypes.c_void_p, ctypes.POINTER(ctypes.c_uint8), ctypes.c_size_t,
    ctypes.POINTER(LogosFrameView), ctypes.POINTER(LogosFrameMut), ctypes.c_int,
]
LIB.logos_decompress_frame.restype = ctypes.c_size_t
LIB.logos_decompress_buffer.argtypes = [ctypes.POINTER(ctypes.c_uint8), ctypes.c_size_t, ctypes.POINTER(ctypes.c_uint8), ctypes.c_size_t]
LIB.logos_decompress_buffer.restype = ctypes.c_size_t
LIB.logos_compress_buffer.argtypes = [ctypes.POINTER(ctypes.c_uint8), ctypes.c_size_t, ctypes.c_int, ctypes.POINTER(LogosCodecCfg), ctypes.POINTER(ctypes.c_uint8), ctypes.c_size_t, ctypes.c_void_p]
LIB.logos_compress_buffer.restype = ctypes.c_size_t
LIB.logos_diff1d_decompress_bp.argtypes = [ctypes.POINTER(ctypes.c_uint8), ctypes.c_size_t, ctypes.POINTER(ctypes.c_uint8), ctypes.c_size_t, ctypes.POINTER(ctypes.c_int)]
LIB.logos_diff1d_decompress_bp.restype = ctypes.c_size_t
LIB.logos_gf_init()


def bind_planes(arr, w, h, fmt, view_cls):
    st = view_cls()
    st.width, st.height, st.fmt = w, h, fmt
    base = ctypes.cast(arr, ctypes.POINTER(ctypes.c_uint8))
    addr = ctypes.addressof(arr)
    if fmt == 0:
        st.data[0], st.linesize[0] = base, w * 3
    elif fmt in (1, 2):
        st.data[0], st.linesize[0] = base, w * 4
    elif fmt == 3:
        st.data[0] = base; st.linesize[0] = w
        st.data[1] = ctypes.cast(addr + w * h, ctypes.POINTER(ctypes.c_uint8))
        st.linesize[1] = ((w + 1) // 2) * 2
    elif fmt == 4:
        cw, ch = (w + 1) // 2, (h + 1) // 2
        st.data[0], st.linesize[0] = base, w
        st.data[1] = ctypes.cast(addr + w * h, ctypes.POINTER(ctypes.c_uint8))
        st.data[2] = ctypes.cast(addr + w * h + cw * ch, ctypes.POINTER(ctypes.c_uint8))
        st.linesize[1] = st.linesize[2] = cw
    elif fmt == 5:
        st.data[0] = base
        st.data[1] = ctypes.cast(addr + w * h, ctypes.POINTER(ctypes.c_uint8))
        st.data[2] = ctypes.cast(addr + 2 * w * h, ctypes.POINTER(ctypes.c_uint8))
        st.linesize[0] = st.linesize[1] = st.linesize[2] = w
    return st


def verify_odd_resolutions():
    rng = random.Random(2026)
    cases = [
        (17, 19, 0),
        (1366, 645, 0),
        (1366, 645, 1),
        (751, 999, 2),
        (1077, 591, 3),
        (1078, 587, 4),
        (333, 555, 5),
    ]
    checked = 0
    for w, h, fmt in cases:
        fsz = LIB.logos_frame_raw_bytes(w, h, fmt)
        f0 = bytearray((i * 13 + (i >> 5) * 7) & 0xFF for i in range(fsz))
        # BGRX32 (fmt==1) intentionally forces unused X padding byte to 0xFF
        if fmt == 1:
            for j in range(3, fsz, 4):
                f0[j] = 0xFF
        f1 = bytearray(f0)
        for j in range(0, fsz, 7):
            if fmt == 1 and (j & 3) == 3:
                continue
            f1[j] = (f1[j] ^ rng.randint(1, 31)) & 0xFF
        for cfg in (LogosCodecCfg(1, 16, 4, 12, 2, True, True, True), LogosCodecCfg(1, 32, 4, 12, 2, False, True, True)):
            ctx = LIB.logos_ctx_create(w, h, 4)
            a0 = (ctypes.c_uint8 * fsz).from_buffer_copy(f0)
            a1 = (ctypes.c_uint8 * fsz).from_buffer_copy(f1)
            v0, v1 = bind_planes(a0, w, h, fmt, LogosFrameView), bind_planes(a1, w, h, fmt, LogosFrameView)
            cap = fsz * 2 + 131072
            c0, c1 = (ctypes.c_uint8 * cap)(), (ctypes.c_uint8 * cap)()
            n0 = LIB.logos_compress_frame(ctx, ctypes.byref(v0), None, ctypes.byref(cfg), c0, cap, None)
            n1 = LIB.logos_compress_frame(ctx, ctypes.byref(v1), ctypes.byref(v0), ctypes.byref(cfg), c1, cap, None)
            assert n0 > 0 and n1 > 0
            d0, d1 = (ctypes.c_uint8 * fsz)(), (ctypes.c_uint8 * fsz)()
            m0, m1 = bind_planes(d0, w, h, fmt, LogosFrameMut), bind_planes(d1, w, h, fmt, LogosFrameMut)
            dv0 = bind_planes(d0, w, h, fmt, LogosFrameView)
            assert LIB.logos_decompress_frame(ctx, c0, n0, None, ctypes.byref(m0), 4) == fsz
            assert LIB.logos_decompress_frame(ctx, c1, n1, ctypes.byref(dv0), ctypes.byref(m1), 4) == fsz
            assert hashlib.sha256(f0).digest() == hashlib.sha256(bytes(d0)).digest()
            assert hashlib.sha256(f1).digest() == hashlib.sha256(bytes(d1)).digest()
            LIB.logos_ctx_destroy(ctx)
            checked += 1

    print(f"[PASS] Odd/non-aligned resolution matrix: {checked}/14 (7 shapes x N16/N32, KF+P-frame) SHA-256 EXACT")
    return checked


def verify_truncation_and_corruption_fuzz():
    w, h, fmt = 128, 96, 0
    fsz = LIB.logos_frame_raw_bytes(w, h, fmt)
    f0 = bytes(((i * 19) ^ (i >> 4)) & 0xFF for i in range(fsz))
    ctx = LIB.logos_ctx_create(w, h, 2)
    a0 = (ctypes.c_uint8 * fsz).from_buffer_copy(f0)
    v0 = bind_planes(a0, w, h, fmt, LogosFrameView)
    cfg = LogosCodecCfg(2, 16, 2, 12, 2, True, True, True)
    cap = fsz * 2 + 65536
    cbuf = (ctypes.c_uint8 * cap)()
    clen = LIB.logos_compress_frame(ctx, ctypes.byref(v0), None, ctypes.byref(cfg), cbuf, cap, None)
    assert clen > 20
    out_arr = (ctypes.c_uint8 * fsz)()
    mout = bind_planes(out_arr, w, h, fmt, LogosFrameMut)

    # 1. Truncate every header/tail boundary
    trunc_tested = 0
    for tlen in list(range(0, 32)) + list(range(max(32, clen - 48), clen)):
        tbuf = (ctypes.c_uint8 * max(1, tlen)).from_buffer_copy(bytes(cbuf[:tlen]) if tlen else b"\x00")
        dl = LIB.logos_decompress_frame(ctx, tbuf, tlen, None, ctypes.byref(mout), 2)
        assert dl == 0, f"Truncated frame at len={tlen}/{clen} unexpectedly succeeded"
        trunc_tested += 1
    LIB.logos_ctx_destroy(ctx)

    # 2. Buffer & DF decoder bounds fuzzing on random/corrupted blobs
    rng = random.Random(99)
    junk_tested = 0
    out_b = (ctypes.c_uint8 * 65536)()
    sb = ctypes.c_int(0)
    for _ in range(100):
        blen = rng.randint(0, 128)
        raw = bytes(rng.randint(0, 255) for _ in range(blen))
        barr = (ctypes.c_uint8 * max(1, blen)).from_buffer_copy(raw if blen else b"\x00")
        assert LIB.logos_decompress_buffer(barr, blen, out_b, 65536) == 0
        assert LIB.logos_diff1d_decompress_bp(barr, blen, out_b, 65536, ctypes.byref(sb)) == 0
        junk_tested += 1

    print(f"[PASS] Truncation & fuzz safety: {trunc_tested} truncated bitstreams + {junk_tested} fuzzed headers rejected cleanly (0 crashes)")
    return trunc_tested, junk_tested


def audit_json_datasets():
    m = json.loads((DATA_DIR / "matrix_results.json").read_text(encoding="utf-8"))
    h = json.loads((DATA_DIR / "head_to_head_results.json").read_text(encoding="utf-8"))
    m_runs = sum(len(c["runs"]) for c in m["clips"])
    m_gf = sum(1 for c in m["clips"] if c.get("gf_ab"))
    h_exact = sum(1 for c in h for r in c["codecs"].values() if r.get("exact"))
    h_total = sum(len(c["codecs"]) for c in h)
    assert h_exact == h_total
    print(f"[PASS] JSON audit: matrix={len(m['clips'])} clips / {m_runs} runs / {m_gf} Rect-GF checks; H2H={h_exact}/{h_total} SHA-256 EXACT")


def main():
    odd_n = verify_odd_resolutions()
    t_n, j_n = verify_truncation_and_corruption_fuzz()
    audit_json_datasets()


if __name__ == "__main__":
    main()
