# Changelog

## v1.0.6 — Final (27 December 2026)

- Finalizes the device-tested quiet-startup build; no normal-launch diagnostics, calibration or GPU test screens.
- Direct 384×288 Wayland surface, four llvmpipe workers and single compositor upscale. Uncapped compatibility presentation; no forced 60 FPS or higher game speed.
- Reduces per-frame drawable-size queries and repetitive synchronous input logging.
- Cursor max physical speed raised from 420 to 500 px/s; acceleration reaches full speed in 400 ms rather than 450 ms. Precise taps, smooth acceleration, instant stop and diagonal normalization remain.
- Preserves the established working controller mapping, jump swipe, simultaneous movement/actions, Classic attack fix, game-over recovery touch, default startup control mode and physical volume behavior.
- Full standalone runtime and original fan-made icon; separate private and BYOG public packages.
- Game-specific data is excluded from the public package. An optional offline gem refill is included, disabled by default; enable it only if desired. The game executable is unchanged.

Earlier development resolved initial lag, touchscreen menu/gameplay input, correct aspect ratio, sound, physical volume buttons, Classic controls and game-over recovery. RC1/RC2 were internal performance iterations. This release intentionally keeps the final device-tested executable unchanged.
