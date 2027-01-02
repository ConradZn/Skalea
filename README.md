<p align="center">
  <img src="assets/icon-macos.png?v=20" width="112" height="112" alt="Skalea Icon" />
</p>

<h1 align="center">Skalea</h1>

<p align="center">
  <strong>Native 1:1 fractional HiDPI scaling (1.125×–1.875×) right inside macOS System Settings — zero app required, zero 2× supersampling.</strong><br/>
  Open-source kernel extension (<code>Skalea.kext</code>) enabling true 1:1 native framebuffer fractional scaling (1.125×–1.875×) with native Apple <strong>System Settings → Displays</strong> Retina tiles on any laptop or external monitor (1080p, 1920×1200, 2K 1440p/1600p, 3:2 3000×2000, Ultrawide, 4K) · Zero 2× supersampling iGPU waste · macOS 26 Tahoe (x86_64).
</p>

<p align="center">
  <a href="https://conradzn.github.io/Skalea/"><strong>Website</strong></a> ·
  <a href="https://github.com/ConradZn/Skalea/releases/latest">Download v1.0.56</a> ·
  <a href="#reporting-issues--diagnostics">Report an Issue</a> ·
  <a href="#why-skalea">Why Skalea</a> ·
  <a href="#supported-modes">Supported Modes</a> ·
  <a href="#known-issues">Known issues</a> ·
  <a href="#release-history">Release history</a> ·
  <a href="#installation">Installation</a> ·
  <a href="#building-from-source">Build from Source</a> ·
  <a href="#boot-arguments">Boot Arguments</a> ·
  <a href="#license">License</a>
</p>

<p align="center">
  <img src="https://img.shields.io/badge/macOS-26.7.4%20%7C%2026.7.5%20Tahoe-18181B?style=flat-square&logo=apple&logoColor=white" alt="macOS 26.7.4 / 26.7.5 Tahoe" />
  <img src="https://img.shields.io/badge/Arch-x86__64-27272A?style=flat-square" alt="x86_64" />
  <img src="https://img.shields.io/badge/Lilu-1.6%2B%20Plugin-3F3F46?style=flat-square" alt="Lilu 1.6+ Plugin" />
  <img src="https://img.shields.io/badge/Skalea.kext-Open%20Source-16A34A?style=flat-square" alt="Open Source Kext" />
</p>

<p align="center">
  <img src="assets/system-settings-displays.png?v=5" width="760" alt="Native macOS System Settings Displays 5-tile Retina picker powered by Skalea.kext" />
  <br />
  <sub><strong>New in v1.0.50:</strong> Just drop <code>Skalea.kext</code> into OpenCore — macOS <strong>System Settings → Displays</strong> natively unlocks Apple's Retina scaling tiles (<em>Larger Text · Default · More Space</em>) running 1:1 native fractional HiDPI, with no companion app required.</sub>
</p>

> [!IMPORTANT]
> **Supported macOS versions:** `Skalea.kext` currently supports **only the latest 2 macOS 26 Tahoe releases** — **macOS 26.7.4 (`25G429`)** and **macOS 26.7.5 (`25G450`)** (`x86_64`). macOS Sequoia **15.8.2 (`24H232`)** and **15.8.5 (`24H350`)** have [experimental support](#macos-sequoia-experimental). Older Tahoe builds, other Sequoia builds and earlier macOS versions (Sonoma, etc.) are not supported yet.

---

## macOS Sequoia (experimental)

Experimental support covers **macOS 15.8.2 (24H232) and 15.8.5 (24H350), x86_64h** only. It was developed on 15.8.2 on Intel UHD 630 with a 1920×1080 panel, where it boots with every patch applied and drives the 1.5× mode. One short sleep and wake went through; hibernation, the other scales and longer use have not been checked. Every other Sequoia build is left unpatched and reports `unsupported-build`; `-skaleabeta` does not override this.

The 15.8.5 patches were carried over from 15.8.2 by `scripts/port_sequoia.py`. The same machine has since been updated to 15.8.5: it boots with them and works at 1.5×. Sleep and wake have not been checked there. Before you update macOS, have a way to edit `config.plist`, and add `-skaleaoff` for the update itself.

Included: the fractional modes, the WindowServer compositing fixes, the AppKit 1 pt layout grid, the QuickLook thumbnail fix and a Sequoia-only fix for a WindowServer crash (window shadow blur radii that only fractional scales produce). Also Chromium window size snapping (nothing to do at 1.5×; not yet tried in a real Chromium app), Firefox/Zen window buttons, the System Settings resolution tiles, images in AppKit buttons, sharper SwiftUI text, clipped legacy checkboxes, Safari tile seams and, Sequoia only, the window buttons, help buttons, slider thumbs and stepper arrows that CoreUI draws with their sides cut off, as well as push, pop-up, combo, segmented and toolbar buttons, rounded text and search fields, scrollers and circular sliders, which it draws too large (the focus ring of a search field lost its top and bottom). Table alignment and SwiftUI coordinate rounding are left out: on Sequoia they were not needed or did harm in testing. Of the performance patches only the first one below is included.

Performance patches, checked by rendering with Core Animation off screen (`tests/test_quartzcore_perf.m`), without a measurement on the running desktop:

- **Z12, ported** (`Skalea_qc_bg_cull`): at fractional scales a layer's background was drawn in full behind its opaque sublayers. Now that part is skipped as at 1× and 2×, including an Apple defect of those scales: a corner radius larger than half the layer's short side, with only some corners masked, can leave a hole at a corner. 30 overlapping full-size layers at 1.5×: about 3.3 → 2.8 ms per frame; pixels stay within ±1 of 255.
- **Z13, left out**: the wait for the GPU every 128 render passes exists on Intel (about 3 ms of CPU time in a frame with 151 passes), but equally at 1× and 2×, and why Apple waits there is unknown.
- **Z15, left out**: AppKit layers on Sequoia have no edge antialiasing mask, so they never take the slow path. For other layers the patch would change the edge pixels.
- **Z18, left out**: the thresholds apply only to blurs of `high` quality. They change pixels at every scale, without a clear gain.

Also ported: the Finder and Screen Sharing patches. The Finder ones are applied on the development machine; Screen Sharing has not been tried, as it is turned off there. Finder requests finished thumbnails again and again at fractional scales (seen at 1.5× as constant CPU load), and posts a wrong drag position while it updates a drag preview (seen in the code, not on screen). The drag bug does not depend on the scale, so that patch applies at every scale, including 1× and 2×. Screen Sharing tells the viewer a scale that it does not know; the fix matters only on a Mac that shares its screen. These files are compressed on the sealed system volume, so the kext also hooks APFS verification (`_apfs_vnop_verify`) to hash the original bytes of the patched pages. If that hook cannot be installed, `Skalea_ApfsVerify` stays `inactive` and these files are not patched. `Skalea_FinderThumb`, `Skalea_FinderDrag` and `Skalea_ScreenShare` turn to `patched` only once the code is first used.

Things to know:

- An app that assumes a whole-number screen scale draws wrongly. LibreOffice fills only 2/3 of its window at 1.5×; `launchctl setenv SAL_FORCE_HIDPI_SCALING 2` before it starts fixes that (put it in a LaunchAgent to keep it after logout).
- CoreUI still draws the artwork of progress bars, level indicators, color wells, switches, disclosure triangles, separators and a few other parts too large at fractional scales: the fix for buttons shows lines on them or comes out worse.
- Where two pieces of a button meet, there can be a faint 1 px line, most visible on filled segmented buttons.
- The tiles work by marking the panel as Retina, so it is named **Built-in Retina Display**.
- Window size snapping does not apply to a frame that arrives from the window server, and at 1.125× a full-width Chromium window ends 3 pt short.
- While Firefox's `XUL` is patched in memory, reading the file returns the patched bytes, so `codesign --verify` of Firefox fails and a byte copy carries the patch. The patched 4 KB page is accepted on the patched bytes alone, as on Tahoe.

Install like below, with `MinKernel` `24.0.0`. Try it on a USB EFI first, and keep `-skaleaoff` at hand: a bad patch can stop WindowServer before the login screen.

The patches are fixed bytes generated from `sequoia/*.py`, which are written against 15.8.2. Another build has its places in `sequoia/<build>.json`. The generator reads the shared cache of the running system, and for each other build the copy in `build/<build>/cache`:

```bash
python3 -I scripts/gen_sequoia.py          # writes src/sequoia_<build>.inc for every build
clang++ -std=c++14 -O2 -Isrc tests/test_sequoia_table.cpp -o build/test_sequoia_table && build/test_sequoia_table
clang++ -std=c++14 -O1 -Isrc tests/test_standalone.cpp -framework CoreGraphics -o build/test_standalone && build/test_standalone
./scripts/build.sh Release
ioreg -rn Skalea | grep Skalea_            # after booting: each fix reports patched/partial/inactive
```

To port to one more build, take the x86_64h shared cache, `Finder`, `AppleVNCServer` and `ScreensharingAgent` from it, then:

```bash
python3 -I scripts/port_sequoia.py <build> <its dyld_shared_cache_x86_64h> <root of its system files>
python3 -I scripts/gen_sequoia.py
build/test_sequoia_table <build> <its dyld_shared_cache_x86_64h>
build/test_standalone <build> <root of its system files>
```

The porting tool prints what it had to guess (functions that changed, or that exist more than once). Read those before using the result, and add the new table to `src/sequoia_patch.hpp`.

---

## Reporting Issues & Diagnostics

Hit a bug, refresh-rate problem, visual glitch, or stutter? Open a [GitHub Issue](https://github.com/ConradZn/Skalea/issues/new) and attach `skalea-diagnostics.txt`:

- **1-Click Diagnostics (Optional `Skalea.app`):** You don't need any app to use Skalea, **but** if you want to report an issue effortlessly, the optional **`Skalea.app`** includes a **1-click Diagnostics → Save to Desktop / Copy Report** button (plus a 1-click sRGB ColorSync fix and EFI kext updater).
- **Or generate it directly from Terminal:**

```bash
{ echo "=== SYSTEM ==="; sw_vers; uname -m; echo "=== SKALEA KEXT ==="; ioreg -l | grep '"Skalea_' | sort -u; echo "=== DISPLAYS ==="; system_profiler SPDisplaysDataType; echo "=== MODES (logicalW x H | pixelW x H | Hz | ioModeID) ==="; swift -e 'import CoreGraphics; let d=CGMainDisplayID(); let cur=CGDisplayCopyDisplayMode(d); if let c=cur { print("CURRENT:", c.width, c.height, c.pixelWidth, c.pixelHeight, c.refreshRate, c.ioDisplayModeID) }; if let ms=CGDisplayCopyAllDisplayModes(d, [kCGDisplayShowDuplicateLowResolutionModes: kCFBooleanTrue] as CFDictionary) as? [CGDisplayMode] { for m in ms { print(m.width, m.height, m.pixelWidth, m.pixelHeight, m.refreshRate, m.ioDisplayModeID) } }'; } > ~/Desktop/skalea-diagnostics.txt && echo "Saved ~/Desktop/skalea-diagnostics.txt"
```

If you are reporting **FPS drops / UI stutter** (window dragging, Mission Control, Quick Look, etc.), also append a 3-second `WindowServer` sample while reproducing the stutter:

```bash
echo "Reproduce the stutter now..." && sleep 2 && sudo sample WindowServer 3 -file /tmp/ws.txt && { echo "=== WINDOWSERVER SAMPLE ==="; tail -n 150 /tmp/ws.txt; } >> ~/Desktop/skalea-diagnostics.txt && rm -f /tmp/ws.txt && echo "Appended WindowServer trace to ~/Desktop/skalea-diagnostics.txt"
```

---

## Why Skalea

**Skalea.kext** is an open-source Lilu kext that implements native 1:1 fractional HiDPI rendering on non-Retina and native 2K/4K displays without 2× virtual framebuffer upscaling.

Classic macOS 2× HiDPI (and tools like **BetterDisplay** or **Crisp**) produces a sharp scaled UI, **but** forces macOS to render an oversized 2× virtual framebuffer (such as `2880×1620` on a `1080p` laptop, or `3840×2160` 4K on a native 2K `2560×1440` laptop) and downscale it via the Pipe Scaler on every frame. That wastes **2.25× to 4× GPU fill-rate & VRAM**, makes Intel UHD / Iris iGPUs run hotter, and drains battery.

**Skalea** takes a fundamentally different approach — for **smaller and larger displays alike**:

- **True 1:1 Native Pixel Rendering** — macOS renders text, vectors, and UI natively at fractional density (`1.125×` to `1.875×`) straight into your panel's **exact native physical pixels** (`1920×1080`, `1920×1200`, `2160×1440`, `2560×1440`, `2560×1600`, `2880×1800`, `3000×2000`, `3440×1440`, `3840×2160`, and more — `100%` native 1:1 pixels, `0%` 2× supersampling overhead, Pipe Scaler **OFF**).
- **Up to 68% Fewer GPU Pixels vs BetterDisplay / Crisp / 2× HiDPI** — Ideal for Intel UHD / Iris iGPUs (`UHD 620`, `UHD 630`, `Iris Plus`) on both Full HD and native 2K laptops or desktop monitors.
- **Full Compositor & AppKit Compatibility** — Full native support across `WindowServer`, `Metal`, `QuartzCore` (Liquid Glass, Dock, Control Center, backdrop blur, Genie minimize), `CoreDisplay`, `CoreGraphics`, `AppKit` AutoLayout, and Chromium/Electron apps (Chrome, VS Code, Electron).
- **Native macOS System Settings Integration (No App Required)** — Starting with **`v1.0.50`**, `Skalea.kext` unlocks Apple's native **System Settings → Displays** Retina tile picker (*Larger Text · Default · More Space*) on built-in laptops (13"–17") and external monitors (1080p/2K/3K/ultrawide) directly out of the box, plus all 9 exact modes via *Advanced… → Show resolutions as list*.
- **Optional Companion App (`Skalea.app`)** — Not required for daily use; available as an optional download if you want **1-click Diagnostics export**, 1-click EDID gamma 2.2 → sRGB fix, or automatic OpenCore EFI updates.
- **Built-in safeguards** — Shared-cache page wiring with clean shutdown release (no separate `SharedCacheWire.kext` required), a Tahoe version check, per-page byte checks, and an instant `-skaleaoff` kill-switch.

---

## Supported Modes

Skalea dynamically injects **9 native-framebuffer fractional HiDPI modes** derived from your panel's physical native `1×` resolution:

| Scale Factor | On `1920×1080` Panel | On `3000×2000` (3:2) Panel | Savings vs Classic 2× HiDPI |
| :---: | :---: | :---: | :---: |
| **`1.00×`** | `1920×1080` *(Native 1×)* | `3000×2000` *(Native 1×)* | — |
| **`1.125×`** | `1707×960` | `2667×1778` | **~68% fewer pixels** |
| **`1.20×`** | `1600×900` | `2500×1667` | **~64% fewer pixels** |
| **`1.25×`** | `1536×864` | `2400×1600` | **~61% fewer pixels** |
| **`1.333×`** | `1440×810` | `2250×1500` | **~56% fewer pixels** |
| **`1.429×`** | `1344×756` | `2100×1400` | **~49% fewer pixels** |
| **`1.50×`** | `1280×720` | `2000×1333` | **~44% fewer pixels** |
| **`1.60×`** | `1200×675` | `1875×1250` | **~36% fewer pixels** |
| **`1.75×`** | `1097×617` | `1714×1143` | **~23% fewer pixels** |
| **`1.875×`** | `1024×576` | `1600×1067` | **~12% fewer pixels** |

> Also scales automatically on `1920×1200`, `2160×1440`, `2560×1440`, `2560×1600`, `2880×1800`, `3440×1440`, and `3840×2160` displays.

---

## Requirements

- **macOS:** Currently supported **only on the latest 2 macOS 26 Tahoe releases** — **macOS 26.7.4 (`25G429`)** and **macOS 26.7.5 (`25G450`)** (`x86_64`). No beta boot argument is required. All core patches (`CoreDisplay` multi-refresh-rate mode injector, Gecko/Zen Browser `XUL` window-button scaling fix, Apple Screen Sharing / VNC remote display fix `Skalea_ScreenShare`, per-4KB `onCsValidateRange` validation, APFS SSV `_apfs_vnop_verify` post-sleep hook, QuartzCore compositor/blur/scroll fixes, AppKit & SwiftUI layout fixes, Finder thumbnail/rename fixes, and QuickLook thumbnail scale fix) are verified on these two Tahoe builds. Older Tahoe builds and earlier macOS versions are not supported yet.
- **Bootloader:** OpenCore with **`Lilu.kext` 1.6.0+**
- **Recommended:** Test on a backup/USB EFI first before copying to your internal system EFI.

---

## Installation

**Zen Browser & Firefox** — `Skalea.kext` (`v1.0.44+`) automatically fixes overlapping macOS window controls across Zen Browser and Firefox updates (version- and path-independent `XUL` patch). If you installed the [previous CSS workaround](extras/zen/README.md), remove the Skalea rules from your profile after updating.

1. Download **`Skalea-v1.0.56-Kext.zip`** from **[Releases](https://github.com/ConradZn/Skalea/releases/latest)**.
2. Copy **`Skalea.kext`** into `EFI/OC/Kexts/`.
3. Add **`Skalea.kext`** to `EFI/OC/config.plist` under `Kernel -> Add` **after `Lilu.kext`** (`MinKernel`: `25.0.0`, `Enabled`: `true`).
4. Reboot macOS.
5. Open **System Settings → Displays** and pick your scaling tile (*Larger Text · Default · More Space*) — **no extra app required!**
   - Want all 9 exact fractional scales (`1.125×`–`1.875×`)? Click **Advanced… → Show resolutions as list**.
6. *(Optional)* Only if you want **1-click Diagnostics export** (for GitHub bug reports), 1-click sRGB ColorSync profile switching, or 1-click EFI updates, you can also download `Skalea.app` from Releases, copy it to `/Applications/`, and run `xattr -cr /Applications/Skalea.app`.

> [!TIP]
> **Recommended for crisp, comfortable text on non-Retina displays:** Set macOS font smoothing to Light (`1`):
> ```bash
> defaults -currentHost write -g AppleFontSmoothing -int 1
> ```
> Log out/in (or relaunch open apps) to apply. Revert anytime with `defaults -currentHost delete -g AppleFontSmoothing`.

### Verify Kext Telemetry

```bash
ioreg -rn Skalea | grep Skalea_
```

Example on macOS 26.7.5 (the build number and patch count can vary):
```text
"Skalea_Version" = "1.0.56"
"Skalea_Status" = "active"
"Skalea_Build" = "25G450"
"Skalea_MpTiles" = "patched"
"Skalea_MpHiDpi" = "patched"
"Skalea_QcAsyncFlush" = "patched"
"Skalea_QcLayerCull" = "patched"
"Skalea_QcBgSub" = "patched"
"Skalea_QcMaskEdge" = "patched"
"Skalea_AkBaseline" = "patched"
"Skalea_SuicRectSize" = "patched"
"Skalea_ApfsVerify" = "hooked"
"Skalea_FinderThumb" = "patched"
"Skalea_CrackAlign" = "patched"
"Skalea_PatchedPages" = 30
```

---

## Building from Source

The full source code of **`Skalea.kext`** is included in this repository (`src/`, `Resources/`, `scripts/build.sh`, `tests/`).

Requirements: macOS with Xcode Command Line Tools (`clang++`, `plutil`, `strip`, `curl`, `git`). The build script automatically fetches `MacKernelSDK` and debug `Lilu.kext`.

```bash
./scripts/build.sh Release
```

The compiled kext will be output to `build/Release/Skalea.kext`.

---

## Boot Arguments

| Boot Argument | Description |
| :--- | :--- |
| `-skaleaoff` | Completely disables Skalea at boot (kill-switch) |
| `-skaleadbg` | Enables verbose kernel debug logging |
| `-skaleabeta` | Overrides the Tahoe version check for experimental use outside 26.x. Unnecessary on Tahoe. |

---

## Known Issues & App Compatibility

- **JetBrains IDEs (IntelliJ IDEA, PyCharm, WebStorm, CLion, GoLand, Android Studio…):** JetBrains Runtime (JBR 25) truncates macOS fractional `double` scales to `int` inside `java.desktop` (plus a `RepaintManager` double-scaled `clearRect` bug affecting popups/notifications), causing the UI to clip to `1/scale` (e.g. 75% at `1.333×`). Because those 7 classes live in compressed JVM bytecode rather than native Mach-O system binaries, use the tested zero-modification `--patch-module` overlay by [@Ce1lo](https://github.com/Ce1lo) ([#10](https://github.com/ConradZn/Skalea/issues/10)): **[Ce1lo/jbr-fractional-scale-macos](https://github.com/Ce1lo/jbr-fractional-scale-macos)** (full window, razor-sharp 1:1 native fractional HiDPI, no reboot required).

No other known issues currently reported in `v1.0.56`. If you notice a visual, refresh-rate, or performance issue on a specific macOS Tahoe build, GPU, or display, please open an [issue](https://github.com/ConradZn/Skalea/issues) using the [diagnostics section](#reporting-issues--diagnostics) at the top of this README.

## Release history

The table follows development order. Testing moved from Tahoe 26.7.4 (25G429) to 26.7.5 (25G450) after v1.0.30.

| Version | What changed |
| --- | --- |
| [v1.0.11](https://github.com/ConradZn/Skalea/releases/tag/v1.0.11) | Introduced eight fractional HiDPI modes from 1.125× to 1.75×, rendering directly at panel resolution. Added the Skalea app for switching modes. |
| [v1.0.12](https://github.com/ConradZn/Skalea/releases/tag/v1.0.12) | Sharpened the menu bar, Finder and other AppKit windows. Fixed authentication prompts in System Settings, Open and Save dialogs, and misaligned window edges. |
| [v1.0.17](https://github.com/ConradZn/Skalea/releases/tag/v1.0.17) | Fixed invisible sign-in popups and black startup screens in Chromium and Electron apps. Reduced one-pixel redraw lines and seams in Finder, the Dock and translucent panels. |
| [v1.0.18](https://github.com/ConradZn/Skalea/releases/tag/v1.0.18) | Restored full occlusion culling so the GPU could skip covered windows. Reduced redraw work during scrolling and animations, and refined Liquid Glass edges and the Lock Screen clock. |
| [v1.0.19](https://github.com/ConradZn/Skalea/releases/tag/v1.0.19) | First attempt to fix freezes and white strips when resizing Chrome and Electron windows. Added Check for Updates and a new app icon. The resize change caused a Chrome launch regression. |
| [v1.0.21](https://github.com/ConradZn/Skalea/releases/tag/v1.0.21) | Replaced the earlier resize fix to stop Chrome from crashing or opening invisibly. Fixed window tiling. Manual resizing still needed work. |
| [v1.0.22](https://github.com/ConradZn/Skalea/commit/75e9b5e) (source only) | Set the kext deployment target to macOS 26.0 and adjusted scroll blur detection. The search field blur issue remained open. |
| [v1.0.23](https://github.com/ConradZn/Skalea/releases/tag/v1.0.23) | Enabled Skalea by default on Tahoe 26.x starting with 26.0. Removed the need for the <code>-skaleabeta</code> boot argument. |
| [v1.0.24](https://github.com/ConradZn/Skalea/releases/tag/v1.0.24) | Improved Finder drag previews by correcting the pointer coordinates. Previews could still jump in list view. |
| [v1.0.25](https://github.com/ConradZn/Skalea/releases/tag/v1.0.25) | Fixed Chrome and Electron windows freezing when dragged by an edge or corner at fractional scales. |
| [v1.10.25.1](https://github.com/ConradZn/Skalea/releases/tag/v1.10.25.1) | Released an optional CSS workaround for overlapping Zen Browser window controls. The app and kext stayed at v1.0.25. |
| [v1.0.29](https://github.com/ConradZn/Skalea/releases/tag/v1.0.29) | Restored blur behind the System Settings search field while scrolling. Restored Finder toolbar blur and fixed jumping or stuck drag previews in list view. Moved the Zen window control fix into the kext, so the tested Zen build no longer needs custom CSS. |
| [v1.0.30](https://github.com/ConradZn/Skalea/releases/tag/v1.0.30) | Fixed clipped checkboxes at fractional scales in OCAuxiliaryTools. The fix targets the legacy macOS checkbox drawing path. |
| v1.0.31 (test) | Updated patch matching for Tahoe 26.7.5 (25G450). |
| v1.0.32 (test) | Restored the circular shape of download indicators and improved sidebar blur at fractional scales. |
| [v1.0.33](https://github.com/ConradZn/Skalea/releases/tag/v1.0.33) | Fixed missing blur behind Search when opening System Settings and reduced the blue line beside the download indicator. |
| v1.0.34 (test) | Improved battery percentage sharpness and removed the remaining blue line on the wallpaper download indicator. |
| v1.0.35 (test) | Corrected Spotlight clipping when starting at 1.25×. Switching scales could still clip the icon. |
| [v1.0.36](https://github.com/ConradZn/Skalea/releases/tag/v1.0.36) | Fixed Spotlight clipping after switching to 1.25×. |
| [v1.0.37](https://github.com/ConradZn/Skalea/releases/tag/v1.0.37) | Fixed Finder crash (stack overflow) when renaming files/folders at fractional scales. Eliminated `vn_getpath()` cache thrashing across split dyld shared-cache subfiles and app binaries, and raised the wired-chunk table from 32 to 64. Added `1.875×` mode plus dedicated `3000×2000` (3:2 Huawei MateBook / Surface), `2160×1440`, and `2880×1800` panel profiles and 1-click EDID `gamma 2.2` → `sRGB` ColorSync profile switching in `Skalea.app`. |
| [v1.0.38](https://github.com/ConradZn/Skalea/releases/tag/v1.0.38) | Fixed high CPU usage in Finder (150%+) and `com.apple.quicklook.ThumbnailsAgent` (80%+, heavy `index.sqlite-wal` writes) at fractional scales (`1.20×`, `1.333×`, `1.429×`, `1.60×`) by removing `QuickLookThumbnailing`'s integer-pixel scale clamp (`Page Z11`, works on both 25G429 and 25G450) so thumbnails render at full native fractional resolution. Restored Finder chunk wiring to prevent `SIGBUS` after sleep. |
| [v1.0.39](https://github.com/ConradZn/Skalea/releases/tag/v1.0.39) | Fixed Finder failing to relaunch (`SIGKILL` / Code Signature Invalid) after Force Quit or `killall Finder`: removed standalone vnode IOPL wiring on Finder, corrected `onCsValidatePage` pre-validation bitmask (`0xf` / `VMP_CS_ALL_TRUE`), and added a `_cs_validate_range` hook so Finder/Zen patches persist cleanly across page eviction and relaunches. |
| [v1.0.40](https://github.com/ConradZn/Skalea/releases/tag/v1.0.40) | Fixed the root cause of infinite high CPU usage in Finder, `ThumbnailsAgent`, and `*ThumbnailExtension` at fractional scales on both Tahoe 26.7.4 (25G429) and 26.7.5 (25G450): Finder stores thumbnail cache keys with integer `uint8_t` scale (`1`) and then compared `double` `{1.0}` against fractional `neededScales` (`{1.333...}`), causing endless re-extraction. Also enabled the Finder inline-rename fix (`Skalea_CrackAlign`) on Tahoe 26.7.4 (25G429), resolving Desktop and folder rename failures there. |
| [v1.0.41](https://github.com/ConradZn/Skalea/releases/tag/v1.0.41) | Fixed FPS drops and stuttering when dragging Finder and Liquid Glass windows on Intel iGPUs (both Tahoe 26.7.4 `25G429` and 26.7.5 `25G450`): replaced `QuartzCore`'s synchronous `MetalContext::finish()` (`waitUntilCompleted`) stall at every 128th render-target switch (`Skalea_QcAsyncFlush`) with non-blocking `MetalContext::flush(true)`, restored O(1) dirty-bounds layer culling in `CA::OGL::prepare_layers_roi` (`Skalea_QcLayerCull`), and restored opaque contents background subtraction in `CA::OGL::render_contents_background` (`Skalea_QcBgSub`). |
| [v1.0.42](https://github.com/ConradZn/Skalea/releases/tag/v1.0.42) | Added full multi-refresh-rate support (e.g. 50 / 60 / 100 / 120 / 144 / 240 Hz) for fractional HiDPI modes (fixes [#3](https://github.com/ConradZn/Skalea/issues/3)): updated the `CoreDisplay` injector (`Page A` allocation raised to `+118` extra slots, `Page C` 2-pass injector clones all 9 fractional scales for every non-interlaced native-resolution refresh rate up to 12 rates) and updated `Skalea.app` with adaptive Light/Dark PrismUI V3, refresh-rate preservation/highest-Hz preference, and an inline Refresh Rate selector on multi-Hz displays. Superseded by `v1.0.43.1`. |
| [v1.0.43.1](https://github.com/ConradZn/Skalea/releases/tag/v1.0.43.1) | Hotfix for intermittent Finder `SIGBUS` (`KERN_MEMORY_ERROR` at `Finder +0x4af102`) during multi-page XNU code-signature cluster validation: updated `onCsValidateRange` to validate standalone Finder/Zen ranges per individual 4 KB CodeDirectory page so already-patched pages (`0x23d000`, `0x4b2000`, `0x6af000`, `0x12fe000`, `0x12ff000`) are accepted cleanly without failing neighboring pages in a 16 KB cluster. Includes all `v1.0.42` multi-refresh-rate kext and app changes. |
| [v1.0.44](https://github.com/ConradZn/Skalea/releases/tag/v1.0.44) | Made the Zen Browser / Gecko (`XUL`) traffic-light window-button fix completely version-, offset-, and install-path-independent: replaced hardcoded single-build `XUL` offsets (`0x12fe000`/`0x12ff000`) with structural pattern matching + dynamic `sel_frame(%rip)` relocation across any `*/Contents/MacOS/XUL` binary, so window controls stay aligned across Zen Browser (verified on `1.28b`) and Firefox updates without breaking. |
| [v1.0.45](https://github.com/ConradZn/Skalea/releases/tag/v1.0.45) | Fixed Finder crashing with `SIGBUS` (`KERN_MEMORY_ERROR` / `apfs_pagein` `error 94` `EBADMSG`) after waking from sleep or memory pressure: Finder is an APFS-compressed (`UF_COMPRESSED` / `decmpfs`) executable on the Sealed System Volume, so re-paging a neighboring page in a 16 KB verification block containing a Skalea patch failed APFS SSV SHA-256 verification. Added a zero-race `_apfs_vnop_verify` hook (`Skalea_ApfsVerify`) that restores only Skalea's exact verified bytes in a private scratch copy so Apple's full SSV hash check succeeds without touching live UBC memory. Also updated `Skalea.app` with automatic update notifications ("New Update Available") and 1-click download + OpenCore EFI `Skalea.kext` & app auto-installer. |
| [v1.0.46](https://github.com/ConradZn/Skalea/releases/tag/v1.0.46) | Fixed low FPS and CPU/GPU stutter when scrolling System Settings and other SwiftUI apps at fractional scales (`1.125×`–`1.875×`), restoring native smooth scrolling across both trackpad scrolling and scrollbar dragging: (1) `Page Z14` (`Skalea_AkBaseline`) eliminates the `NSSwitch` / `NSBaselineOffsetsCenteringText` scroll-dependent baseline re-layout storm (`100%` → `~15%` CPU); (2) `Page Z15` (`Skalea_QcMaskEdge`) keeps rounded windows and scroll views on `QuartzCore`'s in-place `MaskCorners` fast path instead of wrapping the entire window in an off-screen `MaskNode` + `capture_in_place_backdrop` + `MetalContext::flush` (`13×` fewer off-screen `ImagingNode::retain_surface` passes, `0` backdrop captures, `2×` faster `WindowServer`); (3) `Page Z16` (`Skalea_SuicRectSize`) & `Page Z17` (`Skalea_SuiRectSize`) switch `SwiftUICore` and `SwiftUI` `CGRect.roundCoordinatesToPixels` to Apple's native `1.0 pt` rounding path so `ScrollView` / `PlatformContainer` widths agree with AppKit's `1.0 pt` grid, eliminating horizontal drift, restoring top titlebar `NSScrollPocket` blur, and fixing Appearance weather-icon scroll glitches. |
| [v1.0.47](https://github.com/ConradZn/Skalea/releases/tag/v1.0.47) | Added server-side WindowServer Liquid Glass & backdrop blur GPU acceleration (`Page Z18`, `Skalea_QcBlurAccel`): tightens `QuartzCore::CA::OGL::Context::blur_surface` downsample thresholds (`3.5 / 12.25 → 2.0 / 4.0`) so heavy blurs use Apple's 4×/2× downsampled shader fast paths (4×–16× fewer fragment pixels) for smoother compositing on Intel iGPUs with zero animation timing changes, zero `RenderBox` stalls, and zero idle power overhead. |
| [v1.0.48](https://github.com/ConradZn/Skalea/releases/tag/v1.0.48) | Fixed cropped remote display in macOS Screen Sharing / VNC (`Skalea_ScreenShare`) when running fractional HiDPI scales (`1.125×`–`1.875×`): Apple's `ScreenSharing.framework` viewer only recognizes `UIResolution` `1.0` and `2.0`, falling back to `1.0×` against the logical canvas size and cropping ~44% of the screen. Patches `DisplayInfo2` serialization in `AppleVNCServer` and `ScreensharingAgent` (protected by `_apfs_vnop_verify` SSV verification) to report fractional displays as `1.0×` at full native pixel dimensions while preserving real `1.0×`/`2.0×` Retina displays and accurate remote pointer mapping. |
| [v1.0.49](https://github.com/ConradZn/Skalea/releases/tag/v1.0.49) | Complete native macOS 26 Tahoe Liquid Glass redesign of `Skalea.app`: native `NavigationSplitView` sidebar with System Settings-style sections (Display, Scaling, Refresh Rate, Color Profile, Performance, Diagnostics), Tahoe wallpaper display preview, live confirmation banner, and the new illuminated 3-tier Suite B app icon. Bundles verified `Skalea.kext v1.0.48`. |
| [v1.0.50](https://github.com/ConradZn/Skalea/releases/tag/v1.0.50) | **Native macOS System Settings → Displays 5-tile Retina picker — no app required (`Skalea_MpTiles` & `Skalea_MpHiDpi`) + Save overwrite dialog fix:** Adds `MonitorPanel.framework` patches (`Page Z19` + `Page Z20`) so dropping `Skalea.kext` alone into OpenCore natively unlocks Apple's full 5-tile Retina scaling picker (*Larger Text · — · Default · — · More Space*, `fourKGroup`) right inside System Settings on built-in laptops (13"–17", including `< 146 DPI` panels) and external monitors (1080p, 2K, 3K, ultrawide), with the `1.333×` fractional mode (`1440×810` on 1080p, `1920×1080` on 2K) centered as *Default* while leaving real 2× Retina/4K defaults untouched. Also fixes missing *"already exists. Do you want to replace it?"* overwrite confirmation sheets in `NSSavePanel` across Chromium/Electron apps (Chrome, VS Code, Discord, Electron) by scoping `Page Z1`/`Z2`/`Z8` frame-snapping per window class to exclude `ViewBridge` (`*.ViewBridge.rendezvous`) sheets and AppKit system panels. `Skalea.app` is now purely optional (for 1-click Diagnostics export, sRGB profile fix, or EFI updates). |
| [v1.0.51](https://github.com/ConradZn/Skalea/releases/tag/v1.0.51) | **Safari 1px tile seam fix (#5), Apple Music `1.125×` crash fix (#6), and QHD/165Hz Retina tiles fix (#7):** Snaps `WebCore::TileGrid::revalidateTiles` (`Page Z21`) tile dimensions to exact physical pixel multiples of `m_scale * deviceScaleFactor` on fractional scales (`1.20×`, `1.333×`, `1.429×`, `1.60×`) to eliminate 1px horizontal/vertical grid seams in Safari; aligns remaining AppKit fractional-grid paths (`NSTableView`, `NSTableCellView`, `_NSSimpleImageView`, `NSCoordinateSpace`, `NSCellImageRectWithSize`, and `NSButtonAppearanceBasedVisualProvider`, Pages `Z22`–`Z29`) to the 1.0 pt AutoLayout grid to fix Apple Music's 300-pass layout loop crash at `1.125×`; and fixes `MonitorPanel` (`Page Z19`) so displays whose trimmed mode list narrows to 3 unique modes or includes non-native 1× modes still unlock native Retina scaling tiles (thanks `@Ce1lo`). |
| [v1.0.52](https://github.com/ConradZn/Skalea/releases/tag/v1.0.52) | **Crisp SwiftUI / System Settings text (`Skalea_SuicCgDraw` & `Skalea_SuicRbDraw`):** Enables `contentsAlignsToPixels = YES` in `SwiftUICore::CGDrawingLayer.init(options:)` and `SwiftUICore::RBDrawingLayer.init(options:)` (`Pages Z30–Z31`, `25G450`), eliminating bilinear Metal blurring of SwiftUI text and sidebar icons in System Settings, Control Center, and Widgets on fractional scales. Tip: pair with `defaults -currentHost write -g AppleFontSmoothing -int 1` for the best text clarity on non-Retina displays. |
| [v1.0.53](https://github.com/ConradZn/Skalea/releases/tag/v1.0.53) | **Fixed intermittent Finder / Liquid Glass window clipping during animations (`Skalea_QcBgSub`):** Initializes `sy` (`%xmm1 = %xmm0`) before calling `CA::Shape::scale_and_dilate` in `CA::OGL::render_contents_background` (`Page Z12`, `25G429` & `25G450`), preventing position-dependent vertical over-subtraction of opaque window contents. Also ensures `Skalea_PatchedMask` IORegistry telemetry refreshes immediately when multiple patches share a 64 KB wired chunk. |
| [v1.0.54](https://github.com/ConradZn/Skalea/releases/tag/v1.0.54) | **Smooth display resolution transitions without black wallpaper strips (`Skalea_CdFadeSettle`):** Hooks `CoreDisplay::CGXDisplayFade` (`Page Z32`, build-independent dynamic RIP relocation) to asynchronously hold the fade-in from black by 300 ms without blocking WindowServer's RunLoop while `WallpaperImageExtension` & Dock finish resizing the wallpaper, paired with a crisp 250 ms cosine fade-in so switching from a smaller logical resolution to a larger one never exposes a black right/bottom strip. |
| [v1.0.55](https://github.com/ConradZn/Skalea/releases/tag/v1.0.55) | **Safari App Cryptex `WebCore` dynamic tile-snap hook (#5, `Skalea_SafariTiles`):** Superseded by `v1.0.56`. |
| [v1.0.56](https://github.com/ConradZn/Skalea/releases/tag/v1.0.56) | **Fixed Safari App Cryptex 1px tile grid lines & missing 1px collapsed table borders (#5, `Skalea_SafariTiles`, `Skalea_SafariBorders`, `Skalea_WebCoreBorders`):** Fixes `v1.0.55`'s 32-bit `%r14` truncation in `TileGrid::revalidateTiles`, properly repacking snapped `width` and `height` into `%r14` and `%ebx` on fractional scales (`1.125×`–`1.875×`), and fixes `RenderTableCell::paintCollapsedBorders` in both Safari's App Cryptex `WebCore` and `dyld_shared_cache` `WebCore` where `LayoutUnit` truncation of `floorToDevicePixel(1px, scale)` caused `1px` `border-collapse: collapse` table borders (e.g. XenForo thread dividers) to disappear on fractional scales — both with bit-exact `apfs_vnop_verify` SSV restoration. |

---

## License

Copyright © 2026 **ConradZn**.

- **`Skalea.kext` source code (`src/`, `Resources/`, `scripts/build.sh`, `tests/`):** Open-source under a permissive license — free to study, compile, modify, and redistribute with attribution. See [LICENSE](LICENSE) for details.
- **`Skalea.app` companion utility:** Distributed as freeware compiled binary in [Releases](https://github.com/ConradZn/Skalea/releases).

---

<p align="center">
  <a href="https://buymeacoffee.com/ieu8wenfjg"><img src="https://raw.githubusercontent.com/ConradZn/ConradZn/main/assets/bmc-readme-banner.png?v=16" width="820" alt="Support ConradZn on Buy Me a Coffee" /></a>
</p>
