#pragma once
#include "screen.h"

// Optional video output through kdc (per-pixel pulse-drive controller,
// https://github.com/LamEnder/kindle-kdc). The video frame goes into a kdc
// frame buffer as plain gray (kdc dithers/quantizes and drives only changed
// pixels); kdc never blocks, it drops frames the panel can't keep up with.
//
// preset is a calibrated .doses file (needs the pulse waveform it was made
// for), or a name for overlapped black/white updates, which start the next
// update while earlier ones still run:
//   "split"  small motion in reversible pieces (kdc-pulse.sh install 2)
//   "a2"     whole A2 changes only (stock waveform)
// Without HAVE_KDC every call fails cleanly.
typedef struct KdcOut KdcOut;

// NULL on failure (reason printed); the caller falls back to FBInk.
KdcOut *kdcout_open(const Screen *s, const char *preset, bool gray, bool verbose);
void kdcout_close(KdcOut *o, bool verbose);

// Frame buffer in fb orientation (width = s->w, *stride bytes per row).
// All buffers start white; only ever draw inside the same video rect.
uint8_t *kdcout_begin(KdcOut *o, int *stride);
// late: seconds after its due time; the overlapped modes queue frames and can
// still show it on time if that is less than kdcout_slack().
void kdcout_publish(KdcOut *o, Rect fb_rect, double late);
double kdcout_slack(KdcOut *o);
// kdc hasn't taken the last frame yet: skip preparing another one (saves the
// single CPU core for decoding and for kdc's planner).
bool kdcout_busy(KdcOut *o);
// Why it is busy, for the log: see kdc_busy().
void kdcout_why(KdcOut *o, double *busy_ms, double *worst_ms, int *updates);
// Seconds before its due time a frame should be published (overlapped modes:
// kdc skips changes too brief for the panel, which takes a look ahead).
double kdcout_lead(KdcOut *o, double frame_secs);
// Show the last published frame now, not when it is due (before pausing).
void kdcout_skip(KdcOut *o);
void kdcout_clean(KdcOut *o);   // full GC16 refresh of the current frame
