# pvr.emby

A native C++17 **Kodi 21 (Omega) & Kodi 22 (Piers)** binary PVR client add-on that uses **Emby Server** as its Live TV backend.

## Features

- **Authentication**: Emby username & password authentication (`/Users/AuthenticateByName`) with cached `AccessToken`, `X-Emby-Authorization` headers, and automatic single-retry re-login on HTTP `401`.
- **Live TV & Optional Radio Channels**: Paginated channel retrieval (`/LiveTv/Channels`) with ATSC subchannel parsing (e.g. `7.1`), channel logos, and stable 31-bit UID mapping.
- **Channel Groups**: Automatic `"Favorites"` group and Emby channel tag groups.
- **EPG Guide**: Batched program guide retrieval (`GET /LiveTv/Programs`) with boundary-safe date windows, season/episode metadata, scaled artwork URLs, and DVB-EIT genre mapping.
- **Live TV Timeshift (Pause, Rewind, Fast-Forward)**: Client-side segmented disk ring buffer backed by a 2 MB RAM hot-tail cache and lazy disk flush for smooth live edge playback and responsive seeking.
- **Fast Channel Zapping & Safe Teardown**: Non-blocking asynchronous cleanup and playback reporting (`/Sessions/Playing/Stopped`) without closing shared Emby ATSC live streams. Also includes a `Direct URL / HLS` fallback mode.
- **Zero External Native Dependencies**: Uses Kodi's `kodi::vfs::CFile` for HTTP/TLS and vendored header-only `nlohmann/json.hpp`.

## Supported Platforms

Prebuilt `.zip` packages for **Kodi 21 (Omega)** (`21.1.0`) and **Kodi 22 (Piers)** (`22.1.0`) are produced by GitHub Actions CI for:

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
src/core/                        Pure C++17 Emby client & timeshift core (zero Kodi headers)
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

## Kodi Installation & Configuration

1. Download the `.zip` matching your Kodi version (`21.x` = Omega, `22.x` = Piers) and platform from GitHub Releases or Actions artifacts.
2. In Kodi, enable **Unknown sources** if needed and install via **Add-ons -> Install from zip file**.
3. Open **My add-ons -> PVR clients -> Emby PVR Client -> Configure** (or **Add client-specific settings**).
4. Enter your **Server URL** (e.g. `http://192.168.1.50:8096`), **Username**, and **Password**.
5. Enable or tune **Timeshift** (enabled by default, 1024 MB disk ring buffer), **Channels & EPG**, and **Playback** options as needed.
