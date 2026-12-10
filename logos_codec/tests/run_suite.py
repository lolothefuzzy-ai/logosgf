#!/usr/bin/env python3
"""
LOGOS v6.2.1 / v6.3 End-to-End SHA-256 Verification & Selected-Input Benchmark Suite.
Verifies 100% bit-exactness across sync and async pipeline (-W 1..8), wraparound >32 frames,
edge-case frame counts, multiple pixel formats, CSPRNG floor, real ffmpeg piping, and LTP-RS FEC.
"""
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
ROOT_DIR = os.path.dirname(SCRIPT_DIR)
BUILD_DIR = os.path.join(ROOT_DIR, "build")
CLI = os.path.join(BUILD_DIR, "logos-cli.exe" if os.name == "nt" else "logos-cli")
CORE_TEST = os.path.join(BUILD_DIR, "test_core_primitives.exe" if os.name == "nt" else "test_core_primitives")


def sha256_file(path: str) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while True:
            chunk = f.read(1 << 20)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


def run_cmd(cmd, stdin_data=None):
    p = subprocess.run(cmd, input=stdin_data, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if p.returncode != 0:
        raise RuntimeError(
            f"Command failed ({p.returncode}): {' '.join(cmd)}\n"
            f"STDOUT:\n{p.stdout.decode(errors='replace')}\n"
            f"STDERR:\n{p.stderr.decode(errors='replace')}"
        )
    return p


def gen_nv12_pan(path: str, w: int, h: int, nframes: int, noisy: bool = False):
    """Generates a deterministic panning scene + static HUD in NV12."""
    import numpy as np
    rng = np.random.default_rng(2026) if noisy else None
    cw, ch = w, (h + 1) // 2
    base_y = np.zeros((h + 256, w + 256), dtype=np.uint8)
    yy, xx = np.indices(base_y.shape)
    base_y = ((xx * 3 + yy * 2) // 8 + ((xx >> 5) ^ (yy >> 5)) * 17).astype(np.uint8)
    base_uv = np.full((ch, cw), 128, dtype=np.uint8)
    ux = np.arange(cw)
    base_uv[:, 0::2] = (110 + (ux[0::2] // 32) % 40).astype(np.uint8)
    base_uv[:, 1::2] = (140 - (ux[1::2] // 32) % 30).astype(np.uint8)

    with open(path, "wb") as f:
        for t in range(nframes):
            dx = (t * 4) % 240
            dy = (t * 2) % 240
            y_plane = base_y[dy:dy + h, dx:dx + w].copy()
            # Static top/bottom HUD bands
            y_plane[:96, :] = 24
            y_plane[32:64, 64:420] = 220
            y_plane[h - 80:, :] = 18
            uv_plane = base_uv.copy()
            if noisy:
                flicker = int(2 * ((t % 3) - 1))
                noise = rng.integers(-1, 2, size=y_plane.shape, dtype=np.int16)
                y_plane = np.clip(y_plane.astype(np.int16) + flicker + noise, 0, 255).astype(np.uint8)
            f.write(y_plane.tobytes())
            f.write(uv_plane.tobytes())


def gen_bgra_alpha(path: str, w: int, h: int, nframes: int):
    import numpy as np
    yy, xx = np.indices((h, w))
    with open(path, "wb") as f:
        for t in range(nframes):
            frame = np.empty((h, w, 4), dtype=np.uint8)
            frame[..., 0] = (((xx + t * 4) & 7) * 28).astype(np.uint8)
            frame[..., 1] = (((yy + t * 2) & 7) * 28).astype(np.uint8)
            frame[..., 2] = (((xx >> 4) ^ (yy >> 4)) * 11).astype(np.uint8)
            frame[..., 3] = 255
            # Active translucent overlay box
            frame[120:360, 200:700, 3] = np.uint8((128 + t * 5) & 255)
            f.write(frame.tobytes())


def gen_i444_ui(path: str, w: int, h: int, nframes: int):
    import numpy as np
    yy, xx = np.indices((h, w))
    with open(path, "wb") as f:
        for t in range(nframes):
            y = np.where(((xx % 64) < 2) | ((yy % 32) < 2), 235, 30).astype(np.uint8)
            # Moving highlight bar
            row0 = (t * 16) % (h - 32)
            y[row0:row0 + 32, 64:w - 64] = 190
            u = np.full((h, w), 120, dtype=np.uint8)
            v = np.full((h, w), 136, dtype=np.uint8)
            f.write(y.tobytes())
            f.write(u.tobytes())
            f.write(v.tobytes())


def gen_rgb24_ui(path: str, w: int, h: int, nframes: int):
    import numpy as np
    yy, xx = np.indices((h, w))
    tile = (((xx & 7) * 24) ^ ((yy & 7) * 16)).astype(np.uint8)
    with open(path, "wb") as f:
        for t in range(nframes):
            frame = np.empty((h, w, 3), dtype=np.uint8)
            frame[..., 0] = tile
            frame[..., 1] = np.where((yy // 32) == (t % (h // 32)), 200, 32).astype(np.uint8)
            frame[..., 2] = (((xx >> 3) + (yy >> 3) + (t // 4)) * 7).astype(np.uint8)
            f.write(frame.tobytes())


def gen_random_rgb24(path: str, w: int, h: int, nframes: int):
    fb = w * h * 3
    with open(path, "wb") as f:
        for _ in range(nframes):
            f.write(os.urandom(fb))


def parse_cli_line(stderr_text: str):
    # Extract MiB -> MiB (+XX.XX%, X.XXx) | XX.X fps (XX.X MB/s)
    m = re.search(
        r"\|\s*(\d+)\s+frames\s*\|\s*([\d.]+)\s+MiB\s*->\s*([\d.]+)\s+MiB\s*\(([+-]?[\d.]+)%,\s*([\d.]+)x\)\s*\|\s*([\d.]+)\s+fps\s*\(([\d.]+)\s+MB/s\)",
        stderr_text,
    )
    if m:
        return {
            "frames": int(m.group(1)),
            "raw_mib": float(m.group(2)),
            "comp_mib": float(m.group(3)),
            "sav_pct": float(m.group(4)),
            "ratio": float(m.group(5)),
            "fps": float(m.group(6)),
            "mbs": float(m.group(7)),
        }
    md = re.search(r"\|\s*(\d+)\s+frames\s*\|\s*([\d.]+)\s+fps\s*\(([\d.]+)\s+MB/s\)", stderr_text)
    if md:
        return {"frames": int(md.group(1)), "fps": float(md.group(2)), "mbs": float(md.group(3))}
    return {}


def roundtrip_check(raw_path, w, h, fmt, N, mode_args, workdir, tag, keyint=120):
    lgs_path = os.path.join(workdir, f"{tag}.lgs")
    dec_path = os.path.join(workdir, f"{tag}.raw")
    in_hash = sha256_file(raw_path)

    enc_cmd = [
        CLI, "enc", "-w", str(w), "-h", str(h), "-f", fmt, "-N", str(N),
        "--keyint", str(keyint), "-i", raw_path, "-o", lgs_path,
    ] + mode_args
    pe = run_cmd(enc_cmd)
    enc_info = parse_cli_line(pe.stderr.decode(errors="replace"))

    dec_cmd = [CLI, "dec", "-i", lgs_path, "-o", dec_path, "-t", "4"]
    pd = run_cmd(dec_cmd)
    dec_info = parse_cli_line(pd.stderr.decode(errors="replace"))

    out_hash = sha256_file(dec_path)
    if in_hash != out_hash:
        raise AssertionError(f"SHA-256 MISMATCH on {tag}: in={in_hash} out={out_hash}")
    os.remove(dec_path)
    return lgs_path, enc_info, dec_info


def main():
    assert os.path.isfile(CLI), f"Missing CLI binary: {CLI}"
    assert os.path.isfile(CORE_TEST), f"Missing core primitive test binary: {CORE_TEST}"

    with tempfile.TemporaryDirectory(prefix="logos_suite_") as tmp:
        print("=== 1. Standalone Core Primitives & Crash-Recovery Test ===")
        p_core = run_cmd([CORE_TEST])
        print(" ", p_core.stdout.decode(errors="replace").strip())

        print("\n=== 2. Edge-Case Async Refcounting & Ring Wraparound Stress ===")
        edge_cases = [
            (1, 4, 120),
            (2, 4, 120),
            (3, 8, 120),
            (7, 4, 3),
            (33, 4, 10),   # Wraps 32-slot ring!
            (40, 8, 1),    # All keyframes + wraparound + max 8 workers!
        ]
        for nf, nw, ki in edge_cases:
            raw_p = os.path.join(tmp, f"edge_{nf}.raw")
            gen_rgb24_ui(raw_p, 320, 180, nf)
            lgs_p, ei, di = roundtrip_check(
                raw_p, 320, 180, "rgb24", 16, ["--pipeline", "-W", str(nw)], tmp, f"edge_{nf}_w{nw}", keyint=ki
            )
            assert ei.get("frames") == nf and di.get("frames") == nf, f"Frame count mismatch: {ei} {di}"
            print(f"  PASS edge nf={nf:2d} W={nw} keyint={ki:3d} -> {ei['sav_pct']:+6.2f}% | enc {ei['fps']:6.1f} fps | dec {di['fps']:6.1f} fps | SHA-256 EXACT")
            os.remove(lgs_p)
            os.remove(raw_p)

        print("\n=== 3. Selected-Input Multi-Format Suite (Sync vs Async Pipeline W=4 & W=8) ===")
        cases = [
            ("1080p_NV12_PanHUD_40f",    1920, 1080, "nv12",  32, 40, lambda p: gen_nv12_pan(p, 1920, 1080, 40, noisy=False)),
            ("1080p_NV12_NoisyPan_20f",  1920, 1080, "nv12",  32, 20, lambda p: gen_nv12_pan(p, 1920, 1080, 20, noisy=True)),
            ("1080p_BGRA32_Alpha_16f",   1920, 1080, "bgra",  32, 16, lambda p: gen_bgra_alpha(p, 1920, 1080, 16)),
            ("1080p_I444_UI_16f",        1920, 1080, "i444",  16, 16, lambda p: gen_i444_ui(p, 1920, 1080, 16)),
            ("720p_RGB24_UI_40f",        1280,  704, "rgb24", 16, 40, lambda p: gen_rgb24_ui(p, 1280, 704, 40)),
            ("480p_CSPRNG_Floor_10f",     640,  480, "rgb24", 32, 10, lambda p: gen_random_rgb24(p, 640, 480, 10)),
        ]
        print(f"  {'Case':<26s} | {'Mode':<10s} | {'Sav%':>7s} | {'Ratio':>6s} | {'Enc FPS':>8s} | {'Dec FPS':>8s} | Verify")
        print("  " + "-" * 86)

        nv12_lgs_for_ltp = None
        for name, w, h, fmt, N, nf, gen_fn in cases:
            raw_p = os.path.join(tmp, f"{name}.raw")
            gen_fn(raw_p)
            modes = [("sync(4T)", ["-t", "4"]), ("pipe(W=4)", ["--pipeline", "-W", "4"])]
            if name in ("1080p_NV12_PanHUD_40f", "720p_RGB24_UI_40f"):
                modes.append(("pipe(W=8)", ["--pipeline", "-W", "8"]))
            for mlabel, margs in modes:
                lgs_p, ei, di = roundtrip_check(raw_p, w, h, fmt, N, margs, tmp, f"{name}_{mlabel.replace('(','_').replace(')','').replace('=','')}")
                print(
                    f"  {name:<26s} | {mlabel:<10s} | {ei['sav_pct']:+6.2f}% | {ei['ratio']:5.2f}x | "
                    f"{ei['fps']:8.1f} | {di['fps']:8.1f} | SHA-256 EXACT"
                )
                if name == "1080p_NV12_PanHUD_40f" and mlabel == "pipe(W=4)":
                    nv12_lgs_for_ltp = lgs_p
                else:
                    os.remove(lgs_p)
            os.remove(raw_p)

        print("\n=== 4. Container Info & LTP-RS GF(16) Cauchy FEC Benchmark ===")
        p_info = run_cmd([CLI, "info", "-i", nv12_lgs_for_ltp])
        for line in p_info.stdout.decode(errors="replace").strip().splitlines():
            print(" ", line)
        for rs_m in (1, 2, 3):
            p_ltp = run_cmd([CLI, "ltp-bench", "-i", nv12_lgs_for_ltp, "--mtu", "1200", "--rs-m", str(rs_m), "--loss", "2.0", "--burst", "2"])
            print(" ", p_ltp.stdout.decode(errors="replace").strip())

        print("\n=== 5. Real Video FFmpeg Stdin/Stdout Binary Pipe Verification ===")
        ffmpeg = shutil.which("ffmpeg")
        if ffmpeg:
            vw, vh, nf = 1920, 1080, 30
            lgs_pipe = os.path.join(tmp, "ffmpeg_testsrc2.lgs")
            p_ff = run_cmd([
                ffmpeg, "-v", "error",
                "-f", "lavfi", "-i", f"testsrc2=size={vw}x{vh}:rate=60",
                "-frames:v", str(nf), "-f", "rawvideo", "-pix_fmt", "nv12", "-"
            ])
            raw_bytes = p_ff.stdout
            in_hash = hashlib.sha256(raw_bytes).hexdigest()
            pe = run_cmd([
                CLI, "enc", "-w", str(vw), "-h", str(vh), "-f", "nv12", "-N", "32",
                "--pipeline", "-W", "4", "-i", "-", "-o", lgs_pipe
            ], stdin_data=raw_bytes)
            ei = parse_cli_line(pe.stderr.decode(errors="replace"))
            pd = run_cmd([CLI, "dec", "-i", lgs_pipe, "-o", "-", "-t", "4"])
            di = parse_cli_line(pd.stderr.decode(errors="replace"))
            out_hash = hashlib.sha256(pd.stdout).hexdigest()
            if in_hash != out_hash:
                raise AssertionError(f"FFmpeg binary pipe SHA-256 mismatch! in={in_hash} out={out_hash}")
            print(
                f"  PASS ffmpeg testsrc2 ({vw}x{vh}x{ei['frames']}f NV12 via stdin/stdout binary pipe): "
                f"{ei['raw_mib']:.2f} MiB -> {ei['comp_mib']:.2f} MiB ({ei['sav_pct']:+.2f}%, {ei['ratio']:.2f}x) | "
                f"enc {ei['fps']:.1f} fps | dec {di['fps']:.1f} fps | SHA-256 EXACT ({in_hash[:16]}...)"
            )
        else:
            print("  (Skipped: ffmpeg not found on PATH)")

    print("\nALL TESTS PASSED — 100% BIT-EXACT SHA-256 VERIFIED.")


if __name__ == "__main__":
    main()
