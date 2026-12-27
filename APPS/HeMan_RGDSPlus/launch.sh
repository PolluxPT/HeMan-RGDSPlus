#!/bin/sh
set -u
BASE="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
RT="$BASE/runtime"; LOGS="$BASE/logs"; mkdir -p "$LOGS"
LOG="$LOGS/latest.log"; [ ! -f "$LOG" ] || cp "$LOG" "$LOGS/previous.log"
exec >"$LOG" 2>&1
echo 'He-Man RGDS+ v1.0.6 | native ARMv7'
date; uname -a
ulimit -c 0
fail(){ echo "ERROR: $*";exit 1; }
case "$(uname -m)" in aarch64|arm64|armv7l|armv8l) :;; *) fail 'ARM Linux required';; esac
chmod +x "$RT/lib/ld-linux-armhf.so.3" "$RT/bin/heman" "$RT/bin/7za" 2>/dev/null || :
"$RT/lib/ld-linux-armhf.so.3" --help >/dev/null 2>&1 || fail 'ARM32 userspace unavailable on this firmware.'
BASE_LIBS="$RT/lib:/lib/arm-linux-gnueabihf:/usr/lib/arm-linux-gnueabihf"
export LD_LIBRARY_PATH="$BASE_LIBS"
export LC_ALL=C LANG=C
/bin/sh "$BASE/prepare.sh" || fail 'Preparation failed. See preceding log.'
GAME="$BASE/gamedata"
LOWER=/sys/class/backlight/backlight/brightness; VOLUME=/sys/class/anbernic_misc/openbor_volume
LOWER_SAVED=; VOL_SAVED=; PID=; WATCH=; INPUTPID=; SESSION=; PROBE_GUARD=
restore(){
    [ -z "$PROBE_GUARD" ] || { kill "$PROBE_GUARD" 2>/dev/null || :; wait "$PROBE_GUARD" 2>/dev/null || :; }
    [ -z "$PID" ] || { kill -TERM "$PID" 2>/dev/null || :; sleep 1; kill -KILL "$PID" 2>/dev/null || :; wait "$PID" 2>/dev/null || :; }
    [ -z "$INPUTPID" ] || { kill "$INPUTPID" 2>/dev/null || :; wait "$INPUTPID" 2>/dev/null || :; }
    [ -z "$SESSION" ] || rm -rf "$SESSION"
    [ -z "$LOWER_SAVED" ] || printf '%s\n' "$LOWER_SAVED" > "$LOWER" 2>/dev/null || :
    [ -z "$VOL_SAVED" ] || printf '%s\n' "$VOL_SAVED" > "$VOLUME" 2>/dev/null || :
    [ -z "$WATCH" ] || { kill "$WATCH" 2>/dev/null || :; wait "$WATCH" 2>/dev/null || :; }
    echo "Console state restored."
}
trap restore EXIT
trap 'exit 130' INT
trap 'exit 143' HUP TERM
if [ -r "$LOWER" ] && [ -w "$LOWER" ]; then LOWER_SAVED=$(cat "$LOWER"); case "$LOWER_SAVED" in ''|*[!0-9]*) LOWER_SAVED=;; esac; fi
if [ -r "$VOLUME" ] && [ -w "$VOLUME" ]; then VOL_SAVED=$(cat "$VOLUME"); case "$VOL_SAVED" in 0|1|2|3|4|5|6|7|8|9|10) :;; *) VOL_SAVED=;; esac; fi
[ -z "$LOWER_SAVED" ] || printf '0\n' > "$LOWER"
# Use the exact independent binary session-volume approach from Timespinner.
SESSION=$(mktemp -d /tmp/heman-rgds.XXXXXX) || fail 'Cannot create game session'
export HEMAN_VOLUME_FILE="$SESSION/volume" HEMAN_EXIT_REQUEST="$SESSION/exit-request" HEMAN_INPUT_READY="$SESSION/input-ready"
printf '\003' > "$HEMAN_VOLUME_FILE" || fail 'Cannot initialize volume'
# Do not change the Stock mixer while the game runs; restore the snapshot on exit.
if command -v setsid >/dev/null 2>&1; then
 setsid /bin/sh "$BASE/tools/restore-guard.sh" "$$" "$VOLUME" "$VOL_SAVED" "$LOWER" "$LOWER_SAVED" &
else
 /bin/sh "$BASE/tools/restore-guard.sh" "$$" "$VOLUME" "$VOL_SAVED" "$LOWER" "$LOWER_SAVED" &
fi
WATCH=$!
if command -v python3 >/dev/null 2>&1; then
 python3 -u "$BASE/tools/input-session.py" "$$" "$HEMAN_VOLUME_FILE" "$HEMAN_EXIT_REQUEST" "$HEMAN_INPUT_READY" >"$LOGS/Controls.txt" 2>&1 &
 INPUTPID=$!
else
 echo 'Python 3 absent: SDL volume and exit fallback enabled'
fi
if [ -z "${DISPLAY:-}" ]; then for s in /tmp/.X11-unix/X*; do [ -S "$s" ] && { export DISPLAY=":${s##*/X}";break; }; done; fi
if [ -z "${WAYLAND_DISPLAY:-}" ] || [ ! -S "${XDG_RUNTIME_DIR:-/run}/${WAYLAND_DISPLAY:-none}" ]; then
 for d in "${XDG_RUNTIME_DIR:-/run}" /run /var/run "/run/user/$(id -u)"; do
  for s in "$d"/wayland-*; do [ -S "$s" ] && { export XDG_RUNTIME_DIR="$d" WAYLAND_DISPLAY="${s##*/}";break 2; }; done
 done
fi
if [ -n "${DISPLAY:-}" ]; then export SDL_VIDEODRIVER=x11
elif [ -n "${WAYLAND_DISPLAY:-}" ]; then export SDL_VIDEODRIVER=wayland
else fail 'No X11 or Wayland display found';fi
export SDL_AUDIODRIVER=pulseaudio SDL_VIDEO_CENTERED=1 SDL_VIDEO_WAYLAND_MODE_EMULATION=0
export SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS=1 SDL_GAMECONTROLLERCONFIG="$(cat "$BASE/config/controller.txt")"
export SDL_MOUSE_TOUCH_EVENTS=0 SDL_TOUCH_MOUSE_EVENTS=0
export LIBGL_DRIVERS_PATH="$RT/dri" __EGL_VENDOR_LIBRARY_FILENAMES="$RT/share/50_mesa.json"
# Stock OS uses PulseAudio; avoid routing ARM ALSA through a missing Pulse plugin.
unset ALSA_CONFIG_PATH
export ALSA_PLUGIN_DIR="$RT/lib/alsa-lib"
# Keep the original game/UI screen at 512x384; tune only the CPU raster target.
SCALE=$(cat "$BASE/config/render-scale.txt" 2>/dev/null || printf '75')
case "$SCALE" in 75|100) :;; *) SCALE=75;; esac
export HEMAN_RENDER_WIDTH=512 HEMAN_RENDER_SCALE="$SCALE" LP_NUM_THREADS=4
# Play immediately: the 384x288 direct mode and four workers were verified on RGDS+.
export HEMAN_QUIET_STARTUP=1 HEMAN_INPUT_TRACE=0
[ "$(cat "$BASE/config/input-trace.txt" 2>/dev/null || printf 0)" != 1 ] || export HEMAN_INPUT_TRACE=1
# Keep Mesa cache private to this port, independent of game saves.
if mkdir -p "$BASE/cache/mesa" 2>/dev/null; then
 export MESA_SHADER_CACHE_DIR="$BASE/cache/mesa" MESA_SHADER_CACHE_MAX_SIZE=64M
 unset MESA_SHADER_CACHE_DISABLE
fi
GRAPHICS=$(cat "$BASE/config/graphics-mode.txt" 2>/dev/null || printf 'auto')
case "$GRAPHICS" in auto|fast|safe) :;; *) GRAPHICS=auto;; esac
echo "Graphics policy: $GRAPHICS"
echo "Rendering: logical 512x384, backing scale $SCALE%, fullscreen output"
echo "Audio routing: PulseAudio (native SDL backend)"
echo "Sound cards:"; cat /proc/asound/cards 2>/dev/null || :
echo "DRM nodes:"; ls -l /dev/dri/ 2>/dev/null || :
echo "Other graphics devices:"; ls -l /dev/mali* /dev/rga* 2>/dev/null || :
GPU_DRIVER=
for node in /sys/class/drm/renderD*/device/driver /sys/class/drm/card[0-9]*/device/driver; do
 [ -e "$node" ] || continue
 driver=$(readlink "$node" 2>/dev/null || :)
 driver=${driver##*/}
 echo "DRM kernel driver: $node -> $driver"
 case "$driver" in panfrost|panthor) [ -n "$GPU_DRIVER" ] || GPU_DRIVER=$driver;; esac
done
echo "Pulse server: ${PULSE_SERVER:-auto}; runtime: ${XDG_RUNTIME_DIR:-unknown}"
for ps in "${XDG_RUNTIME_DIR:-/run}/pulse/native" /run/user/*/pulse/native /tmp/pulse-*/native; do
  if [ -S "$ps" ] && [ -z "${PULSE_SERVER:-}" ]; then export PULSE_SERVER="unix:$ps"; break; fi
done
# Device GPU inventory in RC2 confirmed the stock Mali libraries are ARM64.
# This guest is ARM32: do not open a GPU test context or run a scan at launch.

export HEMAN_FB_PROBE_INTERVAL=0
export LOADER_TRACE=0
echo "SDL=$SDL_VIDEODRIVER, DISPLAY=${DISPLAY:-none}, WAYLAND=${WAYLAND_DISPLAY:-none}, volume=3/10"
echo "Input controller mapping: $(cat "$BASE/config/controller.txt")"
run_game(){
  echo "Starting graphics mode $1"
  export HEMAN_DESKTOP_GL="$1" HEMAN_GUEST_STARTED="$SESSION/guest-started"
  rm -f "$HEMAN_GUEST_STARTED"
  "$RT/lib/ld-linux-armhf.so.3" --library-path "$LD_LIBRARY_PATH" "$RT/bin/heman" "$GAME" &
  PID=$!
  if [ "$CHOSEN" = direct ] || [ "$CHOSEN" = compositor ]; then
    guest_pid=$PID
    ( n=0; while [ "$n" -lt 12 ] && [ ! -f "$HEMAN_GUEST_STARTED" ] && kill -0 "$guest_pid" 2>/dev/null; do sleep 1; n=$((n+1)); done
      if [ ! -f "$HEMAN_GUEST_STARTED" ] && kill -0 "$guest_pid" 2>/dev/null; then
        echo "Graphics setup timeout"; kill -TERM "$guest_pid" 2>/dev/null || :; sleep 1; kill -KILL "$guest_pid" 2>/dev/null || :
      fi ) &
    PROBE_GUARD=$!
  fi
  wait "$PID"; STATUS=$?;PID=
  [ -z "$PROBE_GUARD" ] || { kill "$PROBE_GUARD" 2>/dev/null || :; wait "$PROBE_GUARD" 2>/dev/null || :; PROBE_GUARD=; }
  echo "Exit status: $STATUS";return "$STATUS"
}
# No startup GPU probes, synthetic renders or calibration windows. The actual
# RGDS+ RC2 session verified 384x288 direct rendering with four CPU workers.
safe_env(){
 unset HEMAN_COMPOSITOR_SCALE HEMAN_GPU_FULLRES HEMAN_NEAREST_PRESENT HEMAN_TEST_GPU_BACKING HEMAN_TEST_DEFAULT_CONTROLS HEMAN_ADAPTIVE_RASTER HEMAN_DIRECT_PRESENT HEMAN_DIRECT_WIDTH HEMAN_EMULATED_WIDTH HEMAN_TEST_DIRECT HEMAN_TEST_SYNC HEMAN_TEST_BALANCE HEMAN_BENCH_FILE MESA_LOADER_DRIVER_OVERRIDE
 export LD_LIBRARY_PATH="$BASE_LIBS" LP_NUM_THREADS=3
 export SDL_VIDEO_WAYLAND_MODE_EMULATION=0 HEMAN_RENDER_SCALE="$SCALE"
 unset LIBGL_ALWAYS_SOFTWARE GALLIUM_DRIVER
}
compositor_mode(){
 safe_env
 export LIBGL_ALWAYS_SOFTWARE=1 GALLIUM_DRIVER=llvmpipe
 COMP_SCALE=88
 if [ "$GRAPHICS" = fast ]; then COMP_SCALE=75
 elif [ "$SCALE" = 100 ]; then COMP_SCALE=100
 else export HEMAN_ADAPTIVE_RASTER=1
 fi
 export SDL_VIDEO_WAYLAND_MODE_EMULATION=1 HEMAN_COMPOSITOR_SCALE=1 HEMAN_RENDER_SCALE="$COMP_SCALE"
 CHOSEN=compositor
}
safe_env
CHOSEN=safe
if [ "$GRAPHICS" != safe ] && [ "$SDL_VIDEODRIVER" = wayland ]; then
 compositor_mode
 if [ -r "$RT/sdl-small/libSDL2-2.0.so.0" ]; then
   DW=384
   if [ "$SCALE" = 100 ] && [ "$GRAPHICS" != fast ]; then DW=512; fi
   export LD_LIBRARY_PATH="$RT/sdl-small:$BASE_LIBS"
   export HEMAN_EMULATED_WIDTH="$DW" HEMAN_DIRECT_WIDTH="$DW" HEMAN_DIRECT_PRESENT=1 LP_NUM_THREADS=4
   CHOSEN=direct
 fi
fi
# Optional local single-player gem balance. Does not issue transactions or
# modify purchase entitlements. Default is OFF in the public release.
POINTS=$(cat "$BASE/config/offline-points.txt" 2>/dev/null || printf 'off')
if { [ "$POINTS" = on ] || [ "$POINTS" = 999999 ]; } && command -v python3 >/dev/null 2>&1; then
 LD_LIBRARY_PATH= python3 "$BASE/tools/offline-points.py" "$GAME/SaveData/database/Profile_MainSave_0.table" "$BASE/backups/offline-points" || echo 'Offline points: unchanged (refill could not be verified)'
fi
echo "Selected rendering path: $CHOSEN (no startup test screens); llvmpipe workers=$LP_NUM_THREADS"
run_game 1; STATUS=$?
# Only retry a graphics setup failure before the guest starts, never gameplay.
if [ "$CHOSEN" = direct ] && [ "$STATUS" != 0 ] && [ ! -f "$SESSION/guest-started" ]; then
 echo "Direct EGL setup failed before game startup; restoring validated compositor"
 compositor_mode; run_game 1; STATUS=$?
fi
if [ "$STATUS" != 0 ] && [ "$CHOSEN" != safe ] && [ ! -f "$SESSION/guest-started" ]; then
 echo "Compositor setup failed; restoring known fullscreen mode"
 safe_env; CHOSEN=safe; run_game 1; STATUS=$?
fi
if [ "$STATUS" = 4 ] && [ ! -f "$SESSION/guest-started" ]; then
 safe_env; export LIBGL_ALWAYS_SOFTWARE=1 GALLIUM_DRIVER=softpipe
 run_game 1; STATUS=$?
fi
exit "$STATUS"
