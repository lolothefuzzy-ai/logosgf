/* lgf: encode any video to .lgf (lossless RGB24, via ffmpeg), decode, inspect, verify.
 *   lgf encode IN OUT.lgf [--size WxH] [--fps N[/D]] [--frames N] [--key auto|0|N] [--threads N] [--fast N]
 *                         [--hist N] [--progress] [--json]
 *       IN: a raw rgb24 file (.rgb, needs --size and --fps) or anything ffmpeg reads; OUT "-" = stdout.
 *       --key auto (default): keyframe once the bytes since the last one reach 10x its size, at least 1 s and at
 *       most 10 s apart; 0 = first frame only; N = every N frames.
 *   lgf decode IN.lgf OUT [--frames N] [--threads N]   OUT: .rgb raw, "-" raw to stdout, anything else through ffmpeg (.mkv = FFV1,
 *       .png pattern, .mp4 ...)
 *   lgf info IN.lgf [--json]
 *   lgf verify IN.lgf SOURCE [--threads N] [--json]   decode and compare frame by frame with the source (as ffmpeg
 *       decodes it); also reports the decode speed (decode calls only, source reading excluded)
 * Decoding uses slice threads (--threads, default 4; output identical with any count).
 * Progress lines (stderr, --progress): "progress frame=F bytes=B key=K"; --json: one JSON object on stdout at the end.
 */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "lgf.h"
#include "logos_pack.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifndef _WIN32
#include <sys/wait.h>
#include <unistd.h>
#endif

static double now(void) { struct timespec t; timespec_get(&t, TIME_UTC); return t.tv_sec + t.tv_nsec * 1e-9; }
static void die(const char *m) { fprintf(stderr, "lgf: %s\n", m); exit(1); }

/* ---- child processes (ffmpeg / ffprobe) without a shell: paths are passed as argv, never interpreted ---- */
typedef struct { FILE *f; long pid; } child;
#ifndef _WIN32
static child spawn(char *const argv[], int child_writes) { /* child_writes: we read its stdout; else we write its stdin */
    int p[2]; child c = {NULL, -1};
    if (pipe(p)) return c;
    pid_t pid = fork();
    if (pid < 0) { close(p[0]); close(p[1]); return c; }
    if (!pid) {
        if (child_writes) { dup2(p[1], 1); } else { dup2(p[0], 0); }
        close(p[0]); close(p[1]);
        execvp(argv[0], argv);
        _exit(127);
    }
    if (child_writes) { close(p[1]); c.f = fdopen(p[0], "rb"); } else { close(p[0]); c.f = fdopen(p[1], "wb"); }
    c.pid = pid;
    return c;
}
static int reap(child *c) { int st = 0; if (c->f) fclose(c->f); c->f = NULL; if (c->pid > 0) waitpid((pid_t)c->pid, &st, 0); return WIFEXITED(st) ? WEXITSTATUS(st) : 1; }
#else
static child spawn(char *const argv[], int child_writes) { /* Windows: quoted command line through _popen */
    char cmd[8192] = ""; child c = {NULL, -1};
    for (int i = 0; argv[i]; i++) { strncat(cmd, "\"", sizeof cmd - strlen(cmd) - 1); strncat(cmd, argv[i], sizeof cmd - strlen(cmd) - 1); strncat(cmd, "\" ", sizeof cmd - strlen(cmd) - 1); }
    c.f = _popen(cmd, child_writes ? "rb" : "wb");
    return c;
}
static int reap(child *c) { int r = c->f ? _pclose(c->f) : 1; c->f = NULL; return r; }
#endif

static int ends_with(const char *s, const char *e) { size_t a = strlen(s), b = strlen(e); return a >= b && !strcmp(s + a - b, e); }

typedef struct { int w, h; unsigned fn, fd; long frames; } vinfo;
static int probe(const char *in, vinfo *v) { /* ffprobe: size, frame rate, frame count (if the container knows it) */
    char *argv[] = {"ffprobe", "-v", "error", "-select_streams", "v:0", "-show_entries", "stream=width,height,r_frame_rate,nb_frames",
                    "-of", "default=noprint_wrappers=1", (char *)in, NULL};
    child c = spawn(argv, 1);
    if (!c.f) return 0;
    char line[256]; v->frames = 0;
    while (fgets(line, sizeof line, c.f)) {
        if (!strncmp(line, "width=", 6)) v->w = atoi(line + 6);
        else if (!strncmp(line, "height=", 7)) v->h = atoi(line + 7);
        else if (!strncmp(line, "r_frame_rate=", 13)) { unsigned a = 0, b = 1; if (sscanf(line + 13, "%u/%u", &a, &b) >= 1 && a && b) { v->fn = a; v->fd = b; } }
        else if (!strncmp(line, "nb_frames=", 10)) v->frames = atol(line + 10);
    }
    return reap(&c) == 0 && v->w > 0 && v->h > 0;
}
static child ffmpeg_rgb_reader(const char *in, long frames) { /* any input -> rgb24 frames on a pipe, every source frame once */
    char nf[32]; snprintf(nf, sizeof nf, "%ld", frames);
    char *argv[24]; int k = 0;
    argv[k++] = "ffmpeg"; argv[k++] = "-v"; argv[k++] = "error"; argv[k++] = "-nostdin"; argv[k++] = "-noautorotate";
    argv[k++] = "-i"; argv[k++] = (char *)in;
    if (frames > 0) { argv[k++] = "-frames:v"; argv[k++] = nf; }
    argv[k++] = "-map"; argv[k++] = "0:v:0"; argv[k++] = "-fps_mode"; argv[k++] = "passthrough";
    argv[k++] = "-f"; argv[k++] = "rawvideo"; argv[k++] = "-pix_fmt"; argv[k++] = "rgb24"; argv[k++] = "-"; argv[k] = NULL;
    return spawn(argv, 1);
}
static int parse_size(const char *s, int *w, int *h) { return sscanf(s, "%dx%d", w, h) == 2 && *w > 0 && *h > 0; }

static const char *opt(int argc, char **argv, const char *name) {
    for (int i = 0; i < argc; i++) if (!strcmp(argv[i], name)) return i + 1 < argc ? argv[i + 1] : "";
    return NULL;
}
static int flag(int argc, char **argv, const char *name) { for (int i = 0; i < argc; i++) if (!strcmp(argv[i], name)) return 1; return 0; }

static lp_ctx *dec_create(const lgf_header *h, int argc, char **argv) { /* decoder with slice threads */
    lp_config cfg; memset(&cfg, 0, sizeof cfg);
    const char *t = opt(argc, argv, "--threads");
    cfg.threads = t ? atoi(t) : 4;
    if (cfg.threads < 1) cfg.threads = 1;
    if (cfg.threads > 16) cfg.threads = 16;
    return lp_create_cfg((int)h->width, (int)h->height, &cfg);
}

static int cmd_encode(int argc, char **argv) {
    if (argc < 2) die("usage: lgf encode IN OUT.lgf [options]");
    const char *in = argv[0], *out = argv[1];
    vinfo v = {0, 0, 30, 1, 0};
    const char *sz = opt(argc, argv, "--size"), *fps = opt(argc, argv, "--fps"), *nf = opt(argc, argv, "--frames"), *ks = opt(argc, argv, "--key");
    const int raw = ends_with(in, ".rgb");
    if (raw) { if (!sz || !parse_size(sz, &v.w, &v.h)) die("raw .rgb input needs --size WxH"); }
    else if (!probe(in, &v)) die("ffprobe could not read the input (is ffmpeg installed?)");
    if (sz && !raw && !parse_size(sz, &v.w, &v.h)) die("bad --size");
    if (fps) { unsigned a = 0, b = 1; if (sscanf(fps, "%u/%u", &a, &b) < 1 || !a || !b) die("bad --fps"); v.fn = a; v.fd = b; }
    const long limit = nf ? atol(nf) : 0;
    const int auto_key = !ks || !strcmp(ks, "auto"), every = auto_key ? 0 : atoi(ks);
    const double rate = (double)v.fn / v.fd;
    const int kmin = rate >= 1 ? (int)(rate + 0.5) : 1, kmax = rate >= 1 ? (int)(10 * rate + 0.5) : 10;

    lp_config cfg; memset(&cfg, 0, sizeof cfg);
    cfg.search_range = 8; cfg.global_range = 64; cfg.hist = 17; cfg.threads = 4;
    if (opt(argc, argv, "--threads")) cfg.threads = atoi(opt(argc, argv, "--threads"));
    if (opt(argc, argv, "--fast")) cfg.fast = atoi(opt(argc, argv, "--fast"));
    if (opt(argc, argv, "--hist")) cfg.hist = atoi(opt(argc, argv, "--hist"));
    lp_ctx *c = lp_create_cfg(v.w, v.h, &cfg);
    if (!c) die("encoder create failed (size or memory)");

    child src = {NULL, -1};
    FILE *fi = raw ? fopen(in, "rb") : (src = ffmpeg_rgb_reader(in, limit)).f;
    if (!fi) die("cannot open input");
    FILE *fo = strcmp(out, "-") ? fopen(out, "wb") : stdout;
    if (!fo) die("cannot open output");
    lgf_writer *wr = lgf_open_write(fo, (uint32_t)v.w, (uint32_t)v.h, v.fn, v.fd);
    if (!wr) die("cannot write output");

    const size_t fb = (size_t)v.w * v.h * 3, cap = lp_max_frame_bytes(v.w, v.h);
    uint8_t *rgb = malloc(fb), *enc = malloc(cap);
    if (!rgb || !enc) die("out of memory");
    const int prog = flag(argc, argv, "--progress");
    long n = 0, keys = 0; uint64_t since = 0, keysz = 0, raw_bytes = 0; int since_n = 0;
    const double t0 = now(); double tenc = 0, tlast = 0;
    while ((limit <= 0 || n < limit) && fread(rgb, 1, fb, fi) == fb) {
        if (n) {
            int k = 0;
            if (auto_key) k = since_n >= kmax || (since_n >= kmin && since >= 10 * keysz);
            else if (every > 0) k = since_n >= every;
            if (k) lp_reset(c);
        }
        const double ta = now();
        const size_t L = lp_encode(c, rgb, enc, NULL);
        tenc += now() - ta;
        lp_frameinfo info;
        if (!L || !lp_frame_info(enc, L, &info)) die("encode failed");
        if (info.key) { keys++; keysz = L; since = 0; since_n = 0; }
        else { since += L; }
        since_n++;
        if (!lgf_write_frame(wr, enc, L, info.key)) die("write failed");
        raw_bytes += fb; n++;
        if (prog && (now() - tlast > 0.2 || info.key)) { fprintf(stderr, "progress frame=%ld bytes=%llu key=%d\n", n, (unsigned long long)lgf_written(wr), info.key); tlast = now(); }
    }
    const uint64_t ctr = lgf_written(wr);
    if (!lgf_close_write(wr)) die("finishing the file failed");
    if (fo != stdout) fclose(fo);
    if (raw) fclose(fi); else if (reap(&src) != 0 && n == 0) die("ffmpeg failed to decode the input");
    lp_destroy(c); free(rgb); free(enc);
    if (!n) die("no frames");
    const double tall = now() - t0;
    if (flag(argc, argv, "--json"))
        printf("{\"frames\":%ld,\"width\":%d,\"height\":%d,\"fps\":\"%u/%u\",\"keyframes\":%ld,\"raw_bytes\":%llu,\"lgf_bytes\":%llu,"
               "\"ratio\":%.4f,\"encode_s\":%.3f,\"wall_s\":%.3f,\"encode_fps\":%.2f}\n",
               n, v.w, v.h, v.fn, v.fd, keys, (unsigned long long)raw_bytes, (unsigned long long)ctr, (double)raw_bytes / ctr, tenc, tall, n / tenc);
    else
        fprintf(stderr, "%ld frames %dx%d, %ld keyframes: %llu -> %llu bytes (ratio %.2f), encode %.2f s (%.1f fps)\n",
                n, v.w, v.h, keys, (unsigned long long)raw_bytes, (unsigned long long)ctr, (double)raw_bytes / ctr, tenc, n / tenc);
    return 0;
}

static int cmd_decode(int argc, char **argv) {
    if (argc < 2) die("usage: lgf decode IN.lgf OUT [--frames N] [--threads N]");
    FILE *fi = fopen(argv[0], "rb");
    if (!fi) die("cannot open input");
    lgf_header h; lgf_reader *rd = lgf_open_read(fi, &h);
    if (!rd) die("not an .lgf file (bad header)");
    const char *out = argv[1], *nf = opt(argc, argv, "--frames");
    const long limit = nf ? atol(nf) : 0;
    child sink = {NULL, -1}; FILE *fo;
    if (!strcmp(out, "-")) fo = stdout;
    else if (ends_with(out, ".rgb")) fo = fopen(out, "wb");
    else {
        char sz[32], rate[32]; snprintf(sz, sizeof sz, "%ux%u", h.width, h.height); snprintf(rate, sizeof rate, "%u/%u", h.fps_num, h.fps_den);
        char *a[24]; int k = 0;
        a[k++] = "ffmpeg"; a[k++] = "-v"; a[k++] = "error"; a[k++] = "-y"; a[k++] = "-f"; a[k++] = "rawvideo"; a[k++] = "-pix_fmt"; a[k++] = "rgb24";
        a[k++] = "-s"; a[k++] = sz; a[k++] = "-r"; a[k++] = rate; a[k++] = "-i"; a[k++] = "-";
        if (ends_with(out, ".mkv")) { a[k++] = "-c:v"; a[k++] = "ffv1"; a[k++] = "-level"; a[k++] = "3"; }
        a[k++] = (char *)out; a[k] = NULL;
        fo = (sink = spawn(a, 0)).f;
    }
    if (!fo) die("cannot open output");
    lp_ctx *c = dec_create(&h, argc, argv);
    const size_t fb = (size_t)h.width * h.height * 3;
    uint8_t *rgb = malloc(fb), *fr; size_t len; int key, r = 0, rc = 0; long n = 0;
    if (!c || !rgb) die("decoder create failed");
    const double t0 = now();
    while ((limit <= 0 || n < limit) && (r = lgf_next(rd, &fr, &len, &key)) == 1) {
        if (lp_decode(c, fr, len, rgb) != len) { fprintf(stderr, "lgf: frame %ld is damaged (decoder error %d)\n", n, lp_error(c)); rc = 2; break; }
        if (fwrite(rgb, 1, fb, fo) != fb) { fprintf(stderr, "lgf: write failed\n"); rc = 1; break; }
        n++;
    }
    if (!rc && r < 0) { fprintf(stderr, "lgf: file damaged or cut after frame %ld\n", n); rc = 2; }
    const double t = now() - t0;
    if (sink.f) { if (reap(&sink) && !rc) { fprintf(stderr, "lgf: ffmpeg failed to write the output\n"); rc = 1; } } else if (fo != stdout) fclose(fo);
    if (!rc) fprintf(stderr, "%ld frames decoded in %.2f s (%.1f fps)\n", n, t, n / (t > 0 ? t : 1));
    lgf_close_read(rd); fclose(fi); lp_destroy(c); free(rgb);
    return rc;
}

static int cmd_info(int argc, char **argv) {
    if (argc < 1) die("usage: lgf info IN.lgf [--json]");
    FILE *fi = fopen(argv[0], "rb");
    if (!fi) die("cannot open input");
    lgf_header h; lgf_reader *rd = lgf_open_read(fi, &h);
    if (!rd) die("not an .lgf file (bad header)");
    const lgf_key *keys = NULL; uint32_t nk = 0; const int idx = lgf_load_index(rd, &keys, &nk);
    uint8_t *fr; size_t len; int key, r; long n = 0, nkey = 0; uint64_t bytes = 0, kbytes = 0; size_t maxf = 0;
    while ((r = lgf_next(rd, &fr, &len, &key)) == 1) { n++; bytes += len; if (key) { nkey++; kbytes += len; } if (len > maxf) maxf = len; }
    const uint64_t raw = (uint64_t)h.width * h.height * 3 * (uint64_t)n;
    if (flag(argc, argv, "--json"))
        printf("{\"width\":%u,\"height\":%u,\"fps\":\"%u/%u\",\"frames\":%ld,\"header_frames\":%u,\"keyframes\":%ld,\"index\":%s,\"index_keys\":%u,"
               "\"frame_bytes\":%llu,\"key_bytes\":%llu,\"largest_frame\":%zu,\"raw_bytes\":%llu,\"ratio\":%.4f,\"intact\":%s}\n",
               h.width, h.height, h.fps_num, h.fps_den, n, h.frames, nkey, idx ? "true" : "false", nk, (unsigned long long)bytes,
               (unsigned long long)kbytes, maxf, (unsigned long long)raw, bytes ? (double)raw / bytes : 0, r == 0 ? "true" : "false");
    else {
        printf("%ux%u at %u/%u fps, %ld frames (%ld keyframes, %s), %llu bytes of frames, ratio %.2f vs raw RGB24%s\n",
               h.width, h.height, h.fps_num, h.fps_den, n, nkey, idx ? "indexed" : "no index", (unsigned long long)bytes,
               bytes ? (double)raw / bytes : 0, r == 0 ? "" : " -- DAMAGED after the last frame counted");
    }
    lgf_close_read(rd); fclose(fi);
    return r == 0 ? 0 : 2;
}

static int cmd_verify(int argc, char **argv) {
    if (argc < 2) die("usage: lgf verify IN.lgf SOURCE [--threads N] [--json]");
    FILE *fi = fopen(argv[0], "rb");
    if (!fi) die("cannot open input");
    lgf_header h; lgf_reader *rd = lgf_open_read(fi, &h);
    if (!rd) die("not an .lgf file (bad header)");
    const char *src = argv[1]; const int raw = ends_with(src, ".rgb");
    child sc = {NULL, -1};
    FILE *fs = raw ? fopen(src, "rb") : (sc = ffmpeg_rgb_reader(src, 0)).f;
    if (!fs) die("cannot open source");
    lp_ctx *c = dec_create(&h, argc, argv);
    const size_t fb = (size_t)h.width * h.height * 3;
    uint8_t *a = malloc(fb), *b = malloc(fb), *fr; size_t len; int key, r = 0; long n = 0, bad = -1; double td = 0;
    if (!c || !a || !b) die("decoder create failed");
    while ((r = lgf_next(rd, &fr, &len, &key)) == 1) {
        const double t0 = now(); const size_t got = lp_decode(c, fr, len, a); td += now() - t0;
        if (got != len) { bad = n; break; }
        if (fread(b, 1, fb, fs) != fb || memcmp(a, b, fb)) { bad = n; break; }
        n++;
    }
    if (raw) fclose(fs); else { fclose(sc.f); sc.f = NULL; reap(&sc); }
    const int ok = bad < 0 && r == 0 && n > 0;
    const double fps = n && td > 0 ? n / td : 0;
    if (flag(argc, argv, "--json"))
        printf("{\"ok\":%s,\"frames\":%ld,\"bad_frame\":%ld,\"decode_s\":%.4f,\"decode_fps\":%.2f}\n", ok ? "true" : "false", n, ok ? -1 : (bad >= 0 ? bad : n), td, fps);
    else if (ok) printf("OK: %ld frames identical to the source (decode %.1f fps)\n", n, fps);
    else printf("MISMATCH at frame %ld\n", bad >= 0 ? bad : n);
    lgf_close_read(rd); fclose(fi); lp_destroy(c); free(a); free(b);
    return ok ? 0 : 2;
}

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: lgf encode|decode|info|verify ...\n"); return 1; }
    if (!strcmp(argv[1], "encode")) return cmd_encode(argc - 2, argv + 2);
    if (!strcmp(argv[1], "decode")) return cmd_decode(argc - 2, argv + 2);
    if (!strcmp(argv[1], "info")) return cmd_info(argc - 2, argv + 2);
    if (!strcmp(argv[1], "verify")) return cmd_verify(argc - 2, argv + 2);
    fprintf(stderr, "lgf: unknown command %s\n", argv[1]);
    return 1;
}
