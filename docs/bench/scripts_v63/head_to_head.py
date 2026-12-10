#!/usr/bin/env python3
"""
Head-to-Head Frontier Lossless Codec Benchmark (Out-of-Repo)
Compares LOGOS v6.3 (logos_core_shared.dll AVX2) vs:
  UtVideo, MagicYUV, FFV1 (AC), x264 Lossless (Ultrafast & Medium),
  x265 Lossless (Fast), and libaom-av1 Lossless (cpu-used 6)
across 6 diverse uncompressed AOM CTC + Xiph Derf sequences with SHA-256 verification.
"""

import ctypes
import hashlib
import json
import os
import shutil
import subprocess
import tempfile
import time
from pathlib import Path

LOGOS_DLL = Path(os.environ.get("LOGOS_DLL", str(Path(__file__).resolve().parents[3] / "logos_codec" / "build" / "logos_core_shared.dll")))
CLIPS_DIR = Path(os.environ.get("LOGOS_CLIPS_DIR", str(Path(__file__).resolve().parent / "public_clips")))
OUT_JSON = Path(__file__).resolve().parent / "head_to_head_results.json"

LIB = ctypes.CDLL(str(LOGOS_DLL))
PIX_RGB24, PIX_NV12, PIX_I420, PIX_I444 = 0, 3, 4, 5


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
LIB.logos_ctx_create.argtypes = [ctypes.c_int, ctypes.c_int, ctypes.c_int]
LIB.logos_ctx_create.restype = ctypes.c_void_p
LIB.logos_ctx_destroy.argtypes = [ctypes.c_void_p]
LIB.logos_compress_frame.argtypes = [
    ctypes.c_void_p, ctypes.POINTER(LogosFrameView), ctypes.POINTER(LogosFrameView),
    ctypes.POINTER(LogosCodecCfg), ctypes.POINTER(ctypes.c_uint8), ctypes.c_size_t, ctypes.POINTER(LogosFrameStats),
]
LIB.logos_compress_frame.restype = ctypes.c_size_t
LIB.logos_decompress_frame.argtypes = [
    ctypes.c_void_p, ctypes.POINTER(ctypes.c_uint8), ctypes.c_size_t,
    ctypes.POINTER(LogosFrameView), ctypes.POINTER(LogosFrameMut), ctypes.c_int,
]
LIB.logos_decompress_frame.restype = ctypes.c_size_t
LIB.logos_gf_init()


def parse_y4m_lossless(path: Path, max_frames: int = 16):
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
        fmt, ff_fmt = PIX_I444, "yuv444p"
        fsz = w * h * 3
    else:
        fmt, ff_fmt = PIX_I420, "yuv420p"
        cw, ch = (w + 1) // 2, (h + 1) // 2
        fsz = w * h + 2 * cw * ch

    frames = []
    pos = nl + 1
    while pos < len(data) and len(frames) < max_frames:
        fnl = data.find(b"\n", pos)
        if fnl < 0 or not data[pos:fnl].startswith(b"FRAME"):
            break
        start = fnl + 1
        if start + fsz > len(data):
            break
        frames.append(data[start : start + fsz])
        pos = start + fsz
    return w, h, fmt, ff_fmt, frames


def load_ffmpeg_rgb(path: Path, w: int, h: int, max_frames: int = 16):
    ff = shutil.which("ffmpeg")
    cmd = [ff, "-v", "error", "-i", str(path), "-frames:v", str(max_frames), "-f", "rawvideo", "-pix_fmt", "rgb24", "pipe:1"]
    raw = subprocess.run(cmd, capture_output=True, check=True).stdout
    fsz = w * h * 3
    nf = len(raw) // fsz
    return [raw[i * fsz : (i + 1) * fsz] for i in range(nf)]


def make_view(buf_arr, w: int, h: int, fmt: int) -> LogosFrameView:
    fv = LogosFrameView()
    fv.width, fv.height, fv.fmt = w, h, fmt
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
        fv.linesize[0], fv.linesize[1], fv.linesize[2] = w, cw, cw
    elif fmt == PIX_I444:
        p_sz = w * h
        fv.data[0] = base
        fv.data[1] = ctypes.cast(addr + p_sz, ctypes.POINTER(ctypes.c_uint8))
        fv.data[2] = ctypes.cast(addr + 2 * p_sz, ctypes.POINTER(ctypes.c_uint8))
        fv.linesize[0] = fv.linesize[1] = fv.linesize[2] = w
    return fv


def make_mut(buf_arr, w: int, h: int, fmt: int) -> LogosFrameMut:
    fm = LogosFrameMut()
    fm.width, fm.height, fm.fmt = w, h, fmt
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
        fm.linesize[0], fm.linesize[1], fm.linesize[2] = w, cw, cw
    elif fmt == PIX_I444:
        p_sz = w * h
        fm.data[0] = base
        fm.data[1] = ctypes.cast(addr + p_sz, ctypes.POINTER(ctypes.c_uint8))
        fm.data[2] = ctypes.cast(addr + 2 * p_sz, ctypes.POINTER(ctypes.c_uint8))
        fm.linesize[0] = fm.linesize[1] = fm.linesize[2] = w
    return fm


def bench_logos(w: int, h: int, fmt: int, frames: list[bytes], cfg: LogosCodecCfg):
    nf, fsz = len(frames), len(frames[0])
    ctx = LIB.logos_ctx_create(w, h, cfg.num_threads)
    try:
        in_arrs = [(ctypes.c_uint8 * fsz).from_buffer_copy(f) for f in frames]
        in_views = [make_view(a, w, h, fmt) for a in in_arrs]
        cap = fsz * 2 + 131072
        cbuf = (ctypes.c_uint8 * cap)()
        blobs = []
        st = LogosFrameStats()

        t0 = time.perf_counter()
        for i in range(nf):
            prev_p = ctypes.byref(in_views[i - 1]) if i > 0 else None
            n = LIB.logos_compress_frame(ctx, ctypes.byref(in_views[i]), prev_p, ctypes.byref(cfg), cbuf, cap, ctypes.byref(st))
            if n == 0:
                return None
            blobs.append(bytes(cbuf[:n]))
        t1 = time.perf_counter()

        dec_arrs = [(ctypes.c_uint8 * fsz)() for _ in range(nf)]
        dec_muts = [make_mut(a, w, h, fmt) for a in dec_arrs]
        dec_views = [make_view(a, w, h, fmt) for a in dec_arrs]
        c_arrs = [(ctypes.c_uint8 * len(b)).from_buffer_copy(b) for b in blobs]

        t2 = time.perf_counter()
        for i in range(nf):
            prev_p = ctypes.byref(dec_views[i - 1]) if i > 0 else None
            dl = LIB.logos_decompress_frame(ctx, c_arrs[i], len(blobs[i]), prev_p, ctypes.byref(dec_muts[i]), cfg.num_threads)
            if dl != fsz:
                return None
        t3 = time.perf_counter()

        for i in range(nf):
            assert hashlib.sha256(frames[i]).digest() == hashlib.sha256(bytes(dec_arrs[i])).digest()

        raw_total = fsz * nf
        comp_total = sum(len(b) for b in blobs)
        return {
            "bytes": comp_total,
            "sav_pct": (raw_total - comp_total) / raw_total * 100.0,
            "ratio": raw_total / comp_total,
            "enc_fps": nf / max(1e-6, t1 - t0),
            "dec_fps": nf / max(1e-6, t3 - t2),
            "enc_mbs": (raw_total / (1024 * 1024)) / max(1e-6, t1 - t0),
            "dec_mbs": (raw_total / (1024 * 1024)) / max(1e-6, t3 - t2),
            "exact": True,
        }
    finally:
        LIB.logos_ctx_destroy(ctx)


def bench_ffmpeg_codec(raw_path: Path, raw_sha: bytes, w: int, h: int, nf: int, ff_fmt: str, enc_args: list[str], tmp_dir: Path, tag: str):
    ff = shutil.which("ffmpeg")
    out_file = tmp_dir / f"{tag}.mkv"
    dec_file = tmp_dir / f"{tag}_dec.raw"
    enc_cmd = [
        ff, "-v", "error", "-y", "-f", "rawvideo", "-pix_fmt", ff_fmt, "-s", f"{w}x{h}", "-r", "30", "-i", str(raw_path),
        "-threads", "4",
    ] + enc_args + [str(out_file)]

    t0 = time.perf_counter()
    p_enc = subprocess.run(enc_cmd, capture_output=True)
    t1 = time.perf_counter()
    if p_enc.returncode != 0 or not out_file.exists():
        return {"error": p_enc.stderr.decode("utf-8", errors="replace").strip()[:120], "exact": False}

    dec_cmd = [ff, "-v", "error", "-y", "-threads", "4", "-i", str(out_file), "-f", "rawvideo", "-pix_fmt", ff_fmt, str(dec_file)]
    t2 = time.perf_counter()
    p_dec = subprocess.run(dec_cmd, capture_output=True)
    t3 = time.perf_counter()
    if p_dec.returncode != 0 or not dec_file.exists():
        return {"error": p_dec.stderr.decode("utf-8", errors="replace").strip()[:120], "exact": False}

    dec_bytes = dec_file.read_bytes()
    dec_sha = hashlib.sha256(dec_bytes).digest()
    exact = (dec_sha == raw_sha)
    raw_total = raw_path.stat().st_size
    comp_bytes = out_file.stat().st_size
    enc_s = max(1e-6, t1 - t0)
    dec_s = max(1e-6, t3 - t2)
    try:
        dec_file.unlink()
        out_file.unlink()
    except OSError:
        pass

    return {
        "bytes": comp_bytes,
        "sav_pct": (raw_total - comp_bytes) / raw_total * 100.0,
        "ratio": raw_total / comp_bytes,
        "enc_fps": nf / enc_s,
        "dec_fps": nf / dec_s,
        "enc_mbs": (raw_total / (1024 * 1024)) / enc_s,
        "dec_mbs": (raw_total / (1024 * 1024)) / dec_s,
        "exact": exact,
    }


def main():
    clips = [
        ("Debugging_1920x1080_SCC",  CLIPS_DIR / "Debugging_1920x1080_420.y4m",  False),
        ("Debugging_1920x1080_RGB",  CLIPS_DIR / "Debugging_1920x1080_420.y4m",  True),
        ("MobileScreen_1078x2220",   CLIPS_DIR / "MobileScreen_1078x2220_420.y4m", False),
        ("MINECRAFT_1920x1080_60",   CLIPS_DIR / "MINECRAFT_1920x1080_420.y4m",  False),
        ("NoiseOcean_1920x1080_60",  CLIPS_DIR / "NoiseOcean_1920x1080_420.y4m", False),
        ("DucksTakeOff_720p_I444",   CLIPS_DIR / "DucksTakeOff_1280x720_444.y4m", False),
    ]

    results = []
    with tempfile.TemporaryDirectory() as td:
        tmp_dir = Path(td)
        for cname, path, as_rgb in clips:
            w, h, fmt, ff_fmt, frames = parse_y4m_lossless(path, max_frames=16)
            if as_rgb:
                frames = load_ffmpeg_rgb(path, w, h, max_frames=len(frames))
                fmt, ff_fmt = PIX_RGB24, "rgb24"

            raw_blob = b"".join(frames)
            raw_sha = hashlib.sha256(raw_blob).digest()
            raw_path = tmp_dir / f"{cname}.raw"
            raw_path.write_bytes(raw_blob)
            raw_mib = len(raw_blob) / (1024 * 1024)

            print(f"\n=== HEAD-TO-HEAD: {cname} ({w}x{h} {ff_fmt}, {len(frames)}f, {raw_mib:.2f} MiB) ===")
            print(f"{'Codec':20} | {'Size MiB':>8} | {'Sav%':>7} | {'Ratio':>6} | {'Enc FPS':>7} | {'Dec FPS':>7} | {'Enc MB/s':>8} | {'Dec MB/s':>8} | Verify")
            print("-" * 102)

            clip_res = {"clip": cname, "res": f"{w}x{h}", "fmt": ff_fmt, "frames": len(frames), "raw_mib": round(raw_mib, 2), "codecs": {}}

            # LOGOS configs
            logos_cfgs = [
                ("LOGOS_BAL_N32_T4",  LogosCodecCfg(1, 32, 4, 12, 2, False, True, True)),
                ("LOGOS_BAL_N16_T4",  LogosCodecCfg(1, 16, 4, 12, 2, False, True, True)),
                ("LOGOS_MAX_N16_GF",  LogosCodecCfg(2, 16, 4, 12, 2, True,  True, True)),
            ]
            for name, cfg in logos_cfgs:
                r = bench_logos(w, h, fmt, frames, cfg)
                clip_res["codecs"][name] = r
                print(f"{name:20} | {r['bytes']/(1024*1024):8.3f} | {r['sav_pct']:+6.2f}% | {r['ratio']:5.2f}x | {r['enc_fps']:7.1f} | {r['dec_fps']:7.1f} | {r['enc_mbs']:8.1f} | {r['dec_mbs']:8.1f} | {'SHA-256 EXACT' if r['exact'] else 'FAIL'}")

            # Frontier codecs
            is_rgb = (fmt == PIX_RGB24)
            ff_codecs = [
                ("UtVideo",      ["-c:v", "utvideo"]),
                ("MagicYUV",     ["-c:v", "magicyuv"]),
                ("FFV1_AC",      ["-c:v", "ffv1", "-level", "3", "-coder", "1", "-context", "1", "-g", "250"]),
                ("x264_LL_UF",   ["-c:v", "libx264rgb" if is_rgb else "libx264", "-qp", "0", "-preset", "ultrafast"]),
                ("x264_LL_Med",  ["-c:v", "libx264rgb" if is_rgb else "libx264", "-qp", "0", "-preset", "medium"]),
                ("x265_LL_Fast", ["-c:v", "libx265", "-x265-params", "lossless=1:log-level=error", "-preset", "fast"] + (["-pix_fmt", "gbrp"] if is_rgb else [])),
                ("AV1_LL_cpu8",  ["-c:v", "libaom-av1", "-aom-params", "lossless=1", "-cpu-used", "8", "-row-mt", "1"] + (["-pix_fmt", "gbrp"] if is_rgb else [])),
            ]
            for name, args in ff_codecs:
                r = bench_ffmpeg_codec(raw_path, raw_sha, w, h, len(frames), ff_fmt, args, tmp_dir, f"{cname}_{name}")
                clip_res["codecs"][name] = r
                if "bytes" in r:
                    ver = "SHA-256 EXACT" if r["exact"] else "LOSSY/MISMATCH!"
                    print(f"{name:20} | {r['bytes']/(1024*1024):8.3f} | {r['sav_pct']:+6.2f}% | {r['ratio']:5.2f}x | {r['enc_fps']:7.1f} | {r['dec_fps']:7.1f} | {r['enc_mbs']:8.1f} | {r['dec_mbs']:8.1f} | {ver}")
                else:
                    print(f"{name:20} | ERROR: {r['error']}")

            results.append(clip_res)

    OUT_JSON.write_text(json.dumps(results, indent=2), encoding="utf-8")
    print(f"\nSaved structured head-to-head results to {OUT_JSON}")


if __name__ == "__main__":
    main()
