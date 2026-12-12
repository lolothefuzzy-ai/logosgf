# Canvas captures vs the NumPy reference (same matrix/range/siting rules) and vs ffmpeg/swscale (independent).
import numpy as np, glob, subprocess, sys
sys.path.insert(0, '.'); from ref import hdr, to_rgb, params, planes
RAW = {'d.lgf': 'd.yuv', 'mj.lgf': 'mj.yuv', 'hdr.lgf': 'hdr.yuv'}
MAT = {(.2126, .0722): 'bt709', (.299, .114): 'bt601', (.2627, .0593): 'bt2020'}
def pixfmt(H):
    return {0: 'rgb24', 1: 'yuv444p', 3: 'gray'}.get(H['layout']) or \
        {(1, 1): 'yuv420p', (1, 0): 'yuv422p', (0, 1): 'yuv440p', (2, 0): 'yuv411p'}[(H['csx'], H['csy'])]
rows = []
for mode in ('gl', 'draw=2d'):
    for cap in sorted(glob.glob(f'cap_*_{mode}.rgb')):
        f, fr = cap[4:-len(f'_{mode}.rgb')].rsplit('_', 1); fr = int(fr)
        H = hdr(f); raw = open(RAW.get(f, f.replace('.lgf', '.raw')), 'rb').read()
        c = np.frombuffer(open(cap, 'rb').read(), np.uint8).reshape(H['h'], H['w'], 3).astype(int)
        d = np.abs(c - to_rgb(H, raw, fr, nearest=(mode != 'gl')).astype(int))
        ff = '-'
        if H['layout'] not in (0, 1, 3) or True:
            Y, U, V = planes(H, raw, fr)
            fb = sum(p.size for p in (Y, U, V) if p is not None)
            P = params(H)
            if H['layout'] != 0:
                vf = (f"scale=in_color_matrix={MAT[(P['kr'], P['kb'])]}:in_range={'pc' if P['full'] else 'tv'}:out_range=pc"
                      f":flags=bilinear+accurate_rnd+full_chroma_int+full_chroma_inp")
                o = subprocess.run(['ffmpeg', '-v', 'error', '-f', 'rawvideo', '-pix_fmt', pixfmt(H), '-s', f"{H['w']}x{H['h']}", '-i', '-',
                                    '-vf', vf, '-f', 'rawvideo', '-pix_fmt', 'rgb24', '-'], input=raw[fr * fb:(fr + 1) * fb], capture_output=True).stdout
                if len(o) == c.size:
                    e = np.abs(c - np.frombuffer(o, np.uint8).reshape(c.shape).astype(int)); ff = f'max {e.max():3d}  mean {e.mean():.3f}  ≤2: {100*(e<=2).mean():6.2f}%'
        print(f'{mode:8s} {f:16s} fr {fr:2d} | ref: max {d.max():2d}  exact {100*(d==0).mean():6.2f}%  ≤1 {100*(d<=1).mean():6.2f}% | ffmpeg: {ff}')
