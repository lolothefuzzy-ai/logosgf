#!/usr/bin/env python3
"""
Head-to-Head Lossless Video Benchmark:
  gem branch (`logos_codec` v6.3 cleaned, logos-cli) vs. main branch (`logos_pack` / lgf)

Methodology:
- Extracts exact N uncompressed frames from public Y4M clips into raw planar .yuv
  and computes ground-truth SHA-256.
- Runs identical raw .yuv inputs through both codecs with matched 1-keyframe GOP
  (`--key 0` for lgf, `--keyint 120` for logos-cli).
- Measures apples-to-apples 1-thread (1T) wall-clock encode & decode throughput (median
  of R passes), on-disk container bytes (.lgf vs .lgs), ratio, savings %, and
  verifies 100% bit-exact SHA-256 match on decoded raw .yuv for every codec & clip.
- Also measures `logos-cli` 4T (OpenMP) in a separate explicitly labeled column.
"""

import argparse
import hashlib
import json
import os
import re
import statistics
import subprocess
import tempfile
import time
from pathlib import Path

CLIPS = [
    ("Debugging_1080p",    "Debugging_1920x1080_420.y4m",    "Screen / IDE"),
    ("MobileScreen_1078p", "MobileScreen_1078x2220_420.y4m", "Mobile UI"),
    ("Wikipedia_1080p",    "Wikipedia_1920x1080_420.y4m",    "Web / Text"),
    ("NoiseOcean_1080p",   "NoiseOcean_1920x1080_420.y4m",   "Screen + Noise"),
    ("MINECRAFT_1080p",    "MINECRAFT_1920x1080_420.y4m",    "Gameplay"),
    ("DucksTakeOff_720p",  "DucksTakeOff_1280x720_444.y4m",  "Natural 4:4:4"),
    ("Johnny_720p",        "Johnny_1280x720_420.y4m",        "Webcam / Face"),
]


def parse_y4m_extract_raw(y4m_path: Path, raw_out: Path, max_frames: int):
    with y4m_path.open("rb") as f:
        hdr = f.readline().decode("ascii").strip()
        w = int(re.search(r"W(\d+)", hdr).group(1))
        h = int(re.search(r"H(\d+)", hdr).group(1))
        cm = re.search(r"C(\S+)", hdr)
        cspace = cm.group(1) if cm else "420"
        if cspace.startswith("444"):
            pix_lgf, pix_lgs = "yuv444p", "i444"
            fb = w * h * 3
        else:
            pix_lgf, pix_lgs = "yuv420p", "i420"
            fb = w * h + 2 * ((w + 1) // 2) * ((h + 1) // 2)

        hasher = hashlib.sha256()
        n = 0
        with raw_out.open("wb") as out:
            while n < max_frames:
                line = f.readline()
                if not line or not line.startswith(b"FRAME"):
                    break
                buf = f.read(fb)
                if len(buf) != fb:
                    break
                out.write(buf)
                hasher.update(buf)
                n += 1
    return w, h, pix_lgf, pix_lgs, fb, n, hasher.hexdigest()


def sha256_file(p: Path) -> str:
    h = hashlib.sha256()
    with p.open("rb") as f:
        while True:
            b = f.read(1 << 20)
            if not b:
                break
            h.update(b)
    return h.hexdigest()


def run_timed(cmd, env=None):
    t0 = time.perf_counter()
    p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env)
    dt = time.perf_counter() - t0
    if p.returncode != 0:
        raise RuntimeError(
            f"Command failed ({p.returncode}): {' '.join(cmd)}\n"
            f"STDOUT: {p.stdout.decode(errors='replace')}\n"
            f"STDERR: {p.stderr.decode(errors='replace')}"
        )
    return dt, p.stdout.decode(errors="replace"), p.stderr.decode(errors="replace")


def bench_lgf(lgf_bin: Path, raw_path: Path, work_dir: Path, w: int, h: int,
              pix_lgf: str, n_frames: int, raw_bytes: int, raw_sha: str,
              fast_lvl: int, enc_reps: int, dec_reps: int):
    out_lgf = work_dir / f"out_fast{fast_lvl}.lgf"
    dec_yuv = work_dir / f"dec_fast{fast_lvl}.yuv"

    enc_walls, enc_core = [], []
    for _ in range(enc_reps):
        cmd = [
            str(lgf_bin), "encode", str(raw_path), str(out_lgf),
            "--size", f"{w}x{h}", "--pix-fmt", pix_lgf,
            "--frames", str(n_frames), "--key", "0",
            "--threads", "1", "--fast", str(fast_lvl), "--json",
        ]
        dt, out_s, _ = run_timed(cmd)
        enc_walls.append(dt)
        try:
            j = json.loads(out_s.strip().splitlines()[-1])
            enc_core.append(float(j.get("encode_s", dt)))
        except Exception:
            enc_core.append(dt)

    comp_bytes = out_lgf.stat().st_size

    dec_walls = []
    for _ in range(dec_reps):
        cmd = [str(lgf_bin), "decode", str(out_lgf), str(dec_yuv), "--threads", "1"]
        dt, _, _ = run_timed(cmd)
        dec_walls.append(dt)

    exact = (dec_yuv.stat().st_size == raw_bytes) and (sha256_file(dec_yuv) == raw_sha)
    out_lgf.unlink(missing_ok=True)
    dec_yuv.unlink(missing_ok=True)

    enc_s = statistics.median(enc_walls)
    enc_core_s = statistics.median(enc_core)
    dec_s = statistics.median(dec_walls)
    raw_mb = raw_bytes / 1e6
    return {
        "comp_bytes": comp_bytes,
        "ratio": round(raw_bytes / comp_bytes, 3),
        "sav_pct": round((1.0 - comp_bytes / raw_bytes) * 100.0, 2),
        "enc_wall_s": round(enc_s, 4),
        "enc_core_s": round(enc_core_s, 4),
        "enc_mbs": round(raw_mb / enc_s, 1),
        "enc_core_mbs": round(raw_mb / max(1e-6, enc_core_s), 1),
        "enc_fps": round(n_frames / enc_s, 1),
        "dec_wall_s": round(dec_s, 4),
        "dec_mbs": round(raw_mb / dec_s, 1),
        "dec_fps": round(n_frames / dec_s, 1),
        "threads": 1,
        "exact": exact,
    }


def bench_logos_cli(cli_bin: Path, raw_path: Path, work_dir: Path, w: int, h: int,
                    pix_lgs: str, n_frames: int, raw_bytes: int, raw_sha: str,
                    kernel_n: int, threads: int, reps: int):
    tag = f"N{kernel_n}_T{threads}"
    out_lgs = work_dir / f"out_{tag}.lgs"
    dec_yuv = work_dir / f"dec_{tag}.yuv"
    env = os.environ.copy()
    env["OMP_WAIT_POLICY"] = "PASSIVE"

    enc_walls = []
    for _ in range(reps):
        cmd = [
            str(cli_bin), "enc",
            "-w", str(w), "-h", str(h), "-f", pix_lgs,
            "-N", str(kernel_n), "-t", str(threads),
            "--keyint", "120",
            "-i", str(raw_path), "-o", str(out_lgs),
        ]
        dt, _, _ = run_timed(cmd, env=env)
        enc_walls.append(dt)

    comp_bytes = out_lgs.stat().st_size

    dec_walls = []
    for _ in range(reps):
        cmd = [
            str(cli_bin), "dec",
            "-i", str(out_lgs), "-o", str(dec_yuv),
            "-t", str(threads),
        ]
        dt, _, _ = run_timed(cmd, env=env)
        dec_walls.append(dt)

    exact = (dec_yuv.stat().st_size == raw_bytes) and (sha256_file(dec_yuv) == raw_sha)
    out_lgs.unlink(missing_ok=True)
    dec_yuv.unlink(missing_ok=True)

    enc_s = statistics.median(enc_walls)
    dec_s = statistics.median(dec_walls)
    raw_mb = raw_bytes / 1e6
    return {
        "comp_bytes": comp_bytes,
        "ratio": round(raw_bytes / comp_bytes, 3),
        "sav_pct": round((1.0 - comp_bytes / raw_bytes) * 100.0, 2),
        "enc_wall_s": round(enc_s, 4),
        "enc_mbs": round(raw_mb / enc_s, 1),
        "enc_fps": round(n_frames / enc_s, 1),
        "dec_wall_s": round(dec_s, 4),
        "dec_mbs": round(raw_mb / dec_s, 1),
        "dec_fps": round(n_frames / dec_s, 1),
        "threads": threads,
        "exact": exact,
    }


def main():
    ap = argparse.ArgumentParser(description="Benchmark gem (logos_codec) vs main (logos_pack/lgf)")
    ap.add_argument("--clips-dir", required=True, type=Path, help="Directory with public .y4m clips")
    ap.add_argument("--lgf", required=True, type=Path, help="Path to main logos_pack lgf binary")
    ap.add_argument("--logos-cli", required=True, type=Path, help="Path to gem logos-cli binary")
    ap.add_argument("--out-json", required=True, type=Path, help="Output JSON results path")
    ap.add_argument("--frames", type=int, default=16, help="Frames per clip (default: 16)")
    ap.add_argument("--reps", type=int, default=3, help="Median timing passes (default: 3)")
    args = ap.parse_args()

    results = {
        "meta": {
            "frames_per_clip": args.frames,
            "timing_reps": args.reps,
            "note": (
                "Apples-to-apples 1T wall-clock file-to-file CLI runs on identical uncompressed "
                "planar .yuv streams with 1-keyframe GOP (100% SHA-256 verified). "
                "logos_codec 4T OpenMP is reported separately in gem_v63_N32_4T."
            ),
        },
        "clips": [],
    }

    with tempfile.TemporaryDirectory(prefix="logos_gem_vs_main_") as td:
        wdir = Path(td)
        for name, fname, category in CLIPS:
            ypath = args.clips_dir / fname
            if not ypath.exists():
                print(f"[SKIP] Missing clip: {fname}")
                continue
            raw_yuv = wdir / f"{name}.yuv"
            w, h, pix_lgf, pix_lgs, fb, nf, sha = parse_y4m_extract_raw(ypath, raw_yuv, args.frames)
            raw_bytes = fb * nf
            print(f"\n=== {name} ({w}x{h} {pix_lgf}, {nf}f, {raw_bytes/1e6:.2f} MB) ===")

            codecs = {}
            for flvl, key in [(0, "main_lgf_def_1T"), (1, "main_lgf_fast1_1T"), (2, "main_lgf_fast2_1T")]:
                # Default fast=0 can take several seconds on dense 1080p in 1T; use 1 enc pass for fast=0, reps for decode
                e_reps = 1 if flvl == 0 else min(2, args.reps)
                r = bench_lgf(args.lgf, raw_yuv, wdir, w, h, pix_lgf, nf, raw_bytes, sha, flvl, e_reps, args.reps)
                codecs[key] = r
                print(
                    f"  {key:18s} | {r['ratio']:6.2f}x ({r['sav_pct']:5.2f}%) | "
                    f"enc {r['enc_mbs']:6.1f} MB/s | dec {r['dec_mbs']:6.1f} MB/s | "
                    f"{'PASS' if r['exact'] else 'FAIL'}"
                )
                assert r["exact"], f"SHA-256 mismatch for {name} {key}"

            for key, kn, th in [
                ("gem_v63_N32_1T", 32, 1),
                ("gem_v63_N16_GF_1T", 16, 1),
                ("gem_v63_N32_4T", 32, 4),
            ]:
                r = bench_logos_cli(args.logos_cli, raw_yuv, wdir, w, h, pix_lgs, nf, raw_bytes, sha, kn, th, args.reps)
                codecs[key] = r
                print(
                    f"  {key:18s} | {r['ratio']:6.2f}x ({r['sav_pct']:5.2f}%) | "
                    f"enc {r['enc_mbs']:6.1f} MB/s | dec {r['dec_mbs']:6.1f} MB/s | "
                    f"{'PASS' if r['exact'] else 'FAIL'}"
                )
                assert r["exact"], f"SHA-256 mismatch for {name} {key}"

            raw_yuv.unlink(missing_ok=True)
            results["clips"].append({
                "clip": name,
                "category": category,
                "res": f"{w}x{h}",
                "pix_fmt": pix_lgf,
                "frames": nf,
                "raw_bytes": raw_bytes,
                "raw_sha256": sha[:16],
                "codecs": codecs,
            })

    args.out_json.parent.mkdir(parents=True, exist_ok=True)
    args.out_json.write_text(json.dumps(results, indent=2) + "\n", encoding="utf-8")
    print(f"\n[OK] Wrote verified gem vs. main results ({len(results['clips'])} clips) -> {args.out_json}")


if __name__ == "__main__":
    main()
