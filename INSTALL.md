# Installation and support — v1.0.6

**Target:** Anbernic RG DS Plus, Stock Linux OS (ARM64 host; ARMHF compatibility runtime). Not an Android APK, not PortMaster, not a generic PC executable.

## New installation
Extract the release ZIP. Copy its APPS folder to the game SD card, merging it with the existing APPS folder. Preserve the folder structure:
```
APPS/
  He-Man.sh
  Imgs/He-Man.png
  HeMan_RGDSPlus/
    input/
      He-Man-v1.0.3.apk
      Cache.7z
    runtime/
    config/
    launch.sh
    prepare.sh
```
The two original game archives are **not** in the public download. Supply your own exact compatible files, with these names:
- He-Man-v1.0.3.apk — SHA-256: 8c6f24d7e4d765b8c1ea1f8faaa4dbd6afc02e7de56159498ad965b34d925557
- Cache.7z — SHA-256: e3a12455f8ef8a11b73cb29814adc4027e5f038b92797161895ec4d6aa714ae9

The cache archive must contain the matching v103 game expansion. Other versions, regions, edited APKs or repacked cache archives are not supported by this installer. Do not fetch game files from unofficial sources. Allow at least 700 MB free after copying the release and donor files to accommodate first-launch staging and extraction. Launch from APPS and allow the first preparation to finish. Do not power off during extraction.

## Upgrade
Exit the game. Back up the entire HeMan_RGDSPlus directory first. Merge APPS over the existing installation; do not delete the old gamedata or saves. The launcher recognizes the prepared game data and does not extract it again. Saves live in APPS/HeMan_RGDSPlus/gamedata/SaveData/. SOURCE and documentation are not needed on the SD card.

## Personal-to-public migration
The public release ships with the refill setting off. Merging over a personal installation replaces the config with off; existing gem balances in saves are not reset. To opt in again, follow the instructions below. Back up saves before upgrading.

## Optional offline gem refill (disabled by default)

This optional single-player feature replenishes the local earnable gem balance to at least 999,999 on each launch. It does not modify the APK, communicate with purchase services, or grant paid entitlements.

1. Launch the game normally, create a profile/save, then quit.
2. On the SD card, open `APPS/HeMan_RGDSPlus/config/offline-points.txt` in a text editor.
3. Replace `off` with `on` and save the text file.
4. Launch He-Man again. The refill runs only when a compatible existing profile is found.

To disable later refills, change `on` back to `off`. This does not remove existing gems. The first unmodified profile is backed up in `APPS/HeMan_RGDSPlus/backups/offline-points/`. No other profile fields are changed; unsupported or missing profiles are skipped. Back up your saves before enabling. The refill needs Python 3 (present on the tested Stock OS); without it, gameplay starts normally but the refill does not run. This is a finite balance, replenished on launch, not an unlimited live balance.

## Optional graphics configuration
Default is auto, render scale 75, input trace off. No edits are necessary.
- config/graphics-mode.txt: auto (default), fast (384×288 priority), safe (fullscreen fallback).
- config/render-scale.txt: 75 (default), 100 (512×384 direct quality preference in auto, potentially slower).
- config/input-trace.txt: 0 (default), 1 (detailed logs).
If the preferred direct surface cannot be initialized, startup automatically tries the previous stable path. Once the guest has started it is not relaunched automatically.

## Support
Physical volume starts at 3/10. Start + Select held for 1.5 seconds quits. A guest that fails to shut down promptly is terminated after a bounded timeout; the launcher restores console state. For issues, share APPS/HeMan_RGDSPlus/logs/latest.log after redacting personal paths if necessary. Do not upload game archives or saved profiles. The title is an offline single-player game; online or paid-purchase services are not provided.
