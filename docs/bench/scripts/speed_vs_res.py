"""speed_vs_res.py BIN OUT.csv CLIP... : one job at a time (no lane contention), threads 1 and 4, default config.
Why: tune_matrix runs parallel lanes, so its times are contended; the resolution curve needs clean numbers.
Each CLIP is path (name_WxH.rgb). Frames capped by FRAMES env (default 10). Row: clip,W,H,threads,frames,bytes,
enc_fps,dec_fps,enc_rss_mb,dec_rss_mb,dec_mib,key_hist,key_panel,status. Best of REPS (default 2) runs."""
import csv, os, re, subprocess, sys
b, out, clips = sys.argv[1], sys.argv[2], sys.argv[3:]
N, R = int(os.environ.get("FRAMES", 10)), int(os.environ.get("REPS", 2))
rows = []
for p in clips:
    W, H = map(int, re.search(r"_(\d+)x(\d+)\.rgb$", p).groups())
    n = min(N, os.path.getsize(p) // (W * H * 3))
    for t in (1, 4):
        best = None
        for _ in range(R):
            f = subprocess.run([b, p, str(W), str(H), str(n), "17", "0", str(t), "0"], capture_output=True, text=True,
                               stdin=subprocess.DEVNULL).stdout.split()
            if not best or float(f[2]) + float(f[3]) < float(best[2]) + float(best[3]):
                best = f
        f = best
        r = dict(clip=os.path.basename(p)[:-4], W=W, H=H, threads=t, frames=n, bytes=f[0],
                 enc_fps=f"{n / float(f[2]):.3f}", dec_fps=f"{n / float(f[3]):.3f}", enc_rss_mb=f[5], dec_rss_mb=f[6],
                 dec_mib=f[7], key_hist=f[8], key_panel=f[9], status=f[4])
        print(r, flush=True); rows.append(r)
with open(out, "w", newline="") as fh:
    w = csv.DictWriter(fh, fieldnames=list(rows[0])); w.writeheader(); w.writerows(rows)
