#!/usr/bin/env python3
"""
Public Database Video Codec Benchmark Matrix (AOM CTC + Xiph Derf)
Reads unmodified .y4m sequences from scratch/public_clips/ and evaluates:
  1. Connected logos_core_shared.dll (AVX2) across 5 tuning profiles (SHA-256 bit-exact)
  2. Compiled C11 Square-GF vs Rectangular-GF A/B on Frame 0 Luma (memcmp bit-exact)
"""

import ctypes
import os
import hashlib
import shutil
import subprocess
import time
from pathlib import Path

LOGOS_DLL = Path(os.environ.get("LOGOS_DLL", str(Path(__file__).resolve().parents[3] / "logos_codec" / "build" / "logos_core_shared.dll")))
RECT_DLL = Path(__file__).resolve().parent / "rect_gf_bench.dll"
CLIPS_DIR = Path(os.environ.get("LOGOS_CLIPS_DIR", str(Path(__file__).resolve().parent / "public_clips")))

LIB = ctypes.CDLL(str(LOGOS_DLL))
RLIB = ctypes.CDLL(str(RECT_DLL))

PIX_RGB24 = 0
PIX_NV12 = 3
PIX_I420 = 4
PIX_I444 = 5
PIX_NAMES = {PIX_RGB24: "RGB24", PIX_NV12: "NV12", PIX_I420: "I420", PIX_I444: "I444"}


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


def parse_y4m_lossless(path: Path, max_frames: int = 20):
    data = path.read_bytes()
    nl = data.find(b"\n")
    hdr = data[:nl].decode("ascii").split()
    w = h = 0
    cs = "420"
    for tok in hdr:
        if tok.startswith("W"):
            w = int(tok[1:])
        elif tok.startswith("H"):
            h = int(tok[1:])
        elif tok.startswith("C"):
            cs = tok[1:]
    if cs.startswith("444"):
        fmt = PIX_I444
        fsz = w * h * 3
    else:
        fmt = PIX_I420
        cw, ch = (w + 1) // 2, (h + 1) // 2
        fsz = w * h + 2 * cw * ch

    frames = []
    pos = nl + 1
    while pos < len(data) and len(frames) < max_frames:
        fnl = data.find(b"\n", pos)
        if fnl < 0:
            break
        if not data[pos:fnl].startswith(b"FRAME"):
            break
        start = fnl + 1
        if start + fsz > len(data):
            break
        frames.append(data[start : start + fsz])
        pos = start + fsz
    return w, h, fmt, frames


def load_ffmpeg_rgb(path: Path, w: int, h: int, max_frames: int = 16):
    ff = shutil.which("ffmpeg")
    cmd = [ff, "-v", "error", "-i", str(path), "-frames:v", str(max_frames), "-f", "rawvideo", "-pix_fmt", "rgb24", "pipe:1"]
    raw = subprocess.run(cmd, capture_output=True, check=True).stdout
    fsz = w * h * 3
    nf = len(raw) // fsz
    return [raw[i * fsz : (i + 1) * fsz] for i in range(nf)]


def make_view(buf_arr, w: int, h: int, fmt: int) -> LogosFrameView:
    fv = LogosFrameView()
    fv.width = w
    fv.height = h
    fv.fmt = fmt
    base = ctypes.cast(buf_arr, ctypes.POINTER(ctypes.c_uint8))
    addr = ctypes.addressof(buf_arr)
    if fmt == PIX_RGB24:
        fv.data[0] = base
        fv.linesize[0] = w * 3
    elif fmt == PIX_I420:
        y_sz = w * h
        cw, ch = (w + 1) // 2, (h + 1) // 2
        u_sz = cw * ch
        fv.data[0] = base
        fv.data[1] = ctypes.cast(addr + y_sz, ctypes.POINTER(ctypes.c_uint8))
        fv.data[2] = ctypes.cast(addr + y_sz + u_sz, ctypes.POINTER(ctypes.c_uint8))
        fv.linesize[0] = w
        fv.linesize[1] = fv.linesize[2] = cw
    elif fmt == PIX_I444:
        p_sz = w * h
        fv.data[0] = base
        fv.data[1] = ctypes.cast(addr + p_sz, ctypes.POINTER(ctypes.c_uint8))
        fv.data[2] = ctypes.cast(addr + 2 * p_sz, ctypes.POINTER(ctypes.c_uint8))
        fv.linesize[0] = fv.linesize[1] = fv.linesize[2] = w
    return fv


def make_mut(buf_arr, w: int, h: int, fmt: int) -> LogosFrameMut:
    fm = LogosFrameMut()
    fm.width = w
    fm.height = h
    fm.fmt = fmt
    base = ctypes.cast(buf_arr, ctypes.POINTER(ctypes.c_uint8))
    addr = ctypes.addressof(buf_arr)
    if fmt == PIX_RGB24:
        fm.data[0] = base
        fm.linesize[0] = w * 3
    elif fmt == PIX_I420:
        y_sz = w * h
        cw, ch = (w + 1) // 2, (h + 1) // 2
        u_sz = cw * ch
        fm.data[0] = base
        fm.data[1] = ctypes.cast(addr + y_sz, ctypes.POINTER(ctypes.c_uint8))
        fm.data[2] = ctypes.cast(addr + y_sz + u_sz, ctypes.POINTER(ctypes.c_uint8))
        fm.linesize[0] = w
        fm.linesize[1] = fm.linesize[2] = cw
    elif fmt == PIX_I444:
        p_sz = w * h
        fm.data[0] = base
        fm.data[1] = ctypes.cast(addr + p_sz, ctypes.POINTER(ctypes.c_uint8))
        fm.data[2] = ctypes.cast(addr + 2 * p_sz, ctypes.POINTER(ctypes.c_uint8))
        fm.linesize[0] = fm.linesize[1] = fm.linesize[2] = w
    return fm


def run_bench_cell(cname: str, w: int, h: int, fmt: int, frames: list[bytes], cfg: LogosCodecCfg):
    nf = len(frames)
    fsz = len(frames[0])
    ctx = LIB.logos_ctx_create(w, h, cfg.num_threads)
    if not ctx:
        raise RuntimeError(f"logos_ctx_create failed on {cname}")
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
                raise RuntimeError(f"Encode failed on {cname} f={i}")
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
                raise RuntimeError(f"Decode failed on {cname} f={i}: {dlen} != {fsz}")
        t3 = time.perf_counter()

        for i in range(nf):
            if hashlib.sha256(frames[i]).digest() != hashlib.sha256(bytes(dec_arrs[i])).digest():
                raise AssertionError(f"SHA-256 mismatch on {cname} f={i}")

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


def run_rect_gf_ab(cname: str, w: int, h: int, fmt: int, frame0: bytes):
    plane = frame0[1 : w * h * 3 : 3] if fmt == PIX_RGB24 else frame0[: w * h]
    parr = (ctypes.c_uint8 * len(plane)).from_buffer_copy(plane)
    rep_sq, rep_rc = RectGfReport(), RectGfReport()
    assert RLIB.bench_plane_gf_shapes(parr, w, h, 0, 1, ctypes.byref(rep_sq)) == 1
    assert RLIB.bench_plane_gf_shapes(parr, w, h, 1, 1, ctypes.byref(rep_rc)) == 1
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
    print(f"LOGOS Public AOM CTC + Xiph Derf Matrix | SIMD ISA: {LIB.logos_simd_isa_name().decode('ascii')}")

    configs = [
        ("UF_N32_T4_noIBC_noGF",  LogosCodecCfg(0, 32, 4,  0, 2, False, True, True)),
        ("BAL_N32_T4_IBC12_noGF", LogosCodecCfg(1, 32, 4, 12, 2, False, True, True)),
        ("BAL_N32_T8_IBC12_noGF", LogosCodecCfg(1, 32, 8, 12, 2, False, True, True)),
        ("BAL_N16_T4_IBC12_noGF", LogosCodecCfg(1, 16, 4, 12, 2, False, True, True)),
        ("MAX_N16_T4_IBC12_GF",   LogosCodecCfg(2, 16, 4, 12, 2, True,  True, True)),
    ]

    files = [
        ("MobileScreen_1078x2220",   CLIPS_DIR / "MobileScreen_1078x2220_420.y4m",  False),
        ("Debugging_1920x1080_SCC",  CLIPS_DIR / "Debugging_1920x1080_420.y4m",     False),
        ("Debugging_1920x1080_RGB",  CLIPS_DIR / "Debugging_1920x1080_420.y4m",     True),
        ("Wikipedia_1920x1080_SCC",  CLIPS_DIR / "Wikipedia_1920x1080_420.y4m",     False),
        ("MINECRAFT_1920x1080_60",   CLIPS_DIR / "MINECRAFT_1920x1080_420.y4m",     False),
        ("CosmosCinema_2048x858",    CLIPS_DIR / "CosmosCinema_2048x858_420.y4m",   False),
        ("DucksTakeOff_720p_I444",   CLIPS_DIR / "DucksTakeOff_1280x720_444.y4m",   False),
        ("NoiseOcean_1920x1080_60",  CLIPS_DIR / "NoiseOcean_1920x1080_420.y4m",    False),
        ("Johnny_1280x720_60",       CLIPS_DIR / "Johnny_1280x720_420.y4m",         False),
        ("CrowdRun_4K_3840x2160",    CLIPS_DIR / "CrowdRun_3840x2160_420.y4m",      False),
    ]

    for cname, path, as_rgb in files:
        w, h, fmt, frames = parse_y4m_lossless(path, max_frames=16)
        if as_rgb:
            frames = load_ffmpeg_rgb(path, w, h, max_frames=min(16, len(frames)))
            fmt = PIX_RGB24
        raw_mib = len(frames) * len(frames[0]) / (1024 * 1024)
        print(f"\n=== PUBLIC CLIP: {cname} ({w}x{h} {PIX_NAMES[fmt]}, {len(frames)}f, {raw_mib:.2f} MiB) ===")
        print(f"{'Config':22} | {'Comp MiB':>8} | {'Sav%':>7} | {'Ratio':>6} | {'Enc FPS':>7} | {'Dec FPS':>7} | {'Enc MB/s':>8} | {'Dec MB/s':>8}")
        print("-" * 92)
        for cfg_name, cfg in configs:
            r = run_bench_cell(cname, w, h, fmt, frames, cfg)
            print(
                f"{cfg_name:22} | {r['comp_mib']:8.3f} | {r['sav_pct']:+6.2f}% | {r['ratio']:5.2f}x | "
                f"{r['enc_fps']:7.1f} | {r['dec_fps']:7.1f} | {r['enc_mbs']:8.1f} | {r['dec_mbs']:8.1f}"
            )
        run_rect_gf_ab(cname, w, h, fmt, frames[0])


if __name__ == "__main__":
    main()
