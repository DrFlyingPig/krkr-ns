<div align="center">

# KRKR-ns

[中文](README.md) | English

**KiriKiri visual novel engine port for Nintendo Switch**

**`⚠️ Experimental project; stability is not guaranteed. ⚠️`**

Porting baselines: [krkrsdl2](https://github.com/krkrsdl2/krkrsdl2) `bf207f2` and [krkrz](https://github.com/krkrsdl2/krkrz) `b11c43`; compatibility work is informed by Kirikiroid2.

[![Release](https://img.shields.io/github/v/release/DrFlyingPig/krkr-ns?style=flat-square)](https://github.com/DrFlyingPig/krkr-ns/releases/latest)
[![License](https://img.shields.io/badge/license-MIT-green?style=flat-square)](LICENSE)
![Platform](https://img.shields.io/badge/platform-Nintendo%20Switch-red?style=flat-square)

**[⬇️ Download the NRO](https://github.com/DrFlyingPig/krkr-ns/releases/latest)**

</div>

---

## 📖 Overview

KRKR-ns is a Nintendo Switch port of the KiriKiri / KRKR visual novel engine. It is based on krkrsdl2 and uses Kirikiroid2 as a compatibility reference. The launcher currently uses `.xp3` files as game entries and can read resource archives and files in the game directory. Some plugins, formats, and APIs remain subject to compatibility limits.

The built-in light-themed library supports controller and touch input. Each game can have its own preview image, icon, and display name. Browsing and changing the selection only updates the library; game resources are loaded after you choose **Start Game**. Selecting **Exit Game** returns to the library so you can choose another title.

## ⬇️ Installation and use

> ⚠️ **Important: paths on a real Switch must not contain Chinese characters.**
>
> The game directory, the `.xp3` entry filename, and the actual resource path on the SD card must use ASCII names such as English letters, numbers, and underscores. For example: `sdmc:/switch/KRKR-ns/Game/Game01/data.xp3`.
>
> Renaming a game directory changes how saves and artwork settings are matched. Back up saves before renaming it. Avoid renaming resources inside an XP3 archive; when loose resources must be renamed, also check every script reference.

1. Download `krkrsdl2.nro` from [Releases](https://github.com/DrFlyingPig/krkr-ns/releases/latest) and place it in `sdmc:/switch/KRKR-ns/`. When upgrading, replace the NRO while keeping your games, saves, and artwork settings.
2. **Real Switch:** open HBMenu in full-memory mode. In most setups, hold `R` while launching an installed game and then load the NRO; launching from the Album generally provides less memory. The entry button can be changed through the [Atmosphère configuration](https://github.com/Atmosphere-NX/Atmosphere/blob/master/config_templates/override_config.ini).
3. **Emulator:** load the NRO directly. The SD-card paths below refer to the emulator's virtual SD-card directory.
4. Put each game under `sdmc:/switch/KRKR-ns/Game/<GameFolder>/` using the naming rules above. Keep the original directory structure and script references. Select a game in the library and press `A` to start it; press `X` to choose an `.xp3` entry. Other `.xp3` files in the same directory are mounted as resource archives, and the last selected entry is preferred on the next launch.
5. Saves are separated by game directory under `sdmc:/switch/KRKR-ns/saves/<GameFolder>/`. Multiple entry archives in one game directory share that save directory.
6. Put custom artwork in `sdmc:/switch/KRKR-ns/Artwork/`. Select a game in the library, press `X`, then press `→` on the D-pad to open artwork settings. Choose a preview image and icon from the game or your custom artwork. Your choices are saved automatically.

> **Entry requirement:** the launcher currently requires an `.xp3` entry. A loose directory containing only `startup.tjs`, without an `.xp3`, cannot yet be launched directly from the library.
>
> **Display names:** add `gameAliases["Game01"] = "中文显示名称";` to `sdmc:/switch/KRKR-ns/Names.tjs` to change a library label without changing the directory name.

**Save compatibility**  Back up the entire `saves` directory before upgrading. Games with automatic format selection keep using existing standard BMP or KDT saves when the engine recognizes them. Some games use DataPack for progress or voice settings. Compatibility with encrypted PC saves depends on the game's format and encryption parameters.

**Rendering**  By default, the CPU composites the scene and OpenGL ES draws native E-mote animations. The default frame rate cap is 60 fps. The engine checks the game's `Kirikiroid2Preference.xml` first, then looks up missing settings in `sdmc:/switch/kirikiroid2/.preference/GlobalPreference.xml`. To cap the frame rate at 30 fps, use `<Preference><Item key="fps_limit" value="30"/></Preference>`.

Full GPU composition is experimental. To enable it for all games, create `renderer-gl.txt` in `sdmc:/switch/KRKR-ns/`. To enable it for individual games, list their directory names in `gpu-compose-games.txt` in the same folder, one per line. If layers disappear or the picture looks wrong, remove the file or the affected entry and restart the game. Setting `renderer=opengl` in XML alone retains the default hybrid mode.

Diagnostic logs are stored in `sdmc:/switch/KRKR-ns/log/`, with the three most recent logs kept automatically.

To build locally, prepare devkitPro / devkitA64, the Switch dependencies (including liblz4, libwebp, and libpng), CMake/Ninja, and FFmpeg, then configure the tool paths in the build scripts. The FFmpeg build script is [build_ffmpeg_switch.sh](tools/build_ffmpeg_switch.sh). Run `build_nro.sh` to create `build-switch/krkrsdl2.nro`; add `--no-emu-copy` to skip copying it to the emulator.

## Controls

Use the handheld controls, a Joy-Con pair, a Pro Controller, or one Joy-Con held sideways. To register a single sideways Joy-Con, open **Controllers → Change Grip/Order** on the Switch and press `SL + SR` on that Joy-Con. Press `+` or `−` in the library to see the controls. [Nintendo's Joy-Con grip guide](https://www.nintendo.com/ph/support/switch/controller/joycon/joycon_useage.html)

| Screen | Default controls |
| --- | --- |
| Library | D-pad or left stick to select, `L / R` or Left/Right to page, `A` to start, `B` to open the exit prompt on the home screen or go back in a submenu, `X` for launch options, and `Y` to rescan |
| In game | Left stick moves the pointer, `A / B` send left/right mouse clicks, `X / Y` send Enter/Space, and `+` sends Esc |
| In-game navigation | D-pad sends the arrow keys. Right stick scrolls vertically and `L / R` scroll up/down one step |
| Game shortcuts | Hold `ZR` or press and hold the left stick for Ctrl to skip. `−` sends F5 to quick-save, and `ZL` or a right-stick press sends F7 to quick-load |
| Engine popup menus | D-pad or left stick to navigate, `A` to confirm, and `B` or `+` to go back |

When holding a single Joy-Con sideways, the right, bottom, top, and left face buttons act as `A / B / X / Y`. `SL / SR` act as `L / R`, holding down the stick sends Ctrl, and `+` or `−` sends Esc in games. Each game determines what it does with arrow keys, scrolling, and shortcuts.

## ✅ Implemented features


**Library and interface**

- The light-themed game library supports controllers and touch input, paging, entry selection, and rescanning.
- Automatically selects and remembers a game's entry file, with optional custom display names.
- Browsing and switching games does not scan game resources; loading starts after **Start Game** is selected.
- Preview images and icons can come from the game or from SD-card artwork, with paging, automatic cropping, reset-to-default, and persistent settings.
- Return to the library after exiting a game or encountering a startup script error. If memory runs low during startup, the launcher offers a retry.

**Game execution and saves**

- Supports common KRKR / KAG games and multiple resource archives in a game directory.
- Supports game settings, choices, confirmation dialogs, and quick-save / quick-load confirmation flows; the exact behavior still depends on game compatibility.
- Provides popup menus for games that use `MenuItem`, including submenus, checkboxes, radio items, disabled/hidden states, per-window menus, and shortcuts through controller, keyboard, or touch input.
- Keeps saves separate per game, rotates quick-save backups, and refreshes thumbnails when you overwrite a save.
- Reads and writes DataPack saves and settings, with support for compression, encryption, checksums, attachments, and JPEG and PNG thumbnails.
- Loads patches and translation resources with priority and resolves resources by directory to avoid mixing same-named images from different games.
- Improves Chinese and Japanese script and font compatibility; games that provide a decryption script may be able to read encrypted archives through that script.

**Graphics, animation, and audio/video**

- Supports backgrounds, character art, text, choices, and common transitions while preserving the game's aspect ratio.
- Native E-mote supports animated characters, title sequences, and some PSB v4 and MDF-compressed models. Non-looping animations can play to completion. When skipping is enabled, a click advances to the next synchronization point.
- AlphaMovie supports transparent playback, looping, and frame skipping. It can reuse decoded frames when seeking.
- Includes the native LayerExRaster plugin for script-driven ripple effects used by some scene transitions.
- Music and voice support WAV, OGG, Opus, and some AAC/M4A and MP3 content, including files whose extension does not match the actual audio format. Video support includes parts of WMV, MP4, and MPEG, with volume control for video playback.
- Video can seek by time or frame and loop a selected segment while retaining its playing or paused state.
- Variable-speed playback and multi-track switching are not currently supported; an audio codec that works in video does not necessarily work as a standalone audio file.
- Includes common text rendering, script parsing, save, and font plugins; some plugins and formats are still unsupported.
- Enables the built-in shrink plugin with each engine, providing `Layer.shrinkCopy` and `Layer.shrinkCopyFast` for thumbnails and font resizing. Compatibility plugin loaders call the native built-in registry.

**Performance and stability**

- Caches displayed text, images, and game resources to reduce repeated reads and drawing during library and menu use.
- Uses process memory and the reference's `memusage` setting to budget resource caches on Switch, and buffers small extraction-filtered XP3 files before decoding.
- In full-memory mode, the engine automatically caches some images from XP3 archives when memory permits. A game's own cache settings take precedence. Create `sdmc:/switch/KRKR-ns/no-imagecache.txt` to disable automatic caching.
- Some indexed PNGs decode faster. In supported games, the engine can preload the background when resuming a save. Large images and frequent autosaves can still cause brief pauses.
- Pointer presses can register sooner once the game has seen the new pointer position and redrawn the screen.
- In OpenGL mode, synchronously loaded images share texture resources across bitmaps, layers, and the image cache, including hidden layers prepared ahead by the game. Pixel edits and unsupported driver paths retain CPU handling.
- When only part of an E-mote animation changes, the engine can read back just that region to reduce copying between layers.
- Requests system CPU boost during software-rendered game sessions and normal performance mode for OpenGL sessions. Internal maintenance timers advance on the main loop, with the complete frame budgeted before waiting for the configured frame rate.
- Skips GPU synchronization locks for CPU-only bitmap access and uses libpng with native ARM NEON support on Switch. Bilinear additive-alpha stretch and constant-opacity affine blending also use native NEON.
- In OpenGL mode, supported ordinary layers compose directly into a persistent GPU canvas. Groups compose their children before applying opacity once, with temporary GPU textures reused between updates. Transitions and special blends retain their existing handling.
- Reports image loading and decoding errors, with a custom-artwork alternative for images that cannot be previewed.
- Fixes audio underruns in some video playback cases and improves end-of-video audio handling and resource cleanup.
- Fixes stalled Switch audio-buffer waits that could freeze some opening movies.
- Cleans up windows, audio, timers, and events when leaving a game, improving recovery after script cleanup errors and return to the library.
- Fixes object-cleanup crashes in quick-load flows for some games and improves resource release when videos are closed and reopened.
- Automatically retains the three most recent diagnostic logs.

## 🗂 Architecture

The `data/`, `external/`, and `src/` paths below are relative to `krkrsdl2/`.

| Component | Responsibility |
| --- | --- |
| Launcher | `data/startup.tjs` provides the game list, entry selection, and artwork UI; the `LauncherArtwork` module scans images, creates thumbnails, and saves choices. |
| Engine core | `external/krkrz/` handles TJS2 scripts, layers and bitmaps, resource archives, and DataPack saves. |
| Switch platform layer | `src/core/` connects windows, input, drawing, files, and audio. SDL2 and libnx adapt the engine to Switch; FAudio outputs audio, while FFmpeg is the fallback decoder for video, video audio, and standalone audio. |
| Native E-mote | `emote-native/replacement/emoteplayer/` loads models, evaluates animations, and draws them onto game layers. |
| Built-in plugins | `src/plugins/` includes AlphaMovie, LayerExRaster, text rendering, and script parsers compiled into the NRO. |
| Script compatibility layer | `compat-patches/system/` contains platform compatibility scripts packaged in RomFS with the launcher and font; SD-card patches can override the bundled versions. |

The launcher and games share one engine. Browsing the library updates only the UI; the selected entry and its resources are loaded after **Start Game**. Exiting a game rebuilds the engine state before returning to the library.

Repository layout:

```text
KRKR-ns/
├── krkrsdl2/                       # Engine source
│   ├── external/
│   │   ├── krkrz/                  # KRKRZ core: scripts, layers, bitmaps, archives
│   │   └── ...                     # SDL2, FAudio, simde, zlib, and other dependencies
│   ├── src/
│   │   ├── core/sdl2/              # Entry point, presentation, logs, artwork handling
│   │   │   ├── SDLEntrypoint.cpp
│   │   │   ├── SDLApplication.cpp
│   │   │   └── LauncherArtwork*    # Artwork scanning, decoding, thumbnails, settings
│   │   ├── core/base/sdl2/         # Files, storage, scripts, plugin loading
│   │   ├── core/visual/sdl2/       # Windows, drawing, layers, video playback
│   │   ├── core/sound/sdl2/        # Audio output and decoding
│   │   ├── core/environ/sdl2/      # Lifecycle, events, threads, system information
│   │   ├── core/msg/sdl2/          # Messages and dialogs
│   │   ├── core/utils/sdl2/        # Clipboard and platform utilities
│   │   ├── plugins/                # AlphaMovie, LayerExRaster, text, saves
│   │   ├── resources/nswitch/      # NRO platform resources
│   │   └── config/                 # Build source manifests
│   ├── data/
│   │   ├── startup.tjs             # Game-library launcher
│   │   ├── launcher/               # Launcher logo and default artwork
│   │   └── notosanssc.ttf          # Bundled Chinese font
│   ├── CMakeLists.txt              # Switch build configuration
│   └── meson.build                 # Upstream build configuration
├── emote-native/replacement/emoteplayer/  # Native E-mote for Switch
├── compat-patches/system/          # TJS compatibility scripts packed into RomFS
├── tools/                          # FFmpeg dependency build script and patch
├── out/                            # Local FFmpeg dependencies and debug symbols
├── build-switch/                   # Local build directory containing krkrsdl2.nro
└── build_nro.sh                    # Build, package, and emulator deployment entry point
```


## 📄 License

The project's own code is released under the [MIT license used by krkrsdl2](LICENSE). Upstream and third-party components, including krkrz, FAudio, SDL2, FFmpeg, simde, zlib, FreeType, libjpeg-turbo, libpng, libogg/libvorbis, and libopus, retain their original licenses and notices in their component directories. TinyXML2 retains the zlib license in its source headers.

DataPack uses LZ4 and xxHash. See the [third-party notices](krkrsdl2/external/krkrz/base/DataPack.NOTICES.txt). Licensing for the legacy E-mote port, AlphaMovie, and LayerExRaster is documented in [E-mote license](krkrsdl2/src/plugins/emoteplayer/UPSTREAM-LICENSE.txt), [AlphaMovie license](krkrsdl2/src/plugins/alphamovie/LICENSE.krkrsdl3), and [LayerExRaster license](krkrsdl2/src/plugins/layerexraster/LICENSE.krkrsdl3). Archive support and its dependencies retain the notices provided with their source directories. FFmpeg source versions and build options are documented in [build_ffmpeg_switch.sh](tools/build_ffmpeg_switch.sh).

**This project does not include or distribute any commercial game assets.**
