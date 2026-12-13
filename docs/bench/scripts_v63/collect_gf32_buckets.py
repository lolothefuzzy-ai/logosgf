#!/usr/bin/env python3
"""
Compile and run the three C11 odd-width / group-quotient probes in scripts_v63/
using C11 strict flags (-Wall -Wextra -Werror -std=c11 on GCC/Clang; /W4 /WX on MSVC)
into a temporary directory and write verified JSON outputs to
docs/bench/data/gf32_bucket_results.json.

Usage:
  python collect_gf32_buckets.py [--clips-dir DIR] [--telemetry FILE]
Or set LOGOS_CLIPS_DIR environment variable (expects .y4m sequences).
"""

import argparse
import json
import os
import re
import shutil
import subprocess
import tempfile
from pathlib import Path

SCRIPTS_DIR = Path(__file__).resolve().parent
BENCH_DIR = SCRIPTS_DIR.parent
DATA_DIR = BENCH_DIR / "data"
REPO_ROOT = BENCH_DIR.parent.parent

DEFAULT_CLIPS = Path(os.environ.get("LOGOS_CLIPS_DIR", str(SCRIPTS_DIR / "public_clips")))
DEFAULT_TEL = Path(os.environ.get("LOGOS_TELEMETRY_BIN", str(REPO_ROOT / "logos_codec" / "test_inputs" / "telemetry_16b.bin")))
if not DEFAULT_TEL.exists() and (REPO_ROOT / "code" / "codec" / "test_inputs" / "telemetry_16b.bin").exists():
    DEFAULT_TEL = REPO_ROOT / "code" / "codec" / "test_inputs" / "telemetry_16b.bin"

VCVARS = Path(r"C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvarsall.bat")


def compile_and_run(c_file: Path, build_dir: Path, args: list[str]) -> str:
    exe = build_dir / (c_file.stem + (".exe" if os.name == "nt" else ""))
    cc = os.environ.get("CC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
    if cc and os.name != "nt":
        subprocess.run(
            [cc, "-O3", "-Wall", "-Wextra", "-Werror", "-std=c11", str(c_file), "-o", str(exe)],
            check=True,
        )
        res = subprocess.run([str(exe), *args], capture_output=True, text=True)
    elif os.name == "nt" and VCVARS.exists():
        obj = build_dir / (c_file.stem + ".obj")
        bat = build_dir / (c_file.stem + ".bat")
        arg_str = " ".join(f'"{a}"' for a in args)
        bat.write_text(
            f'@echo off\r\n'
            f'call "{VCVARS}" x64 >nul\r\n'
            f'if errorlevel 1 exit /b 1\r\n'
            f'cl /nologo /O2 /W4 /WX /std:c11 /Fe:"{exe}" /Fo:"{obj}" "{c_file}"\r\n'
            f'if errorlevel 1 exit /b 1\r\n'
            f'"{exe}" {arg_str}\r\n',
            encoding="utf-8",
        )
        res = subprocess.run(["cmd", "/c", str(bat)], capture_output=True, text=True)
    elif cc:
        subprocess.run(
            [cc, "-O3", "-Wall", "-Wextra", "-Werror", "-std=c11", str(c_file), "-o", str(exe)],
            check=True,
        )
        res = subprocess.run([str(exe), *args], capture_output=True, text=True)
    else:
        raise RuntimeError("No C11 compiler found (set CC or install gcc/clang/MSVC BuildTools)")

    if res.returncode != 0:
        raise RuntimeError(f"Failed {c_file.name} (rc={res.returncode}):\nSTDOUT:\n{res.stdout}\nSTDERR:\n{res.stderr}")
    return res.stdout


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--clips-dir", type=Path, default=DEFAULT_CLIPS)
    ap.add_argument("--telemetry", type=Path, default=DEFAULT_TEL)
    ns = ap.parse_args()

    clips_dir = ns.clips_dir
    tel_path = ns.telemetry
    if not clips_dir.exists():
        raise FileNotFoundError(
            f"Clips directory not found: {clips_dir}. Pass --clips-dir or set LOGOS_CLIPS_DIR "
            "(expects Debugging_1920x1080_420.y4m, MobileScreen_1078x2220_420.y4m, "
            "Wikipedia_1920x1080_420.y4m, NoiseOcean_1920x1080_420.y4m, DucksTakeOff_1280x720_444.y4m)."
        )

    with tempfile.TemporaryDirectory() as tmp:
        bdir = Path(tmp)
        out_bucket = compile_and_run(SCRIPTS_DIR / "gf_bucket_probe.c", bdir, [str(clips_dir)])
        out_width = compile_and_run(
            SCRIPTS_DIR / "gf_width_and_subsampling_probe.c", bdir, [str(clips_dir), str(tel_path)]
        )
        out_nat = compile_and_run(SCRIPTS_DIR / "gf_native16_integration_probe.c", bdir, [str(clips_dir)])

    data = {
        "compiler": "C11 -Wall -Wextra -Werror / MSVC /O2 /W4 /WX",
        "width_sweep_8x40": [],
        "width_sweep_8x24": [],
        "lattice_20x20": [],
        "quotient_8x30_gray": [],
        "med_rice_16x15_hybrid": [],
        "native_16x16": [],
        "telemetry_16b": {},
        "yuv444_cross3": {},
        "decode_throughput_1t": {},
    }

    re_8x40 = re.compile(
        r"\[(?P<clip>\S+) \| 8x40 \| (?P<mode>\w+)\s*\] R1-BP=\s*(?P<r1>[0-9.]+)% \| 1x2=\s*(?P<w2>[0-9.]+)% \| 1x4=\s*(?P<w4>[0-9.]+)% \| 2x2=\s*(?P<w2x2>[0-9.]+)% \| 1x5\(GF32\)=\s*(?P<w5>[0-9.]+)% \| Can16\+R1\+M=\s*(?P<c16>[0-9.]+)% \| 1x8=\s*(?P<w8>[0-9.]+)%"
    )
    re_8x24 = re.compile(
        r"\[(?P<clip>\S+) \| 8x24 \| GRAY\] 1x3\(GF8\)=\s*(?P<w3>[0-9.]+)% \| 1x4\(GF16\)=\s*(?P<w4>[0-9.]+)% \| 1x6\(GF64\)=\s*(?P<w6>[0-9.]+)% \| 1x8=\s*(?P<w8>[0-9.]+)%"
    )
    re_20x20 = re.compile(
        r"\[(?P<clip>\S+) \| 20x20 GRAY\] 1x5=\s*(?P<h5>[0-9.]+)% \(Can16=\s*(?P<h5c>[0-9.]+)%\) \| 5x1=\s*(?P<v5>[0-9.]+)% \| 5-Cross=\s*(?P<cr>[0-9.]+)% \(Can16=\s*(?P<crc>[0-9.]+)%\)"
    )
    for ln in out_width.splitlines():
        if m := re_8x40.search(ln):
            data["width_sweep_8x40"].append({
                "clip": m["clip"], "mode": m["mode"],
                "r1_bp": float(m["r1"]), "w2_gf4": float(m["w2"]), "w4_gf16": float(m["w4"]),
                "w2x2_gf16": float(m["w2x2"]), "w5_gf32": float(m["w5"]),
                "can16_r1_maj": float(m["c16"]), "w8_list": float(m["w8"]),
            })
        elif m := re_8x24.search(ln):
            data["width_sweep_8x24"].append({
                "clip": m["clip"], "w3_gf8": float(m["w3"]), "w4_gf16": float(m["w4"]),
                "w6_gf64": float(m["w6"]), "w8_list": float(m["w8"]),
            })
        elif m := re_20x20.search(ln):
            data["lattice_20x20"].append({
                "clip": m["clip"], "w1x5": float(m["h5"]), "w1x5_can16": float(m["h5c"]),
                "w5x1": float(m["v5"]), "cross5": float(m["cr"]), "cross5_can16": float(m["crc"]),
            })
        elif m := re.search(
            r"\[telemetry_16b\.bin \| Vertical Field-Slice\] R1-BP=\s*(?P<r1>[0-9.]+)% \| 3x1_GF8=\s*(?P<v3>[0-9.]+)% \| 4x1_GF16=\s*(?P<v4>[0-9.]+)% \| 5x1_GF32=\s*(?P<v5>[0-9.]+)% \| 5x1_Can16\+Maj=\s*(?P<c16>[0-9.]+)%",
            ln,
        ):
            data["telemetry_16b"] = {k: float(m[k]) for k in ("r1", "v3", "v4", "v5", "c16")}
        elif m := re.search(
            r"\[DucksTakeOff_444 Cross-Channel \(Y,U,V\)_b\] Sep_R1-BP=\s*(?P<sep>[0-9.]+)% \| Cross_GF8=\s*(?P<gf8>[0-9.]+)% \| Cross_3Orb=\s*(?P<orb>[0-9.]+)%",
            ln,
        ):
            data["yuv444_cross3"] = {k: float(m[k]) for k in ("sep", "gf8", "orb")}
        elif m := re.search(
            r"\[1T Decode Speed\] GF\(32\) Can16\+Maj \(2M x 48-cell 240b blocks = (?P<mb>[0-9.]+) MB\): (?P<mbs>[0-9.]+) MB/s",
            ln,
        ):
            data["decode_throughput_1t"] = {"bench_mb": float(m["mb"]), "dec_mbs": float(m["mbs"])}

    cur_clip = None
    cur_mode = None
    lines_b = out_bucket.splitlines()
    for i, ln in enumerate(lines_b):
        if m := re.match(r"\[(?P<clip>\S+) \| (?P<mode>RAW|GRAY\(x\^\(x>>1\)\)|MED\(ZZ\))\] Raw=(?P<raw>\d+)", ln):
            cur_clip, cur_mode = m["clip"], m["mode"]
        elif cur_clip and "GRAY" in (cur_mode or "") and "8x30 (3 vs 5):" in ln:
            m1 = re.search(r"R1-BP=\s*(?P<r1>[0-9.]+)%.*1x3_GF8=\s*(?P<g3>[0-9.]+)% \| GF8->3Orb=\s*(?P<o3>[0-9.]+)% \| GF8->Can4\+M=\s*(?P<c4>[0-9.]+)%", ln)
            m2 = re.search(r"1x5_GF32=\s*(?P<g5>[0-9.]+)%.*Can16\+Maj=\s*(?P<c16>[0-9.]+)%.*Can16\+R1\+Maj=\s*(?P<c16r>[0-9.]+)%.*Can10\+Fib=\s*(?P<c10>[0-9.]+)%", lines_b[i + 1])
            m3 = re.search(r"Hybrid\(No5\)=\s*(?P<hn5>[0-9.]+)% \| Hybrid\(\+GF32_Can16\)=\s*(?P<hw5>[0-9.]+)% \(delta=(?P<db>[+-]\d+) B\)", lines_b[i + 2])
            m4 = re.search(r"12x20 \(4 vs 5\): R1-BP=\s*(?P<r1_12>[0-9.]+)% \| 1x4_GF16=\s*(?P<g4>[0-9.]+)% \| 1x5_GF32=\s*(?P<g5_12>[0-9.]+)% \| GF32_Can16\+Maj=\s*(?P<c16_12>[0-9.]+)%", lines_b[i + 3])
            data["quotient_8x30_gray"].append({
                "clip": cur_clip,
                "r1_bp": float(m1["r1"]), "gf8": float(m1["g3"]), "gf8_3orb": float(m1["o3"]), "gf8_can4_maj": float(m1["c4"]),
                "gf32": float(m2["g5"]), "can16_maj": float(m2["c16"]), "can16_r1_maj": float(m2["c16r"]), "can10_fib": float(m2["c10"]),
                "hyb_no5": float(m3["hn5"]), "hyb_plus_can16": float(m3["hw5"]), "hyb_delta_bytes": int(m3["db"]),
                "grid12x20_r1": float(m4["r1_12"]), "grid12x20_gf16": float(m4["g4"]),
                "grid12x20_gf32": float(m4["g5_12"]), "grid12x20_can16": float(m4["c16_12"]),
            })
        elif cur_clip and (m := re.search(
            r"MED Rice_240 = (?P<rb>\d+) \(\s*(?P<rp>[0-9.]+)%\) \| Rice \+ Per-Plane GF32_Can16/3Orb = (?P<hb>\d+) \(\s*(?P<hp>[0-9.]+)%, saved (?P<sb>-?\d+) B\)",
            ln,
        )):
            data["med_rice_16x15_hybrid"].append({
                "clip": cur_clip, "rice_bytes": int(m["rb"]), "rice_pct": float(m["rp"]),
                "hybrid_bytes": int(m["hb"]), "hybrid_pct": float(m["hp"]), "saved_bytes": int(m["sb"]),
            })

    lines_n = out_nat.splitlines()
    for i, ln in enumerate(lines_n):
        if m := re.match(r"\[(?P<clip>\S+) \| Native 16x16\]", ln):
            m_raw = re.search(r"Bitplanes\(Raw\) : R1-BP=\s*(?P<a>[0-9.]+)% -> \+GF32\(Can16\)\+GF8\(3Orb\) Ranked =\s*(?P<b>[0-9.]+)%", lines_n[i + 1])
            m_gry = re.search(r"Bitplanes\(Gray\): R1-BP=\s*(?P<a>[0-9.]+)% -> \+GF32\(Can16\)\+GF8\(3Orb\) Ranked =\s*(?P<b>[0-9.]+)%", lines_n[i + 2])
            m_ful = re.search(r"Full LOGOS Core\(MED\+Rice\+QuadGF\): (?P<ab>\d+) \(\s*(?P<ap>[0-9.]+)%\) -> \+GF32_Can16\+3Orb: (?P<bb>\d+) \(\s*(?P<bp>[0-9.]+)%, saved (?P<sb>[+-]?\d+) B\)", lines_n[i + 3])
            data["native_16x16"].append({
                "clip": m["clip"],
                "raw_bp_r1": float(m_raw["a"]), "raw_bp_ranked": float(m_raw["b"]),
                "gray_bp_r1": float(m_gry["a"]), "gray_bp_ranked": float(m_gry["b"]),
                "core_bytes": int(m_ful["ab"]), "core_pct": float(m_ful["ap"]),
                "core_plus_bytes": int(m_ful["bb"]), "core_plus_pct": float(m_ful["bp"]),
                "net_saved_bytes": int(m_ful["sb"]),
            })

    assert len(data["quotient_8x30_gray"]) == 5, len(data["quotient_8x30_gray"])
    assert len(data["native_16x16"]) == 5, len(data["native_16x16"])
    assert len(data["width_sweep_8x40"]) == 10, len(data["width_sweep_8x40"])
    assert data["telemetry_16b"] and data["decode_throughput_1t"]

    DATA_DIR.mkdir(parents=True, exist_ok=True)
    out_path = DATA_DIR / "gf32_bucket_results.json"
    out_path.write_text(json.dumps(data, indent=2), encoding="utf-8")
    print(f"Wrote verified GF(3/8/32) quotient results to {out_path}")


if __name__ == "__main__":
    main()
