#!/usr/bin/env python3
"""LOGOS test window and player: local web app (Python standard library + ffmpeg + the lgf CLI).

    python3 web/server.py [--open] [--port 8765] [--host 127.0.0.1] [--lgf build/lgf] [--work web/work] [--threads N]

Then open http://127.0.0.1:8765/ (test window) or /player (streaming player); --open does it for you. Without a built
lgf CLI the server builds it first (CMake), so a fresh checkout starts with this one command.
Jobs: upload -> probe (ffprobe, and `lgf probe` for what LOGOS will store: native layout, lossless or not) -> encode to .lgf
(live progress) -> verify + decode timing (one threaded pass) -> optional FFV1 / x264-lossless comparison on exactly the
samples LOGOS stored (decoded from the .lgf, in its native pixel format). Files are served with HTTP Range support, so the player streams and seeks them.
"""
import argparse, json, mimetypes, os, re, shutil, subprocess, sys, threading, time, uuid, webbrowser
from http.server import ThreadingHTTPServer, BaseHTTPRequestHandler
from urllib.parse import urlparse, parse_qs, quote, unquote

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
LGF_PATHS = ("build/lgf", "build/lgf.exe", "build/Release/lgf.exe", "build/RelWithDebInfo/lgf.exe", "build/Debug/lgf.exe")
ap = argparse.ArgumentParser()
ap.add_argument("--port", type=int, default=8765)
ap.add_argument("--host", default="127.0.0.1")
ap.add_argument("--lgf", help="the lgf CLI (default: found under build/, built with CMake if missing)")
ap.add_argument("--open", action="store_true", help="open the test window in the default browser")
ap.add_argument("--work", default=os.path.join(HERE, "work"))
ap.add_argument("--max-upload-gb", type=float, default=8)
ap.add_argument("--threads", type=int, default=min(4, os.cpu_count() or 1), help="decoder slice threads for verify / timing")
A = ap.parse_args()
os.makedirs(A.work, exist_ok=True)
STATIC = os.path.join(HERE, "static")
JOBS, LOCK = {}, threading.Lock()
ID_RE = re.compile(r"^[0-9a-f]{12}$")


def jdir(jid):
    return os.path.join(A.work, jid)


def save(job):
    with open(os.path.join(jdir(job["id"]), "job.json"), "w") as f:
        json.dump(job, f)


def load_jobs():
    for jid in os.listdir(A.work):
        p = os.path.join(A.work, jid, "job.json")
        if ID_RE.match(jid) and os.path.exists(p):
            try:
                j = json.load(open(p))
                if j.get("state") in ("encoding", "verifying", "comparing", "queued"):
                    j["state"], j["error"] = "error", "server restarted during the job"
                JOBS[jid] = j
            except (OSError, ValueError):
                pass


def probe(path):
    r = subprocess.run(["ffprobe", "-v", "error", "-select_streams", "v:0", "-show_entries",
                        "stream=codec_name,width,height,r_frame_rate,nb_frames,pix_fmt,duration:format=duration,size,format_name",
                        "-of", "json", path], capture_output=True, text=True)
    if r.returncode:
        return None
    d = json.loads(r.stdout or "{}")
    if not d.get("streams"):
        return None
    s, fmt = d["streams"][0], d.get("format", {})
    num, den = (s.get("r_frame_rate") or "30/1").split("/")
    fps = float(num) / float(den or 1) if float(den or 1) else 30.0
    dur = float(s.get("duration") or fmt.get("duration") or 0)
    nb = int(s.get("nb_frames") or 0) or int(round(dur * fps))
    return dict(codec=s.get("codec_name"), width=s.get("width"), height=s.get("height"), fps=round(fps, 3),
                fps_str=s.get("r_frame_rate"), frames=nb, pix_fmt=s.get("pix_fmt"), duration=round(dur, 3),
                size=int(fmt.get("size") or os.path.getsize(path)), container=fmt.get("format_name"), plan=lgf_probe(path))


def lgf_probe(path):  # what `lgf encode` would store for this source (one copy of the presort rules: the CLI)
    r = subprocess.run([A.lgf, "probe", path], capture_output=True, text=True)
    try:
        return json.loads(r.stdout) if r.returncode == 0 else None
    except ValueError:
        return None


X264 = {"yuv420p", "yuv422p", "yuv444p", "gray", "yuv420p10le", "yuv422p10le", "yuv444p10le", "gray10le"}  # libx264 (lossless at -qp 0, 10-bit
# builds); RGB goes to libx264rgb


def run_job(jid, opts):
    job = JOBS[jid]
    d, src = jdir(jid), job["source"]
    out = os.path.join(d, "out.lgf")
    frames = int(opts.get("frames") or 0)
    total = frames or job["probe"]["frames"] or 0

    def upd(**kw):
        with LOCK:
            job.update(kw)
            job["t"] = time.time()
            save(job)

    try:
        upd(state="encoding", progress=dict(frame=0, total=total, bytes=0), results={}, error=None)
        cmd = [A.lgf, "encode", src, out, "--progress", "--json", "--key", str(opts.get("key", "auto")),
               "--fast", str(int(opts.get("fast", 0))), "--threads", str(int(opts.get("threads", 4))),
               "--layout", "rgb" if opts.get("layout") == "rgb" else "auto"]
        if opts.get("depth8"):
            cmd.append("--depth8")
        if frames:
            cmd += ["--frames", str(frames)]
        t0 = time.time()
        p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        err = []
        for line in p.stderr:
            m = re.match(r"progress frame=(\d+) bytes=(\d+) key=(\d)", line)
            if m:
                el = time.time() - t0
                f_, b_ = int(m.group(1)), int(m.group(2))
                upd(progress=dict(frame=f_, total=total, bytes=b_, fps=round(f_ / el, 2) if el else 0, elapsed=round(el, 1)))
            else:
                err.append(line.strip())
        outj = p.stdout.read()
        rc = p.wait()
        if rc == 3:   # refused: a bit depth not stored (12-bit, 10-bit RGB...) without the 8-bit option
            raise RuntimeError(" ".join(err).replace("lgf: ", "").replace("--depth8", "The \u201cstore the top 8 bits\u201d option"))
        if rc != 0:
            raise RuntimeError("encode failed: " + " ".join(err)[-400:])
        res = json.loads(outj)
        res["source_bytes"] = job["probe"]["size"]
        upd(results=dict(lgf=res), state="verifying")
        # one decode pass: compare with the source and time the decode calls (slice threads)
        v = subprocess.run([A.lgf, "verify", out, src, "--json", "--threads", str(A.threads)], capture_output=True, text=True)
        try:
            vj = json.loads(v.stdout)
        except ValueError:
            vj = {}
        res["verified"] = v.returncode == 0 and vj.get("ok") is True
        res["verify_msg"] = ("OK: %d frames identical to the source" % vj["frames"]) if res["verified"] else \
            ("MISMATCH at frame %s" % vj["bad_frame"] if vj else (v.stderr or v.stdout).strip()[-300:])
        res["decode_s"] = vj.get("decode_s")
        res["decode_threads"] = A.threads
        upd(results=dict(lgf=res))
        comps = [c for c in opts.get("compare", []) if c in ("ffv1", "x264")]
        if comps:
            upd(state="comparing")
            results = dict(lgf=res)
            # the same samples LOGOS stored: decoded from the .lgf (verified identical above) in its native pixel format
            pf = res["pix_fmt"].replace("yuvj", "yuv")   # same bytes; the j names only mean full range
            for c in comps:
                o = os.path.join(d, "cmp_" + c + ".mkv")
                if c == "ffv1":
                    enc = ["-c:v", "ffv1", "-level", "3", "-slices", "4", "-threads", "4"]
                elif pf == "rgb24":
                    enc = ["-c:v", "libx264rgb", "-qp", "0", "-preset", "medium", "-threads", "4"]
                elif pf in X264:
                    enc = ["-c:v", "libx264", "-qp", "0", "-preset", "medium", "-threads", "4"]
                else:
                    results[c] = dict(error=f"x264 cannot store {pf} without converting it")
                    upd(results=results)
                    continue
                dec = subprocess.Popen([A.lgf, "decode", out, "-", "--threads", str(A.threads)], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
                cmd = ["ffmpeg", "-v", "error", "-y", "-nostdin", "-f", "rawvideo", "-pix_fmt", pf, "-s", f"{res['width']}x{res['height']}",
                       "-framerate", res["fps"], "-i", "-"] + enc + [o]
                t = time.time()
                cr = subprocess.run(cmd, stdin=dec.stdout, capture_output=True, text=True)
                dec.stdout.close(); dec.wait()
                if cr.returncode == 0 and dec.returncode == 0:
                    results[c] = dict(bytes=os.path.getsize(o), encode_s=round(time.time() - t, 3), pix_fmt=pf, codec=enc[1])
                    os.remove(o)
                else:
                    results[c] = dict(error=(cr.stderr.strip() or "decode of the .lgf failed")[-200:])
                upd(results=results)
        upd(state="done")
    except Exception as e:  # report every failure to the page
        upd(state="error", error=str(e))


class H(BaseHTTPRequestHandler):
    server_version = "LOGOS/1"

    def log_message(self, *a):
        pass

    def end_headers(self):  # cross-origin isolation: lets the player use SharedArrayBuffer (threaded WASM decoder)
        self.send_header("Cross-Origin-Opener-Policy", "same-origin")
        self.send_header("Cross-Origin-Embedder-Policy", "require-corp")
        self.send_header("Cross-Origin-Resource-Policy", "same-origin")
        super().end_headers()

    def send_json(self, obj, code=200):
        b = json.dumps(obj).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(b)))
        self.end_headers()
        self.wfile.write(b)

    def send_file(self, path, download_name=None):
        if not os.path.isfile(path):
            return self.send_json({"error": "not found"}, 404)
        size = os.path.getsize(path)
        start, end, code = 0, size - 1, 200
        rng = self.headers.get("Range")
        if rng:
            m = re.match(r"bytes=(\d*)-(\d*)$", rng.strip())
            if not m or (not m.group(1) and not m.group(2)):
                self.send_response(416); self.send_header("Content-Range", f"bytes */{size}"); self.end_headers(); return
            if m.group(1):
                start = int(m.group(1)); end = int(m.group(2)) if m.group(2) else size - 1
            else:
                start = max(0, size - int(m.group(2)))
            end = min(end, size - 1)
            if start > end:
                self.send_response(416); self.send_header("Content-Range", f"bytes */{size}"); self.end_headers(); return
            code = 206
        ctype = mimetypes.guess_type(path)[0] or "application/octet-stream"
        if path.endswith(".wasm"):
            ctype = "application/wasm"
        if path.endswith(".lgf"):
            ctype = "application/x-logos-lgf"
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Accept-Ranges", "bytes")
        self.send_header("Content-Length", str(end - start + 1))
        if code == 206:
            self.send_header("Content-Range", f"bytes {start}-{end}/{size}")
        if download_name:   # RFC 6266: an ASCII fallback plus the UTF-8 name
            ascii_name = re.sub(r'[^A-Za-z0-9 ._()\[\]-]', "_", download_name)
            self.send_header("Content-Disposition", f"attachment; filename=\"{ascii_name}\"; filename*=UTF-8''{quote(download_name, safe='')}")
        self.send_header("Cache-Control", "no-cache")
        self.end_headers()
        if self.command == "HEAD":
            return
        with open(path, "rb") as f:
            f.seek(start)
            left = end - start + 1
            try:
                while left > 0:
                    chunk = f.read(min(1 << 20, left))
                    if not chunk:
                        break
                    self.wfile.write(chunk)
                    left -= len(chunk)
            except (BrokenPipeError, ConnectionResetError):
                pass

    def do_HEAD(self):
        self.do_GET()

    def do_GET(self):
        u = urlparse(self.path)
        p = u.path
        if p in ("/", "/index.html"):
            return self.send_file(os.path.join(STATIC, "index.html"))
        if p in ("/player", "/player.html"):
            return self.send_file(os.path.join(STATIC, "player.html"))
        if p.startswith("/static/"):
            name = os.path.basename(p)
            return self.send_file(os.path.join(STATIC, name))
        if p == "/api/jobs":
            with LOCK:
                js = sorted(JOBS.values(), key=lambda j: -j.get("created", 0))
            return self.send_json([{k: j.get(k) for k in ("id", "name", "state", "probe", "results", "created")} for j in js])
        m = re.match(r"^/api/job/([0-9a-f]{12})$", p)
        if m:
            j = JOBS.get(m.group(1))
            return self.send_json(j) if j else self.send_json({"error": "no such job"}, 404)
        m = re.match(r"^/api/events/([0-9a-f]{12})$", p)
        if m:
            return self.events(m.group(1))
        m = re.match(r"^/files/([0-9a-f]{12})/out\.lgf$", p)
        if m and m.group(1) in JOBS:
            j = JOBS[m.group(1)]
            dl = os.path.splitext(unquote(j.get("name") or "video"))[0] + ".lgf" if "dl" in parse_qs(u.query) else None
            return self.send_file(os.path.join(jdir(m.group(1)), "out.lgf"), dl)
        self.send_json({"error": "not found"}, 404)

    def events(self, jid):  # server-sent events: the job's state each time it changes
        if jid not in JOBS:
            return self.send_json({"error": "no such job"}, 404)
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Cache-Control", "no-cache")
        self.end_headers()
        last = None
        try:
            while True:
                with LOCK:
                    j = dict(JOBS[jid])
                s = json.dumps(j)
                if s != last:
                    self.wfile.write(f"data: {s}\n\n".encode()); self.wfile.flush(); last = s
                if j.get("state") in ("done", "error"):
                    break
                time.sleep(0.25)
        except (BrokenPipeError, ConnectionResetError):
            pass

    def do_POST(self):
        p = urlparse(self.path).path
        if p == "/api/upload":
            n = int(self.headers.get("Content-Length") or 0)
            if n <= 0 or n > A.max_upload_gb * (1 << 30):
                return self.send_json({"error": "empty or too large upload"}, 413)
            # the page sends the name URI-encoded; stored the same way (one canonical encoding, any length cut
            # before encoding, so the page can always decode it)
            raw = os.path.basename(unquote(self.headers.get("X-Filename") or "").replace("\\", "/"))[:120] or "video"
            name = quote(raw, safe=" ()[]-_.,'!~")
            ext = os.path.splitext(raw)[1].lower()
            if not re.match(r"^\.[a-z0-9]{1,8}$", ext):
                ext = ".bin"
            jid = uuid.uuid4().hex[:12]
            os.makedirs(jdir(jid))
            src = os.path.join(jdir(jid), "source" + ext)
            with open(src, "wb") as f:
                left = n
                while left > 0:
                    chunk = self.rfile.read(min(1 << 20, left))
                    if not chunk:
                        break
                    f.write(chunk); left -= len(chunk)
            if left:
                shutil.rmtree(jdir(jid), ignore_errors=True)
                return self.send_json({"error": "upload cut short"}, 400)
            pr = probe(src)
            if not pr:
                shutil.rmtree(jdir(jid), ignore_errors=True)
                return self.send_json({"error": "ffmpeg cannot read this file as video"}, 415)
            job = dict(id=jid, name=name, source=src, probe=pr, state="ready", created=time.time(), results={})
            with LOCK:
                JOBS[jid] = job; save(job)
            return self.send_json(job)
        m = re.match(r"^/api/encode/([0-9a-f]{12})$", p)
        if m and m.group(1) in JOBS:
            n = int(self.headers.get("Content-Length") or 0)
            try:
                opts = json.loads(self.rfile.read(n) or b"{}") if 0 < n < 65536 else {}
            except ValueError:
                opts = {}
            j = JOBS[m.group(1)]
            if j.get("state") in ("encoding", "verifying", "comparing"):
                return self.send_json({"error": "already running"}, 409)
            j["state"] = "queued"
            threading.Thread(target=run_job, args=(m.group(1), opts), daemon=True).start()
            return self.send_json({"ok": True})
        m = re.match(r"^/api/delete/([0-9a-f]{12})$", p)
        if m and m.group(1) in JOBS:
            with LOCK:
                JOBS.pop(m.group(1))
            shutil.rmtree(jdir(m.group(1)), ignore_errors=True)
            return self.send_json({"ok": True})
        self.send_json({"error": "not found"}, 404)


def find_or_build_lgf():
    if A.lgf:
        if not os.path.exists(A.lgf):
            raise SystemExit(f"lgf CLI not found at {A.lgf}")
        return A.lgf
    for c in LGF_PATHS:
        if os.path.exists(os.path.join(ROOT, c)):
            return os.path.join(ROOT, c)
    if not shutil.which("cmake"):
        raise SystemExit("lgf CLI not built and cmake not found: install CMake and a C compiler, then rerun "
                         "(or build it yourself: cmake -S . -B build && cmake --build build --config Release)")
    print("lgf CLI not built yet: building it with CMake (once)...", flush=True)
    b = os.path.join(ROOT, "build")
    for cmd in (["cmake", "-S", ROOT, "-B", b, "-DCMAKE_BUILD_TYPE=Release"],
                ["cmake", "--build", b, "--config", "Release", "--target", "lgf"]):
        if subprocess.run(cmd).returncode != 0:
            raise SystemExit("build failed: " + " ".join(cmd))
    for c in LGF_PATHS:
        if os.path.exists(os.path.join(ROOT, c)):
            return os.path.join(ROOT, c)
    raise SystemExit("build finished but no lgf executable was found under build/")


if __name__ == "__main__":
    if sys.version_info < (3, 8):
        raise SystemExit("Python 3.8 or newer is needed")
    if not shutil.which("ffmpeg") or not shutil.which("ffprobe"):
        raise SystemExit("ffmpeg and ffprobe must be on PATH (https://ffmpeg.org/download.html)")
    A.lgf = find_or_build_lgf()
    load_jobs()
    try:
        srv = ThreadingHTTPServer((A.host, A.port), H)
    except OSError as e:
        raise SystemExit(f"cannot listen on {A.host}:{A.port} ({e.strerror}); another copy may be running: try --port")
    url = f"http://{A.host if A.host not in ('0.0.0.0', '::') else '127.0.0.1'}:{A.port}/"
    print(f"LOGOS app on {url}  (player: {url}player)  Ctrl+C stops it", flush=True)
    if A.open:
        threading.Timer(0.5, webbrowser.open, args=(url,)).start()
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        print("stopped")
