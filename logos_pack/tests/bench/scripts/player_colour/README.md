# Player colour check (spec §71)

- `cap.js BASE MODE FILE.lgf:F1,F2 ...`: opens the player (served by `web/server.py`) in headless Chromium, plays each
  file, seeks to the frames and writes the canvas pixels to `cap_<file>_<frame>_<mode>.rgb`. MODE: "" (WebGL) or
  `draw=2d` (2D-canvas fallback). Run from a directory holding the `.lgf` files.
- `ref.py`: the player's YUV → RGB rules in NumPy (matrix, range, siting, defaults; bilinear or nearest chroma).
- `cmp.py`: captures against `ref.py` and against ffmpeg's swscale. `ff3.py`: captures against zimg (`zscale`).
  Both need the raw native planes next to each file (`lgf decode X.lgf X.yuv`; names in `cmp.py`).

Results: `results/player_colour.txt`.
