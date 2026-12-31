# ReSettlered III

A native macOS (Apple Silicon `arm64`), **iPadOS (`arm64`)**, & Linux / Steam Deck static recompilation of **The Settlers III: Ultimate Collection (GOG 1.60)**, translating `S3.EXE` statically from x86 to C and running it against a native Win32 / DirectDraw / DirectSound / DirectInput / DirectPlay / SDL3 / OGG Vorbis / FFmpeg / FreeType runtime—no Wine, Rosetta, JIT, or virtual machine required.

![Widescreen Gameplay](docs/screenshots/gameplay-widescreen.png)

> **Note:** No copyrighted game files or assets are included in this repository or in the downloadable installer. You must supply your own legal copy of *The Settlers III: Ultimate Collection* (GOG 1.60).

## Quick Install (macOS Apple Silicon)

[![Download macOS Installer](https://img.shields.io/badge/Download-macOS%20Installer%20(.dmg)-0a84ff?style=for-the-badge&logo=apple&logoColor=white)](https://github.com/szabadkai/ReSettlered3/releases/latest)

1. Download **`ReSettlered-III-Installer.dmg`** from the [**Latest Release**](https://github.com/szabadkai/ReSettlered3/releases/latest) page.
2. Open the `.dmg` and launch **`Install ReSettlered III`** *(if macOS Gatekeeper warns about an unsigned open-source app, right-click → **Open** → **Open**)*.
3. Drop your **GOG offline backup installer** (`setup_the_settlers_3_-_ultimate_collection_1.60_*.exe` with its matching `*-1.bin` in the same folder) — or an already-extracted Settlers III folder — onto the installer window and click **Install ReSettlered III**.
4. The wizard extracts your files, compiles `S3.EXE` locally into native Apple Silicon code, generates the full-bleed macOS squircle icon, and installs a self-contained **`ReSettlered III.app`** into `/Applications` — **no Homebrew required** (if Apple's Command Line Tools are not installed yet, the installer offers a one-click button to install them).

## Screenshots

| Main Menu (FreeType Fonts & Native Options Button) | 6-Tab Options Menu (`Cmd+,` / `Ctrl+,` anytime) |
| :---: | :---: |
| ![Main Menu](docs/screenshots/main-menu.png) | ![Options Menu](docs/screenshots/options-menu.png) |

| In-Game Community Map Browser (746 Maps) | DirectPlay LAN & Direct-IP Browser |
| :---: | :---: |
| ![Community Map Browser](docs/screenshots/maps-browser.png) | ![LAN & Direct-IP Browser](docs/screenshots/multiplayer-lan.png) |

| Live 2-Player Multiplayer Lobby |
| :---: |
| ![Multiplayer Lobby](docs/screenshots/multiplayer-lobby.png) |

## Features

- **Native Apple Silicon (`arm64`) macOS, iPadOS & Linux / Steam Deck support**: Clickable macOS `.dmg` installer (zero Homebrew required), full-bleed macOS squircle icon extracted from your game files (`make app`), one-command Linux / Steam Deck installer (`tools/install_linux.sh`), and a zero-JIT native **iPadOS** build pipeline (`tools/build_ios_deps.sh` + `tools/build_ios.py`) with full Multi-Touch and **Apple Pencil** controls.
- **Widescreen gameplay, smooth Map Zoom & pixel-art filters**: Expands the `1024×768` game mode horizontally to match your display aspect ratio (e.g., `1184×768` on MacBook displays, `1368×768` on 16:9, up to `1920×768`) while keeping the `216×768` sidebar pixel-perfect, plus smooth `100%`–`250%` map zoom (trackpad pinch, `Cmd+Wheel`, or `=` / `-` / `Cmd+0`), 4 scaling filters (`Sharp Pixel`, `Smooth`, real-time **`Crisp 2x (EPX)`**, `Nearest`), and an atmospheric stone-and-gold **Widescreen Menu Frame** around 4:3 menus and briefings.
- **Crisp typography, clipped lists & optional in-game HUD**: FreeType bytecode-hinted anti-aliased rendering for menus and dialogs (with proper Win32 clip regions and UTF-8 map filename support), smooth mouse-wheel/trackpad scrolling on all scrollable lists, monochrome-hinted 1-bpp rendering for S3 HUD/tutorial text, and an optional subtle top-right **Compact In-Game HUD** (`L` to toggle) showing game clock, soldiers, idle carriers, speed/pause, and zoom.
- **Built-in 6-tab Options & Community Map Browser**: Accessible from the **Options** button on the Main Menu or anytime (including in-game) via `Cmd+,` (`Ctrl+,` on Linux) — `Display`, `Audio`, `Controls`, `Gameplay`, `Modern`, and **`Maps`** (browse, search, filter by player count, and one-click install/remove 740+ community maps from [`settlers-united/s3-maps`](https://github.com/settlers-united/s3-maps) right inside the game). Changes apply live and persist automatically to `settings.ini`.
- **Multi-language & broader 1.60 compatibility**: Automatically detects localized GOG language installations (English, Deutsch, Français, Español, Italiano, Polski, Korean, Japanese) with an in-game Language override, and accepts GOG 1.60 Ultimate Collection, `S3_multi.EXE`, and compatible 1.60 Gold/CD builds.
- **Full video & audio support**: Indeo 5 AVI intro and campaign cutscenes (via FFmpeg), mission briefing voiceovers, DirectSound SFX with master volume control, and full OGG Vorbis CD soundtrack (`MUSIC/Track02.ogg`–`Track14.ogg`).
- **Modern controls, specialist hotkeys & ergonomics**: Two-finger trackpad 2D map panning, optional **WASD** camera panning (auto-disabled while typing), **Settlers IV–style & specialist controls** (double-click selects all visible units of the same type, `X` selects visible soldiers, `H` cycles towers/HQ, `Space` jumps to last alert, `,` Pioneers, `.` Geologists, `/` Thieves, `M` Priests, `N` Ships/Ferries), RMB/middle-click camera drag, optional screen-edge scrolling, `Cmd+F` borderless fullscreen, mute & optional **auto-pause when unfocused**, smooth `1×`–`4×` fast-forward, and periodic single-player autosave + `Cmd+S` quicksave.
- **Settlers United–inspired gameplay bugfixes & economy QoL** (all individually toggleable in **Options → Modern**, 100% save-compatible):
  - **Unblock farm & tree workers**: Nudges idle carriers off tiles needed by farmers, foresters, vintners, beekeepers, rice farmers, woodcutters, and waterworkers.
  - **Smart work centers**: Automatically re-centers depleted woodcutters, foresters, and waterworks toward the closest valid trees, clearings, or rivers.
  - **Construction site helpers**: Global + per-site digger/builder limits (`Shift+1..8` / `Shift+0`) and high-priority site toggle (`P`) boosting both worker assignment and material delivery.
  - **Mine food priority**: Boosts starving mines and lets you press `P` on a selected mine for top food delivery priority.
  - **House gathering point**: Press `G` on any completed house to gather idle carriers nearby and keep them off your fields.
  - **Markets & landing places: production only**: Prevents markets and landing places from shuttling goods out of storages/markets (press `P` on a market/landing place to override per-building).
- **Community map library installer (`make maps`)**: Built-in CLI helper ([tools/install_maps.py](tools/install_maps.py)) to browse, search, and install 740+ community `.map` files from [`settlers-united/s3-maps`](https://github.com/settlers-united/s3-maps).
- **Native DirectPlay 4A Multiplayer (LAN & Direct-IP Internet)**: Full native `IDirectPlay4A` / `IDirectPlayLobby2A` implementation over a single NAT-friendly TCP/UDP port (`47624`, configurable via `mp_port`), supporting automatic LAN game discovery and Direct-IP / hostname Internet play (via port forwarding, Tailscale, or ZeroTier). Single-player simulation tweaks automatically pause during multiplayer matches to prevent desyncs while keeping widescreen, map zoom, and modern camera controls active.

---

## Building from Source (macOS Apple Silicon)

Prefer to build everything manually from source (or build your own distributable `.dmg` installer)? Follow the steps below:

### 1. Prerequisites

Install Xcode Command Line Tools (if not already installed) and the required libraries via [Homebrew](https://brew.sh):

```sh
xcode-select --install
brew install sdl3 libvorbis ffmpeg freetype innoextract
```

You also need the **GOG offline backup installer** for *The Settlers III: Ultimate Collection* (version `1.60`):
- `setup_the_settlers_3_-_ultimate_collection_1.60_*.exe`
- `setup_the_settlers_3_-_ultimate_collection_1.60_*-1.bin`

### 2. Clone the Repository

```sh
git clone https://github.com/szabadkai/ReSettlered3.git
cd ReSettlered3
```

### 3. Extract Your Game Data

Extract the GOG offline installer into `game_data/` inside the repository and copy the `.DAT` files from `app/` into `game_data/`:

```sh
innoextract --gog -d game_data /path/to/setup_the_settlers_3_-_ultimate_collection_1.60_*.exe
cp game_data/app/*.DAT game_data/
```

Verify that `game_data/S3.EXE` is present (GOG 1.60 SHA-256: `00a925cfdcfc3349b5d0f3b8a4c312f01b813e363b4464f6f3d6de17804d950b`).

### 4. Build the Native macOS App (or Distributable GUI Installer DMG)

The first build runs the static x86-to-C recompiler on `game_data/S3.EXE`, compiles the generated C code and native runtime, and packages `build/ReSettlered III.app`:

```sh
make app
```

To build the distributable clickable macOS GUI installer (`build/Install ReSettlered III.app`) and compressed disk image (`build/ReSettlered-III-Installer.dmg`) — which requires **no** `game_data/` or copyrighted files:

```sh
make dmg
```

Launch the app:

```sh
open "build/ReSettlered III.app"
```

*(You can also run the CLI binary directly with `./build/resettlered3 -g game_data`.)*

If you move `ReSettlered III.app` to `/Applications`, either place your `game_data/` folder inside `ReSettlered III.app/Contents/Resources/game_data`, or simply launch the app and pick your `game_data/` folder when prompted by the native macOS folder picker.

User data (saved games, `settings.ini`, and `resettlered3.log`) is stored in:
```text
~/Library/Application Support/ReSettlered3/
```
(Override with `--user-dir DIR`.)

### 5. Optional: Install Community Maps (`settlers-united/s3-maps`)

Download a curated starter pack of 12 balanced community skirmish maps directly into `game_data/Map/User/`:

```sh
make maps
```

Or use `tools/install_maps.py` directly to browse, filter, or install maps into your user folder (so `ReSettlered III.app` picks them up immediately without rebuilding):

```sh
python3 tools/install_maps.py --list                # Browse all 740+ community maps
python3 tools/install_maps.py --players 2 --user    # Install 2-player maps into user folder
python3 tools/install_maps.py --search river --user # Search and install by name
python3 tools/install_maps.py --all --user          # Install the entire map library
```

Installed maps appear under **Single Player → Scenario → User Maps**.

### Linux & Steam Deck Installation

Install the build prerequisites (`sdl3`, `libvorbis`, `ffmpeg`, `freetype2`, `innoextract`, `curl`, `pkg-config`, `gcc`/`make`) via your distro package manager, then run the one-command Linux installer against your GOG `.exe` (with `-1.bin` alongside) or existing game folder:

```sh
./tools/install_linux.sh /path/to/setup_the_settlers_3_-_ultimate_collection_1.60_*.exe
```

This builds the native binary, installs `~/.local/bin/resettlered3`, and creates a desktop shortcut (`~/.local/share/applications/resettlered3.desktop`) that you can also add as a Non-Steam Game on Steam Deck. On Linux, desktop shortcuts use `Ctrl` instead of `Cmd` (e.g., `Ctrl+,` for Options, `Ctrl+S` for Quicksave) while keeping `Ctrl+1..9` unit control groups intact.

### iPadOS (Build & Sideload from Source)

Because ReSettlered III compiles `S3.EXE` statically to native `arm64` machine code, it needs **no JIT** and can be sideloaded directly onto an iPad using Xcode and a free Apple ID (Developer Mode enabled on the iPad).

**Prerequisites (on macOS):** Full Xcode (signed into an Apple ID in **Xcode → Settings → Accounts**), `cmake`, `ninja`, and your extracted `game_data/` + translated `gen/` (produced by running `make` on macOS first).

```sh
# 1. Cross-compile static iOS arm64 deps (SDL3, OGG/Vorbis, FreeType, minimal FFmpeg) — cached in build/ios-deps/
./tools/build_ios_deps.sh

# 2. Build, sign, install, and launch onto your USB-connected iPad
#    (use a unique reverse-DNS bundle ID for a free Personal Team)
python3 tools/build_ios.py --bundle-id com.yourname.resettlered3 --deploy
```

- **First launch on iPad**: On a free Personal Team, iPadOS requires trusting your developer profile once under **Settings → General → VPN & Device Management**.
- **Saves, Settings & Custom Maps**: Stored in **Files → On My iPad → ReSettlered III** (`Documents/ReSettlered3/`), directly accessible in the iPad Files app. Pass `--no-bundle-game-data` if you prefer to build a lightweight app and copy `game_data/` into `On My iPad → ReSettlered III/game_data/` via Files or Finder.
- **In-Game Map Browser**: Uses native `NSURLSession` on iPadOS so browsing and installing all 740+ community maps in **Options → Maps** works right on the iPad.

#### iPad Touch & Apple Pencil Controls

| Input | Action |
| --- | --- |
| **Apple Pencil Hover** | Moves cursor live (shows building placement & tooltips without clicking) |
| **Tap / Double-Tap** *(Touch or Pencil)* | Left-click / select all visible units of the same type |
| **1-Finger or Pencil Drag on Map** | Box-select units (on the 216px left sidebar: direct click/drag) |
| **Long-Press (~350 ms)** *(with radial ring)* | Right-click (send units / issue command / cancel placement) |
| **2-Finger Drag / Pinch** | Smooth 1:1 map camera pan & pinch-to-zoom (`100%`–`250%`, sidebar stays fixed) |
| **2-Finger Quick Tap** | Instant Right-click at midpoint |
| **Pencil Gen 2 Double-Tap / Pro Squeeze** | Toggle **Order Mode (Right-Click)** ↔ **Select Mode (Left-Click)** |
| **Top-Right Touch Dock** | `RMB` (hold for chord right-click with Pencil/finger, or tap to toggle), `2x`, `\|\|`, `Opt`, `Kb`, `<`/`>` collapse |
| **1-Finger / Pencil Vertical Swipe** | Smooth list scrolling in Settlers III menus and **Options → Maps** |
| **Hardware Keyboard / Mouse / Trackpad** | Works natively alongside Touch & Pencil |

---

## Multiplayer (LAN & Direct-IP Internet)

ReSettlered III implements DirectPlay 6 (`IDirectPlay4A` / `IDirectPlayLobby2A`) natively over standard TCP + UDP sockets on a single port (`47624` by default, configurable with `mp_port`):

### Playing on a Local Network (LAN)
1. **Host**: Open **Multi-player Game: LAN**, select **Internet TCP/IP Connection For DirectPlay**, leave **Host IP Address** blank, click **New Game**, choose your map & settings, and enter the lobby.
2. **Clients**: Open **Multi-player Game: LAN**, select **Internet TCP/IP Connection For DirectPlay**, click **Search for games**, select the host's game under **Open Games**, and click **Join Game**.
3. Once everyone clicks their **Ready** toggle (green button to the right of the chat line), the host clicks **OK** to launch the synchronized match.

### Playing over the Internet (Direct-IP)
- **Using Tailscale / ZeroTier / WireGuard** *(easiest, no port forwarding)*: Share the host's VPN IPv4 address (e.g., `100.x.y.z`), enter it into **Host IP Address** on the **Multi-player Game: LAN** screen (after selecting **Internet TCP/IP Connection For DirectPlay**), click **Search for games**, and join.
- **Using Direct Port Forwarding**: Forward **TCP port `47624`** (or your custom `mp_port`) on the host's router. Clients enter the host's public IPv4 or DNS hostname (optionally with `:port`, e.g., `myhost.example.com:47624`) into **Host IP Address** and click **Search for games** (discovery falls back automatically to TCP so only a single TCP port is required).
- **Desync Safety**: Simulation-altering single-player helpers (`Options → Modern`, fast-forward, and autosave) pause automatically during active multiplayer sessions so players with different `settings.ini` preferences stay 100% in sync, while pure client-side features (widescreen, map zoom, trackpad/WASD panning, S4 camera/selection hotkeys, and audio controls) remain enabled.

---

## Controls & Shortcuts

- **Options & Community Map Browser**: Click **Options** on the Main Menu or press `Cmd+,` (`Ctrl+,` on Linux) anytime — open the **Maps** tab to search, filter, and install 740+ community maps live
- **Compact In-Game HUD Bar** (off by default): Press `L` in-game to toggle the subtle top-right status pill (game clock, soldiers, idle carriers, speed/pause, zoom)
- **Native Scrollable List Scrolling**: Mouse wheel and two-finger trackpad scrolling work directly on all Settlers III map pickers, save/load lists, and scrollable dialogs, as well as the Options → Maps browser
- **Map Panning & Zoom**:
  - Two-finger trackpad swipe (smooth 2D scrolling matching macOS Natural Scrolling)
  - `W` / `A` / `S` / `D` keys (automatically disabled while typing in chat or dialogs)
  - Right-mouse drag, middle-mouse drag, arrow keys, or optional screen-edge scrolling
  - **Map Zoom (`100%`–`250%`, sidebar stays fixed)**: Trackpad pinch-to-zoom, `Cmd+Scroll` / `Ctrl+Scroll`, `=` / `-` (or Numpad `+` / `-`), and `Cmd+0` / `Ctrl+0` (or Numpad `0`) to reset to `100%`
- **Settlers IV–Style & Specialist Cycling Controls** (`s4_controls=1`):
  - **Double-click** a unit: select all nearby visible units of the same type
  - `X`: select all visible friendly soldiers on screen
  - `H`: jump camera to HQ / cycle military towers
  - `Space`: jump camera to the latest game event / alert
  - `,` / `.` / `/` / `M` / `N`: cycle & select **Pioneers**, **Geologists**, **Thieves**, **Priests**, and **Ships / Ferries** (prioritizing idle units first)
- **Economy & Building Micromanagement Hotkeys** (select a building first):
  - `P` on a **Construction Site**: toggle High Priority (workers + planks/stones first)
  - `Shift+1`..`Shift+8` on a **Construction Site**: cap diggers/builders on that site (`Shift+0` resets to default)
  - `P` on a **Mine**: toggle High Food Priority
  - `G` on a **House**: toggle Idle-Settler Gathering Point for that EcoSector
  - `P` on a **Market / Landing Place**: toggle `Production Only` vs. `All (incl. Storage)` sourcing
- **Window & macOS Shortcuts**:
  - `Cmd+F` or `Alt+Enter`: toggle borderless fullscreen
  - `Cmd+M`: minimize window
  - `Cmd+Q`: clean quit
  - Audio automatically mutes when the window loses focus (`mute_unfocused=1`)
- **Game Speed (Single-Player)**:
  - `]` / `[`: increase / decrease smooth simulation speed (`1×` / `2×` / `3×` / `4×`)
  - `\`: reset speed to `1×`
- **Saving**:
  - Automatic periodic single-player autosave into Slot 8 every 5 game minutes (`autosave=1`)
  - `Cmd+S`: immediate quicksave to the configured autosave slot
  - `Cmd+Shift+A`: cycle autosave interval live (`Off` / `2 min` / `5 min` / `10 min` / `15 min`)
- **Audio**:
  - `Cmd+-` / `Cmd+=`: decrease / increase music volume in 10% steps
  - `Cmd+Shift+M`: mute / unmute music
  - Independent SFX, Music, and Cutscene volume sliders in **Options → Audio**
- **Resolution (In-Game)**:
  - `F1` / `F2` / `F3`: switch between `640×480`, `800×600`, and widescreen (`W×768`)

## Configuration (`settings.ini` or `--set KEY=VALUE`)

All options below can be configured from the in-game **Options** menu (`Cmd+,`), edited in `~/Library/Application Support/ReSettlered3/settings.ini`, or overridden on the command line with `--set KEY=VALUE`:

| Setting | Default | Description |
| --- | --- | --- |
| `display_mode` | `2` | `0` = Fullscreen, `1` = Borderless, `2` = Windowed |
| `widescreen` | `1` | Expand Mode 3 (`1024×768`) horizontally to match display aspect ratio |
| `map_zoom` | `1` | Enable smooth `100%`–`250%` map zoom with fixed `216px` sidebar |
| `display_width` | `0` | Custom widescreen width (`1024`–`1920`, `0` = auto from display) |
| `display_height` | `0` | Custom height (`768` recommended, `0` = `768`) |
| `scale_filter` | `0` | `0` = Sharp Pixel, `1` = Smooth bilinear, `2` = Crisp 2× (EPX), `3` = Nearest |
| `menu_backdrop` | `1` | Atmospheric stone-and-gold frame around 4:3 menus on widescreen displays |
| `hud_bar` | `0` | Optional subtle top-right in-game HUD pill (clock, soldiers, idle carriers, speed, zoom; `L`) |
| `vsync` | `1` | Sync presentation to display refresh |
| `show_fps` | `0` | Show frame rate / frame time overlay in top-left corner |
| `sfx_volume` | `100` | Master volume for DirectSound SFX & voices (`0`–`100`) |
| `music_volume` | `45` | CD-audio OGG soundtrack volume (`0`–`100`) |
| `cutscene_volume` | `100` | Cutscene & mission briefing voiceover volume (`0`–`100`) |
| `mute_unfocused` | `1` | Mute audio while the window is in the background |
| `auto_pause` | `0` | Automatically pause single-player matches when switching to another app |
| `two_finger_pan` | `1` | Enable two-finger trackpad map panning |
| `pan_speed` | `100` | Touchpad & WASD pan sensitivity in percent (`25`–`300`) |
| `wasd_pan` | `1` | Enable `W`/`A`/`S`/`D` camera panning (auto-disabled while typing) |
| `s4_controls` | `1` | Enable double-click select, `X` soldiers, `H` home, `Space` event, `, . / M N` specialists |
| `middle_scroll` | `1` | Middle mouse button acts like right-drag for panning |
| `edge_scroll` | `0` | Enable screen-edge mouse scrolling (works alongside RMB drag) |
| `autosave` | `1` | Enable periodic single-player autosaving |
| `autosave_minutes` | `5` | Game minutes between autosaves (`1`–`60`) |
| `autosave_slot` | `8` | Save slot (`1`–`8`) used for autosave & `Cmd+S` quicksave |
| `fast_forward` | `1` | Enable `1×`–`4×` smooth speed hotkeys (`[` / `]` / `\`) |
| `max_diggers` | `0` | Default max diggers per construction site (`0` = unlimited, `1`–`8`) |
| `max_builders` | `0` | Default max builders per construction site (`0` = unlimited, `1`–`8`) |
| `language` | `0` | Game language (`0` = Auto-detect, `9` = EN, `7` = DE, `12` = FR, `10` = ES, `16` = IT, `21` = PL) |
| `skip_intro` | `0` | Skip startup AVI cutscenes straight to the Main Menu |
| `unblock_workers` | `1` | Nudge idle carriers off tiles needed by farmers, foresters, vintners & rice farmers |
| `smart_work_area` | `1` | Auto-recenter depleted woodcutters, foresters & waterworks |
| `construction_qol` | `1` | Enable construction site digger/builder limits & priority (`P` / `Shift+1..8`) |
| `mine_priority` | `1` | Boost food priority for starving & user-prioritized mines (`P`) |
| `house_gather` | `1` | Enable house idle-settler gathering point (`G` on selected house) |
| `market_prod_only` | `1` | Markets & landing places pull from production buildings only (`P` overrides) |
| `mp_port` | `47624` | TCP/UDP port used for hosting & Direct-IP multiplayer (`1024`–`65535`) |

### Diagnostic CLI Flags

- `--fps`: log frame rate every 5 seconds.
- `--lan-test N`: bind instance `N` (`1`–`9`) to `127.0.0.1:(47620 + N)` for local multi-instance LAN testing on one Mac.
- `--headless --screenshot out.bmp --exit-after 5000`: headless smoke test.
- `--wav out.wav`: record audio output to a WAV file.
- `-v` / `-v -v`: verbose / trace logging.

## Architecture Overview

- **`recomp/` & `config/`**: Static x86-to-C translator (using Capstone) that lifts `S3.EXE` into generated C modules (`gen/`).
- **`runtime/` & `runtime/win32/`**: Native macOS `arm64`, iPadOS `arm64`, & Linux runtime implementing Win32, cooperative guest threads (including native ARM64 coroutine switching in `coro_arm64.S`), DirectDraw 7 (via SDL3, with Scale2x/EPX upscaling and widescreen menu framing), DirectSound / OGG Vorbis / FFmpeg AVI playback, DirectInput, FreeType GDI font rasterization, the 6-tab `Options` & Community Map Browser overlay (`options_ui.c`, `map_browser.c`), iPadOS UIKit/Apple Pencil/multi-touch support (`ios_bridge.m`, `ios_input.c`), auto-detected multi-language registry (`advapi32.c`), and native DirectPlay 4A / DirectPlayLobby 2A LAN & Direct-IP multiplayer (`win32/dplay.c`).
- **`patches/`**: Optional gameplay, display, and macOS QoL patches (`widescreen.c`, `s3_qol.c`, `s3_modern.c`, `crt_fast.c`), all toggleable via `Options` (`Cmd+,`) or `settings.ini`.
- **`installer/` & `tools/`**: Native SwiftUI macOS GUI setup wizard (`InstallerApp.swift`, `MakeInstallerIcon.swift`), self-contained dylib relocator & `.dmg` packager (`make_installer.py`, `bundle_dylibs.py`, `build_game.py`), `.app` packager with squircle icon extractor (`make_app.py`), iPadOS cross-compile & sideloading scripts (`build_ios_deps.sh`, `build_ios.py`), and community map library installer (`install_maps.py`).

## What Works & Known Limitations

- **Working**: Full Indeo 5 AVI intro & campaign cutscenes, mission briefing voiceovers, Main Menu & built-in Options UI, Tutorial, Base/Mission CD/Amazon Campaigns, Single Player Scenarios & Custom Maps, **LAN & Direct-IP Internet Multiplayer** (DirectPlay 4A / TCP+UDP), widescreen `W×768` + `640×480` / `800×600`, smooth map zoom, trackpad / WASD / RMB-drag panning, smooth `1×`–`4×` fast-forward, periodic autosave & quicksave, DirectSound SFX, OGG Vorbis soundtrack, and persistent saves/campaign progress.
- **Limitations**: The original Blue Byte Game Channel Internet lobby server (`bluebyte.de:3344`, accessed via *Multi-player Game: Internet*) was shut down years ago; use **Multi-player Game: LAN → Internet TCP/IP Connection For DirectPlay** with **Host IP Address** for Internet play instead.

## License & Credits

Licensed under **GNU General Public License v3.0 or later (GPL-3.0-or-later)** — see [LICENSE](LICENSE) and [CREDITS.md](CREDITS.md).

- The x86-to-C static recompiler (`recomp/`), PE loader (`common/`), and Win32/DirectX/SDL3 runtime (`runtime/`) are adapted from [ReSettlered IV](https://github.com/fthomys/ReSettlered4) (`GPL-3.0-or-later`).
- *The Settlers III* (*Die Siedler III*) was developed by Blue Byte and is published by Ubisoft. This project is an independent open-source engine reimplementation and is not affiliated with or endorsed by Ubisoft or Blue Byte.
