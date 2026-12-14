/* lgf: encode any video to .lgf (lossless, in the source's own samples where possible), decode, inspect, verify.
 *   lgf encode IN OUT.lgf [--size WxH] [--fps N[/D]] [--frames N] [--key auto|0|N] [--threads N] [--fast N]
 *                         [--hist N] [--layout auto|rgb] [--pix-fmt F] [--depth8] [--progress] [--json]
 *       IN: anything ffmpeg reads, or a raw file (.rgb = rgb24; any other raw file with --pix-fmt; both need --size).
 *       OUT "-" = stdout.
 *       Layout (presort, --layout auto): the source's pixel format decides how it is stored, without conversion:
 *         yuv420p / nv12 / yuv422p / yuv440p / yuv411p (and yuvj*) -> PLANAR; yuv444p -> YUV444; gray -> GRAY;
 *         8-bit RGB formats -> RGB. 10-bit YUV and gray (yuv420p10, p010, yuv422p10, v210, yuv444p10, gray10 ...) ->
 *         the same layouts at 10 bits, lossless (spec §73). Other depths above 8 bits (12-bit, 10-bit RGB): refused
 *         (--depth8 stores the top 8 bits of any of these, marked as truncated). Alpha or other formats: converted to
 *         RGB, marked as converted. --layout rgb: always rgb24.
 *       --key auto (default): keyframe once the bytes since the last one reach 10x its size, at least 1 s and at
 *       most 10 s apart; 0 = first frame only; N = every N frames.
 *   lgf decode IN.lgf OUT [--frames N] [--threads N]   OUT: "-" or .rgb / .yuv / .raw: raw pictures in the file's pixel
 *       format (lgf info prints it); anything else through ffmpeg with the colour tags (.mkv = FFV1 in the same pixel
 *       format, .png pattern, .mp4 ...)
 *   lgf info IN.lgf [--json]
 *   lgf verify IN.lgf SOURCE [--threads N] [--json]   decode and compare frame by frame with the source, as ffmpeg
 *       decodes it in the file's pixel format (native planes: no conversion on either side); also reports the decode
 *       speed (decode calls only, source reading excluded)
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
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
#else
#define WIN32_LEAN_AND_MEAN
#include <fcntl.h>
#include <io.h>
#include <stdint.h>
#include <windows.h>
static double now(void) { LARGE_INTEGER f, c; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&c); return (double)c.QuadPart / (double)f.QuadPart; }
#endif
static void die(const char *m) { fprintf(stderr, "lgf: %s\n", m); exit(1); }

/* ---- child processes (ffmpeg / ffprobe) without a shell: paths are passed as argv, never interpreted ---- */
typedef struct { FILE *f; long pid; void *proc; } child;
#ifndef _WIN32
static child spawn(char *const argv[], int child_writes) { /* child_writes: we read its stdout; else we write its stdin */
    int p[2]; child c = {NULL, -1, NULL};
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
/* Windows: CreateProcess with a pipe and no shell (cmd.exe, which _popen uses, strips quotes and expands %VAR%).
 * Each argument is quoted so that the child's command-line parser (CommandLineToArgvW / the C runtime) gets it back
 * unchanged: backslashes before a quote are doubled, a quote is escaped. */
static int quote_arg(char *cmd, size_t cap, size_t *n, const char *a) {
    if (*n + 2 >= cap) return 0;
    cmd[(*n)++] = '"';
    for (;; a++) {
        size_t bs = 0;
        while (*a == '\\') { bs++; a++; }
        const size_t rep = !*a ? 2 * bs : *a == '"' ? 2 * bs + 1 : bs;   /* before the closing quote / a quote: doubled */
        if (*n + rep + 4 >= cap) return 0;
        for (size_t i = 0; i < rep; i++) cmd[(*n)++] = '\\';
        if (!*a) break;
        cmd[(*n)++] = *a;
    }
    cmd[(*n)++] = '"'; cmd[(*n)++] = ' '; cmd[*n] = 0;
    return 1;
}
static child spawn(char *const argv[], int child_writes) {
    static char cmd[32768];
    child c = {NULL, -1, NULL};
    size_t n = 0;
    for (int i = 0; argv[i]; i++) if (!quote_arg(cmd, sizeof cmd, &n, argv[i])) return c;
    SECURITY_ATTRIBUTES sa = {sizeof sa, NULL, TRUE};
    HANDLE rd, wr;
    if (!CreatePipe(&rd, &wr, &sa, 1 << 20)) return c;
    HANDLE mine = child_writes ? rd : wr, theirs = child_writes ? wr : rd;
    SetHandleInformation(mine, HANDLE_FLAG_INHERIT, 0);   /* the child gets only its own end */
    STARTUPINFOA si; memset(&si, 0, sizeof si); si.cb = sizeof si; si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = child_writes ? GetStdHandle(STD_INPUT_HANDLE) : theirs;
    si.hStdOutput = child_writes ? theirs : GetStdHandle(STD_OUTPUT_HANDLE);
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION pi;
    const BOOL ok = CreateProcessA(NULL, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi);
    CloseHandle(theirs);
    if (!ok) { CloseHandle(mine); return c; }
    CloseHandle(pi.hThread);
    const int fd = _open_osfhandle((intptr_t)mine, (child_writes ? _O_RDONLY : _O_WRONLY) | _O_BINARY);
    if (fd < 0) { CloseHandle(mine); TerminateProcess(pi.hProcess, 1); CloseHandle(pi.hProcess); return c; }
    c.f = _fdopen(fd, child_writes ? "rb" : "wb");
    c.proc = pi.hProcess;
    return c;
}
static int reap(child *c) {
    DWORD code = 1;
    if (c->f) fclose(c->f);
    c->f = NULL;
    if (c->proc) { WaitForSingleObject(c->proc, INFINITE); GetExitCodeProcess(c->proc, &code); CloseHandle(c->proc); c->proc = NULL; }
    return (int)code;
}
#endif

static int ends_with(const char *s, const char *e) { size_t a = strlen(s), b = strlen(e); return a >= b && !strcmp(s + a - b, e); }

/* ---- H.273 colour codes <-> ffmpeg names ---- */
typedef struct { int code; const char *name; } cname;
static const cname MATRIX[] = {{0, "gbr"}, {1, "bt709"}, {4, "fcc"}, {5, "bt470bg"}, {6, "smpte170m"}, {7, "smpte240m"}, {8, "ycgco"},
                               {9, "bt2020nc"}, {10, "bt2020c"}, {11, "smpte2085"}, {12, "chroma-derived-nc"}, {13, "chroma-derived-c"}, {14, "ictcp"}, {-1, NULL}};
static const cname PRIM[] = {{1, "bt709"}, {4, "bt470m"}, {5, "bt470bg"}, {6, "smpte170m"}, {7, "smpte240m"}, {8, "film"}, {9, "bt2020"},
                             {10, "smpte428"}, {11, "smpte431"}, {12, "smpte432"}, {22, "jedec-p22"}, {-1, NULL}};
static const cname TRC[] = {{1, "bt709"}, {4, "gamma22"}, {5, "gamma28"}, {6, "smpte170m"}, {7, "smpte240m"}, {8, "linear"}, {9, "log100"},
                            {10, "log316"}, {11, "iec61966-2-4"}, {12, "bt1361e"}, {13, "iec61966-2-1"}, {14, "bt2020-10"}, {15, "bt2020-12"},
                            {16, "smpte2084"}, {17, "smpte428"}, {18, "arib-std-b67"}, {-1, NULL}};
static const cname CLOC[] = {{1, "left"}, {2, "center"}, {3, "topleft"}, {4, "top"}, {5, "bottomleft"}, {6, "bottom"}, {-1, NULL}};
static int code_of(const cname *t, const char *n, int unk) { for (; t->name; t++) if (!strcmp(t->name, n)) return t->code; return unk; }
static const char *name_of(const cname *t, int c) { for (; t->name; t++) if (t->code == c) return t->name; return NULL; }

typedef struct { int w, h; unsigned fn, fd; long frames; char pix[48], cs[32], cr[16], cp[32], ct[32], cl[16]; } vinfo;
static int probe(const char *in, vinfo *v) { /* ffprobe: size, rate, frame count, pixel format and colour tags */
    char *argv[] = {"ffprobe", "-v", "error", "-select_streams", "v:0", "-show_entries",
                    "stream=width,height,r_frame_rate,nb_frames,pix_fmt,color_space,color_range,color_primaries,color_transfer,chroma_location",
                    "-of", "default=noprint_wrappers=1", (char *)in, NULL};
    child c = spawn(argv, 1);
    if (!c.f) return 0;
    char line[256]; v->frames = 0;
    while (fgets(line, sizeof line, c.f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *eq = strchr(line, '='); if (!eq) continue;
        *eq = 0; const char *k = line, *val = eq + 1;
        if (!strcmp(k, "width")) v->w = atoi(val);
        else if (!strcmp(k, "height")) v->h = atoi(val);
        else if (!strcmp(k, "r_frame_rate")) { unsigned a = 0, b = 1; if (sscanf(val, "%u/%u", &a, &b) >= 1 && a && b) { v->fn = a; v->fd = b; } }
        else if (!strcmp(k, "nb_frames")) v->frames = atol(val);
        else if (!strcmp(k, "pix_fmt")) snprintf(v->pix, sizeof v->pix, "%s", val);
        else if (!strcmp(k, "color_space")) snprintf(v->cs, sizeof v->cs, "%s", val);
        else if (!strcmp(k, "color_range")) snprintf(v->cr, sizeof v->cr, "%s", val);
        else if (!strcmp(k, "color_primaries")) snprintf(v->cp, sizeof v->cp, "%s", val);
        else if (!strcmp(k, "color_transfer")) snprintf(v->ct, sizeof v->ct, "%s", val);
        else if (!strcmp(k, "chroma_location")) snprintf(v->cl, sizeof v->cl, "%s", val);
    }
    return reap(&c) == 0 && v->w > 0 && v->h > 0;
}

/* presort: the stored layout for a source pixel format. Returns the ffmpeg pixel format to request, or NULL (refused) */
typedef struct { const char *src, *req; int layout, csx, csy, full, flags; const char *note; } route;
static const route ROUTES[] = {
    {"yuv420p", "yuv420p", LGF_PLANAR, 1, 1, 0, 0, NULL}, {"yuvj420p", "yuvj420p", LGF_PLANAR, 1, 1, 1, 0, NULL},
    {"nv12", "yuv420p", LGF_PLANAR, 1, 1, 0, 0, NULL}, {"nv21", "yuv420p", LGF_PLANAR, 1, 1, 0, 0, NULL},
    {"yuv422p", "yuv422p", LGF_PLANAR, 1, 0, 0, 0, NULL}, {"yuvj422p", "yuvj422p", LGF_PLANAR, 1, 0, 1, 0, NULL},
    {"nv16", "yuv422p", LGF_PLANAR, 1, 0, 0, 0, NULL}, {"yuyv422", "yuv422p", LGF_PLANAR, 1, 0, 0, 0, NULL},
    {"uyvy422", "yuv422p", LGF_PLANAR, 1, 0, 0, 0, NULL}, {"yvyu422", "yuv422p", LGF_PLANAR, 1, 0, 0, 0, NULL},
    {"yuv440p", "yuv440p", LGF_PLANAR, 0, 1, 0, 0, NULL}, {"yuvj440p", "yuvj440p", LGF_PLANAR, 0, 1, 1, 0, NULL},
    {"yuv411p", "yuv411p", LGF_PLANAR, 2, 0, 0, 0, NULL}, {"uyyvyy411", "yuv411p", LGF_PLANAR, 2, 0, 0, 0, NULL},
    {"yuv444p", "yuv444p", LGF_YUV444, 0, 0, 0, 0, NULL}, {"yuvj444p", "yuvj444p", LGF_YUV444, 0, 0, 1, 0, NULL},
    {"nv24", "yuv444p", LGF_YUV444, 0, 0, 0, 0, NULL}, {"nv42", "yuv444p", LGF_YUV444, 0, 0, 0, 0, NULL},
    {"gray", "gray", LGF_GRAY, 0, 0, 0, 0, NULL},
    {"rgb24", "rgb24", LGF_RGB, 0, 0, 1, 0, NULL}, {"bgr24", "rgb24", LGF_RGB, 0, 0, 1, 0, NULL}, {"gbrp", "rgb24", LGF_RGB, 0, 0, 1, 0, NULL},
    {"rgb0", "rgb24", LGF_RGB, 0, 0, 1, 0, NULL}, {"bgr0", "rgb24", LGF_RGB, 0, 0, 1, 0, NULL}, {"0rgb", "rgb24", LGF_RGB, 0, 0, 1, 0, NULL},
    {"0bgr", "rgb24", LGF_RGB, 0, 0, 1, 0, NULL},
    {"yuva420p", "yuv420p", LGF_PLANAR, 1, 1, 0, LGF_F_CONVERTED, "alpha dropped"},
    {"yuva422p", "yuv422p", LGF_PLANAR, 1, 0, 0, LGF_F_CONVERTED, "alpha dropped"},
    {"yuva444p", "yuv444p", LGF_YUV444, 0, 0, 0, LGF_F_CONVERTED, "alpha dropped"},
    {"rgba", "rgb24", LGF_RGB, 0, 0, 1, LGF_F_CONVERTED, "alpha dropped"}, {"bgra", "rgb24", LGF_RGB, 0, 0, 1, LGF_F_CONVERTED, "alpha dropped"},
    {"argb", "rgb24", LGF_RGB, 0, 0, 1, LGF_F_CONVERTED, "alpha dropped"}, {"abgr", "rgb24", LGF_RGB, 0, 0, 1, LGF_F_CONVERTED, "alpha dropped"},
    {"gbrap", "rgb24", LGF_RGB, 0, 0, 1, LGF_F_CONVERTED, "alpha dropped"},
    {NULL, NULL, 0, 0, 0, 0, 0, NULL}};
static int high_depth(const char *pf) { /* more than 8 bits per sample */
    static const char *pre[] = {"p010", "p012", "p016", "p210", "p212", "p216", "p410", "p412", "p416", "y210", "y212", "y216", "xv30",
                                "xv36", "x2rgb10", "x2bgr10", "v210", "v30x", "ayuv64", "rgb48", "bgr48", "rgba64", "bgra64", "gray9",
                                "gray10", "gray12", "gray14", "gray16", "ya16", NULL};
    for (int i = 0; pre[i]; i++) if (!strncmp(pf, pre[i], strlen(pre[i]))) return 1;
    if (strstr(pf, "f32") || strstr(pf, "f16")) return 1;            /* float samples */
    const size_t n = strlen(pf);                                     /* planar ...p<bits>le/be: yuv420p10le, gbrp12be */
    if (n > 4 && (!strcmp(pf + n - 2, "le") || !strcmp(pf + n - 2, "be"))) {
        const char *d = pf + n - 2; while (d > pf && d[-1] >= '0' && d[-1] <= '9') d--;
        if (d > pf && d < pf + n - 2 && d[-1] == 'p') return atoi(d) > 8;
    }
    return 0;
}
/* 10-bit formats stored natively (spec §73): the 10-bit planar format requested from ffmpeg (exact: p010 / v210 ... only
   repack or shift) and the layout */
static const route ROUTES10[] = {
    {"yuv420p10", "yuv420p10le", LGF_PLANAR, 1, 1, 0, 0, NULL}, {"p010", "yuv420p10le", LGF_PLANAR, 1, 1, 0, 0, NULL},
    {"yuv422p10", "yuv422p10le", LGF_PLANAR, 1, 0, 0, 0, NULL}, {"p210", "yuv422p10le", LGF_PLANAR, 1, 0, 0, 0, NULL},
    {"y210", "yuv422p10le", LGF_PLANAR, 1, 0, 0, 0, NULL}, {"v210", "yuv422p10le", LGF_PLANAR, 1, 0, 0, 0, NULL},
    {"yuv440p10", "yuv440p10le", LGF_PLANAR, 0, 1, 0, 0, NULL},
    {"yuv444p10", "yuv444p10le", LGF_YUV444, 0, 0, 0, 0, NULL}, {"p410", "yuv444p10le", LGF_YUV444, 0, 0, 0, 0, NULL},
    {"xv30", "yuv444p10le", LGF_YUV444, 0, 0, 0, 0, NULL},
    {"gray10", "gray10le", LGF_GRAY, 0, 0, 0, 0, NULL},
    {NULL, NULL, 0, 0, 0, 0, 0, NULL}};
static const route *route10(const char *pf) { /* exact name, or the name + "le" / "be" */
    for (const route *r = ROUTES10; r->src; r++) {
        const size_t n = strlen(r->src);
        if (!strncmp(pf, r->src, n) && (!pf[n] || !strcmp(pf + n, "le") || !strcmp(pf + n, "be"))) return r;
    }
    return NULL;
}
static int is_rgb(const char *pf) { return strstr(pf, "rgb") || strstr(pf, "bgr") || !strncmp(pf, "gbr", 3); }
static const route *find_route(const char *pf) { for (const route *r = ROUTES; r->src; r++) if (!strcmp(r->src, pf)) return r; return NULL; }
/* 8-bit version of a high-depth format (for --depth8) */
static const route *route8(const char *pf) {
    if (!strncmp(pf, "yuv420p", 7) || !strncmp(pf, "p01", 3)) return find_route("yuv420p");
    if (!strncmp(pf, "yuv422p", 7) || !strncmp(pf, "p21", 3) || !strncmp(pf, "y21", 3) || !strncmp(pf, "v210", 4)) return find_route("yuv422p");
    if (!strncmp(pf, "yuv444p", 7) || !strncmp(pf, "p41", 3) || !strncmp(pf, "xv3", 3)) return find_route("yuv444p");
    if (!strncmp(pf, "gray", 4)) return find_route("gray");
    return NULL;   /* others (yuv440p10, RGB at > 8 bits...) go to RGB */
}
/* Truncated sources are read from ffmpeg at 16 bits per sample and the high byte kept: ffmpeg's own conversion to 8 bits
   dithers (about 37% of samples differ from the top 8 bits on 10-bit video), while 9..16 -> 16 bits is exact bit
   replication, so the high byte is exactly the top 8 bits. Deterministic, and the base layer of a later 10-bit split. */
static const char *wide_fmt(const char *req) {
    char t[24];
    if (!strncmp(req, "yuvj", 4)) { snprintf(t, sizeof t, "yuv%s", req + 4); req = t; }   /* same samples; j = full range */
    return !strcmp(req, "yuv420p") ? "yuv420p16le" : !strcmp(req, "yuv422p") ? "yuv422p16le" : !strcmp(req, "yuv444p") ? "yuv444p16le" :
           !strcmp(req, "gray") ? "gray16le" : "rgb48le";
}
static int read_pic(FILE *f, uint8_t *pic, size_t fb, uint8_t *wide) { /* wide: NULL = 8-bit stream, else a 2*fb buffer */
    if (!wide) return fread(pic, 1, fb, f) == fb;
    if (fread(wide, 1, 2 * fb, f) != 2 * fb) return 0;
    for (size_t i = 0; i < fb; i++) pic[i] = wide[2 * i + 1];
    return 1;
}
static void set_colour(lgf_header *h, const vinfo *v, int full) {
    h->matrix = (uint8_t)code_of(MATRIX, v->cs, 2); h->primaries = (uint8_t)code_of(PRIM, v->cp, 2); h->transfer = (uint8_t)code_of(TRC, v->ct, 2);
    h->range = !strcmp(v->cr, "pc") ? 1 : !strcmp(v->cr, "tv") ? 0 : full ? 1 : 2;
    h->chroma_loc = (uint8_t)code_of(CLOC, v->cl, 0); h->depth = 8;
    if (h->layout == LGF_RGB) { h->matrix = 0; h->range = 1; }
}

/* The presort decision for a probed source: fills the layout, flags and colour of h and returns the route (ffmpeg pixel
   format to request), or &REFUSE_DEPTH for a source above 8 bits without depth8. lo: NULL / "auto" / "rgb". */
static const route REFUSE_DEPTH = {NULL, NULL, 0, 0, 0, 0, 0, NULL};
static const route *presort(const vinfo *v, const char *lo, int depth8, lgf_header *h, const char **note, char *why) {
    const route *rt = NULL; *note = NULL;
    if (lo && !strcmp(lo, "rgb")) {
        rt = find_route("rgb24");
        if (strcmp(v->pix, "rgb24") && strcmp(v->pix, "bgr24") && strcmp(v->pix, "gbrp")) { h->flags |= LGF_F_CONVERTED; *note = "converted to RGB (--layout rgb)"; }
    } else if (lo && strcmp(lo, "auto")) die("--layout must be auto or rgb");
    else if (high_depth(v->pix) && !depth8 && (rt = route10(v->pix))) {
        h->layout = (uint8_t)rt->layout; h->csx = (uint8_t)rt->csx; h->csy = (uint8_t)rt->csy;
        set_colour(h, v, rt->full); h->depth = 10;
        return rt;
    } else if (high_depth(v->pix)) {
        if (!depth8) return &REFUSE_DEPTH;
        rt = route8(v->pix);
        h->flags |= LGF_F_TRUNCATED; snprintf(why, 160, "%s truncated to 8 bits per sample (the top 8 bits)", v->pix);
        if (!rt) { rt = find_route("rgb24"); if (!is_rgb(v->pix)) { h->flags |= LGF_F_CONVERTED; snprintf(why, 160, "%s converted to RGB, 8 bits per sample", v->pix); } }
        *note = why;
    } else if (!(rt = find_route(v->pix))) {
        rt = find_route("rgb24"); h->flags |= LGF_F_CONVERTED;
        snprintf(why, 160, "%s has no native layout: converted to RGB", v->pix[0] ? v->pix : "unknown pixel format"); *note = why;
    } else if (rt->flags) { h->flags |= (uint32_t)rt->flags; *note = rt->note; }
    h->layout = (uint8_t)rt->layout; h->csx = (uint8_t)rt->csx; h->csy = (uint8_t)rt->csy;
    set_colour(h, v, rt->full);
    return rt;
}

static child ffmpeg_reader(const char *in, long frames, const char *pix) { /* any input -> raw frames on a pipe, every source frame once */
    char nf[32]; snprintf(nf, sizeof nf, "%ld", frames);
    char *argv[28]; int k = 0;
    argv[k++] = "ffmpeg"; argv[k++] = "-v"; argv[k++] = "error"; argv[k++] = "-nostdin"; argv[k++] = "-noautorotate";
    argv[k++] = "-i"; argv[k++] = (char *)in;
    if (frames > 0) { argv[k++] = "-frames:v"; argv[k++] = nf; }
    argv[k++] = "-map"; argv[k++] = "0:v:0"; argv[k++] = "-fps_mode"; argv[k++] = "passthrough";
    argv[k++] = "-f"; argv[k++] = "rawvideo"; argv[k++] = "-pix_fmt"; argv[k++] = (char *)pix; argv[k++] = "-"; argv[k] = NULL;
    return spawn(argv, 1);
}
static int parse_size(const char *s, int *w, int *h) { return sscanf(s, "%dx%d", w, h) == 2 && *w > 0 && *h > 0; }

static const char *opt(int argc, char **argv, const char *name) {
    for (int i = 0; i < argc; i++) if (!strcmp(argv[i], name)) return i + 1 < argc ? argv[i + 1] : "";
    return NULL;
}
static int flag(int argc, char **argv, const char *name) { for (int i = 0; i < argc; i++) if (!strcmp(argv[i], name)) return 1; return 0; }

static lp_config dec_cfg(int argc, char **argv) { /* decoder with slice threads */
    lp_config cfg; memset(&cfg, 0, sizeof cfg);
    const char *t = opt(argc, argv, "--threads");
    cfg.threads = t ? atoi(t) : 4;
    if (cfg.threads < 1) cfg.threads = 1;
    if (cfg.threads > 16) cfg.threads = 16;
    return cfg;
}
static const char *layout_name(int l) { return l == LGF_RGB ? "rgb" : l == LGF_YUV444 ? "yuv444" : l == LGF_PLANAR ? "planar" : "gray"; }
static void json_str(FILE *f, const char *s) { fputc('"', f); for (; *s; s++) { if (*s == '"' || *s == '\\') fputc('\\', f); if ((unsigned char)*s >= 32) fputc(*s, f); } fputc('"', f); }

static int cmd_encode(int argc, char **argv) {
    if (argc < 2) die("usage: lgf encode IN OUT.lgf [options]");
    const char *in = argv[0], *out = argv[1];
    vinfo v; memset(&v, 0, sizeof v); v.fn = 30; v.fd = 1;
    const char *sz = opt(argc, argv, "--size"), *fps = opt(argc, argv, "--fps"), *nf = opt(argc, argv, "--frames"), *ks = opt(argc, argv, "--key");
    const char *pfo = opt(argc, argv, "--pix-fmt"), *lo = opt(argc, argv, "--layout");
    const int raw = ends_with(in, ".rgb") || (pfo && (ends_with(in, ".yuv") || ends_with(in, ".raw")));
    if (raw) {
        if (!sz || !parse_size(sz, &v.w, &v.h)) die("a raw input needs --size WxH");
        snprintf(v.pix, sizeof v.pix, "%s", pfo ? pfo : "rgb24");
    } else if (!probe(in, &v)) die("ffprobe could not read the input (is ffmpeg installed?)");
    if (sz && !raw && !parse_size(sz, &v.w, &v.h)) die("bad --size");
    if (fps) { unsigned a = 0, b = 1; if (sscanf(fps, "%u/%u", &a, &b) < 1 || !a || !b) die("bad --fps"); v.fn = a; v.fd = b; }
    const long limit = nf ? atol(nf) : 0;
    const int auto_key = !ks || !strcmp(ks, "auto"), every = auto_key ? 0 : atoi(ks);
    const double rate = (double)v.fn / v.fd;
    const int kmin = rate >= 1 ? (int)(rate + 0.5) : 1, kmax = rate >= 1 ? (int)(10 * rate + 0.5) : 10;

    /* presort */
    lgf_header hd; memset(&hd, 0, sizeof hd);
    hd.width = (uint32_t)v.w; hd.height = (uint32_t)v.h; hd.fps_num = v.fn; hd.fps_den = v.fd;
    char why[160] = ""; const char *note = NULL;
    const route *rt = presort(&v, lo, flag(argc, argv, "--depth8"), &hd, &note, why);
    if (rt == &REFUSE_DEPTH) {
        fprintf(stderr, "lgf: the source has more than 8 bits per sample (%s); LOGOS stores 8 bits, and 10 bits for YUV and gray, so "
                        "it would not be lossless. --depth8 stores the top 8 bits anyway (marked as truncated).\n", v.pix);
        return 3;
    }
    if (raw && strcmp(rt->req, v.pix)) die("raw input: --pix-fmt must be one of the stored formats (rgb24, yuv420p, yuv422p, yuv444p, gray, ...)");

    lp_config cfg; memset(&cfg, 0, sizeof cfg);
    cfg.search_range = 8; cfg.global_range = 64; cfg.hist = 17; cfg.threads = 4;
    if (opt(argc, argv, "--threads")) cfg.threads = atoi(opt(argc, argv, "--threads"));
    if (opt(argc, argv, "--fast")) cfg.fast = atoi(opt(argc, argv, "--fast"));
    if (opt(argc, argv, "--hist")) cfg.hist = atoi(opt(argc, argv, "--hist"));
    lgf_codec *c = lgf_codec_create(&hd, &cfg);
    if (!c) die("encoder create failed (size or memory)");

    child src = {NULL, -1, NULL};
    const int wide = !raw && (hd.flags & LGF_F_TRUNCATED);
    FILE *fi = raw ? fopen(in, "rb") : (src = ffmpeg_reader(in, limit, wide ? wide_fmt(rt->req) : rt->req)).f;
    if (!fi) die("cannot open input");
    FILE *fo = strcmp(out, "-") ? fopen(out, "wb") : stdout;
    if (!fo) die("cannot open output");
    lgf_writer *wr = lgf_open_write(fo, &hd);
    if (!wr) die("cannot write output");

    const size_t fb = lgf_picture_bytes(&hd), cap = lgf_codec_frame_cap(c);
    uint8_t *pic = malloc(fb), *enc = malloc(cap), *wbuf = wide ? malloc(2 * fb) : NULL;
    if (!pic || !enc || (wide && !wbuf)) die("out of memory");
    const int prog = flag(argc, argv, "--progress");
    long n = 0, keys = 0; uint64_t since = 0, keysz = 0, raw_bytes = 0; int since_n = 0;
    const double t0 = now(); double tenc = 0, tlast = 0;
    while ((limit <= 0 || n < limit) && read_pic(fi, pic, fb, wbuf)) {
        int k = n == 0;
        if (n) {
            if (auto_key) k = since_n >= kmax || (since_n >= kmin && since >= 10 * keysz);
            else if (every > 0) k = since_n >= every;
        }
        const double ta = now();
        const size_t L = lgf_codec_encode(c, pic, k, enc);
        tenc += now() - ta;
        if (!L) die("encode failed");
        if (k) { keys++; keysz = L; since = 0; since_n = 0; }
        else { since += L; }
        since_n++;
        if (!lgf_write_frame(wr, enc, L, k)) die("write failed");
        raw_bytes += fb; n++;
        if (prog && (now() - tlast > 0.2 || k)) { fprintf(stderr, "progress frame=%ld bytes=%llu key=%d\n", n, (unsigned long long)lgf_written(wr), k); tlast = now(); }
    }
    const uint64_t ctr = lgf_written(wr);
    if (!lgf_close_write(wr)) die("finishing the file failed");
    if (fo != stdout) fclose(fo);
    if (raw) fclose(fi); else if (reap(&src) != 0 && n == 0) die("ffmpeg failed to decode the input");
    lgf_codec_destroy(c); free(pic); free(enc); free(wbuf);
    if (!n) die("no frames");
    const double tall = now() - t0;
    const uint64_t rgb_bytes = (uint64_t)v.w * v.h * 3 * (uint64_t)n;
    if (flag(argc, argv, "--json")) {
        printf("{\"frames\":%ld,\"width\":%d,\"height\":%d,\"fps\":\"%u/%u\",\"keyframes\":%ld,\"raw_bytes\":%llu,\"rgb_bytes\":%llu,\"lgf_bytes\":%llu,"
               "\"ratio\":%.4f,\"ratio_rgb\":%.4f,\"encode_s\":%.3f,\"wall_s\":%.3f,\"encode_fps\":%.2f,\"layout\":\"%s\",\"depth\":%d,\"pix_fmt\":\"%s\",\"source_pix_fmt\":",
               n, v.w, v.h, v.fn, v.fd, keys, (unsigned long long)raw_bytes, (unsigned long long)rgb_bytes, (unsigned long long)ctr,
               (double)raw_bytes / ctr, (double)rgb_bytes / ctr, tenc, tall, n / tenc, layout_name(hd.layout), hd.depth, lgf_pix_fmt(&hd));
        json_str(stdout, v.pix);
        printf(",\"lossless\":%s,\"note\":", hd.flags & (LGF_F_TRUNCATED | LGF_F_CONVERTED) ? "false" : "true");
        if (note) json_str(stdout, note); else printf("null");
        printf("}\n");
    } else
        fprintf(stderr, "%ld frames %dx%d %s (%s, from %s), %ld keyframes: %llu -> %llu bytes (ratio %.2f, %.2f vs RGB24), encode %.2f s (%.1f fps)%s%s\n",
                n, v.w, v.h, lgf_pix_fmt(&hd), layout_name(hd.layout), v.pix, keys, (unsigned long long)raw_bytes, (unsigned long long)ctr,
                (double)raw_bytes / ctr, (double)rgb_bytes / ctr, tenc, n / tenc, note ? "; NOTE: " : "", note ? note : "");
    return 0;
}

/* ffmpeg output options carrying the file's colour tags */
static int colour_args(const lgf_header *h, char **a, int k) {
    const char *m = name_of(MATRIX, h->matrix), *p = name_of(PRIM, h->primaries), *t = name_of(TRC, h->transfer), *l = name_of(CLOC, h->chroma_loc);
    if (h->layout != LGF_RGB && m) { a[k++] = "-colorspace"; a[k++] = (char *)m; }
    if (p) { a[k++] = "-color_primaries"; a[k++] = (char *)p; }
    if (t) { a[k++] = "-color_trc"; a[k++] = (char *)t; }
    if (h->layout != LGF_RGB && h->range < 2) { a[k++] = "-color_range"; a[k++] = h->range ? "pc" : "tv"; }
    if (h->layout == LGF_PLANAR && l) { a[k++] = "-chroma_sample_location"; a[k++] = (char *)l; }
    return k;
}

static int cmd_decode(int argc, char **argv) {
    if (argc < 2) die("usage: lgf decode IN.lgf OUT [--frames N] [--threads N]");
    FILE *fi = fopen(argv[0], "rb");
    if (!fi) die("cannot open input");
    lgf_header h; lgf_reader *rd = lgf_open_read(fi, &h);
    if (!rd) die("not an .lgf file (bad header)");
    const char *out = argv[1], *nf = opt(argc, argv, "--frames");
    const long limit = nf ? atol(nf) : 0;
    child sink = {NULL, -1, NULL}; FILE *fo;
    if (!strcmp(out, "-")) fo = stdout;
    else if (ends_with(out, ".rgb") || ends_with(out, ".yuv") || ends_with(out, ".raw")) {
        if (ends_with(out, ".rgb") && h.layout != LGF_RGB) die("the file is stored as YUV / gray: write .yuv or .raw (lgf info shows the pixel format), or an ffmpeg output");
        fo = fopen(out, "wb");
    } else {
        char sz[32], rate[32]; snprintf(sz, sizeof sz, "%ux%u", h.width, h.height); snprintf(rate, sizeof rate, "%u/%u", h.fps_num, h.fps_den);
        /* full range goes to ffmpeg as the plain format + a range tag: the deprecated yuvj names make it convert to
           limited range for encoders that do not take them (FFV1), which would lose samples */
        char pf[32]; const char *jp = lgf_pix_fmt(&h);
        if (!strncmp(jp, "yuvj", 4)) snprintf(pf, sizeof pf, "yuv%s", jp + 4); else snprintf(pf, sizeof pf, "%s", jp);
        char *a[48]; int k = 0;
        a[k++] = "ffmpeg"; a[k++] = "-v"; a[k++] = "error"; a[k++] = "-y"; a[k++] = "-f"; a[k++] = "rawvideo"; a[k++] = "-pix_fmt"; a[k++] = pf;
        a[k++] = "-s"; a[k++] = sz; a[k++] = "-r"; a[k++] = rate;
        k = colour_args(&h, a, k);   /* input tags: correct conversion when the output format differs */
        a[k++] = "-i"; a[k++] = "-";
        if (ends_with(out, ".mkv")) { a[k++] = "-c:v"; a[k++] = "ffv1"; a[k++] = "-level"; a[k++] = "3"; }
        k = colour_args(&h, a, k);   /* output tags */
        a[k++] = (char *)out; a[k] = NULL;
        fo = (sink = spawn(a, 0)).f;
    }
    if (!fo) die("cannot open output");
    lp_config cfg = dec_cfg(argc, argv);
    lgf_codec *c = lgf_codec_create(&h, &cfg);
    const size_t fb = lgf_picture_bytes(&h);
    uint8_t *fr; size_t len; int key, r = 0, rc = 0, ok; long n = 0, pushed = 0;
    if (!c) die("decoder create failed");
    const double t0 = now();
    for (;;) {   /* pipelined: a picture comes out one record later (10-bit), NULL pushed at the end flushes */
        const int more = (limit <= 0 || pushed < limit) && (r = lgf_next(rd, &fr, &len, &key)) == 1;
        const uint8_t *pic = lgf_codec_push(c, more ? fr : NULL, more ? len : 0, &ok);
        if (!ok) { fprintf(stderr, "lgf: frame %ld is damaged (decoder error %d)\n", n, lgf_codec_error(c)); rc = 2; break; }
        if (pic) { if (fwrite(pic, 1, fb, fo) != fb) { fprintf(stderr, "lgf: write failed\n"); rc = 1; break; } n++; }
        if (more) pushed++; else if (!pic) break;
    }
    if (!rc && r < 0) { fprintf(stderr, "lgf: file damaged or cut after frame %ld\n", n); rc = 2; }
    const double t = now() - t0;
    if (sink.f) { if (reap(&sink) && !rc) { fprintf(stderr, "lgf: ffmpeg failed to write the output\n"); rc = 1; } } else if (fo != stdout) fclose(fo);
    if (!rc) fprintf(stderr, "%ld frames decoded in %.2f s (%.1f fps), %s\n", n, t, n / (t > 0 ? t : 1), lgf_pix_fmt(&h));
    lgf_close_read(rd); fclose(fi); lgf_codec_destroy(c);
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
    const uint64_t raw = (uint64_t)lgf_picture_bytes(&h) * (uint64_t)n, rgb = (uint64_t)h.width * h.height * 3 * (uint64_t)n;
    const char *m = name_of(MATRIX, h.matrix), *p = name_of(PRIM, h.primaries), *t = name_of(TRC, h.transfer), *l = name_of(CLOC, h.chroma_loc);
    const char *rg = h.range == 0 ? "limited" : h.range == 1 ? "full" : "unknown";
    const int lossless = !(h.flags & (LGF_F_TRUNCATED | LGF_F_CONVERTED));
    if (flag(argc, argv, "--json"))
        printf("{\"width\":%u,\"height\":%u,\"fps\":\"%u/%u\",\"frames\":%ld,\"header_frames\":%u,\"keyframes\":%ld,\"index\":%s,\"index_keys\":%u,"
               "\"frame_bytes\":%llu,\"key_bytes\":%llu,\"largest_frame\":%zu,\"raw_bytes\":%llu,\"rgb_bytes\":%llu,\"ratio\":%.4f,\"ratio_rgb\":%.4f,"
               "\"layout\":\"%s\",\"pix_fmt\":\"%s\",\"matrix\":%d,\"matrix_name\":\"%s\",\"primaries\":%d,\"primaries_name\":\"%s\",\"transfer\":%d,"
               "\"transfer_name\":\"%s\",\"range\":\"%s\",\"chroma_loc\":\"%s\",\"depth\":%d,\"lossless\":%s,\"truncated\":%s,\"converted\":%s,\"intact\":%s}\n",
               h.width, h.height, h.fps_num, h.fps_den, n, h.frames, nkey, idx ? "true" : "false", nk, (unsigned long long)bytes,
               (unsigned long long)kbytes, maxf, (unsigned long long)raw, (unsigned long long)rgb, bytes ? (double)raw / bytes : 0,
               bytes ? (double)rgb / bytes : 0, layout_name(h.layout), lgf_pix_fmt(&h), h.matrix, m ? m : "unknown", h.primaries, p ? p : "unknown",
               h.transfer, t ? t : "unknown", rg, l ? l : "unknown", h.depth, lossless ? "true" : "false", h.flags & LGF_F_TRUNCATED ? "true" : "false",
               h.flags & LGF_F_CONVERTED ? "true" : "false", r == 0 ? "true" : "false");
    else {
        printf("%ux%u at %u/%u fps, %s (%s layout), %ld frames (%ld keyframes, %s), %llu bytes of frames, ratio %.2f (%.2f vs raw RGB24)%s\n",
               h.width, h.height, h.fps_num, h.fps_den, lgf_pix_fmt(&h), layout_name(h.layout), n, nkey, idx ? "indexed" : "no index",
               (unsigned long long)bytes, bytes ? (double)raw / bytes : 0, bytes ? (double)rgb / bytes : 0, r == 0 ? "" : " -- DAMAGED after the last frame counted");
        printf("colour: matrix %s, primaries %s, transfer %s, range %s, chroma %s%s%s\n", m ? m : "unknown", p ? p : "unknown", t ? t : "unknown", rg,
               l ? l : "unknown", h.flags & LGF_F_TRUNCATED ? "; samples truncated to 8 bits (not lossless vs the source)" : "",
               h.flags & LGF_F_CONVERTED ? "; converted from another pixel format (not lossless vs the source's samples)" : "");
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
    const char *src = argv[1]; const int raw = ends_with(src, ".rgb") || ends_with(src, ".yuv") || ends_with(src, ".raw");
    child sc = {NULL, -1, NULL};
    const int wide = !raw && (h.flags & LGF_F_TRUNCATED);   /* compare with the top 8 bits, read as at encode time */
    const char *req = lgf_pix_fmt(&h);
    FILE *fs = raw ? fopen(src, "rb") : (sc = ffmpeg_reader(src, (long)h.frames, wide ? wide_fmt(req) : req)).f; /* only the frames the file holds */
    if (!fs) die("cannot open source");
    lp_config cfg = dec_cfg(argc, argv);
    lgf_codec *c = lgf_codec_create(&h, &cfg);
    const size_t fb = lgf_picture_bytes(&h);
    uint8_t *b = malloc(fb), *wbuf = wide ? malloc(2 * fb) : NULL, *fr; size_t len; int key, r = 0, dok; long n = 0, bad = -1; double td = 0;
    if (!c || !b || (wide && !wbuf)) die("decoder create failed");
    for (;;) {   /* pipelined as in decode */
        const int more = (r = lgf_next(rd, &fr, &len, &key)) == 1;
        const double t0 = now(); const uint8_t *a = lgf_codec_push(c, more ? fr : NULL, more ? len : 0, &dok); td += now() - t0;
        if (!dok) { bad = n; break; }
        if (a) { if (!read_pic(fs, b, fb, wbuf) || memcmp(a, b, fb)) { bad = n; break; } n++; }
        if (!more && !a) break;
    }
    if (raw) fclose(fs); else { fclose(sc.f); sc.f = NULL; reap(&sc); }
    const int ok = bad < 0 && r == 0 && n > 0;
    const double fps = n && td > 0 ? n / td : 0;
    if (flag(argc, argv, "--json"))
        printf("{\"ok\":%s,\"frames\":%ld,\"bad_frame\":%ld,\"decode_s\":%.4f,\"decode_fps\":%.2f,\"pix_fmt\":\"%s\"}\n", ok ? "true" : "false", n,
               ok ? -1 : (bad >= 0 ? bad : n), td, fps, lgf_pix_fmt(&h));
    else if (ok) printf("OK: %ld frames identical to the source (%s, decode %.1f fps)\n", n, lgf_pix_fmt(&h), fps);
    else printf("MISMATCH at frame %ld\n", bad >= 0 ? bad : n);
    lgf_close_read(rd); fclose(fi); lgf_codec_destroy(c); free(b); free(wbuf);
    return ok ? 0 : 2;
}

/* What encode would do with a source, without encoding: for the test window (one copy of the presort rules) */
static int cmd_probe(int argc, char **argv) {
    if (argc < 1) die("usage: lgf probe IN [--json]");
    vinfo v; memset(&v, 0, sizeof v); v.fn = 30; v.fd = 1;
    if (!probe(argv[0], &v)) die("ffprobe could not read the input (is ffmpeg installed?)");
    const int hi = high_depth(v.pix);
    FILE *o = stdout;
    fprintf(o, "{\"width\":%d,\"height\":%d,\"fps\":\"%u/%u\",\"frames\":%ld,\"source_pix_fmt\":", v.w, v.h, v.fn, v.fd, v.frames);
    json_str(o, v.pix);
    fprintf(o, ",\"high_depth\":%s,\"tags\":{\"matrix\":", hi ? "true" : "false");
    json_str(o, v.cs); fputs(",\"range\":", o); json_str(o, v.cr); fputs(",\"primaries\":", o); json_str(o, v.cp);
    fputs(",\"transfer\":", o); json_str(o, v.ct); fputs(",\"chroma_location\":", o); json_str(o, v.cl); fputs("},\"plans\":{", o);
    static const struct { const char *key, *lo; int d8; } P[] = {{"auto", "auto", 0}, {"auto_depth8", "auto", 1}, {"rgb", "rgb", 0}};
    int first = 1;
    for (int i = 0; i < 3; i++) {
        if (P[i].d8 && !hi) continue;
        lgf_header h; memset(&h, 0, sizeof h); h.width = (uint32_t)v.w; h.height = (uint32_t)v.h; h.fps_num = v.fn; h.fps_den = v.fd;
        char why[160] = ""; const char *note = NULL;
        const route *rt = presort(&v, P[i].lo, P[i].d8, &h, &note, why);
        fprintf(o, "%s\"%s\":", first ? "" : ",", P[i].key); first = 0;
        if (rt == &REFUSE_DEPTH) { fputs("{\"refused\":true,\"note\":\"this bit depth is not stored losslessly yet (8 bits, and 10 bits for YUV and gray; use the 8-bit option)\"}", o); continue; }
        fprintf(o, "{\"refused\":false,\"layout\":\"%s\",\"pix_fmt\":\"%s\",\"frame_bytes\":%llu,\"lossless\":%s,\"note\":", layout_name(h.layout),
                lgf_pix_fmt(&h), (unsigned long long)lgf_picture_bytes(&h), h.flags & (LGF_F_TRUNCATED | LGF_F_CONVERTED) ? "false" : "true");
        if (note) json_str(o, note); else fputs("null", o);
        fprintf(o, ",\"matrix\":%d,\"range\":%d,\"primaries\":%d,\"transfer\":%d,\"chroma_loc\":%d,\"depth\":%d}", h.matrix, h.range, h.primaries, h.transfer, h.chroma_loc, h.depth);
    }
    fputs("}}\n", o);
    return 0;
}

int main(int argc, char **argv) {
#ifdef _WIN32
    _setmode(_fileno(stdout), _O_BINARY);   /* "-" = raw frames or an .lgf on stdout: no newline translation */
    _setmode(_fileno(stdin), _O_BINARY);
#endif
    if (argc < 2) { fprintf(stderr, "usage: lgf encode|decode|info|verify|probe ...\n"); return 1; }
    if (!strcmp(argv[1], "encode")) return cmd_encode(argc - 2, argv + 2);
    if (!strcmp(argv[1], "decode")) return cmd_decode(argc - 2, argv + 2);
    if (!strcmp(argv[1], "info")) return cmd_info(argc - 2, argv + 2);
    if (!strcmp(argv[1], "verify")) return cmd_verify(argc - 2, argv + 2);
    if (!strcmp(argv[1], "probe")) return cmd_probe(argc - 2, argv + 2);
    fprintf(stderr, "lgf: unknown command %s\n", argv[1]);
    return 1;
}
