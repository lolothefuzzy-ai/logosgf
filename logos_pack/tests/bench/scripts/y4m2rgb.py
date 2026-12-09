"""y4m2rgb.py IN.y4m|- OUT.rgb FRAMES : y4m (4:4:4 8/10-bit, or gbrp) -> interleaved 24-bit triplets, no colour conversion.
Same convention as the earlier test sets (spec section 22): YUV planes are interleaved as U,Y,V (Y in the G slot, so the
codec's cross-channel prediction sees luma as its base channel); gbrp planes as R,G,B. 10-bit samples are truncated
to their top 8 bits (v >> 2): deterministic, no dither, the source noise keeps its structure.
Why not convert to RGB: a matrix + rounding step adds noise that is not in the source (the clip would stop being
pristine). Reads a stream, so a byte range can be piped straight from curl (no 10-bit file on disk)."""
import sys
import numpy as np

src = sys.stdin.buffer if sys.argv[1] == "-" else open(sys.argv[1], "rb")
out, want = open(sys.argv[2], "wb"), int(sys.argv[3])
hdr = src.readline().decode().split()
assert hdr[0] == "YUV4MPEG2", hdr
p = {t[0]: t[1:] for t in hdr[1:]}
W, H, C = int(p["W"]), int(p["H"]), p.get("C", "420jpeg")
deep = "p10" in C or "p12" in C
assert C.startswith("444") or "gbr" in C.lower() or p.get("XYSCSS", "").startswith("444"), "needs 4:4:4: " + C
n = W * H
pb = n * (2 if deep else 1)
done = 0
while done < want:
    line = src.readline()
    if not line:
        break
    assert line.startswith(b"FRAME"), line[:16]
    buf = src.read(3 * pb)
    if len(buf) < 3 * pb:
        break
    a = np.frombuffer(buf, dtype="<u2" if deep else np.uint8).reshape(3, n)
    if deep:
        a = (a >> 2).astype(np.uint8)
    gbr = "gbr" in C.lower() or "gbr" in p.get("XYSCSS", "").lower()
    # planes: YUV -> (U, Y, V); gbrp stores G, B, R -> (R, G, B)
    order = (2, 0, 1) if gbr else (1, 0, 2)
    out.write(np.stack([a[order[0]], a[order[1]], a[order[2]]], axis=1).tobytes())
    done += 1
print(f"{sys.argv[2]}: {W}x{H} {C} {done} frames", file=sys.stderr)
