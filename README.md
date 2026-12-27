# He-Man — RG DS Plus

**v1.0.6 Final Release** · 27 December 2026

Unofficial standalone compatibility port of He-Man: The Most Powerful Game in the Universe for the Anbernic RG DS Plus, running the original ARMv7 Android game library on Stock Linux. No Android emulator or PortMaster is required.

This is the public, bring-your-own-game release. It includes the ARMHF compatibility runtime, launcher, controller integration, original fan-made launcher icon and wrapper source. It does **not** include the original game binaries, artwork, audio, archives, saved profiles or personal saved data. All original game rights remain with their respective owners; this project is not affiliated with or endorsed by them.

## Install

1. Download the release ZIP, not the repository's automatic source-code ZIP.
2. Extract it and merge the `APPS` folder into the APPS folder on the game SD card (TF2/Roms). Do not delete the existing folder.
3. Put your own legitimately obtained, compatible `He-Man-v1.0.3.apk` and `Cache.7z` into `APPS/HeMan_RGDSPlus/input/`.
4. Launch He-Man from the Stock OS APPS menu. First launch prepares the data automatically.

See [INSTALL.md](INSTALL.md) for the exact required files, save preservation and troubleshooting. Already prepared game installations do not need to import the files again. The `SOURCE` folder is for developers, not the handheld.

## Optional offline gem refill (disabled by default)

This optional single-player feature replenishes the local earnable gem balance to at least 999,999 on each launch. It does not modify the APK, communicate with purchase services, or grant paid entitlements.

1. Launch the game normally, create a profile/save, then quit.
2. On the SD card, open `APPS/HeMan_RGDSPlus/config/offline-points.txt` in a text editor.
3. Replace `off` with `on` and save the text file.
4. Launch He-Man again. The refill runs only when a compatible existing profile is found.

To disable later refills, change `on` back to `off`. This does not remove existing gems. The first unmodified profile is backed up in `APPS/HeMan_RGDSPlus/backups/offline-points/`. No other profile fields are changed; unsupported or missing profiles are skipped. Back up your saves before enabling. The refill needs Python 3 (present on the tested Stock OS); without it, gameplay starts normally but the refill does not run. This is a finite balance, replenished on launch, not an unlimited live balance.

## Controls

| RG DS Plus | Default gameplay |
|---|---|
| D-pad / left stick | Move |
| B | Jump / double jump when available |
| Y | Attack (tap or hold to repeat) |
| A | Directional dash |
| X | I Have the Power (when charged) |
| L1 / L2 | Dash left |
| R1 / R2 | Dash right |
| Start | Pause |
| Select | Toggle menu cursor / gameplay |
| Start + Select (hold 1.5 s) | Quit |
| Volume +/- | Adjust volume (starts at 3/10) |

Menus: D-pad/left stick moves the pointer; any face button or Start taps.
On the "Swipe screen to take your chance" prompt, use a face button or shoulder/trigger.
Default controls are selected at launch. Classic can still be selected in the in-game settings; its attack handling is supported.

## Final release

- Quiet startup: no GPU calibration, colour test or synthetic benchmark screens.
- Device-verified direct 384×288 rendering, 512×384 logical canvas and full 1024×768 display; compositor upscale, no cropped or zoomed artwork.
- Four software rendering workers, swap interval 0, no extra FPS cap, no overclock or game-speed changes.
- Smooth, accurate cursor with 4-pixel taps and up to 500 physical pixels/s on hold.
- Physical volume controls; initial volume 3/10; lower screen disabled and system state restored on exit.
- Safe graphics fallback before game startup if the preferred surface fails.

The final console session reported approximately **30.2 FPS over 10 minutes** (18,300 frames in 605 seconds), with a median measured window of 32.2 FPS and a fastest window of 57.5 FPS. This is a real-world session, not a standardized benchmark. Actual FPS varies with the scene; 60 FPS and zero latency are not promised.

See [CHANGELOG.md](CHANGELOG.md), [TEST_REPORT.md](TEST_REPORT.md), [CREDITS.md](CREDITS.md) and [SOURCE/BUILD.md](SOURCE/BUILD.md). Wrapper code is GPL-3.0; bundled components retain their own licenses.

## Repository versus release
The repository contains wrapper sources, scripts, settings and notices. The ready-to-install runtime lives in the versioned release ZIP because the bundled libraries are large. Download that ZIP from Releases rather than cloning this repository to the SD card.
