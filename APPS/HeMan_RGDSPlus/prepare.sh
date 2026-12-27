#!/bin/sh
set -eu
BASE="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
RT="$BASE/runtime"; GAME="$BASE/gamedata"; IN="$BASE/input"
if { [ -f "$GAME/.ready-v103" ] || [ -f "$GAME/READY-V103.txt" ]; } && [ -s "$GAME/lib/armeabi-v7a/libnative-activity.so" ] && [ -s "$GAME/game.apk" ] && [ -d "$GAME/screen-xlarge" ] && [ -d "$GAME/sounds" ]; then
    echo "Preconfigured game data found."
    mkdir -p "$GAME/SaveData"
    exit 0
fi
APK="$IN/He-Man-v1.0.3.apk"; CACHE="$IN/Cache.7z"
[ -s "$APK" ] && [ -s "$CACHE" ] || { echo "Copy He-Man-v1.0.3.apk and Cache.7z into $IN, then launch again."; exit 2; }
if command -v sha256sum >/dev/null 2>&1; then
    printf '%s  %s\n' '8c6f24d7e4d765b8c1ea1f8faaa4dbd6afc02e7de56159498ad965b34d925557' "$APK" | sha256sum -c -
    printf '%s  %s\n' 'e3a12455f8ef8a11b73cb29814adc4027e5f038b92797161895ec4d6aa714ae9' "$CACHE" | sha256sum -c -
fi
STAGE="$BASE/.prepare"; mkdir -p "$STAGE/unpack" "$STAGE/game"
seven(){ "$RT/lib/ld-linux-armhf.so.3" --library-path "$RT/lib" "$RT/bin/7za" "$@"; }
echo "Preparing game files on first launch. This may take several minutes."
seven x -y -o"$STAGE/unpack" "$CACHE" >/dev/null
OBB="$STAGE/unpack/com.chillingo.heman.android.rowgplay/main.103.com.chillingo.heman.android.rowgplay.obb"
[ "$(wc -c < "$OBB")" = 216016727 ] || { echo 'Wrong OBB size';exit 2; }
seven x -y -o"$STAGE/game" "$OBB" >/dev/null
seven x -y -o"$STAGE/game" "$APK" 'lib/armeabi-v7a/libnative-activity.so' 'assets/*' >/dev/null
cp "$APK" "$STAGE/game/game.apk"
mkdir -p "$STAGE/game/SaveData"
[ -d "$STAGE/game/screen-xlarge" ] && [ -d "$STAGE/game/sounds" ] && [ -s "$STAGE/game/lib/armeabi-v7a/libnative-activity.so" ] || exit 3
if [ -d "$GAME" ]; then echo "Existing game folder is not marked prepared; please preserve it and check log.";exit 3;fi
touch "$STAGE/game/.ready-v103"
mv "$STAGE/game" "$GAME"
rm -rf "$STAGE/unpack"
rmdir "$STAGE" 2>/dev/null || :
echo 'Game data prepared successfully.'
