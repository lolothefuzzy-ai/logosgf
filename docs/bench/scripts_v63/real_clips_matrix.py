#!/usr/bin/env python3
"""
Real-Clip Tuning Matrix + Compiled C11 Square vs Rectangular GF Benchmark
Zero repo edits: connects compiled logos_core_shared.dll and scratch rect_gf_bench.dll.
"""

import ctypes
import os
import hashlib
import shutil
import subprocess
import sys
import time
from pathlib import Path

LOGOS_DLL = Path(os.environ.get("LOGOS_DLL", str(Path(__file__).resolve().parents[3] / "logos_codec" / "build" / "logos_core_shared.dll")))
RECT_DLL = Path(__file__).resolve().parent / "rect_gf_bench.dll"

LIB = ctypes.CDLL(str(LOGOS_DLL))
RLIB = ctypes.CDLL(str(RECT_DLL))

PIX_RGB24 = 0
PIX_NV12 = 3
PIX_NAMES = {PIX_RGB24: "RGB24", PIX_NV12: "NV12"}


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


class LogosFrameStats(ctypes.Structure):
    _fields_ = [
        ("raw_bytes", ctypes.c_uint64),
        ("comp_bytes", ctypes.c_uint64),
        ("header_bytes", ctypes.c_uint64),
        ("total_tiles", ctypes.c_uint64),
        ("skip_tiles", ctypes.c_uint64),
        ("gmv_exact_tiles", ctypes.c_uint64),
        ("gmv_delta_tiles", ctypes.c_uint64),
        ("intra_tiles", ctypes.c_uint64),
        ("ibc_sub8_hits", ctypes.c_uint64),
        ("ibc_sub8_total", ctypes.c_uint64),
        ("gf_fold_hits", ctypes.c_uint64),
        ("pal_hits", ctypes.c_uint64),
        ("ct_hist", ctypes.c_uint64 * 4),
        ("global_dx", ctypes.c_int8),
        ("global_dy", ctypes.c_int8),
        ("alpha_opaque", ctypes.c_uint8),
        ("kernel_N", ctypes.c_uint8),
        ("pix_fmt", ctypes.c_uint8),
        ("num_slices", ctypes.c_uint8),
        ("is_keyframe", ctypes.c_uint8),
    ]


class RectGfReport(ctypes.Structure):
    _fields_ = [
        ("raw_bytes", ctypes.c_uint64),
        ("comp_bytes", ctypes.c_uint64),
        ("enc_mbs", ctypes.c_double),
        ("dec_mbs", ctypes.c_double),
        ("shape_counts", ctypes.c_uint64 * 6),
        ("exact", ctypes.c_int),
    ]


LIB.logos_gf_init.argtypes = []
LIB.logos_gf_init.restype = None
LIB.logos_simd_isa_name.argtypes = []
LIB.logos_simd_isa_name.restype = ctypes.c_char_p
LIB.logos_ctx_create.argtypes = [ctypes.c_int, ctypes.c_int, ctypes.c_int]
LIB.logos_ctx_create.restype = ctypes.c_void_p
LIB.logos_ctx_destroy.argtypes = [ctypes.c_void_p]
LIB.logos_ctx_destroy.restype = None
LIB.logos_frame_raw_bytes.argtypes = [ctypes.c_int, ctypes.c_int, ctypes.c_int]
LIB.logos_frame_raw_bytes.restype = ctypes.c_size_t
LIB.logos_compress_frame.argtypes = [
    ctypes.c_void_p,
    ctypes.POINTER(LogosFrameView),
    ctypes.POINTER(LogosFrameView),
    ctypes.POINTER(LogosCodecCfg),
    ctypes.POINTER(ctypes.c_uint8),
    ctypes.c_size_t,
    ctypes.POINTER(LogosFrameStats),
]
LIB.logos_compress_frame.restype = ctypes.c_size_t
LIB.logos_decompress_frame.argtypes = [
    ctypes.c_void_p,
    ctypes.POINTER(ctypes.c_uint8),
    ctypes.c_size_t,
    ctypes.POINTER(LogosFrameView),
    ctypes.POINTER(LogosFrameMut),
    ctypes.c_int,
]
LIB.logos_decompress_frame.restype = ctypes.c_size_t

RLIB.bench_plane_gf_shapes.argtypes = [
    ctypes.POINTER(ctypes.c_uint8),
    ctypes.c_int,
    ctypes.c_int,
    ctypes.c_int,
    ctypes.c_int,
    ctypes.POINTER(RectGfReport),
]
RLIB.bench_plane_gf_shapes.restype = ctypes.c_int

LIB.logos_gf_init()


def make_view(buf_arr, w: int, h: int, fmt: int) -> LogosFrameView:
    fv = LogosFrameView()
    fv.width = w
    fv.height = h
    fv.fmt = fmt
    base = ctypes.cast(buf_arr, ctypes.POINTER(ctypes.c_uint8))
    base_addr = ctypes.addressof(buf_arr)
    if fmt == PIX_RGB24:
        fv.data[0] = base
        fv.linesize[0] = w * 3
    elif fmt == PIX_NV12:
        y_sz = w * h
        fv.data[0] = base
        fv.data[1] = ctypes.cast(base_addr + y_sz, ctypes.POINTER(ctypes.c_uint8))
        fv.linesize[0] = w
        fv.linesize[1] = ((w + 1) // 2) * 2
    return fv


def make_mut(buf_arr, w: int, h: int, fmt: int) -> LogosFrameMut:
    fm = LogosFrameMut()
    fm.width = w
    fm.height = h
    fm.fmt = fmt
    base = ctypes.cast(buf_arr, ctypes.POINTER(ctypes.c_uint8))
    base_addr = ctypes.addressof(buf_arr)
    if fmt == PIX_RGB24:
        fm.data[0] = base
        fm.linesize[0] = w * 3
    elif fmt == PIX_NV12:
        y_sz = w * h
        fm.data[0] = base
        fm.data[1] = ctypes.cast(base_addr + y_sz, ctypes.POINTER(ctypes.c_uint8))
        fm.linesize[0] = w
        fm.linesize[1] = ((w + 1) // 2) * 2
    return fm


def load_real_clip(path: str, seek_sec: str, w: int, h: int, nf: int, pix_fmt_ff: str, logos_fmt: int):
    ff = shutil.which("ffmpeg")
    cmd = [
        ff, "-v", "error", "-ss", seek_sec, "-i", path,
        "-frames:v", str(nf), "-f", "rawvideo", "-pix_fmt", pix_fmt_ff, "pipe:1"
    ]
    raw = subprocess.run(cmd, capture_output=True, check=True).stdout
    fsz = LIB.logos_frame_raw_bytes(w, h, logos_fmt)
    actual_nf = len(raw) // fsz
    return [raw[i * fsz : (i + 1) * fsz] for i in range(actual_nf)]


def run_bench_cell(clip_name: str, w: int, h: int, fmt: int, frames: list[bytes], cfg: LogosCodecCfg):
    nf = len(frames)
    fsz = len(frames[0])
    ctx = LIB.logos_ctx_create(w, h, cfg.num_threads)
    if not ctx:
        raise RuntimeError("logos_ctx_create failed")
    try:
        in_arrs = [(ctypes.c_uint8 * fsz).from_buffer_copy(f) for f in frames]
        in_views = [make_view(a, w, h, fmt) for a in in_arrs]
        cap = fsz * 2 + 131072
        comp_buf = (ctypes.c_uint8 * cap)()
        comp_blobs = []
        stats = LogosFrameStats()

        t0 = time.perf_counter()
        for i in range(nf):
            prev_ptr = ctypes.byref(in_views[i - 1]) if i > 0 else None
            clen = LIB.logos_compress_frame(
                ctx, ctypes.byref(in_views[i]), prev_ptr, ctypes.byref(cfg), comp_buf, cap, ctypes.byref(stats)
            )
            if clen == 0:
                raise RuntimeError(f"Encode failed on {clip_name} f={i}")
            comp_blobs.append(bytes(comp_buf[:clen]))
        t1 = time.perf_counter()

        dec_arrs = [(ctypes.c_uint8 * fsz)() for _ in range(nf)]
        dec_muts = [make_mut(a, w, h, fmt) for a in dec_arrs]
        dec_views = [make_view(a, w, h, fmt) for a in dec_arrs]
        c_arrs = [(ctypes.c_uint8 * len(b)).from_buffer_copy(b) for b in comp_blobs]

        t2 = time.perf_counter()
        for i in range(nf):
            prev_ptr = ctypes.byref(dec_views[i - 1]) if i > 0 else None
            dlen = LIB.logos_decompress_frame(
                ctx, c_arrs[i], len(comp_blobs[i]), prev_ptr, ctypes.byref(dec_muts[i]), cfg.num_threads
            )
            if dlen != fsz:
                raise RuntimeError(f"Decode failed on {clip_name} f={i}")
        t3 = time.perf_counter()

        for i in range(nf):
            if hashlib.sha256(frames[i]).digest() != hashlib.sha256(bytes(dec_arrs[i])).digest():
                raise AssertionError(f"SHA-256 mismatch on {clip_name} f={i}")

        raw_total = fsz * nf
        comp_total = sum(len(b) for b in comp_blobs)
        sav_pct = (raw_total - comp_total) / raw_total * 100.0
        ratio = raw_total / comp_total
        enc_s = max(1e-6, t1 - t0)
        dec_s = max(1e-6, t3 - t2)
        return {
            "comp_mib": comp_total / (1024 * 1024),
            "sav_pct": sav_pct,
            "ratio": ratio,
            "enc_fps": nf / enc_s,
            "dec_fps": nf / dec_s,
            "enc_mbs": (raw_total / (1024 * 1024)) / enc_s,
            "dec_mbs": (raw_total / (1024 * 1024)) / dec_s,
        }
    finally:
        LIB.logos_ctx_destroy(ctx)


def run_rect_gf_ab(clip_name: str, w: int, h: int, fmt: int, frame0: bytes):
    if fmt == PIX_NV12:
        plane = frame0[: w * h]
    else:
        # Green channel from RGB24
        plane = bytes(frame0[1 : w * h * 3 : 3])
    parr = (ctypes.c_uint8 * len(plane)).from_buffer_copy(plane)
    rep_sq = RectGfReport()
    rep_rc = RectGfReport()
    ok_sq = RLIB.bench_plane_gf_shapes(parr, w, h, 0, 1, ctypes.byref(rep_sq))
    ok_rc = RLIB.bench_plane_gf_shapes(parr, w, h, 1, 1, ctypes.byref(rep_rc))
    assert ok_sq == 1 and ok_rc == 1, f"Rect GF verification failed on {clip_name}"
    sav_sq = (rep_sq.raw_bytes - rep_sq.comp_bytes) / rep_sq.raw_bytes * 100.0
    sav_rc = (rep_rc.raw_bytes - rep_rc.comp_bytes) / rep_rc.raw_bytes * 100.0
    red_pct = (rep_sq.comp_bytes - rep_rc.comp_bytes) / rep_sq.comp_bytes * 100.0
    shapes = dict(zip(["16x16", "4x8x8", "2x8x16", "2x16x8", "4x4x16", "4x16x4"], list(rep_rc.shape_counts)))
    print(
        f"  [C11 GF Plane A/B] Square={rep_sq.comp_bytes} B ({sav_sq:+5.2f}%, {rep_sq.dec_mbs:.0f} MB/s dec) vs "
        f"Rect={rep_rc.comp_bytes} B ({sav_rc:+5.2f}%, {rep_rc.dec_mbs:.0f} MB/s dec) | "
        f"Delta=-{rep_sq.comp_bytes - rep_rc.comp_bytes} B (-{red_pct:.2f}%) | Shapes={shapes}"
    )


def main():
    print(f"LOGOS Real-Clip Matrix | SIMD ISA: {LIB.logos_simd_isa_name().decode('ascii')}")

    local_dir = Path(os.environ.get("LOGOS_LOCAL_CLIPS_DIR", str(Path(__file__).resolve().parent / "local_clips")))
    clip_specs = [
        ("Hades_1080p60_Game", str(local_dir / "hades_1080p60.mp4"), "00:00:05", 1920, 1080, 20, "nv12", PIX_NV12),
        ("OBS_Capture_1080p60", str(local_dir / "obs_capture_1080p60.mkv"), "00:00:05", 1920, 1080, 20, "nv12", PIX_NV12),
        ("MobileRec_1280x590_RGB", str(local_dir / "mobile_rec_1280x590.mp4"), "00:00:03", 1280, 590, 20, "rgb24", PIX_RGB24),
        ("Polyrhythm_1280x586_RGB", str(local_dir / "polyrhythm_1280x586.mp4"), "00:00:05", 1280, 586, 20, "rgb24", PIX_RGB24),
        ("HighNoiseStream_1080p", str(local_dir / "high_noise_1080p.webm"), "00:00:02", 1920, 1080, 16, "nv12", PIX_NV12),
        ("ChemLab_720p_Camera", str(local_dir / "chem_lab_720p.mp4"), "00:00:05", 1280, 720, 20, "nv12", PIX_NV12),
    ]

    configs = [
        ("UF_N32_T4_noIBC_noGF", LogosCodecCfg(0, 32, 4,  0, 2, False, True, True)),
        ("BAL_N32_T4_IBC12_noGF", LogosCodecCfg(1, 32, 4, 12, 2, False, True, True)),
        ("BAL_N32_T8_IBC12_noGF", LogosCodecCfg(1, 32, 8, 12, 2, False, True, True)),
        ("BAL_N16_T4_IBC12_noGF", LogosCodecCfg(1, 16, 4, 12, 2, False, True, True)),
        ("MAX_N16_T4_IBC12_GF",   LogosCodecCfg(2, 16, 4, 12, 2, True,  True, True)),
    ]

    for cname, path, ss, w, h, nf, ff_fmt, l_fmt in clip_specs:
        if not Path(path).exists(): continue
        frames = load_real_clip(path, ss, w, h, nf, ff_fmt, l_fmt)
        raw_mib = len(frames) * len(frames[0]) / (1024 * 1024)
        print(f"\n=== REAL CLIP: {cname} ({w}x{h} {PIX_NAMES[l_fmt]}, {len(frames)}f @ t={ss}, {raw_mib:.2f} MiB) ===")
        print(f"{'Config':22} | {'Comp MiB':>8} | {'Sav%':>7} | {'Ratio':>6} | {'Enc FPS':>7} | {'Dec FPS':>7} | {'Enc MB/s':>8} | {'Dec MB/s':>8}")
        print("-" * 92)
        for cfg_name, cfg in configs:
            r = run_bench_cell(cname, w, h, l_fmt, frames, cfg)
            print(
                f"{cfg_name:22} | {r['comp_mib']:8.3f} | {r['sav_pct']:+6.2f}% | {r['ratio']:5.2f}x | "
                f"{r['enc_fps']:7.1f} | {r['dec_fps']:7.1f} | {r['enc_mbs']:8.1f} | {r['dec_mbs']:8.1f}"
            )
        run_rect_gf_ab(cname, w, h, l_fmt, frames[0])


if __name__ == "__main__":
    main()
