#!/bin/sh
# Name: gmplay
# Author: gmplay
#
# Scriptlet: copy this file to /mnt/us/documents/ on the Kindle; it shows up
# in the library. Opening it shows a browser of the videos in /mnt/us/videos/.
# The gmplay binary goes in /mnt/us/gmplay/.
#
# While playing, tap the screen for controls (seek, next/prev, close).
# gmplay pauses the Kindle UI / KOReader while it runs and restores the
# screen when it exits.

GMPLAY_DIR=/mnt/us/gmplay
VIDEO_DIR=/mnt/us/videos
OPTS=""   # e.g. "-g" grayscale, "-c 30" de-ghost every 30s, "-o" overdrive ("-O" max; both unused with KDC_PRESET), "-f 8" fps cap,
          #      "-m" mute, "-a 250" audio delay in ms if sound and picture are out of sync

# kdc (faster video). Empty = normal FBInk refresh. Otherwise one of:
#   "a2"        recommended: overlapped black/white updates, up to 30 fps, with
#               the Kindle's own waveform (nothing gets installed)
#   "a2-plain"  the same without evening out black areas
#   "split"     experimental, PW4 only: leaves artifacts in video
#   a preset in $KDC_DIR for the older, slower pulse modes, PW4 only, e.g.
#               "pw4_install3_video.doses" (use 12 fps files)
# "split" and the presets load a custom pulse waveform for the session; the
# stock waveform is restored afterwards.
KDC_DIR=$GMPLAY_DIR/kdc
KDC_PRESET=""

# Priority over the Kindle's background apps, which share its single CPU core
# (home screen, metrics upload). -20 (highest) to 19; 0 = none.
NICE=-10

mkdir -p "$VIDEO_DIR"

if [ -n "$KDC_PRESET" ] && [ -x "$KDC_DIR/kdc-pulse.sh" ] && { [ "$KDC_PRESET" = split ] || [ "$KDC_PRESET" = a2 ] || [ "$KDC_PRESET" = a2-plain ] || [ -f "$KDC_DIR/$KDC_PRESET" ]; }; then
    # Detach so the library UI isn't left waiting on us.
    (
        # The launcher hands back to the home screen as this starts, and the home
        # screen then asks the status bar and cvm for things. If they are paused
        # by then it hangs and the Kindle reports an application error, so wait
        # until it is done (normally about a second).
        sleep 3
        for i in 1 2 3 4; do
            case "$(lipc-get-prop com.lab126.appmgrd activeApp 2>/dev/null)" in
                *shell_integration*) sleep 1 ;;
                *) break ;;
            esac
        done
        # Keep the UI paused across install -> play -> restore: the waveform
        # reload must not race with UI refreshes.
        "$KDC_DIR/kdc-session.sh" pause
        sleep 1
        KOPT=""
        INSTALLED=""
        case "$KDC_PRESET" in
            a2|a2-plain) KARG=$KDC_PRESET; INSTALL="" ;;
            split) KARG=split; INSTALL=2 ;;
            *)     KARG="$KDC_DIR/$KDC_PRESET"
                   INSTALL=$(awk '$1 == "install" { print $2, $3; exit }' "$KARG") ;;
        esac
        if [ "$KDC_PRESET" = a2 ] || [ "$KDC_PRESET" = a2-plain ]; then
            KOPT="-K $KDC_PRESET"
        elif "$KDC_DIR/kdc-pulse.sh" install $INSTALL; then
            KOPT="-K $KARG"
            INSTALLED=1
        else
            echo "gmplay.sh: kdc install failed, using FBInk"
        fi
        # If it crashed, the Kindle must not go on thinking that sound is playing
        # (it would never let Bluetooth sleep).
        nice -n "$NICE" "$GMPLAY_DIR/gmplay" $OPTS $KOPT "$VIDEO_DIR" || {
            dbus-send --system --type=signal /default com.lab126.playermgr.playermgrPlaybackStopped
            # Nor on using -w's temperature: 4096 = the measured one.
            for t in /sys/devices/soc0/soc/*/*.epdc/temperature_override; do
                [ -w "$t" ] && echo 4096 > "$t"
            done
        }
        [ -n "$INSTALLED" ] && "$KDC_DIR/kdc-pulse.sh" restore
        "$KDC_DIR/kdc-session.sh" resume
    ) > "$GMPLAY_DIR/gmplay.log" 2>&1 &
else
    # Detach so the library UI isn't left waiting on us.
    { nice -n "$NICE" "$GMPLAY_DIR/gmplay" $OPTS "$VIDEO_DIR" ||
        dbus-send --system --type=signal /default com.lab126.playermgr.playermgrPlaybackStopped; } > "$GMPLAY_DIR/gmplay.log" 2>&1 &
fi
