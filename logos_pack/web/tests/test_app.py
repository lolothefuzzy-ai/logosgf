#!/usr/bin/env python3
"""End-to-end test of the LOGOS app (web/server.py, the lgf CLI and the browser decoder).

    python3 web/tests/test_app.py [--lgf PATH] [--keep] [--no-browser] [--no-wasm]

Needs: Python 3.8+, ffmpeg / ffprobe on PATH, a built lgf CLI (build/lgf by default). Optional: node (checks the
WebAssembly decoder against the native one) and node's playwright package with a Chromium (drives the test window and
the player as a user would). Missing optional parts are reported as SKIP, not as failures.

Every input is generated here with ffmpeg (testsrc2), so the test runs anywhere. It starts its own server on a free
port with a temporary work folder, and removes both at the end (--keep leaves the folder for inspection).
Exit code 0 when every check passes.
"""
import argparse, json, os, shutil, socket, subprocess, sys, tempfile, time, urllib.error, urllib.parse, urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
WEB = os.path.dirname(HERE)
ROOT = os.path.dirname(WEB)

ap = argparse.ArgumentParser()
ap.add_argument("--lgf", help="lgf CLI (default: build/lgf, build/lgf.exe or build/Release/lgf.exe)")
ap.add_argument("--keep", action="store_true", help="keep the temporary folder")
ap.add_argument("--no-browser", action="store_true", help="skip the Chromium part")
ap.add_argument("--no-wasm", action="store_true", help="skip the node WebAssembly check")
A = ap.parse_args()

RESULTS = []


def check(name, ok, detail=""):
    RESULTS.append((name, "PASS" if ok else "FAIL", detail))
    print(("PASS " if ok else "FAIL ") + name + (" | " + detail if detail else ""), flush=True)
    return ok


def skip(name, why):
    RESULTS.append((name, "SKIP", why))
    print("SKIP " + name + " | " + why, flush=True)


def find_lgf():
    if A.lgf:
        return A.lgf
    for c in ("build/lgf", "build/lgf.exe", "build/Release/lgf.exe", "build/RelWithDebInfo/lgf.exe", "build/Debug/lgf.exe"):
        p = os.path.join(ROOT, c)
        if os.path.exists(p):
            return p
    sys.exit("lgf CLI not found: build it first (cmake -S . -B build && cmake --build build) or pass --lgf")


LGF = find_lgf()
for tool in ("ffmpeg", "ffprobe"):
    if not shutil.which(tool):
        sys.exit(tool + " must be on PATH")
TMP = tempfile.mkdtemp(prefix="lgf_app_test_")
MEDIA = os.path.join(TMP, "media")
os.makedirs(MEDIA)


def ff(*args):
    subprocess.run(["ffmpeg", "-v", "error", "-y", "-nostdin"] + list(args), check=True)


def has_encoder(name):
    out = subprocess.run(["ffmpeg", "-v", "error", "-hide_banner", "-encoders"], capture_output=True, text=True).stdout
    return any(line.split()[1:2] == [name] for line in out.splitlines() if len(line.split()) > 1)


# ---------------- inputs ----------------
SRC = "testsrc2=size={}:rate={}"
H264 = has_encoder("libx264")
media = {}
media["h264"] = os.path.join(MEDIA, "clip_h264.mp4" if H264 else "clip_mpeg4.mkv")
ff("-f", "lavfi", "-i", SRC.format("640x360", 30), "-frames:v", "60",
   *(["-c:v", "libx264", "-crf", "23", "-pix_fmt", "yuv420p"] if H264 else ["-c:v", "ffv1", "-pix_fmt", "yuv420p"]), media["h264"])
media["rgb"] = os.path.join(MEDIA, "clip_rgb.mkv")
ff("-f", "lavfi", "-i", SRC.format("320x240", 30), "-frames:v", "30", "-c:v", "png", "-pix_fmt", "rgb24", media["rgb"])
media["ten"] = os.path.join(MEDIA, "clip_10bit.mkv")
ff("-f", "lavfi", "-i", SRC.format("320x240", 25), "-frames:v", "20", "-c:v", "ffv1", "-pix_fmt", "yuv420p10le", media["ten"])
media["twelve"] = os.path.join(MEDIA, "clip_12bit.mkv")
ff("-f", "lavfi", "-i", SRC.format("320x240", 25), "-frames:v", "10", "-c:v", "ffv1", "-pix_fmt", "yuv420p12le", media["twelve"])
media["gray"] = os.path.join(MEDIA, "clip_gray.mkv")
ff("-f", "lavfi", "-i", SRC.format("320x240", 25), "-frames:v", "10", "-c:v", "ffv1", "-pix_fmt", "gray", media["gray"])
media["png"] = os.path.join(MEDIA, "still.png")
ff("-f", "lavfi", "-i", SRC.format("400x300", 1), "-frames:v", "1", media["png"])
media["text"] = os.path.join(MEDIA, "notes.txt")
with open(media["text"], "w") as f:
    f.write("not a video\n")

# ---------------- server ----------------
s = socket.socket(); s.bind(("127.0.0.1", 0)); PORT = s.getsockname()[1]; s.close()
BASE = "http://127.0.0.1:%d" % PORT
WORK = os.path.join(TMP, "work")


def start_server():
    p = subprocess.Popen([sys.executable, os.path.join(WEB, "server.py"), "--port", str(PORT), "--work", WORK, "--lgf", LGF],
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    for _ in range(100):
        try:
            urllib.request.urlopen(BASE + "/api/jobs", timeout=2).read()
            return p
        except (urllib.error.URLError, ConnectionError):
            if p.poll() is not None:
                sys.exit("server did not start: " + p.stdout.read())
            time.sleep(0.1)
    sys.exit("server did not answer")


def req(path, data=None, headers=None, method=None):
    r = urllib.request.Request(BASE + path, data=data, headers=headers or {}, method=method)
    try:
        with urllib.request.urlopen(r, timeout=60) as resp:
            return resp.status, dict(resp.headers), resp.read()
    except urllib.error.HTTPError as e:
        return e.code, dict(e.headers), e.read()


def upload(path, name=None):   # the page sends the name URI-encoded (encodeURIComponent)
    with open(path, "rb") as f:
        code, _, body = req("/api/upload", f.read(), {"X-Filename": urllib.parse.quote(name or os.path.basename(path), safe="")})
    return code, json.loads(body)


def encode(jid, timeout=300, **opts):
    code, _, body = req("/api/encode/" + jid, json.dumps(opts).encode(), {"Content-Type": "application/json"})
    if code != 200:
        return {"state": "error", "error": "encode request: %d %s" % (code, body[:200])}
    t = time.time()
    while time.time() - t < timeout:
        j = json.loads(req("/api/job/" + jid)[2])
        if j.get("state") in ("done", "error"):
            return j
        time.sleep(0.2)
    return {"state": "timeout"}


def lgf_records(path):
    """(frame number, offset of the record's size word, size, key) for every frame record of an .lgf file."""
    b = open(path, "rb").read()
    o, n, out = 64, 0, []
    while o + 4 <= len(b) and b[o:o + 4] != b"LGFI":
        w = int.from_bytes(b[o:o + 4], "little")
        out.append((n, o, w & 0x7FFFFFFF, w >> 31))
        o += 4 + (w & 0x7FFFFFFF); n += 1
    return out


srv = start_server()
jobs = {}
try:
    # pages, headers, routes
    code, h, body = req("/")
    check("test window page", code == 200 and b"<html" in body.lower())
    code, h, body = req("/player")
    check("player page, cross-origin isolated", code == 200 and h.get("Cross-Origin-Opener-Policy") == "same-origin"
          and h.get("Cross-Origin-Embedder-Policy") == "require-corp", "COOP/COEP sent" if code == 200 else str(code))
    names = ("lgfdec.js", "lgfdec.wasm", "lgfdec_mt.js", "lgfdec_mt.wasm", "decoder_worker.js", "lgf.js", "app.css")
    codes = [req("/static/" + n, method="HEAD")[0] for n in names]
    check("static files served", all(c == 200 for c in codes), " ".join("%s %d" % x for x in zip(names, codes)))
    _, h, _ = req("/static/lgfdec.wasm", method="HEAD")
    check("wasm MIME type", h.get("Content-Type", "").startswith("application/wasm"), h.get("Content-Type", ""))
    codes = [req(p)[0] for p in ("/static/../server.py", "/static/..%2fserver.py", "/files/000000000000/out.lgf", "/api/job/zzz")]
    check("no path escape, unknown routes 404", all(c == 404 for c in codes), str(codes))

    # refused upload
    code, j = upload(media["text"])
    check("non-video upload refused", code == 415, j.get("error", ""))

    # the normal path: upload, probe, encode with comparisons, verify
    code, j = upload(media["h264"])
    ok = code == 200 and j["probe"]["width"] == 640 and j["probe"]["height"] == 360
    check("upload + probe (H.264 4:2:0)", ok, "%s %sx%s %s" % (j.get("name"), j["probe"].get("width"), j["probe"].get("height"),
                                                            j["probe"].get("pix_fmt")) if code == 200 else str(j))
    jobs["h264"] = j["id"]
    r = encode(j["id"], key=15, compare=["ffv1", "x264"] if H264 else ["ffv1"])
    L = r.get("results", {}).get("lgf", {})
    check("encode + verify (H.264 source)", r["state"] == "done" and L.get("verified") is True and L.get("frames") == 60
          and L.get("lossless") is True and L.get("pix_fmt") == "yuv420p", L.get("verify_msg") or r.get("error", r["state"]))
    check("keyframes every 15 frames", L.get("keyframes") == 4, "keyframes %s" % L.get("keyframes"))
    cmp_ = r.get("results", {})
    check("FFV1 / x264 comparison", all("bytes" in cmp_.get(c, {}) for c in (["ffv1", "x264"] if H264 else ["ffv1"])),
          "lgf %s B, ffv1 %s B, x264 %s B" % (L.get("lgf_bytes"), cmp_.get("ffv1", {}).get("bytes"), cmp_.get("x264", {}).get("bytes")))

    # HTTP Range (the player streams and seeks with it) and download
    path = "/files/%s/out.lgf" % j["id"]
    out_lgf = os.path.join(WORK, j["id"], "out.lgf")
    size = os.path.getsize(out_lgf)
    code, h, body = req(path, headers={"Range": "bytes=0-63"})
    check("Range request (header)", code == 206 and len(body) == 64 and body[:8] == b"LOGOSGF\x00"
          and h.get("Content-Range") == "bytes 0-63/%d" % size, "%d %s" % (code, h.get("Content-Range")))
    code, h, body = req(path, headers={"Range": "bytes=-16"})
    check("Range request (suffix: index trailer)", code == 206 and len(body) == 16, "%d %s" % (code, h.get("Content-Range")))
    code, h, body = req(path + "?dl=1")
    dl = os.path.join(TMP, "download.lgf")
    open(dl, "wb").write(body)
    check("download", code == 200 and len(body) == size and "clip_h264.lgf" in h.get("Content-Disposition", "")
          if H264 else code == 200 and len(body) == size, h.get("Content-Disposition", ""))
    v = subprocess.run([LGF, "verify", dl, media["h264"], "--json"], capture_output=True, text=True)
    check("downloaded file verifies against the source", v.returncode == 0 and json.loads(v.stdout).get("ok") is True, v.stdout.strip()[:120])
    code, h, body = req("/api/events/" + j["id"])
    check("server-sent events (finished job)", code == 200 and body.startswith(b"data: ") and b'"state": "done"' in body)

    # a hostile, non-ASCII, over-long file name: stored as text, decodable, a safe download name
    evil = "<img src=x onerror=alert(1)> vid\u00e9o \u65e5\u672c\u8a9e 100% " + "\u30c6" * 150 + ".mp4"
    code, j = upload(media["png"], evil)
    jobs["evil"] = j["id"]
    back = urllib.parse.unquote(j.get("name", ""))
    check("hostile / non-ASCII / long file name stored", code == 200 and back == evil[:120] and back.startswith("<img"),
          "%d chars kept of %d" % (len(back), len(evil)))
    r = encode(j["id"])
    code, h, _ = req("/files/%s/out.lgf?dl=1" % j["id"], method="HEAD")
    cd = h.get("Content-Disposition", "")
    check("download name: ASCII fallback + UTF-8 name", r["state"] == "done" and 'filename="' in cd and "filename*=UTF-8''" in cd
          and urllib.parse.unquote(cd.split("filename*=UTF-8''")[1]).endswith(".lgf") and "<" not in cd.split("filename*")[0], cd[:90])

    # other layouts and depths
    for key, want in (("rgb", dict(pix_fmt="rgb24", layout="rgb", frames=30)),
                      ("ten", dict(pix_fmt="yuv420p10le", depth=10, frames=20)),
                      ("gray", dict(pix_fmt="gray", frames=10)),
                      ("png", dict(frames=1))):
        code, j = upload(media[key])
        jobs[key] = j["id"]
        r = encode(j["id"])
        L = r.get("results", {}).get("lgf", {})
        good = r["state"] == "done" and L.get("verified") is True and L.get("lossless") is True and all(L.get(k) == v for k, v in want.items())
        check("encode + verify (%s)" % os.path.basename(media[key]), good,
              "%s %s depth %s, %s" % (L.get("pix_fmt"), L.get("layout"), L.get("depth"), L.get("verify_msg") or r.get("error", r["state"])))

    # a depth not stored losslessly: refused with a clear message, then stored with the 8-bit option
    code, j = upload(media["twelve"])
    jobs["twelve"] = j["id"]
    r = encode(j["id"])
    check("12-bit refused without the 8-bit option", r["state"] == "error" and "8 bits" in (r.get("error") or ""), (r.get("error") or "")[:110])
    r = encode(j["id"], depth8=True)
    L = r.get("results", {}).get("lgf", {})
    check("12-bit with the 8-bit option (not lossless, marked)", r["state"] == "done" and L.get("lossless") is False
          and L.get("verified") is True, "%s, %s" % (L.get("note"), L.get("verify_msg")))

    # a second encode while one runs is refused; jobs survive a server restart
    code, j2 = upload(media["gray"])
    req("/api/encode/" + j2["id"], b"{}", {"Content-Type": "application/json"})
    code2 = req("/api/encode/" + j2["id"], b"{}", {"Content-Type": "application/json"})[0]
    t = time.time()
    while json.loads(req("/api/job/" + j2["id"])[2]).get("state") not in ("done", "error") and time.time() - t < 120:
        time.sleep(0.2)
    check("second encode of a running job refused", code2 == 409, str(code2))
    srv.terminate(); srv.wait(10)
    srv = start_server()
    listed = {x["id"]: x["state"] for x in json.loads(req("/api/jobs")[2])}
    check("jobs kept across a server restart", all(listed.get(i) == "done" for i in (jobs["h264"], jobs["rgb"], jobs["ten"])),
          "%d jobs listed" % len(listed))
    code = req("/api/delete/" + j2["id"], b"", method="POST")[0]
    check("delete job", code == 200 and req("/api/job/" + j2["id"])[0] == 404 and not os.path.exists(os.path.join(WORK, j2["id"])))

    # the WebAssembly decoder (what the player runs) against the native decoder, frame by frame
    node = shutil.which("node")
    if A.no_wasm or not node:
        skip("WebAssembly decoder = native decoder", "--no-wasm" if A.no_wasm else "node not found")
    else:
        for key in ("h264", "rgb", "ten", "gray"):
            f = os.path.join(WORK, jobs[key], "out.lgf")
            nat, wasm = os.path.join(TMP, key + ".native"), os.path.join(TMP, key + ".wasm")
            subprocess.run([LGF, "decode", f, nat + ".raw"], check=True, capture_output=True)
            raw = open(nat + ".raw", "rb").read()
            if key == "ten":   # the player shows 10-bit pictures rounded to 8 bits: the same rounding here
                raw = bytes(min(255, (int.from_bytes(raw[i:i + 2], "little") + 2) >> 2) for i in range(0, len(raw), 2))
            w = subprocess.run([node, os.path.join(HERE, "wasm_decode.js"), os.path.join(WEB, "static", "lgfdec.js"), f, wasm],
                               capture_output=True, text=True)
            got = open(wasm, "rb").read() if os.path.exists(wasm) else b""
            check("WebAssembly decoder = native decoder (%s)" % key, w.returncode == 0 and got == raw,
                  "%s, %d bytes" % (w.stdout.strip() or w.stderr.strip()[-150:], len(got)))

    # the browser: test window and player driven as a user would, canvas compared with the native decoder
    pw = shutil.which("node") and subprocess.run([shutil.which("node"), "-e", "require('playwright')"], capture_output=True).returncode == 0
    if A.no_browser or not pw:
        skip("browser (test window + player)", "--no-browser" if A.no_browser else "node playwright not found")
    else:
        # a damaged copy of the H.264 file: a frame between two keyframes overwritten in the middle of its payload
        src = os.path.join(WORK, jobs["h264"], "out.lgf")
        recs = lgf_records(src)
        n, off, ln, _ = recs[20]
        b = bytearray(open(src, "rb").read())
        for i in range(off + 4 + ln // 2, off + 4 + ln // 2 + 16):
            b[i] ^= 0x5A
        dmg = os.path.join(TMP, "damaged.lgf")
        open(dmg, "wb").write(b)
        rgb_lgf = os.path.join(WORK, jobs["rgb"], "out.lgf")
        subprocess.run([LGF, "decode", rgb_lgf, os.path.join(TMP, "rgb_native.rgb")], check=True, capture_output=True)
        cap = os.path.join(TMP, "cap")
        os.makedirs(cap)
        bt = subprocess.run([shutil.which("node"), os.path.join(HERE, "test_browser.js"), BASE, media["h264"], jobs["rgb"], dmg, cap, jobs["evil"]],
                            capture_output=True, text=True, timeout=900)
        out = {}
        for line in bt.stdout.splitlines():
            if line.startswith("{"):
                out.update(json.loads(line))
        if bt.returncode != 0 or not out:
            check("browser run", False, (bt.stderr or bt.stdout).strip()[-400:])
        else:
            tw = out.get("window", {})
            check("browser: test window upload -> encode -> verify", tw.get("stage") == "Done" and "identical" in tw.get("result", ""),
                  "%s | %s" % (tw.get("stage"), tw.get("result", "")[:100]))
            pl = out.get("play", {})
            check("browser: player plays the job's file to the end", pl.get("shown") == 60 and not pl.get("err"),
                  "%s frames, %s, %s decoder threads, %s stalls" % (pl.get("shown"), pl.get("draw"), pl.get("threads"), pl.get("stalls")))
            rgb = open(os.path.join(TMP, "rgb_native.rgb"), "rb").read()
            fb = 320 * 240 * 3
            for mode in ("gl", "2d", "t1"):
                frames = out.get("seek_" + mode, [])
                same = [open(os.path.join(cap, "%s_%d.rgb" % (mode, fr)), "rb").read() == rgb[fr * fb:(fr + 1) * fb] for fr in frames]
                check("browser: canvas = native decode after seeks (%s)" % {"gl": "WebGL", "2d": "2D canvas", "t1": "1 thread"}[mode],
                      bool(frames) and all(same), "frames %s: %s" % (frames, ["same" if x else "DIFFERENT" for x in same]))
            dm = out.get("damaged", {})
            nk = next(k for k, _, _, kf in recs if kf and k > 20)
            check("browser: damaged frame skips to the next keyframe", dm.get("skipped") == 1 and not dm.get("err")
                  and dm.get("shown") == 60 and "keyframe %d" % nk in (dm.get("note") or ""),
                  "skipped %s, reached frame %s of 60, note: %s" % (dm.get("skipped"), dm.get("shown"), dm.get("note")))
            jl = out.get("joblist", {})
            check("browser: job list shows a hostile file name as text", jl.get("imgs") == 0 and jl.get("literal") is True and not jl.get("alert"),
                  "img elements %s, name shown literally %s, alert %s" % (jl.get("imgs"), jl.get("literal"), jl.get("alert")))
            check("browser: no page errors", not out.get("errors"), "; ".join(out.get("errors", []))[:300])
finally:
    srv.terminate()
    try:
        srv.wait(10)
    except subprocess.TimeoutExpired:
        srv.kill()
    if A.keep:
        print("kept:", TMP)
    else:
        shutil.rmtree(TMP, ignore_errors=True)

fails = [r for r in RESULTS if r[1] == "FAIL"]
print("\n%d passed, %d failed, %d skipped" % (sum(r[1] == "PASS" for r in RESULTS), len(fails), sum(r[1] == "SKIP" for r in RESULTS)))
sys.exit(1 if fails else 0)
