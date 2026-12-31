#!/usr/bin/env python3
"""Cross-compile ReSettlered III for iPadOS / iOS (arm64) and generate an Xcode project.

Usage:
    python3 tools/build_ios.py --compile-only         # compile .o + static archive + Xcode project
    python3 tools/build_ios.py --team TEAMID          # compile + generate project for TEAMID
    python3 tools/build_ios.py --no-bundle-game-data  # omit game_data from the .app bundle
"""
from __future__ import annotations

import argparse
import concurrent.futures
import glob
import hashlib
import json
import os
import plistlib
import shutil
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BUILD_DIR = ROOT / "build"
IOS_DIR = BUILD_DIR / "ios"
OBJ_DIR = IOS_DIR / "obj"
DEPS_PREFIX = BUILD_DIR / "ios-deps" / "prefix"
GEN_DIR = ROOT / "gen"

# Files/dirs inside game_data that are not needed by the runtime on iPad
SKIP_GAME_ENTRIES = {
    "tmp", "__redist", "__support", "S3Editor", "MANUAL", "SOLUTION",
    "TIPS", "app", "commonappdata", "The Settlers III - Manual.pdf",
    "SETUPS3.EXE", "FileConvert.exe", "Readme.txt", "directplay.cmd",
    "regs.cmd", "GSDD_LNK.GIF",
}


def run_cmd(cmd: list[str], cwd: Path | None = None, capture: bool = False) -> subprocess.CompletedProcess:
    return subprocess.run(
        cmd,
        cwd=str(cwd) if cwd else None,
        check=True,
        text=True,
        stdout=subprocess.PIPE if capture else None,
        stderr=subprocess.PIPE if capture else None,
    )


def ios_sdk_path() -> str:
    return run_cmd(["xcrun", "--sdk", "iphoneos", "--show-sdk-path"], capture=True).stdout.strip()


def ios_tool(name: str) -> str:
    return run_cmd(["xcrun", "--sdk", "iphoneos", "--find", name], capture=True).stdout.strip()


def detect_default_team() -> str:
    try:
        out = run_cmd(["defaults", "read", "com.apple.dt.Xcode", "IDEProvisioningTeamManagerLastSelectedTeamID"],
                      capture=True).stdout.strip()
        if out and len(out) == 10 and out.isalnum():
            return out
    except Exception:
        pass
    return ""


def ensure_version_and_fonts() -> None:
    BUILD_DIR.mkdir(parents=True, exist_ok=True)
    # 1. version.h
    try:
        rev = run_cmd(["git", "rev-parse", "--short", "HEAD"], cwd=ROOT, capture=True).stdout.strip()
    except Exception:
        rev = "dev"
    now = int(time.time())
    ver_h = BUILD_DIR / "version.h"
    content = (
        f'#define S4R_REVISION "{rev}"\n'
        f'#define S4R_SHOWN "{rev}"\n'
        f'#define S4R_REVISION_TIME 0LL\n'
        f'#define S4R_BUILD_TIME {now}LL\n'
    )
    if not ver_h.exists() or f'"{rev}"' not in ver_h.read_text(encoding="utf-8"):
        ver_h.write_text(content, encoding="utf-8")

    # 2. fonts.c (generate with host bin2c if needed)
    fonts_c = BUILD_DIR / "fonts.c"
    if not fonts_c.exists():
        bin2c = BUILD_DIR / "tools" / "bin2c"
        if not bin2c.exists():
            bin2c.parent.mkdir(parents=True, exist_ok=True)
            run_cmd(["cc", "-O2", "-o", str(bin2c), str(ROOT / "tools" / "bin2c.c")])
        reg = run_cmd([str(bin2c), "font_sans_regular",
                       str(ROOT / "third_party/liberation-fonts/LiberationSans-Regular.ttf")], capture=True).stdout
        bold = run_cmd([str(bin2c), "font_sans_bold",
                        str(ROOT / "third_party/liberation-fonts/LiberationSans-Bold.ttf")], capture=True).stdout
        fonts_c.write_text(reg + bold, encoding="utf-8")


def max_header_mtime() -> float:
    m = 0.0
    patterns = [
        "runtime/*.h", "runtime/win32/*.h", "common/*.h", "patches/*.h",
        "recomp/*.h", "gen/*.h", "build/version.h",
    ]
    for pat in patterns:
        for p in glob.glob(str(ROOT / pat)):
            try:
                t = os.path.getmtime(p)
                if t > m:
                    m = t
            except OSError:
                pass
    return m


def needs_rebuild(src: Path, obj: Path, hdr_mtime: float, is_gen: bool) -> bool:
    if not obj.exists():
        return True
    ot = obj.stat().st_mtime
    if src.stat().st_mtime > ot:
        return True
    # Only rebuild gen/*.o if cpu.h/fpu.h/mmx.h/funcs.h changed
    if is_gen:
        for h in [ROOT / "runtime/cpu.h", ROOT / "runtime/fpu.h", ROOT / "runtime/mmx.h", GEN_DIR / "funcs.h"]:
            if h.exists() and h.stat().st_mtime > ot:
                return True
        return False
    return hdr_mtime > ot


def compile_ios_objects(ios_min: str) -> tuple[Path, Path]:
    if not (DEPS_PREFIX / "lib" / "libSDL3.a").exists():
        raise SystemExit(
            f"Missing iOS dependencies in {DEPS_PREFIX}/lib.\n"
            "Run ./tools/build_ios_deps.sh first."
        )
    if not (GEN_DIR / "code_000.c").exists():
        raise SystemExit(
            f"Missing translated game C files in {GEN_DIR}.\n"
            "Run `make recomp && make` on macOS first with your Settlers III game_data."
        )

    ensure_version_and_fonts()
    sdk = ios_sdk_path()
    clang = ios_tool("clang")
    ar = ios_tool("ar")
    hdr_mtime = max_header_mtime()

    inc_flags = [
        f"-I{ROOT / 'runtime'}",
        f"-I{ROOT / 'common'}",
        f"-I{ROOT / 'third_party' / 'stb'}",
        f"-I{BUILD_DIR}",
        f"-I{DEPS_PREFIX / 'include'}",
        f"-I{DEPS_PREFIX / 'include' / 'freetype2'}",
    ]
    def_flags = [
        "-DHAVE_VORBISFILE",
        "-DHAVE_FFMPEG",
        "-DHAVE_FREETYPE",
    ]
    base_flags = [
        "-arch", "arm64",
        "-isysroot", sdk,
        f"-miphoneos-version-min={ios_min}",
        "-fno-strict-aliasing",
        "-fwrapv",
    ]
    warn_flags = ["-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-missing-field-initializers"]

    jobs: list[tuple[Path, Path, list[str], bool]] = []

    def add_c(src: Path, rel: str, opt: str = "-O2", is_gen: bool = False) -> Path:
        obj = OBJ_DIR / (rel + ".o")
        flags = [clang, opt, "-std=gnu11"] + base_flags + inc_flags + def_flags
        if is_gen:
            flags += ["-w", f"-I{GEN_DIR}"]
        else:
            flags += warn_flags
        flags += ["-c", "-o", str(obj), str(src)]
        jobs.append((src, obj, flags, is_gen))
        return obj

    def add_objc(src: Path, rel: str) -> Path:
        obj = OBJ_DIR / (rel + ".o")
        flags = (
            [clang, "-O2", "-fobjc-arc"]
            + base_flags + inc_flags + def_flags + warn_flags
            + ["-c", "-o", str(obj), str(src)]
        )
        jobs.append((src, obj, flags, False))
        return obj

    def add_asm(src: Path, rel: str) -> Path:
        obj = OBJ_DIR / (rel + ".o")
        flags = [clang] + base_flags + ["-c", "-o", str(obj), str(src)]
        jobs.append((src, obj, flags, False))
        return obj

    main_obj: Path | None = None
    archive_objs: list[Path] = []

    # Runtime C sources
    rt_files = sorted(
        list((ROOT / "runtime").glob("*.c"))
        + list((ROOT / "runtime" / "win32").glob("*.c"))
        + list((ROOT / "patches").glob("*.c"))
        + [
            ROOT / "common" / "pe.c",
            ROOT / "common" / "sha256.c",
            ROOT / "common" / "compat.c",
            ROOT / "recomp" / "util.c",
            ROOT / "recomp" / "json.c",
        ]
    )
    for src in rt_files:
        rel = str(src.relative_to(ROOT))
        obj = add_c(src, rel, opt="-O2", is_gen=False)
        if src == ROOT / "runtime" / "main.c":
            main_obj = obj
        else:
            archive_objs.append(obj)

    # Embedded fonts
    archive_objs.append(add_c(BUILD_DIR / "fonts.c", "build/fonts.c", opt="-O2", is_gen=True))

    # iOS ObjC bridge + ARM64 coroutine assembly
    archive_objs.append(add_objc(ROOT / "runtime" / "ios_bridge.m", "runtime/ios_bridge.m"))
    archive_objs.append(add_asm(ROOT / "runtime" / "coro_arm64.S", "runtime/coro_arm64.S"))

    # Generated game code
    for src in sorted(GEN_DIR.glob("*.c")):
        rel = str(src.relative_to(ROOT))
        archive_objs.append(add_c(src, rel, opt="-O1", is_gen=True))

    to_build = [j for j in jobs if needs_rebuild(j[0], j[1], hdr_mtime, j[3])]
    print(f"[ios] Compiling {len(to_build)} / {len(jobs)} translation units for arm64-apple-ios{ios_min}...")

    def _compile_one(item: tuple[Path, Path, list[str], bool]) -> str | None:
        src, obj, cmd, _ = item
        obj.parent.mkdir(parents=True, exist_ok=True)
        res = subprocess.run(cmd, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        if res.returncode != 0:
            return f"FAILED {src}:\n{res.stdout}"
        if res.stdout.strip():
            print(res.stdout.strip())
        return None

    t0 = time.time()
    workers = os.cpu_count() or 4
    errors: list[str] = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as ex:
        for err in ex.map(_compile_one, to_build):
            if err:
                errors.append(err)
    if errors:
        for e in errors[:5]:
            print(e, file=sys.stderr)
        raise SystemExit(f"[ios] {len(errors)} file(s) failed to compile.")

    if to_build:
        print(f"[ios] Compiled {len(to_build)} files in {time.time() - t0:.1f}s.")

    assert main_obj is not None
    archive = IOS_DIR / "libresettlered3_ios.a"
    archive_mtime = archive.stat().st_mtime if archive.exists() else 0.0
    if not archive.exists() or any(o.stat().st_mtime > archive_mtime for o in archive_objs):
        print(f"[ios] Archiving {len(archive_objs)} objects into {archive.name}...")
        if archive.exists():
            archive.unlink()
        # Batch ar invocations to stay well under ARG_MAX
        chunk = 120
        for i in range(0, len(archive_objs), chunk):
            run_cmd([ar, "rcs", str(archive)] + [str(o) for o in archive_objs[i : i + chunk]])

    return main_obj, archive


def build_ios_icon(game_dir: Path | None, icons_dir: Path) -> list[Path]:
    icons_dir.mkdir(parents=True, exist_ok=True)
    master_png = icons_dir / "AppIcon-1024.png"

    # Reuse make_app.py's clean icon extractor if game_dir exists
    if not master_png.exists() and game_dir and game_dir.is_dir():
        try:
            sys.path.insert(0, str(ROOT / "tools"))
            import make_app
            ico_candidates = sorted(game_dir.glob("goggame-*.ico")) + [game_dir / "S3GOLD.ICO"]
            raw_png = IOS_DIR / "icon_raw.png"
            extracted = False
            for cand in ico_candidates:
                if cand.is_file() and make_app.extract_ico_png(str(cand), str(raw_png)):
                    extracted = True
                    break
            if extracted:
                w, h, rgba = make_app.read_png_rgba(str(raw_png))
                raw_png.unlink(missing_ok=True)
                flat = bytearray(w * h * 4)
                cx, cy = w * 0.5, h * 0.5
                max_r = max(cx, cy, 1.0)
                for y in range(h):
                    for x in range(w):
                        i = (y * w + x) * 4
                        dx = (x - cx) / max_r
                        dy = (y - cy) / max_r
                        vig = max(0.35, 1.0 - 0.55 * (dx * dx + dy * dy))
                        bg_r = int(28 * vig)
                        bg_g = int(52 * vig)
                        bg_b = int(78 * vig)
                        a = rgba[i + 3]
                        flat[i + 0] = (rgba[i + 0] * a + bg_r * (255 - a) + 127) // 255
                        flat[i + 1] = (rgba[i + 1] * a + bg_g * (255 - a) + 127) // 255
                        flat[i + 2] = (rgba[i + 2] * a + bg_b * (255 - a) + 127) // 255
                        flat[i + 3] = 255
                tmp_png = IOS_DIR / "icon_src.png"
                make_app.write_png_rgba(str(tmp_png), w, h, bytes(flat))
                run_cmd(["sips", "-z", "1024", "1024", "-s", "format", "png", str(tmp_png), "--out", str(master_png)],
                        capture=True)
                tmp_png.unlink(missing_ok=True)
                print(f"[ios] Extracted full-bleed AppIcon ({w}x{h} -> 1024x1024)")
        except Exception as exc:
            print(f"[ios] Warning: icon extraction failed ({exc}); using fallback icon.")

    if not master_png.exists():
        sys.path.insert(0, str(ROOT / "tools"))
        import make_app
        w = h = 256
        buf = bytearray(w * h * 4)
        for y in range(h):
            for x in range(w):
                i = (y * w + x) * 4
                border = x < 14 or y < 14 or x >= w - 14 or y >= h - 14
                buf[i : i + 4] = bytes((216, 178, 72, 255) if border else (30, 48, 68, 255))
        tmp_png = IOS_DIR / "icon_fallback.png"
        make_app.write_png_rgba(str(tmp_png), w, h, bytes(buf))
        run_cmd(["sips", "-z", "1024", "1024", "-s", "format", "png", str(tmp_png), "--out", str(master_png)],
                capture=True)
        tmp_png.unlink(missing_ok=True)

    # Render standard iPad/iPhone icon sizes directly (avoids actool/CoreSimulator dependency)
    sizes = [
        ("AppIcon60x60@2x.png", 120),
        ("AppIcon60x60@3x.png", 180),
        ("AppIcon76x76@2x~ipad.png", 152),
        ("AppIcon83.5x83.5@2x~ipad.png", 167),
    ]
    out_files: list[Path] = []
    for fname, px in sizes:
        dst = icons_dir / fname
        if not dst.exists() or master_png.stat().st_mtime > dst.stat().st_mtime:
            run_cmd(["sips", "-z", str(px), str(px), "-s", "format", "png", str(master_png), "--out", str(dst)],
                    capture=True)
        out_files.append(dst)
    return out_files


def stage_game_data(game_dir: Path) -> Path:
    staged = IOS_DIR / "staged_game_data"
    staged.mkdir(parents=True, exist_ok=True)
    # Use rsync with explicit excludes for fast incremental sync
    cmd = ["rsync", "-a", "--delete"]
    for ex in sorted(SKIP_GAME_ENTRIES):
        cmd += ["--exclude", f"/{ex}"]
    cmd += ["--exclude", "/goggame-*", f"{game_dir}/", f"{staged}/"]
    run_cmd(cmd)
    return staged


def detect_connected_device_udid() -> str:
    try:
        out = run_cmd(["xcrun", "devicectl", "list", "devices", "--json-output", "-"], capture=True).stdout
        data = json.loads(out)
        for dev in data.get("result", {}).get("devices", []):
            hw = dev.get("hardwareProperties", {})
            conn = dev.get("connectionProperties", {})
            udid = hw.get("udid") or ""
            if udid and conn.get("pairingState") == "paired":
                return udid
    except Exception:
        pass
    return ""


def generate_xcode_project(
    main_obj: Path,
    archive: Path,
    bundle_id: str,
    team_id: str,
    ios_min: str,
    staged_game_dir: Path | None,
) -> Path:
    proj_dir = IOS_DIR / "ReSettlered3.xcodeproj"
    proj_dir.mkdir(parents=True, exist_ok=True)

    # Empty dummy source so Xcode treats target as a standard C/ObjC executable
    stub_m = IOS_DIR / "ios_stub.m"
    stub_m.write_text("/* Xcode target anchor; real main() lives in main.o + libresettlered3_ios.a */\n",
                      encoding="utf-8")

    # Info.plist (uses iOS 14+ UILaunchScreen + plain CFBundleIcons so zero ibtool/actool/Simulator is needed)
    info = {
        "CFBundleDevelopmentRegion": "en",
        "CFBundleDisplayName": "ReSettlered III",
        "CFBundleExecutable": "$(EXECUTABLE_NAME)",
        "CFBundleIdentifier": "$(PRODUCT_BUNDLE_IDENTIFIER)",
        "CFBundleInfoDictionaryVersion": "6.0",
        "CFBundleName": "ReSettlered III",
        "CFBundlePackageType": "APPL",
        "CFBundleShortVersionString": "1.1.2",
        "CFBundleVersion": "1",
        "CFBundleIcons": {
            "CFBundlePrimaryIcon": {
                "CFBundleIconFiles": ["AppIcon60x60"],
            },
        },
        "CFBundleIcons~ipad": {
            "CFBundlePrimaryIcon": {
                "CFBundleIconFiles": ["AppIcon60x60", "AppIcon76x76", "AppIcon83.5x83.5"],
            },
        },
        "LSRequiresIPhoneOS": True,
        "UIFileSharingEnabled": True,
        "LSSupportsOpeningDocumentsInPlace": True,
        "UIRequiresFullScreen": True,
        "UIStatusBarHidden": True,
        "UIViewControllerBasedStatusBarAppearance": False,
        "UILaunchScreen": {},
        "UISupportedInterfaceOrientations": [
            "UIInterfaceOrientationLandscapeLeft",
            "UIInterfaceOrientationLandscapeRight",
        ],
        "UISupportedInterfaceOrientations~ipad": [
            "UIInterfaceOrientationLandscapeLeft",
            "UIInterfaceOrientationLandscapeRight",
        ],
        "NSLocalNetworkUsageDescription": "ReSettlered III uses the local network for LAN multiplayer.",
    }
    info_plist = IOS_DIR / "Info.plist"
    with open(info_plist, "wb") as f:
        plistlib.dump(info, f)

    # Deterministic 24-hex PBX IDs
    def pid(tag: str) -> str:
        return hashlib.sha1(f"s3r-ios-{tag}".encode()).hexdigest()[:24].upper()

    # Exact linker flags matching sdl3.pc + static libraries.
    # -force_load ensures all MOD(...) constructors and weak-symbol patch overrides link;
    # -ObjC ensures all Objective-C categories inside static libSDL3.a are loaded.
    other_ldflags = [
        "-ObjC",
        str(main_obj),
        f"-Wl,-force_load,{archive}",
        str(DEPS_PREFIX / "lib" / "libSDL3.a"),
        str(DEPS_PREFIX / "lib" / "libvorbisfile.a"),
        str(DEPS_PREFIX / "lib" / "libvorbis.a"),
        str(DEPS_PREFIX / "lib" / "libogg.a"),
        str(DEPS_PREFIX / "lib" / "libavformat.a"),
        str(DEPS_PREFIX / "lib" / "libavcodec.a"),
        str(DEPS_PREFIX / "lib" / "libswscale.a"),
        str(DEPS_PREFIX / "lib" / "libswresample.a"),
        str(DEPS_PREFIX / "lib" / "libavutil.a"),
        str(DEPS_PREFIX / "lib" / "libfreetype.a"),
        "-lz",
        "-lm",
        "-lpthread",
        "-Wl,-framework,CoreMedia",
        "-Wl,-framework,CoreVideo",
        "-Wl,-framework,CoreAudio",
        "-Wl,-framework,AudioToolbox",
        "-Wl,-framework,AVFoundation",
        "-Wl,-framework,CoreBluetooth",
        "-Wl,-framework,CoreGraphics",
        "-Wl,-framework,CoreMotion",
        "-Wl,-framework,Foundation",
        "-Wl,-framework,GameController",
        "-Wl,-framework,Metal",
        "-Wl,-framework,OpenGLES",
        "-Wl,-framework,QuartzCore",
        "-Wl,-framework,UIKit",
        "-Wl,-weak_framework,CoreHaptics",
    ]
    ldflags_pbx = ",\n\t\t\t\t\t".join(f'"{x}"' for x in other_ldflags)

    copy_phase_ref = ""
    copy_phase_def = ""
    icons_dir = IOS_DIR / "icons"
    script_lines = [
        "set -e",
        f'cp -f "{icons_dir}"/AppIcon* "$TARGET_BUILD_DIR/$UNLOCALIZED_RESOURCES_FOLDER_PATH/"',
    ]
    if staged_game_dir and staged_game_dir.is_dir():
        script_lines += [
            f'SRC="{staged_game_dir}"',
            'DST="$TARGET_BUILD_DIR/$UNLOCALIZED_RESOURCES_FOLDER_PATH/game_data"',
            'mkdir -p "$DST"',
            'rsync -a --delete "$SRC/" "$DST/"',
        ]
    script_escaped = json.dumps("\n".join(script_lines) + "\n")
    copy_phase_ref = f'\t\t\t\t{pid("phase_copy_data")} /* Bundle icons and game_data */,\n'
    copy_phase_def = f"""\t\t{pid("phase_copy_data")} /* Bundle icons and game_data */ = {{
\t\t\tisa = PBXShellScriptBuildPhase;
\t\t\talwaysOutOfDate = 1;
\t\t\tbuildActionMask = 2147483647;
\t\t\tfiles = ();
\t\t\tinputPaths = ();
\t\t\tname = "Bundle icons and game_data";
\t\t\toutputPaths = ();
\t\t\trunOnlyForDeploymentPostprocessing = 0;
\t\t\tshellPath = /bin/sh;
\t\t\tshellScript = {script_escaped};
\t\t}};
"""

    team_line = f'\t\t\t\tDEVELOPMENT_TEAM = "{team_id}";\n' if team_id else ""

    pbx = f"""// !$*UTF8*$!
{{
\tarchiveVersion = 1;
\tclasses = {{
\t}};
\tobjectVersion = 56;
\tobjects = {{

/* Begin PBXBuildFile section */
\t\t{pid("bf_stub")} /* ios_stub.m in Sources */ = {{isa = PBXBuildFile; fileRef = {pid("fr_stub")}; }};
/* End PBXBuildFile section */

/* Begin PBXFileReference section */
\t\t{pid("fr_app")} /* ReSettlered III.app */ = {{isa = PBXFileReference; explicitFileType = wrapper.application; includeInIndex = 0; path = "ReSettlered III.app"; sourceTree = BUILT_PRODUCTS_DIR; }};
\t\t{pid("fr_stub")} /* ios_stub.m */ = {{isa = PBXFileReference; lastKnownFileType = sourcecode.c.objc; path = ios_stub.m; sourceTree = "<group>"; }};
\t\t{pid("fr_info")} /* Info.plist */ = {{isa = PBXFileReference; lastKnownFileType = text.plist.xml; path = Info.plist; sourceTree = "<group>"; }};
/* End PBXFileReference section */

/* Begin PBXGroup section */
\t\t{pid("grp_root")} = {{
\t\t\tisa = PBXGroup;
\t\t\tchildren = (
\t\t\t\t{pid("fr_stub")},
\t\t\t\t{pid("fr_info")},
\t\t\t\t{pid("grp_products")},
\t\t\t);
\t\t\tsourceTree = "<group>";
\t\t}};
\t\t{pid("grp_products")} /* Products */ = {{
\t\t\tisa = PBXGroup;
\t\t\tchildren = (
\t\t\t\t{pid("fr_app")},
\t\t\t);
\t\t\tname = Products;
\t\t\tsourceTree = "<group>";
\t\t}};
/* End PBXGroup section */

/* Begin PBXNativeTarget section */
\t\t{pid("target")} /* ReSettlered3 */ = {{
\t\t\tisa = PBXNativeTarget;
\t\t\tbuildConfigurationList = {pid("cfglist_target")};
\t\t\tbuildPhases = (
\t\t\t\t{pid("phase_sources")},
\t\t\t\t{pid("phase_resources")},
{copy_phase_ref}\t\t\t);
\t\t\tbuildRules = ();
\t\t\tdependencies = ();
\t\t\tname = ReSettlered3;
\t\t\tproductName = "ReSettlered III";
\t\t\tproductReference = {pid("fr_app")};
\t\t\tproductType = "com.apple.product-type.application";
\t\t}};
/* End PBXNativeTarget section */

/* Begin PBXProject section */
\t\t{pid("project")} /* Project object */ = {{
\t\t\tisa = PBXProject;
\t\t\tattributes = {{
\t\t\t\tBuildIndependentTargetsInParallel = 1;
\t\t\t\tLastUpgradeCheck = 1600;
\t\t\t\tTargetAttributes = {{
\t\t\t\t\t{pid("target")} = {{
\t\t\t\t\t\tProvisioningStyle = Automatic;
\t\t\t\t\t}};
\t\t\t\t}};
\t\t\t}};
\t\t\tbuildConfigurationList = {pid("cfglist_proj")};
\t\t\tcompatibilityVersion = "Xcode 14.0";
\t\t\tdevelopmentRegion = en;
\t\t\thasScannedForEncodings = 0;
\t\t\tknownRegions = (en, Base);
\t\t\tmainGroup = {pid("grp_root")};
\t\t\tproductRefGroup = {pid("grp_products")};
\t\t\tprojectDirPath = "";
\t\t\tprojectRoot = "";
\t\t\ttargets = (
\t\t\t\t{pid("target")},
\t\t\t);
\t\t}};
/* End PBXProject section */

/* Begin PBXResourcesBuildPhase section */
\t\t{pid("phase_resources")} /* Resources */ = {{
\t\t\tisa = PBXResourcesBuildPhase;
\t\t\tbuildActionMask = 2147483647;
\t\t\tfiles = ();
\t\t\trunOnlyForDeploymentPostprocessing = 0;
\t\t}};
/* End PBXResourcesBuildPhase section */

/* Begin PBXShellScriptBuildPhase section */
{copy_phase_def}/* End PBXShellScriptBuildPhase section */

/* Begin PBXSourcesBuildPhase section */
\t\t{pid("phase_sources")} /* Sources */ = {{
\t\t\tisa = PBXSourcesBuildPhase;
\t\t\tbuildActionMask = 2147483647;
\t\t\tfiles = (
\t\t\t\t{pid("bf_stub")},
\t\t\t);
\t\t\trunOnlyForDeploymentPostprocessing = 0;
\t\t}};
/* End PBXSourcesBuildPhase section */

/* Begin XCBuildConfiguration section */
\t\t{pid("cfg_proj_rel")} /* Release */ = {{
\t\t\tisa = XCBuildConfiguration;
\t\t\tbuildSettings = {{
\t\t\t\tALWAYS_SEARCH_USER_PATHS = NO;
\t\t\t\tARCHS = arm64;
\t\t\t\tCLANG_ENABLE_OBJC_ARC = YES;
\t\t\t\tIPHONEOS_DEPLOYMENT_TARGET = {ios_min};
\t\t\t\tSDKROOT = iphoneos;
\t\t\t\tSUPPORTED_PLATFORMS = iphoneos;
\t\t\t\tTARGETED_DEVICE_FAMILY = "1,2";
\t\t\t}};
\t\t\tname = Release;
\t\t}};
\t\t{pid("cfg_target_rel")} /* Release */ = {{
\t\t\tisa = XCBuildConfiguration;
\t\t\tbuildSettings = {{
\t\t\t\tCODE_SIGN_STYLE = Automatic;
{team_line}\t\t\t\tDEAD_CODE_STRIPPING = NO;
\t\t\t\tENABLE_USER_SCRIPT_SANDBOXING = NO;
\t\t\t\tGENERATE_INFOPLIST_FILE = NO;
\t\t\t\tINFOPLIST_FILE = Info.plist;
\t\t\t\tLD_RUNPATH_SEARCH_PATHS = ("$(inherited)", "@executable_path/Frameworks");
\t\t\t\tOTHER_LDFLAGS = (
\t\t\t\t\t{ldflags_pbx}
\t\t\t\t);
\t\t\t\tPRODUCT_BUNDLE_IDENTIFIER = "{bundle_id}";
\t\t\t\tPRODUCT_NAME = "ReSettlered III";
\t\t\t}};
\t\t\tname = Release;
\t\t}};
/* End XCBuildConfiguration section */

/* Begin XCConfigurationList section */
\t\t{pid("cfglist_proj")} = {{
\t\t\tisa = XCConfigurationList;
\t\t\tbuildConfigurations = (
\t\t\t\t{pid("cfg_proj_rel")},
\t\t\t);
\t\t\tdefaultConfigurationIsVisible = 0;
\t\t\tdefaultConfigurationName = Release;
\t\t}};
\t\t{pid("cfglist_target")} = {{
\t\t\tisa = XCConfigurationList;
\t\t\tbuildConfigurations = (
\t\t\t\t{pid("cfg_target_rel")},
\t\t\t);
\t\t\tdefaultConfigurationIsVisible = 0;
\t\t\tdefaultConfigurationName = Release;
\t\t}};
/* End XCConfigurationList section */

\t}};
\trootObject = {pid("project")};
}}
"""
    (proj_dir / "project.pbxproj").write_text(pbx, encoding="utf-8")

    # Write shared Xcode scheme so `-scheme ReSettlered3` and `-destination` work cleanly
    schemes_dir = proj_dir / "xcshareddata" / "xcschemes"
    schemes_dir.mkdir(parents=True, exist_ok=True)
    scheme_xml = f"""<?xml version="1.0" encoding="UTF-8"?>
<Scheme LastUpgradeVersion="1600" version="1.7">
   <BuildAction parallelizeBuildables="YES" buildImplicitDependencies="YES">
      <BuildActionEntries>
         <BuildActionEntry buildForTesting="YES" buildForRunning="YES" buildForProfiling="YES" buildForArchiving="YES" buildForAnalyzing="YES">
            <BuildableReference BuildableIdentifier="primary" BlueprintIdentifier="{pid("target")}" BuildableName="ReSettlered III.app" BlueprintName="ReSettlered3" ReferencedContainer="container:ReSettlered3.xcodeproj"/>
         </BuildActionEntry>
      </BuildActionEntries>
   </BuildAction>
   <LaunchAction buildConfiguration="Release" selectedDebuggerIdentifier="Xcode.DebuggerFoundation.Debugger.LLDB" selectedLauncherIdentifier="Xcode.DebuggerFoundation.Launcher.LLDB" launchStyle="0" useCustomWorkingDirectory="NO" ignoresPersistentStateOnLaunch="NO" debugDocumentVersioning="YES" debugServiceExtension="internal" allowLocationSimulation="YES">
      <BuildableProductRunnable runnableDebuggingMode="0">
         <BuildableReference BuildableIdentifier="primary" BlueprintIdentifier="{pid("target")}" BuildableName="ReSettlered III.app" BlueprintName="ReSettlered3" ReferencedContainer="container:ReSettlered3.xcodeproj"/>
      </BuildableProductRunnable>
   </LaunchAction>
</Scheme>
"""
    (schemes_dir / "ReSettlered3.xcscheme").write_text(scheme_xml, encoding="utf-8")

    print(f"[ios] Generated Xcode project: {proj_dir}")
    return proj_dir


def main() -> int:
    ap = argparse.ArgumentParser(description="Build ReSettlered III for iPadOS / iOS (arm64).")
    ap.add_argument("--game-dir", default=str(ROOT / "game_data"), help="Path to Settlers III game_data")
    ap.add_argument("--no-bundle-game-data", action="store_true",
                    help="Do not copy game_data into the iOS .app bundle (load from iPad Files app instead)")
    ap.add_argument("--bundle-id", default="org.resettlered.settlers3",
                    help="Unique reverse-DNS CFBundleIdentifier (free Apple IDs need a unique ID, e.g. com.yourname.resettlered3)")
    ap.add_argument("--team", default="", help="Apple Development Team ID (auto-detected from Xcode if omitted)")
    ap.add_argument("--ios-min", default="15.0", help="Minimum iOS deployment target")
    ap.add_argument("--compile-only", action="store_true",
                    help="Compile arm64 objects, archive, and generate Xcode project without running xcodebuild")
    ap.add_argument("--deploy", nargs="?", const="auto", default="",
                    help="Build, sign, install, and launch onto a connected iPad (optional UDID; defaults to auto-detect)")
    args = ap.parse_args()

    IOS_DIR.mkdir(parents=True, exist_ok=True)
    main_obj, archive = compile_ios_objects(args.ios_min)

    game_dir = Path(args.game_dir) if args.game_dir else None
    build_ios_icon(game_dir, IOS_DIR / "icons")

    staged = None
    if not args.no_bundle_game_data and game_dir and (game_dir / "S3.EXE").exists():
        print(f"[ios] Staging runtime game_data from {game_dir}...")
        staged = stage_game_data(game_dir)
        sz = run_cmd(["du", "-sh", str(staged)], capture=True).stdout.strip().split()[0]
        print(f"[ios] Staged game_data size: {sz}")

    team_id = args.team or detect_default_team()
    proj = generate_xcode_project(main_obj, archive, args.bundle_id, team_id, args.ios_min, staged)

    if args.compile_only:
        print(f"[ios] Ready! Next run xcodebuild on {proj}")
        return 0

    device_udid = ""
    if args.deploy:
        device_udid = detect_connected_device_udid() if args.deploy == "auto" else args.deploy
        if not device_udid:
            raise SystemExit("[ios] No connected iPad found via `xcrun devicectl list devices`. "
                             "Plug in and unlock your iPad, or pass --deploy <UDID>.")

    if device_udid:
        derived = IOS_DIR / "DerivedData"
        cmd = [
            "xcodebuild",
            "-project", str(proj),
            "-scheme", "ReSettlered3",
            "-configuration", "Release",
            "-destination", f"id={device_udid}",
            "-derivedDataPath", str(derived),
            "-allowProvisioningUpdates",
            "-allowProvisioningDeviceRegistration",
            "build",
        ]
        app_path = derived / "Build" / "Products" / "Release-iphoneos" / "ReSettlered III.app"
    else:
        out_dir = IOS_DIR / "out"
        cmd = [
            "xcodebuild",
            "-project", str(proj),
            "-target", "ReSettlered3",
            "-configuration", "Release",
            "-sdk", "iphoneos",
            "-allowProvisioningUpdates",
            f"CONFIGURATION_BUILD_DIR={out_dir}",
            "build",
        ]
        app_path = out_dir / "ReSettlered III.app"

    if team_id:
        cmd.append(f"DEVELOPMENT_TEAM={team_id}")
    print("[ios] Running:", " ".join(cmd))
    run_cmd(cmd)
    print(f"[ios] Built signed iOS app: {app_path}")
    if device_udid:
        print(f"[ios] Installing onto device {device_udid}...")
        run_cmd(["xcrun", "devicectl", "device", "install", "app", "--device", device_udid, str(app_path)])
        print(f"[ios] Launching {args.bundle_id}...")
        run_cmd(["xcrun", "devicectl", "device", "process", "launch", "--device", device_udid, args.bundle_id])
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
