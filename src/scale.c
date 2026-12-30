#include "scale.h"

#include <stdlib.h>
#include <string.h>

#include <libavutil/pixdesc.h>

#ifdef __ARM_NEON
#include <arm_neon.h>
#endif

bool scaler_supports(int pix_fmt) {
    const AVPixFmtDescriptor *d = av_pix_fmt_desc_get(pix_fmt);
    if (!d || (d->flags & (AV_PIX_FMT_FLAG_RGB | AV_PIX_FMT_FLAG_PAL | AV_PIX_FMT_FLAG_BITSTREAM |
                           AV_PIX_FMT_FLAG_HWACCEL | AV_PIX_FMT_FLAG_BE)))
        return false;
    const AVComponentDescriptor *y = &d->comp[0];
    return y->depth == 8 && y->plane == 0 && y->step == 1 && y->offset == 0 && y->shift == 0;
}

// Bilinear source position for each of dst outputs along one axis
// (pixel-center aligned). idx+1 is always a valid sample.
static void axis(int src, int dst, int16_t *idx, uint8_t *w) {
    for (int o = 0; o < dst; o++) {
        double s = (o + 0.5) * src / dst - 0.5;
        if (s < 0) s = 0;
        int i = (int)s;
        double f = s - i;
        if (i >= src - 1) { i = src > 1 ? src - 2 : 0; f = src > 1 ? 1.0 : 0.0; }
        idx[o] = (int16_t)i;
        w[o] = (uint8_t)(f * 255 + 0.5);
    }
}

Rect scaler_fit(const Canvas *c, double w, double h, int percent) {
    double k = c->w / w < c->h / h ? c->w / w : c->h / h;
    if (percent < 100) k *= percent / 100.0;
    int ow = (int)(w * k + 0.5), oh = (int)(h * k + 0.5);
    if (ow < 1) ow = 1;
    if (oh < 1) oh = 1;
    Rect r = { (c->w - ow) / 2, (c->h - oh) / 2, ow, oh };
    if (percent < 100) {
        // fb row = canvas x, fb column = canvas y bottom-up when rotated
        r.x &= ~31;
        if (c->rot) r.y = c->h - oh - ((c->h - oh - r.y) & ~31);
        else r.y &= ~31;
    }
    return r;
}

void scaler_free(Scaler *sc) {
    free(sc->oi); free(sc->ow); free(sc->ioff0); free(sc->ioff1); free(sc->iw);
    free(sc->cache[0]); free(sc->cache[1]);
    for (int i = 0; i < 8; i++) free(sc->thr[i]);
    memset(sc, 0, sizeof *sc);
}

bool scaler_setup(Scaler *sc, const Screen *s, const Canvas *c, Rect vr, int sw, int sh, int ls, bool limited) {
    if (sc->oi && sc->sw == sw && sc->sh == sh && sc->ls == ls && sc->limited == limited &&
        sc->rot == c->rot && sc->gray == opt.gray && !memcmp(&sc->vr, &vr, sizeof vr))
        return true;
    scaler_free(sc);
    sc->sw = sw; sc->sh = sh; sc->ls = ls; sc->limited = limited; sc->vr = vr;
    sc->rot = c->rot; sc->gray = opt.gray;
    // fb rect of vr (see canvas rotation in screen.c)
    Rect f = sc->fr = c->rot ? (Rect){ c->h - (vr.y + vr.h), vr.x, vr.h, vr.w } : vr;
    sc->nsrc = c->rot ? sw : sh;
    sc->tag[0] = sc->tag[1] = -1;

    int16_t *xi = malloc(sizeof *xi * (size_t)vr.w), *yi = malloc(sizeof *yi * (size_t)vr.h);
    uint8_t *xw = malloc((size_t)vr.w), *yw = malloc((size_t)vr.h);
    sc->oi = malloc(sizeof *sc->oi * (size_t)f.h);
    sc->ow = malloc((size_t)f.h);
    sc->ioff0 = malloc(sizeof *sc->ioff0 * (size_t)f.w);
    sc->ioff1 = malloc(sizeof *sc->ioff1 * (size_t)f.w);
    sc->iw = malloc((size_t)f.w);
    sc->cstep = (f.w + 15) & ~15;
    size_t csize = (size_t)sc->cstep * (c->rot ? SCALE_BLOCK : 1);
    sc->cache[0] = malloc(csize);
    sc->cache[1] = malloc(csize);
    bool ok = xi && yi && xw && yw && sc->oi && sc->ow && sc->ioff0 && sc->ioff1 && sc->iw &&
              sc->cache[0] && sc->cache[1];
    for (int r = 0; r < 8 && ok; r++) ok = (sc->thr[r] = malloc((size_t)f.w)) != NULL;
    if (ok) {
        axis(sw, vr.w, xi, xw);
        axis(sh, vr.h, yi, yw);
        if (c->rot) {
            // fb row = canvas x (source column); fb column runs canvas y bottom-up (source rows)
            memcpy(sc->oi, xi, sizeof *xi * (size_t)vr.w);
            memcpy(sc->ow, xw, (size_t)vr.w);
            for (int k = 0; k < vr.h; k++) {
                int j = yi[vr.h - 1 - k];
                sc->ioff0[k] = j * ls;
                sc->ioff1[k] = (j + 1 < sh ? j + 1 : j) * ls;
                sc->iw[k] = yw[vr.h - 1 - k];
            }
        } else {
            memcpy(sc->oi, yi, sizeof *yi * (size_t)vr.h);
            memcpy(sc->ow, yw, (size_t)vr.h);
            for (int k = 0; k < vr.w; k++) {
                sc->ioff0[k] = xi[k];
                sc->ioff1[k] = xi[k] + 1 < sw ? xi[k] + 1 : xi[k];
                sc->iw[k] = xw[k];
            }
        }
        for (int v = 0; v < 256; v++) {
            int r = limited ? ((v - 16) * 255 + 109) / 219 : v;
            sc->range[v] = (uint8_t)(r < 0 ? 0 : r > 255 ? 255 : r);
        }
        // Black/white: output is 255 where value > threshold. Derive the
        // thresholds from the screen's own dither LUT so both paths match.
        for (int r = 0; r < 8; r++) {
            for (int k = 0; k < f.w; k++) {
                const uint8_t *l = s->lut_video[r * 8 + ((f.x + k) & 7)];
                int t = 0;
                while (t < 256 && l[t] == 0) t++;
                sc->thr[r][k] = (uint8_t)(t - 1 < 0 ? 0 : t - 1);   // t-1 = last value that's black
            }
        }
    }
    free(xi); free(yi); free(xw); free(yw);
    if (!ok) scaler_free(sc);
    return ok;
}

// Pass 1, not rotated: scale source row `n` along the fb row direction into `out`.
static void scale_line(const Scaler *sc, const uint8_t *src, int n, uint8_t *restrict out) {
    const int32_t *o0 = sc->ioff0, *o1 = sc->ioff1;
    const uint8_t *w = sc->iw, *range = sc->range;
    const uint8_t *p = src + (size_t)n * sc->ls;
    for (int k = 0; k < sc->fr.w; k++)
        out[k] = range[(p[o0[k]] * (256 - w[k]) + p[o1[k]] * w[k] + 128) >> 8];
}

#ifdef __ARM_NEON
// 16 source columns at 8 fb columns: blend two source rows for each, then
// transpose, so the fb row direction becomes contiguous.
static inline __attribute__((always_inline))
void columns16(const uint8_t *restrict src, const int32_t *o0, const int32_t *o1, const uint8_t *w, bool limited,
               uint8_t *restrict out, int step) {
    uint8x16_t r[8];
    for (int i = 0; i < 8; i++) {
        r[i] = vld1q_u8(src + o0[i]);
        if (w[i]) {   // else 256 - w doesn't fit a byte
            uint8x16_t b = vld1q_u8(src + o1[i]);
            uint8x8_t w0 = vdup_n_u8((uint8_t)(256 - w[i])), w1 = vdup_n_u8(w[i]);
            uint16x8_t lo = vmlal_u8(vmull_u8(vget_low_u8(r[i]), w0), vget_low_u8(b), w1);
            uint16x8_t hi = vmlal_u8(vmull_u8(vget_high_u8(r[i]), w0), vget_high_u8(b), w1);
            r[i] = vcombine_u8(vrshrn_n_u16(lo, 8), vrshrn_n_u16(hi, 8));
        }
        if (limited) {
            // range[]: x = v - 16 in 0..219, then (x * 255 + 109) / 219
            // = x + (x * 36 + 109) / 219; the division is exact over that range
            uint8x16_t x = vminq_u8(vqsubq_u8(r[i], vdupq_n_u8(16)), vdupq_n_u8(219));
            uint8x8_t v36 = vdup_n_u8(36);
            uint16x8_t v109 = vdupq_n_u16(109);
            int16x8_t lo = vreinterpretq_s16_u16(vmlal_u8(v109, vget_low_u8(x), v36));
            int16x8_t hi = vreinterpretq_s16_u16(vmlal_u8(v109, vget_high_u8(x), v36));
            lo = vshrq_n_s16(vqdmulhq_n_s16(lo, 19152), 7);
            hi = vshrq_n_s16(vqdmulhq_n_s16(hi, 19152), 7);
            r[i] = vaddq_u8(x, vcombine_u8(vmovn_u16(vreinterpretq_u16_s16(lo)), vmovn_u16(vreinterpretq_u16_s16(hi))));
        }
    }
    uint8x16x2_t a0 = vtrnq_u8(r[0], r[1]), a1 = vtrnq_u8(r[2], r[3]);
    uint8x16x2_t a2 = vtrnq_u8(r[4], r[5]), a3 = vtrnq_u8(r[6], r[7]);
    uint16x8x2_t b0 = vtrnq_u16(vreinterpretq_u16_u8(a0.val[0]), vreinterpretq_u16_u8(a1.val[0]));
    uint16x8x2_t b1 = vtrnq_u16(vreinterpretq_u16_u8(a0.val[1]), vreinterpretq_u16_u8(a1.val[1]));
    uint16x8x2_t b2 = vtrnq_u16(vreinterpretq_u16_u8(a2.val[0]), vreinterpretq_u16_u8(a3.val[0]));
    uint16x8x2_t b3 = vtrnq_u16(vreinterpretq_u16_u8(a2.val[1]), vreinterpretq_u16_u8(a3.val[1]));
    uint32x4x2_t c0 = vtrnq_u32(vreinterpretq_u32_u16(b0.val[0]), vreinterpretq_u32_u16(b2.val[0]));
    uint32x4x2_t c1 = vtrnq_u32(vreinterpretq_u32_u16(b1.val[0]), vreinterpretq_u32_u16(b3.val[0]));
    uint32x4x2_t c2 = vtrnq_u32(vreinterpretq_u32_u16(b0.val[1]), vreinterpretq_u32_u16(b2.val[1]));
    uint32x4x2_t c3 = vtrnq_u32(vreinterpretq_u32_u16(b1.val[1]), vreinterpretq_u32_u16(b3.val[1]));
    const uint32x4_t col[8] = { c0.val[0], c1.val[0], c2.val[0], c3.val[0],
                                c0.val[1], c1.val[1], c2.val[1], c3.val[1] };
    for (int i = 0; i < 8; i++) {
        vst1_u8(out + i * step, vreinterpret_u8_u32(vget_low_u32(col[i])));
        vst1_u8(out + (i + 8) * step, vreinterpret_u8_u32(vget_high_u32(col[i])));
    }
}
#endif

// Pass 1, rotated: the same for source columns n0..n0+n-1 at once, column c
// going to out + c * cstep. Walking down one column at a time touches a new
// cache line for every pixel; a block of columns reads each one in full.
static void scale_columns(const Scaler *sc, const uint8_t *src, int n0, int n, uint8_t *restrict out) {
    const int step = sc->cstep;
    const uint8_t *range = sc->range;
    int k = 0, nv = 0;
#ifdef __ARM_NEON
    nv = n & ~15;   // whole groups of 16 columns; the rest below
    for (; k + 8 <= sc->fr.w; k += 8) {
        // The frame comes from memory (decoded ahead), each row a new cache line.
        for (int i = k + 16; i < k + 24 && i < sc->fr.w; i++)
            if (sc->ioff0[i] != sc->ioff0[i - 1]) __builtin_prefetch(src + n0 + sc->ioff0[i]);
        for (int c = 0; c < nv; c += 16) {
            const uint8_t *p = src + n0 + c;
            uint8_t *q = out + (size_t)c * step + k;
            if (sc->limited) columns16(p, sc->ioff0 + k, sc->ioff1 + k, sc->iw + k, true, q, step);
            else columns16(p, sc->ioff0 + k, sc->ioff1 + k, sc->iw + k, false, q, step);
        }
    }
#endif
    const int kv = k;
    for (k = 0; k < sc->fr.w; k++) {   // leftover columns, then leftover rows of the rest
        const uint8_t *a = src + n0 + sc->ioff0[k], *b = src + n0 + sc->ioff1[k];
        unsigned w = sc->iw[k];
        for (int c = k < kv ? nv : 0; c < n; c++)
            out[(size_t)c * step + k] = range[(a[c] * (256 - w) + b[c] * w + 128) >> 8];
    }
}

static const uint8_t *cached_line(Scaler *sc, const uint8_t *src, int n, int keep) {
    if (sc->rot) {
        // Rows need neighbouring columns only, so two alternating blocks do.
        int blk = n / SCALE_BLOCK, slot = blk & 1, n0 = blk * SCALE_BLOCK;
        if (sc->tag[slot] != blk) {
            int left = sc->nsrc - n0;
            scale_columns(sc, src, n0, left < SCALE_BLOCK ? left : SCALE_BLOCK, sc->cache[slot]);
            sc->tag[slot] = blk;
        }
        return sc->cache[slot] + (size_t)(n - n0) * sc->cstep;
    }
    if (sc->tag[0] == n) return sc->cache[0];
    if (sc->tag[1] == n) return sc->cache[1];
    int slot = sc->tag[0] == keep ? 1 : 0;   // don't evict the other line this row needs
    scale_line(sc, src, n, sc->cache[slot]);
    sc->tag[slot] = n;
    return sc->cache[slot];
}

void scaler_draw(Scaler *sc, Screen *s, const uint8_t *src, int ls) {
    (void)ls;   // baked into the tables by scaler_setup
    const Rect f = sc->fr;
    sc->tag[0] = sc->tag[1] = -1;   // new frame: cached lines are stale
    for (int k = 0; k < f.h; k++) {
        int i = sc->oi[k], i1 = i + 1 < sc->nsrc ? i + 1 : i;
        const uint8_t *restrict a = cached_line(sc, src, i, i1);
        const uint8_t *restrict b = cached_line(sc, src, i1, i);
        unsigned w = sc->ow[k], w0 = 256 - w;
        int fy = f.y + k;
        uint8_t *restrict dst = s->fb + (size_t)fy * s->stride + f.x;
        // Pass 2: blend + dither. Straight-line so it vectorizes.
        if (sc->raw) {
            for (int x = 0; x < f.w; x++)
                dst[x] = (uint8_t)((a[x] * w0 + b[x] * w + 128) >> 8);
        } else if (!sc->gray) {
            const uint8_t *restrict t = sc->thr[fy & 7];
            for (int x = 0; x < f.w; x++) {
                unsigned v = (a[x] * w0 + b[x] * w + 128) >> 8;
                dst[x] = v > t[x] ? 0xFF : 0x00;
            }
        } else {
            const uint8_t (*lut)[256] = (const uint8_t (*)[256])s->lut_video[(fy & 7) * 8];
            for (int x = 0; x < f.w; x++) {
                unsigned v = (a[x] * w0 + b[x] * w + 128) >> 8;
                dst[x] = lut[(f.x + x) & 7][v];
            }
        }
    }
}

void scaler_rows(Scaler *sc, const uint8_t *src, ScalerRows *put, void *arg) {
    const Rect f = sc->fr;
    sc->tag[0] = sc->tag[1] = -1;   // new frame: cached lines are stale
    for (int k = 0, n; k < f.h; k += n) {
        int i = sc->oi[k], i1 = i + 1 < sc->nsrc ? i + 1 : i;
        for (n = 1; k + n < f.h && sc->oi[k + n] == i; n++) ;
        const uint8_t *a = cached_line(sc, src, i, i1);
        const uint8_t *b = cached_line(sc, src, i1, i);
        put(arg, f.y + k, n, a, b, sc->ow + k);
    }
}

// Any other strength. Plain C that the compiler vectorizes; 16 bits suffice:
// |4c - neighbours| <= 1020, times 32 is 32640.
static void sharpen_row(uint8_t *restrict dst, const uint8_t *restrict src, int w, int ls, int amount) {
    const uint8_t *u = src - ls, *d = src + ls;
    const int16_t k = (int16_t)amount;
    for (int x = 1; x < w - 1; x++) {
        int16_t e = (int16_t)((int16_t)(4 * src[x] - src[x - 1] - src[x + 1] - u[x] - d[x]) * k);
        int16_t v = (int16_t)(src[x] + ((e + 32) >> 6));
        dst[x] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
    }
}

void scaler_sharpen(uint8_t *dst, const uint8_t *src, int w, int h, int ls, int amount) {
    for (int y = 0; y < h; y++, src += ls, dst += ls) {
        if (!y || y == h - 1 || w < 3) {
            memcpy(dst, src, (size_t)w);
            continue;
        }
        int x = 1;
        dst[0] = src[0];
        dst[w - 1] = src[w - 1];
        if (amount != 16) {
            sharpen_row(dst, src, w, ls, amount);
            continue;
        }
#ifdef __ARM_NEON
        for (; x + 16 < w; x += 16) {
            __builtin_prefetch(src + x + 2 * ls + 32);
            uint8x16_t c = vld1q_u8(src + x), l = vld1q_u8(src + x - 1), r = vld1q_u8(src + x + 1);
            uint8x16_t u = vld1q_u8(src + x - ls), d = vld1q_u8(src + x + ls);
            uint16x8_t n0 = vaddq_u16(vaddl_u8(vget_low_u8(l), vget_low_u8(r)), vaddl_u8(vget_low_u8(u), vget_low_u8(d)));
            uint16x8_t n1 = vaddq_u16(vaddl_u8(vget_high_u8(l), vget_high_u8(r)), vaddl_u8(vget_high_u8(u), vget_high_u8(d)));
            int16x8_t s0 = vreinterpretq_s16_u16(vsubq_u16(vshll_n_u8(vget_low_u8(c), 3), n0));
            int16x8_t s1 = vreinterpretq_s16_u16(vsubq_u16(vshll_n_u8(vget_high_u8(c), 3), n1));
            vst1q_u8(dst + x, vcombine_u8(vqrshrun_n_s16(s0, 2), vqrshrun_n_s16(s1, 2)));
        }
#endif
        for (; x < w - 1; x++) {
            int v = (8 * src[x] - src[x - 1] - src[x + 1] - src[x - ls] - src[x + ls] + 2) >> 2;
            dst[x] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
        }
    }
}
