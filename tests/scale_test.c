// Host-side test for src/scale.c: compares the fused scaler against a
// reference bilinear scaler, checks nothing is drawn outside the video rect,
// and that the black/white path matches the screen dither LUT exactly.
// Run with tests/run-host-tests.sh
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "scale.h"
#include <libavutil/pixdesc.h>
Options opt;
void canvas_init(Canvas *c, const Screen *s, uint8_t *buf, bool rot) { c->px = buf; c->rot = rot; c->w = (int)(rot ? s->h : s->w); c->h = (int)(rot ? s->w : s->h); }
const AVPixFmtDescriptor *av_pix_fmt_desc_get(enum AVPixelFormat f) { (void)f; return NULL; }
// Reference: bilinear sample of src at canvas-rect pixel (vx,vy), same conventions.
static double ref(const uint8_t *src, int ls, int sw, int sh, int dw, int dh, int vx, int vy, int lim) {
    double sx = (vx + 0.5) * sw / dw - 0.5, sy = (vy + 0.5) * sh / dh - 0.5;
    if (sx < 0) sx = 0; if (sy < 0) sy = 0;
    if (sx > sw - 1) sx = sw - 1; if (sy > sh - 1) sy = sh - 1;
    int x0 = (int)sx, y0 = (int)sy, x1 = x0 + 1 < sw ? x0 + 1 : x0, y1 = y0 + 1 < sh ? y0 + 1 : y0;
    double fx = sx - x0, fy = sy - y0;
    double v = (src[y0*ls+x0]*(1-fx) + src[y0*ls+x1]*fx)*(1-fy) + (src[y1*ls+x0]*(1-fx) + src[y1*ls+x1]*fx)*fy;
    return lim ? (v - 16) * 255 / 219 : v;
}
typedef struct { uint8_t *fb; int stride, last, bad; Rect f; } Rows;
static void put(void *arg, int y, int n, const uint8_t *a, const uint8_t *b, const uint8_t *w) {
    Rows *r = arg;
    if (n < 1 || y != r->last || y + n > r->f.y + r->f.h) r->bad++;   // in order, no gaps
    r->last = y + n;
    for (int i = 0; i < n; i++) for (int x = 0; x < r->f.w; x++)
        if (((a[x] * (256 - w[i]) + b[x] * w[i] + 128) >> 8) != r->fb[(size_t)(y + i) * r->stride + r->f.x + x]) r->bad++;
}
// Against the plain formula; the vector code on ARM must agree everywhere.
static int test_sharpen(void) {
    int bad = 0;
    for (int t = 0; t < 32 * 60; t++) {
        int k = t % 32 + 1;
        int w = 1 + rand() % 90, h = 1 + rand() % 9, ls = w + rand() % 20;
        uint8_t *a = malloc((size_t)(ls * h)), *b = malloc((size_t)(ls * h));
        for (int i = 0; i < ls * h; i++) a[i] = (uint8_t)(t & 32 ? rand() : (rand() & 1) * 255), b[i] = 7;
        scaler_sharpen(b, a, w, h, ls, k);
        for (int y = 0; y < h; y++)
            for (int x = 0; x < ls; x++) {
                const uint8_t *p = a + y * ls + x;
                int e = *p;
                if (x >= w) { bad += b[y * ls + x] != 7 && y == h - 1; continue; }
                if (x && y && x < w - 1 && y < h - 1) e = p[0] + (int)floor(((4 * p[0] - p[-1] - p[1] - p[-ls] - p[ls]) * k + 32) / 64.0);
                bad += b[y * ls + x] != (e < 0 ? 0 : e > 255 ? 255 : e);
            }
        free(a); free(b);
    }
    printf("sharpen: %d wrong\n", bad);
    return bad;
}

static int test_fit(void) {
    static const double pic[][2] = { {640, 360}, {640, 480}, {360, 640}, {1920, 800}, {1, 1}, {3000, 2} };
    Screen s = {0}; s.w = 1072; s.h = 1448; s.stride = 1088; s.bpp = 8;
    int bad = 0;
    for (int i = 0; i < 6; i++) for (int rot = 0; rot < 2; rot++) for (int p = 50; p <= 100; p++) {
        Canvas c; canvas_init(&c, &s, NULL, rot);
        Rect full = scaler_fit(&c, pic[i][0], pic[i][1], 100), r = scaler_fit(&c, pic[i][0], pic[i][1], p);
        int fx = rot ? c.h - (r.y + r.h) : r.x, fy = rot ? r.x : r.y;
        bad += r.x < 0 || r.y < 0 || r.w < 1 || r.h < 1 || r.x + r.w > c.w || r.y + r.h > c.h;
        bad += abs(r.w * 100 - full.w * p) > 100 || abs(r.h * 100 - full.h * p) > 100;
        if (p < 100) bad += fx % 32 || fy % 32;
        else bad += r.x != (c.w - r.w) / 2 || r.y != (c.h - r.h) / 2;
        if (i == 0 && rot && (p == 90 || p == 100))
            printf("16:9 at %d%%: %dx%d at fb %d,%d\n", p, r.h, r.w, fx, fy);
    }
    printf("picture sizes: %d bad\n", bad);
    return bad;
}

int main(void) {
    if (test_sharpen() || test_fit()) return 1;
    int W = 1072, H = 1448, worst = 0, fail = 0;
    int cases[][2] = { {480, 360}, {1920, 1080}, {640, 480}, {1, 1}, {7, 3} };
    for (int ci = 0; ci < 5; ci++) for (int rot = 0; rot < 2; rot++) for (int lim = 0; lim < 2; lim++) {
        int sw = cases[ci][0], sh = cases[ci][1], ls = sw + 13;
        uint8_t *src = malloc((size_t)ls * sh);
        for (int y = 0; y < sh; y++) for (int x = 0; x < ls; x++) src[y*ls+x] = (uint8_t)(lim ? 16 + (x*7 + y*13 + (x*y)%31) % 220 : (x*7 + y*13 + (x*y)%31) % 256);
        Screen s = {0}; s.w = W; s.h = H; s.stride = W + 16; s.bpp = 8;
        s.fb = calloc((size_t)s.stride * H, 1);
        for (int b = 0; b < 64; b++) for (int v = 0; v < 256; v++) s.lut_video[b][v] = (uint8_t)v;   // no dither
        Canvas c; canvas_init(&c, &s, NULL, rot);
        Rect vr = { 37, 21, c.w - 80, c.h - 50 };
        Scaler sc = {0};
        opt.gray = true;   // identity LUT -> raw scaled values
        if (!scaler_setup(&sc, &s, &c, vr, sw, sh, ls, lim)) { puts("setup failed"); return 1; }
        scaler_draw(&sc, &s, src, ls);
        // black/white path must equal the screen's bw dither LUT applied to those values
        uint8_t *gray = malloc((size_t)s.stride * H); memcpy(gray, s.fb, (size_t)s.stride * H);
        Screen bw = s; bw.fb = calloc((size_t)s.stride * H, 1);
        for (int b = 0; b < 64; b++) for (int x = 0; x < 256; x++) bw.lut_video[b][x] = x > ((b*37)%64) * 4 + 2 ? 255 : 0;
        Scaler sb = {0}; opt.gray = false;
        if (!scaler_setup(&sb, &bw, &c, vr, sw, sh, ls, lim)) { puts("setup failed"); return 1; }
        scaler_draw(&sb, &bw, src, ls);
        int bwbad = 0;
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
            size_t o = (size_t)y * s.stride + x;
            bool inside = x >= sb.fr.x && x < sb.fr.x + sb.fr.w && y >= sb.fr.y && y < sb.fr.y + sb.fr.h;
            uint8_t want = inside ? bw.lut_video[(y & 7) * 8 + (x & 7)][gray[o]] : 0;
            if (bw.fb[o] != want) bwbad++;
        }
        scaler_free(&sb); free(bw.fb); free(gray);
        int err = 0;
        for (int vy = 0; vy < vr.h; vy++) for (int vx = 0; vx < vr.w; vx++) {
            int lx = vr.x + vx, ly = vr.y + vy, fx = rot ? c.h - 1 - ly : lx, fy = rot ? lx : ly;
            double r = ref(src, ls, sw, sh, vr.w, vr.h, vx, vy, lim);
            r = r < 0 ? 0 : r > 255 ? 255 : r;
            int d = abs((int)s.fb[(size_t)fy * s.stride + fx] - (int)lround(r));
            if (d > err) err = d;
        }
        // nothing outside the fb rect may be touched
        int stray = 0;
        Rect f = sc.fr;
        for (int y = 0; y < H; y++) for (int x = 0; x < (int)s.stride; x++)
            if ((x < f.x || x >= f.x + f.w || y < f.y || y >= f.y + f.h) && s.fb[(size_t)y*s.stride+x]) stray++;
        printf("%4dx%-4d rot=%d limited=%d  max err %d  stray %d  bw mismatches %d\n", sw, sh, rot, lim, err, stray, bwbad);
        if (err > worst) worst = err;
        if (err > 3 || stray || bwbad) fail = 1;
        sc.raw = true;
        scaler_draw(&sc, &s, src, ls);
        Rows rows = { s.fb, (int)s.stride, f.y, 0, f };
        scaler_rows(&sc, src, put, &rows);
        if (rows.bad || rows.last != f.y + f.h) { printf("  rows differ: %d\n", rows.bad); fail = 1; }
        scaler_free(&sc); free(src); free(s.fb);
    }
    printf(fail ? "FAIL\n" : "PASS (worst error %d/255)\n", worst);
    return fail;
}
