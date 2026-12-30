//====================================================
// gmplay 2.0 - e-ink video player for Kindle
// Based on gmplay 1.5a, Copyright (C) 2012 by geekmaster, MIT license:
// http://www.opensource.org/licenses/mit-license.php
//----------------------------------------------------
// Plays common video files (mp4, mkv, webm, avi, ...) via FFmpeg and legacy
// .gmv streams, with a file browser and a tap-to-pause control overlay.
// Screen refreshes go through FBInk so i.MX and MTK Kindles both work.
// Audio goes to the Kindle's mixer (Bluetooth headphones) via mixersink.
//----------------------------------------------------
#include <dirent.h>
#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <libavutil/log.h>

#include "browser.h"
#include "input.h"
#include "kdcout.h"
#include "player.h"
#include "sys.h"
#include "ui.h"

#define DEFAULT_DIR "/mnt/us/videos"

Options opt = { .rotate = ROT_AUTO, .av_delay = 0.15, .sharp = -1, .size = 100 };
volatile sig_atomic_t g_stop;

double now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + ts.tv_nsec / 1e9;
}

static void on_signal(int sig) { (void)sig; g_stop = 1; }

// On a crash, give the touchscreen back and un-freeze the Kindle UI so the
// device isn't left unresponsive, then die normally.
static void on_crash(int sig) {
    input_release();
    kdcout_crash();
    sys_thaw_ui();
    signal(sig, SIG_DFL);
    raise(sig);
}

static bool has_ext(const char *name, const char *const *exts) {
    const char *dot = strrchr(name, '.');
    if (!dot) return false;
    for (; *exts; exts++)
        if (!strcasecmp(dot + 1, *exts)) return true;
    return false;
}

static bool is_gmv(const char *path) {
    static const char *const gmv[] = { "gmv", NULL };
    return !strcmp(path, "-") || has_ext(path, gmv);
}

static int cmp_str(const void *a, const void *b) {
    return strcasecmp(*(char *const *)a, *(char *const *)b);
}

// Sorted full paths of the videos in dir.
static int list_videos(const char *dir, char ***out) {
    static const char *const exts[] = { "mp4", "m4v", "mov", "mkv", "webm", "avi", "ts", "mpg", "mpeg",
                                        "flv", "ogv", "wmv", "asf", "3gp", "gmv", NULL };
    char **v = NULL;
    int n = 0;
    DIR *d = opendir(dir);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) {
            if (e->d_name[0] == '.' || !has_ext(e->d_name, exts)) continue;
            char **nv = realloc(v, sizeof *v * (size_t)(n + 1));
            if (!nv) break;
            v = nv;
            size_t len = strlen(dir) + strlen(e->d_name) + 2;
            v[n] = malloc(len);
            snprintf(v[n++], len, "%s/%s", dir, e->d_name);
        }
        closedir(d);
    }
    if (n) qsort(v, (size_t)n, sizeof *v, cmp_str);
    *out = v;
    return n;
}

// Play files[i..] until closed or the end of the list.
static void play_list(App *app, char **files, int n, int i) {
    while (i >= 0 && i < n && !g_stop) {
        PlayResult r = is_gmv(files[i]) ? player_run_gmv(app, files[i])
                                        : player_run(app, files[i], i > 0, i < n - 1);
        if (r == PL_CLOSE) return;
        i += r == PL_PREV ? -1 : 1;
    }
}

// -T: draw a dot wherever the screen is tapped, to check touch mapping.
static void touch_test(App *app) {
    Canvas c;
    canvas_init(&c, &app->scr, app->canvas_buf, false);
    Rect full = { 0, 0, c.w, c.h }, close = { c.w - 130, 0, 130, 130 };
    ui_fill(&c, full, WHITE);
    ui_text_in(&c, &font_large, (Rect){ 40, c.h / 2 - 80, c.w - 80, 80 }, "Touch test", 1, BLACK);
    ui_text_in(&c, &font_small, (Rect){ 40, c.h / 2, c.w - 80, 60 },
               "A dot should appear under your finger. X to exit.", 1, BLACK);
    ui_icon(&c, close, ICON_CLOSE, BLACK);
    canvas_present(&app->scr, &c, full, PRESENT_FLASH);
    int x, y;
    while (input_tap(-1, &x, &y)) {
        printf("tap %d,%d\n", x, y);
        fflush(stdout);
        if (rect_hit(close, x, y)) break;
        Rect dot = { x - 20, y - 20, 40, 40 };
        ui_fill(&c, dot, BLACK);
        canvas_present(&app->scr, &c, dot, PRESENT_UI);
    }
}

static void usage(const char *argv0) {
    fprintf(stderr,
        "usage: %s [options] [folder | file...]\n"
        "With a folder (default " DEFAULT_DIR "), shows a file browser.\n"
        "With files, plays them in order ('-' = .gmv on stdin).\n"
        "Tap the screen while playing for controls.\n\n"
        "  -r auto|on|off  rotate landscape video 90 deg to fill a portrait screen (default auto)\n"
        "  -g              16-level grayscale video (slower refresh) instead of black/white\n"
        "  -c SECS         flashing refresh every SECS while playing to clear ghosting\n"
        "  -o              overdrive: start the next frame while the panel is still\n"
        "                  refreshing, capped at 10 fps - smoother, occasional glitches\n"
        "  -O              max overdrive: uncapped - highest fps, frequent glitches\n"
        "                  (-o and -O have no effect while -K is in use)\n"
        "  -f FPS          cap displayed frames per second (overrides -o's 10 fps cap)\n"
        "  -m              mute (no audio)\n"
        "  -a MS           audio output delay to compensate for, e.g. Bluetooth (default 150)\n"
        "  -S              use the slower generic scaler (for comparison/troubleshooting)\n"
        "  -K a2           faster video through kdc: overlapped black/white updates with\n"
        "                  the Kindle's own waveform, up to 30 fps (recommended)\n"
        "  -K a2-plain     the same without evening out black areas\n"
        "  -K split        the same as a2 with small motion in pieces; leaves artifacts in\n"
        "                  video (PW4 only, needs 'kdc-pulse.sh install 2')\n"
        "  -K FILE.doses   kdc's older, slower pulse modes with a calibrated preset (PW4\n"
        "                  only, needs the custom pulse waveform installed)\n"
        "  -p PICTURE      with -K a2 or split: plain (default), sharp (more detail) or\n"
        "                  clear (sharper, finer dots without a visible grid, more depth)\n"
        "  -d PERCENT      depth of the -K a2 picture, 100 (none) to 220: darkens\n"
        "                  midtones and shadows (default 125 with -p clear, else 100)\n"
        "  -s PERCENT      sharpness of the -K a2 picture, 0 (none) to 200 (default 200\n"
        "                  with -p clear, 100 with sharp, 0 with plain)\n"
        "  -z PERCENT      picture size, 50 to 100 (default). Smaller pictures update\n"
        "                  faster: with -K a2, 90 is about what 30 fps needs\n"
        "  -w CELSIUS      with -K a2: keep updates as short as at this temperature, 15\n"
        "                  to 24, instead of longer the lower the panel's is: less\n"
        "                  smear; 21 is tested\n"
        "  -T              touch test\n"
        "  -v              verbose\n", argv0);
}

int main(int argc, char **argv) {
    bool touch = false;
    int ch;
    while ((ch = getopt(argc, argv, "r:gc:oOf:ma:STK:p:d:s:z:w:vh")) != -1) {
        switch (ch) {
        case 'r':
            if (!strcmp(optarg, "auto")) opt.rotate = ROT_AUTO;
            else if (!strcmp(optarg, "on")) opt.rotate = ROT_ON;
            else if (!strcmp(optarg, "off")) opt.rotate = ROT_OFF;
            else { usage(argv[0]); return 2; }
            break;
        case 'g': opt.gray = true; break;
        case 'c': opt.clean_secs = atof(optarg); break;
        case 'o': opt.overdrive = OD_ON; break;
        case 'O': opt.overdrive = OD_MAX; break;
        case 'f': opt.max_fps = atof(optarg); break;
        case 'm': opt.mute = true; break;
        case 'S': opt.slow_scale = true; break;
        case 'a': opt.av_delay = atof(optarg) / 1000.0; break;
        case 'T': touch = true; break;
        case 'K': opt.kdc_preset = optarg; break;
        case 'p':
            if (!strcmp(optarg, "plain")) opt.picture = 0;
            else if (!strcmp(optarg, "sharp")) opt.picture = 1;
            else if (!strcmp(optarg, "clear")) opt.picture = 2;
            else { usage(argv[0]); return 2; }
            break;
        case 'd':
            opt.depth = atoi(optarg);
            if (opt.depth < 100 || opt.depth > 220) { usage(argv[0]); return 2; }
            break;
        case 's': {
            char *end;
            long v = strtol(optarg, &end, 10);
            if (end == optarg || *end || v < 0 || v > 200) { usage(argv[0]); return 2; }
            opt.sharp = (int)v;
            break;
        }
        case 'z':
            opt.size = atoi(optarg);
            if (opt.size < 50 || opt.size > 100) { usage(argv[0]); return 2; }
            break;
        case 'w':
            opt.warm = atoi(optarg);
            if (opt.warm < 15 || opt.warm > 24) { usage(argv[0]); return 2; }
            break;
        case 'v': opt.verbose = true; break;
        default: usage(argv[0]); return ch == 'h' ? 0 : 2;
        }
    }
    av_log_set_level(opt.verbose ? AV_LOG_WARNING : AV_LOG_ERROR);

    // Folder (browser) or explicit files?
    const char *dir = NULL;
    char **files = argv + optind;
    int nfiles = argc - optind;
    struct stat st;
    if (nfiles == 0) dir = DEFAULT_DIR;
    else if (nfiles == 1 && stat(argv[optind], &st) == 0 && S_ISDIR(st.st_mode)) dir = argv[optind];

    struct sigaction sa = { .sa_handler = on_signal };
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);   // audio sink going away must not kill us
    int crash[] = { SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT };
    for (size_t i = 0; i < sizeof crash / sizeof *crash; i++) signal(crash[i], on_crash);

    App app;
    if (screen_open(&app.scr) < 0) return 1;
    app.canvas_buf = malloc((size_t)app.scr.w * app.scr.h);
    if (!app.canvas_buf) return 1;
    app.back_buf = malloc((size_t)app.scr.stride * app.scr.h);   // optional: NULL just means no pipelining
    if (input_open(app.scr.w, app.scr.h) < 0) fprintf(stderr, "gmplay: no touchscreen found\n");
    screen_save(&app.scr);
    sys_freeze_ui();
    sys_prevent_screensaver(true);

    if (touch) {
        touch_test(&app);
    } else if (dir) {
        int page = 0;
        for (;;) {
            char **list;
            int n = list_videos(dir, &list);   // re-listed each time: picks up deletions
            int sel = browser_run(&app, dir, list, n, &page);
            if (sel >= 0 && !g_stop) play_list(&app, list, n, sel);
            for (int i = 0; i < n; i++) free(list[i]);
            free(list);
            if (sel == BROWSER_EXIT || g_stop) break;
        }
    } else {
        play_list(&app, files, nfiles, 0);
    }

    input_close();
    screen_restore(&app.scr);   // put back what was on screen before
    sys_prevent_screensaver(false);
    sys_thaw_ui();
    screen_close(&app.scr);
    free(app.canvas_buf);
    free(app.back_buf);
    return 0;
}
