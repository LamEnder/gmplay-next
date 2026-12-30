# gmplay

A video player for jailbroken Kindles with e-ink screens. It plays ordinary
video files (MP4, MKV, WebM, AVI, …) with sound over Bluetooth headphones,
and has a touch interface: a file browser and a tap-to-pause control overlay.

gmplay 2.0 builds on geekmaster's original **gmplay 1.5a** (2012), which played
pre-converted `.gmv` streams. The original source is kept in
`src/gmplay-1.5a.c`, and `.gmv` files still play.

Tested on a Kindle PaperWhite 4 (firmware 5.18.1.1.1). It targets the
`kindlehf` platform (firmware 5.16.3 and later).

---

## Contents

- [Preparing videos (transcoding)](#preparing-videos-transcoding)
- [Installing on the Kindle](#installing-on-the-kindle)
- [Using gmplay](#using-gmplay)
- [Command-line options](#command-line-options)
- [Supported formats](#supported-formats)
- [Performance](#performance)
- [Building from source](#building-from-source)
- [How it works](#how-it-works)
- [Troubleshooting](#troubleshooting)
- [License](#license)

---

## Preparing videos (transcoding)

**Transcode videos on your computer before copying them to the Kindle.** The
Kindle has one slow CPU core and no hardware video decoder, so a typical 720p
or 1080p download is too heavy: the picture falls behind the sound and looks
like slow motion.

### The easy way: `tools/kindle-transcode.sh`

Needs [FFmpeg](https://ffmpeg.org/) on your computer.

```sh
tools/kindle-transcode.sh my-video.mkv               # -> kindle-videos/my-video.mp4
tools/kindle-transcode.sh ~/Downloads/*.mp4          # several at once
tools/kindle-transcode.sh -c mpeg4 my-video.mkv      # lightest on the Kindle's CPU
```

| Option | Default | Effect |
|---|---|---|
| `-f FPS` | 30 | Frame rate. Use 12 without kdc's [overlapped mode](#kdc-per-pixel-drive). Sources that are already slower keep theirs. |
| `-H PIXELS` | 360 | Height. Smaller sources are not upscaled. |
| `-c CODEC` | `h264` | `h264`, or `mpeg4` (easiest to decode, files ~1/3 bigger). |
| `-m RATE` | `1800k` | Highest H.264 video bitrate, averaged over 1 s, so busy scenes still decode in time. `0` = no limit. |
| `-q N` | 20 / 4 | Quality: x264 CRF for `h264`, qscale for `mpeg4`. Lower = better and bigger. |
| `-a MODE` | `auto` | Audio: `auto` copies AAC/MP3 mono or stereo audio unchanged and re-encodes anything else; `copy` always copies; `aac` always re-encodes. |
| `-b RATE` | `256k` | AAC bitrate when re-encoding. |
| `-n` | | No audio. |
| `-o DIR` | `kindle-videos` | Output folder. |
| `-y` | | Overwrite existing outputs (otherwise they are skipped). |

Then copy the files from `kindle-videos/` into `videos/` on the Kindle.

### The command it runs

For a source with AAC or MP3 audio (most downloads), the audio is copied as is:

```sh
ffmpeg -i input.mp4 -vf "fps=30,scale=-2:360,format=gray,format=yuv420p" \
       -c:v libx264 -preset slower -crf 20 -tune fastdecode -bf 0 -refs 1 \
       -maxrate 1800k -bufsize 1800k \
       -c:a copy output.mp4
```

Other audio (Opus, AC-3, FLAC, surround, …) is re-encoded instead, to AAC at
256 kb/s and 44.1 kHz with the soxr resampler (the plain one if your FFmpeg
lacks soxr). Surround is mixed down to stereo without overshooting full scale,
and if the result would still clip, the volume is lowered just enough to leave
1.5 dB of headroom (a plain gain change, no limiter). Without that, hot 5.1
tracks clip audibly: one AC-3 5.1 trailer peaked at +10 dB over full scale when
downmixed the default way (8.6 dB SI-SDR as heard); with these steps it peaks at
−1.5 dB (29.6 dB SI-SDR). The script prints what it did with each file's audio.

| Part | Why |
|---|---|
| `fps=30` | Matches kdc's [overlapped mode](#kdc-per-pixel-drive). Without that mode use 12, **the biggest saving**: the screen shows at most ~11 frames/s (5 with plain refreshes), so higher frame rates are decoded only to be thrown away. A 60 fps source at 60 fps costs over 4× the CPU. |
| `scale=-2:360` | 360 pixels tall, width to match. 480p already costs ~65% more CPU; the screen dithers the picture anyway. |
| `format=gray,format=yuv420p` | Drops the color (the Kindle is grayscale) but keeps a standard 8-bit format. Saves a little decode time, and the bits go into detail instead of color. Also avoids 10-bit output, which some FFmpeg builds produce and which decodes much more slowly. |
| `-c:v libx264 -preset slower -crf 20 -bf 0 -refs 1` | H.264 at good quality and a small size. Raise `-crf` (e.g. 26) for smaller files. |
| `-maxrate 1800k -bufsize 1800k` | Limits busy scenes, which cost the most to decode. A 133 s, 30 fps clip with sound dropped 34 frames without the limit and none with it. |
| `-tune fastdecode` | Turns off H.264 features that are expensive to decode (CABAC, deblocking, weighted prediction): ~40% less CPU per frame. |
| `-c:a copy` | Keeps the original audio: no quality loss. Re-encoding already-compressed audio adds a second round of artefacts: against the source's own audio, a 128 kb/s AAC re-encode measured 16 dB signal-to-distortion, 256 kb/s 26 dB. Playing the original costs the Kindle little; the sound goes out at 48 kHz, so 48 kHz audio isn't resampled at all. |

For the lightest load, replace the video codec options with `-c:v mpeg4 -q:v 4`
(MPEG-4 Part 2, "DivX"): about 35% less CPU than H.264, files about a third bigger.

### Measurements

Kindle PaperWhite 4, 30 s of a 1080p 60 fps trailer, every variant 640×360 with
the same audio. *CPU* is decoding time per second of video on the Kindle
(lower leaves more for drawing, audio and kdc). *Quality* is luma SSIM
against the source (1.0 = identical).

| Encoding | CPU (ms/s) | Size (30 s) | Quality |
|---|---|---|---|
| H.264 fastdecode, 60 fps | 417 | 7.3 MB | 0.961 |
| H.264 default (CABAC), 30 fps | 402 | 5.1 MB | 0.972 |
| H.264 fastdecode, 480p, 30 fps | 388 | 9.1 MB | 0.972 |
| H.264 fastdecode, 30 fps | 237 | 6.1 MB | 0.968 |
| H.264 fastdecode, 15 fps | 133 | 4.8 MB | 0.974 |
| **H.264 fastdecode, 12 fps, gray** (`-f 12`, CRF 22) | **100** | **3.8 MB** | **0.978** |
| **MPEG-4, 12 fps, gray** (`-c mpeg4`) | **65** | 5.1 MB | 0.968 |
| MPEG-2, 30 fps | 139 | 12.6 MB | 0.968 |
| MJPEG, 30 fps | 159 | 18.8 MB | 0.971 |
| VP8, 30 fps | 242 | 3.9 MB | 0.940 |

Played in gmplay with overdrive on: the 60 fps file showed **1.8 frames/s** and
fell behind the sound; both 12 fps files showed **12.0 frames/s with no frames
dropped**.

### Variations

- **Overdrive off / plain refreshes (~5 frames/s on screen):** `-f 8` saves
  even more.
- **Slightly sharper:** `-H 480`, if `gmplay -v` shows the decoder keeping up
  (see [Performance](#performance)).
- **No audio needed:** `-n` for a smaller file.

---

## Installing on the Kindle

You need a jailbroken Kindle on firmware 5.16.3 or later (`kindlehf`).

### From a release (easiest)

1. Download `gmplay-next-<version>-kindlehf.zip` from the
   [Releases page](https://github.com/LamEnder/gmplay-next/releases).
2. Connect the Kindle over USB and unzip the file into the root of the Kindle
   drive. This creates `gmplay/` (with the optional [kdc](#kdc-per-pixel-drive)
   tools in `gmplay/kdc/`), `documents/gmplay.sh` and an empty `videos/`
   folder.
3. Eject the Kindle. **gmplay** now appears in the library.
4. Copy [transcoded](#preparing-videos-transcoding) videos into `videos/`.

**Updating:** unzip the new release over the old one. This replaces
`documents/gmplay.sh`, so set `OPTS` / `KDC_PRESET` in it again if you had
changed them. Your videos are not touched.

### Manually

Paths are as seen on the Kindle; over USB the `/mnt/us/` folder is the root of
the Kindle drive.

| File | Goes to |
|---|---|
| `gmplay` (the built binary) | `/mnt/us/gmplay/gmplay` |
| `kindle/gmplay.sh` (scriptlet launcher) | `/mnt/us/documents/gmplay.sh` |
| your videos | `/mnt/us/videos/` |

The scriptlet appears in the Kindle library as **gmplay**. Opening it starts
the file browser. It creates `/mnt/us/videos/` if it doesn't exist and writes
gmplay's output to `/mnt/us/gmplay/gmplay.log`.

To change the default options, edit the `OPTS=""` line in `gmplay.sh`, for
example `OPTS="-o"` to turn on overdrive.

`NICE` in the same file gives gmplay priority over the Kindle's background apps
while it runs (default -10; 0 turns it off). They share one CPU core: without it, the
home screen and a metrics upload cost a 24 fps video about 80 frames in two
minutes (PW4).

With SSH access (e.g. USBNetwork) you can also copy files with `scp -O` and run
`/mnt/us/gmplay/gmplay` directly.

---

## Using gmplay

### File browser

Lists the videos in `/mnt/us/videos/`, sorted by name, with their sizes.

- **Tap a video** to play it. Playback continues with the next video in the
  list when one finishes.
- **Trash icon** on a row: deletes that video after a confirmation dialog
  (**Cancel** / **Delete**). The file is removed from the Kindle.
- **◀ / ▶** at the bottom change page when there are more videos than fit.
- **X** (top right) exits gmplay and returns to where you were (Kindle home
  screen or KOReader).

### While playing

Landscape videos are rotated to fill the screen. Hold the Kindle sideways.

**Tap anywhere** to pause and show the controls:

| Control | Action |
|---|---|
| **X** (top right) | Close the video, back to the browser |
| **OD: off / on / max** (top) | Cycle the overdrive mode (see [Performance](#performance)). Not shown while kdc is in use. |
| Seek bar | Tap anywhere on it to jump to that point |
| **⏮ / ⏭** | Previous / next video in the list |
| **-10s / +10s** | Skip back / forward 10 seconds |
| **▶**, or tap the picture | Resume |

Sound stops while paused and resumes from the frame on screen.

### Sound

Sound goes through the Kindle's own audio system, which on most models means
**Bluetooth headphones or speakers**. Pair them in the Kindle's settings
first. Without a connected audio device, gmplay plays video only.

If sound and picture are out of sync, adjust the delay with `-a`: increase it
(e.g. `-a 250`) if the sound comes after the picture, decrease it if the sound
comes first.

The Kindle disconnects Bluetooth 20 minutes after it connected unless it knows that
something is playing. gmplay reports its playback, so this doesn't happen during a video.

### Other apps

While gmplay runs, it pauses the Kindle interface and KOReader so they can't
draw over the video, and keeps the screensaver from starting. When it exits, it
restores the screen exactly as it was and resumes them.

---

## Command-line options

```
gmplay [options] [folder | file...]
```

With a folder (default `/mnt/us/videos`), gmplay shows the file browser. With
files, it plays them in order and exits. `-` reads a `.gmv` stream from stdin.

| Option | Effect |
|---|---|
| `-r auto\|on\|off` | Rotate landscape video 90° to fill a portrait screen. Default `auto`. |
| `-g` | 16-level grayscale video instead of black and white. Slower screen refresh. |
| `-c SECS` | Full flashing refresh every SECS seconds to clear ghosting. Off by default. |
| `-o` | Overdrive "on": capped at 10 fps. No effect with kdc (`-K`). |
| `-O` | Overdrive "max": uncapped. No effect with kdc (`-K`). |
| `-f FPS` | Cap frames shown per second. Overrides the 10 fps cap of `-o`. |
| `-m` | Mute. |
| `-a MS` | Audio output delay to compensate for (Bluetooth). Default 150. |
| `-S` | Use the slower generic scaler (for troubleshooting). |
| `-K PRESET` | Play video through [kdc](#kdc-per-pixel-drive) with a calibrated preset (`.doses`), or `split` / `a2` for its overlapped mode. All but `a2` need the pulse waveform installed; falls back to FBInk otherwise. |
| `-p PICTURE` | With `-K a2` or `split`: `plain` (default), `sharp` (more detail) or `clear` (sharp, with finer dots and no visible grid; slightly more smear). |
| `-z PERCENT` | Picture size, 50 to 100 (default). A smaller picture updates faster: on the PW4 with `-K a2`, a full-size 16:9 video takes the display driver about as long per update as a 30 fps frame lasts, so 30 fps needs about 90. |
| `-w CELSIUS` | With `-K a2`: on a cool panel (12 °C and up), change dots as fast as at this temperature (15 to 24). Less smear, but too fast a change could look washed out; `21` looked best on a PW4 at 14 °C. Off by default. |
| `-T` | Touch test: draws a dot wherever you tap. |
| `-v` | Verbose: device info, file info and timing statistics. |

Environment variables:

| Variable | Effect |
|---|---|
| `GMPLAY_TOUCH` | Fix touch mapping if taps land in the wrong place: any of `swap`, `mirror_x`, `mirror_y`, comma separated. Check with `-T`. |
| `GMPLAY_FREEZE` | Processes to pause while playing, space separated. Default `cvm awesome reader.lua` (Kindle UI, window manager, KOReader). |

---

## Supported formats

| | |
|---|---|
| **Containers** | MP4 / MOV / M4V / 3GP, MKV / WebM, AVI, MPEG-TS, MPEG-PS (`.mpg`), FLV, Ogg (`.ogv`), WMV / ASF, legacy `.gmv` |
| **Video** | H.264, H.265 (HEVC), MPEG-4 Part 2 (DivX/Xvid), H.263, MPEG-1/2, VP8, VP9, MJPEG, Theora, WMV 1/2/3, VC-1, Sorenson (FLV) |
| **Audio** | AAC, MP3, MP2, Opus, Vorbis, FLAC, ALAC, AC-3 / E-AC-3, WMA v1/v2, PCM |
| **Not supported** | AV1, DTS, WMA Pro/Lossless, ProRes, RealMedia |

The browser lists `.mp4 .m4v .mov .3gp .mkv .webm .avi .ts .mpg .mpeg .flv
.ogv .wmv .asf .gmv`. Other files can still be played from the command line.

H.265 and VP9 decode much more slowly than H.264 on the Kindle's CPU.
[Transcode](#preparing-videos-transcoding) them to H.264.

---

## Performance

E-ink screens are slow: a full-screen black-and-white refresh takes around
130–170 ms on a PaperWhite 4. gmplay drops video frames to keep up with the
sound; it never slows the sound down.

Up to a second of video is decoded ahead, so a short hard scene or a busy moment
doesn't cost frames. The buffer is filled for up to half a second before playback
starts or resumes.

### Overdrive

| Mode | How | Frame rate (PW4, 360p) | Glitches |
|---|---|---|---|
| **off** (default) | Waits for each refresh to finish before starting the next | ~5 fps | none |
| **on** (`-o`) | Starts the next refresh while the previous one is still finishing, capped at 10 fps | ~10 fps | occasional |
| **max** (`-O`) | Same, uncapped | ~18–21 fps | frequent |

Glitches happen where a refresh is overtaken by the next one. Pick a different
cap with `-o -f N`.

Overdrive is for the normal (FBInk) screen refresh. With [kdc](#kdc-per-pixel-drive)
it does nothing: kdc never makes gmplay wait, and its overlapped mode does the same
job without glitches. If kdc can't start, gmplay falls back to FBInk and overdrive
works again.

### kdc (per-pixel drive)

With `-K`, video goes through **kdc**, a per-pixel pulse-drive controller
([kindle-kdc](https://github.com/LamEnder/kindle-kdc)). It doesn't refresh whole frames
with A2: a custom short "pulse" waveform drives only the pixels that still
need to change, up to ~10 times a second, and it never makes gmplay wait.
On a PW4 (Bad Apple, 30 s):

| | Panel updates | New frames/s | Contrast / ghosting |
|---|---|---|---|
| FBInk A2 | 136 | 4.6 | baseline |
| kdc, `pw4_install3_video.doses` | 303 | **10.9** | better contrast, less ghosting, smoother motion |

> [!WARNING]
> **Experimental, Kindle PaperWhite 4 only, off by default.** kdc loads a
> custom waveform into the display controller for the session. Custom
> waveforms and fast refresh can cause image retention, and the long-term
> effect on the panel is unknown. It has been run on one PW4 (firmware
> 5.18.1.1.1). A reboot always restores the stock waveform. Read the
> [kdc README](https://github.com/LamEnder/kindle-kdc) before enabling it.

**Overlapped mode** (`-K split` or `-K a2`, black/white only) is newer and
faster: it starts the next update while earlier ones are still running, so it needs
more than 12 fps from the file (the transcoder makes 30 by default). `a2` on the
same PW4, 15-17 °C, normal CPU speed:

| Video | Frames dropped |
|---|---|
| Robin & Kafka teaser, 24 fps, first 54 s | 0.7% |
| Endfield trailer, 24 fps, first 39 s | 3% |
| Bad Apple, 30 fps, first 57 s | 6% (24.7 fps shown) |

Fast motion still smears: a pixel takes about 0.2 s to change at 16 °C.

These were measured without sound. With Bluetooth sound the Kindle's own audio and
Bluetooth services take about a fifth of the CPU, so keep the transcoder's bitrate limit. With it the Endfield trailer
dropped no frames as H.264 at 30 fps with sound. MPEG-4 (`-c mpeg4`) takes about a
third less CPU to decode. Before the limit and later speed-ups, with sound at 24 fps, the Endfield trailer
dropped 1 of 2192 frames as MPEG-4 and 11% as H.264, the Robin & Kafka teaser 3% as H.264.

| `KDC_PRESET` | Waveform | |
|---|---|---|
| `a2` | stock | whole A2 changes; use this one for video |
| `a2-plain` | stock | `a2` without the black repaint: pale outlines stay in black areas, but the picture needs less look-ahead (0.3 s instead of about 1.2 s at 13 °C) |
| `split` | custom, loaded for the session | small motion is driven in short pieces that can turn back. Left artifacts and uneven motion in video on a PW4 |

Both look a little ahead in the video: a change starts early, so the picture is
on time although a pixel needs ~0.25-0.3 s in a cool room, and changes too brief
for the panel are skipped instead of leaving slivers behind. Very quick flashes
and thin, fast details are lost that way.

The transcoder makes 30 fps files by default, which this mode can show. No mode
can show more frames than the file has.

To use it, set `KDC_PRESET` in `documents/gmplay.sh`, e.g.
`KDC_PRESET="pw4_install3_video.doses"` (the best-tested video preset). The
kdc tools and presets live in `/mnt/us/gmplay/kdc/` (`kdc-pulse.sh`,
`kdc-session.sh`, `kdc-wfm`, `*.doses`); release zips include them. The
launcher pauses the Kindle UI, installs the pulse waveform, plays, restores the
stock waveform and resumes the UI. If the install fails, it plays with FBInk.
The pause overlay still uses FBInk: kdc is closed while it shows.

### Checking a file

Run a video with `-v` over SSH. At the end it prints timing statistics:

```
gmplay: decoder too slow, skipping non-reference frames
gmplay: avg ms: decode 72.5/frame, draw 59.5 + panel wait/refresh 45.7 per shown frame
french_cancan.mp4: 36 frames shown, 231 dropped, 1.6 fps
```

If **decode** is above about 70–80% of the frame time (1000 ÷ the video's
frame rate: 42 ms at 24 fps, 33 ms at 30 fps), or you see **decoder too slow**,
the file is too heavy: [transcode it](#preparing-videos-transcoding) with `tools/kindle-transcode.sh`.
The example above is a 720p file (72.5 ms against a 42 ms budget). A 360p file
decodes in under 10 ms per frame.

---

## Building from source

Requirements, on a Linux build machine:

- [koxtoolchain](https://github.com/koreader/koxtoolchain) for
  `arm-kindlehf-linux-gnueabihf` (in `~/x-tools/`)
- [kindle-sdk](https://github.com/KindleModding/kindle-sdk), set up with
  `./gen-sdk.sh kindlehf`
- `meson`, `ninja`, `make`, `curl`, `git`, `pkg-config`

```sh
# 1. Cross-compile FFmpeg 7.1.1 and FBInk v1.25.0 as static libraries into
#    deps/kindlehf/ (first run takes a few minutes)
scripts/build-deps.sh

# 2. Configure and build
meson setup build-kindlehf --cross-file ~/x-tools/arm-kindlehf-linux-gnueabihf/meson-crosscompile.txt
ninja -C build-kindlehf

# 3. Strip for the Kindle (optional, ~5 MB)
~/x-tools/arm-kindlehf-linux-gnueabihf/bin/arm-kindlehf-linux-gnueabihf-strip \
    -o build-kindlehf/gmplay.stripped build-kindlehf/gmplay
```

The binary is statically linked against FFmpeg and FBInk. On the Kindle it only
needs `libc`, `libm`, `libpthread` and `libz`, which every firmware has.

Optional kdc output (`-K`): clone [kindle-kdc](https://github.com/LamEnder/kindle-kdc)
and build it first (`make kindle` in its directory),
then point meson at it:

```sh
meson configure build-kindlehf -Dkdc_dir=/path/to/kindle-kdc
ninja -C build-kindlehf
```

Without `kdc_dir`, gmplay builds exactly as before, and `-K` just reports that
kdc isn't built in.

### Tests

```sh
tests/run-host-tests.sh
```

Runs on the build machine (native `gcc`, with sanitizers). It checks the fast
scaler against a reference implementation. Run it after changing
`src/scale.c`.

### Font

UI text uses DejaVu Sans, rendered into `src/font_data.c` by
`tools/gen_font.py` (needs Pillow: `apt install python3-pil`). The generated
file is committed, so normal builds don't need Pillow.

---

## How it works

| File | Role |
|---|---|
| `src/main.c` | Options, startup and shutdown, browser / playlist loop |
| `src/player.c` | Decoding, frame timing, pause overlay, seeking |
| `src/audio.c` | Audio thread and output |
| `src/scale.c` | Fast scale + dither + rotate into the framebuffer |
| `src/screen.c` | Framebuffer, e-ink refreshes (via FBInk), canvas rotation |
| `src/browser.c` | File browser and delete dialog |
| `src/input.c` | Touchscreen taps |
| `src/ui.c` | Text, buttons and icons |
| `src/sys.c` | Pausing the Kindle UI / KOReader, screensaver |

- **Screen:** [FBInk](https://github.com/NiLuJe/FBInk) sends refreshes in the
  right form for each Kindle generation (i.MX and MediaTek). Video uses the fast
  A2 black-and-white mode with ordered dithering. The UI uses 16-level gray.
- **Drawing:** the video's luma plane is scaled, dithered and rotated in one
  NEON-vectorized pass, into a back buffer while the screen is still busy with
  the previous frame, then copied into the framebuffer.
- **Overdrive** waits only until the display controller has taken in the
  previous update (`MXCFB_WAIT_FOR_UPDATE_SUBMISSION`), not until it has
  finished, so frames are never half-written.
- **Audio:** the Kindle has no ALSA device for Bluetooth; its audio goes
  through Amazon's mixer (`audiomgrd`). gmplay decodes audio on its own thread
  and pipes 48 kHz stereo PCM (what Bluetooth gets, so the mixer needn't
  convert it) into `gst-launch-0.10 fdsrc ! mixersink`, the
  streaming client the firmware ships. Video timing follows the audio position.

---

## Troubleshooting

| Problem | Fix |
|---|---|
| Video lags behind the sound / looks like slow motion | The file is too heavy to decode. Convert it with [`tools/kindle-transcode.sh`](#preparing-videos-transcoding) (360p; add `-f 12` without overlapped mode). Check with `-v`. |
| No sound | Connect Bluetooth headphones in the Kindle settings before starting gmplay. `-v` prints "no audio output connected" if none is found. |
| Sound and picture out of sync | Adjust `-a` (default 150 ms). |
| Ghosting (faint traces of earlier frames) | Use `-c 30` for a cleaning refresh every 30 seconds. |
| Glitches with overdrive | Use `-o` instead of `-O`, or a lower cap such as `-o -f 6`. |
| Taps land in the wrong place | Run `gmplay -T`, then set `GMPLAY_TOUCH` (see [options](#command-line-options)). |
| A video doesn't appear in the browser | Check its extension is in the [supported list](#supported-formats), and that it is in `/mnt/us/videos/`. |
| "Video codec not supported" | The file uses a codec gmplay doesn't include (e.g. AV1). Transcode it. |

Logs: `/mnt/us/gmplay/gmplay.log` when started from the scriptlet.

---

## License

The gmplay source is under the MIT license (see [`LICENSE`](LICENSE)):
gmplay 1.5a is Copyright (C) 2012 geekmaster, gmplay 2.0 is Copyright (C) 2026
LamEnder.

The built binary statically links:

- **FBInk** — GPL-3.0. A distributed gmplay binary is therefore under GPL-3.0.
- **FFmpeg** — LGPL-2.1 or later (this build uses no GPL-only parts).
- The UI font, **DejaVu Sans**, is under the Bitstream Vera license.
