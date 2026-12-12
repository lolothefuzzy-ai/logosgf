# Independent oracle: zimg (zscale), bilinear chroma, explicit matrix / range / chroma location; float RGB out, rounded.
import numpy as np, subprocess, sys
sys.path.insert(0, '.'); from ref import hdr, to_rgb, params, planes
CASES = [('d.lgf', 'd.yuv', 'yuv420p', [0, 17], 'left'), ('mj.lgf', 'mj.yuv', 'yuv420p', [0, 7], 'center'), ('hdr.lgf', 'hdr.yuv', 'yuv420p', [3], 'left'),
         ('t_yuv422p.lgf', 't_yuv422p.raw', 'yuv422p', [0, 9], 'left'), ('t_yuv440p.lgf', 't_yuv440p.raw', 'yuv440p', [5], 'left'),
         ('t_yuv411p.lgf', 't_yuv411p.raw', 'yuv411p', [5], 'left'), ('t_yuv444p.lgf', 't_yuv444p.raw', 'yuv444p', [4], 'left')]
for f, raw, pf, frs, cl in CASES:
    H = hdr(f); R = open(raw, 'rb').read(); P = params(H)
    m = {(.2126, .0722): '709', (.299, .114): '470bg', (.2627, .0593): '2020_ncl'}[(P['kr'], P['kb'])]
    for fr in frs:
        Y, U, V = planes(H, R, fr); fb = Y.size + U.size + V.size
        vf = (f"zscale=filter=bilinear:matrixin={m}:rangein={'full' if P['full'] else 'limited'}:chromalin={cl}"
              f":transferin=709:transfer=709:primariesin=709:primaries=709:range=full,format=gbrpf32le")
        o = subprocess.run(['ffmpeg', '-v', 'error', '-f', 'rawvideo', '-pix_fmt', pf, '-s', f"{H['w']}x{H['h']}", '-i', '-', '-vf', vf,
                            '-f', 'rawvideo', '-'], input=R[fr*fb:(fr+1)*fb], capture_output=True)
        if o.returncode: print(o.stderr.decode()[:400]); continue
        g, b, r = np.frombuffer(o.stdout, np.float32).reshape(3, H['h'], H['w'])
        z = np.clip(np.floor(np.clip(np.stack([r, g, b], -1), 0, 1) * 255 + .5), 0, 255).astype(int)
        cap = np.frombuffer(open(f'cap_{f}_{fr}_gl.rgb', 'rb').read(), np.uint8).reshape(H['h'], H['w'], 3).astype(int) if True else None
        e_ref = np.abs(to_rgb(H, R, fr).astype(int) - z); e_cap = np.abs(cap - z)
        print(f'{f:15s} fr {fr:2d} siting {cl:6s} | ref vs zimg: max {e_ref.max():2d} ≤1 {100*(e_ref<=1).mean():6.2f}% | player(WebGL) vs zimg: max {e_cap.max():2d} ≤1 {100*(e_cap<=1).mean():6.2f}%  exact {100*(e_cap==0).mean():6.2f}%')
