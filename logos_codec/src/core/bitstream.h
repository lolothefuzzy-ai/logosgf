#ifndef LOGOS_CORE_BITSTREAM_H
#define LOGOS_CORE_BITSTREAM_H

#include "compat.h"
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>

/* ============================================================================
 * Unified Little-Endian Load/Store & Bounds-Checked 64-Bit CLZ Bitstream
 * ============================================================================ */

static inline void logos_put_u16le(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)(v >> 8);
}

static inline uint16_t logos_get_u16le(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static inline void logos_put_u32le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static inline uint32_t logos_get_u32le(const uint8_t *p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static inline void logos_put_u64le(uint8_t *p, uint64_t v) {
    logos_put_u32le(p, (uint32_t)(v & 0xFFFFFFFFu));
    logos_put_u32le(p + 4, (uint32_t)(v >> 32));
}

static inline uint64_t logos_get_u64le(const uint8_t *p) {
    return (uint64_t)logos_get_u32le(p) | ((uint64_t)logos_get_u32le(p + 4) << 32);
}

/* ---- Bounds-Checked 64-Bit Bitstream Writer ---- */
typedef struct {
    uint8_t *buf;
    size_t   pos;
    size_t   cap;
    uint64_t acc;
    int      nbits;
    bool     overflow;
} logos_bw_t;

static inline void logos_bw_init(logos_bw_t *bw, uint8_t *buf, size_t cap) {
    bw->buf      = buf;
    bw->pos      = 0;
    bw->cap      = cap;
    bw->acc      = 0;
    bw->nbits    = 0;
    bw->overflow = false;
}

static inline void logos_bw_drain(logos_bw_t *bw) {
    while (bw->nbits >= 32) {
        bw->nbits -= 32;
        if (bw->pos + 4u > bw->cap) {
            bw->overflow = true;
            return;
        }
        uint32_t be = logos_bswap32((uint32_t)(bw->acc >> bw->nbits));
        memcpy(bw->buf + bw->pos, &be, 4u);
        bw->pos += 4u;
    }
}

static inline void logos_bw_put(logos_bw_t *bw, uint32_t val, int n) {
    if (n <= 0) return;
    uint64_t mask = (n >= 32) ? 0xFFFFFFFFULL : ((1ULL << n) - 1ULL);
    bw->acc = (bw->acc << n) | ((uint64_t)val & mask);
    bw->nbits += n;
    if (bw->nbits >= 32) logos_bw_drain(bw);
}

/* Fast masked put when caller guarantees 1 <= n <= 24 and val already fits in n bits */
static inline void logos_bw_put_raw(logos_bw_t *bw, uint32_t val, int n) {
    bw->acc = (bw->acc << n) | (uint64_t)val;
    bw->nbits += n;
    if (bw->nbits >= 32) logos_bw_drain(bw);
}

/* Capped Rice-k writer (q < 15 emits q ones + 0 + k rem bits; q >= 15 emits 15 ones + 8 raw bits) */
static inline void logos_bw_put_rice(logos_bw_t *bw, uint8_t sym, int k) {
    uint32_t q = (uint32_t)sym >> k;
    if (q < 15u) {
        uint32_t unary = ((1u << q) - 1u) << 1; /* q ones followed by 0 */
        logos_bw_put(bw, unary, (int)q + 1);
        if (k > 0) logos_bw_put(bw, (uint32_t)sym & ((1u << k) - 1u), k);
    } else {
        logos_bw_put(bw, 0x7FFFu, 15);
        logos_bw_put(bw, sym, 8);
    }
}

static inline size_t logos_bw_flush(logos_bw_t *bw) {
    while (bw->nbits >= 8) {
        bw->nbits -= 8;
        if (bw->pos < bw->cap) bw->buf[bw->pos++] = (uint8_t)((bw->acc >> bw->nbits) & 0xFFu);
        else bw->overflow = true;
    }
    if (bw->nbits > 0) {
        if (bw->pos < bw->cap) bw->buf[bw->pos++] = (uint8_t)((bw->acc << (8 - bw->nbits)) & 0xFFu);
        else bw->overflow = true;
        bw->nbits = 0;
    }
    bw->acc = 0;
    return bw->pos;
}

/* ---- Bounds-Checked 64-Bit CLZ Bitstream Reader ---- */
typedef struct {
    const uint8_t *ptr;
    const uint8_t *end;
    uint64_t       bits;
    int            avail;
    bool           underflow;
} logos_br_t;

static inline void logos_br_refill(logos_br_t *br) {
    if (br->avail <= 56 && br->ptr + 8 <= br->end) {
        uint64_t w;
        memcpy(&w, br->ptr, 8u);
        w = logos_bswap64(w);
        if (br->avail == 0) {
            br->bits  = w;
            br->ptr  += 8;
            br->avail = 64;
        } else {
            int bytes = (64 - br->avail) >> 3; /* 1..7 */
            int drop  = 64 - (bytes << 3);     /* 8..56 */
            br->bits |= (w >> drop) << (drop - br->avail);
            br->ptr  += bytes;
            br->avail += bytes << 3;
        }
        return;
    }
    while (br->avail <= 56 && br->ptr < br->end) {
        br->bits |= ((uint64_t)(*br->ptr++)) << (56 - br->avail);
        br->avail += 8;
    }
}

static inline void logos_br_init(logos_br_t *br, const uint8_t *buf, size_t len) {
    br->ptr       = buf;
    br->end       = buf + len;
    br->bits      = 0;
    br->avail     = 0;
    br->underflow = false;
    logos_br_refill(br);
}

static inline uint32_t logos_br_get(logos_br_t *br, int n) {
    if (n <= 0) return 0;
    if (br->avail < n) logos_br_refill(br);
    if (br->avail < n) {
        br->underflow = true;
        return 0;
    }
    uint32_t v = (uint32_t)(br->bits >> (64 - n));
    br->bits <<= n;
    br->avail -= n;
    return v;
}

static inline uint32_t logos_br_unary15(logos_br_t *br) {
    if (br->avail < 16) logos_br_refill(br);
    if (br->avail == 0) {
        br->underflow = true;
        return 0;
    }
    uint64_t inv = ~br->bits;
    int q = logos_clz64(inv);
    if (q < 15) {
        int need = q + 1;
        if (need > br->avail) {
            br->underflow = true;
            return 0;
        }
        br->bits <<= need;
        br->avail -= need;
        return (uint32_t)q;
    }
    if (15 > br->avail) {
        br->underflow = true;
        return 0;
    }
    br->bits <<= 15;
    br->avail -= 15;
    return 15u;
}

static inline uint8_t logos_br_get_rice(logos_br_t *br, int k) {
    uint32_t q = logos_br_unary15(br);
    if (q < 15u) {
        uint32_t rem = (k > 0) ? logos_br_get(br, k) : 0u;
        return (uint8_t)((q << k) | rem);
    }
    return (uint8_t)logos_br_get(br, 8);
}

#endif /* LOGOS_CORE_BITSTREAM_H */
