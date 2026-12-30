#include "kdcout.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef HAVE_KDC
#include "kdc.h"

struct KdcOut {
    kdc_t *k;
    bool rows;
    uint8_t *sharp;             // sharpened copy of the source picture
    size_t nsharp;
    double draw;            // usual drawing time, seconds (running average)
    double worst;           // most a frame came later than that
    int frames, uneven;
};

KdcOut *kdcout_open(const Screen *s, const char *preset, bool gray, bool verbose) {
    kdc_config_t c;
    kdc_config_default(&c);
    char err[200];
    // "a2" / "split": overlapped black/white updates, no preset file.
    bool split = preset && !strcmp(preset, "split");
    bool plain = preset && !strcmp(preset, "a2-plain");   // without the black repaint
    bool a2 = plain || (preset && !strcmp(preset, "a2"));
    bool stream = split || a2;
    if (preset && !stream && kdc_config_load_doses(&c, preset, err, sizeof err) < 0) {
        fprintf(stderr, "gmplay: kdc preset: %s\n", err);
        return NULL;
    }
    c.mode = stream ? KDC_MODE_STREAM : gray ? KDC_MODE_GRAY4 : KDC_MODE_DITHER;
    c.stream_split = split;
    c.stream_hold_ms = stream ? -1 : 0;   // skip changes too brief to show, see kdcout_lead
    c.stream_repaint_ms = a2 && !plain ? 2500 : 0;   // even out outlines left in black
    if (stream && gray) fprintf(stderr, "gmplay: kdc %s is black/white only, ignoring -g\n", preset);
    c.stream_fine_dither = opt.picture == 2;
    c.stream_tone = (opt.depth ? opt.depth : opt.picture == 2 ? 125 : 100) / 100.0;
    c.stream_warm_c = a2 ? opt.warm : 0;
    c.gray_dither = 1;          // video: dither between the 4 shades
    c.verbose = verbose;
    kdc_t *k = NULL;
    int r = kdc_open(&k, &c);
    if (r != KDC_OK) {
        fprintf(stderr, "gmplay: kdc unavailable (%d): %s; using FBInk\n", r, k ? kdc_last_error(k) : "");
        kdc_close(k);
        return NULL;
    }
    if (kdc_width(k) != (int)s->w || kdc_height(k) != (int)s->h) {
        fprintf(stderr, "gmplay: kdc screen %dx%d != fb %ux%u; using FBInk\n",
                kdc_width(k), kdc_height(k), s->w, s->h);
        kdc_close(k);
        return NULL;
    }
    KdcOut *o = calloc(1, sizeof *o);
    if (!o) { kdc_close(k); return NULL; }
    o->k = k;
    o->rows = stream;
    return o;
}

void kdcout_crash(void) { kdc_crash_restore(); }

void kdcout_close(KdcOut *o, bool verbose) {
    if (!o) return;
    kdc_flush(o->k, 3000);
    if (verbose) {
        kdc_stats_t st;
        kdc_get_stats(o->k, &st);
        fprintf(stderr, "gmplay: kdc: %llu scans, %llu updates (%llu long), frames in %llu, dropped %llu, "
                        "scan %.1f ms, plan %.2f ms, %d C, errors %llu\n",
                (unsigned long long)st.scans, (unsigned long long)st.updates,
                (unsigned long long)st.long_updates, (unsigned long long)st.frames_in,
                (unsigned long long)st.frames_dropped, st.avg_scan_ms, st.avg_plan_ms,
                st.temperature_c, (unsigned long long)st.submit_errors);
        if (st.stream_pieces)   // overlapped mode
            fprintf(stderr, "gmplay: kdc: overlapped, up to %d updates at once, %d piece(s) per change, "
                            "%llu scans in pieces, %llu black repaints\n",
                    st.max_inflight, st.stream_pieces, (unsigned long long)st.piece_scans,
                    (unsigned long long)st.repaints);
        if (*kdc_last_error(o->k)) fprintf(stderr, "gmplay: kdc: %s\n", kdc_last_error(o->k));
    }
    else {
        kdc_stats_t st;
        kdc_get_stats(o->k, &st);
        if (st.stream_pieces)
            fprintf(stderr, "gmplay: kdc: %llu updates, %llu black repaints, %d C, driven as at %d C (%d steps)\n",
                    (unsigned long long)st.updates, (unsigned long long)st.repaints, st.temperature_c,
                    st.drive_temperature_c, st.pulse_frames);
    }
    // What the panel made of the frames; "dropped" in the player's own line
    // only counts those that never got here.
    if (o->rows) {
        kdc_stats_t st;
        kdc_get_stats(o->k, &st);
        fprintf(stderr, "gmplay: panel: %llu frames due, %llu shown (%llu late), %llu unchanged, %llu merged into the next, "
                        "start %.0f ms (max %.0f)\n",
                (unsigned long long)st.frames_due, (unsigned long long)st.frames_shown, (unsigned long long)st.frames_late,
                (unsigned long long)st.frames_same, (unsigned long long)st.frames_merged, st.avg_show_ms, st.max_show_ms);
        fprintf(stderr, "gmplay: panel: %llu of the merged blocked, %llu left-over steps; start = %.1f to plan + %.1f planning "
                        "+ %.1f waiting + %.1f sending + %.1f driver ms; completion waits %.1f ms (max %.0f)\n",
                (unsigned long long)st.frames_blocked, (unsigned long long)st.steps_rest, st.show_part_ms[0], st.show_part_ms[1],
                st.show_part_ms[2], st.show_part_ms[3], st.show_part_ms[4], st.avg_done_wait_ms, st.max_done_wait_ms);
    }
    if (o->rows)
        fprintf(stderr, "gmplay: draw: %d frames, %.1f ms on average, %d handed over more than 8 ms late (max %.0f)\n",
                o->frames, o->draw * 1000, o->uneven, o->worst * 1000);
    kdc_close(o->k);   // closing refresh leaves the EPDC consistent for FBInk
    free(o->sharp);
    free(o);
}

uint8_t *kdcout_begin(KdcOut *o, int *stride) {
    *stride = kdc_width(o->k);
    return kdc_frame_begin(o->k, 0);
}

bool kdcout_rows(const KdcOut *o) { return o->rows; }

static void put_rows(void *arg, int y, int n, const uint8_t *a, const uint8_t *b, const uint8_t *w) {
    kdc_rows_put(arg, y, n, a, b, w);
}

void kdcout_draw(KdcOut *o, Scaler *sc, const uint8_t *src, bool limited) {
    kdc_rect_t r = { sc->fr.x, sc->fr.y, sc->fr.w, sc->fr.h };
    size_t n = (size_t)sc->ls * (size_t)sc->sh;
    int percent = opt.sharp >= 0 ? opt.sharp : opt.picture == 2 ? 200 : opt.picture ? 100 : 0, amount = (percent * 16 + 50) / 100;
    if (amount && o->nsharp < n) {
        free(o->sharp);
        o->sharp = malloc(n);
        o->nsharp = o->sharp ? n : 0;
    }
    if (amount && o->sharp) {
        scaler_sharpen(o->sharp, src, sc->sw, sc->sh, sc->ls, amount);
        src = o->sharp;
    }
    if (kdc_rows_begin(o->k, &r, limited) == KDC_OK) scaler_rows(sc, src, put_rows, o->k);
}

void kdcout_publish(KdcOut *o, Rect r, double late, double draw) {
    kdc_rect_t d = { r.x, r.y, r.w, r.h };
    o->draw = o->frames ? o->draw + (draw - o->draw) / 32 : draw;
    double off = late - o->draw;
    o->frames++;
    o->uneven += off > 0.008;
    if (off > o->worst) o->worst = off;
    kdc_frame_publish_late(o->k, &d, 1, off * 1000);
}

double kdcout_slack(KdcOut *o) { return kdc_slack_ms(o->k) / 1000; }

void kdcout_clean(KdcOut *o) { kdc_clean(o->k); }

void kdcout_skip(KdcOut *o) { kdc_skip(o->k); }

void kdcout_why(KdcOut *o, double *busy_ms, double *worst_ms, int *updates) { kdc_busy(o->k, busy_ms, worst_ms, updates); }

bool kdcout_busy(KdcOut *o) { return kdc_frame_pending(o->k) != 0; }

double kdcout_lead(KdcOut *o, double frame_secs) { return kdc_lead_ms(o->k, frame_secs * 1000) / 1000; }

#else   // built without kdc

KdcOut *kdcout_open(const Screen *s, const char *preset, bool gray, bool verbose) {
    (void)s; (void)preset; (void)gray; (void)verbose;
    fprintf(stderr, "gmplay: built without kdc (meson -Dkdc_dir=...); using FBInk\n");
    return NULL;
}
void kdcout_close(KdcOut *o, bool verbose) { (void)o; (void)verbose; }
void kdcout_crash(void) {}
uint8_t *kdcout_begin(KdcOut *o, int *stride) { (void)o; *stride = 0; return NULL; }
bool kdcout_rows(const KdcOut *o) { (void)o; return false; }
void kdcout_draw(KdcOut *o, Scaler *sc, const uint8_t *src, bool limited) { (void)o; (void)sc; (void)src; (void)limited; }
void kdcout_publish(KdcOut *o, Rect r, double late, double draw) { (void)o; (void)r; (void)late; (void)draw; }
double kdcout_slack(KdcOut *o) { (void)o; return 0; }
void kdcout_clean(KdcOut *o) { (void)o; }
void kdcout_skip(KdcOut *o) { (void)o; }
void kdcout_why(KdcOut *o, double *busy_ms, double *worst_ms, int *updates) { (void)o; *busy_ms = *worst_ms = 0; *updates = 0; }
bool kdcout_busy(KdcOut *o) { (void)o; return false; }
double kdcout_lead(KdcOut *o, double frame_secs) { (void)o; (void)frame_secs; return 0; }

#endif
