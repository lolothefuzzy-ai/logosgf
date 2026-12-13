#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "../src/core/compat.h"
#include "logos_codec.h"
#include "logos_container.h"
#include "logos_transport.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static inline int clampi(int v, int lo, int hi) { return (v < lo) ? lo : ((v > hi) ? hi : v); }

static int parse_pixfmt(const char *s) {
    if (strcmp(s, "rgb24") == 0) return LOGOS_PIX_RGB24;
    if (strcmp(s, "bgrx")  == 0 || strcmp(s, "bgr0") == 0) return LOGOS_PIX_BGRX32;
    if (strcmp(s, "bgra")  == 0) return LOGOS_PIX_BGRA32;
    if (strcmp(s, "nv12")  == 0) return LOGOS_PIX_NV12;
    if (strcmp(s, "i420")  == 0 || strcmp(s, "yuv420p") == 0) return LOGOS_PIX_I420;
    if (strcmp(s, "i444")  == 0 || strcmp(s, "yuv444p") == 0) return LOGOS_PIX_I444;
    return -1;
}

static const char *pixfmt_name(int f) {
    static const char *N[] = {"rgb24", "bgrx32", "bgra32", "nv12", "i420", "i444"};
    return (f >= 0 && f <= 5) ? N[f] : "unknown";
}

static void bind_tight_view(uint8_t *buf, int w, int h, logos_pixfmt_t fmt, logos_frame_view_t *fv, logos_frame_mut_t *fm) {
    size_t px = (size_t)w * (size_t)h;
    memset(fv, 0, sizeof(*fv));
    fv->width = w; fv->height = h; fv->fmt = fmt;
    if (fmt == LOGOS_PIX_RGB24) {
        fv->data[0] = buf; fv->linesize[0] = (uint32_t)w * 3u;
    } else if (fmt == LOGOS_PIX_BGRX32 || fmt == LOGOS_PIX_BGRA32) {
        fv->data[0] = buf; fv->linesize[0] = (uint32_t)w * 4u;
    } else if (fmt == LOGOS_PIX_NV12) {
        fv->data[0] = buf;      fv->linesize[0] = (uint32_t)w;
        fv->data[1] = buf + px; fv->linesize[1] = (uint32_t)w;
    } else if (fmt == LOGOS_PIX_I420) {
        int cw = (w + 1) / 2, ch = (h + 1) / 2;
        fv->data[0] = buf; fv->linesize[0] = (uint32_t)w;
        fv->data[1] = buf + px; fv->linesize[1] = (uint32_t)cw;
        fv->data[2] = buf + px + (size_t)cw * (size_t)ch; fv->linesize[2] = (uint32_t)cw;
    } else {
        for (int p = 0; p < 3; p++) { fv->data[p] = buf + (size_t)p * px; fv->linesize[p] = (uint32_t)w; }
    }
    if (fm) {
        memset(fm, 0, sizeof(*fm));
        fm->width = w; fm->height = h; fm->fmt = fmt;
        for (int i = 0; i < 4; i++) { fm->data[i] = (uint8_t *)fv->data[i]; fm->linesize[i] = fv->linesize[i]; }
    }
}

static size_t read_exact(FILE *fp, uint8_t *buf, size_t n) {
    size_t got = 0;
    while (got < n) {
        size_t r = fread(buf + got, 1, n - got, fp);
        if (r == 0) break;
        got += r;
    }
    return got;
}

/* Both ring capacities are >= 2 * MAX_PIPE_WORKERS + 4 and PKT_RING_SLOTS >= RAW_RING_SLOTS */
#define RAW_RING_SLOTS   32
#define PKT_RING_SLOTS   32
#define MAX_PIPE_WORKERS 8

typedef struct {
    FILE          *fin;
    size_t         fb;
    uint8_t       *slots[RAW_RING_SLOTS];
    int            slot_refs[RAW_RING_SLOTS]; /* Exact remaining reader count per slot (cur + next's prv) */
    uint64_t       produced;
    bool           eof;
    bool           error;
    logos_mutex_t  mtx;
    logos_cond_t   cv_space;
    logos_cond_t   cv_item;
} raw_ring_t;

typedef struct {
    uint8_t       *pkt_buf[PKT_RING_SLOTS];
    size_t         pkt_len[PKT_RING_SLOTS];
    uint32_t       flags[PKT_RING_SLOTS];
    uint64_t       pts_us[PKT_RING_SLOTS];
    uint64_t       frame_idx[PKT_RING_SLOTS];
    uint8_t        ready[PKT_RING_SLOTS];
    uint64_t       total_frames;
    bool           has_total;
    bool           error;
    logos_mutex_t  mtx;
    logos_cond_t   cv_change;
} pkt_ring_t;

typedef struct {
    raw_ring_t *rr;
    pkt_ring_t *pr;
    int         worker_id;
    int         num_workers;
    int         w, h, fmt, N, keyint, fps, ibc_p2;
    size_t      dst_cap;
    uint64_t    enc_raw_bytes;
    uint64_t    enc_comp_bytes;
} enc_worker_arg_t;

typedef struct {
    pkt_ring_t   *pr;
    lgs_writer_t *wr;
    size_t        dst_cap;
    uint64_t      written_frames;
    uint64_t      written_bytes;
} mux_arg_t;

static void signal_pipeline_error(raw_ring_t *rr, pkt_ring_t *pr) {
    logos_mutex_lock(&rr->mtx);
    rr->error = true;
    logos_cond_broadcast(&rr->cv_space);
    logos_cond_broadcast(&rr->cv_item);
    logos_mutex_unlock(&rr->mtx);

    logos_mutex_lock(&pr->mtx);
    pr->error = true;
    logos_cond_broadcast(&pr->cv_change);
    logos_mutex_unlock(&pr->mtx);
}

static void *ingest_thread_fn(void *arg) {
    raw_ring_t *rr = (raw_ring_t *)arg;
    uint64_t idx = 0;

    while (1) {
        size_t s = (size_t)(idx % RAW_RING_SLOTS);
        logos_mutex_lock(&rr->mtx);
        while (rr->slot_refs[s] > 0 && !rr->error) {
            logos_cond_wait(&rr->cv_space, &rr->mtx);
        }
        if (rr->error) {
            logos_mutex_unlock(&rr->mtx);
            break;
        }
        uint8_t *dst = rr->slots[s];
        logos_mutex_unlock(&rr->mtx);

        size_t got = read_exact(rr->fin, dst, rr->fb);
        logos_mutex_lock(&rr->mtx);
        if (got != rr->fb) {
            /* The last ingested frame (idx - 1) has no successor frame to use it as prv_b */
            if (idx > 0ULL) {
                size_t prev_s = (size_t)((idx - 1ULL) % RAW_RING_SLOTS);
                rr->slot_refs[prev_s]--;
                if (rr->slot_refs[prev_s] == 0) {
                    logos_cond_broadcast(&rr->cv_space);
                }
            }
            rr->eof = true;
            logos_cond_broadcast(&rr->cv_item);
            logos_mutex_unlock(&rr->mtx);
            break;
        }
        /* Two readers own this frame: cur_b for frame idx, and prv_b for frame idx + 1 */
        rr->slot_refs[s] = 2;
        idx++;
        rr->produced = idx;
        logos_cond_broadcast(&rr->cv_item);
        logos_mutex_unlock(&rr->mtx);
    }
    return NULL;
}

static void *enc_worker_fn(void *arg) {
    enc_worker_arg_t *wa = (enc_worker_arg_t *)arg;
    raw_ring_t *rr = wa->rr;
    pkt_ring_t *pr = wa->pr;

    logos_ctx_t *ctx = logos_ctx_create(wa->w, wa->h, 1);
    logos_codec_cfg_t cfg = logos_profile_cfg(
        (wa->N == 16) ? LOGOS_PROFILE_MAX_RATIO_UI : LOGOS_PROFILE_BALANCED, 1
    );
    cfg.kernel_N      = wa->N;
    cfg.ibc_htab_pow2 = (uint8_t)wa->ibc_p2;

    uint8_t *local_out = (uint8_t *)malloc(wa->dst_cap);
    if (!ctx || !local_out) {
        signal_pipeline_error(rr, pr);
        free(local_out);
        if (ctx) logos_ctx_destroy(ctx);
        return NULL;
    }

    uint64_t f_idx = (uint64_t)wa->worker_id;
    uint64_t step  = (uint64_t)wa->num_workers;

    while (1) {
        logos_mutex_lock(&rr->mtx);
        while (rr->produced <= f_idx && !rr->eof && !rr->error) {
            logos_cond_wait(&rr->cv_item, &rr->mtx);
        }
        if (rr->error) {
            logos_mutex_unlock(&rr->mtx);
            break;
        }
        if (rr->produced <= f_idx && rr->eof) {
            uint64_t total = rr->produced;
            logos_mutex_unlock(&rr->mtx);

            logos_mutex_lock(&pr->mtx);
            pr->has_total = true;
            pr->total_frames = total;
            logos_cond_broadcast(&pr->cv_change);
            logos_mutex_unlock(&pr->mtx);
            break;
        }

        /* Both cur_s and (if f_idx > 0) prev_s are pinned by slot_refs >= 1 until we release them below */
        size_t cur_s  = (size_t)(f_idx % RAW_RING_SLOTS);
        size_t prev_s = (f_idx > 0ULL) ? (size_t)((f_idx - 1ULL) % RAW_RING_SLOTS) : 0u;
        uint8_t *cur_b = rr->slots[cur_s];
        uint8_t *prv_b = (f_idx > 0ULL) ? rr->slots[prev_s] : NULL;
        logos_mutex_unlock(&rr->mtx);

        logos_frame_view_t cv, pv;
        bind_tight_view(cur_b, wa->w, wa->h, (logos_pixfmt_t)wa->fmt, &cv, NULL);
        if (prv_b) bind_tight_view(prv_b, wa->w, wa->h, (logos_pixfmt_t)wa->fmt, &pv, NULL);

        bool is_key = (f_idx % (uint64_t)wa->keyint == 0ULL);
        size_t cl = logos_compress_frame(ctx, &cv, is_key ? NULL : &pv, &cfg, local_out, wa->dst_cap, NULL);

        /* Release our reader refcounts immediately after encoding finishes */
        logos_mutex_lock(&rr->mtx);
        rr->slot_refs[cur_s]--;
        bool freed = (rr->slot_refs[cur_s] == 0);
        if (f_idx > 0ULL) {
            rr->slot_refs[prev_s]--;
            if (rr->slot_refs[prev_s] == 0) freed = true;
        }
        if (freed) logos_cond_broadcast(&rr->cv_space);
        logos_mutex_unlock(&rr->mtx);

        if (cl == 0) {
            signal_pipeline_error(rr, pr);
            break;
        }

        logos_mutex_lock(&pr->mtx);
        size_t pslot = (size_t)(f_idx % PKT_RING_SLOTS);
        while (pr->ready[pslot] && !pr->error) {
            logos_cond_wait(&pr->cv_change, &pr->mtx);
        }
        if (pr->error) {
            logos_mutex_unlock(&pr->mtx);
            break;
        }
        memcpy(pr->pkt_buf[pslot], local_out, cl);
        pr->pkt_len[pslot]   = cl;
        pr->flags[pslot]     = is_key ? LGS_FLAG_KEYFRAME : 0u;
        pr->pts_us[pslot]    = (f_idx * 1000000ULL) / (uint64_t)(wa->fps > 0 ? wa->fps : 60);
        pr->frame_idx[pslot] = f_idx;
        pr->ready[pslot]     = 1u;
        wa->enc_raw_bytes   += rr->fb;
        wa->enc_comp_bytes  += cl;
        logos_cond_broadcast(&pr->cv_change);
        logos_mutex_unlock(&pr->mtx);

        f_idx += step;
    }

    free(local_out);
    logos_ctx_destroy(ctx);
    return NULL;
}

static void *mux_thread_fn(void *arg) {
    mux_arg_t *ma = (mux_arg_t *)arg;
    pkt_ring_t *pr = ma->pr;
    uint8_t *write_buf = (uint8_t *)malloc(ma->dst_cap);
    if (!write_buf) {
        logos_mutex_lock(&pr->mtx);
        pr->error = true;
        logos_cond_broadcast(&pr->cv_change);
        logos_mutex_unlock(&pr->mtx);
        return NULL;
    }

    uint64_t next_f = 0;
    while (1) {
        logos_mutex_lock(&pr->mtx);
        size_t pslot = (size_t)(next_f % PKT_RING_SLOTS);
        while (!(pr->ready[pslot] && pr->frame_idx[pslot] == next_f) &&
               !pr->error &&
               !(pr->has_total && next_f >= pr->total_frames)) {
            logos_cond_wait(&pr->cv_change, &pr->mtx);
        }
        if (pr->error || (pr->has_total && next_f >= pr->total_frames && !(pr->ready[pslot] && pr->frame_idx[pslot] == next_f))) {
            logos_mutex_unlock(&pr->mtx);
            break;
        }
        size_t   cl  = pr->pkt_len[pslot];
        uint32_t flg = pr->flags[pslot];
        uint64_t pts = pr->pts_us[pslot];
        memcpy(write_buf, pr->pkt_buf[pslot], cl);
        pr->ready[pslot] = 0u;
        logos_cond_broadcast(&pr->cv_change);
        logos_mutex_unlock(&pr->mtx);

        if (!lgs_writer_write_chunk(ma->wr, LGS_FOURCC_VIDF, flg, pts, write_buf, (uint32_t)cl)) {
            logos_mutex_lock(&pr->mtx);
            pr->error = true;
            logos_cond_broadcast(&pr->cv_change);
            logos_mutex_unlock(&pr->mtx);
            break;
        }
        ma->written_frames++;
        ma->written_bytes += cl;
        next_f++;
    }

    free(write_buf);
    return NULL;
}

static int cmd_enc(int argc, char **argv) {
    int w = 0, h = 0, fmt = LOGOS_PIX_NV12, N = 32, threads = 4, fps = 60, keyint = 120, ibc_p2 = 12;
    int pipe_workers = 4;
    bool use_pipeline = false;
    const char *in_path = "-", *out_path = NULL;
    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "-w") == 0 && i + 1 < argc) w = atoi(argv[++i]);
        else if (strcmp(argv[i], "-h") == 0 && i + 1 < argc) h = atoi(argv[++i]);
        else if (strcmp(argv[i], "-f") == 0 && i + 1 < argc) fmt = parse_pixfmt(argv[++i]);
        else if (strcmp(argv[i], "-N") == 0 && i + 1 < argc) N = atoi(argv[++i]);
        else if (strcmp(argv[i], "-t") == 0 && i + 1 < argc) threads = atoi(argv[++i]);
        else if (strcmp(argv[i], "-W") == 0 && i + 1 < argc) pipe_workers = atoi(argv[++i]);
        else if (strcmp(argv[i], "--pipeline") == 0) use_pipeline = true;
        else if (strcmp(argv[i], "--fps") == 0 && i + 1 < argc) fps = atoi(argv[++i]);
        else if (strcmp(argv[i], "--keyint") == 0 && i + 1 < argc) keyint = atoi(argv[++i]);
        else if (strcmp(argv[i], "--ibc") == 0 && i + 1 < argc) ibc_p2 = atoi(argv[++i]);
        else if (strcmp(argv[i], "-i") == 0 && i + 1 < argc) in_path = argv[++i];
        else if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) out_path = argv[++i];
    }
    if (w <= 0 || h <= 0 || fmt < 0 || !out_path) {
        fprintf(stderr, "Usage: logos-cli enc -w W -h H -f <rgb24|bgrx|bgra|nv12|i420|i444> -i <in|-> -o <out.lgs> [--pipeline] [-W 4]\n");
        return 1;
    }
    if (keyint <= 0) keyint = 120;
    FILE *fin = (strcmp(in_path, "-") == 0) ? stdin : fopen(in_path, "rb");
    if (!fin) { fprintf(stderr, "Error: cannot open input '%s'\n", in_path); return 1; }

    lgs_file_header_t hdr = { (uint16_t)w, (uint16_t)h, (uint8_t)fmt, (uint8_t)N, 0, 1, (uint32_t)(fps * 1000), 1000, 0 };
    lgs_writer_t wr;
    if (!lgs_writer_open(&wr, out_path, &hdr)) {
        fprintf(stderr, "Error: cannot open output '%s'\n", out_path);
        if (fin != stdin) fclose(fin);
        return 1;
    }

    size_t fb = logos_frame_raw_bytes(w, h, (logos_pixfmt_t)fmt);
    size_t dst_cap = fb * 2u + 262144u;

    if (use_pipeline) {
        int nw = clampi(pipe_workers, 1, MAX_PIPE_WORKERS);
        raw_ring_t rr; memset(&rr, 0, sizeof(rr));
        rr.fin = fin; rr.fb = fb;
        logos_mutex_init(&rr.mtx);
        logos_cond_init(&rr.cv_space);
        logos_cond_init(&rr.cv_item);
        for (int i = 0; i < RAW_RING_SLOTS; i++) rr.slots[i] = (uint8_t *)malloc(fb);

        pkt_ring_t pr; memset(&pr, 0, sizeof(pr));
        logos_mutex_init(&pr.mtx);
        logos_cond_init(&pr.cv_change);
        for (int i = 0; i < PKT_RING_SLOTS; i++) pr.pkt_buf[i] = (uint8_t *)malloc(dst_cap);

        logos_thread_t th_in, th_mux;
        logos_thread_t *th_enc = (logos_thread_t *)malloc((size_t)nw * sizeof(logos_thread_t));
        enc_worker_arg_t *wargs = (enc_worker_arg_t *)calloc((size_t)nw, sizeof(enc_worker_arg_t));
        mux_arg_t marg = { &pr, &wr, dst_cap, 0, 0 };

        double t0 = logos_now_sec();
        logos_thread_create(&th_in, ingest_thread_fn, &rr);
        logos_thread_create(&th_mux, mux_thread_fn, &marg);
        for (int i = 0; i < nw; i++) {
            wargs[i].rr = &rr; wargs[i].pr = &pr;
            wargs[i].worker_id = i; wargs[i].num_workers = nw;
            wargs[i].w = w; wargs[i].h = h; wargs[i].fmt = fmt; wargs[i].N = N;
            wargs[i].keyint = keyint; wargs[i].fps = fps; wargs[i].ibc_p2 = ibc_p2;
            wargs[i].dst_cap = dst_cap;
            logos_thread_create(&th_enc[i], enc_worker_fn, &wargs[i]);
        }

        logos_thread_join(th_in);
        for (int i = 0; i < nw; i++) logos_thread_join(th_enc[i]);
        logos_thread_join(th_mux);
        double dt = logos_now_sec() - t0;

        bool failed = rr.error || pr.error;
        uint64_t tot_raw = 0, tot_comp = 0;
        for (int i = 0; i < nw; i++) { tot_raw += wargs[i].enc_raw_bytes; tot_comp += wargs[i].enc_comp_bytes; }

        lgs_writer_close(&wr);
        if (fin != stdin) fclose(fin);
        for (int i = 0; i < RAW_RING_SLOTS; i++) free(rr.slots[i]);
        for (int i = 0; i < PKT_RING_SLOTS; i++) free(pr.pkt_buf[i]);
        free(th_enc); free(wargs);
        logos_mutex_destroy(&rr.mtx); logos_cond_destroy(&rr.cv_space); logos_cond_destroy(&rr.cv_item);
        logos_mutex_destroy(&pr.mtx); logos_cond_destroy(&pr.cv_change);

        double sav = (tot_raw > 0) ? (1.0 - (double)tot_comp / (double)tot_raw) * 100.0 : 0.0;
        fprintf(stderr, "[logos-cli pipe(W=%d)] %dx%d %s | %llu frames | %.2f MiB -> %.2f MiB (%+.2f%%, %.2fx) | %.1f fps (%.1f MB/s)\n",
                nw, w, h, pixfmt_name(fmt), (unsigned long long)marg.written_frames,
                (double)tot_raw / 1048576.0, (double)tot_comp / 1048576.0, sav,
                (tot_comp > 0) ? (double)tot_raw / (double)tot_comp : 0.0,
                (dt > 0.0) ? (double)marg.written_frames / dt : 0.0,
                (dt > 0.0) ? ((double)tot_raw / 1048576.0) / dt : 0.0);
        return failed ? 1 : 0;
    }

    uint8_t *buf0 = (uint8_t *)malloc(fb);
    uint8_t *buf1 = (uint8_t *)malloc(fb);
    uint8_t *dst  = (uint8_t *)malloc(dst_cap);
    logos_ctx_t *ctx = logos_ctx_create(w, h, threads);
    logos_codec_cfg_t cfg = logos_profile_cfg(
        (N == 16) ? LOGOS_PROFILE_MAX_RATIO_UI : LOGOS_PROFILE_BALANCED, threads
    );
    cfg.kernel_N      = N;
    cfg.ibc_htab_pow2 = (uint8_t)ibc_p2;

    uint64_t n_frames = 0, tot_raw = 0, tot_comp = 0;
    double t0 = logos_now_sec();
    while (1) {
        uint8_t *cur_b = ((n_frames & 1u) == 0u) ? buf0 : buf1;
        uint8_t *prv_b = ((n_frames & 1u) == 0u) ? buf1 : buf0;
        if (read_exact(fin, cur_b, fb) != fb) break;

        logos_frame_view_t cv, pv;
        bind_tight_view(cur_b, w, h, (logos_pixfmt_t)fmt, &cv, NULL);
        bind_tight_view(prv_b, w, h, (logos_pixfmt_t)fmt, &pv, NULL);
        bool is_key = (n_frames % (uint64_t)keyint == 0ULL);

        size_t cl = logos_compress_frame(ctx, &cv, is_key ? NULL : &pv, &cfg, dst, dst_cap, NULL);
        if (cl == 0) break;
        uint64_t pts_us = (n_frames * 1000000ULL) / (uint64_t)(fps > 0 ? fps : 60);
        lgs_writer_write_chunk(&wr, LGS_FOURCC_VIDF, is_key ? LGS_FLAG_KEYFRAME : 0u, pts_us, dst, (uint32_t)cl);
        tot_raw += fb; tot_comp += cl; n_frames++;
    }
    double dt = logos_now_sec() - t0;
    lgs_writer_close(&wr);
    if (fin != stdin) fclose(fin);
    logos_ctx_destroy(ctx);
    free(buf0); free(buf1); free(dst);

    double sav = (tot_raw > 0) ? (1.0 - (double)tot_comp / (double)tot_raw) * 100.0 : 0.0;
    fprintf(stderr, "[logos-cli sync] %dx%d %s | %llu frames | %.2f MiB -> %.2f MiB (%+.2f%%, %.2fx) | %.1f fps (%.1f MB/s)\n",
            w, h, pixfmt_name(fmt), (unsigned long long)n_frames,
            (double)tot_raw / 1048576.0, (double)tot_comp / 1048576.0, sav,
            (tot_comp > 0) ? (double)tot_raw / (double)tot_comp : 0.0,
            (dt > 0.0) ? (double)n_frames / dt : 0.0,
            (dt > 0.0) ? ((double)tot_raw / 1048576.0) / dt : 0.0);
    return 0;
}

static int cmd_dec(int argc, char **argv) {
    const char *in_path = NULL, *out_path = "-";
    int threads = 4;
    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "-i") == 0 && i + 1 < argc) in_path = argv[++i];
        else if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) out_path = argv[++i];
        else if (strcmp(argv[i], "-t") == 0 && i + 1 < argc) threads = atoi(argv[++i]);
    }
    if (!in_path) { fprintf(stderr, "Usage: logos-cli dec -i <in.lgs> -o <out|-> [-t 4]\n"); return 1; }

    lgs_reader_t rd;
    if (!lgs_reader_open(&rd, in_path)) { fprintf(stderr, "Error: invalid .lgs '%s'\n", in_path); return 1; }
    FILE *fout = (strcmp(out_path, "-") == 0) ? stdout : fopen(out_path, "wb");
    if (!fout) { lgs_reader_close(&rd); return 1; }

    int w = rd.hdr.width, h = rd.hdr.height;
    logos_pixfmt_t fmt = (logos_pixfmt_t)rd.hdr.pix_fmt;
    size_t fb = logos_frame_raw_bytes(w, h, fmt);
    uint8_t *buf0 = (uint8_t *)malloc(fb);
    uint8_t *buf1 = (uint8_t *)malloc(fb);
    size_t pkt_cap = fb * 2u + 262144u;
    uint8_t *pkt = (uint8_t *)malloc(pkt_cap);
    logos_ctx_t *ctx = logos_ctx_create(w, h, threads);

    uint32_t fcc, flags, plen; uint64_t pts;
    uint64_t n_frames = 0;
    double t0 = logos_now_sec();
    while (lgs_reader_read_next(&rd, &fcc, &flags, &pts, pkt, pkt_cap, &plen)) {
        if (fcc != LGS_FOURCC_VIDF) continue;
        uint8_t *cur_b = ((n_frames & 1u) == 0u) ? buf0 : buf1;
        uint8_t *prv_b = ((n_frames & 1u) == 0u) ? buf1 : buf0;
        logos_frame_view_t cv, pv; logos_frame_mut_t cm;
        bind_tight_view(cur_b, w, h, fmt, &cv, &cm);
        bind_tight_view(prv_b, w, h, fmt, &pv, NULL);
        bool is_key = (flags & LGS_FLAG_KEYFRAME) != 0u;
        size_t dl = logos_decompress_frame(ctx, pkt, plen, is_key ? NULL : &pv, &cm, threads);
        if (dl != fb) break;
        if (fwrite(cur_b, 1, fb, fout) != fb) break;
        n_frames++;
    }
    double dt = logos_now_sec() - t0;
    if (fout != stdout) fclose(fout);
    lgs_reader_close(&rd);
    logos_ctx_destroy(ctx);
    free(buf0); free(buf1); free(pkt);

    fprintf(stderr, "[logos-cli dec] %dx%d %s | %llu frames | %.1f fps (%.1f MB/s)\n",
            w, h, pixfmt_name((int)fmt), (unsigned long long)n_frames,
            (dt > 0.0) ? (double)n_frames / dt : 0.0,
            (dt > 0.0) ? ((double)(n_frames * fb) / 1048576.0) / dt : 0.0);
    return 0;
}

static int cmd_info(int argc, char **argv) {
    const char *in_path = NULL;
    for (int i = 2; i < argc; i++) if (strcmp(argv[i], "-i") == 0 && i + 1 < argc) in_path = argv[++i];
    if (!in_path) { fprintf(stderr, "Usage: logos-cli info -i <in.lgs>\n"); return 1; }
    lgs_reader_t rd;
    if (!lgs_reader_open(&rd, in_path)) { fprintf(stderr, "Error: invalid .lgs '%s'\n", in_path); return 1; }
    printf("File       : %s (%llu bytes)\n", in_path, (unsigned long long)rd.file_size);
    printf("Resolution : %ux%u (%s, N=%u)\n", rd.hdr.width, rd.hdr.height, pixfmt_name(rd.hdr.pix_fmt), rd.hdr.kernel_N);
    printf("Frame Rate : %.2f fps\n", (rd.hdr.fps_den > 0) ? (double)rd.hdr.fps_num / (double)rd.hdr.fps_den : 0.0);
    printf("Keyframes  : %zu indexed | Crash-Recovered: %s\n", rd.index_len, rd.recovered_from_crash ? "YES" : "NO");
    lgs_reader_close(&rd);
    return 0;
}

static int cmd_ltp_bench(int argc, char **argv) {
    const char *in_path = NULL;
    int mtu = 1200, rs_m = 2, burst = 2;
    double loss_pct = 2.0;
    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "-i") == 0 && i + 1 < argc) in_path = argv[++i];
        else if (strcmp(argv[i], "--mtu") == 0 && i + 1 < argc) mtu = atoi(argv[++i]);
        else if (strcmp(argv[i], "--rs-m") == 0 && i + 1 < argc) rs_m = atoi(argv[++i]);
        else if (strcmp(argv[i], "--loss") == 0 && i + 1 < argc) loss_pct = atof(argv[++i]);
        else if (strcmp(argv[i], "--burst") == 0 && i + 1 < argc) burst = atoi(argv[++i]);
    }
    if (!in_path) { fprintf(stderr, "Usage: logos-cli ltp-bench -i <in.lgs> [--mtu 1200] [--rs-m 2] [--loss 2.0] [--burst 2]\n"); return 1; }
    lgs_reader_t rd;
    if (!lgs_reader_open(&rd, in_path)) return 1;

    size_t buf_cap = 8u * 1024u * 1024u;
    uint8_t *frm  = (uint8_t *)malloc(buf_cap);
    uint8_t *pkts = (uint8_t *)malloc(buf_cap * 2u);
    uint8_t *rxp  = (uint8_t *)malloc(buf_cap * 2u);
    uint8_t *rec  = (uint8_t *)malloc(buf_cap);
    uint32_t fcc, flags, plen, fid = 0, ok_f = 0, tot_healed = 0; uint64_t pts;
    double t_tx = 0.0, t_rx = 0.0; uint64_t tot_fb = 0;
    srand(2026);
    double p_drop = (loss_pct / 100.0) / (double)(burst > 0 ? burst : 1);

    while (lgs_reader_read_next(&rd, &fcc, &flags, &pts, frm, buf_cap, &plen)) {
        if (fcc != LGS_FOURCC_VIDF) continue;
        ltp_rs_tx_stats_t txs;
        double t0 = logos_now_sec();
        size_t sl = ltp_rs_packetize_frame(fid++, pts, frm, plen, (uint16_t)mtu, 8, (uint8_t)rs_m, pkts, buf_cap * 2u, &txs);
        t_tx += logos_now_sec() - t0;
        size_t pos = 0, rx_len = 0; int skip_rem = 0;
        while (pos + 2u <= sl) {
            uint16_t pl = (uint16_t)((uint16_t)pkts[pos] | ((uint16_t)pkts[pos + 1] << 8));
            if (skip_rem > 0) { skip_rem--; }
            else if (p_drop > 0.0 && ((double)rand() / (double)RAND_MAX) < p_drop) { skip_rem = burst - 1; }
            else { memcpy(rxp + rx_len, pkts + pos, 2u + pl); rx_len += 2u + pl; }
            pos += 2u + pl;
        }
        ltp_rs_rx_stats_t rxs;
        t0 = logos_now_sec();
        size_t rl = ltp_rs_reassemble_frame(rxp, rx_len, (uint16_t)mtu, 8, (uint8_t)rs_m, rec, buf_cap, &rxs);
        t_rx += logos_now_sec() - t0;
        tot_healed += rxs.packets_recovered; tot_fb += plen;
        if (rxs.frame_complete && rl == plen && memcmp(rec, frm, plen) == 0) ok_f++;
    }
    printf("[logos-cli ltp-bench] RS(%d,8) MTU=%d Loss=%.1f%% Burst=%d -> %u/%u frames intact (%u pkts healed) | TX=%.1f MB/s RX=%.1f MB/s\n",
           8 + rs_m, mtu, loss_pct, burst, ok_f, fid, tot_healed,
           (t_tx > 0.0) ? ((double)tot_fb / 1048576.0) / t_tx : 0.0,
           (t_rx > 0.0) ? ((double)tot_fb / 1048576.0) / t_rx : 0.0);
    lgs_reader_close(&rd);
    free(frm); free(pkts); free(rxp); free(rec);
    return 0;
}

int main(int argc, char **argv) {
    logos_set_binary_stdio();
    if (argc < 2) {
        fprintf(stderr, "logos-cli (LOGOS v6.3 Pipeline + .lgs + LTP-RS)\nCommands: enc | dec | info | ltp-bench\n");
        return 1;
    }
    if (strcmp(argv[1], "enc") == 0)       return cmd_enc(argc, argv);
    if (strcmp(argv[1], "dec") == 0)       return cmd_dec(argc, argv);
    if (strcmp(argv[1], "info") == 0)      return cmd_info(argc, argv);
    if (strcmp(argv[1], "ltp-bench") == 0) return cmd_ltp_bench(argc, argv);
    fprintf(stderr, "Unknown command '%s'\n", argv[1]);
    return 1;
}
