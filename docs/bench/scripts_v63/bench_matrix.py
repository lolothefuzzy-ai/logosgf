#!/usr/bin/env python3
"""
Out-of-repo LOGOS Codec Tuning Matrix Benchmark
Connects directly to compiled logos_core_shared.dll via ctypes (zero repo edits).
Tests speed (Enc/Dec FPS & MB/s) and size (Sav%, Ratio) across parameter combinations
on clips of different form factors, pixel formats, and content types, with SHA-256 verification.
"""

import ctypes
import hashlib
import os
import shutil
import subprocess
import sys
import time
from pathlib import Path

DLL_PATH = Path(os.environ.get("LOGOS_DLL", str(Path(__file__).resolve().parents[3] / "logos_codec" / "build" / "logos_core_shared.dll")))
LIB = ctypes.CDLL(str(DLL_PATH))

# Pixel formats (logos_pixfmt_t)
PIX_RGB24 = 0
PIX_BGRX32 = 1
PIX_BGRA32 = 2
PIX_NV12 = 3
PIX_I420 = 4
PIX_I444 = 5

PIX_NAMES = {
    PIX_RGB24: "RGB24",
    PIX_BGRX32: "BGRX32",
    PIX_BGRA32: "BGRA32",
    PIX_NV12: "NV12",
    PIX_I420: "I420",
    PIX_I444: "I444",
}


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
    ctypes.POINTER(LogosFrameView),  # wait: unused; actually LogosFrameMut below
]
LIB.logos_decompress_frame.argtypes = [
    ctypes.c_void_p,
    ctypes.POINTER(ctypes.c_uint8),
    ctypes.c_size_t,
    ctypes.POINTER(LogosFrameView),
    ctypes.POINTER(LogosFrameMut),
    ctypes.c_int,
]
LIB.logos_decompress_frame.restype = ctypes.c_size_t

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
    elif fmt in (PIX_BGRX32, PIX_BGRA32):
        fv.data[0] = base
        fv.linesize[0] = w * 4
    elif fmt == PIX_NV12:
        y_sz = w * h
        fv.data[0] = base
        fv.data[1] = ctypes.cast(base_addr + y_sz, ctypes.POINTER(ctypes.c_uint8))
        fv.linesize[0] = w
        fv.linesize[1] = ((w + 1) // 2) * 2
    elif fmt == PIX_I444:
        p_sz = w * h
        fv.data[0] = base
        fv.data[1] = ctypes.cast(base_addr + p_sz, ctypes.POINTER(ctypes.c_uint8))
        fv.data[2] = ctypes.cast(base_addr + 2 * p_sz, ctypes.POINTER(ctypes.c_uint8))
        fv.linesize[0] = fv.linesize[1] = fv.linesize[2] = w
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
    elif fmt in (PIX_BGRX32, PIX_BGRA32):
        fm.data[0] = base
        fm.linesize[0] = w * 4
    elif fmt == PIX_NV12:
        y_sz = w * h
        fm.data[0] = base
        fm.data[1] = ctypes.cast(base_addr + y_sz, ctypes.POINTER(ctypes.c_uint8))
        fm.linesize[0] = w
        fm.linesize[1] = ((w + 1) // 2) * 2
    elif fmt == PIX_I444:
        p_sz = w * h
        fm.data[0] = base
        fm.data[1] = ctypes.cast(base_addr + p_sz, ctypes.POINTER(ctypes.c_uint8))
        fm.data[2] = ctypes.cast(base_addr + 2 * p_sz, ctypes.POINTER(ctypes.c_uint8))
        fm.linesize[0] = fm.linesize[1] = fm.linesize[2] = w
    return fm


# ---------------------------------------------------------------------------
# Multi-Form-Factor Clip Generators
# ---------------------------------------------------------------------------
def gen_ffmpeg_clip(filter_expr: str, w: int, h: int, nf: int, pix_fmt_ff: str, logos_fmt: int):
    ff = shutil.which("ffmpeg")
    if not ff:
        return None
    cmd = [
        ff, "-v", "error", "-f", "lavfi", "-i", filter_expr,
        "-frames:v", str(nf), "-f", "rawvideo", "-pix_fmt", pix_fmt_ff, "pipe:1"
    ]
    raw = subprocess.run(cmd, capture_output=True, check=True).stdout
    fsz = LIB.logos_frame_raw_bytes(w, h, logos_fmt)
    return [raw[i * fsz : (i + 1) * fsz] for i in range(nf)]


def gen_rgb_desktop_clip(w: int, h: int, nf: int):
    """720p 16:9 Desktop/IDE scrolling UI with sharp panels, text-like bars, and moving cursor."""
    frames = []
    base = bytearray(w * h * 3)
    for y in range(h):
        for x in range(w):
            idx = (y * w + x) * 3
            if y < 36:
                base[idx:idx+3] = b"\x16\x1b\x22"
            elif x < 200:
                base[idx:idx+3] = b"\x0d\x11\x17" if ((y // 24) % 2 == 0) else b"\x12\x17\x20"
            elif (y % 20 < 10) and (220 <= x < 220 + ((y * 17) % 600)):
                base[idx:idx+3] = b"\x79\xc0\xff" if ((x // 16) % 3 == 0) else b"\xa5\xd6\xff"
            else:
                base[idx:idx+3] = b"\x0d\x11\x17"
    stride = w * 3
    for f in range(nf):
        buf = bytearray(base)
        # Scroll main editor pane vertically by 4 px/frame
        shift_y = (f * 4) % (h - 40)
        for y in range(40, h):
            src_y = 40 + ((y - 40 + shift_y) % (h - 40))
            buf[y * stride + 210 * 3 : (y + 1) * stride] = base[src_y * stride + 210 * 3 : (src_y + 1) * stride]
        # Moving highlight bar / cursor
        cx = 260 + f * 18
        cy = 120 + f * 6
        for dy in range(24):
            if cy + dy < h:
                for dx in range(24):
                    if cx + dx < w:
                        i = ((cy + dy) * w + (cx + dx)) * 3
                        buf[i:i+3] = b"\x3f\xb9\x50"
        frames.append(bytes(buf))
    return frames


def gen_bgra_overlay_clip(w: int, h: int, nf: int):
    """1080p BGRA32 HUD/alpha overlay with moving translucent widgets."""
    frames = []
    fsz = w * h * 4
    base = bytearray(fsz)
    for y in range(h):
        for x in range(w):
            i = (y * w + x) * 4
            if x < 260 or y > h - 140:
                base[i] = 40; base[i+1] = 28; base[i+2] = 20; base[i+3] = 210
            else:
                base[i] = 0; base[i+1] = 0; base[i+2] = 0; base[i+3] = 255
    for f in range(nf):
        buf = bytearray(base)
        bx = 340 + f * 24
        by = 180 + f * 8
        for dy in range(120):
            if by + dy < h:
                for dx in range(240):
                    if bx + dx < w:
                        i = ((by + dy) * w + (bx + dx)) * 4
                        buf[i] = 220; buf[i+1] = 140; buf[i+2] = 40; buf[i+3] = 180
        frames.append(bytes(buf))
    return frames


def gen_portrait_text_clip(w: int, h: int, nf: int):
    """9:16 Portrait Mobile I444 scrolling cards + text blocks."""
    frames = []
    p_sz = w * h
    y0 = bytearray(p_sz)
    u0 = bytearray([128] * p_sz)
    v0 = bytearray([128] * p_sz)
    for y in range(h):
        band = (y // 160) % 2
        for x in range(w):
            i = y * w + x
            if 32 <= x < w - 32 and (y % 160) >= 16 and (y % 160) < 144:
                if ((y % 160) % 24 < 12) and (56 <= x < w - 80) and ((x // 12 + y) % 5 != 0):
                    y0[i] = 230 if band == 0 else 20
                else:
                    y0[i] = 32 if band == 0 else 238
                u0[i] = 118 if band == 0 else 136
                v0[i] = 140 if band == 0 else 120
            else:
                y0[i] = 16
    for f in range(nf):
        dy = (f * 12) % h
        yy = y0[dy * w :] + y0[: dy * w]
        uu = u0[dy * w :] + u0[: dy * w]
        vv = v0[dy * w :] + v0[: dy * w]
        frames.append(bytes(yy + uu + vv))
    return frames


def gen_ultrawide_noisy_pan(w: int, h: int, nf: int):
    """21:9 Ultrawide NV12 smooth gradient + deterministic sensor noise + horizontal pan."""
    fsz = LIB.logos_frame_raw_bytes(w, h, PIX_NV12)
    y_sz = w * h
    base_y = bytearray(y_sz)
    rng = 0x9E3779B9
    for y in range(h):
        for x in range(w):
            rng = (rng * 1664525 + 1013904223) & 0xFFFFFFFF
            noise = ((rng >> 28) & 7) - 3
            val = max(16, min(235, 40 + (x * 160) // w + (y * 30) // h + noise))
            base_y[y * w + x] = val
    uv = bytes([128] * (fsz - y_sz))
    frames = []
    for f in range(nf):
        dx = (f * 6) % w
        yy = bytearray(y_sz)
        for y in range(h):
            row = base_y[y * w : (y + 1) * w]
            yy[y * w : (y + 1) * w] = row[dx:] + row[:dx]
        frames.append(bytes(yy) + uv)
    return frames


def gen_square_dithered(w: int, h: int, nf: int):
    """1:1 Square RGB24 dithered pattern + diagonal pan."""
    frames = []
    base = bytearray(w * h * 3)
    for y in range(h):
        for x in range(w):
            i = (y * w + x) * 3
            dith = ((x ^ y) & 3) * 18
            base[i] = min(255, (x // 2) + dith)
            base[i+1] = min(255, (y // 2) + dith)
            base[i+2] = min(255, ((x + y) // 4) + dith)
    for f in range(nf):
        dx = (f * 3) % w
        dy = (f * 2) % h
        out = bytearray(w * h * 3)
        for y in range(h):
            sy = (y + dy) % h
            srow = base[sy * w * 3 : (sy + 1) * w * 3]
            off = dx * 3
            out[y * w * 3 : (y + 1) * w * 3] = srow[off:] + srow[:off]
        frames.append(bytes(out))
    return frames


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
                raise RuntimeError(f"Encode failed on {clip_name} frame {i}")
            comp_blobs.append(bytes(comp_buf[:clen]))
        t1 = time.perf_counter()

        # Decode with SHA-256 verification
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
                raise RuntimeError(f"Decode failed on {clip_name} frame {i}: {dlen} != {fsz}")
        t3 = time.perf_counter()

        for i in range(nf):
            if hashlib.sha256(frames[i]).digest() != hashlib.sha256(bytes(dec_arrs[i])).digest():
                raise AssertionError(f"SHA-256 mismatch on {clip_name} frame {i}")

        raw_total = fsz * nf
        comp_total = sum(len(b) for b in comp_blobs)
        sav_pct = (raw_total - comp_total) / raw_total * 100.0
        ratio = raw_total / comp_total
        enc_s = max(1e-6, t1 - t0)
        dec_s = max(1e-6, t3 - t2)
        return {
            "raw_mib": raw_total / (1024 * 1024),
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


def main():
    print(f"LOGOS Tuning Matrix | SIMD ISA: {LIB.logos_simd_isa_name().decode('ascii')}")
    clips = []

    ff_1080 = gen_ffmpeg_clip("testsrc2=size=1920x1080:rate=60", 1920, 1080, 20, "nv12", PIX_NV12)
    if ff_1080:
        clips.append(("1080p_16x9_NV12_testsrc2", 1920, 1080, PIX_NV12, ff_1080))
    clips.append(("720p_16x9_RGB24_DesktopUI", 1280, 720, PIX_RGB24, gen_rgb_desktop_clip(1280, 720, 16)))
    clips.append(("1080p_16x9_BGRA32_HUD", 1920, 1080, PIX_BGRA32, gen_bgra_overlay_clip(1920, 1080, 12)))
    clips.append(("Mobile_9x16_I444_Text", 720, 1280, PIX_I444, gen_portrait_text_clip(720, 1280, 16)))
    clips.append(("Ultrawide_21x9_NV12_Pan", 1680, 720, PIX_NV12, gen_ultrawide_noisy_pan(1680, 720, 16)))
    clips.append(("Square_1x1_RGB24_Dither", 512, 512, PIX_RGB24, gen_square_dithered(512, 512, 20)))

    # Parameter tuning matrix
    configs = [
        ("UF_N32_T4_noIBC_noGF",   LogosCodecCfg(0, 32, 4,  0, 2, False, True, True)),
        ("BAL_N32_T4_IBC12_noGF",  LogosCodecCfg(1, 32, 4, 12, 2, False, True, True)),
        ("BAL_N32_T8_IBC12_noGF",  LogosCodecCfg(1, 32, 8, 12, 2, False, True, True)),
        ("BAL_N16_T4_IBC12_noGF",  LogosCodecCfg(1, 16, 4, 12, 2, False, True, True)),
        ("MAX_N16_T4_IBC12_GF",    LogosCodecCfg(2, 16, 4, 12, 2, True,  True, True)),
        ("MAX_N16_T4_IBC14_1w_GF", LogosCodecCfg(2, 16, 4, 14, 1, True,  True, True)),
    ]

    for cname, w, h, fmt, frames in clips:
        print(f"\n=== {cname} ({w}x{h} {PIX_NAMES[fmt]}, {len(frames)}f, {len(frames)*len(frames[0])/(1024*1024):.2f} MiB) ===")
        print(f"{'Config':24} | {'Comp MiB':>8} | {'Sav%':>7} | {'Ratio':>7} | {'Enc FPS':>7} | {'Dec FPS':>7} | {'Enc MB/s':>8} | {'Dec MB/s':>8}")
        print("-" * 96)
        for cfg_name, cfg in configs:
            r = run_bench_cell(cname, w, h, fmt, frames, cfg)
            print(
                f"{cfg_name:24} | {r['comp_mib']:8.3f} | {r['sav_pct']:+6.2f}% | {r['ratio']:6.2f}x | "
                f"{r['enc_fps']:7.1f} | {r['dec_fps']:7.1f} | {r['enc_mbs']:8.1f} | {r['dec_mbs']:8.1f}"
            )


if __name__ == "__main__":
    main()
