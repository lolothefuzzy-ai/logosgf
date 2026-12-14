#!/usr/bin/env python3
"""Long runs (PREFLIGHT C4): encode / verify long inputs with the lgf CLI and check what only shows over time.

    python3 long_run.py LGF_CLI LGFDEC_JS OUT.jsonl input [input...]

Per input: encode with --key auto (4 threads), the resident memory of the encoder and of the verifying decoder
sampled every 0.2 s (a leak shows as growth after the first seconds), where the keyframes fall (seconds apart),
verify against the source, then with the WebAssembly decoder (the player's): the whole file in order, the same file
with 3 frames damaged (at 25 / 50 / 75 %, between keyframes: playback must resume at the next keyframe), and a seek to
every keyframe. Every picture is compared (SHA-1) with the native decoder's output of the intact file.
"""
import hashlib, json, os, random, subprocess, sys, threading, time

LGF, WASM, OUT = sys.argv[1], sys.argv[2], sys.argv[3]
HERE = os.path.dirname(os.path.abspath(__file__))


def run_sampled(cmd):
    """run cmd; returns (returncode, stdout, stderr, wall_s, [(t, rss_mib)])"""
    t0 = time.time()
    p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    samples, res = [], {}

    def rd(name, f):
        res[name] = f.read()
    th = [threading.Thread(target=rd, args=(n, f)) for n, f in (("o", p.stdout), ("e", p.stderr))]
    for t in th:
        t.start()
    while p.poll() is None:
        try:
            for line in open("/proc/%d/status" % p.pid):
                if line.startswith("VmRSS:"):
                    samples.append((round(time.time() - t0, 2), int(line.split()[1]) / 1024))
        except OSError:
            pass
        time.sleep(0.2)
    for t in th:
        t.join()
    return p.returncode, res["o"].decode(), res["e"].decode(), time.time() - t0, samples


def records(path):
    b = open(path, "rb").read()
    o, out = 64, []
    while o + 4 <= len(b) and b[o:o + 4] != b"LGFI":
        w = int.from_bytes(b[o:o + 4], "little")
        out.append((o, w & 0x7FFFFFFF, w >> 31))
        o += 4 + (w & 0x7FFFFFFF)
    return out


def mem_summary(s):
    if not s:
        return {}
    peak = max(r for _, r in s)
    n = len(s)
    q = lambda f: round(s[min(n - 1, int(f * n))][1], 1)
    return dict(peak_mib=round(peak, 1), at_25=q(0.25), at_50=q(0.5), at_75=q(0.75), at_end=round(s[-1][1], 1), samples=n)


for src in sys.argv[4:]:
    name = os.path.splitext(os.path.basename(src))[0]
    lgf = os.path.join(os.path.dirname(OUT) or ".", name + ".lgf")
    row = dict(clip=name, source=os.path.basename(src))
    rc, o, e, wall, s = run_sampled([LGF, "encode", src, lgf, "--key", "auto", "--threads", "4", "--json"])
    if rc:
        row["error"] = "encode failed: " + e[-300:]
        print(json.dumps(row)); open(OUT, "a").write(json.dumps(row) + "\n"); continue
    enc = json.loads(o)
    row.update(frames=enc["frames"], width=enc["width"], height=enc["height"], fps=enc["fps"], pix_fmt=enc["pix_fmt"],
               lgf_bytes=enc["lgf_bytes"], ratio=enc["ratio"], encode_fps=enc["encode_fps"], encode_mem=mem_summary(s))
    num, den = (int(x) for x in enc["fps"].split("/"))
    rec = records(lgf)
    keys = [i for i, (_, _, k) in enumerate(rec) if k]
    gaps = [(b - a) * den / num for a, b in zip(keys, keys[1:])]
    row["keyframes"] = dict(count=len(keys), first=keys[:6], gap_s_min=round(min(gaps), 2) if gaps else None,
                            gap_s_max=round(max(gaps), 2) if gaps else None, key_bytes_share=round(sum(rec[k][1] for k in keys) / sum(r[1] for r in rec), 4))
    rc, o, e, wall, s = run_sampled([LGF, "verify", lgf, src, "--json", "--threads", "4"])
    v = json.loads(o) if o.strip().startswith("{") else {}
    row["verify"] = dict(ok=v.get("ok"), frames=v.get("frames"), decode_fps=v.get("decode_fps"), mem=mem_summary(s))
    # native hashes of the intact file, streamed (the raw output of a long file does not need to fit on disk)
    fb = None
    p = subprocess.Popen([LGF, "decode", lgf, "-", "--threads", "4"], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
    info = json.loads(subprocess.run([LGF, "info", lgf, "--json"], capture_output=True, text=True).stdout)
    fb = info["raw_bytes"] // info["frames"]
    native = []
    while True:
        chunk = p.stdout.read(fb)
        if len(chunk) < fb:
            break
        native.append(hashlib.sha1(chunk).hexdigest())
    p.wait()
    row["native_frames"] = len(native)
    if enc.get("depth", 8) > 8:
        row["wasm"] = "skipped: 10-bit pictures are compared in web/tests/test_app.py"
    else:
        def wasm_run(path):
            r = subprocess.run(["node", os.path.join(HERE, "long_check.js"), WASM, path], capture_output=True, text=True)
            return r.stdout.split("\n")
        lines = wasm_run(lgf)
        play = {int(l.split()[1]): l.split()[2] for l in lines if l.startswith("play ")}
        seek = [l.split() for l in lines if l.startswith("seek")]
        row["wasm_intact"] = dict(frames=len(play), identical=all(play.get(i) == h for i, h in enumerate(native)) and len(play) == len(native),
                                  seeks=len([x for x in seek if x[0] == "seek" and int(x[1]) in keys]),
                                  seeks_identical=all(x[0] == "seek" and native[int(x[1])] == x[2] for x in seek),
                                  heap_mib=round(int([l for l in lines if l.startswith("peak_heap")][0].split()[1]) / 2 ** 20, 1))
        # damage 3 frames between keyframes
        rnd = random.Random(7)
        b = bytearray(open(lgf, "rb").read())
        hit = []
        for frac in (0.25, 0.5, 0.75):
            n = int(frac * len(rec))
            while n < len(rec) and rec[n][2]:
                n += 1
            off, ln, _ = rec[n]
            for i in range(16):
                b[off + 4 + rnd.randrange(ln)] ^= 1 << rnd.randrange(8)
            hit.append(n)
        dmg = lgf + ".damaged"
        open(dmg, "wb").write(b)
        lines = wasm_run(dmg)
        os.remove(dmg)
        play = {int(l.split()[1]): l.split()[2] for l in lines if l.startswith("play ")}
        damaged = [int(l.split()[1]) for l in lines if l.startswith("damaged")]
        want_skip = set()
        for n in damaged:
            k = next((x for x in keys if x > n), len(native))
            want_skip.update(range(n, k))
        row["wasm_damaged"] = dict(damaged_at=hit, detected=damaged, shown=len(play), skipped=len(want_skip),
                                   resumed_identical=all(play.get(i) == native[i] for i in range(len(native)) if i not in want_skip)
                                   and set(play) == set(range(len(native))) - want_skip)
    os.remove(lgf)
    print(json.dumps(row), flush=True)
    open(OUT, "a").write(json.dumps(row) + "\n")
