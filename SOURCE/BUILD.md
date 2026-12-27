# He-Man RGDS+ v1.0.6 source
This wrapper uses the GPL-3.0 portbase scaffold from https://github.com/EapRules/mc3-native-arm and game-specific compatibility behavior documented in https://github.com/gmejia11/he-man_vita (MIT). It does not contain proprietary game data or game source code.
The release binary was cross-compiled for ARMv7 hard-float Linux with GCC 14.2.0, using Debian 13 ARMHF development headers and libraries. It loads the original Android ARMv7 soft-float ELF using the compatibility loader.
Build with Debian ARMHF cross compiler, SDL2, libzip, zlib, libbsd and their dependencies:
    cd heman
    make CROSS=arm-linux-gnueabihf- PKG_CONFIG=arm-linux-gnueabihf-pkg-config
The package ships a matching private ARMHF glibc runtime. Do not mix it with the console's ARM64 libc. The Debian binary packages and corresponding sources can be obtained from https://deb.debian.org/debian/ (see runtime licenses). The unmodified 7-Zip ARMHF extractor is from Debian 13.

RC2 private SDL mode list patch (zlib license; modified copy, same version):
  Source: SDL2 2.32.4, src/video/wayland/SDL_waylandvideo.c, mode_list[].
  Original Debian package: libsdl2-2.0-0_2.32.4+dfsg-1_armhf.deb.
  Run: python3 patch-private-sdl.py ORIGINAL_LIBSDL2 OUTPUT_LIBSDL2
  The script checks the exact original digest and unique mode table before
  changing three 4:3 modes. Load the output only for the isolated small-mode
  probes and a verified chosen direct mode. Keep the unmodified SDL2 library
  in the original runtime and use it for all fallbacks.

v1.0.6: normal launch no longer runs graphics calibration. The stock device
confirmed the RC2 direct 384x288 mode with LP_NUM_THREADS=4. The source
retains explicit developer-only test commands for future diagnostics.
The public launcher includes an opt-in, offline local profile gem refill, disabled by default. It runs only with config/offline-points.txt set to on (legacy 999999 also supported). The helper is included under session-tools and tools. It does not modify paid entitlements or transactions. No original game content or saved profiles are distributed.
