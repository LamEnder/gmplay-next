// clock_smooth() against the clocks audio_clock() feeds it.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "../src/smooth.h"

static int bad;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); bad++; } } while (0)

// A clock that moves only every `step` secs, read at irregular times.
static void steps(double step) {
    Smooth s = {0};
    double t = 1000, last = 0, off = 0, uneven = 0;
    int n = 0;
    srand(1);
    while (t < 1060) {
        double dt = 0.001 + rand() % 30 / 1000.0;
        t += dt;
        double raw = floor((t - 1000) / step) * step, c = clock_smooth(&s, raw, t, 0.25);
        if (t > 1010) {
            CHECK(c > last);
            if (fabs(c - last - dt) > uneven) uneven = fabs(c - last - dt);
            off += c - raw;
            n++;
        }
        last = c;
    }
    off /= n;
    printf("clock in %.0f ms steps: at most %.2f ms uneven, %.2f ms off on average\n", step * 1000, uneven * 1000,
           fabs(off) * 1000);
    CHECK(uneven < 0.0025);
    CHECK(fabs(off) < 0.003);   // same average as the raw clock: sound sync stays
}

// Playback starts: the queues (0.97 s) take `fill` secs to fill, then sound is
// written in steps. The clock must run evenly from the first moment.
static void start(double fill) {
    Smooth s = {0};
    bool filled = false;
    double last = 0, uneven = 0;
    for (double t = 0.01; t < 10; t += 0.01) {
        double written = t < fill ? 0.97 * t / fill : 0.97 + floor(t / 0.0232) * 0.0232;
        double c = clock_smooth(&s, sound_played(t, written - 0.97, false, &filled), 100 + t, 0.25);
        if (t > 0.015 && fabs(c - last - 0.01) > uneven) uneven = fabs(c - last - 0.01);
        last = c;
    }
    printf("start, queues full after %.1f s: at most %.2f ms uneven, %d jumps\n", fill, uneven * 1000, s.jumps);
    CHECK(filled && s.jumps == 0 && uneven < 0.0025);
}

int main(void) {
    double all[] = { 0.0001, 0.0232, 0.0464, 0.0929, 0.120 };
    for (int i = 0; i < 5; i++) steps(all[i]);

    start(0.1); start(0.5); start(1.0); start(1.8);
    bool filled = false;    // an underrun later on, and sound that never gets going
    CHECK(sound_played(1, 0.2, false, &filled) == 1 && !filled);
    CHECK(sound_played(1.5, 1.6, false, &filled) == 1.5 && filled);
    CHECK(sound_played(5, 3, false, &filled) == 3);
    CHECK(sound_played(5, 3, true, &filled) == 5);
    filled = false;
    CHECK(sound_played(2.5, -0.5, false, &filled) == 0 && filled);

    Smooth s = {0};
    double t = 50;
    for (int i = 0; i < 1000; i++, t += 0.01) clock_smooth(&s, t - 50, t, 0.25);
    CHECK(fabs(s.c - (t - 0.01 - 50)) < 1e-6);
    double hold = t - 50;                       // sound stalls: held back within about 0.25 s
    for (int i = 0; i < 100; i++, t += 0.01) clock_smooth(&s, hold, t, 0.25);
    CHECK(s.c - hold <= 0.251);
    Smooth g = {0};                             // the sound starts 0.4 s late: glide
    for (double x = 0, last = -1; x < 6; x += 0.01) {
        double c = clock_smooth(&g, x < 1 ? x : x - 0.4, 9 + x, 0.6);
        CHECK(c > last);
        last = c;
    }
    CHECK(g.jumps == 0 && fabs(g.c - 5.59) < 0.05);
    CHECK(clock_smooth(&s, 500, t, 0.25) == 500);     // jump forward
    CHECK(clock_smooth(&s, 3, t + 0.01, 0.25) == 3);  // and back
    s.t = 0;
    CHECK(clock_smooth(&s, 3.1, t + 0.02, 0.25) == 3.1);
    puts(bad ? "clock: FAILED" : "clock: PASS");
    return bad != 0;
}
