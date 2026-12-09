#!/usr/bin/env python3
"""Cross-platform build & .zip packager for pvr.emby (Kodi 21 Omega & Kodi 22 Piers)."""

from __future__ import annotations

import argparse
import os
from pathlib import Path
import platform
import re
import shutil
import subprocess
import sys
import zipfile


PLATFORMS = (
    "linux-x86_64",
    "linux-aarch64",
    "linux-armv7",
    "windows-x86_64",
    "android-aarch64",
    "android-armv7",
    "osx-arm64",
    "osx-x86_64",
)

CORE_SOURCES = (
    "src/core/ChannelManager.cpp",
    "src/core/DvrManager.cpp",
    "src/core/EmbyApiClient.cpp",
    "src/core/EmbyAuth.cpp",
    "src/core/GenreMapper.cpp",
    "src/core/IdMapper.cpp",
    "src/core/TimeUtils.cpp",
    "src/core/TimeshiftBuffer.cpp",
)

KODI_SOURCES = (
    "src/kodi/AddonEntry.cpp",
    "src/kodi/EmbyPVRClient.cpp",
    "src/kodi/KodiHttpClient.cpp",
    "src/kodi/KodiLogger.cpp",
    "src/kodi/LiveStreamSession.cpp",
    "src/kodi/RecordedStreamSession.cpp",
)

ALL_SOURCES = CORE_SOURCES + KODI_SOURCES

DEFAULT_VERSIONS = {
    "omega": "0.2.0",
    "piers": "0.2.0",
}

KODI_LABELS = {
    "omega": "kodi21-omega",
    "piers": "kodi22-piers",
}


def parse_kodi_versions(versions_header: Path) -> dict[str, str]:
    """Extract ADDON_GLOBAL_VERSION_* and ADDON_INSTANCE_VERSION_PVR from Kodi's versions.h."""
    if not versions_header.is_file():
        raise FileNotFoundError(f"Kodi versions.h not found at {versions_header}")

    text = versions_header.read_text(encoding="utf-8")
    macros: dict[str, str] = {}
    pattern = re.compile(r'^\s*#define\s+(ADDON_[A-Z0-9_]+)\s+"([^"]+)"', re.MULTILINE)
    for match in pattern.finditer(text):
        macros[match.group(1)] = match.group(2)

    required = (
        "ADDON_GLOBAL_VERSION_MAIN",
        "ADDON_GLOBAL_VERSION_MAIN_MIN",
        "ADDON_GLOBAL_VERSION_GENERAL",
        "ADDON_GLOBAL_VERSION_GENERAL_MIN",
        "ADDON_GLOBAL_VERSION_FILESYSTEM",
        "ADDON_GLOBAL_VERSION_FILESYSTEM_MIN",
        "ADDON_INSTANCE_VERSION_PVR",
        "ADDON_INSTANCE_VERSION_PVR_MIN",
    )
    missing = [key for key in required if key not in macros]
    if missing:
        raise RuntimeError(f"Missing expected macros in {versions_header}: {', '.join(missing)}")
    return macros


def build_addon_depends_xml(macros: dict[str, str]) -> str:
    """Build Kodi <requires> import lines matching versions.h."""
    deps = [
        ("kodi.binary.global.main", "ADDON_GLOBAL_VERSION_MAIN_MIN", "ADDON_GLOBAL_VERSION_MAIN"),
        ("kodi.binary.global.general", "ADDON_GLOBAL_VERSION_GENERAL_MIN", "ADDON_GLOBAL_VERSION_GENERAL"),
        ("kodi.binary.global.filesystem", "ADDON_GLOBAL_VERSION_FILESYSTEM_MIN", "ADDON_GLOBAL_VERSION_FILESYSTEM"),
        ("kodi.binary.instance.pvr", "ADDON_INSTANCE_VERSION_PVR_MIN", "ADDON_INSTANCE_VERSION_PVR"),
    ]
    lines = [
        f'<import addon="{addon_id}" minversion="{macros[min_k]}" version="{macros[ver_k]}"/>'
        for addon_id, min_k, ver_k in deps
    ]
    return "\n    ".join(lines)


def resolve_android_ndk(ndk_arg: str | None) -> Path:
    candidates: list[str] = []
    if ndk_arg:
        candidates.append(ndk_arg)
    for env_key in ("ANDROID_NDK_LATEST_HOME", "ANDROID_NDK_HOME", "ANDROID_NDK_ROOT"):
        val = os.environ.get(env_key)
        if val:
            candidates.append(val)
    candidates.append("/root/.cache/android-ndk")

    for raw in candidates:
        p = Path(raw)
        if (p / "toolchains" / "llvm" / "prebuilt").is_dir():
            return p
    raise FileNotFoundError(
        "Could not locate Android NDK. Pass --ndk or set ANDROID_NDK_HOME / ANDROID_NDK_LATEST_HOME."
    )


def find_ndk_bin_dir(ndk_root: Path) -> Path:
    prebuilt = ndk_root / "toolchains" / "llvm" / "prebuilt"
    for host_tag in ("linux-x86_64", "darwin-x86_64", "darwin-arm64", "windows-x86_64"):
        candidate = prebuilt / host_tag / "bin"
        if candidate.is_dir():
            return candidate
    dirs = [p / "bin" for p in prebuilt.iterdir() if p.is_dir() and (p / "bin").is_dir()]
    if dirs:
        return dirs[0]
    raise FileNotFoundError(f"No LLVM toolchain bin directory found under {prebuilt}")


def find_ndk_compiler(bin_dir: Path, prefix: str, preferred_api: int) -> Path:
    suffix = ".cmd" if sys.platform == "win32" else ""
    exact = bin_dir / f"{prefix}{preferred_api}-clang++{suffix}"
    if exact.is_file():
        return exact

    # Fallback: pick the closest API level >= preferred_api
    pattern = re.compile(rf"^{re.escape(prefix)}(\d+)-clang\+\+{re.escape(suffix)}$")
    matches: list[tuple[int, Path]] = []
    for entry in bin_dir.iterdir():
        m = pattern.match(entry.name)
        if m:
            api = int(m.group(1))
            if api >= preferred_api:
                matches.append((api, entry))
    if matches:
        matches.sort(key=lambda item: item[0])
        return matches[0][1]

    raise FileNotFoundError(f"No NDK compiler matching {prefix}<api>-clang++ in {bin_dir}")


def resolve_mingw_bin(mingw_arg: str | None) -> Path | None:
    candidates: list[str] = []
    if mingw_arg:
        candidates.append(mingw_arg)
    if os.environ.get("LLVM_MINGW_BIN"):
        candidates.append(os.environ["LLVM_MINGW_BIN"])
    candidates.append("/root/.cache/llvm-mingw/bin")
    for raw in candidates:
        p = Path(raw)
        if (p / "x86_64-w64-mingw32-clang++").is_file():
            return p
    which = shutil.which("x86_64-w64-mingw32-clang++")
    return Path(which).parent if which else None


def run_cmd(cmd: list[str], cwd: Path) -> None:
    print("+", " ".join(cmd), flush=True)
    subprocess.run(cmd, cwd=cwd, check=True)


def verify_no_msvcrt_import(dll_path: Path, mingw_bin: Path | None) -> None:
    tools = []
    if mingw_bin:
        for name in ("llvm-objdump", "x86_64-w64-mingw32-objdump"):
            if (mingw_bin / name).is_file():
                tools.append(str(mingw_bin / name))
    for name in ("x86_64-w64-mingw32-objdump", "llvm-objdump", "objdump"):
        found = shutil.which(name)
        if found:
            tools.append(found)

    for tool in tools:
        res = subprocess.run([tool, "-p", str(dll_path)], capture_output=True, text=True)
        if res.returncode == 0 and "DLL Name:" in res.stdout:
            dlls = re.findall(r"DLL Name:\s*(\S+)", res.stdout, flags=re.IGNORECASE)
            lower_dlls = [d.lower() for d in dlls]
            print(f"Verified Windows DLL imports via {Path(tool).name}: {', '.join(dlls)}")
            if "msvcrt.dll" in lower_dlls:
                raise RuntimeError(
                    f"{dll_path} imports legacy msvcrt.dll which crashes Kodi UCRT heap! Found: {dlls}"
                )
            return


def compile_addon(
    repo_root: Path,
    kodi_include: Path,
    kodi_target: str,
    target_platform: str,
    version: str,
    macros: dict[str, str],
    staging_addon_dir: Path,
    obj_dir: Path,
    ndk_arg: str | None,
    mingw_arg: str | None,
    cxx_override: str | None,
) -> tuple[str, str, str]:
    """Compile the binary addon and return (addon_xml_os, addon_xml_platform, lib_filename)."""
    pvr_major = int(macros["ADDON_INSTANCE_VERSION_PVR"].split(".")[0])
    is_piers = pvr_major >= 9 or kodi_target == "piers"

    defines = [
        "BUILD_KODI_ADDON",
        "ADDON_GLOBAL_VERSION_MAIN_USED",
        "ADDON_GLOBAL_VERSION_GENERAL_USED",
        "ADDON_GLOBAL_VERSION_FILESYSTEM_USED",
        "ADDON_INSTANCE_VERSION_PVR_USED",
        f"PVR_EMBY_VERSION={version}",
    ]
    if is_piers:
        defines.append("KODI_PVR_PIERS")

    include_dirs = [
        str(repo_root / "src"),
        str(repo_root / "lib"),
    ]
    gcc_clang_includes = ["-isystem", str(kodi_include)] + [f"-I{inc}" for inc in include_dirs]
    msvc_includes = [f"/I{kodi_include}"] + [f"/I{inc}" for inc in include_dirs]
    source_files = [str(repo_root / s) for s in ALL_SOURCES]

    if target_platform.startswith("linux-"):
        arch = target_platform.split("-", 1)[1]
        lib_filename = "pvr.emby.so"
        out_path = staging_addon_dir / lib_filename
        host_arch = platform.machine().lower()

        if cxx_override:
            cxx = cxx_override
        elif arch == "x86_64":
            cxx = "g++"
        elif arch == "aarch64":
            cxx = "g++" if host_arch in ("aarch64", "arm64") else "aarch64-linux-gnu-g++"
        elif arch == "armv7":
            cxx = "g++" if host_arch.startswith("armv7") else "arm-linux-gnueabihf-g++"
        else:
            raise ValueError(f"Unsupported Linux arch: {arch}")

        flags = [
            "-std=c++17",
            "-O2",
            "-fPIC",
            "-fvisibility=hidden",
            "-Wall",
            "-Wextra",
            "-Wpedantic",
            "-shared",
            "-pthread",
        ]
        defines.extend(["TARGET_POSIX", "TARGET_LINUX"])
        if arch == "armv7":
            defines.append("_FILE_OFFSET_BITS=64")

        cmd = (
            [cxx]
            + flags
            + [f"-D{d}" for d in defines]
            + gcc_clang_includes
            + source_files
            + ["-o", str(out_path)]
        )
        run_cmd(cmd, repo_root)

        strip_tool = None
        if arch == "aarch64" and host_arch not in ("aarch64", "arm64"):
            strip_tool = shutil.which("aarch64-linux-gnu-strip")
        elif arch == "armv7" and not host_arch.startswith("armv7"):
            strip_tool = shutil.which("arm-linux-gnueabihf-strip")
        else:
            strip_tool = shutil.which("strip")
        if strip_tool:
            run_cmd([strip_tool, "--strip-unneeded", str(out_path)], repo_root)

        return ("linux", "linux", lib_filename)

    if target_platform == "windows-x86_64":
        lib_filename = "pvr.emby.dll"
        out_path = staging_addon_dir / lib_filename
        defines.extend(["TARGET_WINDOWS", "WIN32", "_WINDOWS", "NOMINMAX", "_CRT_SECURE_NO_WARNINGS"])

        if sys.platform == "win32" and not cxx_override:
            cl = shutil.which("cl")
            if not cl:
                raise RuntimeError(
                    "MSVC cl.exe not found in PATH on Windows. Run from a x64 VS Developer prompt."
                )
            obj_dir.mkdir(parents=True, exist_ok=True)
            implib = obj_dir / "pvr.emby.lib"
            cl_defines = [f"/D{d}" for d in defines]
            cmd = (
                [
                    cl,
                    "/nologo",
                    "/std:c++17",
                    "/O2",
                    "/MD",
                    "/EHsc",
                    "/W3",
                    "/permissive-",
                ]
                + cl_defines
                + msvc_includes
                + source_files
                + [
                    "/LD",
                    f"/Fo{obj_dir}\\",
                    f"/Fe{out_path}",
                    "/link",
                    f"/IMPLIB:{implib}",
                    "/OPT:REF",
                    "/OPT:ICF",
                ]
            )
            run_cmd(cmd, repo_root)
            return ("windows", "windows-x86_64", lib_filename)

        mingw_bin = resolve_mingw_bin(mingw_arg)
        cxx = cxx_override or (str(mingw_bin / "x86_64-w64-mingw32-clang++") if mingw_bin else None)
        if not cxx:
            raise FileNotFoundError(
                "llvm-mingw (x86_64-w64-mingw32-clang++) not found for UCRT Windows cross-compile."
            )

        cmd = (
            [
                cxx,
                "-std=c++17",
                "-O2",
                "-Wall",
                "-Wextra",
                "-Wpedantic",
                "-shared",
                "-static",
            ]
            + [f"-D{d}" for d in defines]
            + gcc_clang_includes
            + source_files
            + ["-o", str(out_path)]
        )
        run_cmd(cmd, repo_root)

        strip_tool = None
        if mingw_bin and (mingw_bin / "llvm-strip").is_file():
            strip_tool = str(mingw_bin / "llvm-strip")
        else:
            strip_tool = shutil.which("x86_64-w64-mingw32-strip") or shutil.which("llvm-strip")
        if strip_tool:
            run_cmd([strip_tool, "--strip-unneeded", str(out_path)], repo_root)

        verify_no_msvcrt_import(out_path, mingw_bin)
        return ("windows", "windows-x86_64", lib_filename)

    if target_platform.startswith("android-"):
        abi = target_platform.split("-", 1)[1]
        lib_filename = "libpvr.emby.so"
        out_path = staging_addon_dir / lib_filename
        defines.extend(["TARGET_POSIX", "TARGET_ANDROID"])

        ndk_root = resolve_android_ndk(ndk_arg)
        bin_dir = find_ndk_bin_dir(ndk_root)
        preferred_api = 24 if is_piers else 21

        if abi == "aarch64":
            prefix = "aarch64-linux-android"
        elif abi == "armv7":
            prefix = "armv7a-linux-androideabi"
        else:
            raise ValueError(f"Unsupported Android ABI: {abi}")

        cxx = cxx_override or str(find_ndk_compiler(bin_dir, prefix, preferred_api))
        cmd = (
            [
                cxx,
                "-std=c++17",
                "-O2",
                "-fPIC",
                "-fvisibility=hidden",
                "-Wall",
                "-Wextra",
                "-Wpedantic",
                "-shared",
                "-static-libstdc++",
                "-llog",
                "-Wl,--build-id=sha1",
            ]
            + [f"-D{d}" for d in defines]
            + gcc_clang_includes
            + source_files
            + ["-o", str(out_path)]
        )
        run_cmd(cmd, repo_root)

        llvm_strip = bin_dir / ("llvm-strip.exe" if sys.platform == "win32" else "llvm-strip")
        if llvm_strip.is_file():
            run_cmd([str(llvm_strip), "--strip-unneeded", str(out_path)], repo_root)

        return ("android", target_platform, lib_filename)

    if target_platform.startswith("osx-"):
        arch = target_platform.split("-", 1)[1]
        lib_filename = "pvr.emby.dylib"
        out_path = staging_addon_dir / lib_filename
        defines.extend(["TARGET_POSIX", "TARGET_DARWIN", "TARGET_DARWIN_OSX"])
        min_macos = "11.0" if arch == "arm64" else "10.15"
        cxx = cxx_override or "clang++"

        cmd = (
            [
                cxx,
                "-arch",
                arch,
                f"-mmacosx-version-min={min_macos}",
                "-std=c++17",
                "-O2",
                "-fPIC",
                "-fvisibility=hidden",
                "-Wall",
                "-Wextra",
                "-Wpedantic",
                "-dynamiclib",
                "-Wl,-install_name,@rpath/pvr.emby.dylib",
            ]
            + [f"-D{d}" for d in defines]
            + gcc_clang_includes
            + source_files
            + ["-o", str(out_path)]
        )
        run_cmd(cmd, repo_root)

        strip_tool = shutil.which("strip")
        if strip_tool:
            run_cmd([strip_tool, "-x", str(out_path)], repo_root)

        return ("osx", target_platform, lib_filename)

    raise ValueError(f"Unsupported platform: {target_platform}")


def render_addon_xml(
    template_path: Path,
    dest_path: Path,
    version: str,
    depends_xml: str,
    xml_os: str,
    xml_platform: str,
    lib_filename: str,
) -> None:
    content = template_path.read_text(encoding="utf-8")
    content = re.sub(r'(?m)^(\s*version=")[^"]+(")', rf"\g<1>{version}\g<2>", content, count=1)
    content = content.replace("@ADDON_DEPENDS@", depends_xml)
    content = content.replace("library_@PLATFORM@", f"library_{xml_os}")
    content = content.replace("@LIBRARY_FILENAME@", lib_filename)
    content = content.replace("@PLATFORM@", xml_platform)
    dest_path.write_text(content, encoding="utf-8", newline="\n")


def package_zip(staging_root: Path, zip_path: Path) -> None:
    zip_path.parent.mkdir(parents=True, exist_ok=True)
    if zip_path.exists():
        zip_path.unlink()

    with zipfile.ZipFile(zip_path, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as zf:
        for path in sorted(staging_root.rglob("*")):
            rel = path.relative_to(staging_root).as_posix()
            if path.is_dir():
                zf.writestr(rel + "/", "")
            else:
                zf.write(path, rel)


def main() -> int:
    parser = argparse.ArgumentParser(description="Build and package pvr.emby for Kodi Omega/Piers.")
    parser.add_argument("--kodi", required=True, choices=("omega", "piers"))
    parser.add_argument("--platform", required=True, choices=PLATFORMS)
    parser.add_argument("--kodi-include", required=True, type=Path)
    parser.add_argument("--output-dir", default=Path("build"), type=Path)
    parser.add_argument("--version", default=None)
    parser.add_argument("--release-label", default="0.2.0-beta")
    parser.add_argument("--ndk", default=None)
    parser.add_argument("--mingw-bin", default=None)
    parser.add_argument("--cxx", default=None)
    args = parser.parse_args()

    repo_root = Path(__file__).resolve().parent.parent
    kodi_include = args.kodi_include.resolve()
    output_dir = args.output_dir if args.output_dir.is_absolute() else (repo_root / args.output_dir)
    version = args.version or DEFAULT_VERSIONS[args.kodi]
    release_label = args.release_label or version

    macros = parse_kodi_versions(kodi_include / "kodi" / "versions.h")
    depends_xml = build_addon_depends_xml(macros)

    staging_root = output_dir / f"_stage_{args.kodi}_{args.platform}"
    obj_dir = output_dir / f"_obj_{args.kodi}_{args.platform}"
    if staging_root.exists():
        shutil.rmtree(staging_root)
    if obj_dir.exists():
        shutil.rmtree(obj_dir)

    addon_dir = staging_root / "pvr.emby"
    addon_dir.mkdir(parents=True, exist_ok=True)

    xml_os, xml_platform, lib_filename = compile_addon(
        repo_root=repo_root,
        kodi_include=kodi_include,
        kodi_target=args.kodi,
        target_platform=args.platform,
        version=version,
        macros=macros,
        staging_addon_dir=addon_dir,
        obj_dir=obj_dir,
        ndk_arg=args.ndk,
        mingw_arg=args.mingw_bin,
        cxx_override=args.cxx,
    )

    render_addon_xml(
        template_path=repo_root / "pvr.emby" / "addon.xml.in",
        dest_path=addon_dir / "addon.xml",
        version=version,
        depends_xml=depends_xml,
        xml_os=xml_os,
        xml_platform=xml_platform,
        lib_filename=lib_filename,
    )
    shutil.copy2(repo_root / "pvr.emby" / "changelog.txt", addon_dir / "changelog.txt")
    shutil.copytree(repo_root / "pvr.emby" / "resources", addon_dir / "resources")

    kodi_label = KODI_LABELS[args.kodi]
    zip_path = output_dir / f"pvr.emby-{release_label}-{kodi_label}-{args.platform}.zip"
    package_zip(staging_root, zip_path)

    shutil.rmtree(staging_root, ignore_errors=True)
    shutil.rmtree(obj_dir, ignore_errors=True)

    print(f"Packaged {zip_path} ({zip_path.stat().st_size} bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
