<p align="center">
  <img src="assets/lag_256.png" width="128" alt="LAG logo">
</p>

# LAG

[![Build](https://github.com/Hale-Software/lag/actions/workflows/build.yml/badge.svg)](https://github.com/Hale-Software/lag/actions/workflows/build.yml)
[![License: GPL v3](https://img.shields.io/badge/license-GPLv3-blue.svg)](LICENSE.txt)

LAG (Lightweight Audiovisual Gadget) is a small video and audio player where nearly everything is a plugin: file formats, decoders, even the window.

LAG is in early development. There are no releases yet, so you need to [build it](#building). It is developed on 64-bit Windows.

## Features

- Plays the video and audio formats FFmpeg supports, from files or URLs
- Decodes video on the graphics chip when it can, and on the CPU when it can't
- Qt window with a playlist, or a plain SDL window when Qt isn't available
- Text commands while it plays, typed or from a script
- A plugin API in a single header, with no FFmpeg or Qt types in it

## Using LAG

```
lag [options] [files or URLs]
```

| Option | What it does |
| :--- | :--- |
| `--start-time=TIME` | Start at 90, 1:30 or 1:02:03 (first file only) |
| `--start-paused` | Open the first file paused |
| `--volume=PERCENT` | Volume from 0 to 150 |
| `--mute` | Start with the sound off |
| `-f`, `--fullscreen` | Start in fullscreen |
| `-L`, `--loop` | Start again after the last file |
| `--play-and-exit` | Close after the last file |
| `--software` | Decode on the CPU, not the graphics chip |
| `-I`, `--intf=NAME` | Interface to use: `qt` or `sdl` |
| `--extraintf=NAME` | Also run a second control, such as `console` |
| `--log-file=FILE` | Also write the log to this file |
| `--update` | Install the newest version of LAG, then exit |
| `-h`, `--help` | Show the options |
| `--version` | Show the version |

### Keyboard

| Key | Action |
| :--- | :--- |
| Space | Play or pause |
| Left / Right | Skip 5 seconds back or forward |
| Up / Down | Volume |
| M | Mute |
| F | Fullscreen |
| Esc | Leave fullscreen |
| O | Open a file |

Only in the Qt window:

| Key | Action |
| :--- | :--- |
| Ctrl+O | Add to the playlist |
| P / N | Previous or next file |
| T | Always on top |
| Ctrl+L | Show the log |
| Ctrl+Q | Quit |

### Console

`lag --extraintf=console movie.mp4` takes commands such as `pause`, `seek +10` and `status` while the file plays. Type `help` for the full list.

### Log

When something doesn't play, look in **View > Log**. You can filter it, search it, copy it or save it to a file. `--log-file=lag.txt` writes the log to disk while LAG runs, which also works without the Qt window and keeps the messages from before a crash. Each run replaces the file.

If you report a bug, attach the log. It can contain file names, so check it first.

## Updating

Use Help > Check for updates, or run `lag --update`. LAG only goes online to update when you ask.

## Building

You need:

- Windows 10 or later, 64-bit
- [Visual Studio 2022](https://visualstudio.microsoft.com/) with **Desktop development with C++**, which includes CMake and Ninja
- [vcpkg](https://learn.microsoft.com/vcpkg/get_started/get-started), which downloads and builds SDL 3 and FFmpeg for you
- [Qt 6](https://www.qt.io/download-qt-installer-oss) for MSVC 2022 64-bit. This is optional: without it you get the SDL window.

Open **x64 Native Tools Command Prompt for VS 2022** and run these, with your own vcpkg and Qt folders:

```bat
git clone https://github.com/Hale-Software/lag
cd lag
set "VCPKG_ROOT=C:\vcpkg"
cmake --preset release -DCMAKE_PREFIX_PATH=C:/Qt/6.11.1/msvc2022_64
cmake --build --preset release
build\release\lag.exe
```

The first configure compiles FFmpeg, so it takes a while. Use `debug` instead of `release` for a debug build.

<details>
<summary>Saving your Qt folder, for example to build inside Visual Studio</summary>

Put this in `CMakeUserPresets.json` next to `CMakePresets.json`, then use the `my-debug` preset. Git ignores the file.

```json
{
  "version": 3,
  "configurePresets": [
    {
      "name": "my-debug",
      "inherits": "debug",
      "cacheVariables": { "CMAKE_PREFIX_PATH": "C:/Qt/6.11.1/msvc2022_64" }
    }
  ],
  "buildPresets": [
    { "name": "my-debug", "configurePreset": "my-debug" }
  ]
}
```

</details>

## Writing a plugin

A plugin can add a file format, a decoder, an interface or a controller. To make one called `foo`:

1. Create `plugins/foo/foo_plugin.cpp`. [`plugins/wav/wav_plugin.cpp`](plugins/wav/wav_plugin.cpp) is a complete example with no outside libraries.
2. Include `lag_plugin.h` and register what you offer:

   ```cpp
   LAG_PLUGIN(registry) {
       registry.addDemuxer("foo", 100, openFoo);
   }
   ```

3. Add `add_plugin(foo)` to `CMakeLists.txt`.

LAG tries plugins from the highest score to the lowest, and moves on when one returns null. FFmpeg's score is 10, so anything higher goes first. [`api/lag_plugin.h`](api/lag_plugin.h) documents the whole API.

To write to LAG's log, include [`lag_log.h`](api/lag_log.h) and call `logInfo`, `logWarning`, `logError` or `logDebug`.

The API is still changing. LAG only loads plugins built for its exact `kPluginApiVersion`.

## Where things are

| Folder | Contents |
| :--- | :--- |
| `api/` | The headers plugins include |
| `src/` | The player, plugin loader, options and SDL window |
| `plugins/` | The FFmpeg, Qt, console and WAV plugins |
| `assets/` | Icons |

## Contributing

Bug reports, ideas and pull requests are welcome. For anything large, open an issue first. Keep each pull request to one topic, and say what you tested and on which system.

## Releasing

1. Raise `VERSION` in `CMakeLists.txt`, for example to 0.2.0.
2. Build the release preset, then run `cpack` in `build/release`.
3. Publish a GitHub release tagged `v0.2.0` with `lag-windows-x64.zip` and
   `lag-windows-x64.zip.sha256` attached. Keep those names: the updater looks for them.

## License

LAG is free software under the [GNU General Public License v3.0](LICENSE.txt).
