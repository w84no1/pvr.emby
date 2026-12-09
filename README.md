# pvr.emby

A native C++17 **Kodi 21 (Omega) & Kodi 22 (Piers)** binary PVR client add-on that uses **Emby Server** as its Live TV and DVR backend.

## About This Project

I am a software developer with over 20 years of experience, and this add-on started purely as an experiment to test what can be built with AI. **Antigravity** (Google DeepMind's agentic AI coding assistant) designed, wrote, debugged, and packaged the entire implementation—including the C++17 Emby client core, disk-backed Live TV timeshift ring buffer, Kodi 21/22 adapter layer, cross-platform build scripts, and GitHub Actions CI pipeline.

From an empty directory to a working Live TV PVR add-on with pause/rewind/fast-forward timeshift and fast channel zapping running on both Windows (Kodi 21) and NVIDIA SHIELD Android TV (Kodi 22), the plugin itself took **~1.5 hours of active development and debugging (~59 minutes of actual AI coding/build time)** over a single ~3-hour evening including live TV testing (not counting the time spent later setting up GitHub and multi-platform CI releases).

Because it has been working reliably as my daily driver for Live TV through Kodi (on both Windows and NVIDIA SHIELD Android TV), I decided to make the repository public in case someone else in the community finds it useful.

## Download & Install (`v0.2.0-beta`)

Prebuilt `.zip` packages are published on the [**Releases page**](https://github.com/w84no1/pvr.emby/releases).

1. Download the `.zip` matching your **Kodi version** (`kodi21-omega` for Kodi 21.x, or `kodi22-piers` for Kodi 22.x) and **device**:
   - **Windows (x64)**: `*-windows-x86_64.zip`
   - **Android / NVIDIA SHIELD / Fire TV (64-bit)**: `*-android-aarch64.zip`
   - **Android (32-bit ARM)**: `*-android-armv7.zip`
   - **Linux / LibreELEC (x64 / ARM64 / ARMv7)**: `*-linux-x86_64.zip`, `*-linux-aarch64.zip`, `*-linux-armv7.zip`
   - **macOS (Apple Silicon / Intel)**: `*-osx-arm64.zip`, `*-osx-x86_64.zip`
2. In Kodi, enable **Unknown sources** if prompted and install via **Add-ons -> Install from zip file**.
3. Open **My add-ons -> PVR clients -> Emby PVR Client -> Configure** (or **Add client-specific settings**).
4. Enter your **Server URL** (e.g. `http://192.168.1.50:8096`), **Username**, and **Password**.
5. Adjust **Timeshift**, **Transcoding**, **Channels & EPG**, **DVR**, and **Playback** options as needed.

> **Note:** **InputStream Adaptive** (`inputstream.adaptive`, available in Kodi's official add-on repository) is recommended when using **Emby Server Buffer** Live TV timeshift or HLS recording seeking; `pvr.emby` detects it automatically at runtime and falls back to Kodi's built-in player if it is not installed.

## Features

- **DVR Recordings & In-Progress Playback**: Browse, play, and delete Emby recordings (including Emby 4.8–4.10 Recordings library folder discovery fallback), sync watched state and resume positions, and start **in-progress recordings from the beginning** with full pause, rewind, and fast-forward support.
- **One-Shot & Series Recording Timers**: Create, edit, and cancel one-time (EPG & manual) and repeating series recording rules with pre/post padding margins, weekday filters, new-only duplicate filtering, keep-up-to limits, and periodic background DVR sync.
- **Selectable Live TV Pause / Timeshift**:
  - **Local Disk Buffer** (default): Client-side segmented disk ring buffer backed by a 2 MB RAM hot-tail cache and lazy disk flush for responsive pause/rewind/fast-forward on raw MPEG-TS (including native ATSC MPEG-2 direct play with zero server transcoding).
  - **Emby Server Buffer (HLS)**: Server-side HLS DVR buffer with automatic `inputstream.adaptive` detection, zero-CPU stream copy for H.264/HEVC channels, and automatic H.264 conversion for ATSC MPEG-2 channels.
- **Optional Emby Server-Side Transcoding**: Configurable video codec (`H.264` / `HEVC`), audio codec (`AAC` / `AC3` / `Copy`), bitrate cap, and resolution cap (`MaxHeight` + derived `MaxWidth`), with automatic `DELETE /Videos/ActiveEncodings` cleanup on stop.
- **Authentication**: Emby username & password authentication (`/Users/AuthenticateByName`) with cached `AccessToken`, `X-Emby-Authorization` headers, and automatic single-retry re-login on HTTP `401`.
- **Live TV & Optional Radio Channels**: Paginated channel retrieval (`/LiveTv/Channels`) with ATSC subchannel parsing (e.g. `7.1`), channel logos, and stable 31-bit UID mapping.
- **Channel Groups**: Automatic `"Favorites"` group and Emby channel tag groups.
- **EPG Guide**: Batched program guide retrieval (`GET /LiveTv/Programs`) with boundary-safe date windows, season/episode metadata, scaled artwork URLs, and DVB-EIT genre mapping.
- **Fast Channel Zapping & Safe Teardown**: Non-blocking asynchronous cleanup and playback reporting (`/Sessions/Playing/Stopped`) without closing shared Emby ATSC live streams. Also includes a `Direct URL / HLS` fallback mode.
- **Zero External Native Dependencies**: Uses Kodi's `kodi::vfs::CFile` for HTTP/TLS and vendored header-only `nlohmann/json.hpp`.

## Supported Platforms

Prebuilt `.zip` packages for **Kodi 21 (Omega)** and **Kodi 22 (Piers)** are built by GitHub Actions CI for:

| OS | Architecture | Library | Kodi Platform Tag |
| --- | --- | --- | --- |
| **Linux** (Desktop / LibreELEC / CoreELEC) | `x86_64`, `aarch64`, `armv7` | `pvr.emby.so` | `linux` |
| **Windows** | `x86_64` (UCRT) | `pvr.emby.dll` | `windows-x86_64` |
| **Android** (NVIDIA SHIELD, Android TV, Fire TV) | `arm64-v8a` (`aarch64`), `armeabi-v7a` (`armv7`) | `libpvr.emby.so` | `android-aarch64`, `android-armv7` |
| **macOS** | Apple Silicon (`arm64`), Intel (`x86_64`) | `pvr.emby.dylib` | `osx-arm64`, `osx-x86_64` |

## Project Layout

```text
CMakeLists.txt                   Dual-mode CMake (Kodi 21/22 addon + core unit tests)
scripts/build_addon.py           Cross-platform builder & .zip packager for Omega/Piers
lib/nlohmann/json.hpp            Vendored single-header JSON library (MIT)
pvr.emby/                        Kodi addon manifest, settings, localization, changelog
src/core/                        Pure C++17 Emby client, DVR & timeshift core (zero Kodi headers)
src/kodi/                        Kodi CInstancePVRClient adapter layer
tests/                           Standalone C++17 unit tests & MockHttpClient
.github/workflows/build.yml      CI for unit tests and all-platform Kodi 21/22 packages
```

## Building & Running Core Unit Tests

The core library (`emby_core`) has zero Kodi dependencies and compiles cleanly on Linux, Windows, and macOS:

```bash
cmake -B build-tests -DBUILD_KODI_ADDON=OFF -DBUILD_TESTING=ON
cmake --build build-tests --parallel
ctest --test-dir build-tests --output-on-failure
```

## Building & Packaging Binary Add-on Zips

Using `scripts/build_addon.py` against a checkout of `xbmc/xbmc`'s `kodi-dev-kit/include`:

```bash
python3 scripts/build_addon.py \
  --kodi omega \
  --platform linux-x86_64 \
  --kodi-include /path/to/xbmc/xbmc/addons/kodi-dev-kit/include \
  --output-dir build
```

Available `--kodi` values: `omega`, `piers`  
Available `--platform` values: `linux-x86_64`, `linux-aarch64`, `linux-armv7`, `windows-x86_64`, `android-aarch64`, `android-armv7`, `osx-arm64`, `osx-x86_64`

You can also build via Kodi's standard `cmake/addons` system (CMake auto-detects Kodi 22 Piers from `versions.h`).
