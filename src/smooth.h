#pragma once
#include <stdbool.h>

// Evens out a clock that moves in jumps: runs at wall-clock speed and drifts
// toward the raw one over about 2 s, so on average both agree. Jumps of more
// than `most` secs (underrun) are followed at once. t = 0: start afresh.
typedef struct {
    double t, c;          // wall time and value at the last call
    double sum, max;      // distance to the raw clock, for the log
    long n;
    int jumps;            // how often it had to follow at once
} Smooth;

// Seconds of sound played: the time since it started, but no more than what has
// been written minus what is still queued (`queued_out`), which catches
// underruns. That limit means nothing while the queues fill for the first
// time (*filled false): it would hold the clock at 0 and then let it leap.
static inline double sound_played(double elapsed, double queued_out, bool eof, bool *filled) {
    if (queued_out >= elapsed || elapsed > 2) *filled = true;
    double p = eof || !*filled || elapsed < queued_out ? elapsed : queued_out;
    return p < 0 ? 0 : p;
}

static inline double clock_smooth(Smooth *s, double raw, double now, double most) {
    double dt = now - s->t, c = s->c + dt, off = raw - c;
    if (s->t <= 0 || dt < 0 || off > most || off < -most) {
        s->jumps += s->t > 0;
        c = raw;
    } else {
        c += off * dt / (2 + dt);
        off = off < 0 ? -off : off;
        s->sum += off;
        s->n++;
        if (off > s->max) s->max = off;
    }
    s->t = now;
    return s->c = c;
}
