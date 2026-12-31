# lag

LAG: Lightweight Audiovisual Gadget

## Updating

Use Help > Check for updates, or run `lag --update`. LAG only goes online when you ask.

## Releasing

1. Raise `VERSION` in `CMakeLists.txt`, for example to 0.2.0.
2. Build the release preset, then run `cpack` in `build/release`.
3. Publish a GitHub release tagged `v0.2.0` with `lag-windows-x64.zip` and
   `lag-windows-x64.zip.sha256` attached. Keep those names: the updater looks for them.
