#!/usr/bin/env python3
"""
LOGOS Standalone Interactive Encode / Decoupled Decode Test Harness Server
Zero shared in-memory state between /encode and /decode:
the ONLY artifact crossing between them is the exported .logos file on disk.
"""

import base64
import ctypes
import hashlib
import http.server
import json
import os
import shutil
import socketserver
import struct
import subprocess
import sys
import time
import urllib.parse
import zlib
from pathlib import Path

ROOT_DIR = Path(__file__).resolve().parent.parent
BUILD_DIR = ROOT_DIR / "build"
TEST_INPUTS_DIR = ROOT_DIR / "test_inputs"
UI_DIR = ROOT_DIR / "tools" / "ui"


# ---------------------------------------------------------------------------
# Load native C11 logos_core_shared.dll via ctypes
# ---------------------------------------------------------------------------
def _load_logos_dll():
    candidates = [
        BUILD_DIR / "logos_core_shared.dll",
        BUILD_DIR / "liblogos_core_shared.so",
        BUILD_DIR / "liblogos_core_shared.dylib",
    ]
    for c in candidates:
        if c.exists():
            return ctypes.CDLL(str(c))
    raise FileNotFoundError(
        f"Could not find logos_core_shared library in {BUILD_DIR}. Run build.bat first."
    )


LIB = _load_logos_dll()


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


class LogosBufferStats(ctypes.Structure):
    _fields_ = [
        ("raw_bytes", ctypes.c_uint64),
        ("comp_bytes", ctypes.c_uint64),
        ("total_tiles", ctypes.c_uint64),
        ("idle_const_tiles", ctypes.c_uint64),
        ("rice_tiles", ctypes.c_uint64),
        ("pal_tiles", ctypes.c_uint64),
        ("gf_tiles", ctypes.c_uint64),
        ("raw_shield_tiles", ctypes.c_uint64),
        ("chosen_layout", ctypes.c_uint8),
    ]


class LogosLgosMeta(ctypes.Structure):
    _fields_ = [
        ("payload_type", ctypes.c_uint8),
        ("width", ctypes.c_uint16),
        ("height", ctypes.c_uint16),
        ("pix_fmt", ctypes.c_uint8),
        ("profile", ctypes.c_uint8),
        ("orig_raw_size", ctypes.c_uint64),
        ("payload_len", ctypes.c_uint32),
        ("payload_crc32", ctypes.c_uint32),
        ("orig_name", ctypes.c_char * 256),
    ]


# Bind C functions
LIB.logos_gf_init.argtypes = []
LIB.logos_gf_init.restype = None

LIB.logos_simd_isa_name.argtypes = []
LIB.logos_simd_isa_name.restype = ctypes.c_char_p

def _make_profile_cfg(profile: int, threads: int = 4) -> LogosCodecCfg:
    c = LogosCodecCfg()
    c.profile = profile
    c.num_threads = max(1, min(16, threads))
    c.ibc_ways = 2
    c.enable_best_ct = True
    c.fast_entropy_gate = True
    if profile == 0:
        c.kernel_N = 32; c.ibc_htab_pow2 = 0; c.enable_gf_fold = False
    elif profile == 2:
        c.kernel_N = 16; c.ibc_htab_pow2 = 12; c.enable_gf_fold = True
    elif profile == 3:
        c.kernel_N = 16; c.ibc_htab_pow2 = 10; c.enable_gf_fold = True
    else:
        c.kernel_N = 32; c.ibc_htab_pow2 = 12; c.enable_gf_fold = False
    return c

LIB.logos_ctx_create.argtypes = [ctypes.c_int, ctypes.c_int, ctypes.c_int]
LIB.logos_ctx_create.restype = ctypes.c_void_p

LIB.logos_ctx_destroy.argtypes = [ctypes.c_void_p]
LIB.logos_ctx_destroy.restype = None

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

LIB.logos_compress_buffer.argtypes = [
    ctypes.POINTER(ctypes.c_uint8),
    ctypes.c_size_t,
    ctypes.c_int,
    ctypes.POINTER(LogosCodecCfg),
    ctypes.POINTER(ctypes.c_uint8),
    ctypes.c_size_t,
    ctypes.POINTER(LogosBufferStats),
]
LIB.logos_compress_buffer.restype = ctypes.c_size_t

LIB.logos_decompress_buffer.argtypes = [
    ctypes.POINTER(ctypes.c_uint8),
    ctypes.c_size_t,
    ctypes.POINTER(ctypes.c_uint8),
    ctypes.c_size_t,
]
LIB.logos_decompress_buffer.restype = ctypes.c_size_t

LIB.logos_compress_pcm16.argtypes = [
    ctypes.POINTER(ctypes.c_int16),
    ctypes.c_size_t,
    ctypes.c_int,
    ctypes.POINTER(ctypes.c_uint8),
    ctypes.c_size_t,
]
LIB.logos_compress_pcm16.restype = ctypes.c_size_t

LIB.logos_decompress_pcm16.argtypes = [
    ctypes.POINTER(ctypes.c_uint8),
    ctypes.c_size_t,
    ctypes.POINTER(ctypes.c_int16),
    ctypes.c_size_t,
    ctypes.POINTER(ctypes.c_int),
]
LIB.logos_decompress_pcm16.restype = ctypes.c_size_t

LIB.logos_diff1d_compress_bp.argtypes = [
    ctypes.POINTER(ctypes.c_uint8),
    ctypes.c_size_t,
    ctypes.c_int,
    ctypes.POINTER(ctypes.c_uint8),
    ctypes.c_size_t,
]
LIB.logos_diff1d_compress_bp.restype = ctypes.c_size_t

LIB.logos_diff1d_decompress_bp.argtypes = [
    ctypes.POINTER(ctypes.c_uint8),
    ctypes.c_size_t,
    ctypes.POINTER(ctypes.c_uint8),
    ctypes.c_size_t,
    ctypes.POINTER(ctypes.c_int),
]
LIB.logos_diff1d_decompress_bp.restype = ctypes.c_size_t

LIB.logos_lgos_wrap.argtypes = [
    ctypes.POINTER(LogosLgosMeta),
    ctypes.POINTER(ctypes.c_uint8),
    ctypes.c_size_t,
    ctypes.POINTER(ctypes.c_uint8),
    ctypes.c_size_t,
]
LIB.logos_lgos_wrap.restype = ctypes.c_size_t

LIB.logos_lgos_unwrap.argtypes = [
    ctypes.POINTER(ctypes.c_uint8),
    ctypes.c_size_t,
    ctypes.POINTER(LogosLgosMeta),
    ctypes.POINTER(ctypes.POINTER(ctypes.c_uint8)),
    ctypes.POINTER(ctypes.c_size_t),
]
LIB.logos_lgos_unwrap.restype = ctypes.c_bool

LIB.logos_gf_init()


# ---------------------------------------------------------------------------
# Pure-Python PNG (8-bit RGB24) + WAV helpers (with ffmpeg fallback)
# ---------------------------------------------------------------------------
def _decode_png_rgb24_pure(data: bytes):
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        return None
    pos = 8
    w = h = bit_depth = color_type = 0
    idat = bytearray()
    while pos + 8 <= len(data):
        length = struct.unpack(">I", data[pos : pos + 4])[0]
        ctype = data[pos + 4 : pos + 8]
        cdata = data[pos + 8 : pos + 8 + length]
        pos += 12 + length
        if ctype == b"IHDR":
            w, h, bit_depth, color_type, comp, filt, inter = struct.unpack(">IIBBBBB", cdata)
            if bit_depth != 8 or color_type != 2 or comp != 0 or filt != 0 or inter != 0:
                return None
        elif ctype == b"IDAT":
            idat.extend(cdata)
        elif ctype == b"IEND":
            break
    if w == 0 or h == 0:
        return None
    raw = zlib.decompress(bytes(idat))
    stride = w * 3
    out = bytearray(h * stride)
    rpos = 0
    for y in range(h):
        ftype = raw[rpos]
        rpos += 1
        row = bytearray(raw[rpos : rpos + stride])
        rpos += stride
        prev = out[(y - 1) * stride : y * stride] if y > 0 else bytes(stride)
        if ftype == 1:  # Sub
            for x in range(3, stride):
                row[x] = (row[x] + row[x - 3]) & 0xFF
        elif ftype == 2:  # Up
            for x in range(stride):
                row[x] = (row[x] + prev[x]) & 0xFF
        elif ftype == 3:  # Average
            for x in range(stride):
                left = row[x - 3] if x >= 3 else 0
                row[x] = (row[x] + ((left + prev[x]) >> 1)) & 0xFF
        elif ftype == 4:  # Paeth
            for x in range(stride):
                a = row[x - 3] if x >= 3 else 0
                b = prev[x]
                c = prev[x - 3] if x >= 3 else 0
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                row[x] = (row[x] + pr) & 0xFF
        out[y * stride : (y + 1) * stride] = row
    return w, h, bytes(out)


def _encode_png_rgb24_pure(w: int, h: int, rgb: bytes) -> bytes:
    def chunk(tag, data):
        return (
            struct.pack(">I", len(data))
            + tag
            + data
            + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)
        )

    raw = bytearray()
    stride = w * 3
    for y in range(h):
        raw.append(0)
        raw.extend(rgb[y * stride : (y + 1) * stride])
    ihdr = struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)
    idat = zlib.compress(bytes(raw), 6)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", idat) + chunk(b"IEND", b"")


def _image_to_rgb24(data: bytes, ext: str):
    if ext == ".png":
        parsed = _decode_png_rgb24_pure(data)
        if parsed is not None:
            return parsed
    ff = shutil.which("ffmpeg")
    fp = shutil.which("ffprobe")
    if ff and fp:
        # Use ffprobe + ffmpeg stdin pipe
        import tempfile
        with tempfile.NamedTemporaryFile(suffix=ext, delete=False) as tf:
            tf.write(data)
            tpath = tf.name
        try:
            probe = subprocess.run(
                [fp, "-v", "error", "-select_streams", "v:0", "-show_entries", "stream=width,height", "-of", "csv=p=0:s=x", tpath],
                capture_output=True, text=True, check=True
            )
            w, h = [int(x) for x in probe.stdout.strip().split("x")]
            conv = subprocess.run(
                [ff, "-v", "error", "-i", tpath, "-frames:v", "1", "-f", "rawvideo", "-pix_fmt", "rgb24", "pipe:1"],
                capture_output=True, check=True
            )
            return w, h, conv.stdout
        finally:
            os.unlink(tpath)
    raise ValueError("Unsupported image format (use 8-bit RGB PNG or install ffmpeg)")


# ---------------------------------------------------------------------------
# Encode & Decode Core Functions (Strictly Decoupled)
# ---------------------------------------------------------------------------
PROFILE_MAP = {
    "ultra_fast": 0,   # LOGOS_PROFILE_ULTRA_FAST_VIDEO
    "balanced": 1,     # LOGOS_PROFILE_BALANCED
    "hybrid_gf": 2,    # LOGOS_PROFILE_MAX_RATIO_UI
    "diff1d": 3,       # 1D Differential (D0-D3 Bitplane)
}


def encode_payload(filename: str, file_bytes: bytes, profile_key: str, use_ibc: bool, wrap_lgos: bool) -> dict:
    ext = Path(filename).suffix.lower()
    isa_name = LIB.logos_simd_isa_name().decode("ascii", errors="replace")

    t0 = time.perf_counter()
    if ext in (".png", ".jpg", ".jpeg", ".bmp"):
        w, h, raw_bytes = _image_to_rgb24(file_bytes, ext)
        prof_id = PROFILE_MAP.get(profile_key, 1)
        if prof_id > 2:
            prof_id = 2
        cfg = _make_profile_cfg(prof_id, 4)
        if not use_ibc:
            cfg.ibc_htab_pow2 = 0
        ctx = LIB.logos_ctx_create(w, h, 4)
        if not ctx:
            raise RuntimeError("logos_ctx_create failed")
        try:
            src_arr = (ctypes.c_uint8 * len(raw_bytes)).from_buffer_copy(raw_bytes)
            fv = LogosFrameView()
            fv.data[0] = ctypes.cast(src_arr, ctypes.POINTER(ctypes.c_uint8))
            fv.linesize[0] = w * 3
            fv.width = w
            fv.height = h
            fv.fmt = 0  # LOGOS_PIX_RGB24

            cap = len(raw_bytes) * 2 + 65536
            dst = (ctypes.c_uint8 * cap)()
            stats = LogosFrameStats()
            t_enc0 = time.perf_counter()
            comp_len = LIB.logos_compress_frame(ctx, ctypes.byref(fv), None, ctypes.byref(cfg), dst, cap, ctypes.byref(stats))
            t_enc1 = time.perf_counter()
            if comp_len == 0:
                raise RuntimeError("logos_compress_frame returned 0")
            payload = bytes(dst[:comp_len])
            ptype = 1  # STILL_RGB
            mode_summary = (
                f"INTRA={stats.intra_tiles}/{stats.total_tiles} "
                f"GF={stats.gf_fold_hits} PAL={stats.pal_hits} "
                f"IBC={stats.ibc_sub8_hits}/{stats.ibc_sub8_total}"
            )
            magic = "LGOS->V62" if wrap_lgos else "V62"
            pw, ph, pfmt = w, h, 0
        finally:
            LIB.logos_ctx_destroy(ctx)
    elif ext == ".wav" and len(file_bytes) >= 44 and file_bytes[:4] == b"RIFF":
        # Parse minimal PCM16 WAV header
        channels = struct.unpack("<H", file_bytes[22:24])[0]
        rate = struct.unpack("<I", file_bytes[24:28])[0]
        pos = 12
        pcm_data = b""
        while pos + 8 <= len(file_bytes):
            cid = file_bytes[pos : pos + 4]
            csz = struct.unpack("<I", file_bytes[pos + 4 : pos + 8])[0]
            if cid == b"data":
                pcm_data = file_bytes[pos + 8 : pos + 8 + csz]
                break
            pos += 8 + csz
        raw_bytes = pcm_data
        n_frames = len(raw_bytes) // (2 * channels)
        src_arr = (ctypes.c_int16 * (n_frames * channels)).from_buffer_copy(raw_bytes[: n_frames * 2 * channels])
        cap = len(raw_bytes) * 2 + 4096
        dst = (ctypes.c_uint8 * cap)()
        t_enc0 = time.perf_counter()
        comp_len = LIB.logos_compress_pcm16(src_arr, n_frames, channels, dst, cap)
        t_enc1 = time.perf_counter()
        if comp_len == 0:
            raise RuntimeError("logos_compress_pcm16 failed")
        payload = bytes(dst[:comp_len])
        ptype = 4  # AUDIO_PCM16
        mode_summary = f"PCM16 ch={channels} rate={rate}Hz frames={n_frames}"
        magic = "LGOS->GA" if wrap_lgos else "GA"
        pw, ph, pfmt = rate // 100, channels, 0
    else:
        raw_bytes = file_bytes
        src_arr = (ctypes.c_uint8 * len(raw_bytes)).from_buffer_copy(raw_bytes)
        cap = len(raw_bytes) * 2 + 65536
        dst = (ctypes.c_uint8 * cap)()
        if profile_key == "diff1d" and (len(raw_bytes) % 2 == 0) and len(raw_bytes) >= 4:
            sb = 4 if (len(raw_bytes) % 4 == 0) else 2
            n_samp = len(raw_bytes) // sb
            t_enc0 = time.perf_counter()
            comp_len = LIB.logos_diff1d_compress_bp(src_arr, n_samp, sb, dst, cap)
            t_enc1 = time.perf_counter()
            if comp_len == 0:
                raise RuntimeError("logos_diff1d_compress_bp failed")
            payload = bytes(dst[:comp_len])
            ptype = 3  # BUFFER_1D
            mode_summary = f"DF 1D Adaptive D0-D3 Bitplane (sample_bytes={sb}, samples={n_samp})"
            magic = "LGOS->DF" if wrap_lgos else "DF"
            pw, ph, pfmt = 0, 0, 0
        else:
            cfg = _make_profile_cfg(3, 4)  # STRUCTURED_DATA
            bstats = LogosBufferStats()
            t_enc0 = time.perf_counter()
            comp_len = LIB.logos_compress_buffer(src_arr, len(raw_bytes), 0, ctypes.byref(cfg), dst, cap, ctypes.byref(bstats))
            t_enc1 = time.perf_counter()
            if comp_len == 0:
                raise RuntimeError("logos_compress_buffer failed")
            payload = bytes(dst[:comp_len])
            ptype = 3  # BUFFER_1D
            layout_names = ["AUTO", "2D_PLANE", "1D_LINEAR", "STRIDE2", "STRIDE4", "STRIDE16", "LZ_LITE"]
            lname = layout_names[bstats.chosen_layout] if 0 <= bstats.chosen_layout < len(layout_names) else str(bstats.chosen_layout)
            mode_summary = (
                f"Layout={lname} IDLE/CONST={bstats.idle_const_tiles} "
                f"RICE={bstats.rice_tiles} GF={bstats.gf_tiles} RAW_SHIELD={bstats.raw_shield_tiles}"
            )
            magic = "LGOS->GB" if wrap_lgos else "GB"
            pw, ph, pfmt = 0, 0, 0

    if wrap_lgos:
        meta = LogosLgosMeta()
        meta.payload_type = ptype
        meta.width = pw
        meta.height = ph
        meta.pix_fmt = pfmt
        meta.profile = PROFILE_MAP.get(profile_key, 1)
        meta.orig_raw_size = len(raw_bytes)
        meta.orig_name = Path(filename).name.encode("utf-8")[:250]
        wcap = len(payload) + 512
        wbuf = (ctypes.c_uint8 * wcap)()
        parr = (ctypes.c_uint8 * len(payload)).from_buffer_copy(payload)
        wlen = LIB.logos_lgos_wrap(ctypes.byref(meta), parr, len(payload), wbuf, wcap)
        if wlen == 0:
            raise RuntimeError("logos_lgos_wrap failed")
        final_blob = bytes(wbuf[:wlen])
    else:
        final_blob = payload

    enc_s = max(1e-6, t_enc1 - t_enc0)
    raw_sz = len(raw_bytes)
    comp_sz = len(final_blob)
    sav_pct = ((raw_sz - comp_sz) / raw_sz * 100.0) if raw_sz > 0 else 0.0
    ratio = (raw_sz / comp_sz) if comp_sz > 0 else 0.0
    enc_mbs = (raw_sz / (1024.0 * 1024.0)) / enc_s
    stem = Path(filename).stem
    return {
        "ok": True,
        "output_filename": f"{stem}.logos",
        "magic": magic,
        "raw_bytes": raw_sz,
        "comp_bytes": comp_sz,
        "savings_pct": round(sav_pct, 2),
        "ratio": round(ratio, 3),
        "enc_ms": round(enc_s * 1000.0, 3),
        "enc_mbs": round(enc_mbs, 2),
        "isa": isa_name,
        "mode_summary": mode_summary,
        "hex_header_64": final_blob[:64].hex(" "),
        "input_sha256": hashlib.sha256(raw_bytes).hexdigest(),
        "file_sha256": hashlib.sha256(file_bytes).hexdigest(),
        "logos_b64": base64.b64encode(final_blob).decode("ascii"),
    }


def decode_logos_blob(logos_bytes: bytes) -> dict:
    if len(logos_bytes) < 24 or logos_bytes[:4] != b"LGOS":
        raise ValueError("Invalid .logos file: missing LGOS 24-byte header")

    in_arr = (ctypes.c_uint8 * len(logos_bytes)).from_buffer_copy(logos_bytes)
    meta = LogosLgosMeta()
    pptr = ctypes.POINTER(ctypes.c_uint8)()
    plen = ctypes.c_size_t(0)
    ok = LIB.logos_lgos_unwrap(in_arr, len(logos_bytes), ctypes.byref(meta), ctypes.byref(pptr), ctypes.byref(plen))
    if not ok:
        raise ValueError("CRC32 mismatch or truncated .logos container")

    payload_len = plen.value
    payload_bytes = bytes(ctypes.cast(pptr, ctypes.POINTER(ctypes.c_uint8 * payload_len)).contents)
    parr = (ctypes.c_uint8 * payload_len).from_buffer_copy(payload_bytes)
    raw_cap = max(meta.orig_raw_size, 64)

    preview_kind = "binary"
    preview_data_url = ""
    w = meta.width
    h = meta.height
    orig_name = meta.orig_name.decode("utf-8", errors="replace") or "decoded.bin"

    if meta.payload_type == 1:  # STILL_RGB
        ctx = LIB.logos_ctx_create(w, h, 4)
        if not ctx:
            raise RuntimeError("logos_ctx_create failed on decode")
        try:
            out_buf = (ctypes.c_uint8 * (w * h * 3))()
            fm = LogosFrameMut()
            fm.data[0] = ctypes.cast(out_buf, ctypes.POINTER(ctypes.c_uint8))
            fm.linesize[0] = w * 3
            fm.width = w
            fm.height = h
            fm.fmt = 0
            t0 = time.perf_counter()
            dlen = LIB.logos_decompress_frame(ctx, parr, payload_len, None, ctypes.byref(fm), 4)
            t1 = time.perf_counter()
            if dlen == 0:
                raise RuntimeError("logos_decompress_frame failed (corrupt bitstream)")
            raw_out = bytes(out_buf[:dlen])
            png_bytes = _encode_png_rgb24_pure(w, h, raw_out)
            preview_kind = "image"
            preview_data_url = "data:image/png;base64," + base64.b64encode(png_bytes).decode("ascii")
        finally:
            LIB.logos_ctx_destroy(ctx)
    elif meta.payload_type == 4:  # AUDIO_PCM16
        rate = w * 100
        ch = h if h > 0 else 2
        max_frames = raw_cap // (2 * ch) + 16
        out_pcm = (ctypes.c_int16 * (max_frames * ch))()
        ch_out = ctypes.c_int(0)
        t0 = time.perf_counter()
        n_frames = LIB.logos_decompress_pcm16(parr, payload_len, out_pcm, max_frames, ctypes.byref(ch_out))
        t1 = time.perf_counter()
        if n_frames == 0:
            raise RuntimeError("logos_decompress_pcm16 failed")
        raw_out = ctypes.string_at(out_pcm, n_frames * ch_out.value * 2)
        wav_hdr = struct.pack(
            "<4sI4s4sIHHIIHH4sI",
            b"RIFF", 36 + len(raw_out), b"WAVE", b"fmt ", 16, 1, ch_out.value, rate,
            rate * ch_out.value * 2, ch_out.value * 2, 16, b"data", len(raw_out)
        )
        preview_kind = "audio"
        preview_data_url = "data:audio/wav;base64," + base64.b64encode(wav_hdr + raw_out).decode("ascii")
    else:
        out_buf = (ctypes.c_uint8 * raw_cap)()
        if payload_bytes[:2] == b"DF":
            sb = ctypes.c_int(0)
            t0 = time.perf_counter()
            dlen = LIB.logos_diff1d_decompress_bp(parr, payload_len, out_buf, raw_cap, ctypes.byref(sb))
            t1 = time.perf_counter()
        else:
            t0 = time.perf_counter()
            dlen = LIB.logos_decompress_buffer(parr, payload_len, out_buf, raw_cap)
            t1 = time.perf_counter()
        if dlen == 0:
            raise RuntimeError("1D buffer decompression failed (corrupt bitstream)")
        raw_out = bytes(out_buf[:dlen])

    dec_s = max(1e-6, t1 - t0)
    dec_mbs = (len(raw_out) / (1024.0 * 1024.0)) / dec_s
    return {
        "ok": True,
        "orig_name": orig_name,
        "payload_type": meta.payload_type,
        "width": w,
        "height": h,
        "raw_bytes": len(raw_out),
        "logos_bytes": len(logos_bytes),
        "crc32_hex": f"0x{meta.payload_crc32:08X}",
        "dec_ms": round(dec_s * 1000.0, 3),
        "dec_mbs": round(dec_mbs, 2),
        "output_sha256": hashlib.sha256(raw_out).hexdigest(),
        "preview_kind": preview_kind,
        "preview_data_url": preview_data_url,
        "hex_preview": raw_out[:256].hex(" "),
        "reconstructed_b64": base64.b64encode(raw_out).decode("ascii"),
    }


# ---------------------------------------------------------------------------
# HTTP Handler
# ---------------------------------------------------------------------------
class HarnessHandler(http.server.BaseHTTPRequestHandler):
    def _send_json(self, code: int, obj: dict):
        body = json.dumps(obj).encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def _send_html(self, path: Path):
        data = path.read_bytes()
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self):
        parsed = urllib.parse.urlparse(self.path)
        if parsed.path in ("/", "/encode"):
            return self._send_html(UI_DIR / "encode.html")
        if parsed.path == "/decode":
            return self._send_html(UI_DIR / "decode.html")
        if parsed.path == "/api/presets":
            files = []
            if TEST_INPUTS_DIR.exists():
                for p in sorted(TEST_INPUTS_DIR.iterdir()):
                    if p.is_file():
                        files.append({"name": p.name, "size": p.stat().st_size})
            return self._send_json(200, {"presets": files, "isa": LIB.logos_simd_isa_name().decode("ascii")})
        self.send_error(404)

    def do_POST(self):
        length = int(self.headers.get("Content-Length", "0"))
        body = self.rfile.read(length)
        try:
            req = json.loads(body.decode("utf-8"))
            if self.path == "/api/encode":
                preset = req.get("preset")
                if preset:
                    fpath = (TEST_INPUTS_DIR / Path(preset).name).resolve()
                    if not fpath.exists() or fpath.parent != TEST_INPUTS_DIR.resolve():
                        return self._send_json(400, {"ok": False, "error": "Invalid preset"})
                    raw = fpath.read_bytes()
                    fname = fpath.name
                else:
                    fname = req.get("filename", "input.bin")
                    raw = base64.b64decode(req["file_b64"])
                res = encode_payload(
                    fname,
                    raw,
                    req.get("profile", "balanced"),
                    bool(req.get("use_ibc", True)),
                    bool(req.get("wrap_lgos", True)),
                )
                return self._send_json(200, res)

            if self.path == "/api/decode":
                logos_bytes = base64.b64decode(req["logos_b64"])
                res = decode_logos_blob(logos_bytes)
                return self._send_json(200, res)

            if self.path == "/api/hash_raw":
                fname = req.get("filename", "orig.bin")
                raw = base64.b64decode(req["file_b64"])
                ext = Path(fname).suffix.lower()
                if ext in (".png", ".jpg", ".jpeg", ".bmp"):
                    _, _, raw = _image_to_rgb24(raw, ext)
                return self._send_json(200, {"ok": True, "sha256": hashlib.sha256(raw).hexdigest(), "raw_bytes": len(raw)})

        except Exception as exc:
            return self._send_json(400, {"ok": False, "error": str(exc)})
        self.send_error(404)

    def log_message(self, format, *args):
        pass


def main():
    port = int(sys.argv[1]) if len(sys.argv) > 1 else 8765
    socketserver.TCPServer.allow_reuse_address = True
    with socketserver.ThreadingTCPServer(("127.0.0.1", port), HarnessHandler) as httpd:
        print(f"LOGOS Test Harness running at http://127.0.0.1:{port}/encode (decoupled decoder at /decode)")
        httpd.serve_forever()


if __name__ == "__main__":
    main()
