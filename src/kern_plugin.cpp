//
//  kern_plugin.cpp
//  Skalea
//
//  Patches CoreDisplay::build_mode_list_if_needed inside dyld_shared_cache via
//  _cs_validate_page to inject native-framebuffer fractional HiDPI modes
//  (1.125x, 1.20x, 1.25x, 1.333x, 1.429x, 1.50x, 1.60x, 1.75x) directly on
//  the panel's native 1:1 resolution (e.g. 1920x1080) with zero 2x upscaling.
//  Includes built-in 64KB chunk wiring + clean shutdown release so no separate
//  SharedCacheWire.kext is required.
//

#include <Headers/kern_api.hpp>
#include <Headers/kern_user.hpp>
#include <Headers/kern_util.hpp>
#include <IOKit/IOLib.h>
#include <kern/clock.h>
#include <sys/kauth.h>
#include <sys/uio.h>

#include "kern_plugin.hpp"

extern "C" {
	kern_return_t ubc_upl_commit(void *upl);
}

SkaleaPlugin skaleaPlugin;

namespace {

#include "sequoia_patch.hpp"
#include "sequoia_gecko.hpp"
// The table of the running Sequoia build; nullptr until checkOsBuild() has found it.
static const SequoiaTable *sequoiaBuildTable = nullptr;
static constexpr size_t kSequoiaMaxGroups = 64;
static constexpr bool sequoiaTablesFit(size_t i) {
	return i == sizeof(kSequoiaTables) / sizeof(kSequoiaTables[0]) ||
	       (kSequoiaTables[i].entryCount <= SkaleaPlugin::MaxSequoiaPatches &&
	        kSequoiaTables[i].groupCount <= kSequoiaMaxGroups &&
	        kSequoiaTables[i].chunkCount <= SkaleaPlugin::MaxWiredChunks && sequoiaTablesFit(i + 1));
}
static_assert(sequoiaTablesFit(0), "enlarge MaxSequoiaPatches, MaxWiredChunks or kSequoiaMaxGroups");

// Verified on macOS 26.7.4 (Build 25G429) CoreDisplay.framework
static constexpr const char *kVerifiedBuild = "25G429";

static constexpr const char *kTahoe2675 = "25G450";

static bool hasKnownLayout(const char *build) {
	return strcmp(build, kVerifiedBuild) == 0 || strcmp(build, kTahoe2675) == 0;
}

// 25G450 moves referenced data by one page. Require the exact new
// RIP displacements on this build and preserve every other signature byte.
template <size_t N>
static bool matchesLayout(const uint8_t *site, const uint8_t (&original)[N],
                          const char *build, size_t first, size_t second = N) {
	if (site[0] != original[0])
		return false;
	if (strcmp(build, kTahoe2675) != 0)
		return memcmp(site, original, N) == 0;
	for (size_t i = 0; i < N; ++i) {
		const auto expected = original[i] - ((i == first || i == second) ? 0x10 : 0);
		if (site[i] != expected)
			return false;
	}
	return true;
}

// Zen 162.0.1 x86_64, Cocoa window-button minimum size only.
// Both variants use 60 app units per CSS pixel. Convert the union of
// the three button frames to device pixels once, rounding to nearest.
// Universal Gecko/Zen Browser (XUL) window-button scaling fix (version- & offset-independent).
// In nsNativeThemeCocoa::GetMinimumWidgetSize (eWindowButtonBox), Gecko checks
// appUnitsPerDevPixel < 31 (binary 1x vs 2x shift), leaving macOS traffic-light sizing at 1x
// under fractional HiDPI scales (1.125x..1.875x). We locate the RIP-independent structural
// signature inside XUL, relocate its `movq sel_frame(%rip), %rdx` displacement by -1 byte
// dynamically, and multiply button box dimensions by exact (60.0 / appUnitsPerDevPixel).
static constexpr uint8_t kZenPreA[] = {
	0xba, 0x02, 0x00, 0x00, 0x00, 0x4c, 0x89, 0xff, 0x4c, 0x89, 0xf6, 0xff, 0x15
};
static constexpr uint8_t kZenPreB[] = {
	0x48, 0x85, 0xc0, 0x0f, 0x84, 0x41, 0x01, 0x00, 0x00
};
static constexpr uint8_t kZenAnchorOrig[] = {
	0x0f, 0x28, 0x45, 0xc0, 0x0f, 0x29, 0x85, 0x00, 0xff, 0xff, 0xff,
	0x66, 0x0f, 0x28, 0x85, 0xd0, 0xfe, 0xff, 0xff,
	0x66, 0x0f, 0x29, 0x85, 0x10, 0xff, 0xff, 0xff,
	0x48, 0x8b, 0x15
};
static constexpr uint8_t kZenOrig73[] = {
	0x66, 0x0f, 0x28, 0x85, 0x00, 0xff, 0xff, 0xff,
	0x66, 0x0f, 0x28, 0x8d, 0x10, 0xff, 0xff, 0xff
};
static constexpr uint8_t kZenOrig109[] = {
	0xf2, 0x0f, 0x10, 0x4d, 0xb0, 0xf2, 0x0f, 0x10, 0x45, 0xb8,
	0xf2, 0x44, 0x0f, 0x2c, 0xf1, 0xf2, 0x44, 0x0f, 0x2c, 0xe0,
	0xe9, 0x85, 0xfd, 0xff, 0xff
};
static constexpr uint8_t kZenOrig321[] = {
	0x66, 0x0f, 0x28, 0x8d, 0xd0, 0xfe, 0xff, 0xff,
	0x66, 0x0f, 0x28, 0xc1, 0x66, 0x0f, 0x15, 0xc1,
	0xe9, 0x21, 0xff, 0xff, 0xff
};
static constexpr uint8_t kZenCode0Head[31] = {
	0xeb, 0x1a, 0x48, 0x8b, 0x43, 0x30, 0xf2, 0x0f, 0x2a, 0x48, 0x14, 0x6a,
	0x3c, 0x58, 0xf2, 0x0f, 0x2a, 0xd0, 0xf2, 0x0f, 0x5e, 0xd1, 0x66, 0x0f,
	0x14, 0xd2, 0xeb, 0x58, 0x48, 0x8b, 0x15
};
static constexpr uint8_t kZenCode0Tail[9] = {
	0x48, 0x8d, 0xbd, 0xe0, 0xfe, 0xff, 0xff, 0x48, 0x96
};
static constexpr uint8_t zenCode1[] = {
	0x66, 0x0f, 0x28, 0x85, 0xc0, 0xff, 0xff, 0xff, 0x66, 0x0f, 0x28, 0x8d,
	0xd0, 0xfe, 0xff, 0xff,
};
static constexpr uint8_t zenCode2[] = {
	0x66, 0x0f, 0x10, 0x45, 0xb0, 0xeb, 0x8e, 0x66, 0x0f, 0x59, 0xc2, 0xf2,
	0x0f, 0xe6, 0xc0, 0x66, 0x49, 0x0f, 0x7e, 0xc6, 0xe9, 0x9d, 0xfd, 0xff,
	0xff,
};
static constexpr uint8_t zenCode3[] = {
	0x66, 0x0f, 0x28, 0x85, 0xd0, 0xfe, 0xff, 0xff, 0xe9, 0xb4, 0xfe, 0xff,
	0xff, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
};

static constexpr uint8_t kFinderUpdateOrig[] = {
	0x48, 0x8b, 0x35, 0xbc, 0xaa, 0x4d, 0x00, 0x48, 0x89, 0xdf, 0x4c, 0x89,
	0xf2, 0x4c, 0x89, 0xf9, 0xff, 0x15, 0x5d, 0x94, 0x38, 0x00, 0x80, 0x7d,
	0xc8, 0x01, 0x75, 0x09, 0x48, 0x8d, 0x7d, 0xa0, 0xe8, 0xda, 0x11, 0x9e,
	0xff, 0x48, 0x8b, 0x35, 0x7f, 0xa7, 0x4c, 0x00, 0x4c, 0x89, 0xff, 0xff,
	0x15, 0x3e, 0x94, 0x38, 0x00, 0x48, 0x89, 0xc7, 0xe8, 0x62, 0x09, 0x15,
	0x00, 0x49, 0x89, 0xc4, 0x48, 0x89, 0xc7, 0xe8, 0x32, 0x37, 0xe0, 0xff,
	0x48, 0x8b, 0x1d, 0x6c, 0x94, 0x38, 0x00, 0x4c, 0x89, 0xe7, 0xff, 0xd3,
	0x4c, 0x89, 0xff, 0xff, 0xd3, 0x4c, 0x89, 0xf7, 0xff, 0xd3, 0x48, 0x8d,
	0xbd, 0x70, 0xff, 0xff, 0xff, 0xe8, 0x95, 0x11, 0x9e, 0xff,
};
static constexpr uint8_t kFinderDragOrig[] = {
	0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x53, 0x48,
	0x83, 0xec, 0x30, 0x48, 0x89, 0xfb, 0xff, 0x15, 0x31, 0x5d, 0x58, 0x00,
	0x4c, 0x8b, 0x35, 0x02, 0x2e, 0x58, 0x00, 0x48, 0x8b, 0x35, 0xab, 0xf8,
	0x6c, 0x00, 0x4c, 0x89, 0xf7, 0xff, 0x15, 0xca, 0x5c, 0x58, 0x00, 0xf2,
	0x0f, 0x11, 0x45, 0xc8, 0xf2, 0x0f, 0x11, 0x4d, 0xd0, 0x48, 0x8b, 0x3d,
	0xe1, 0x2d, 0x58, 0x00, 0x48, 0x8b, 0x35, 0xe2, 0x80, 0x6c, 0x00, 0xff,
	0x15, 0xac, 0x5c, 0x58, 0x00, 0x49, 0x89, 0xc4, 0x48, 0x8b, 0x3d, 0x4a,
	0x36, 0x58, 0x00, 0x48, 0x8b, 0x35, 0xbb, 0xdf, 0x6c, 0x00, 0xff, 0x15,
	0x95, 0x5c, 0x58, 0x00, 0x48, 0x89, 0xc7, 0xe8, 0xb9, 0xd1, 0x34, 0x00,
	0x49, 0x89, 0xc7, 0x48, 0x8b, 0x35, 0x73, 0x1e, 0x6d, 0x00, 0x48, 0x89,
	0xc7, 0xff, 0x15, 0x7a, 0x5c, 0x58, 0x00, 0xf2, 0x0f, 0x11, 0x45, 0xd8,
	0x48, 0x8b, 0x35, 0xf6, 0x7b, 0x6c, 0x00, 0x48, 0x89, 0xdf, 0xff, 0x15,
	0x65, 0x5c, 0x58, 0x00, 0x48, 0x8b, 0x35, 0x3e, 0xca, 0x6c, 0x00, 0x48,
	0xc7, 0x44, 0x24, 0x08, 0x01, 0x00, 0x00, 0x00, 0x48, 0xc7, 0x04, 0x24,
	0x00, 0x00, 0x00, 0x00, 0xf3, 0x0f, 0x10, 0x1d, 0x61, 0x7c, 0x35, 0x00,
	0xba, 0x06, 0x00, 0x00, 0x00, 0x4c, 0x89, 0xf7, 0xf2, 0x0f, 0x10, 0x45,
	0xc8, 0xf2, 0x0f, 0x10, 0x4d, 0xd0, 0x4c, 0x89, 0xe1, 0xf2, 0x0f, 0x10,
	0x55, 0xd8, 0x49, 0x89, 0xc0, 0x45, 0x31, 0xc9, 0xff, 0x15, 0x1f, 0x5c,
	0x58, 0x00, 0x48, 0x89, 0xc7, 0xe8, 0x43, 0xd1, 0x34, 0x00, 0x49, 0x89,
	0xc6, 0x4c, 0x89, 0xff, 0xff, 0x15, 0x53, 0x5c, 0x58, 0x00, 0x48, 0x8b,
	0x05, 0x7c, 0x27, 0x58, 0x00, 0x48, 0x8b, 0x38, 0x48, 0x8b, 0x35, 0x8a,
	0x84, 0x6c, 0x00, 0x4c, 0x89, 0xf2, 0xb9, 0x01, 0x00, 0x00, 0x00, 0xff,
	0x15, 0xec, 0x5b, 0x58, 0x00,
};
static_assert(0xe27 + sizeof(kFinderDragOrig) == 0xf34, "Finder drag signature extent");
static constexpr uint8_t kFinderNop5[5] = { 0x90, 0x90, 0x90, 0x90, 0x90 };
static constexpr uint8_t kFinderNoWindow[3] = { 0x45, 0x31, 0xc0 }; // xor r8d, r8d

// Finder 1828.6.1 x86_64 (+0x239237..+0x239266, universal file offset 0x4000 + 0x239000):
// After confirming every scale in neededScales already has a non-placeholder thumbnail in
// Finder's cache (keyed by uint8_t intScale = max(1, (int)scale)), Finder subtracts
// cachedScales ({1.0}) from neededScales ({1.333...}). Because double 1.0 != 1.333...,
// neededScales stays non-empty and re-queues thumbnail extraction in an infinite CPU loop.
// Change jne 0x10023916f (0f 85 12 ff ff ff) at +0x257 -> jmp 0x10023916f; nop.
static constexpr uint8_t kFinderThumbOrig[48] = {
	0x48, 0x83, 0x7d, 0xb8, 0x00, 0x41, 0x0f, 0x94,
	0xc6, 0x48, 0x8d, 0x7d, 0x80, 0x48, 0x8b, 0x77,
	0x08, 0xe8, 0xeb, 0xba, 0xdc, 0xff, 0x44, 0x0a,
	0x75, 0xd7, 0xb3, 0x01, 0x41, 0xf6, 0xc6, 0x01,
	0x0f, 0x85, 0x12, 0xff, 0xff, 0xff, 0x45, 0x89,
	0xfc, 0x31, 0xc0, 0x4c, 0x8b, 0x75, 0xc8, 0x4c,
};
static_assert(0x237 + sizeof(kFinderThumbOrig) == 0x267, "Finder thumb loop signature extent");
static constexpr uint8_t kFinderThumbJmp[6] = { 0xe9, 0x13, 0xff, 0xff, 0xff, 0x90 };

// Apple Screen Sharing (AppleVNCServer & ScreensharingAgent, universal x86_64 slice +0x4000):
// Apple's ScreenSharing.framework viewer (-[SSFrameBuffer localScalingForScreen:]) only
// recognizes UIResolution == 1.0 or 2.0. When DisplayInfo2 sends a fractional Skalea scale
// (1.125x..1.875x) with logical virtual bounds (e.g. 1440x810) and native actual bounds
// (1920x1080), the remote viewer falls back to localScaling=1.0 against the logical canvas
// and crops off the right/bottom ~44% of the screen.
// Fix: in DisplayInfo2 serialization ONLY, when 1.0f < hidpi_ScaleFactor < 2.0f, report
// UIResolution = 1.0 and virtual bounds = actual native pixel bounds (1920x1080). Real 1.0x
// and 2.0x Retina displays stay untouched, and AppleVNCServer's internal hidpi.c table keeps
// the real fractional factor so remote mouse clicks still map accurately to logical points.
static constexpr char kAppleVncPath[] =
	"/System/Library/CoreServices/RemoteManagement/AppleVNCServer.bundle/Contents/MacOS/AppleVNCServer";
static constexpr char kScreensharingAgentPath[] =
	"/System/Library/CoreServices/RemoteManagement/ScreensharingAgent.bundle/Contents/MacOS/ScreensharingAgent";

// Safari App Cryptex WebCore (StagedFrameworks/Safari/WebCore.framework/Versions/A/WebCore):
//   On macOS 26 Tahoe, Safari updates ship via the App Cryptex as a standalone UF_COMPRESSED
//   universal binary outside dyld_shared_cache, so Page Z21 (dyld_shared_cache WebCore) never
//   runs inside Safari.app. Match TileGrid::revalidateTiles dynamically (call site + two dead
//   CheckedPtr int3/ud2 trap caves on the same 4 KB page) and snap tile width/height down by
//   0..7 pt so round(dim * scale) is within 1/256 px of an exact physical integer on all 9
//   fractional scales (1.125x..1.875x), eliminating 1px vertical/horizontal tile seams in Safari.
static constexpr uint8_t kSafariWcOrigCall12[12] = {
	0x49, 0x89, 0xc6, 0x48, 0x89, 0xc3, 0x48, 0xc1, 0xeb, 0x20, 0xb0, 0x01,
};
static constexpr uint8_t kSafariWcPost1[8] = {
	0x45, 0x39, 0xb4, 0x24, 0xb0, 0x00, 0x00, 0x00,
};
static constexpr uint8_t kSafariWcPost2[8] = {
	0x41, 0x39, 0x9c, 0x24, 0xb4, 0x00, 0x00, 0x00,
};
static constexpr uint8_t kSafariWcCallPatchPrefix[8] = {
	0x49, 0x89, 0xc6, 0x48, 0xc1, 0xe8, 0x20, 0xe8,
};
static constexpr size_t kSafariWcCave1JmpOff = 36;
static constexpr uint8_t kSafariWcCave1[44] = {
	0x89, 0xc3, 0xf3, 0x41, 0x0f, 0x10, 0x84, 0x24, 0xb8, 0x00, 0x00, 0x00,
	0x49, 0x8b, 0x4c, 0x24, 0x18, 0xf3, 0x0f, 0x59, 0x41, 0x34, 0x66, 0x0f,
	0x3a, 0x0a, 0xc8, 0x09, 0x0f, 0x2e, 0xc1, 0x74, 0x08, 0x44, 0x89, 0xf2,
	0xe9, 0x00, 0x00, 0x00, 0x00, 0xb0, 0x01, 0xc3,
};
static constexpr uint8_t kSafariWcCave2[65] = {
	0x6a, 0x02, 0x5e, 0x83, 0xfa, 0x7f, 0x7e, 0x26, 0x6a, 0x08, 0x59, 0xf3,
	0x0f, 0x2a, 0xca, 0xf3, 0x0f, 0x59, 0xc8, 0x66, 0x0f, 0x3a, 0x0a, 0xd1,
	0x08, 0xf3, 0x0f, 0x5c, 0xca, 0x66, 0x0f, 0x7e, 0xc8, 0x01, 0xc0, 0x3d,
	0x00, 0x00, 0x00, 0x77, 0x72, 0x04, 0xff, 0xca, 0xe2, 0xdd, 0x87, 0xda,
	0xff, 0xce, 0x75, 0xcf, 0x49, 0x89, 0xde, 0x49, 0xc1, 0xe6, 0x20, 0x49,
	0x09, 0xd6, 0xb0, 0x01, 0xc3,
};

// Safari App Cryptex WebCore — TileGrid::ensureTilesForRect (edge-tile right/bottom clamp):
//   While SafariTiles snaps m_tileSize (512 -> 510/511 pt) for interior tiles, ensureTilesForRect
//   still clamps the rightmost/bottommost tile to bounds.maxX()/maxY(), producing arbitrary
//   fractional-pixel edge tile widths (e.g. 390 pt * 1.429x = 557.14 px or 63 pt * 1.50x = 94.5 px).
//   Opaque main-frame BGRX IOSurfaces leave the trailing fractional pixel column unpainted black,
//   rendering a 1px dark vertical line right next to the scrollbar in Safari (GitHub Issue #5).
//   Snap edge tileW & tileH UP by 0..7 pt (always <= snapped m_tileSize) so round(dim * effScale)
//   is within <1/256 px of an exact physical integer; exact no-op at integer scales (1x/2x).
static constexpr uint8_t kSafariWcEdgePre12[12] = {
	0x89, 0xd7, 0x49, 0x89, 0xf0, 0x49, 0xc1, 0xe0, 0x20, 0x49, 0x09, 0xf8,
};
static constexpr uint8_t kSafariWcEdgeOrig11[11] = {
	0x29, 0xd0, 0x29, 0xf1, 0x48, 0xc1, 0xe1, 0x20, 0x48, 0x09, 0xc1,
};
static constexpr uint8_t kSafariWcEdgePost8[8] = {
	0x4c, 0x89, 0x45, 0xa8, 0x48, 0x89, 0x4d, 0xb0,
};
static constexpr uint8_t kSafariWcEdgeCallPrefix[7] = {
	0x29, 0xd0, 0x29, 0xf1, 0x89, 0xcb, 0xe8,
};
static constexpr uint8_t kSafariWcEdgeCave[90] = {
	0xf3, 0x41, 0x0f, 0x10, 0x87, 0xb8, 0x00, 0x00, 0x00, 0x49, 0x8b, 0x57,
	0x18, 0xf3, 0x0f, 0x59, 0x42, 0x34, 0x92, 0x66, 0x0f, 0x3a, 0x0a, 0xc8,
	0x09, 0x0f, 0x2e, 0xc1, 0x74, 0x32, 0x6a, 0x02, 0x5e, 0x6a, 0x08, 0x59,
	0xf3, 0x0f, 0x2a, 0xca, 0xf3, 0x0f, 0x59, 0xc8, 0x66, 0x0f, 0x3a, 0x0a,
	0xd1, 0x08, 0xf3, 0x0f, 0x5c, 0xca, 0x66, 0x0f, 0x7e, 0xc8, 0x01, 0xc0,
	0x3d, 0x00, 0x00, 0x00, 0x77, 0x72, 0x07, 0xff, 0xc2, 0xe2, 0xdd, 0x83,
	0xea, 0x08, 0x87, 0xda, 0xff, 0xce, 0x75, 0xd1, 0x89, 0xd9, 0x48, 0xc1,
	0xe1, 0x20, 0x48, 0x09, 0xd1, 0xc3,
};

// Safari App Cryptex WebCore — RenderTableCell::paintCollapsedBorders:
//   CollapsedBorderValue stores border width in 1/64 px LayoutUnit by truncating
//   floorToDevicePixel(1px, scale) (e.g. 1/1.42857 = 0.70 -> 44/64 = 0.6875 px -> 0.982 dev px).
//   paintCollapsedBorders then evaluates floorToDevicePixel(topWidth, scale) == 0, hiding 1px
//   border-collapse:collapse table borders (e.g. XenForo thread dividers) on fractional scales,
//   and BorderPainter::snapSizeToDevicePixel also drops ~12.5-50% of rows when width < 1 dev px.
//   In-place replacement of all 4 floorToDevicePixel checks (zero RIP-rel changes, zero caves):
//   if devPx != ceilf(devPx), bump the local width slot by +1 LayoutUnit (1/64 px = ceil(64/s))
//   and test ceilf(devPx) != 0. Exact no-op at 1.0x/2.0x and 0px; 0% drops across all 9 scales.
static constexpr uint8_t kSafariWcBdrPreTop[8]   = { 0xf3, 0x0f, 0x59, 0xd6, 0xf3, 0x0f, 0x59, 0x15 };
static constexpr uint8_t kSafariWcBdrPreBot[8]   = { 0xf3, 0x0f, 0x59, 0xde, 0xf3, 0x0f, 0x59, 0x1d };
static constexpr uint8_t kSafariWcBdrPreLeft[8]  = { 0xf3, 0x0f, 0x59, 0xc6, 0xf3, 0x0f, 0x59, 0x05 };
static constexpr uint8_t kSafariWcBdrPreRight[8] = { 0xf3, 0x0f, 0x59, 0xce, 0xf3, 0x0f, 0x59, 0x0d };
static constexpr uint8_t kSafariWcBdrLoadTop[6]   = { 0x8b, 0x45, 0x94, 0x44, 0x01, 0xd0 };
static constexpr uint8_t kSafariWcBdrLoadBot[7]   = { 0x44, 0x8b, 0x85, 0x6c, 0xff, 0xff, 0xff };
static constexpr uint8_t kSafariWcBdrLoadLeft[3]  = { 0x8b, 0x75, 0xc4 };
static constexpr uint8_t kSafariWcBdrLoadRight[7] = { 0x44, 0x2b, 0xb5, 0x68, 0xff, 0xff, 0xff };

static constexpr uint8_t kSafariWcBdrTopOrig[26] = {
	0x66, 0x0f, 0x3a, 0x0a, 0xd2, 0x09, 0xf3, 0x0f, 0x5e, 0xd6, 0x66, 0x0f, 0x57, 0xe4,
	0xf3, 0x0f, 0xc2, 0xe2, 0x04, 0x66, 0x0f, 0x7e, 0xe6, 0x83, 0xe6, 0x01,
};
static constexpr uint8_t kSafariWcBdrTopPatch[26] = {
	0x66, 0x0f, 0x3a, 0x0a, 0xe2, 0x0a, 0x0f, 0x2e, 0xd4, 0x74, 0x03, 0xff, 0x45, 0x94,
	0xf3, 0x0f, 0x2c, 0xf4, 0x85, 0xf6, 0x40, 0x0f, 0x95, 0xc6, 0x90, 0x90,
};
static constexpr uint8_t kSafariWcBdrBotOrig[28] = {
	0x0f, 0x57, 0xd2, 0x66, 0x0f, 0x3a, 0x0a, 0xd3, 0x09, 0xf3, 0x0f, 0x5e, 0xd6, 0x0f,
	0x57, 0xdb, 0xf3, 0x0f, 0xc2, 0xda, 0x04, 0x66, 0x0f, 0x7e, 0xd9, 0x83, 0xe1, 0x01,
};
static constexpr uint8_t kSafariWcBdrBotPatch[28] = {
	0x66, 0x0f, 0x3a, 0x0a, 0xd3, 0x0a, 0x0f, 0x2e, 0xda, 0x74, 0x06, 0xff, 0x85, 0x6c,
	0xff, 0xff, 0xff, 0xf3, 0x0f, 0x2c, 0xca, 0x85, 0xc9, 0x0f, 0x95, 0xc1, 0x90, 0x90,
};
static constexpr uint8_t kSafariWcBdrLeftOrig[27] = {
	0x66, 0x0f, 0x3a, 0x0a, 0xc0, 0x09, 0xf3, 0x0f, 0x5e, 0xc6, 0x0f, 0x57, 0xd2, 0xf3,
	0x0f, 0xc2, 0xd0, 0x04, 0x66, 0x41, 0x0f, 0x7e, 0xd7, 0x41, 0x83, 0xe7, 0x01,
};
static constexpr uint8_t kSafariWcBdrLeftPatch[27] = {
	0x66, 0x0f, 0x3a, 0x0a, 0xd0, 0x0a, 0x0f, 0x2e, 0xc2, 0x74, 0x03, 0xff, 0x45, 0xc4,
	0xf3, 0x44, 0x0f, 0x2c, 0xfa, 0x45, 0x85, 0xff, 0x41, 0x0f, 0x95, 0xc7, 0x90,
};
static constexpr uint8_t kSafariWcBdrRightOrig[28] = {
	0x0f, 0x57, 0xc0, 0x66, 0x0f, 0x3a, 0x0a, 0xc1, 0x09, 0xf3, 0x0f, 0x5e, 0xc6, 0x0f,
	0x57, 0xc9, 0xf3, 0x0f, 0xc2, 0xc8, 0x04, 0x66, 0x0f, 0x7e, 0xc8, 0x83, 0xe0, 0x01,
};
static constexpr uint8_t kSafariWcBdrRightPatch[28] = {
	0x66, 0x0f, 0x3a, 0x0a, 0xc1, 0x0a, 0x0f, 0x2e, 0xc8, 0x74, 0x06, 0xff, 0x85, 0x68,
	0xff, 0xff, 0xff, 0xf3, 0x0f, 0x2c, 0xc0, 0x85, 0xc0, 0x0f, 0x95, 0xc0, 0x90, 0x90,
};

// AppleVNCServer Page 0x24000 (+0x0e6, 47B): EncodeDisplayInfo_DispayInfo2Encoding (single display)
static constexpr uint8_t kVncSite1Orig[47] = {
	0x0f, 0x2e, 0x05, 0x63, 0xde, 0x09, 0x00, 0x0f, 0x85, 0xfe, 0x00, 0x00,
	0x00, 0x0f, 0x8a, 0xf8, 0x00, 0x00, 0x00, 0x44, 0x89, 0xef, 0xe8, 0x3d,
	0xe6, 0x06, 0x00, 0x85, 0xc0, 0x0f, 0x84, 0xe8, 0x00, 0x00, 0x00, 0xe8,
	0x2a, 0x62, 0x06, 0x00, 0x84, 0xc0, 0x74, 0x41, 0x48, 0x8b, 0x3d
};
static constexpr uint8_t kVncSite1Patch[47] = {
	0x66, 0x0f, 0x7e, 0xc0, 0x2d, 0x01, 0x00, 0x80, 0x3f, 0x3d, 0xfe, 0xff,
	0x7f, 0x00, 0x0f, 0x86, 0x92, 0x00, 0x00, 0x00, 0x83, 0xf8, 0xff, 0x0f,
	0x85, 0xee, 0x00, 0x00, 0x00, 0x44, 0x89, 0xef, 0xe8, 0x33, 0xe6, 0x06,
	0x00, 0x85, 0xc0, 0x0f, 0x84, 0xde, 0x00, 0x00, 0x00, 0xeb, 0x77
};

// AppleVNCServer Page 0x25000 (+0x39a, 48B): EncodeDisplayInfo_DispayInfo2Encoding (multi display)
static constexpr uint8_t kVncSite2Orig[48] = {
	0x0f, 0x2e, 0x05, 0xaf, 0xcb, 0x09, 0x00, 0x0f, 0x85, 0x9f, 0x00, 0x00,
	0x00, 0x0f, 0x8a, 0x99, 0x00, 0x00, 0x00, 0x42, 0x8b, 0xbc, 0xa5, 0x60,
	0xff, 0xff, 0xff, 0xe8, 0x84, 0xd3, 0x06, 0x00, 0x85, 0xc0, 0x0f, 0x84,
	0x84, 0x00, 0x00, 0x00, 0xe8, 0x71, 0x4f, 0x06, 0x00, 0x84, 0xc0, 0x74
};
static constexpr uint8_t kVncSite2Patch[48] = {
	0x66, 0x0f, 0x7e, 0xc0, 0x2d, 0x01, 0x00, 0x80, 0x3f, 0x3d, 0xfe, 0xff,
	0x7f, 0x00, 0x0f, 0x86, 0x86, 0x00, 0x00, 0x00, 0x83, 0xf8, 0xff, 0x0f,
	0x85, 0x8f, 0x00, 0x00, 0x00, 0x42, 0x8b, 0xbc, 0xa5, 0x60, 0xff, 0xff,
	0xff, 0xe8, 0x7a, 0xd3, 0x06, 0x00, 0x85, 0xc0, 0x74, 0x7e, 0xeb, 0x6a
};

// AppleVNCServer Page 0x55000 (+0x762, 59B): AddNextDisplay_DisplayInf2Encoding
static constexpr uint8_t kVncSite3Orig[59] = {
	0x45, 0x85, 0xe4, 0x0f, 0x84, 0xae, 0x00, 0x00, 0x00, 0x44, 0x89, 0xff,
	0xe8, 0xb9, 0x6d, 0x02, 0x00, 0x0f, 0x2e, 0x05, 0xd6, 0xc7, 0x06, 0x00,
	0x0f, 0x85, 0x99, 0x00, 0x00, 0x00, 0x0f, 0x8a, 0x93, 0x00, 0x00, 0x00,
	0xe8, 0xad, 0x4b, 0x03, 0x00, 0x84, 0xc0, 0x74, 0x3e, 0x48, 0x8b, 0x3d,
	0xca, 0x63, 0x07, 0x00, 0x31, 0xf6, 0xe8, 0x8f, 0xd8, 0x03, 0x00
};
static constexpr uint8_t kVncSite3Patch[59] = {
	0x44, 0x89, 0xff, 0xe8, 0xc2, 0x6d, 0x02, 0x00, 0x66, 0x0f, 0x7e, 0xc0,
	0x2d, 0x01, 0x00, 0x80, 0x3f, 0x3d, 0xfe, 0xff, 0x7f, 0x00, 0x77, 0x0f,
	0x48, 0xb8, 0x3f, 0xf0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x48, 0x89,
	0x03, 0xeb, 0x7d, 0x45, 0x85, 0xe4, 0x0f, 0x84, 0x87, 0x00, 0x00, 0x00,
	0x83, 0xf8, 0xff, 0x0f, 0x85, 0x7e, 0x00, 0x00, 0x00, 0xeb, 0x69
};

// ScreensharingAgent Page 0x2a000 (+0xb62 51B & +0xe0f 52B): EncodeDisplayInfo2ForDaemon
static constexpr uint8_t kSsaSite1Orig[51] = {
	0x0f, 0x2e, 0x05, 0x5f, 0xb7, 0x02, 0x00, 0x0f, 0x85, 0x51, 0x04, 0x00,
	0x00, 0x0f, 0x8a, 0x4b, 0x04, 0x00, 0x00, 0x8b, 0xbc, 0x9d, 0x60, 0xff,
	0xff, 0xff, 0xe8, 0x73, 0xae, 0x02, 0x00, 0x85, 0xc0, 0x0f, 0x84, 0x37,
	0x04, 0x00, 0x00, 0xe8, 0xac, 0x42, 0x02, 0x00, 0x84, 0xc0, 0x74, 0x41,
	0x48, 0x8b, 0x3d
};
static constexpr uint8_t kSsaSite1Patch[51] = {
	0x66, 0x0f, 0x7e, 0xc0, 0x2d, 0x01, 0x00, 0x80, 0x3f, 0x3d, 0xfe, 0xff,
	0x7f, 0x00, 0x0f, 0x86, 0x96, 0x00, 0x00, 0x00, 0x83, 0xf8, 0xff, 0x0f,
	0x85, 0x41, 0x04, 0x00, 0x00, 0x8b, 0xbc, 0x9d, 0x60, 0xff, 0xff, 0xff,
	0xe8, 0x69, 0xae, 0x02, 0x00, 0x85, 0xc0, 0x0f, 0x84, 0x2d, 0x04, 0x00,
	0x00, 0xeb, 0x77
};
static constexpr uint8_t kSsaSite2Orig[52] = {
	0x0f, 0x2e, 0x05, 0xb2, 0xb4, 0x02, 0x00, 0x0f, 0x85, 0xb3, 0x00, 0x00,
	0x00, 0x0f, 0x8a, 0xad, 0x00, 0x00, 0x00, 0x42, 0x8b, 0xbc, 0xb5, 0x60,
	0xff, 0xff, 0xff, 0xe8, 0xc5, 0xab, 0x02, 0x00, 0x85, 0xc0, 0x0f, 0x84,
	0x98, 0x00, 0x00, 0x00, 0xe8, 0xfe, 0x3f, 0x02, 0x00, 0x84, 0xc0, 0x74,
	0x44, 0x48, 0x8b, 0x3d
};
static constexpr uint8_t kSsaSite2Patch[52] = {
	0x66, 0x0f, 0x7e, 0xc0, 0x2d, 0x01, 0x00, 0x80, 0x3f, 0x3d, 0xfe, 0xff,
	0x7f, 0x00, 0x0f, 0x86, 0x96, 0x00, 0x00, 0x00, 0x83, 0xf8, 0xff, 0x0f,
	0x85, 0xa3, 0x00, 0x00, 0x00, 0x42, 0x8b, 0xbc, 0xb5, 0x60, 0xff, 0xff,
	0xff, 0xe8, 0xbb, 0xab, 0x02, 0x00, 0x85, 0xc0, 0x0f, 0x84, 0x8e, 0x00,
	0x00, 0x00, 0xeb, 0x76
};

// ScreensharingAgent Page 0x2b000 (+0xf32, 59B): AddNextDisplay_DisplayInf2Encoding
static constexpr uint8_t kSsaSite3Orig[59] = {
	0x45, 0x85, 0xff, 0x0f, 0x84, 0xa8, 0x00, 0x00, 0x00, 0x44, 0x89, 0xe7,
	0xe8, 0x14, 0xd9, 0x01, 0x00, 0x0f, 0x2e, 0x05, 0x7e, 0xa3, 0x02, 0x00,
	0x0f, 0x85, 0x93, 0x00, 0x00, 0x00, 0x0f, 0x8a, 0x8d, 0x00, 0x00, 0x00,
	0xe8, 0xdf, 0x2e, 0x02, 0x00, 0x84, 0xc0, 0x74, 0x3e, 0x48, 0x8b, 0x3d,
	0xc2, 0xf9, 0x04, 0x00, 0x31, 0xf6, 0xe8, 0x71, 0xa1, 0x02, 0x00
};
static constexpr uint8_t kSsaSite3Patch[59] = {
	0x44, 0x89, 0xe7, 0xe8, 0x1d, 0xd9, 0x01, 0x00, 0x66, 0x0f, 0x7e, 0xc0,
	0x2d, 0x01, 0x00, 0x80, 0x3f, 0x3d, 0xfe, 0xff, 0x7f, 0x00, 0x77, 0x0f,
	0x48, 0xb8, 0x3f, 0xf0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x48, 0x89,
	0x03, 0xeb, 0x77, 0x45, 0x85, 0xff, 0x0f, 0x84, 0x81, 0x00, 0x00, 0x00,
	0x83, 0xf8, 0xff, 0x0f, 0x85, 0x78, 0x00, 0x00, 0x00, 0xeb, 0x63
};

static bool isPatchedVncBytes(const uint8_t *page, uint64_t offset, const char *build) {
	if (!hasKnownLayout(build))
		return false;
	if (offset == 0x24000ULL)
		return memcmp(page + 0x0e6, kVncSite1Patch, sizeof(kVncSite1Patch)) == 0;
	if (offset == 0x25000ULL)
		return memcmp(page + 0x39a, kVncSite2Patch, sizeof(kVncSite2Patch)) == 0;
	if (offset == 0x55000ULL)
		return memcmp(page + 0x762, kVncSite3Patch, sizeof(kVncSite3Patch)) == 0;
	return false;
}

static bool isPatchedVnc(const uint8_t *page, uint64_t offset, const char *build, vnode_t vp) {
	if (!isPatchedVncBytes(page, offset, build))
		return false;
	char path[256];
	int len = sizeof(path);
	return vn_getpath(vp, path, &len) == 0 && strcmp(path, kAppleVncPath) == 0;
}

static bool isPatchedSsaBytes(const uint8_t *page, uint64_t offset, const char *build) {
	if (!hasKnownLayout(build))
		return false;
	if (offset == 0x2a000ULL)
		return memcmp(page + 0xb62, kSsaSite1Patch, sizeof(kSsaSite1Patch)) == 0 &&
		       memcmp(page + 0xe0f, kSsaSite2Patch, sizeof(kSsaSite2Patch)) == 0;
	if (offset == 0x2b000ULL)
		return memcmp(page + 0xf32, kSsaSite3Patch, sizeof(kSsaSite3Patch)) == 0;
	return false;
}

static bool isPatchedSsa(const uint8_t *page, uint64_t offset, const char *build, vnode_t vp) {
	if (!isPatchedSsaBytes(page, offset, build))
		return false;
	char path[256];
	int len = sizeof(path);
	return vn_getpath(vp, path, &len) == 0 && strcmp(path, kScreensharingAgentPath) == 0;
}

static bool fixAppleVnc(uint8_t *page, uint64_t offset, const char *build, vnode_t vp) {
	if (!hasKnownLayout(build))
		return false;
	if (offset != 0x24000ULL && offset != 0x25000ULL && offset != 0x55000ULL)
		return false;
	char path[256];
	int len = sizeof(path);
	if (offset == 0x24000ULL) {
		if (memcmp(page + 0x0e6, kVncSite1Orig, sizeof(kVncSite1Orig)) != 0 ||
		    vn_getpath(vp, path, &len) != 0 || strcmp(path, kAppleVncPath) != 0)
			return false;
		memcpy(page + 0x0e6, kVncSite1Patch, sizeof(kVncSite1Patch));
		return true;
	}
	if (offset == 0x25000ULL) {
		if (memcmp(page + 0x39a, kVncSite2Orig, sizeof(kVncSite2Orig)) != 0 ||
		    vn_getpath(vp, path, &len) != 0 || strcmp(path, kAppleVncPath) != 0)
			return false;
		memcpy(page + 0x39a, kVncSite2Patch, sizeof(kVncSite2Patch));
		return true;
	}
	if (memcmp(page + 0x762, kVncSite3Orig, sizeof(kVncSite3Orig)) != 0 ||
	    vn_getpath(vp, path, &len) != 0 || strcmp(path, kAppleVncPath) != 0)
		return false;
	memcpy(page + 0x762, kVncSite3Patch, sizeof(kVncSite3Patch));
	return true;
}

static bool fixScreensharingAgent(uint8_t *page, uint64_t offset, const char *build, vnode_t vp) {
	if (!hasKnownLayout(build))
		return false;
	if (offset != 0x2a000ULL && offset != 0x2b000ULL)
		return false;
	char path[256];
	int len = sizeof(path);
	if (offset == 0x2a000ULL) {
		if (memcmp(page + 0xb62, kSsaSite1Orig, sizeof(kSsaSite1Orig)) != 0 ||
		    memcmp(page + 0xe0f, kSsaSite2Orig, sizeof(kSsaSite2Orig)) != 0 ||
		    vn_getpath(vp, path, &len) != 0 || strcmp(path, kScreensharingAgentPath) != 0)
			return false;
		memcpy(page + 0xb62, kSsaSite1Patch, sizeof(kSsaSite1Patch));
		memcpy(page + 0xe0f, kSsaSite2Patch, sizeof(kSsaSite2Patch));
		return true;
	}
	if (memcmp(page + 0xf32, kSsaSite3Orig, sizeof(kSsaSite3Orig)) != 0 ||
	    vn_getpath(vp, path, &len) != 0 || strcmp(path, kScreensharingAgentPath) != 0)
		return false;
	memcpy(page + 0xf32, kSsaSite3Patch, sizeof(kSsaSite3Patch));
	return true;
}

static inline bool isGeckoXulWindow(uint64_t offset) {
	return offset >= 0x1000000ULL && offset < 0x2800000ULL;
}

static inline bool isSafariWebCoreWindow(uint64_t offset) {
	return offset >= 0x400000ULL && offset < 0x1800000ULL;
}

static bool isSafariWebCorePath(vnode_t vp) {
	char path[256];
	int len = sizeof(path);
	if (vn_getpath(vp, path, &len) != 0)
		return false;
	const size_t slen = strlen(path);
	static constexpr char kSuffix[] = "/StagedFrameworks/Safari/WebCore.framework/Versions/A/WebCore";
	static constexpr size_t kSuffixLen = sizeof(kSuffix) - 1;
	return slen >= kSuffixLen && memcmp(path + slen - kSuffixLen, kSuffix, kSuffixLen) == 0;
}

static inline bool isSafariWcTrap22(const uint8_t *p) {
	return p[0] == 0x48 && p[1] == 0x8d && p[2] == 0x35 &&
	       p[7] == 0x48 && p[8] == 0x8d && p[9] == 0x15 &&
	       p[14] == 0xbf &&
	       p[19] == 0xcc && p[20] == 0x0f && p[21] == 0x0b;
}

static bool findSafariWcOrigSites(const uint8_t *page, size_t &callOff, size_t &cave1Off, size_t &cave2Off) {
	bool foundCall = false;
	for (size_t s = 0; s + 32 <= 0x1000; ++s) {
		if (page[s] == 0x49 && page[s + 1] == 0x89 && page[s + 2] == 0xc6 &&
		    memcmp(page + s, kSafariWcOrigCall12, sizeof(kSafariWcOrigCall12)) == 0 &&
		    memcmp(page + s + 12, kSafariWcPost1, sizeof(kSafariWcPost1)) == 0 &&
		    page[s + 20] == 0x75 &&
		    memcmp(page + s + 22, kSafariWcPost2, sizeof(kSafariWcPost2)) == 0) {
			callOff = s;
			foundCall = true;
			break;
		}
	}
	if (!foundCall)
		return false;

	bool foundCave2 = false;
	for (size_t c = 0; c + 66 <= 0x1000; ++c) {
		if (page[c] == 0x48 && isSafariWcTrap22(page + c) &&
		    isSafariWcTrap22(page + c + 22) && isSafariWcTrap22(page + c + 44)) {
			cave2Off = c;
			foundCave2 = true;
			break;
		}
	}
	if (!foundCave2)
		return false;

	for (size_t c = 0; c + 44 <= 0x1000; ++c) {
		if (c + 44 > cave2Off && c < cave2Off + 66)
			continue;
		if (page[c] == 0x48 && isSafariWcTrap22(page + c) && isSafariWcTrap22(page + c + 22)) {
			cave1Off = c;
			return true;
		}
	}
	return false;
}

static bool pageHasSafariWcPatchedSite(const uint8_t *page, size_t callOff, size_t cave1Off, size_t cave2Off) {
	if (callOff + 30 > 0x1000 || cave1Off + sizeof(kSafariWcCave1) > 0x1000 ||
	    cave2Off + sizeof(kSafariWcCave2) > 0x1000)
		return false;
	return memcmp(page + callOff, kSafariWcCallPatchPrefix, sizeof(kSafariWcCallPatchPrefix)) == 0 &&
	       memcmp(page + callOff + 12, kSafariWcPost1, sizeof(kSafariWcPost1)) == 0 &&
	       memcmp(page + cave1Off, kSafariWcCave1, kSafariWcCave1JmpOff) == 0 &&
	       page[cave1Off + kSafariWcCave1JmpOff] == 0xe9 &&
	       memcmp(page + cave1Off + kSafariWcCave1JmpOff + 5,
	              kSafariWcCave1 + kSafariWcCave1JmpOff + 5,
	              sizeof(kSafariWcCave1) - kSafariWcCave1JmpOff - 5) == 0 &&
	       memcmp(page + cave2Off, kSafariWcCave2, sizeof(kSafariWcCave2)) == 0;
}

static bool pageLooksLikeSafariWcSite(const uint8_t *page) {
	for (size_t s = 0; s + 32 <= 0x1000; ++s) {
		if (page[s + 12] == 0x45 && page[s + 13] == 0x39 && page[s + 14] == 0xb4 &&
		    memcmp(page + s + 12, kSafariWcPost1, sizeof(kSafariWcPost1)) == 0 &&
		    page[s + 20] == 0x75 &&
		    memcmp(page + s + 22, kSafariWcPost2, sizeof(kSafariWcPost2)) == 0 &&
		    (memcmp(page + s, kSafariWcOrigCall12, sizeof(kSafariWcOrigCall12)) == 0 ||
		     memcmp(page + s, kSafariWcCallPatchPrefix, sizeof(kSafariWcCallPatchPrefix)) == 0))
			return true;
	}
	return false;
}

static bool findSafariWcEdgeOrigSites(const uint8_t *page, size_t &callOff, size_t &caveOff) {
	bool foundCall = false;
	for (size_t s = 0; s + 31 <= 0x1000; ++s) {
		if (page[s] == 0x89 && page[s + 1] == 0xd7 && page[s + 2] == 0x49 &&
		    memcmp(page + s, kSafariWcEdgePre12, sizeof(kSafariWcEdgePre12)) == 0 &&
		    memcmp(page + s + 12, kSafariWcEdgeOrig11, sizeof(kSafariWcEdgeOrig11)) == 0 &&
		    memcmp(page + s + 23, kSafariWcEdgePost8, sizeof(kSafariWcEdgePost8)) == 0) {
			callOff = s + 12;
			foundCall = true;
			break;
		}
	}
	if (!foundCall)
		return false;

	for (size_t c = 0; c + 110 <= 0x1000; ++c) {
		if (page[c] == 0x48 &&
		    isSafariWcTrap22(page + c) &&
		    isSafariWcTrap22(page + c + 22) &&
		    isSafariWcTrap22(page + c + 44) &&
		    isSafariWcTrap22(page + c + 66) &&
		    isSafariWcTrap22(page + c + 88)) {
			caveOff = c;
			return true;
		}
	}
	return false;
}

static bool pageHasSafariWcEdgePatchedSite(const uint8_t *page, size_t callOff, size_t caveOff) {
	if (callOff < 12 || callOff + 19 > 0x1000 || caveOff + sizeof(kSafariWcEdgeCave) > 0x1000)
		return false;
	return memcmp(page + callOff - 12, kSafariWcEdgePre12, sizeof(kSafariWcEdgePre12)) == 0 &&
	       memcmp(page + callOff, kSafariWcEdgeCallPrefix, sizeof(kSafariWcEdgeCallPrefix)) == 0 &&
	       memcmp(page + callOff + 11, kSafariWcEdgePost8, sizeof(kSafariWcEdgePost8)) == 0 &&
	       memcmp(page + caveOff, kSafariWcEdgeCave, sizeof(kSafariWcEdgeCave)) == 0;
}

static bool pageLooksLikeSafariWcEdgeSite(const uint8_t *page) {
	for (size_t s = 0; s + 31 <= 0x1000; ++s) {
		if (page[s] == 0x89 && page[s + 1] == 0xd7 && page[s + 2] == 0x49 &&
		    memcmp(page + s, kSafariWcEdgePre12, sizeof(kSafariWcEdgePre12)) == 0 &&
		    memcmp(page + s + 23, kSafariWcEdgePost8, sizeof(kSafariWcEdgePost8)) == 0 &&
		    (memcmp(page + s + 12, kSafariWcEdgeOrig11, sizeof(kSafariWcEdgeOrig11)) == 0 ||
		     memcmp(page + s + 12, kSafariWcEdgeCallPrefix, sizeof(kSafariWcEdgeCallPrefix)) == 0))
			return true;
	}
	return false;
}

static bool matchSafariWcBorderAnchors(const uint8_t *page, size_t s) {
	if (s + 0x421 > 0x1000)
		return false;
	return memcmp(page + s, kSafariWcBdrPreTop, sizeof(kSafariWcBdrPreTop)) == 0 &&
	       memcmp(page + s + 0x3b, kSafariWcBdrPreBot, sizeof(kSafariWcBdrPreBot)) == 0 &&
	       memcmp(page + s + 0x7b, kSafariWcBdrPreLeft, sizeof(kSafariWcBdrPreLeft)) == 0 &&
	       memcmp(page + s + 0xc1, kSafariWcBdrPreRight, sizeof(kSafariWcBdrPreRight)) == 0 &&
	       memcmp(page + s + 0x160, kSafariWcBdrLoadTop, sizeof(kSafariWcBdrLoadTop)) == 0 &&
	       memcmp(page + s + 0x197, kSafariWcBdrLoadBot, sizeof(kSafariWcBdrLoadBot)) == 0 &&
	       memcmp(page + s + 0x252, kSafariWcBdrLoadLeft, sizeof(kSafariWcBdrLoadLeft)) == 0 &&
	       memcmp(page + s + 0x41a, kSafariWcBdrLoadRight, sizeof(kSafariWcBdrLoadRight)) == 0;
}

static bool findSafariWcBorderOrigSite(const uint8_t *page, size_t &siteOff) {
	for (size_t s = 0; s + 0x421 <= 0x1000; ++s) {
		if (page[s] == 0xf3 && page[s + 1] == 0x0f && page[s + 2] == 0x59 && page[s + 3] == 0xd6 &&
		    matchSafariWcBorderAnchors(page, s) &&
		    memcmp(page + s + 0x0c, kSafariWcBdrTopOrig, sizeof(kSafariWcBdrTopOrig)) == 0 &&
		    memcmp(page + s + 0x47, kSafariWcBdrBotOrig, sizeof(kSafariWcBdrBotOrig)) == 0 &&
		    memcmp(page + s + 0x87, kSafariWcBdrLeftOrig, sizeof(kSafariWcBdrLeftOrig)) == 0 &&
		    memcmp(page + s + 0xcd, kSafariWcBdrRightOrig, sizeof(kSafariWcBdrRightOrig)) == 0) {
			siteOff = s;
			return true;
		}
	}
	return false;
}

static bool pageHasSafariWcBorderPatchedSite(const uint8_t *page, size_t s) {
	if (!matchSafariWcBorderAnchors(page, s))
		return false;
	return memcmp(page + s + 0x0c, kSafariWcBdrTopPatch, sizeof(kSafariWcBdrTopPatch)) == 0 &&
	       memcmp(page + s + 0x47, kSafariWcBdrBotPatch, sizeof(kSafariWcBdrBotPatch)) == 0 &&
	       memcmp(page + s + 0x87, kSafariWcBdrLeftPatch, sizeof(kSafariWcBdrLeftPatch)) == 0 &&
	       memcmp(page + s + 0xcd, kSafariWcBdrRightPatch, sizeof(kSafariWcBdrRightPatch)) == 0;
}

static bool pageLooksLikeSafariWcBorderSite(const uint8_t *page) {
	for (size_t s = 0; s + 0x421 <= 0x1000; ++s) {
		if (page[s] == 0xf3 && page[s + 1] == 0x0f && page[s + 2] == 0x59 && page[s + 3] == 0xd6 &&
		    matchSafariWcBorderAnchors(page, s) &&
		    (memcmp(page + s + 0x0c, kSafariWcBdrTopOrig, sizeof(kSafariWcBdrTopOrig)) == 0 ||
		     memcmp(page + s + 0x0c, kSafariWcBdrTopPatch, sizeof(kSafariWcBdrTopPatch)) == 0))
			return true;
	}
	return false;
}

static bool isGeckoXulPath(vnode_t vp) {
	char path[256];
	int len = sizeof(path);
	if (vn_getpath(vp, path, &len) != 0)
		return false;
	const size_t slen = strlen(path);
	static constexpr char kSuffix[] = "/Contents/MacOS/XUL";
	static constexpr size_t kSuffixLen = sizeof(kSuffix) - 1;
	return slen >= kSuffixLen && memcmp(path + slen - kSuffixLen, kSuffix, kSuffixLen) == 0;
}

// Browsers ship the same binary for both systems, so Sequoia shares the Zen patch.
static bool hasGeckoPatch(const char *build) {
	return hasKnownLayout(build) || sequoiaTable(build);
}

static bool isSequoiaGecko(const uint8_t *page, uint64_t offset, const char *build, bool patched) {
	return geckoMatches(page, offset, patched) && sequoiaTable(build);
}

static bool pageHasZenSite(const uint8_t *page, bool lookForPatched) {
	for (size_t s = 26; s + 342 <= 0x1000; ++s) {
		if (lookForPatched) {
			if (page[s] == 0xeb && page[s + 1] == 0x1a &&
			    memcmp(page + s - 26, kZenPreA, sizeof(kZenPreA)) == 0 &&
			    memcmp(page + s - 9, kZenPreB, sizeof(kZenPreB)) == 0 &&
			    memcmp(page + s, kZenCode0Head, sizeof(kZenCode0Head)) == 0 &&
			    memcmp(page + s + 35, kZenCode0Tail, sizeof(kZenCode0Tail)) == 0 &&
			    memcmp(page + s + 73, zenCode1, sizeof(zenCode1)) == 0 &&
			    memcmp(page + s + 109, zenCode2, sizeof(zenCode2)) == 0 &&
			    memcmp(page + s + 321, zenCode3, sizeof(zenCode3)) == 0)
				return true;
		} else {
			if (page[s] == 0x0f && page[s + 1] == 0x28 &&
			    memcmp(page + s - 26, kZenPreA, sizeof(kZenPreA)) == 0 &&
			    memcmp(page + s - 9, kZenPreB, sizeof(kZenPreB)) == 0 &&
			    memcmp(page + s, kZenAnchorOrig, sizeof(kZenAnchorOrig)) == 0 &&
			    memcmp(page + s + 73, kZenOrig73, sizeof(kZenOrig73)) == 0 &&
			    memcmp(page + s + 109, kZenOrig109, sizeof(kZenOrig109)) == 0 &&
			    memcmp(page + s + 321, kZenOrig321, sizeof(kZenOrig321)) == 0)
				return true;
		}
	}
	return false;
}

static bool isPatchedZenButtons(const uint8_t *page, uint64_t offset, const char *build, vnode_t vp) {
	if (!isGeckoXulWindow(offset) || !hasGeckoPatch(build))
		return false;
	if (!isSequoiaGecko(page, offset, build, true) && !pageHasZenSite(page, true))
		return false;
	return isGeckoXulPath(vp);
}

static bool isPatchedFinderDragBytes(const uint8_t *page, uint64_t offset, const char *build) {
	if (offset == 0x6af000ULL && hasKnownLayout(build)) {
		constexpr size_t pOff = 0x6f0 - 0x6ad;
		return memcmp(page + 0x6ad, kFinderUpdateOrig, pOff) == 0 &&
		       memcmp(page + 0x6f0, kFinderNop5, sizeof(kFinderNop5)) == 0 &&
		       memcmp(page + 0x6f5, kFinderUpdateOrig + pOff + sizeof(kFinderNop5),
		              sizeof(kFinderUpdateOrig) - pOff - sizeof(kFinderNop5)) == 0;
	}
	if (offset == 0x4000ULL + 0x4ae000ULL && hasKnownLayout(build)) {
		constexpr size_t pOff = 0xef5 - 0xe27;
		return memcmp(page + 0xe27, kFinderDragOrig, pOff) == 0 &&
		       memcmp(page + 0xef5, kFinderNoWindow, sizeof(kFinderNoWindow)) == 0 &&
		       memcmp(page + 0xef8, kFinderDragOrig + pOff + sizeof(kFinderNoWindow),
		              sizeof(kFinderDragOrig) - pOff - sizeof(kFinderNoWindow)) == 0;
	}
	return false;
}

static bool isPatchedFinderDrag(const uint8_t *page, uint64_t offset, const char *build, vnode_t vp) {
	if (!isPatchedFinderDragBytes(page, offset, build))
		return false;
	char path[256];
	int len = sizeof(path);
	return vn_getpath(vp, path, &len) == 0 &&
	       strcmp(path, "/System/Library/CoreServices/Finder.app/Contents/MacOS/Finder") == 0;
}

static bool isPatchedFinderThumbBytes(const uint8_t *page, uint64_t offset, const char *build) {
	if (offset != 0x4000ULL + 0x239000ULL || !hasKnownLayout(build))
		return false;
	constexpr size_t pOff = 0x257 - 0x237;
	return memcmp(page + 0x237, kFinderThumbOrig, pOff) == 0 &&
	       memcmp(page + 0x257, kFinderThumbJmp, sizeof(kFinderThumbJmp)) == 0 &&
	       memcmp(page + 0x257 + sizeof(kFinderThumbJmp), kFinderThumbOrig + pOff + sizeof(kFinderThumbJmp),
	              sizeof(kFinderThumbOrig) - pOff - sizeof(kFinderThumbJmp)) == 0;
}

static bool isPatchedFinderThumb(const uint8_t *page, uint64_t offset, const char *build, vnode_t vp) {
	if (!isPatchedFinderThumbBytes(page, offset, build))
		return false;
	char path[256];
	int len = sizeof(path);
	return vn_getpath(vp, path, &len) == 0 &&
	       strcmp(path, "/System/Library/CoreServices/Finder.app/Contents/MacOS/Finder") == 0;
}

static bool fixZenButtons(uint8_t *page, uint64_t offset, const char *build, vnode_t vp) {
	if (!isGeckoXulWindow(offset) || !hasGeckoPatch(build))
		return false;
	const bool sequoia = isSequoiaGecko(page, offset, build, false);
	if (!sequoia && !pageHasZenSite(page, false))
		return false;
	if (!isGeckoXulPath(vp))
		return false;
	if (sequoia) {
		geckoApply(page);
		return true;
	}

	bool patchedAny = false;
	for (size_t s = 26; s + 342 <= 0x1000; ++s) {
		if (page[s] == 0x0f && page[s + 1] == 0x28 &&
		    memcmp(page + s - 26, kZenPreA, sizeof(kZenPreA)) == 0 &&
		    memcmp(page + s - 9, kZenPreB, sizeof(kZenPreB)) == 0 &&
		    memcmp(page + s, kZenAnchorOrig, sizeof(kZenAnchorOrig)) == 0 &&
		    memcmp(page + s + 73, kZenOrig73, sizeof(kZenOrig73)) == 0 &&
		    memcmp(page + s + 109, kZenOrig109, sizeof(kZenOrig109)) == 0 &&
		    memcmp(page + s + 321, kZenOrig321, sizeof(kZenOrig321)) == 0) {
			// Original `48 8b 15 <disp32>` sits at s + 27 (disp at s + 30).
			// Patched `48 8b 15 <disp32>` sits at s + 28 (disp at s + 31), so newDisp = origDisp - 1.
			int32_t origDisp = 0;
			memcpy(&origDisp, page + s + 30, sizeof(origDisp));
			int32_t newDisp = origDisp - 1;
			memcpy(page + s, kZenCode0Head, sizeof(kZenCode0Head));
			memcpy(page + s + 31, &newDisp, sizeof(newDisp));
			memcpy(page + s + 35, kZenCode0Tail, sizeof(kZenCode0Tail));
			memcpy(page + s + 73, zenCode1, sizeof(zenCode1));
			memcpy(page + s + 109, zenCode2, sizeof(zenCode2));
			memcpy(page + s + 321, zenCode3, sizeof(zenCode3));
			patchedAny = true;
			s += 341;
		}
	}
	return patchedAny;
}

// Finder 1828.6.1 x86_64. The universal file has a 0x4000 slice offset.
// The synthetic leftMouseDragged event uses +[NSEvent mouseLocation] in
// screen points. A nonzero window number adds the window origin again.
// Match the entire sequence from the function entry through postEvent.
static bool fixFinderDrag(uint8_t *page, uint64_t offset, const char *build, vnode_t vp) {
	// Only skip the synthetic event after updateDraggingItemsForDrag.
	// Keep the window getter, ownership cleanup and actual drag events.
	if (offset == 0x6af000ULL && hasKnownLayout(build)) {
		char path[256];
		int len = sizeof(path);
		if (memcmp(page + 0x6ad, kFinderUpdateOrig, sizeof(kFinderUpdateOrig)) != 0 ||
		    vn_getpath(vp, path, &len) != 0 ||
		    strcmp(path, "/System/Library/CoreServices/Finder.app/Contents/MacOS/Finder") != 0)
			return false;
		memcpy(page + 0x6f0, kFinderNop5, sizeof(kFinderNop5));
		return true;
	}
	if (offset != 0x4000ULL + 0x4ae000ULL || !hasKnownLayout(build))
		return false;

	char path[256];
	int len = sizeof(path);
	if (memcmp(page + 0xe27, kFinderDragOrig, sizeof(kFinderDragOrig)) != 0 ||
	    vn_getpath(vp, path, &len) != 0 ||
	    strcmp(path, "/System/Library/CoreServices/Finder.app/Contents/MacOS/Finder") != 0)
		return false;

	// Finder +0x4aeef5. Pass windowNumber:0 without changing the screen point.
	memcpy(page + 0xef5, kFinderNoWindow, sizeof(kFinderNoWindow));
	return true;
}

static bool fixFinderThumb(uint8_t *page, uint64_t offset, const char *build, vnode_t vp) {
	if (offset != 0x4000ULL + 0x239000ULL || !hasKnownLayout(build))
		return false;
	char path[256];
	int len = sizeof(path);
	if (memcmp(page + 0x237, kFinderThumbOrig, sizeof(kFinderThumbOrig)) != 0 ||
	    vn_getpath(vp, path, &len) != 0 ||
	    strcmp(path, "/System/Library/CoreServices/Finder.app/Contents/MacOS/Finder") != 0)
		return false;
	memcpy(page + 0x257, kFinderThumbJmp, sizeof(kFinderThumbJmp));
	return true;
}

// CoreDisplay __TEXT offsets (Build 25G429):
//   Page A (0x09b000): alloc site at +0x390..+0x3a8 (leal 0x2(,%r15,2), %edi -> 0x78)
//   Page B (0x09c000): finalize site at +0x0d1..+0x0ed (call rel32 -> 0x128e40)
//   Page C (0x128000): __TEXT tail cave at +0xe40..+0xfff (448 bytes zero padding)
//   Displacement: 0x128e40 - (0x9c0df + 5) = 0x0008cd5c

static constexpr size_t kAllocPageOff = 0x390;
static constexpr size_t kAllocPatchDelta = 11; // byte 0x02 at 0x9b39b
static constexpr uint8_t kAllocPatternPrefix[3] = { 0x89, 0xc2, 0xe8 };
static constexpr uint8_t kAllocPatternBody[17] = {
	0x42, 0x8d, 0x3c, 0x7d, 0x02, 0x00, 0x00, 0x00,
	0xbe, 0x68, 0x00, 0x00, 0x00, 0x48, 0x89, 0xda, 0xe8
};

static constexpr size_t kCallPageOff = 0x0d1;
static constexpr uint8_t kCallPattern[28] = {
	0x48, 0x8b, 0x85, 0x08, 0xfe, 0xff, 0xff, // movq -0x1f8(%rbp), %rax
	0x48, 0x8b, 0x8d, 0xf8, 0xfd, 0xff, 0xff, // movq -0x208(%rbp), %rcx
	0x48, 0x89, 0x88, 0x88, 0x01, 0x00, 0x00, // movq %rcx, 0x188(%rax)
	0x44, 0x89, 0xb8, 0x84, 0x01, 0x00, 0x00  // movl %r15d, 0x184(%rax)
};
static constexpr uint8_t kCallPatch[14] = {
	0xe8, 0x5c, 0xcd, 0x08, 0x00,             // call +0x8cd5c -> 0x128e40
	0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90
};

static constexpr size_t kCaveAnchorOff = 0xdf0;
static constexpr size_t kCaveCodeOff   = 0xe40;
static constexpr uint8_t kCaveAnchor[78] = {
	0x22, 0x56, 0x69, 0x72, 0x74, 0x75, 0x61, 0x6c, 0x44, 0x69, 0x73, 0x70, 0x6c, 0x61, 0x79, 0x4c,
	0x69, 0x73, 0x74, 0x65, 0x6e, 0x65, 0x72, 0x22, 0x00, 0x40, 0x22, 0x43, 0x44, 0x56, 0x69, 0x72,
	0x74, 0x75, 0x61, 0x6c, 0x44, 0x69, 0x73, 0x70, 0x6c, 0x61, 0x79, 0x43, 0x6f, 0x6e, 0x6e, 0x65,
	0x63, 0x74, 0x22, 0x00, 0x7b, 0x43, 0x47, 0x53, 0x69, 0x7a, 0x65, 0x3d, 0x22, 0x77, 0x69, 0x64,
	0x74, 0x68, 0x22, 0x64, 0x22, 0x68, 0x65, 0x69, 0x67, 0x68, 0x74, 0x22, 0x64, 0x7d
};

// Unit-tested 218-byte x86-64 multi-refresh-rate injector stub (see tests/cave_stub.S & tests/test_cave.c)
// Appends 9 native-pixel fractional HiDPI modes for EVERY non-interlaced base 1x mode matching
// the panel's native (pixelWidth, pixelHeight) (up to 12 distinct refresh rates -> max 108 modes,
// safely within the +118 extra slots from Page A 0x78):
//   1.125x, 1.20x, 1.25x, 1.333x, 1.429x, 1.50x, 1.60x, 1.75x, 1.875x
// References kCaveScales at +0xfc0 (+0x180 from +0xe40).
static constexpr uint8_t kCaveCode[218] = {
	0x53, 0x52, 0x56, 0x57, 0x41, 0x50, 0x41, 0x51, 0x41, 0x52, 0x41, 0x53,
	0x41, 0x54, 0x44, 0x8b, 0x85, 0x04, 0xfe, 0xff, 0xff, 0x45, 0x85, 0xc0,
	0x0f, 0x8e, 0x9f, 0x00, 0x00, 0x00, 0x48, 0x89, 0xcb, 0x4d, 0x31, 0xc9,
	0x4d, 0x31, 0xd2, 0x44, 0x89, 0xc2, 0x81, 0x7b, 0x04, 0x00, 0x05, 0x00,
	0x00, 0x72, 0x12, 0x4d, 0x85, 0xd2, 0x4c, 0x0f, 0x44, 0xd3, 0xf6, 0x43,
	0x17, 0x02, 0x74, 0x05, 0x49, 0x89, 0xd9, 0xeb, 0x0b, 0x48, 0x83, 0xc3,
	0x68, 0xff, 0xca, 0x75, 0xdd, 0x4d, 0x89, 0xd1, 0x4d, 0x85, 0xc9, 0x74,
	0x68, 0x4d, 0x8b, 0x59, 0x04, 0x49, 0x89, 0xc9, 0x6a, 0x0c, 0x41, 0x5c,
	0x4d, 0x39, 0x59, 0x04, 0x75, 0x4e, 0x41, 0xf6, 0x41, 0x14, 0x40, 0x75,
	0x47, 0x4c, 0x8d, 0x15, 0x0c, 0x01, 0x00, 0x00, 0x6a, 0x09, 0x5a, 0x49,
	0x63, 0xff, 0x48, 0x6b, 0xff, 0x68, 0x48, 0x01, 0xcf, 0x4c, 0x89, 0xce,
	0x48, 0x89, 0xfb, 0x51, 0x6a, 0x68, 0x59, 0xfc, 0xf3, 0xa4, 0x59, 0x81,
	0x63, 0x14, 0xfb, 0xff, 0xff, 0x7d, 0x83, 0x4b, 0x14, 0x03, 0xc6, 0x43,
	0x28, 0x00, 0x41, 0x8b, 0x32, 0x89, 0x73, 0x2c, 0x49, 0x83, 0xc2, 0x04,
	0x41, 0xff, 0xc7, 0xff, 0xca, 0x75, 0xc8, 0x41, 0xff, 0xcc, 0x74, 0x09,
	0x49, 0x83, 0xc1, 0x68, 0x41, 0xff, 0xc8, 0x75, 0xa3, 0x41, 0x5c, 0x41,
	0x5b, 0x41, 0x5a, 0x41, 0x59, 0x41, 0x58, 0x5f, 0x5e, 0x5a, 0x5b, 0x48,
	0x89, 0x88, 0x88, 0x01, 0x00, 0x00, 0x44, 0x89, 0xb8, 0x84, 0x01, 0x00,
	0x00, 0xc3
};
static_assert(kCaveCodeOff + sizeof(kCaveCode) <= 0xf20, "cave code fits before ext");

// 9 IEEE-754 float32 fractional scale factors placed at +0xfc0 (+0x180 from +0xe40)
static constexpr size_t kCaveScalesOff = 0xfc0;
static constexpr uint8_t kCaveScales[36] = {
	0x00, 0x00, 0x90, 0x3f, 0x99, 0x99, 0x99, 0x3f, 0x00, 0x00, 0xa0, 0x3f,
	0xaa, 0xaa, 0xaa, 0x3f, 0x6d, 0xdb, 0xb6, 0x3f, 0x00, 0x00, 0xc0, 0x3f,
	0xcc, 0xcc, 0xcc, 0x3f, 0x00, 0x00, 0xe0, 0x3f, 0x00, 0x00, 0xf0, 0x3f
};
static_assert(kCaveScalesOff + sizeof(kCaveScales) <= 0x1000, "cave scales fit in Page C");

// CoreDisplay __TEXT tail cave extension at +0xf20..+0xfba (155 bytes, 16-byte aligned).
// Companion helpers for Page V (CoreDisplay::CGRegionCreateByScalingRegion) replacing
// Apple's truncated 8.8 fixed-point with exact IEEE-754 float32 round-to-nearest-even
// (roundps $0x8) — bit-identical to SkyLight Metal scissor rects (Pages N/O/P) so
// CGXDisplayCreateCopyForwardShape never leaves 1px unpainted swapchain edge lines:
//   0x128f20: cd_scale_rect (scales -0x70..-0x64(%rbp) with roundps $0x8, jmps 0xb8024)
//   0x128f77: cd_scale_prep (%r13d = float32 bits of (float)%xmm0)
//   0x128f8f: cd_scale_fast (scales shape_length==5 fast path 0x8(%r14), 0xc(%r14))
static constexpr size_t kCaveExtOff = 0xf20;
static constexpr uint8_t kCaveExtCode[155] = {
	0x66, 0x41, 0x0f, 0x6e, 0xcd, 0x66, 0x0f, 0x70, 0xc9, 0x00, 0xf3, 0x0f,
	0x6f, 0x45, 0x90, 0x0f, 0x5b, 0xc0, 0x0f, 0x59, 0xc1, 0x66, 0x0f, 0x3a,
	0x08, 0xc0, 0x08, 0xf3, 0x0f, 0x5b, 0xc0, 0xf3, 0x0f, 0x7f, 0x45, 0x90,
	0x8b, 0x45, 0x9c, 0x8b, 0x4d, 0x98, 0x8b, 0x55, 0x94, 0x8b, 0x75, 0x90,
	0xe9, 0xcf, 0xf0, 0xf8, 0xff, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
	0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
	0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
	0x90, 0x90, 0x90, 0xf2, 0x0f, 0x5a, 0xc0, 0x66, 0x41, 0x0f, 0x7e, 0xc5,
	0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
	0x90, 0x90, 0x90, 0x66, 0x41, 0x0f, 0x6e, 0xcd, 0x66, 0x0f, 0x70, 0xc9,
	0x00, 0xf3, 0x41, 0x0f, 0x7e, 0x46, 0x08, 0x0f, 0x5b, 0xc0, 0x0f, 0x59,
	0xc1, 0x66, 0x0f, 0x3a, 0x08, 0xc0, 0x08, 0xf3, 0x0f, 0x5b, 0xc0, 0x66,
	0x0f, 0x7e, 0xc3, 0x66, 0x41, 0x0f, 0x3a, 0x16, 0xc5, 0x01, 0xc3
};

// SkyLight __TEXT offsets (Build 25G429):
//   Page D (0x070000): WSCompositeDestinationCreateWithIOSurface
//     +0x79b: cvttss2si %xmm1, %r15 -> movd %xmm1, %r15d (preserve exact float bits!)
//     +0x802: cvtsi2ss + movss -> movl %r15d, 0x68(%r14) + NOPs
//   Page E (0x203000): WSCompositeDestinationCreateWithMetalTexture
//     +0xdf2: cvttss2si -0x70(%rbp), %r12 -> movl -0x70(%rbp), %r12d + NOPs
//     +0xe95: cvtsi2ss + movss -> movl %r12d, 0x68(%r13) + NOPs

static constexpr size_t kIosurfConvOff  = 0x793;
static constexpr size_t kIosurfStoreOff = 0x802;
static constexpr uint8_t kIosurfConvPat[13] = {
	0xf3, 0x0f, 0xc2, 0xc8, 0x01,             // cmpltss %xmm0, %xmm1
	0x0f, 0x54, 0xc8,                         // andps %xmm0, %xmm1
	0xf3, 0x4c, 0x0f, 0x2c, 0xf9              // cvttss2si %xmm1, %r15
};
static constexpr uint8_t kIosurfStorePat[17] = {
	0x44, 0x89, 0xf8,                         // movl %r15d, %eax
	0x0f, 0x57, 0xc0,                         // xorps %xmm0, %xmm0
	0xf3, 0x48, 0x0f, 0x2a, 0xc0,             // cvtsi2ss %rax, %xmm0
	0xf3, 0x41, 0x0f, 0x11, 0x46, 0x68        // movss %xmm0, 0x68(%r14)
};
static constexpr uint8_t kIosurfConvPatch[5] = {
	0x66, 0x41, 0x0f, 0x7e, 0xcf              // movd %xmm1, %r15d
};
static constexpr uint8_t kIosurfStorePatch[17] = {
	0x45, 0x89, 0x7e, 0x68,                   // movl %r15d, 0x68(%r14)
	0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90
};

static constexpr size_t kMetalConvOff  = 0xdf2;
static constexpr size_t kMetalStoreOff = 0xe95;
static constexpr uint8_t kMetalConvPat[6] = {
	0xf3, 0x4c, 0x0f, 0x2c, 0x65, 0x90        // cvttss2si -0x70(%rbp), %r12
};
static constexpr uint8_t kMetalStorePat[17] = {
	0x44, 0x89, 0xe0,                         // movl %r12d, %eax
	0x0f, 0x57, 0xc0,                         // xorps %xmm0, %xmm0
	0xf3, 0x48, 0x0f, 0x2a, 0xc0,             // cvtsi2ss %rax, %xmm0
	0xf3, 0x41, 0x0f, 0x11, 0x45, 0x68        // movss %xmm0, 0x68(%r13)
};
static constexpr uint8_t kMetalConvPatch[6] = {
	0x44, 0x8b, 0x65, 0x90,                   // movl -0x70(%rbp), %r12d
	0x90, 0x90
};
static constexpr uint8_t kMetalStorePatch[17] = {
	0x45, 0x89, 0x65, 0x68,                   // movl %r12d, 0x68(%r13)
	0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90
};

// QuartzCore __TEXT offset (Build 25G429):
//   Page F (0x0b1000): CA::OGL::capture_backdrop
//     Site 1 (+0x465..+0x4df, 123 bytes): replace integer-only CA::shape_scale + broken
//       fractional fallback with CA::Shape::scale_and_dilate(float(0x30(%r14)), ...) on
//       BOTH dirty_shape (-0x710) and full valid_shape (0x240(%r13)), preserving origin
//       translation, viewport clipping, -0x68b, and BackdropBuffer valid flags (0xe0).
//     Safety (+0x715..+0x74d): keep NULL valid_shape fallback for any other path.
static constexpr size_t kQcBackdropScaleOff = 0x465;
static constexpr uint8_t kQcBackdropScalePat[32] = {
	0x45, 0x8b, 0xa6, 0xd0, 0x00, 0x00, 0x00, 0x45, 0x85, 0xe4, 0x0f, 0x84,
	0x2f, 0x01, 0x00, 0x00, 0x4c, 0x8b, 0xb5, 0x80, 0xf8, 0xff, 0xff, 0x41,
	0x8b, 0xb6, 0xd8, 0x00, 0x00, 0x00, 0x41, 0x8b
};
static constexpr uint8_t kQcBackdropScalePatch[123] = {
	0x41, 0x8b, 0xb6, 0xd8, 0x00, 0x00, 0x00, 0x41, 0x8b, 0x96, 0xdc, 0x00,
	0x00, 0x00, 0xe8, 0x66, 0x73, 0x23, 0x00, 0x49, 0x89, 0xc4, 0x48, 0x89,
	0xc7, 0xf2, 0x41, 0x0f, 0x5a, 0x46, 0x30, 0x0f, 0x28, 0xc8, 0x6a, 0x01,
	0x5e, 0x89, 0xf2, 0xe8, 0x1b, 0x6f, 0x23, 0x00, 0x48, 0x89, 0x85, 0xf0,
	0xf8, 0xff, 0xff, 0x4c, 0x89, 0xe7, 0xe8, 0xd0, 0x57, 0xfd, 0xff, 0x49,
	0x8b, 0xbd, 0x40, 0x02, 0x00, 0x00, 0x41, 0x8b, 0xb6, 0xd8, 0x00, 0x00,
	0x00, 0x41, 0x8b, 0x96, 0xdc, 0x00, 0x00, 0x00, 0xe8, 0x24, 0x73, 0x23,
	0x00, 0x49, 0x89, 0xc7, 0x48, 0x89, 0xc7, 0xf2, 0x41, 0x0f, 0x5a, 0x46,
	0x30, 0x0f, 0x28, 0xc8, 0x6a, 0x01, 0x5e, 0x89, 0xf2, 0xe8, 0xd9, 0x6e,
	0x23, 0x00, 0x49, 0x89, 0xc4, 0x4c, 0x89, 0xff, 0xe8, 0x92, 0x57, 0xfd,
	0xff, 0x90, 0x90
};
static constexpr size_t kQcBackdropOff      = 0x715;
static constexpr size_t kQcBackdropPatchOff = 0x71c;
static constexpr uint8_t kQcBackdropPat[57] = {
	0x48, 0x8b, 0x85, 0xf0, 0xf8, 0xff, 0xff,                   // movq -0x710(%rbp), %rax
	0x48, 0x85, 0xc0,                                           // testq %rax, %rax
	0x74, 0x0a,                                                 // je +0xa
	0xa8, 0x01,                                                 // testb $0x1, %al
	0x75, 0x16,                                                 // jne +0x16
	0x83, 0x78, 0x04, 0x06,                                     // cmpl $0x6, 0x4(%rax)
	0x75, 0x16,                                                 // jne +0x16
	0x48, 0xc7, 0x85, 0x18, 0xf8, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00, // movq $0, -0x7e8(%rbp)
	0xe9, 0xc5, 0x2e, 0x00, 0x00,                               // jmp +0x2ec5 -> 0xb4600
	0x48, 0x83, 0xf8, 0x01,                                     // cmpq $0x1, %rax
	0x74, 0xea,                                                 // je -0x16
	0x89, 0x8d, 0xcc, 0xf6, 0xff, 0xff,                         // movl %ecx, -0x934(%rbp)
	0x48, 0x89, 0xbd, 0x98, 0xf7, 0xff, 0xff                    // movq %rdi, -0x868(%rbp)
};
static constexpr uint8_t kQcBackdropPatch[50] = {
	0x48, 0x83, 0xf8, 0x01,                                     // cmpq $0x1, %rax
	0x76, 0x0a,                                                 // jbe +0x0a (empty)
	0xa8, 0x01,                                                 // testb $0x1, %al
	0x75, 0x14,                                                 // jne +0x14 (nonempty)
	0x83, 0x78, 0x04, 0x06,                                     // cmpl $0x6, 0x4(%rax)
	0x75, 0x0e,                                                 // jne +0x0e (nonempty)
	0x31, 0xc0,                                                 // xorl %eax, %eax
	0x48, 0x89, 0x85, 0x18, 0xf8, 0xff, 0xff,                   // movq %rax, -0x7e8(%rbp)
	0xe9, 0xc6, 0x2e, 0x00, 0x00,                               // jmp +0x2ec6 -> 0xb4600
	0x48, 0x85, 0xff,                                           // testq %rdi, %rdi
	0x48, 0x0f, 0x44, 0xf8,                                     // cmoveq %rax, %rdi
	0x89, 0x8d, 0xcc, 0xf6, 0xff, 0xff,                         // movl %ecx, -0x934(%rbp)
	0x48, 0x89, 0xbd, 0x98, 0xf7, 0xff, 0xff                    // movq %rdi, -0x868(%rbp)
};

// QuartzCore __TEXT offset (Build 25G429):
//   Page G (0x0a1000): CA::OGL::prepare_layer_image (+0xb92..+0xbaa)
//   Reads Context->integer_scale (0x2c0(%rax)), which is 0 for fractional scale,
//   then checks cmpl $1, %eax; jne framing_path. For scale=0 this enters the Tahoe
//   framing-resource path (Dock Liquid Glass icons), divides by 0.0 -> +Inf, and
//   calls guard_get_framing_resource(..., scale=0) causing vanishing Dock icons & artifacts.
//   Fix: change jne (0x85) -> jg (0x8f) at +0xba6 so only integer_scale >= 2 enters framing path.
static constexpr size_t kQcLayerImgOff   = 0xb92;
static constexpr size_t kQcLayerImgDelta = 20; // byte 0x85 at +0xba6
static constexpr uint8_t kQcLayerImgPat[25] = {
	0x48, 0x8b, 0x85, 0xb8, 0xfd, 0xff, 0xff,                   // movq -0x248(%rbp), %rax
	0x48, 0x8b, 0x00,                                           // movq (%rax), %rax
	0x8b, 0x80, 0xc0, 0x02, 0x00, 0x00,                         // movl 0x2c0(%rax), %eax
	0x83, 0xf8, 0x01,                                           // cmpl $0x1, %eax
	0x0f, 0x85, 0x77, 0x02, 0x00, 0x00                          // jne +0x277
};

// SkyLight __TEXT offset (Build 25G429):
//   Page H (0x3c1000): do_finish_and_clear_capture_state (+0x98f..+0x9e4, 86 bytes)
//   Verifies IOSurfaceHeight <= raw_alloc_height, then loops raw_alloc_height times
//   copying raw_alloc_bpr bytes per row. At fractional scale, ceil vs floor rounding
//   leaves IOSurface 1 row shorter -> memcpy reads past IOSurface end -> SIGSEGV on minimize.
//   Fix: loop IOSurfaceHeight (-0x88(%rbp)) rows and clamp row length to min(raw_alloc_bpr, IOSurfaceBPR).
static constexpr size_t kSlCaptureCopyOff = 0x98f;
static constexpr uint8_t kSlCaptureCopyPat[86] = {
	0x48, 0x89, 0xdf, 0xbe, 0x01, 0x00, 0x00, 0x00, 0x31, 0xd2, 0xe8, 0x70,
	0x62, 0x0c, 0x00, 0x48, 0x89, 0x9d, 0x78, 0xff, 0xff, 0xff, 0x48, 0x89,
	0xdf, 0xe8, 0xf5, 0x61, 0x0c, 0x00, 0x45, 0x85, 0xed, 0x48, 0x8b, 0x5d,
	0x80, 0x74, 0x1c, 0x49, 0x89, 0xc4, 0x4c, 0x89, 0xf7, 0x4c, 0x89, 0xe6,
	0x4c, 0x89, 0xfa, 0xe8, 0x55, 0x6c, 0x0c, 0x00, 0x49, 0x01, 0xdc, 0x4d,
	0x01, 0xfe, 0x49, 0xff, 0xcd, 0x75, 0xe7, 0x48, 0x8b, 0xbd, 0x78, 0xff,
	0xff, 0xff, 0xbe, 0x01, 0x00, 0x00, 0x00, 0x31, 0xd2, 0xe8, 0x5f, 0x62,
	0x0c, 0x00
};
static constexpr uint8_t kSlCaptureCopyPatch[86] = {
	0x4c, 0x8b, 0xad, 0x78, 0xff, 0xff, 0xff, 0x48, 0x89, 0xdf, 0x6a, 0x01,
	0x5e, 0x31, 0xd2, 0xe8, 0x6b, 0x62, 0x0c, 0x00, 0x48, 0x89, 0xdf, 0xe8,
	0xf7, 0x61, 0x0c, 0x00, 0x53, 0x53, 0x48, 0x8b, 0x5d, 0x80, 0x4d, 0x85,
	0xed, 0x74, 0x23, 0x49, 0x89, 0xc4, 0x4c, 0x89, 0xf7, 0x4c, 0x89, 0xe6,
	0x4c, 0x89, 0xfa, 0x48, 0x39, 0xda, 0x48, 0x0f, 0x47, 0xd3, 0xe8, 0x4e,
	0x6c, 0x0c, 0x00, 0x49, 0x01, 0xdc, 0x4d, 0x01, 0xfe, 0x49, 0xff, 0xcd,
	0x75, 0xe0, 0x5f, 0x5f, 0x6a, 0x01, 0x5e, 0x31, 0xd2, 0xe8, 0x5f, 0x62,
	0x0c, 0x00
};

// QuartzCore __TEXT offset (Build 25G429):
//   Page I (0x10d000): CA::OGL::Renderer::render
//     Site 2 (+0x661): dirty_shape scaling — replace integer-only shape_scale + origin-less
//       fractional bbox with translate + scale_and_dilate(float(0x30(%rbx)), ...) + infinite guard.
//     Site 3 (+0xe54..+0xecf): clear_shape scaling — when integer_scale == 0, Apple jumped to
//       _infinite_shape and called emit_shape(ctx, _infinite_shape) with color 0, wiping the
//       entire screen/Dock to black on every partial CA render! Fix: skip _infinite_shape directly
//       at +0xe5e (eb 0b -> eb 77) and scale finite clear_shape with scale_and_dilate.
static constexpr size_t kQcRenderDirtyOff = 0x661;
static constexpr uint8_t kQcRenderDirtyPat[32] = {
	0x44, 0x8b, 0xbb, 0xd0, 0x00, 0x00, 0x00, 0x45, 0x85, 0xff, 0x74, 0x3a,
	0x41, 0x83, 0xff, 0x01, 0x75, 0x09, 0x80, 0xbb, 0xd4, 0x00, 0x00, 0x00,
	0x01, 0x75, 0xd1, 0x8b, 0xb3, 0xd8, 0x00, 0x00
};
static constexpr uint8_t kQcRenderDirtyPatch[118] = {
	0x83, 0xbb, 0xd0, 0x00, 0x00, 0x00, 0x01, 0x75, 0x09, 0x80, 0xbb, 0xd4,
	0x00, 0x00, 0x00, 0x01, 0x75, 0xda, 0x8b, 0xb3, 0xd8, 0x00, 0x00, 0x00,
	0x8b, 0x93, 0xdc, 0x00, 0x00, 0x00, 0xe8, 0x5a, 0xb1, 0x1d, 0x00, 0x49,
	0x89, 0xc7, 0xa8, 0x01, 0x75, 0x20, 0x83, 0x78, 0x04, 0x0c, 0x75, 0x1a,
	0x8b, 0x48, 0x20, 0x2b, 0x48, 0x1c, 0x81, 0xf9, 0xff, 0xff, 0xff, 0x3f,
	0x72, 0x0c, 0x48, 0x89, 0x85, 0xa8, 0xe1, 0xff, 0xff, 0xe9, 0x0f, 0x01,
	0x00, 0x00, 0x48, 0x89, 0xc7, 0xf2, 0x0f, 0x5a, 0x43, 0x30, 0x0f, 0x28,
	0xc8, 0x6a, 0x00, 0x5e, 0x89, 0xf2, 0xe8, 0xec, 0xac, 0x1d, 0x00, 0x48,
	0x89, 0x85, 0xa8, 0xe1, 0xff, 0xff, 0x4c, 0x89, 0xff, 0xe8, 0xa1, 0x95,
	0xf7, 0xff, 0xe9, 0xe6, 0x00, 0x00, 0x00, 0x90, 0x90, 0x90
};

static constexpr size_t kQcRenderClearPatOff   = 0xe54;
static constexpr size_t kQcRenderClearInfJmp   = 0xe5f; // eb 0b -> eb 77
static constexpr size_t kQcRenderClearPatchOff = 0xe6b;
static constexpr uint8_t kQcRenderClearPat[32] = {
	0x41, 0xb6, 0x01, 0x4c, 0x8d, 0x25, 0xd2, 0x13, 0x28, 0x00, 0xeb, 0x0b,
	0x45, 0x31, 0xf6, 0x4d, 0x85, 0xe4, 0x74, 0x68, 0x45, 0x31, 0xf6, 0x44,
	0x8b, 0xab, 0xd0, 0x00, 0x00, 0x00, 0x45, 0x85
};
static constexpr uint8_t kQcRenderClearPatch[101] = {
	0x83, 0xbb, 0xd0, 0x00, 0x00, 0x00, 0x01, 0x75, 0x09, 0x80, 0xbb, 0xd4,
	0x00, 0x00, 0x00, 0x01, 0x75, 0x5a, 0x8b, 0xb3, 0xd8, 0x00, 0x00, 0x00,
	0x8b, 0x93, 0xdc, 0x00, 0x00, 0x00, 0x4c, 0x89, 0xe7, 0xe8, 0x4d, 0xa9,
	0x1d, 0x00, 0x49, 0x89, 0xc5, 0x48, 0x89, 0xc7, 0xf2, 0x0f, 0x5a, 0x43,
	0x30, 0x0f, 0x28, 0xc8, 0x6a, 0x00, 0x5e, 0x89, 0xf2, 0xe8, 0x03, 0xa5,
	0x1d, 0x00, 0x50, 0x50, 0x4c, 0x89, 0xef, 0xe8, 0xbd, 0x8d, 0xf7, 0xff,
	0x45, 0x84, 0xf6, 0x74, 0x08, 0x4c, 0x89, 0xe7, 0xe8, 0xb0, 0x8d, 0xf7,
	0xff, 0x58, 0x58, 0x48, 0x85, 0xc0, 0x41, 0x0f, 0x95, 0xc6, 0x74, 0x05,
	0x49, 0x89, 0xc4, 0xeb, 0x07
};

// Page I Hunk 4 (+0x7c6, 55B): CA::OGL::Renderer::render separated bounds clip
//   Checks integer_scale (0xd0) <= 0 and calls __assert_rtn("integral_device_scale () >= 1")!
//   Fix: compute ceil(double(0xe0/0xe4) * device_scale) directly from 0x30(%rbx).
static constexpr size_t kQcRenderBoundsClipPatOff   = 0x7bd;
static constexpr size_t kQcRenderBoundsClipPatchOff = 0x7c6;
static constexpr uint8_t kQcRenderBoundsClipPat[32] = {
	0x80, 0xbb, 0xec, 0x00, 0x00, 0x00, 0x00, 0x74, 0x7e, 0x8b, 0x83, 0xd0,
	0x00, 0x00, 0x00, 0x85, 0xc0, 0x0f, 0x8e, 0x64, 0x0f, 0x00, 0x00, 0x48,
	0xc7, 0x85, 0xb0, 0xe3, 0xff, 0xff, 0x00, 0x00
};
static constexpr uint8_t kQcRenderBoundsClipPatch[55] = {
	0x48, 0xc7, 0x85, 0xb0, 0xe3, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00, 0xf3,
	0x0f, 0xe6, 0x83, 0xe0, 0x00, 0x00, 0x00, 0xf2, 0x0f, 0x12, 0x4b, 0x30,
	0x66, 0x0f, 0x59, 0xc1, 0x66, 0x0f, 0x3a, 0x09, 0xc0, 0x0a, 0x66, 0x0f,
	0xe6, 0xc0, 0x66, 0x0f, 0xd6, 0x85, 0xb8, 0xe3, 0xff, 0xff, 0x90, 0x90,
	0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90
};

// QuartzCore __TEXT offset (Build 25G429):
//   Page J (0x13e000):
//     Hunk 0 (+0xcf8, 3B): CA::OGL::prepare_layers_roi prologue — cmovel %ecx, %edx forced
//       occlusion culling (-0x84(%rbp)) OFF whenever integer_scale == 0, causing Intel UHD 620
//       to re-render hidden windows & blur backdrops behind opaque windows on every frame.
//       Fix: NOP cmovel (0f 44 d1 -> 90 90 90) so occlusion culling stays active (paired with
//       conservative inward-shrunk opaque_shape on Page Q and dilated ROI union below).
//     Hunk 1 (+0xa43, 9B): CA::OGL::prepare_layer — cvtsi2sdl 0xd0(%r14), %xmm0 loads
//       integer_scale=0 -> singular matrix. Fix: movsd 0x30(%r14), %xmm0 + 3 NOPs.
//     Hunk 2 (+0xe04, 74B): CA::OGL::prepare_layers_roi — CA::shape_scale(&shape, 0, 0)
//       collapses layer dirty/update ROI to empty 0x0. Fix: translate + scale_and_dilate(+1,+1)
//       + unref + shape_intersect using float(0x30(%rax)).
//     Hunk 3 (+0xfad, 18B): CA::OGL::prepare_layers_roi — cvtsi2sd 0xd0(%rax), %xmm2 loads
//       0.0 and zeroes layer clip bounds rect. Fix: movsd 0x30(%rax), %xmm2 + 13 NOPs.
static constexpr size_t kQcPrepRoiOcclPatOff   = 0xce4;
static constexpr size_t kQcPrepRoiOcclPatchOff = 0xcf8;
static constexpr uint8_t kQcPrepRoiOcclPat[32] = {
	0x8b, 0x8f, 0xd0, 0x00, 0x00, 0x00, 0x8a, 0x15, 0x8b, 0x9c, 0x66, 0x36,
	0x80, 0xf2, 0x01, 0x85, 0xc9, 0x0f, 0xb6, 0xd2, 0x0f, 0x44, 0xd1, 0x20,
	0xc2, 0x89, 0x95, 0x7c, 0xff, 0xff, 0xff, 0x48
};
static constexpr uint8_t kQcPrepRoiOcclPatch[3] = { 0x90, 0x90, 0x90 };
static constexpr size_t kQcPrepLayerPatOff   = 0xa3a;
static constexpr size_t kQcPrepLayerPatchOff = 0xa43;
static constexpr uint8_t kQcPrepLayerPat[25] = {
	0x0f, 0x85, 0x41, 0xf4, 0xff, 0xff, 0x0f, 0x57, 0xc0, 0xf2, 0x41, 0x0f,
	0x2a, 0x86, 0xd0, 0x00, 0x00, 0x00, 0xf2, 0x0f, 0x11, 0x85, 0xc0, 0xfc,
	0xff
};
static constexpr uint8_t kQcPrepLayerPatch[9] = {
	0xf2, 0x41, 0x0f, 0x10, 0x46, 0x30, 0x90, 0x90, 0x90
};
static constexpr size_t kQcPrepRoiUnionPatOff   = 0xdfb;
static constexpr size_t kQcPrepRoiUnionPatchOff = 0xe04;
static constexpr uint8_t kQcPrepRoiUnionPat[32] = {
	0x80, 0xb8, 0xd4, 0x00, 0x00, 0x00, 0x01, 0x75, 0x4a, 0x44, 0x8b, 0xb8,
	0xd0, 0x00, 0x00, 0x00, 0x8b, 0xb0, 0xd8, 0x00, 0x00, 0x00, 0x8b, 0x90,
	0xdc, 0x00, 0x00, 0x00, 0x48, 0x89, 0xdf, 0xe8
};
static constexpr uint8_t kQcPrepRoiUnionPatch[74] = {
	0x50, 0x50, 0x8b, 0xb0, 0xd8, 0x00, 0x00, 0x00, 0x8b, 0x90, 0xdc, 0x00,
	0x00, 0x00, 0x48, 0x89, 0xdf, 0xe8, 0xc4, 0x99, 0x1a, 0x00, 0x48, 0x89,
	0xc3, 0x48, 0x89, 0xc7, 0x58, 0x58, 0xf2, 0x0f, 0x5a, 0x40, 0x30, 0x0f,
	0x28, 0xc8, 0x6a, 0x01, 0x5e, 0x89, 0xf2, 0xe8, 0x78, 0x95, 0x1a, 0x00,
	0x50, 0x50, 0x48, 0x89, 0xdf, 0xe8, 0x32, 0x7e, 0xf4, 0xff, 0x48, 0x89,
	0xe7, 0x49, 0x8b, 0x75, 0x08, 0xe8, 0x3e, 0x8e, 0xf6, 0xff, 0x5b, 0x58,
	0xeb, 0x0f
};
static constexpr size_t kQcPrepRoiBoundsPatOff   = 0xf96;
static constexpr size_t kQcPrepRoiBoundsPatchOff = 0xfad;
static constexpr uint8_t kQcPrepRoiBoundsPat[32] = {
	0x48, 0x8b, 0x85, 0x70, 0xff, 0xff, 0xff, 0x80, 0xb8, 0xd4, 0x00, 0x00,
	0x00, 0x01, 0x75, 0x4f, 0x48, 0x8b, 0x85, 0x70, 0xff, 0xff, 0xff, 0x8b,
	0x80, 0xd0, 0x00, 0x00, 0x00, 0x83, 0xf8, 0x01
};
static constexpr uint8_t kQcPrepRoiBoundsPatch[18] = {
	0xf2, 0x0f, 0x10, 0x50, 0x30, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
	0x90, 0x90, 0x90, 0x90, 0x90, 0x90
};

// QuartzCore __TEXT offset (Build 25G429):
//   Page K (0x0a4000): CA::OGL::prepare_layer_image (+0xd18, 12B)
//   cvtsi2sdl 0xd0(%r14), %xmm0 loads integer_scale=0 -> CA::Transform::scale(0,0,1).
//   Fix: movsd 0x30(%r14), %xmm0 + 6 NOPs.
static constexpr size_t kQcLayerImgScalePatOff   = 0xd0a;
static constexpr size_t kQcLayerImgScalePatchOff = 0xd18;
static constexpr uint8_t kQcLayerImgScalePat[26] = {
	0x41, 0x80, 0xbe, 0xd4, 0x00, 0x00, 0x00, 0x01, 0x0f, 0x85, 0xc5, 0xdc,
	0xff, 0xff, 0x0f, 0x57, 0xc0, 0xf2, 0x41, 0x0f, 0x2a, 0x86, 0xd0, 0x00,
	0x00, 0x00
};
static constexpr uint8_t kQcLayerImgScalePatch[12] = {
	0xf2, 0x41, 0x0f, 0x10, 0x46, 0x30, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90
};

// QuartzCore __TEXT offset (Build 25G429):
//   Page L (0x0af000): CA::OGL::FilterNode::propagate_roi (+0x5af, 81B)
//   Multiplies Renderer->bounds.size by 0xd0(%r13) == 0 -> intersects every Liquid Glass /
//   blur / vibrancy filter ROI with {0,0,0,0}, causing Control Center pink corruption and
//   vanishing Dock icons. Fix: scale finite w/h with ceil(double * device_scale) from 0x30(%r13).
static constexpr size_t kQcFilterRoiPatOff   = 0x59d;
static constexpr size_t kQcFilterRoiPatchOff = 0x5af;
static constexpr uint8_t kQcFilterRoiPat[32] = {
	0xf3, 0x41, 0x0f, 0x7e, 0x8d, 0xe0, 0x00, 0x00, 0x00, 0x66, 0x0f, 0x6f,
	0xc1, 0x66, 0x0f, 0x73, 0xf8, 0x08, 0x41, 0x8b, 0x85, 0xd0, 0x00, 0x00,
	0x00, 0x83, 0xf8, 0x01, 0x74, 0x45, 0x66, 0x0f
};
static constexpr uint8_t kQcFilterRoiPatch[81] = {
	0xf2, 0x41, 0x0f, 0x10, 0x55, 0x30, 0x66, 0x0f, 0x7e, 0xc9, 0x81, 0xf9,
	0xff, 0xff, 0xff, 0x3f, 0x7d, 0x18, 0xf2, 0x0f, 0x2a, 0xc9, 0xf2, 0x0f,
	0x59, 0xca, 0x66, 0x0f, 0x3a, 0x0b, 0xc9, 0x0a, 0xf2, 0x0f, 0x2c, 0xc9,
	0x66, 0x0f, 0x3a, 0x22, 0xc1, 0x02, 0x66, 0x0f, 0x3a, 0x16, 0xc1, 0x03,
	0x81, 0xf9, 0xfe, 0xff, 0xff, 0x3f, 0x7f, 0x18, 0xf2, 0x0f, 0x2a, 0xc9,
	0xf2, 0x0f, 0x59, 0xca, 0x66, 0x0f, 0x3a, 0x0b, 0xc9, 0x0a, 0xf2, 0x0f,
	0x2c, 0xc9, 0x66, 0x0f, 0x3a, 0x22, 0xc1, 0x03, 0x90
};

// QuartzCore __TEXT offset (Build 25G429):
//   Page M (0x08c000): CA::OGL::Renderer::set_device_scale (+0x24c, 2 bytes)
//   Sets Renderer->0xd4 (needs_scale_transform) using `cmpl $0x2, %ecx; setge 0xd4(%rdi)`
//   where %ecx = integer_scale (0 for fractional, 1 for 1x, >=2 for Retina). Because 0 < 2,
//   0xd4 stayed 0 for all fractional scales, causing QuartzCore to bypass clip_bounds
//   pixel->point conversion and ALL fractional scaling paths in prepare_layers_roi,
//   prepare_layer, prepare_layer_image, and FilterNode::propagate_roi!
//   Fix: `cmpl $0x1, %ecx; setne 0xd4(%rdi)` (0x02->0x01 at +0x24e, 0x9d->0x95 at +0x250).
static constexpr size_t kQcSetScalePatOff = 0x236;
static constexpr size_t kQcSetScaleImmDelta = 24;   // 0x02 -> 0x01 at +0x24e
static constexpr size_t kQcSetScaleOpDelta  = 26;   // 0x9d (setge) -> 0x95 (setne) at +0x250
static constexpr uint8_t kQcSetScalePat[34] = {
	0x66, 0x0f, 0x2e, 0xc1,                                     // ucomisd %xmm1, %xmm0
	0x0f, 0x45, 0xca,                                           // cmovnel %edx, %ecx
	0x88, 0x87, 0xc8, 0x00, 0x00, 0x00,                         // movb %al, 0xc8(%rdi)
	0x0f, 0x4a, 0xca,                                           // cmovpl %edx, %ecx
	0x89, 0x8f, 0xd0, 0x00, 0x00, 0x00,                         // movl %ecx, 0xd0(%rdi)
	0x83, 0xf9, 0x02,                                           // cmpl $0x2, %ecx
	0x0f, 0x9d, 0x87, 0xd4, 0x00, 0x00, 0x00,                   // setge 0xd4(%rdi)
	0x5d, 0xc3                                                  // popq %rbp; retq
};

// SkyLight __TEXT offsets (Build 25G429):
//   Pages N (0x282000), O (0x283000), P (0x284000) — all in single 64KB chunk 0x280000:
//   DrawMesh, RenderAffineMetal, and Render3DMetal compute Metal scissor rects as
//     x = round(x0 * s), w = round((x1 - x0) * s)
//   instead of
//     p0 = round(x0 * s), p1 = round(x1 * s), w = p1 - p0.
//   At fractional scales (e.g. 1.333x), adjacent dirty bands leave 1px unpainted black seams
//   (visible as a thin black grid/curve on wallpaper during Genie minimize and 1px flicker at
//   the bottom-right screen edge). Fix all three to use roundps $0x8(p1*s) - roundps $0x8(p0*s),
//   which matches Metal's pixel-center rasterization rule with zero gaps and zero overlap.
static constexpr size_t kSlDrawMeshSizePatOff   = 0xf48;
static constexpr size_t kSlDrawMeshSizePatchOff = 0xf52;
static constexpr uint8_t kSlDrawMeshSizePat[32] = {
	0xf3, 0x0f, 0x11, 0x8d, 0x04, 0xff, 0xff, 0xff, 0x29, 0xc2, 0xf3, 0x41,
	0x0f, 0x59, 0xc7, 0x0f, 0x28, 0x1d, 0x72, 0x3b, 0x21, 0x00, 0x0f, 0x28,
	0xc8, 0x0f, 0x54, 0xcb, 0x41, 0x0f, 0x28, 0xe5
};
static constexpr uint8_t kSlDrawMeshSizePatch[112] = {
	0x89, 0x95, 0xe8, 0xfe, 0xff, 0xff, 0x66, 0x0f, 0x6e, 0xc1, 0x66, 0x41,
	0x0f, 0x3a, 0x22, 0xc0, 0x01, 0x66, 0x0f, 0x6e, 0xcf, 0x66, 0x0f, 0x3a,
	0x22, 0xca, 0x01, 0x66, 0x0f, 0xfe, 0xc8, 0x0f, 0x5b, 0xc0, 0x0f, 0x5b,
	0xc9, 0xf3, 0x41, 0x0f, 0x12, 0xdf, 0x0f, 0x59, 0xc3, 0x0f, 0x59, 0xcb,
	0x66, 0x0f, 0x3a, 0x08, 0xc0, 0x08, 0x66, 0x0f, 0x3a, 0x08, 0xc9, 0x08,
	0xf3, 0x0f, 0x5b, 0xc0, 0xf3, 0x0f, 0x5b, 0xc9, 0x66, 0x0f, 0xfa, 0xc8,
	0x66, 0x0f, 0x7e, 0xc8, 0x89, 0x85, 0xf0, 0xfe, 0xff, 0xff, 0x66, 0x0f,
	0x3a, 0x16, 0xc8, 0x01, 0x89, 0x85, 0xf4, 0xfe, 0xff, 0xff, 0x90, 0x90,
	0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
	0x90, 0x90, 0x90, 0x90
};

static constexpr size_t kSlDrawMeshPosPatOff   = 0x32d;
static constexpr size_t kSlDrawMeshPosPatchOff = 0x33b;
static constexpr uint8_t kSlDrawMeshPosPat[32] = {
	0x0f, 0x5b, 0x85, 0x80, 0xfe, 0xff, 0xff, 0x0f, 0x59, 0x85, 0x20, 0xfe,
	0xff, 0xff, 0x0f, 0x28, 0xc8, 0x0f, 0x54, 0x0d, 0x8b, 0x37, 0x21, 0x00,
	0x0f, 0x56, 0x0d, 0x24, 0x41, 0x21, 0x00, 0x0f
};
static constexpr uint8_t kSlDrawMeshPosPatch[26] = {
	0x66, 0x0f, 0x3a, 0x08, 0xc0, 0x08, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
	0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
	0x90, 0x90
};

static constexpr size_t kSlRenderAffinePatOff   = 0x8bb;
static constexpr size_t kSlRenderAffinePatchOff = 0x8ca;
static constexpr uint8_t kSlRenderAffinePat[32] = {
	0x44, 0x89, 0xbd, 0x00, 0xfe, 0xff, 0xff, 0x75, 0x06, 0x0f, 0x8b, 0x88,
	0x00, 0x00, 0x00, 0x0f, 0x5b, 0xc5, 0xf3, 0x41, 0x0f, 0x12, 0xc9, 0x0f,
	0x59, 0xc8, 0x0f, 0x28, 0x05, 0xf4, 0x31, 0x21
};
static constexpr uint8_t kSlRenderAffinePatch[136] = {
	0x66, 0x0f, 0x6e, 0xd3, 0x66, 0x41, 0x0f, 0x3a, 0x22, 0xd6, 0x01, 0x66,
	0x0f, 0xfe, 0xd5, 0x0f, 0x5b, 0xc5, 0x0f, 0x5b, 0xd2, 0xf3, 0x41, 0x0f,
	0x12, 0xc9, 0x0f, 0x59, 0xc1, 0x0f, 0x59, 0xd1, 0x66, 0x0f, 0x3a, 0x08,
	0xc0, 0x08, 0x66, 0x0f, 0x3a, 0x08, 0xd2, 0x08, 0xf3, 0x0f, 0x5b, 0xe8,
	0xf3, 0x0f, 0x5b, 0xd2, 0x66, 0x0f, 0xfa, 0xd5, 0x66, 0x0f, 0x7e, 0xd3,
	0x66, 0x41, 0x0f, 0x3a, 0x16, 0xd6, 0x01, 0xeb, 0x4c, 0x90, 0x90, 0x90,
	0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
	0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
	0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
	0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
	0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
	0x90, 0x90, 0x90, 0x90
};

static constexpr size_t kSlRender3DPatOff   = 0x828;
static constexpr size_t kSlRender3DPatchOff = 0x83e;
static constexpr uint8_t kSlRender3DPat[32] = {
	0xf3, 0x41, 0x0f, 0x10, 0x64, 0x24, 0x68, 0x66, 0x0f, 0x57, 0xc0, 0x0f,
	0x2e, 0xe0, 0x75, 0x06, 0x0f, 0x8b, 0xa7, 0x00, 0x00, 0x00, 0x0f, 0x57,
	0xd2, 0xf3, 0x0f, 0x2a, 0xd6, 0xf3, 0x0f, 0x59
};
static constexpr uint8_t kSlRender3DPatch[167] = {
	0x0f, 0x29, 0xa5, 0x60, 0xfe, 0xff, 0xff, 0x66, 0x0f, 0x6e, 0xc6, 0x66,
	0x0f, 0x3a, 0x22, 0xc2, 0x01, 0x66, 0x41, 0x0f, 0x6e, 0xd7, 0x66, 0x0f,
	0x3a, 0x22, 0xd3, 0x01, 0x66, 0x0f, 0xfe, 0xd0, 0x0f, 0x5b, 0xc0, 0x0f,
	0x5b, 0xd2, 0xf3, 0x0f, 0x12, 0xcc, 0x0f, 0x59, 0xc1, 0x0f, 0x59, 0xd1,
	0x66, 0x0f, 0x3a, 0x08, 0xc0, 0x08, 0x66, 0x0f, 0x3a, 0x08, 0xd2, 0x08,
	0xf3, 0x0f, 0x5b, 0xc0, 0xf3, 0x0f, 0x5b, 0xd2, 0x66, 0x0f, 0xfa, 0xd0,
	0x66, 0x0f, 0x7e, 0xc6, 0x66, 0x0f, 0x3a, 0x16, 0xc2, 0x01, 0x66, 0x41,
	0x0f, 0x7e, 0xd7, 0x66, 0x0f, 0x3a, 0x16, 0xd3, 0x01, 0xeb, 0x57, 0x90,
	0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
	0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
	0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
	0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
	0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
	0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90
};

// QuartzCore __TEXT offset (Build 25G429):
//   Page Q (0x13f000, shares 64KB chunk 0x130000 with Page J):
//   CA::OGL::prepare_layers_roi (+0x942..+0x991, 79B)
//   When 0xd4 == 1, calls CA::shape_scale(&opaque_shape, 0, 0) using integer_scale=0,
//   collapsing every opaque window/layer occlusion shape to empty 0x0.
//   Fix: translate + CA::Shape::scale_and_dilate(float(0x30(Renderer)), -2, -2) + unref.
//   Negative dilation (-2, -2) shrinks opaque_shape inward by 2px so fractional edges are
//   NEVER over-culled while interior pixels behind opaque windows are fully culled.
static constexpr size_t kQcPrepRoiOpaquePatOff   = 0x942;
static constexpr size_t kQcPrepRoiOpaquePatchOff = 0x942;
static constexpr uint8_t kQcPrepRoiOpaquePat[32] = {
	0x48, 0x89, 0x5d, 0xc0, 0x48, 0x85, 0xdb, 0x0f, 0x84, 0xfd, 0x02, 0x00,
	0x00, 0x48, 0x8b, 0x85, 0x70, 0xff, 0xff, 0xff, 0x80, 0xb8, 0xd4, 0x00,
	0x00, 0x00, 0x01, 0x75, 0x32, 0x44, 0x8b, 0xb8
};
static constexpr uint8_t kQcPrepRoiOpaquePatch[79] = {
	0x48, 0x85, 0xdb, 0x0f, 0x84, 0x01, 0x03, 0x00, 0x00, 0x48, 0x8b, 0x85,
	0x70, 0xff, 0xff, 0xff, 0x4c, 0x8d, 0x78, 0x60, 0x41, 0x80, 0x7f, 0x74,
	0x01, 0x75, 0x34, 0x41, 0x8b, 0x77, 0x78, 0x41, 0x8b, 0x57, 0x7c, 0x48,
	0x89, 0xdf, 0xe8, 0x71, 0x8e, 0x1a, 0x00, 0x48, 0x89, 0xc7, 0x48, 0x93,
	0xf2, 0x41, 0x0f, 0x5a, 0x47, 0xd0, 0x0f, 0x28, 0xc8, 0x6a, 0xfe, 0x5e,
	0x89, 0xf2, 0xe8, 0x27, 0x8a, 0x1a, 0x00, 0x48, 0x93, 0x48, 0x89, 0xc7,
	0xe8, 0xe1, 0x72, 0xf4, 0xff, 0x90, 0x90
};

// Page Q (0x13f000, both 25G429 & 25G450):
//   CA::OGL::prepare_layers_roi fast dirty-bounds culling (+0x481..+0x54a and +0xb4d..+0xbd8).
//   At +0x48e, `testl %ecx, %ecx; je 0x13eee1` bailed out whenever integer_scale (0xd0) == 0,
//   disabling O(1) layer bounding-box culling against the dirty/update shape during window drags.
//   Fix: NOP the 0xd0==0 bailout (+0x48e, 8B) and replace both integer `imull` bounds-scaling
//   blocks (+0x4f3, 88B; +0xb7f, 90B) with exact SSE4.1 floor/ceil scaling using Renderer->0x30.
static constexpr size_t kQcPrepRoiCull1PatOff   = 0x481;
static constexpr size_t kQcPrepRoiCull1NopOff   = 0x48e;
static constexpr size_t kQcPrepRoiCull1PatchOff = 0x4f3;
static constexpr size_t kQcPrepRoiCull2PatOff   = 0xb4d;
static constexpr size_t kQcPrepRoiCull2PatchOff = 0xb7f;
static constexpr uint8_t kQcPrepRoiCull1Pat[21] = {
	0x48, 0x8b, 0x8d, 0x70, 0xff, 0xff, 0xff, 0x8b, 0x89, 0xd0, 0x00, 0x00,
	0x00, 0x85, 0xc9, 0x0f, 0x84, 0x4b, 0xfa, 0xff, 0xff
};
static constexpr uint8_t kQcPrepRoiCull2Pat[22] = {
	0xf7, 0xc3, 0x00, 0x10, 0x00, 0x04, 0x0f, 0x85, 0x88, 0xf3, 0xff, 0xff,
	0x48, 0x8b, 0xb2, 0x88, 0x00, 0x00, 0x00, 0x48, 0x89, 0x75
};
static constexpr uint8_t kQcPrepRoiCullNop8[8] = {
	0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90
};
static constexpr uint8_t kQcPrepRoiBoundsScale[88] = {
	0x66, 0x48, 0x0f, 0x6e, 0xce, 0xf3, 0x0f, 0x7e, 0x87, 0xd8, 0x00, 0x00,
	0x00, 0x66, 0x0f, 0xfe, 0xc1, 0x66, 0x0f, 0xd6, 0x45, 0x90, 0xf6, 0x45,
	0x9b, 0x40, 0x75, 0x3a, 0xf6, 0x45, 0x9f, 0x40, 0x75, 0x34, 0xf2, 0x0f,
	0x5a, 0x57, 0x30, 0x0f, 0xc6, 0xd2, 0x00, 0x0f, 0x5b, 0x45, 0x90, 0x0f,
	0x12, 0xc8, 0x0f, 0x58, 0xc8, 0x0f, 0x59, 0xc2, 0x0f, 0x59, 0xca, 0x66,
	0x0f, 0x3a, 0x08, 0xc0, 0x09, 0x66, 0x0f, 0x3a, 0x08, 0xc9, 0x0a, 0x0f,
	0x5c, 0xc8, 0x0f, 0x16, 0xc1, 0xf3, 0x0f, 0x5b, 0xc0, 0xf3, 0x0f, 0x7f,
	0x45, 0x90, 0x90, 0x90
};

// QuartzCore __TEXT offset (0x0a7000, shares already-wired 64KB chunk 0x0a0000; both 25G429 & 25G450):
//   Page Z12: CA::OGL::render_contents_background (+0xede..+0xf9f).
//   At +0xeeb, `testl %r15d, %r15d; je +0x1cf` skipped CA::Shape::subtract(clip, opaque_contents)
//   whenever integer_scale (0xd0) == 0, forcing background & backdrop blur redraw behind every
//   opaque window during drags. Fix: NOP the 0xd0==0 bailout (+0xeeb, 9B) and replace integer
//   CA::shape_scale at +0xf6c..+0xf9e (51B) with CA::Shape::scale_and_dilate(sx, sy, -2, -2)
//   initializing BOTH %xmm0 (sx) and %xmm1 (sy = movaps %xmm0, %xmm1) from float(0x30(%rbx)).
static constexpr size_t kQcBgSubPatOff   = 0xede;
static constexpr size_t kQcBgSubNopOff   = 0xeeb;
static constexpr size_t kQcBgSubPatchOff = 0xf6c;
static constexpr uint8_t kQcBgSubPat[21] = {
	0x45, 0x8b, 0xb9, 0xd0, 0x00, 0x00, 0x00, 0x49, 0x89, 0xf8, 0x4d, 0x89,
	0xe6, 0x45, 0x85, 0xff, 0x0f, 0x84, 0xcf, 0x01, 0x00
};
static constexpr uint8_t kQcBgSubNop9[9] = {
	0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90
};
static constexpr uint8_t kQcBgSubPatch[51] = {
	0x50, 0x50, 0x48, 0x97, 0xf2, 0x0f, 0x5a, 0x43, 0x30, 0x0f, 0x28, 0xc8,
	0x6a, 0xfe, 0x5e, 0x89, 0xf2, 0xe8, 0x2a, 0x04, 0x24, 0x00, 0x49, 0x89,
	0xc5, 0x5f, 0x5f, 0xe8, 0xe4, 0xec, 0xfd, 0xff, 0x41, 0x0f, 0xb7, 0x44,
	0x24, 0x48, 0x31, 0xd2, 0x8a, 0x75, 0xc9, 0x80, 0xe6, 0xfa, 0x89, 0xc1,
	0x80, 0xe5, 0x01
};

// QuartzCore __TEXT offset (0x05c000, both 25G429 & 25G450):
//   Page Z13: CA::OGL::MetalContext::set_surface (+0x44c..+0x48f).
//   On Intel GPUs (0xe38 == 128), every 128th off-screen surface switch inside a frame jumps
//   from +0x460 (`je +0x25` -> +0x487) to MetalContext::finish() (synchronous waitUntilCompleted),
//   stalling WindowServer's main compositor thread for ~10-15 ms per frame during Liquid Glass
//   window drags while GPU sits at ~18% utilization.
//   Fix (1 byte at +0x461: 0x25 -> 0x16): jump to +0x478 (MetalContext::flush(true)), which
//   still splits and submits the Metal command buffer every 128 passes without blocking the CPU.
static constexpr size_t kQcAsyncFlushPatOff   = 0x44c;
static constexpr size_t kQcAsyncFlushPatchOff = 0x461;
static constexpr uint8_t kQcAsyncFlushPat[32] = {
	0x41, 0x8b, 0xbc, 0x24, 0x38, 0x0e, 0x00, 0x00, 0x85, 0xff, 0x74, 0x0a,
	0x89, 0xc8, 0x31, 0xd2, 0xf7, 0xf7, 0x85, 0xd2, 0x74, 0x25, 0x41, 0x8b,
	0xbc, 0x24, 0xf8, 0x03, 0x00, 0x00, 0x85, 0xff
};

// QuartzCore __TEXT offset (0x13d000, shares already-wired 64KB chunk 0x130000 with Pages J & Q):
//   Page Z15: CA::OGL::prepare_layer (+0x9d2..+0xa4e).
//   For axis-aligned layers with edgeAntialiasingMask != 0 (every rounded macOS window
//   NSThemeFrame, card, ScrollView, and icon), Apple transforms layer.bounds by device_scale
//   and checks |x-round(x)| + |y-round(y)| + |w-round(w)| + |h-round(h)| < 4e-6 (+0xa3b..+0xa44).
//   At 1.0x/2.0x integer-point windows have remainder 0.0 and take the in-place MaskCorners
//   fast path. At fractional scales (e.g. 571 * 1.3333 = 761.3333), the check fails on ~95%
//   of windows, setting bit 0 (+0xa46: orq $0x1, %rbx) which disables MaskCorners and wraps
//   the entire window in an off-screen MaskNode -> ImagingNode::retain_surface, forcing every
//   vibrant layer inside onto capture_in_place_backdrop + 128-pass MetalContext::flush (~4x
//   GPU & ~2.5x WindowServer CPU). However, unconditionally clearing bit 0 on small subpixel
//   continuous-corner icons (such as 58x58 px System Settings Appearance "Default" weather
//   icon) triggers a 9-part corner triangulation glitch (missing 45-deg top-left triangle
//   flashing on specific fractional scroll Y coordinates).
//   Fix (125 bytes in-place at +0x9d2..+0xa4e, zero RIP-rel constants): keep Apple's exact
//   sum_frac < 4e-6 fast path (via SSE4.1 roundpd $0x8), and when sum_frac >= 4e-6 only
//   bypass MaskNode for large surfaces (area w*h >= 24576 px^2: windows, scroll views, Form
//   cards) while leaving small icons/buttons/badges on Apple's exact MaskNode path.
static constexpr size_t kQcMaskEdgeStartOff = 0x9d2;
static constexpr size_t kQcMaskEdgePreOff   = 0xa23;
static constexpr size_t kQcMaskEdgePostOff  = 0xa3b;
static constexpr uint8_t kQcMaskEdgeStartPat[9] = {
	0x66, 0x0f, 0x28, 0x03, 0x66, 0x0f, 0x28, 0x4b, 0x10
};
static constexpr uint8_t kQcMaskEdgePrePat[16] = {
	0x66, 0x0f, 0x54, 0xc4, 0x66, 0x0f, 0x54, 0xcc,
	0x66, 0x0f, 0x7c, 0xc8, 0x66, 0x0f, 0x7c, 0xc9
};
static constexpr uint8_t kQcMaskEdgePostPat[29] = {
	0x66, 0x0f, 0x2e, 0xc1, 0x49, 0x8b, 0x5c, 0x24, 0x20, 0x77, 0x09, 0x48,
	0x83, 0xcb, 0x01, 0x49, 0x89, 0x5c, 0x24, 0x20, 0xb2, 0x01, 0x89, 0xd8,
	0x83, 0xe0, 0x11, 0x83, 0xf8
};
static constexpr uint8_t kQcMaskEdgePatch[125] = {
	0x66, 0x0f, 0x28, 0x03, 0x66, 0x0f, 0x28, 0x4b, 0x10, 0xf2, 0x0f, 0x10,
	0x63, 0x10, 0xf2, 0x0f, 0x59, 0x63, 0x18, 0x66, 0x0f, 0x3a, 0x09, 0xd8,
	0x08, 0x66, 0x0f, 0x3a, 0x09, 0xd1, 0x08, 0x66, 0x0f, 0x5c, 0xc3, 0x66,
	0x0f, 0x5c, 0xca, 0x66, 0x0f, 0x76, 0xdb, 0x66, 0x0f, 0x73, 0xd3, 0x01,
	0x66, 0x0f, 0x54, 0xc3, 0x66, 0x0f, 0x54, 0xcb, 0x66, 0x0f, 0x7c, 0xc8,
	0x66, 0x0f, 0x7c, 0xc9, 0x49, 0x8b, 0x5c, 0x24, 0x20, 0x48, 0xb8, 0x8d,
	0xed, 0xb5, 0xa0, 0xf7, 0xc6, 0xd0, 0x3e, 0x66, 0x48, 0x0f, 0x6e, 0xc0,
	0x66, 0x0f, 0x2e, 0xc1, 0x77, 0x1e, 0x48, 0xb8, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0xd8, 0x40, 0x66, 0x48, 0x0f, 0x6e, 0xc0, 0x66, 0x0f, 0x2e,
	0xe0, 0x73, 0x09, 0x48, 0x83, 0xcb, 0x01, 0x49, 0x89, 0x5c, 0x24, 0x20,
	0x90, 0x90, 0x90, 0x90, 0x90
};

// SwiftUICore __TEXT offset (0x1ad000):
//   Page Z16: CGRect.roundCoordinatesToPixels(pixelLength:) (+0x8d3..+0x90e).
//   AppKit (Pages R/S/U/X/Y/Z5) aligns all controls and layout bounds to the 1.0 pt integer
//   grid, whereas for pixelLength != 1.0 SwiftUICore independently floors minX/maxX onto the
//   1/scale grid and sets size = round((maxP - minP)/pl) * pl. At fractional scales
//   (1.125x..1.875x) this perturbs ScrollView/PlatformContainer width by +-1 px relative to
//   SwiftUI's unrounded outer proposal, thrashing StackLayout.updateCache on every scroll
//   tick (100x slider / 2x control re-layout amplification and FPS drops during two-finger
//   scrolling in System Settings). Keeping unrounded fractional sizes instead causes AppKit
//   NSButtonCell AutoLayout oscillation (_postWindowNeedsUpdateConstraints).
//   Fix (2 x 4-byte NOPs at +0x8d3 and +0x8f3): skip `mulsd %xmm4, %xmm2` (keeps 0.5) and
//   the `pixelLength != 1.0` branch (`jne/jp`) so SwiftUICore uses Apple's native 1.0 pt
//   rounding path — matching AppKit's 1.0 pt grid with exact integer width preservation.
static constexpr size_t kSuicRectPreOff    = 0x8d3;
static constexpr size_t kSuicRectPostOff   = 0x8f3;
static constexpr uint8_t kSuicRectPrePat[24] = {
	0xf2, 0x0f, 0x59, 0xd4, 0x66, 0x0f, 0x28, 0xda, 0xf2, 0x0f, 0x58, 0xd8,
	0x66, 0x0f, 0x15, 0xc0, 0xf2, 0x0f, 0x58, 0xc2, 0x66, 0x0f, 0x14, 0xd8
};
static constexpr uint8_t kSuicRectPostPat[28] = {
	0x75, 0x3a, 0x7a, 0x38, 0x66, 0x0f, 0x3a, 0x09, 0xc3, 0x09, 0xf2, 0x0f,
	0x12, 0xd2, 0x66, 0x0f, 0x58, 0xd1, 0x66, 0x0f, 0x3a, 0x09, 0xca, 0x09,
	0x66, 0x0f, 0x5c, 0xc8
};
static constexpr uint8_t kSuicRectNop4[4] = { 0x90, 0x90, 0x90, 0x90 };

// SwiftUI __TEXT offset (0xf2a000):
//   Page Z17: SwiftUI's inlined CGRect.roundCoordinatesToPixels(pixelLength:) (+0xf40 & +0xf64).
//   Even with SwiftUICore Page Z16 on 1.0 pt, SwiftUI's own copy rounds HostingScrollView's
//   PlatformContainer to the fractional 1/scale grid (e.g. (0.25, 0.25, W-0.25, H-0.25) at 1.333x)
//   while AppKit aligns NSClipView/DocumentView to 1.0 pt ((0, 0, W, H)). That 0.25 pt mismatch
//   causes unwanted slight horizontal scrolling in vertical ScrollViews AND fails ViewBridge's
//   exact equality check (NSViewServiceMarshal scrollViewSeparatorTrackingAdapter:qualifiesForWindow:)
//   so remote System Settings panes lose their top titlebar NSScrollPocket blur.
//   Fix (2 x 4-byte NOPs at +0xf40 and +0xf64, zero RIP-rel): skip `mulsd %xmm4, %xmm3` (keeps 0.5)
//   and the `pixelLength != 1.0` branch (`jne/jp`) so SwiftUI uses Apple's native 1.0 pt rounding path.
static constexpr size_t kSuiRectPreOff    = 0xf40;
static constexpr size_t kSuiRectPostOff   = 0xf64;
static constexpr uint8_t kSuiRectPrePat[28] = {
	0xf2, 0x0f, 0x59, 0xdc, 0x66, 0x0f, 0x28, 0xc3, 0xf2, 0x0f, 0x58, 0xc1,
	0x66, 0x0f, 0x15, 0xc9, 0xf2, 0x0f, 0x58, 0xcb, 0xf2, 0x0f, 0x12, 0xdb,
	0x66, 0x0f, 0x58, 0xda
};
static constexpr uint8_t kSuiRectPostPat[28] = {
	0x75, 0x3c, 0x7a, 0x3a, 0x66, 0x0f, 0x14, 0xc1, 0x66, 0x0f, 0x3a, 0x09,
	0xc0, 0x09, 0x66, 0x0f, 0x3a, 0x0b, 0xc9, 0x09, 0x66, 0x0f, 0x3a, 0x09,
	0xd3, 0x09, 0x66, 0x0f
};

// QuartzCore __TEXT offset (0x12c000):
//   Page Z18: CA::OGL::Context::blur_surface (+0xd0b & +0xec6).
//   Tightens WindowServer server-side Gaussian blur downsample thresholds from 3.5 / 12.25 (3.5^2)
//   to 2.0 / 4.0 (2.0^2), shifting Tahoe Liquid Glass & backdrop blurs onto the 4x/2x downsampled
//   GPU shader fast paths (4x-16x fewer fragment pixels) with zero client RenderBox mismatch,
//   zero animation timing changes, and zero idle power impact.
static constexpr size_t kQcBlur4PatOff  = 0xd0b;
static constexpr size_t kQcBlur4DispOff = 0xd18;
static constexpr uint8_t kQcBlur4Pat[19] = {
	0x41, 0x0f, 0x97, 0xc7,             // seta  %r15b
	0x41, 0x20, 0xc7,                   // andb  %al, %r15b
	0x75, 0x2d,                         // jne   +0x2d
	0xf2, 0x0f, 0x10, 0x05,             // movsd 0x24fd9c(%rip), %xmm0 (3.5)
	0x9c, 0xfd, 0x24, 0x00,
	0xeb, 0x2b                          // jmp   +0x2b
};
static constexpr uint8_t kQcBlur4DispPatch[4] = {
	0xfc, 0xfd, 0x24, 0x00              // 2.0 @ qc+0x37cb18
};

static constexpr size_t kQcBlur2PatOff  = 0xec6;
static constexpr size_t kQcBlur2DispOff = 0xecf;
static constexpr uint8_t kQcBlur2Pat[23] = {
	0x45, 0x84, 0xff,                   // testb %r15b, %r15b
	0x75, 0x0a,                         // jne   +0x0a
	0xf2, 0x0f, 0x10, 0x05,             // movsd 0x24fc05(%rip), %xmm0 (12.25)
	0x05, 0xfc, 0x24, 0x00,
	0xeb, 0x08,                         // jmp   +0x08
	0xf2, 0x0f, 0x10, 0x05,             // movsd 0x24fbf3(%rip), %xmm0 (56.25)
	0xf3, 0xfb, 0x24, 0x00
};
static constexpr uint8_t kQcBlur2DispPatch[4] = {
	0x5d, 0xfc, 0x24, 0x00              // 4.0 (2.0^2) @ qc+0x37cb30
};

// AppKit __TEXT offsets (Build 25G429):
//   Page R (0xdbe000): NSViewGetTransformToBacking (+0x5eb, 10B)
//   Page S (0x35d000): -[NSWindow backingAlignedRect:options:] (+0xa86, 33B)
//   At fractional backingScaleFactor (e.g. 1.4285715x = 10/7), rounding layout rects
//   to 1/scale (0.69999998 pt) turns exact integer rects (921x438) into (921.2x438.2),
//   triggering an infinite 100-pass AutoLayout oscillation in NSSplitView / NSWindow
//   (_postWindowNeedsLayout NSInternalInconsistencyException) that leaves Finder and
//   other AppKit/Chromium windows 0x0 invisible or broken.
//   CRITICAL: NSViewGetTransformToBacking(view, BOOL forIntegralization) serves BOTH:
//     - forIntegralization == 1 (_convert{Rect,Point,Size}To/FromIntegralizationSpace)
//     - forIntegralization == 0 (-[NSView _backingTransform] -> NSViewBackingLayer::display
//       -> NSViewBackingLayerContents.pixelTransform for Menu Bar & all AppKit NSViews!)
//   Fix: `sete %r15b; movzbl %r15b, %r15d; nop; nop` using ZF from `testb %r15b, %r15b`
//   at +0x5e5 — keeps 1.0 pt integralization when forIntegralization == 1, while preserving
//   full native fractional backingScaleFactor (e.g. 1.429x / 1.333x) for rendering when
//   forIntegralization == 0 (razor-sharp 1080p macOS Menu Bar & AppKit NSViews!).
static constexpr size_t kAkViewIntegPatOff   = 0x5d6;
static constexpr size_t kAkViewIntegPatchOff = 0x5eb;
static constexpr uint8_t kAkViewIntegPat[32] = {
	0x48, 0x8b, 0x05, 0x33, 0x86, 0xfe, 0x3b, 0x41, 0xf6, 0x04, 0x06, 0x04,
	0x0f, 0x94, 0xc0, 0x45, 0x84, 0xff, 0x0f, 0xb6, 0xc0, 0x41, 0xbf, 0x01,
	0x00, 0x00, 0x00, 0x44, 0x0f, 0x45, 0xf8, 0x48
};
static constexpr uint8_t kAkViewIntegPatch[10] = {
	0x41, 0x0f, 0x94, 0xc7, 0x45, 0x0f, 0xb6, 0xff, 0x90, 0x90
};

static constexpr size_t kAkWinAlignPatOff   = 0xa7b;
static constexpr size_t kAkWinAlignPatchOff = 0xa85;
static constexpr uint8_t kAkWinAlignPat[32] = {
	0x49, 0x89, 0xce, 0x48, 0x89, 0xfb, 0x48, 0x85, 0xf6, 0x74, 0x75, 0x49,
	0x89, 0xf7, 0x48, 0x8d, 0x45, 0x10, 0x48, 0x8b, 0x15, 0xa4, 0x17, 0x80,
	0x39, 0x0f, 0x10, 0x00, 0x0f, 0x10, 0x48, 0x10
};
// Combined Page S patch (+0xa85..+0xb2b, 167B):
//   +0xa85..+0xaa3: 1.0 pt -[NSWindow backingAlignedRect:options:]
//   +0xaa4..+0xaf5: Page Z1 (_setFrameCommon:) dynamic contentRectForFrameRect: snap wrapper
//   +0xaf6..+0xb2b: Page Z2 (_initContent:) direct contentRect snap wrapper -> tail-jmp objc_opt_class
static constexpr uint8_t kAkWinAlignAndWrappersPatch[167] = {
	0x9d, 0x0f, 0x10, 0x45, 0x10, 0x0f, 0x10, 0x4d, 0x20, 0x0f, 0x11, 0x4c,
	0x24, 0x10, 0x0f, 0x11, 0x04, 0x24, 0x4c, 0x89, 0xf6, 0xe8, 0xf5, 0x1c,
	0xf8, 0x00, 0xe9, 0x89, 0x00, 0x00, 0x00, 0x48, 0x83, 0xec, 0x48, 0xe8,
	0x02, 0x58, 0xbd, 0x00, 0x48, 0x85, 0xc0, 0x74, 0x3b, 0x41, 0x0f, 0x10,
	0x06, 0x41, 0x0f, 0x10, 0x4e, 0x10, 0x0f, 0x11, 0x04, 0x24, 0x0f, 0x11,
	0x4c, 0x24, 0x10, 0x48, 0x8d, 0x7c, 0x24, 0x20, 0x4c, 0x89, 0xee, 0x48,
	0x8b, 0x15, 0x1d, 0x42, 0x80, 0x39, 0xe8, 0x54, 0x36, 0xf8, 0x00, 0x4c,
	0x89, 0xef, 0xe8, 0x6f, 0x2a, 0xd0, 0xff, 0xe8, 0x4a, 0xd6, 0xd9, 0xff,
	0x4c, 0x89, 0xf6, 0xe8, 0x37, 0x23, 0x16, 0x00, 0x48, 0x83, 0xc4, 0x48,
	0xe9, 0x08, 0x7b, 0xe5, 0x00, 0x50, 0xe8, 0xb8, 0x57, 0xbd, 0x00, 0x48,
	0x85, 0xc0, 0x74, 0x22, 0x48, 0x8b, 0x3d, 0x18, 0x88, 0x5e, 0x39, 0x48,
	0x8b, 0x35, 0x81, 0x05, 0x80, 0x39, 0x31, 0xd2, 0xff, 0x15, 0xf9, 0xca,
	0xf5, 0x38, 0x48, 0x8d, 0x75, 0xb0, 0x0f, 0x57, 0xc9, 0xe8, 0x01, 0x23,
	0x16, 0x00, 0x58, 0x4c, 0x89, 0xf7, 0xe9, 0x06, 0x36, 0xf8, 0x00
};

// SkyLight __TEXT offset (Build 25G429):
//   Page T (0x114000): get_update_display_region (+0x165, 5B)
//   In MetalBacking::RenderToDestination, logical dirty-region rects (x0, y0, x1, y1) are
//   multiplied by fractional dest->scale directly into Metal quad vertices; Metal's pixel-center
//   rule skips fractional edge pixels (e.g. x0=101 -> 134.67 skips px 134), leaving permanent
//   1px white border trails when dragging Finder's desktop selection marquee or updating UI.
//   Apple already built a CGRegionCreateWithInset(rgn, -1.0, -1.0) dilation block at +0x192
//   (used for Accessibility Fullscreen Zoom) right before clipping to display bounds.
//   Fix: jump directly to +0x192 (eb 2b 90 90 90) on every display update so fractional edges
//   are always repainted cleanly with zero double-blending.
static constexpr size_t kSlUpdDilatePatOff   = 0x158;
static constexpr size_t kSlUpdDilatePatchOff = 0x165;
static constexpr uint8_t kSlUpdDilatePat[32] = {
	0xd2, 0xe8, 0x97, 0x01, 0x00, 0x00, 0x89, 0xc3, 0x45, 0x84, 0xe4, 0x74,
	0x7d, 0xe8, 0x32, 0x41, 0xf4, 0xff, 0xa8, 0x01, 0x74, 0x74, 0x48, 0x8b,
	0x05, 0xf3, 0x74, 0x8f, 0x3a, 0x48, 0x85, 0xc0
};
static constexpr uint8_t kSlUpdDilatePatch[5] = { 0xeb, 0x2b, 0x90, 0x90, 0x90 };

// AppKit __TEXT offset (Build 25G429):
//   Page U (0x4bf000): -[NSScreen backingAlignedRect:options:] (+0xe00, 48B)
//   Round-tripping (0, 65, 1440, 715) through float32 scale 1.333333373 returns width
//   1439.999957, which truncates to 1439 and leaves a 1px vertical wallpaper gap at x=1919
//   along the right edge of maximized/snapped windows.
//   Fix: call NSIntegralRectWithOptions directly in 1.0 pt space (matching Page S).
static constexpr size_t kAkScrAlignPatOff   = 0xdf0;
static constexpr size_t kAkScrAlignPatchOff = 0xe00;
static constexpr uint8_t kAkScrAlignPat[32] = {
	0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x53, 0x48, 0x81, 0xec,
	0x88, 0x00, 0x00, 0x00, 0x49, 0x89, 0xcf, 0x48, 0x89, 0xfb, 0x48, 0x89,
	0xf7, 0xff, 0x15, 0x89, 0xa8, 0xdf, 0x38, 0x49
};
// Combined Page U patch (+0xe00..+0xedf, 224B):
//   +0xe00..+0xe23: 1.0 pt -[NSScreen backingAlignedRect:options:]
//   +0xe24..+0xeb5: universal dynamic-titlebar Chromium/Electron/CEF/QtWebEngine rect snap helper
//                   (rounds both integer AND fractional live-resize corner-drag frames via cvtsd2si,
//                   and for FullSizeContentView windows with titlebar_h == 0 snaps H so BOTH H and
//                   H - 115 satisfy round(dim*s) == ceil(dim*s) — preventing Chrome Viz live-resize
//                   and manual corner-drag deadlocks without ever hooking -[NSView setFrameSize:])
//   +0xeb6..+0xec4: exact "NSWindow\0" check tail for Page Z14 window-class filter (skips ViewBridge
//                   *.ViewBridge.rendezvous sheets, NSRemoteSavePanel, _NSAlertPanel, etc.)
//   +0xec6..+0xedf: "RenderWidgetHostViewCocoa\0"
static constexpr uint8_t kAkScrAlignAndSnapPatch[224] = {
	0x0f, 0x10, 0x45, 0x10, 0x0f, 0x10, 0x4d, 0x20, 0x0f, 0x11, 0x4c, 0x24,
	0x10, 0x0f, 0x11, 0x04, 0x24, 0x48, 0x89, 0xce, 0xe8, 0x7b, 0xf9, 0xe1,
	0x00, 0x48, 0x8d, 0x65, 0xe8, 0x5b, 0x41, 0x5e, 0x41, 0x5f, 0x5d, 0xc3,
	0xf2, 0x0f, 0x5a, 0xd0, 0x66, 0x0f, 0x3a, 0x0a, 0xda, 0x09, 0x0f, 0x2e,
	0xd3, 0x74, 0x69, 0xf2, 0x0f, 0x2d, 0x46, 0x18, 0x83, 0xf8, 0x7f, 0x7e,
	0x5f, 0xf2, 0x0f, 0x2c, 0xf9, 0x6a, 0x10, 0x59, 0xf2, 0x0f, 0x10, 0x04,
	0x0e, 0xf2, 0x0f, 0x2d, 0xd0, 0xb0, 0x08, 0x41, 0x89, 0xd1, 0x80, 0xf9,
	0x18, 0x75, 0x03, 0x41, 0x29, 0xf9, 0xe8, 0x3e, 0x00, 0x00, 0x00, 0x75,
	0x14, 0x80, 0xf9, 0x18, 0x75, 0x15, 0x85, 0xff, 0x75, 0x11, 0x44, 0x8d,
	0x4a, 0x8d, 0xe8, 0x2a, 0x00, 0x00, 0x00, 0x74, 0x06, 0xff, 0xca, 0xfe,
	0xc8, 0x75, 0xd4, 0xf2, 0x0f, 0x2a, 0xca, 0xf2, 0x0f, 0x11, 0x0c, 0x0e,
	0x80, 0xf9, 0x18, 0x75, 0x0e, 0xf2, 0x0f, 0x5c, 0xc1, 0xf2, 0x0f, 0x58,
	0x46, 0x08, 0xf2, 0x0f, 0x11, 0x46, 0x08, 0x80, 0xc1, 0x08, 0x7a, 0xa8,
	0xc3, 0xf3, 0x41, 0x0f, 0x2a, 0xc9, 0xf3, 0x0f, 0x59, 0xca, 0x66, 0x0f,
	0x3a, 0x0a, 0xd9, 0x08, 0x66, 0x0f, 0x3a, 0x0a, 0xc9, 0x0a, 0x0f, 0x2e,
	0xd9, 0xc3, 0x80, 0x78, 0x02, 0x57, 0x75, 0x06, 0x80, 0x78, 0x08, 0x00,
	0x74, 0x02, 0x31, 0xc0, 0xc3, 0x90, 0x52, 0x65, 0x6e, 0x64, 0x65, 0x72,
	0x57, 0x69, 0x64, 0x67, 0x65, 0x74, 0x48, 0x6f, 0x73, 0x74, 0x56, 0x69,
	0x65, 0x77, 0x43, 0x6f, 0x63, 0x6f, 0x61, 0x00
};

// CoreDisplay __TEXT offset (Build 25G429):
//   Page V (0x0b7000): CoreDisplay::CGRegionCreateByScalingRegion
//   Truncates scale to 8.8 fixed-point ((int)(scale * 256.0)): e.g. 1.4285715x -> 365/256
//   (1344 -> 1917, 756 -> 1078), cutting off 2-3px along the right & bottom edges of
//   DisplaySurface FlushShape / CopyShape and shifting DisplaySurfacePool swapchain
//   copy-forward damage upward by 1-3px (causing fullscreen grey right/bottom lines and
//   Genie minimize staircase trails).
//   Fix: trampoline into exact 64-bit K=24 fixed-point helpers in Page C (+0xf20..+0xfb2).
static constexpr size_t kCdScalePrepPatOff   = 0xf19;
static constexpr size_t kCdScalePrepPatchOff = 0xf22;
static constexpr size_t kCdScaleFastPatchOff = 0xf3c;
static constexpr size_t kCdScaleRectPatOff   = 0xfd9;
static constexpr size_t kCdScaleRectPatchOff = 0xfe6;
static constexpr uint8_t kCdScalePrepPat[32] = {
	0x4c, 0x8b, 0x73, 0x10, 0x4d, 0x85, 0xf6, 0x74, 0x76, 0xf2, 0x0f, 0x59,
	0x05, 0xa6, 0xc6, 0x03, 0x00, 0xf2, 0x44, 0x0f, 0x2c, 0xe8, 0x4c, 0x89,
	0xf7, 0xe8, 0xa1, 0xb6, 0x03, 0x00, 0x83, 0xf8
};
static constexpr uint8_t kCdScaleRectPat[32] = {
	0xe8, 0xe8, 0xb5, 0x03, 0x00, 0x85, 0xc0, 0x0f, 0x84, 0xf0, 0x00, 0x00,
	0x00, 0x8b, 0x45, 0x9c, 0x41, 0x0f, 0xaf, 0xc5, 0xff, 0xc0, 0xc1, 0xf8,
	0x08, 0x89, 0x45, 0x9c, 0x8b, 0x4d, 0x98, 0x41
};
static constexpr uint8_t kCdScalePrepPatch[13] = {
	0xe8, 0x50, 0x10, 0x07, 0x00, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
	0x90
};
static constexpr uint8_t kCdScaleFastPatch[25] = {
	0xe8, 0x4e, 0x10, 0x07, 0x00, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
	0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
	0x90
};
static constexpr uint8_t kCdScaleRectPatch[5] = {
	0xe9, 0x35, 0x0f, 0x07, 0x00
};

// CoreGraphics __TEXT offset (Build 25G429):
//   Page W (0x0d2000): CoreGraphics::CGRegionCreateByScalingRegion
//   Identical 8.8 fixed-point truncation bug used by SkyLight CGSWindowFlushRegion,
//   CGXInvalidateWindowRegion, WSFlushWindowList, _CGXFlushSurfaceInline, and
//   _XScrollWindowRegionInline.
//   Fix: in-place 64-bit K=18 fixed-point (using existing 262144.0 at 0x8b7680,
//   round-to-nearest cvtsd2si, eps=0x400 / 0x3fc00) on single 4KB page 0xd2000.
static constexpr size_t kCgScalePrepPatOff    = 0xce0;
static constexpr size_t kCgScalePrepPatchOff  = 0xce2;
static constexpr size_t kCgScaleFastPatchOff  = 0xd00;
static constexpr size_t kCgScaleSpillPatchOff = 0xd9a;
static constexpr size_t kCgScaleLoopPatOff    = 0xe2d;
static constexpr size_t kCgScaleLoopPatchOff  = 0xe35;
static constexpr uint8_t kCgScalePrepPat[32] = {
	0x74, 0x76, 0xf2, 0x0f, 0x59, 0x05, 0x3e, 0x52, 0x7e, 0x00, 0xf2, 0x44,
	0x0f, 0x2c, 0xf8, 0x4c, 0x89, 0xf7, 0xe8, 0xa5, 0x86, 0xf4, 0xff, 0x83,
	0xf8, 0x05, 0x0f, 0x85, 0x9a, 0x00, 0x00, 0x00
};
static constexpr uint8_t kCgScaleLoopPat[32] = {
	0x85, 0xc0, 0x0f, 0x84, 0xfb, 0x00, 0x00, 0x00, 0x44, 0x8b, 0x65, 0x90,
	0x8b, 0x45, 0x84, 0x44, 0x0f, 0xaf, 0xe0, 0x41, 0xff, 0xc4, 0x41, 0xc1,
	0xfc, 0x08, 0x44, 0x89, 0x65, 0x90, 0x44, 0x8b
};
static constexpr uint8_t kCgScalePrepPatch[13] = {
	0xf2, 0x0f, 0x59, 0x05, 0x96, 0x49, 0x7e, 0x00, 0xf2, 0x4c, 0x0f, 0x2d,
	0xf8
};
static constexpr uint8_t kCgScaleFastPatch[25] = {
	0x49, 0x63, 0x5e, 0x08, 0x49, 0x0f, 0xaf, 0xdf, 0x48, 0xc1, 0xfb, 0x12,
	0x49, 0x63, 0x46, 0x0c, 0x4c, 0x0f, 0xaf, 0xf8, 0x49, 0xc1, 0xff, 0x12,
	0x90
};
static constexpr uint8_t kCgScaleSpillPatch[4] = {
	0x4c, 0x89, 0x7d, 0x80
};
static constexpr uint8_t kCgScaleLoopPatch[79] = {
	0x48, 0x8b, 0x45, 0x80, 0xb9, 0x00, 0x04, 0x00, 0x00, 0x4c, 0x63, 0x65,
	0x90, 0x4c, 0x0f, 0xaf, 0xe0, 0x49, 0x01, 0xcc, 0x49, 0xc1, 0xfc, 0x12,
	0x4c, 0x63, 0x7d, 0x94, 0x4c, 0x0f, 0xaf, 0xf8, 0x49, 0x01, 0xcf, 0x49,
	0xc1, 0xff, 0x12, 0xb9, 0x00, 0xfc, 0x03, 0x00, 0x48, 0x63, 0x5d, 0x98,
	0x48, 0x0f, 0xaf, 0xd8, 0x48, 0x01, 0xcb, 0x48, 0xc1, 0xfb, 0x12, 0x4c,
	0x63, 0x6d, 0x9c, 0x4c, 0x0f, 0xaf, 0xe8, 0x49, 0x01, 0xcd, 0x49, 0xc1,
	0xfd, 0x12, 0x90, 0x90, 0x90, 0x90, 0x90
};

// AppKit __TEXT offsets (Build 25G429):
//   Page X (0x0fb000): -[NSWindow _nsib_usesPointIntegralizationForLayout] (+0x124)
//   Page Y (0x0a8000): -[NSView   _nsib_usesPointIntegralizationForLayout] (+0x044)
//   With Page R alone, NSView integralization ran at 1.0x while NSWindow
//   _convertRectTo/FromIntegralizationSpace: and NSView _effectiveBackingScaleFactorForLayout
//   still scaled by 1.333x/1.429x, growing AutoLayout windows by +1pt, shifting titlebars
//   upward, and crashing NSISEngine (e.g. Wallpaper.appex). Returning YES from both methods
//   makes all four AppKit AutoLayout callers 100% consistent in 1.0pt layout space while
//   keeping native fractional backingScaleFactor for rendering.
static constexpr size_t kAkWinPtIntegPatOff    = 0x124;
static constexpr size_t kAkWinPtIntegPatchOff  = 0x128;
static constexpr size_t kAkViewPtIntegPatOff   = 0x044;
static constexpr size_t kAkViewPtIntegPatchOff = 0x048;
static constexpr uint8_t kAkWinPtIntegPat[30] = {
	0x55, 0x48, 0x89, 0xe5, 0x48, 0x8b, 0x05, 0x71, 0xbf, 0xca, 0x3c, 0x48,
	0x8b, 0x04, 0x07, 0x0f, 0xb6, 0x80, 0x00, 0x01, 0x00, 0x00, 0xc1, 0xe8,
	0x05, 0x83, 0xe0, 0x01, 0x5d, 0xc3
};
static constexpr uint8_t kAkViewPtIntegPat[23] = {
	0x55, 0x48, 0x89, 0xe5, 0x48, 0x8b, 0x05, 0xc1, 0xeb, 0xcf, 0x3c, 0x0f,
	0xb6, 0x04, 0x07, 0xc1, 0xe8, 0x02, 0x83, 0xe0, 0x01, 0x5d, 0xc3
};
// Page X (+0x128..+0x142, 27B): return YES + dynamic titlebar_h helper (+0x12f: max(0.0, frame.h - cr.h))
static constexpr uint8_t kAkWinPtIntegPatch[27] = {
	0xb8, 0x01, 0x00, 0x00, 0x00, 0x5d, 0xc3, 0xf2, 0x41, 0x0f, 0x10, 0x4e,
	0x18, 0xf2, 0x0f, 0x5c, 0x4c, 0x24, 0x40, 0x0f, 0x57, 0xff, 0xf2, 0x0f,
	0x5f, 0xcf, 0xc3
};
// Page Y (+0x048..+0x05a, 19B): return YES + universal Chromium/Electron/CEF/QtWebEngine detector (+0x04f)
static constexpr uint8_t kAkViewPtIntegPatch[19] = {
	0xb8, 0x01, 0x00, 0x00, 0x00, 0x5d, 0xc3, 0x48, 0x8d, 0x3d, 0x70, 0x7e,
	0x41, 0x00, 0xe9, 0xad, 0x90, 0x23, 0x01
};

// Page Y (0x0a8000, macOS 26.7.4 / 26.7.5 — Builds 25G429 & 25G450):
//   -[NSView _crackPoint:] (+0x47f, +0x4f0) and -[NSView _crackRect:] (+0x828, +0x90c).
//   Redirect convert{Point,Rect}{To,From}Backing: selref loads to
//   _convert{Point,Rect}{To,From}IntegralizationSpace: (1.0 pt grid, identical ABI) so
//   NSClipView frame/bounds cracking agrees with Page Z5 backingAlignedRect:options:
//   and prevents infinite sizeToFit recursion (stack overflow) during Finder inline rename.
static constexpr size_t kAkCrackPtToOff    = 0x47f;
static constexpr size_t kAkCrackPtFromOff  = 0x4f0;
static constexpr size_t kAkCrackRectToOff  = 0x828;
static constexpr size_t kAkCrackRectFromOff = 0x90c;
static constexpr uint8_t kAkCrackPtToPat[16] = {
	0x48, 0x8b, 0x35, 0x0a, 0x7b, 0xab, 0x39, 0xf2,
	0x0f, 0x10, 0x02, 0xf2, 0x0f, 0x10, 0x4a, 0x08
};
static constexpr uint8_t kAkCrackPtFromPat[16] = {
	0x48, 0x8b, 0x35, 0xa1, 0x7a, 0xab, 0x39, 0x66,
	0x0f, 0x28, 0xc8, 0x66, 0x0f, 0x15, 0xc8, 0x48
};
static constexpr uint8_t kAkCrackRectToPat[16] = {
	0x48, 0x8b, 0x15, 0x09, 0x6a, 0xab, 0x39, 0x41,
	0x0f, 0x10, 0x06, 0x41, 0x0f, 0x10, 0x4e, 0x10
};
static constexpr uint8_t kAkCrackRectFromPat[16] = {
	0x48, 0x8b, 0x15, 0x2d, 0x69, 0xab, 0x39, 0x66,
	0x0f, 0x28, 0x45, 0xa0, 0x66, 0x0f, 0x28, 0x4d
};
static constexpr uint8_t kAkCrackPtToDisp[4]    = {0xba, 0xf9, 0xac, 0x39};
static constexpr uint8_t kAkCrackPtFromDisp[4]  = {0x69, 0xf8, 0xac, 0x39};
static constexpr uint8_t kAkCrackRectToDisp[4]  = {0x79, 0xf4, 0xac, 0x39};
static constexpr uint8_t kAkCrackRectFromDisp[4] = {0xd5, 0xf3, 0xac, 0x39};

// AppKit __TEXT offsets (Build 25G429):
//   Pages Z1 (0x088000: -[NSWindow _setFrameCommon:display:fromServer:]) and
//   Z2 (0x050000: -[NSWindow _initContent:styleMask:backing:defer:contentView:])
//   with shared titlebar-aware helpers hosted in dead space of already-wired Pages S, U, X.
//   Chromium / Electron on macOS deadlocks waiting for its first Viz compositor frame
//   (leaving Chrome OAuth popups invisible at alpha=0.00 or Electron windows solid black)
//   whenever contentView round(dim * scale) != ceil(dim * scale).
//   Page Z2 hooks _initContent: at +0xe31 (before frameRectForContentRect: and contentView
//   creation) and snaps contentRect (-0x50(%rbp)) directly so window.frame and contentView.frame
//   are 100% synchronized from birth; Page Z1 handles subsequent setFrame: calls with
//   titlebar-aware height snapping (32 pt for Titled && !FullSize, else 0 pt).
//   Gated strictly to [window isKindOfClass:objc_lookUpClass("NativeWidgetMacNSWindow")]
//   so native AppKit / ViewBridge windows (including System Settings auth sheets) are untouched.
static constexpr size_t kAkSetFramePatOff    = 0x254;
static constexpr size_t kAkSetFramePatchOff  = 0x269;
static constexpr size_t kAkInitFramePatOff   = 0xe20;
static constexpr size_t kAkInitFramePatchOff = 0xe31;
static constexpr uint8_t kAkSetFramePat[32] = {
	0x49, 0x89, 0xfd, 0x4c, 0x8d, 0x75, 0x10, 0x48, 0x8b, 0x05, 0xa6, 0xb4,
	0x23, 0x39, 0x48, 0x8b, 0x00, 0x48, 0x89, 0x45, 0xd0, 0xe8, 0x90, 0xd3,
	0x12, 0x01, 0x48, 0x89, 0xc3, 0x48, 0x89, 0xc7
};
static constexpr uint8_t kAkInitFramePat[32] = {
	0xde, 0x48, 0x8b, 0x15, 0x28, 0x52, 0xb0, 0x39, 0x48, 0x8d, 0x7d, 0xb0,
	0xe8, 0xfb, 0x02, 0x29, 0x01, 0x4c, 0x89, 0xf7, 0xe8, 0xf9, 0x02, 0x29,
	0x01, 0x48, 0x8b, 0x35, 0x90, 0x01, 0xb1, 0x39
};
static constexpr uint8_t kAkSetFramePatch[5] = {
	0xe8, 0x36, 0x58, 0x2d, 0x00
};
static constexpr uint8_t kAkInitFramePatch[8] = {
	0xe8, 0xc0, 0xcc, 0x30, 0x00, 0x90, 0x90, 0x90
};

// Z8, 25G429 x86_64. NSWindow _validFrameForFrame:resizedFromEdge:
// Chromium sends the proposed size to the compositor in windowWillResize,
// before _setFrameCommon. Use the same class and scale checks as Z1.
// Save the NSRect at rbp-0x60, pass window in r13 and its copy in r14
// to the existing Page S wrapper. Validate the new size through AppKit,
// then adjust from the original rectangle to keep the opposite edge fixed.
// Preserve the original prologue, delegate tail and unwind boundaries.
static constexpr uint8_t kLiveResizeOriginal[] = {
	0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
	0x53, 0x48, 0x83, 0xec, 0x58, 0x49, 0x89, 0xcf, 0x49, 0x89, 0xf6, 0x48,
	0x89, 0xfb, 0x0f, 0x28, 0x45, 0x10, 0x0f, 0x28, 0x4d, 0x20, 0x0f, 0x11,
	0x4f, 0x10, 0x0f, 0x11, 0x07, 0x0f, 0x28, 0x45, 0x20, 0x48, 0x8d, 0x55,
	0xc0, 0x0f, 0x29, 0x02, 0x48, 0x8b, 0x35, 0xae, 0xe5, 0x97, 0x38, 0x4c,
	0x89, 0xf7, 0x31, 0xc9, 0xff, 0x15, 0x1b, 0x2a, 0x0e, 0x38, 0x84, 0xc0,
	0x75, 0x29, 0x48, 0x8d, 0x45, 0x10, 0xf2, 0x0f, 0x10, 0x45, 0xc0, 0xf2,
	0x0f, 0x10, 0x4d, 0xc8, 0x0f, 0x10, 0x10, 0x0f, 0x10, 0x58, 0x10, 0x0f,
	0x11, 0x5c, 0x24, 0x10, 0x0f, 0x11, 0x14, 0x24, 0x48, 0x89, 0xdf, 0x4c,
	0x89, 0xfe, 0xe8, 0xe9, 0xba, 0x1a, 0xff, 0x48, 0x8b, 0x35, 0xef, 0xce,
	0x9a, 0x38, 0x4c, 0x89, 0xf7, 0xff, 0x15, 0xde, 0x29, 0x0e, 0x38, 0x48,
	0x85, 0xc0, 0x74, 0x4f, 0x49, 0x89, 0xc7, 0x4c, 0x8b, 0x25, 0xa7, 0xf5,
	0x9b, 0x38, 0x48, 0x89, 0xc7, 0x4c, 0x89, 0xe6, 0xe8, 0xf8, 0x94, 0x10,
	0x00, 0x84, 0xc0, 0x74, 0x36, 0x0f, 0x10, 0x03, 0x0f, 0x10, 0x4b, 0x10,
	0x0f, 0x11, 0x4c, 0x24, 0x10, 0x0f, 0x11, 0x04, 0x24, 0x4c, 0x8d, 0x6d,
	0xa0, 0x4c, 0x89, 0xef, 0x4c, 0x89, 0xfe, 0x4c, 0x89, 0xe2, 0x4c, 0x89,
	0xf1, 0xe8, 0xb7, 0x94, 0x10, 0x00, 0x41, 0x0f, 0x10, 0x45, 0x00, 0x41,
	0x0f, 0x10, 0x4d, 0x10, 0x0f, 0x11, 0x4b, 0x10, 0x0f, 0x11, 0x03, 0x48,
	0x89, 0xd8, 0x48, 0x83, 0xc4, 0x58, 0x5b, 0x41, 0x5c, 0x41, 0x5d, 0x41,
	0x5e, 0x41, 0x5f, 0x5d, 0xc3,
};
static constexpr uint8_t kLiveResizePatch[] = {
	0x49, 0x89, 0xf5, 0x48, 0x89, 0xfb, 0x4c, 0x8d, 0x75, 0xa0, 0x0f, 0x28,
	0x45, 0x10, 0x0f, 0x28, 0x4d, 0x20, 0x0f, 0x29, 0x45, 0xa0, 0x0f, 0x29,
	0x4d, 0xb0, 0xe8, 0xc2, 0x5e, 0x18, 0xff, 0x4d, 0x89, 0xee, 0x48, 0x8d,
	0x55, 0xb0, 0x48, 0x8b, 0x35, 0xa8, 0xe5, 0x97, 0x38, 0x4c, 0x89, 0xf7,
	0x31, 0xc9, 0xff, 0x15, 0x15, 0x2a, 0x0e, 0x38, 0xf2, 0x0f, 0x10, 0x45,
	0xb0, 0xf2, 0x0f, 0x10, 0x4d, 0xb8, 0x48, 0x8d, 0x75, 0x10, 0x48, 0x89,
	0xe7, 0x6a, 0x04, 0x59, 0xf3, 0x48, 0xa5, 0x48, 0x89, 0xdf, 0x4c, 0x89,
	0xfe, 0xe8, 0xee, 0xba, 0x1a, 0xff, 0x90, 0x90, 0x90, 0x90, 0x90,
};
static_assert(0xbc3 + sizeof(kLiveResizePatch) == 0xc22, "Z8 range");

// AppKit __TEXT offset (Build 25G429):
//   Page Z5 (0xdbd000, shares 64KB chunk 0xdb0000 with Page R): NSViewAlignRect (+0xfc2, 2B)
//   -[NSView backingAlignedRect:options:] calls NSViewAlignRect(..., forIntegralization=0),
//   which aligned views onto the fractional 1/scale grid (e.g. 0.75 pt at 1.333x -> 14.25 pt
//   traffic lights & 99.75 pt table rows), fighting AutoLayout's 1.0 pt grid (Pages R/S/U/X/Y)
//   in an infinite _postWindowNeedsLayout loop (crashing Finder) and leaving 1px partial-redraw
//   line artifacts on AppKit controls/hover/Photos.
//   Fix: pass forIntegralization=1 (movl %ecx,%edx [89 ca] -> movb $1,%dl [b2 01]) to
//   NSViewGetTransformToBacking while keeping convert*To/FromBacking & _backingTransform at 0.
static constexpr size_t kAkViewAlignPatOff   = 0xfb0;
static constexpr size_t kAkViewAlignPatchOff = 0xfc2;
static constexpr uint8_t kAkViewAlignPat[32] = {
	0x49, 0x0f, 0xba, 0xee, 0x3e, 0x84, 0xc9, 0x4c, 0x0f, 0x44, 0xf2, 0x4c,
	0x8d, 0x65, 0xa8, 0x4c, 0x89, 0xe7, 0x89, 0xca, 0xe8, 0xd7, 0x05, 0x00,
	0x00, 0x41, 0x0f, 0x10, 0x04, 0x24, 0x41, 0x0f
};
static constexpr uint8_t kAkViewAlignPatch[2] = { 0xb2, 0x01 };

// AppKit __TEXT offset (Build 25G429 & 25G450):
//   Page Z14 (0xf33000): NSBaselineOffsetsCenteringText (+0x241; patch at +0x2a7, 8B)
//   -[NSSwitch _baselineOffsetsAtSize:] calls NSBaselineOffsetsCenteringText(view, font, rect),
//   which passed local (0, baselineY, 0, 0) through -[NSView backingAlignedRect:options:].
//   Because backingAlignedRect transforms into window coordinates (inWin.y + baselineY), aligns
//   to the 1.0 pt grid (Page Z5), and transforms back, every SwiftUI PlatformSwitch positioned
//   on SwiftUI's 1/scale grid returned a different baseline offset on every scroll frame as
//   inWin.y changed, dirtying RootGeometry and forcing a full StackLayout.explicitAlignment
//   re-layout storm (~100% CPU / ~10 FPS) while scrolling System Settings on fractional scales.
//   Fix: round baselineY (%xmm1) locally to 1.0 pt via `roundsd $0x8, %xmm1, %xmm1; jmp +0x2e6`
//   (matching 1.0x integral baseline alignment while staying 100% scroll-invariant and RIP-free).
//   Dead space (+0x2af..+0x2e2, 52B) hosts the per-window Chromium/Electron filter called by
//   Page S (+0x35daa8 for Z1/Z8 with %r13=self, +0x35daf7 for Z2 with %r14=self): checks
//   objc_lookUpClass("RenderWidgetHostViewCocoa") and class_getName(objc_opt_class(self)),
//   excluding ViewBridge *.ViewBridge.rendezvous sheets (fixes NSSavePanel overwrite confirmation
//   alert assertion on line 6067 of NSRemoteView.m) and AppKit NS*/_NS* system panels while
//   keeping Chrome, Electron, CEF (incl. exact "NSWindow"), and QtWebEngine windows snapped.
static constexpr size_t kAkBaselinePreOff    = 0x298;
static constexpr size_t kAkBaselineMidOff    = 0x2ae;
static constexpr size_t kAkBaselineEpiOff    = 0x2da;
static constexpr size_t kAkBaselinePatchOff  = 0x2a5;
static constexpr uint8_t kAkBaselinePrePat[16] = {
	0xc8, 0x66, 0x0f, 0x57, 0xc0, 0x66, 0x0f, 0x11,
	0x45, 0xd0, 0x48, 0x85, 0xdb, 0x74, 0x3b, 0x48
};
static constexpr uint8_t kAkBaselineMidPat[40] = {
	0x66, 0x0f, 0x10, 0x45, 0xc0, 0x0f, 0x10, 0x4d,
	0xd0, 0x0f, 0x11, 0x4c, 0x24, 0x10, 0x66, 0x0f,
	0x11, 0x04, 0x24, 0x4c, 0x8d, 0x75, 0xa0, 0x48,
	0xb9, 0x00, 0x00, 0x0f, 0x00, 0x00, 0x00, 0x00,
	0x40, 0x4c, 0x89, 0xf7, 0x48, 0x89, 0xde, 0xe8
};
static constexpr uint8_t kAkBaselineEpiPat[30] = {
	0xf2, 0x41, 0x0f, 0x10, 0x4e, 0x08, 0xeb, 0x04,
	0x66, 0x0f, 0x57, 0xc9, 0xf2, 0x0f, 0x10, 0x45,
	0xe8, 0xf2, 0x0f, 0x5c, 0xc1, 0x48, 0x83, 0xc4,
	0x70, 0x5b, 0x41, 0x5e, 0x5d, 0xc3
};
static constexpr uint8_t kAkBaselinePatch[65] = {
	0x74, 0x3c, 0x66, 0x0f, 0x3a, 0x0b, 0xc9, 0x08, 0xeb, 0x37, 0x4c, 0x89,
	0xef, 0xeb, 0x03, 0x4c, 0x89, 0xf7, 0x57, 0xe8, 0x92, 0x4d, 0x17, 0xff,
	0x5f, 0x48, 0x85, 0xc0, 0x74, 0x1a, 0x50, 0xe8, 0x69, 0xde, 0x3a, 0x00,
	0x48, 0x97, 0xe8, 0xc2, 0xd8, 0x3a, 0x00, 0x59, 0x80, 0x38, 0x5f, 0x74,
	0x08, 0x66, 0x81, 0x38, 0x4e, 0x53, 0x74, 0x01, 0xc3, 0xe9, 0xd3, 0xcb,
	0x58, 0xff, 0x0f, 0x57, 0xc9
};

// SkyLight __TEXT offsets (Build 25G429):
//   Page Z3 (0x264000): ___MetalCompositeLayer_block_invoke (+0xae5 & +0xdf8)
//   1) +0xae5: passes flags=1 (outward floor/ceil) to WSWindowTransformCreateTransformedRegion
//      -> CoreGraphics::CGRegionCreateByTransformingRegion, causing CARenderOGLSetUpdateRegion
//      to overdraw 1px outside CopyForward (Page V) & MetalBacking (Pages N/O/P) on ~50% of
//      every dirty edge, double-blending translucent Liquid Glass (LenSMC) & drop shadows
//      (Finder/Dock 1px lines). Fix: pass flags=2 (exact round-before-translate on Page Z6).
//   2) +0xdf8: truncates destination offset (x_px, dest_h - y_bottom*scale) with cvttss2si
//      before CARenderOGLSetDestinationOffset. Fix: cvttss2si (0x2c) -> cvtss2si (0x2d).
static constexpr size_t kSlMclRgnPatOff    = 0xad3;
static constexpr size_t kSlMclRgnDelta     = 18; // 0x01 -> 0x02 at +0xae5
static constexpr uint8_t kSlMclRgnPat[32] = {
	0x0f, 0x11, 0x54, 0x24, 0x20, 0x0f, 0x11, 0x4c, 0x24, 0x10, 0x0f, 0x11,
	0x04, 0x24, 0x4c, 0x89, 0xe7, 0xbe, 0x01, 0x00, 0x00, 0x00, 0xe8, 0xac,
	0x36, 0xf9, 0xff, 0x48, 0x89, 0x85, 0x90, 0xfc
};
static constexpr size_t kSlMclOffsetPatOff = 0xde9;
static constexpr size_t kSlMclOffsetDeltaX = 17; // 0x2c -> 0x2d at +0xdfa
static constexpr size_t kSlMclOffsetDeltaY = 21; // 0x2c -> 0x2d at +0xdfe
static constexpr uint8_t kSlMclOffsetPat[32] = {
	0xf2, 0x0f, 0x59, 0xca, 0xf2, 0x0f, 0x5c, 0xd9, 0x0f, 0x57, 0xc9, 0xf2,
	0x0f, 0x5a, 0xcb, 0xf3, 0x0f, 0x2c, 0xf0, 0xf3, 0x0f, 0x2c, 0xd1, 0x4c,
	0x8b, 0xa5, 0x70, 0xfc, 0xff, 0xff, 0x4c, 0x89
};

// CoreGraphics __TEXT offset (Build 25G429):
//   Page Z6 (0x08b000): CoreGraphics::CGRegionCreateByTransformingRegion (+0xd27 & +0xe9c)
//   Adds flags==2 exact round-before-translate mode (roundpd $8 on coord*scale & tx/ty before
//   adding) so ox + transformed_local_update_region == round(screen_coord * scale) with
//   0/1,600,000 edge mismatches across all fractional scales, while keeping flags==0 (inward)
//   and flags==1 (outward) 100% bit-identical to stock Apple behavior.
static constexpr size_t kCgXformFastPatOff    = 0xd1b;
static constexpr size_t kCgXformFastPatchOff  = 0xd27;
static constexpr size_t kCgXformRoundPatOff   = 0xe94;
static constexpr size_t kCgXformRoundPatchOff = 0xe9c;
static constexpr uint8_t kCgXformFastPat[32] = {
	0x0f, 0x57, 0xdb, 0xf2, 0x0f, 0x2a, 0xd9, 0x45, 0x84, 0xdb, 0x74, 0x54,
	0xf2, 0x41, 0x0f, 0x58, 0xea, 0x0f, 0x57, 0xc0, 0xf2, 0x0f, 0x2a, 0xc2,
	0xf2, 0x41, 0x0f, 0x59, 0xc3, 0xf2, 0x41, 0x0f
};
static constexpr uint8_t kCgXformFastPatch[84] = {
	0xf2, 0x0f, 0x2a, 0xc2, 0xf2, 0x41, 0x0f, 0x59, 0xc3, 0xf2, 0x41, 0x0f,
	0x59, 0xdd, 0xf2, 0x0f, 0x2a, 0xd0, 0xf2, 0x41, 0x0f, 0x59, 0xd5, 0x66,
	0x0f, 0x14, 0xeb, 0x66, 0x0f, 0x14, 0xc2, 0x66, 0x41, 0x0f, 0x28, 0xd2,
	0x66, 0x41, 0x0f, 0x14, 0xd1, 0x41, 0x83, 0xf9, 0x02, 0x75, 0x12, 0x66,
	0x0f, 0x3a, 0x09, 0xed, 0x08, 0x66, 0x0f, 0x3a, 0x09, 0xc0, 0x08, 0x66,
	0x0f, 0x3a, 0x09, 0xd2, 0x08, 0x66, 0x0f, 0x58, 0xea, 0x66, 0x0f, 0x58,
	0xc2, 0xe9, 0x97, 0x01, 0x00, 0x00, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90
};
static constexpr uint8_t kCgXformRoundPat[32] = {
	0x66, 0x0f, 0x28, 0xd8, 0x66, 0x0f, 0x28, 0xc2, 0x41, 0x83, 0xf9, 0x01,
	0x75, 0x31, 0xf2, 0x41, 0x0f, 0x58, 0xce, 0x66, 0x0f, 0x3a, 0x0b, 0xc9,
	0x09, 0xf2, 0x41, 0x0f, 0x58, 0xef, 0x0f, 0x57
};
static constexpr uint8_t kCgXformRoundPatch[128] = {
	0x66, 0x0f, 0x14, 0xcb, 0x66, 0x0f, 0x14, 0xe8, 0x41, 0x83, 0xf9, 0x02,
	0x74, 0x3a, 0xf2, 0x41, 0x0f, 0x12, 0xd6, 0xf2, 0x41, 0x0f, 0x12, 0xdf,
	0x41, 0x83, 0xf9, 0x01, 0x75, 0x16, 0x66, 0x0f, 0x58, 0xca, 0x66, 0x0f,
	0x3a, 0x09, 0xc9, 0x09, 0x66, 0x0f, 0x58, 0xeb, 0x66, 0x0f, 0x3a, 0x09,
	0xed, 0x0a, 0xeb, 0x14, 0x66, 0x0f, 0x58, 0xcb, 0x66, 0x0f, 0x3a, 0x09,
	0xc9, 0x0a, 0x66, 0x0f, 0x58, 0xea, 0x66, 0x0f, 0x3a, 0x09, 0xed, 0x09,
	0xf2, 0x0f, 0xe6, 0xc9, 0xf2, 0x0f, 0xe6, 0xed, 0x66, 0x0f, 0x7e, 0xce,
	0x66, 0x0f, 0x7e, 0xe9, 0x39, 0xce, 0x7d, 0x7c, 0x66, 0x0f, 0x3a, 0x16,
	0xca, 0x01, 0x66, 0x41, 0x0f, 0x3a, 0x16, 0xe8, 0x01, 0x44, 0x39, 0xc2,
	0x7d, 0x6a, 0xeb, 0x10, 0x66, 0x0f, 0x28, 0xcd, 0x66, 0x0f, 0x5d, 0xc8,
	0x66, 0x0f, 0x5f, 0xe8, 0xeb, 0x8a, 0x90, 0x90
};

// AppKit __TEXT offset (Build 25G429):
//   Page Z7 (0x53c000): NSScrollPocket full-span coverage test (+0x555, +0x56c, +0x581..+0x59f)
//   SwiftUICore aligns ListCoreScrollView to the fractional 1/scale grid (e.g. 140.25 pt at 1.333x)
//   while AppKit aligns sidebar/toolbar pocket elements (SearchField / NSToolbarView) to 1.0 pt
//   (140.0 pt). For top/bottom pockets (-0xb4 == 0), NSScrollPocket expands element rects by dx=-5.0
//   (loaded at +0x551 from ak+0x13e1bc0), producing [0.0, 140.0] which fails <= 140.25 by 0.25 pt
//   and drops System Settings' "Hledat" search bar and Finder's toolbar pocket from PocketMask blur.
//   Fix: load -8.0 (ak+0x13e15d0, RIP disp 0xea5077) at +0x555 for +3.0 pt span tolerance on BOTH
//   top/bottom (dx) and left/right (dy) pockets, plus -1.0 cross-axis tolerance at +0x586.
static constexpr size_t kAkPocketSpanPatOff    = 0x551;
static constexpr size_t kAkPocketSpanDispOff   = 0x555; // 67 56 ea 00 (-5.0) -> 77 50 ea 00 (-8.0)
static constexpr size_t kAkPocketSpanJmpOff    = 0x56c;
static constexpr size_t kAkPocketSpanTailOff   = 0x581;
static constexpr uint8_t kAkPocketSpanDispPatch[4] = { 0x77, 0x50, 0xea, 0x00 };
static constexpr uint8_t kAkPocketSpanPat[32] = {
	0xf2, 0x0f, 0x10, 0x05, 0x67, 0x56, 0xea, 0x00, 0x80, 0xbd, 0x4c, 0xff,
	0xff, 0xff, 0x00, 0x75, 0x1f, 0x66, 0x0f, 0x57, 0xc9, 0xf2, 0x0f, 0x11,
	0x4d, 0xc0, 0xeb, 0x1c, 0x4c, 0x89, 0xf7, 0xe8
};
static constexpr uint8_t kAkPocketSpanTailPat[24] = {
	0xf2, 0x0f, 0x11, 0x45, 0xc0, 0x0f, 0x57, 0xc0, 0x4c, 0x8b, 0xa5, 0xd0,
	0xfd, 0xff, 0xff, 0x49, 0x83, 0xc6, 0x30, 0xf2, 0x0f, 0x11, 0x45, 0x88
};
static constexpr uint8_t kAkPocketSpanTailPatch[31] = {
	0xf2, 0x0f, 0x11, 0x45, 0xc0, 0xf2, 0x0f, 0x10, 0x05, 0xda, 0x52, 0xea,
	0x00, 0x4c, 0x8b, 0xa5, 0xd0, 0xfd, 0xff, 0xff, 0x49, 0x83, 0xc6, 0x30,
	0xf2, 0x0f, 0x11, 0x45, 0x88, 0x66, 0x90
};

// Z9, AppKit NSScrollPocket on 25G429. An element starting 32 points
// from the edge enters the detached path and loses 15 points of mask
// coverage. Include the search row in the edge band at all backing scales.
// +0x53bde8 addsd xmm0, [rip+disp32], constant -32.0 -> -80.0.
// Change only this reference, leaving both shared constants untouched.
static constexpr uint8_t kPocketDepthPattern[] = {
	0x44, 0x89, 0xad, 0x4c, 0xff, 0xff, 0xff, 0x48, 0x8d, 0x05, 0x84, 0x3e,
	0xe9, 0x00, 0x4a, 0x8b, 0x3c, 0xe0, 0xf2, 0x0f, 0x58, 0x05, 0xe8, 0x64,
	0xea, 0x00, 0xf2, 0x0f, 0x10, 0x8d, 0x60, 0xff, 0xff, 0xff, 0xf2, 0x0f,
	0x10, 0x55, 0xc8, 0xf2, 0x0f, 0x10, 0x9d, 0x30, 0xff, 0xff, 0xff, 0xf2,
};
static constexpr uint8_t kPocketDepthDisp[] = {
	0x88, 0x6e, 0xea, 0x00,
};
static_assert(0xdd6 + 18 + 4 == 0xdec, "Z9 displacement");

// CoreUI on 25G429. Legacy checkbox artwork is 36px at 2x.
// When CoreUI centers it unscaled in a smaller fractional backing
// store, the edges are clipped. Match the four return sites in order
// before constraining the artwork to the destination. Other callers
// keep the original positioning calculation. See tests/checkbox30.s.
static constexpr uint8_t kCheckOriginal[] = {
	0x66, 0x0f, 0x29, 0x85, 0x60, 0xff, 0xff, 0xff, 0x4c, 0x8d, 0x7d, 0x10,
	0x41, 0x0f, 0x10, 0x47, 0x10, 0x0f, 0x29, 0x85, 0x50, 0xff, 0xff, 0xff,
	0x66, 0x41, 0x0f, 0x10, 0x07, 0x66, 0x41, 0x0f, 0x10, 0x4f, 0x10, 0x66,
	0x0f, 0x11, 0x4c, 0x24, 0x10, 0x66, 0x0f, 0x11, 0x04, 0x24, 0xe8, 0xc0,
	0xb9, 0x10, 0x00, 0x84, 0xc0, 0x48, 0x8b, 0x5d, 0xc0, 0x4c, 0x8b, 0x65,
	0xa8, 0x44, 0x8b, 0x75, 0xbc, 0x0f, 0x85, 0x8e, 0xfe, 0xff, 0xff, 0x66,
	0x0f, 0x57, 0xc0, 0x66, 0x0f, 0x2e, 0x45, 0xc8, 0xb8, 0x14, 0x00, 0x00,
	0x00, 0x44, 0x0f, 0x47, 0xf0, 0x48, 0x8b, 0x35, 0x8b, 0xef, 0xa6, 0x33,
	0x4c, 0x89, 0xef, 0xff, 0x15, 0xd2, 0x70, 0xb5, 0x32, 0x41, 0x0f, 0x10,
	0x17, 0x0f, 0x29, 0x95, 0x70, 0xff, 0xff, 0xff, 0xf2, 0x0f, 0x11, 0x45,
	0x80, 0xf2, 0x0f, 0x11, 0x4d, 0x88, 0xf2, 0x0f, 0x12, 0x55, 0x90, 0x66,
	0x0f, 0x14, 0xc1, 0x66, 0x0f, 0x59, 0xc2, 0xf2, 0x0f, 0x12, 0x8d, 0x60,
	0xff, 0xff, 0xff, 0x66, 0x0f, 0x5e, 0xc1, 0x66, 0x0f, 0x28, 0x8d, 0x50,
	0xff, 0xff, 0xff, 0x66, 0x0f, 0x5c, 0xc8, 0x66, 0x0f, 0x59, 0x0d, 0x20,
	0x76, 0x11, 0x00, 0x66, 0x0f, 0x3a, 0x09, 0xc1, 0x09, 0x66, 0x0f, 0x58,
	0x85, 0x70, 0xff, 0xff, 0xff, 0x66, 0x0f, 0x29, 0x85, 0x70, 0xff, 0xff,
	0xff, 0x0f, 0x28, 0x85, 0x70, 0xff, 0xff, 0xff, 0x66, 0x0f, 0x28, 0x4d,
	0x80, 0x66, 0x0f, 0x11, 0x4c, 0x24, 0x10, 0x0f, 0x11, 0x04, 0x24,
};
static constexpr uint8_t kCheckSetup[] = {
	0xf2, 0x0f, 0x11, 0x45, 0x88, 0x0f, 0x28, 0x45, 0x10, 0x0f, 0x28, 0x4d,
	0x20, 0x0f, 0x29, 0x04, 0x24, 0x0f, 0x29, 0x4c, 0x24, 0x10, 0xeb, 0x16,
	0x68, 0x7e, 0x10, 0x00, 0xb3, 0x79, 0x10, 0x00, 0xb7, 0x7a, 0x10, 0x00,
	0x62, 0xf4, 0x01, 0x00, 0x00, 0x00, 0x10, 0x42, 0x90, 0x90,
};
static constexpr uint8_t kCheckGeometry[] = {
	0x0f, 0x16, 0xc1, 0x0f, 0x29, 0x44, 0x24, 0x10, 0xf2, 0x0f, 0x12, 0x55,
	0x90, 0x66, 0x0f, 0x59, 0xc2, 0xf2, 0x0f, 0x12, 0x4d, 0x88, 0x66, 0x0f,
	0x5e, 0xc1, 0x0f, 0x28, 0x4d, 0x20, 0x48, 0x8d, 0x05, 0x8a, 0xff, 0xff,
	0xff, 0x48, 0x89, 0xea, 0x6a, 0x04, 0x59, 0x48, 0x63, 0x30, 0x48, 0x01,
	0xc6, 0x48, 0x39, 0x72, 0x08, 0x75, 0x1c, 0x48, 0x8b, 0x12, 0x48, 0x83,
	0xc0, 0x04, 0xe2, 0xeb, 0xf3, 0x0f, 0x5a, 0x18, 0x66, 0x0f, 0x2e, 0xc3,
	0x75, 0x09, 0x66, 0x0f, 0x5d, 0xc1, 0x0f, 0x29, 0x44, 0x24, 0x10, 0x66,
	0x0f, 0x5c, 0xc8, 0x66, 0x0f, 0x59, 0x0d, 0x03, 0x76, 0x11, 0x00, 0x66,
	0x0f, 0x3a, 0x09, 0xc1, 0x09, 0x66, 0x0f, 0x58, 0x45, 0x10, 0x0f, 0x29,
	0x04, 0x24,
};
static_assert(sizeof(kCheckSetup) == 0x503 - 0x4d5, "checkbox setup");
static_assert(sizeof(kCheckGeometry) == 0x5ac - 0x53e, "checkbox geometry");
static_assert(sizeof(kCheckOriginal) == 0x5ac - 0x4d5, "checkbox signature");

// Z10, AppKit 25G429. NSWindowSectionController tests the two
// sidebar edges against xmm5. A SwiftUI list ending at 247.000014305
// misses the 247 pt edge and never registers the search accessory.
// At +0xeeb32b load 1/1024 pt from +0x13e2c60, then reuse the identical
// restore block at +0xeeb2be. Keep the vertical checks and strict flags.
static constexpr uint8_t kSectionMatchOriginal[] = {
	0xf2, 0x0f, 0x10, 0x2d, 0x82, 0x56, 0x4f, 0x00, 0x45, 0x31, 0xff, 0x66,
	0x0f, 0x28, 0x55, 0xa0, 0xf2, 0x0f, 0x10, 0x5d, 0xd0, 0x66, 0x0f, 0x28,
	0x65, 0xc0, 0x44, 0x8a, 0x65, 0xb8, 0xe9, 0x9f, 0x00, 0x00, 0x00, 0x44,
	0x8a, 0x65, 0xb8, 0x45, 0x84, 0xe4, 0x74, 0x5d, 0x4c, 0x89, 0xf7, 0x4c,
	0x89, 0xee, 0xff, 0x15, 0x22, 0xf3, 0x3c, 0x38, 0x66, 0x0f, 0x57, 0xed,
	0x66, 0x0f, 0x57, 0xc0, 0x48, 0x85, 0xc0, 0x74, 0x21, 0x48, 0x8b, 0x15,
	0x46, 0x35, 0xc7, 0x38, 0x48, 0x8d, 0x9d, 0x58, 0xff, 0xff, 0xff, 0x48,
	0x89, 0xdf, 0x48, 0x89, 0xc6, 0xe8, 0x18, 0x5e, 0x3f, 0x00, 0x66, 0x0f,
	0x57, 0xed, 0xf2, 0x0f, 0x10, 0x03, 0xf2, 0x0f, 0x10, 0x4d, 0x90, 0x66,
	0x0f, 0x2e, 0xc8, 0x66, 0x0f, 0x28, 0xc1, 0x76, 0x19, 0x45, 0x31, 0xff,
	0x66, 0x0f, 0x28, 0x55, 0xa0, 0xf2, 0x0f, 0x10, 0x5d, 0xd0, 0x66, 0x0f,
	0x28, 0x65, 0xc0, 0xeb, 0x3e, 0xf2, 0x0f, 0x10, 0x45, 0x90, 0xf2, 0x0f,
	0xc2, 0x45, 0x98, 0x04, 0x66, 0x49, 0x0f, 0x7e, 0xc7, 0x41, 0x83, 0xe7,
	0x01, 0x66, 0x0f, 0x28, 0x55, 0xa0, 0x66, 0x0f, 0x3a, 0x0b, 0xd2, 0x09,
	0xf2, 0x0f, 0x10, 0x5d, 0xd0, 0x66, 0x0f, 0x3a, 0x0b, 0xdb, 0x09, 0x66,
	0x0f, 0x28, 0x65, 0xc0, 0x66, 0x0f, 0x3a, 0x09, 0xe4, 0x09, 0x66, 0x0f,
	0x57, 0xed, 0x45, 0x84, 0xe4, 0x74, 0x66,
};
static constexpr uint8_t kSectionMatchPatch[] = {
	0xf2, 0x0f, 0x10, 0x2d, 0x2d, 0x79, 0x4f, 0x00, 0xeb, 0x89,
};
// On first layout the sidebar leading edge can differ by one backing
// pixel (0.8333 pt at 1.2x). Allow one point on 25G450 via +0x13e07b0.
// Preserve the strict path and the original vertical bounds checks.
static constexpr uint8_t kSectionMatch450[] = {
	0xf2, 0x0f, 0x10, 0x2d, 0x7d, 0x54, 0x4f, 0x00, 0xeb, 0x89,
};
static_assert(sizeof(kSectionMatch450) == sizeof(kSectionMatchPatch), "Z10 length");
static_assert(0x2b6 + sizeof(kSectionMatchOriginal) == 0x37d, "Z10 span");

// AppKit 25G450, NSProgressIndicatorLegacyVisualProvider updateLayer.
// CoreUI rasterizes the indicator before compositing. Round the maximum
// transform scale up for kCUIScaleKey, keeping the view frame unchanged.
// Two MOVAPS copies free two bytes for ROUNDSD. Both RIP loads retain
// their original targets, as do the NSNumber call and dictionary setter.
// Snap only the indicator layer size to whole points before setFrame:.
// Preserve the origin and use MOVUPS stores to fit ROUNDPD in place.
static constexpr uint8_t kProgressFrameOriginal[] = {
	0x48, 0x8b, 0x15, 0xc4, 0x29, 0x97, 0x38, 0x48, 0x8d, 0x7d, 0x80, 0x4c,
	0x89, 0xfe, 0xe8, 0x2c, 0xdc, 0x0f, 0x00, 0x48, 0x8b, 0x35, 0xc9, 0x2e,
	0x97, 0x38, 0x66, 0x0f, 0x10, 0x45, 0x80, 0x66, 0x0f, 0x10, 0x4d, 0x90,
	0x66, 0x0f, 0x11, 0x4c, 0x24, 0x10, 0x66, 0x0f, 0x11, 0x04, 0x24, 0x4c,
	0x89, 0xf7, 0xff, 0x15, 0xeb, 0x70, 0x0d, 0x38, 0x48, 0x89, 0xdf, 0xe8,
	0x7f, 0xf6, 0xf8, 0xfe,
};
static constexpr uint8_t kProgressFrame[] = {
	0x66, 0x0f, 0x10, 0x45, 0x80, 0x66, 0x0f, 0x3a, 0x09, 0x4d, 0x90, 0x08,
	0x0f, 0x11, 0x4c, 0x24, 0x10, 0x0f, 0x11, 0x04, 0x24,
};
static_assert(sizeof(kProgressFrame) == 0x51c - 0x507, "indicator frame");
static constexpr uint8_t kProgressOriginal[] = {
	0xf2, 0x0f, 0x10, 0x45, 0xb8, 0xf2, 0x0f, 0x10, 0x4d, 0xc0, 0xe8, 0xf3,
	0xd8, 0x0f, 0x00, 0x66, 0x0f, 0x28, 0xc8, 0x66, 0x0f, 0x28, 0xd0, 0x66,
	0x0f, 0x28, 0x85, 0x70, 0xff, 0xff, 0xff, 0xf2, 0x0f, 0x5f, 0xd0, 0xf2,
	0x0f, 0xc2, 0xc0, 0x03, 0x66, 0x0f, 0x38, 0x15, 0xd1, 0x48, 0x8b, 0x3d,
	0x04, 0x86, 0x0a, 0x38, 0x48, 0x8b, 0x35, 0x45, 0x26, 0x97, 0x38, 0x66,
	0x0f, 0x28, 0xc2, 0xff, 0x15, 0x23, 0x70, 0x0d, 0x38, 0x48, 0x89, 0xc7,
	0xe8, 0x79, 0xdb, 0x0f, 0x00, 0x49, 0x89, 0xc6, 0x48, 0x8b, 0x05, 0xc1,
	0x12, 0x0c, 0x38, 0x48, 0x8b, 0x08, 0x4c, 0x8b, 0x2d, 0xff, 0x3d, 0x97,
	0x38, 0x48, 0x8b, 0x7d, 0xd0, 0x4c, 0x89, 0xee, 0x4c, 0x89, 0xf2, 0xff,
	0x15, 0xf7, 0x6f, 0x0d, 0x38,
};
static constexpr uint8_t kProgressScale[] = {
	0x0f, 0x28, 0xc8, 0x0f, 0x28, 0xd0, 0x66, 0x0f, 0x28, 0x85, 0x70, 0xff,
	0xff, 0xff, 0xf2, 0x0f, 0x5f, 0xd0, 0xf2, 0x0f, 0xc2, 0xc0, 0x03, 0x66,
	0x0f, 0x38, 0x15, 0xd1, 0x48, 0x8b, 0x3d, 0x06, 0x86, 0x0a, 0x38, 0x48,
	0x8b, 0x35, 0x47, 0x26, 0x97, 0x38, 0x66, 0x0f, 0x3a, 0x0b, 0xc2, 0x02,
};
static_assert(sizeof(kProgressScale) == 0x5e7 - 0x5b7, "indicator extent");

// 25G450 AppKit NSButtonAppearanceBasedVisualProvider drawImage:withFrame:inView:
// Z5 aligns image bounds to points. Compare height on that same grid on both
// branches (with and without horizontal clipping). At 1.25x, 9 > 8.8 otherwise
// clips the Spotlight glyph. Keep the original frame for real overflow.
// Independently rounded edges can span ceil(height): switching 1344 -> 1536
// keeps a 9.1 pt frame but produces 10 pt aligned bounds. Compare to the
// upper bound without expanding the actual drawing or clipping rectangle.
// +f0713e: roundsd toward +infinity, compare aligned height, reuse original exits.
static constexpr uint8_t kButtonClipOriginal[] = {
	0xb9, 0x00, 0x00, 0x0f, 0x00, 0x4c, 0x89, 0xf6, 0xe8, 0x7a, 0xa0, 0x3d,
	0x00, 0x66, 0x0f, 0x10, 0x85, 0x78, 0xff, 0xff, 0xff, 0x66, 0x0f, 0x10,
	0x4d, 0x88, 0x66, 0x0f, 0x29, 0x4d, 0xb0, 0x66, 0x0f, 0x29, 0x45, 0xa0,
	0x4c, 0x89, 0x6d, 0xc8, 0x49, 0x8d, 0x7d, 0x08, 0x48, 0x89, 0x7d, 0xd0,
	0xe8, 0x28, 0xa0, 0x3d, 0x00, 0x49, 0x89, 0xc4, 0x48, 0x8b, 0x35, 0xbc,
	0x89, 0xc6, 0x38, 0x48, 0x89, 0xc7, 0xff, 0x15, 0x23, 0x35, 0x3b, 0x38,
	0x49, 0x89, 0xc5, 0x4c, 0x89, 0xe7, 0xff, 0x15, 0x87, 0x35, 0x3b, 0x38,
	0x49, 0x83, 0xfd, 0x02, 0x75, 0x55, 0x41, 0x0f, 0x10, 0x07, 0x41, 0x0f,
	0x10, 0x4f, 0x10, 0x0f, 0x11, 0x4c, 0x24, 0x10, 0x0f, 0x11, 0x04, 0x24,
	0x48, 0x8d, 0xbd, 0x78, 0xff, 0xff, 0xff, 0xf2, 0x0f, 0x10, 0x05, 0xc8,
	0xff, 0x4d, 0x00, 0x66, 0x0f, 0x28, 0xc8, 0xe8, 0x59, 0x86, 0x3d, 0x00,
	0x4c, 0x8b, 0x65, 0xc8, 0xf2, 0x0f, 0x10, 0x4d, 0xb0, 0xf2, 0x41, 0x0f,
	0x10, 0x47, 0x10, 0x66, 0x0f, 0x2e, 0xc8, 0x77, 0x1f, 0xf2, 0x0f, 0x10,
	0x4d, 0xb8, 0xf2, 0x41, 0x0f, 0x10, 0x47, 0x18, 0x66, 0x0f, 0x2e, 0xc8,
	0x77, 0x31, 0x45, 0x31, 0xed, 0xeb, 0x70, 0x45, 0x31, 0xed, 0x4c, 0x8b,
	0x65, 0xc8, 0xeb, 0x67, 0xf2, 0x41, 0x0f, 0x10, 0x0f, 0xf2, 0x0f, 0x11,
	0x8d, 0x78, 0xff, 0xff, 0xff, 0xf2, 0x0f, 0x11, 0x45, 0x88, 0xf2, 0x0f,
	0x10, 0x4d, 0xb8, 0xf2, 0x41, 0x0f, 0x10, 0x47, 0x18, 0x66, 0x0f, 0x2e,
	0xc8, 0x76, 0x10, 0xf2, 0x41, 0x0f, 0x10, 0x4f, 0x08, 0xf2, 0x0f, 0x11,
	0x4d, 0x80, 0xf2, 0x0f, 0x11, 0x45, 0x90, 0x48, 0x8b, 0x3d, 0xd1, 0xec,
	0xa3, 0x38, 0x48, 0x8b, 0x35, 0x5a, 0xf8, 0xc4, 0x38, 0xff, 0x15, 0x6c,
	0x34, 0x3b, 0x38, 0x41, 0xb5, 0x01, 0x66, 0x0f, 0x10, 0x85, 0x78, 0xff,
	0xff, 0xff, 0x66, 0x0f, 0x10, 0x4d, 0x88, 0x66, 0x0f, 0x11, 0x4c, 0x24,
	0x10, 0x66, 0x0f, 0x11, 0x04, 0x24, 0xe8, 0x09, 0x6d, 0x27, 0xff,
};
static constexpr uint8_t kButtonClipHeight[] = {
	0x66, 0x41, 0x0f, 0x3a, 0x0b, 0x4f, 0x18, 0x0a, 0x66, 0x0f, 0x2e, 0x4d,
	0xb8, 0x72, 0x2e, 0x45, 0x31, 0xed, 0xeb, 0x72, 0x90, 0x90, 0x45, 0x31,
	0xed, 0x4c, 0x8b, 0x65, 0xc8, 0xeb, 0x67, 0x49, 0x8b, 0x07, 0x48, 0x89,
	0x85, 0x78, 0xff, 0xff, 0xff, 0xf2, 0x0f, 0x11, 0x45, 0x88, 0x66, 0x41,
	0x0f, 0x3a, 0x0b, 0x4f, 0x18, 0x0a, 0x66, 0x0f, 0x2e, 0x4d, 0xb8, 0x73,
	0x15, 0x49, 0x8b, 0x47, 0x08, 0x48, 0x89, 0x45, 0x80, 0x49, 0x8b, 0x47,
	0x18, 0x48, 0x89, 0x45, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
};

// SwiftUI, x86_64 25G450, CGDrawingLayer creation at +0xcabb00.
// Match the entire factory including allocation, layer assignment and cleanup.
// Pass CGRectZero directly on the stack, preserving the original four doubles.
// After init, opt into CALayer.contentsAlignsToPixels before attaching the layer.
// No changes to layout, text smoothing, existing transforms or other layer classes.
// The 25G450 shared selector pool places setContentsAlignsToPixels: at init
// +0x201aeb. Skip the setter if the "Alig" fragment does not match.
static constexpr uint8_t kDrawingFactory[] = {
	0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
	0x53, 0x48, 0x83, 0xec, 0x58, 0x4c, 0x89, 0xeb, 0x49, 0x89, 0xfe, 0x4c,
	0x89, 0xef, 0xe8, 0xf5, 0x22, 0x31, 0x00, 0x49, 0x89, 0xc4, 0x31, 0xff,
	0xe8, 0x91, 0xe0, 0x30, 0x00, 0x49, 0x89, 0xc7, 0x48, 0x8b, 0x50, 0xf8,
	0x48, 0x8b, 0x4a, 0x40, 0x48, 0x89, 0xc8, 0xe8, 0x64, 0x49, 0x3f, 0xff,
	0x48, 0x83, 0xc0, 0x0f, 0x48, 0x83, 0xe0, 0xf0, 0x48, 0x29, 0xc4, 0x48,
	0x89, 0x65, 0xb8, 0x48, 0x89, 0xc8, 0xe8, 0x4d, 0x49, 0x3f, 0xff, 0x48,
	0x83, 0xc0, 0x0f, 0x48, 0x83, 0xe0, 0xf0, 0x48, 0x29, 0xc4, 0x49, 0x89,
	0xe5, 0x48, 0x8b, 0x3d, 0x20, 0x90, 0xd0, 0x2b, 0x48, 0x01, 0xdf, 0x48,
	0x89, 0x55, 0xd0, 0x48, 0x8b, 0x42, 0x10, 0x4c, 0x89, 0x75, 0xb0, 0x4c,
	0x89, 0xf6, 0x4c, 0x89, 0xfa, 0x48, 0x89, 0x45, 0xc8, 0xff, 0xd0, 0x48,
	0x89, 0x5d, 0xa0, 0x4c, 0x89, 0x65, 0xa8, 0x48, 0x8b, 0x35, 0x4e, 0x62,
	0xdb, 0x2a, 0x0f, 0x57, 0xc0, 0x0f, 0x29, 0x45, 0x90, 0x0f, 0x29, 0x45,
	0x80, 0x48, 0x83, 0xec, 0x20, 0x0f, 0x28, 0x45, 0x80, 0x0f, 0x28, 0x4d,
	0x90, 0x0f, 0x11, 0x4c, 0x24, 0x10, 0x0f, 0x11, 0x04, 0x24, 0x48, 0x8d,
	0x7d, 0xa0, 0xe8, 0x5b, 0x20, 0x31, 0x00, 0x48, 0x83, 0xc4, 0x20, 0x48,
	0x8b, 0x1d, 0xd2, 0x32, 0x85, 0x28, 0x48, 0x89, 0xc7, 0xff, 0xd3, 0x48,
	0x89, 0xc7, 0xff, 0xd3, 0x49, 0x89, 0xc4, 0x48, 0x8b, 0x35, 0x2e, 0x6b,
	0xdb, 0x2a, 0x48, 0x89, 0xc7, 0xba, 0x01, 0x00, 0x00, 0x00, 0xe8, 0x29,
	0x20, 0x31, 0x00, 0x31, 0xff, 0xe8, 0xc2, 0x08, 0x00, 0x00, 0x48, 0x89,
	0xc7, 0xe8, 0xea, 0x1f, 0x31, 0x00, 0x48, 0x8b, 0x35, 0xa3, 0x60, 0xdb,
	0x2a, 0x48, 0x89, 0xc7, 0xe8, 0x0b, 0x20, 0x31, 0x00, 0x48, 0x89, 0xc3,
	0x48, 0x8b, 0x35, 0x01, 0x6e, 0xdb, 0x2a, 0x4c, 0x89, 0xe7, 0x48, 0x89,
	0xc2, 0xe8, 0xf6, 0x1f, 0x31, 0x00, 0x4c, 0x8b, 0x35, 0x6f, 0x32, 0x85,
	0x28, 0x48, 0x89, 0xdf, 0x41, 0xff, 0xd6, 0x48, 0x8b, 0x35, 0x5a, 0x69,
	0xdb, 0x2a, 0x4c, 0x89, 0xe7, 0xe8, 0xda, 0x1f, 0x31, 0x00, 0x48, 0x89,
	0xc7, 0xe8, 0x0e, 0x20, 0x31, 0x00, 0x48, 0x89, 0xc3, 0x4c, 0x89, 0xe7,
	0x41, 0xff, 0xd6, 0x48, 0x85, 0xdb, 0x0f, 0x84, 0xfe, 0x00, 0x00, 0x00,
	0x48, 0x89, 0xdf, 0x4c, 0x89, 0xe6, 0xe8, 0x84, 0xf6, 0x3e, 0xff, 0x48,
	0x89, 0xdf, 0xff, 0x15, 0x2c, 0x32, 0x85, 0x28, 0x48, 0x8b, 0x1d, 0x1d,
	0x8f, 0xd0, 0x2b, 0x4c, 0x01, 0xe3, 0x48, 0x8d, 0x75, 0x80, 0x48, 0x89,
	0xdf, 0x31, 0xd2, 0x31, 0xc9, 0xe8, 0x6a, 0x20, 0x31, 0x00, 0x4c, 0x89,
	0xef, 0x48, 0x89, 0xde, 0x4c, 0x89, 0xfa, 0xff, 0x55, 0xc8, 0xe8, 0x25,
	0xdf, 0x30, 0x00, 0x4c, 0x89, 0xfe, 0x41, 0x89, 0xc7, 0x48, 0x8b, 0x45,
	0xd0, 0x48, 0x8b, 0x40, 0x08, 0x4c, 0x89, 0xef, 0x49, 0x89, 0xf6, 0x48,
	0x89, 0x45, 0xd0, 0xff, 0xd0, 0x48, 0x8b, 0x35, 0x70, 0x6d, 0xdb, 0x2a,
	0x41, 0x0f, 0xb6, 0xd7, 0x83, 0xe2, 0x01, 0x4c, 0x89, 0xe7, 0xe8, 0x51,
	0x1f, 0x31, 0x00, 0x48, 0x8b, 0x35, 0xc2, 0x68, 0xdb, 0x2a, 0x4c, 0x89,
	0x65, 0xc0, 0x4c, 0x89, 0xe7, 0xe8, 0x3e, 0x1f, 0x31, 0x00, 0x48, 0x89,
	0xc7, 0xe8, 0x72, 0x1f, 0x31, 0x00, 0x48, 0x85, 0xc0, 0x74, 0x71, 0x49,
	0x89, 0xc7, 0x4c, 0x8b, 0x6d, 0xb8, 0x4c, 0x89, 0xef, 0x48, 0x89, 0xde,
	0x4c, 0x89, 0xf2, 0xff, 0x55, 0xc8, 0xe8, 0xab, 0xde, 0x30, 0x00, 0x48,
	0x89, 0xc3, 0x4c, 0x89, 0xef, 0x4c, 0x89, 0xf6, 0xff, 0x55, 0xd0, 0x48,
	0x8b, 0x35, 0x7e, 0x90, 0xdb, 0x2a, 0x4c, 0x89, 0xff, 0x48, 0x89, 0xda,
	0xe8, 0xfb, 0x1e, 0x31, 0x00, 0x4c, 0x8b, 0x6d, 0xc0, 0x4c, 0x89, 0xef,
	0x4c, 0x8b, 0x25, 0x6d, 0x31, 0x85, 0x28, 0x41, 0xff, 0xd4, 0x4c, 0x89,
	0xff, 0x41, 0xff, 0xd4, 0x48, 0x89, 0xdf, 0x41, 0xff, 0xd4, 0x48, 0x8b,
	0x7d, 0xb0, 0x4c, 0x89, 0xf6, 0xff, 0x55, 0xd0, 0x4c, 0x89, 0xe8, 0x48,
	0x8d, 0x65, 0xd8, 0x5b, 0x41, 0x5c, 0x41, 0x5d, 0x41, 0x5e, 0x41, 0x5f,
	0x5d, 0xc3, 0x0f, 0x0b, 0x0f, 0x0b,
};
static constexpr uint8_t kDrawingAlign[] = {
	0x31, 0xc0, 0x50, 0x50, 0x50, 0x50, 0x48, 0x8d, 0x7d, 0xa0, 0xe8, 0x75,
	0x20, 0x31, 0x00, 0x48, 0x83, 0xc4, 0x20, 0x48, 0x8b, 0x1d, 0xec, 0x32,
	0x85, 0x28, 0x48, 0x97, 0xff, 0xd3, 0x48, 0x97, 0xff, 0xd3, 0x49, 0x89,
	0xc4, 0x48, 0x8b, 0x35, 0x4a, 0x6b, 0xdb, 0x2a, 0x48, 0x97, 0x6a, 0x01,
	0x5a, 0xe8, 0x48, 0x20, 0x31, 0x00, 0x31, 0xff, 0xe8, 0xe1, 0x08, 0x00,
	0x00, 0x48, 0x97, 0xe8, 0x0a, 0x20, 0x31, 0x00, 0x48, 0x8b, 0x35, 0xc3,
	0x60, 0xdb, 0x2a, 0x48, 0x97, 0xe8, 0x2c, 0x20, 0x31, 0x00, 0x48, 0x93,
	0x48, 0x8b, 0x35, 0xb3, 0x60, 0xdb, 0x2a, 0x48, 0x81, 0xc6, 0xeb, 0x1a,
	0x20, 0x00, 0x81, 0x7e, 0x0b, 0x41, 0x6c, 0x69, 0x67, 0x75, 0x0a, 0x53,
	0x5f, 0x6a, 0x01, 0x5a, 0xe8, 0x09, 0x20, 0x31, 0x00, 0x48, 0x8b, 0x35,
	0x02, 0x6e, 0xdb, 0x2a, 0x4c, 0x89, 0xe7, 0x53, 0x5a, 0x66, 0x90,
};
static_assert(sizeof(kDrawingAlign) == 0xc15 - 0xb92, "SwiftUI drawing alignment");

// Page Z11: QuickLookThumbnailing::-[QLThumbnailGenerationRequest initWithSize:scale:representationTypes:]
//   Checks whether round(size * scale * 1000) / 1000 is an exact integer; when not (e.g.
//   64 * 1.333333 = 85.333, or 1.20x/1.429x/1.60x), Apple logs an os_log_fault and clobbers
//   req.scale = round(scale) (1.333 -> 1.0, 1.60 -> 2.0). Finder then sees a wrong-scale
//   thumbnail and re-requests it in an infinite loop (150%+ Finder CPU, 80%+ ThumbnailsAgent
//   CPU, and gigabytes of index.sqlite-wal writes). Skip the integer-pixel clamp (je -> jmp).
//   Zero RIP-relative operands in pattern: matches both 25G429 and 25G450 identically.
static constexpr size_t kQlThumbScalePatOff   = 0x298;
static constexpr size_t kQlThumbScalePatchOff = 0x2b7;
static constexpr uint8_t kQlThumbScalePat[37] = {
	0x66, 0x0f, 0x58, 0xd4, 0x66, 0x0f, 0x3a, 0x09, 0xe2, 0x0b, 0x66, 0x0f,
	0x5e, 0xe3, 0x66, 0x0f, 0x3a, 0x09, 0xd4, 0x0a, 0x66, 0x0f, 0xc2, 0xd4,
	0x04, 0x66, 0x0f, 0x50, 0xc2, 0x85, 0xc0, 0x0f, 0x84, 0xaa, 0x00, 0x00,
	0x00
};
static constexpr uint8_t kQlThumbScalePatch[6] = {
	0xe9, 0xab, 0x00, 0x00, 0x00, 0x90
};

// Page Z19: MonitorPanel::-[MPDisplay determineTrimmedModeList] (+0x7fb..+0x816, zero RIP-rel operands)
//   MonitorPanel sets _hqModesForChiclets (0xef) = 1 whenever >= 4 HiDPI modes (including Skalea's
//   native 1:1 fractional HiDPI modes) populate _trimmedModes, but sets _isHiDPI (0xec) solely from
//   [defaultMode isHiDPI] (which is 0 on non-Retina panels whose default mode is 1.0x). As a result,
//   -[MPDisplay isBuiltInRetina] returns NO and System Settings -> Displays falls back to a plain
//   resolution list instead of Apple's native 4-tile "Larger Text ... Default ... More Space" UI.
//   Fix (28 bytes in-place at +0x7fb..+0x816): promote _isHiDPI |= _hqModesForChiclets (so displays
//   with >= 4 Skalea fractional HiDPI modes unlock native System Settings Retina tiles backed by
//   Skalea's 1:1 fractional modes without touching CoreDisplay boot defaults or non-Skalea displays),
//   then branch to the exact Retina chiclet sort path (+0x39b5) when (_isHiDPI | _is4K) != 0.
static constexpr size_t kMpTilesPatOff   = 0x7fb;
static constexpr size_t kMpTilesPatchOff = 0x7fb;
static constexpr uint8_t kMpTilesPat[35] = {
	0x41, 0x80, 0xbd, 0xec, 0x00, 0x00, 0x00, 0x00, 0x0f, 0x85, 0xac, 0x01,
	0x00, 0x00, 0x41, 0x80, 0xbd, 0xf5, 0x00, 0x00, 0x00, 0x00, 0x0f, 0x85,
	0x9e, 0x01, 0x00, 0x00, 0x49, 0x8b, 0xbd, 0xa8, 0x00, 0x00, 0x00
};
static constexpr uint8_t kMpTilesPatch[28] = {
	0x49, 0x8d, 0x85, 0xec, 0x00, 0x00, 0x00, // leaq 0xec(%r13), %rax
	0x8a, 0x48, 0x03,                         // movb 0x3(%rax), %cl   (_hqModesForChiclets)
	0x08, 0x08,                               // orb  %cl, (%rax)      (_isHiDPI |= _hqModesForChiclets)
	0x8a, 0x08,                               // movb (%rax), %cl      (_isHiDPI)
	0x0a, 0x48, 0x09,                         // orb  0x9(%rax), %cl   (_isHiDPI | _is4K)
	0x0f, 0x85, 0xa3, 0x01, 0x00, 0x00,       // jne  +0x1a3 (-> 0x39b5)
	0x90, 0x90, 0x90, 0x90, 0x90              // 5x nop
};
// Page Z19 part 1a: MonitorPanel::-[MPDisplay determineTrimmedModeList] (+0x60c..+0x618, Issue #7)
//   Before addMatchingModesToTrimmed (+0x7ca), _trimmedModes holds unique resolutions only.
//   On QHD (2560x1440) and FHD (1920x1080) displays where MonitorPanel trims to 3 unique
//   resolutions, cmpq $0x3, %rax clears _hqModesForChiclets to 0 at +0x612, hiding Retina tiles.
//   Lowering the threshold to > 2 (>= 3) keeps _hqModesForChiclets = 1 while leaving 1-2 mode displays untouched.
static constexpr size_t kMpMinTrimPatOff   = 0x60c;
static constexpr size_t kMpMinTrimPatchOff = 0x60f;
static constexpr uint8_t kMpMinTrimPat[13] = {
	0x48, 0x83, 0xf8, 0x03,                   // cmpq $0x3, %rax
	0x77, 0x07,                               // ja   +0x07
	0xc6, 0x83, 0xef, 0x00, 0x00, 0x00, 0x00  // movb $0x0, 0xef(%rbx)
};
static constexpr uint8_t kMpMinTrimPatch = 0x02;

// Page Z19 part 1b: MonitorPanel::-[MPDisplay determineTrimmedModeList] (+0x79e..+0x7ab, Issue #7)
//   After [_trimmedModes count] > 2 passes (+0x60c), Apple loops _allModes and clears
//   _hqModesForChiclets (0xef) = 0 if ANY scale==1.0x mode differs from the native size
//   (common on QHD/FHD high-refresh / external monitors). NOPing the 7-byte clear at +0x7a5
//   preserves _hqModesForChiclets while keeping the register handoff at +0x7ac intact.
static constexpr size_t kMpKeepChicletsPatOff   = 0x79e;
static constexpr size_t kMpKeepChicletsPatchOff = 0x7a5;
static constexpr uint8_t kMpKeepChicletsPat[14] = {
	0x48, 0x8b, 0x85, 0x88, 0xfb, 0xff, 0xff, // movq -0x478(%rbp), %rax
	0xc6, 0x80, 0xef, 0x00, 0x00, 0x00, 0x00  // movb $0x0, 0xef(%rax)
};
static constexpr uint8_t kMpKeepChicletsPatch[7] = {
	0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90
};
// Page Z19 part 2: MonitorPanel::-[MPDisplay determineTrimmedModeList] (+0x9c9..+0xabc, 243B)
//   Replaces the info-only os_log block right after [_trimmedModes sortUsingFunction:context:]
//   with a 243-byte helper that, on Skalea non-Retina displays (_hqModesForChiclets == 1 and
//   old defaultMode.scale <= 1.0f):
//   1) If _trimmedModes has 4 modes and _listHQModes has >= 5 modes with a smaller last mode
//      (e.g. 1200x675 @ 1.60x on 1080p), appends that 5th mode so System Settings -> Displays
//      enters Apple's native 5-tile fourKGroup layout (Larger Text | — | Default | — | More Space).
//   2) Moves kDisplayModeDefaultFlag (bit 1 at +0x14) and self->_defaultMode (via
//      -[MPDisplay setDefaultMode:] at +0xe8e5) onto _trimmedModes[2] (exact center tile #3 of 5,
//      1.333x: 1440x810 on 1080p, 1920x1080 on 2K), and sets _is4K = 1 on external monitors.
//   RIP-relative displacements for objc_msgSend, SEL count, SEL objectAtIndexedSubscript:, and
//   SEL addObject: are read dynamically from the same 4KB page (+0x9c3, +0x9f1, +0x3a0, +0x984).
static constexpr size_t kMpDefObjAtOff  = 0x3a0;
static constexpr size_t kMpDefAddOff    = 0x984;
static constexpr size_t kMpDefMsgOff    = 0x9c3;
static constexpr size_t kMpDefPatchOff  = 0x9c9;
static constexpr size_t kMpDefCntOff    = 0x9f1;
static constexpr int32_t kMpSetDefVa    = 0xe8e5;
static constexpr uint8_t kMpDefLogPat[16] = {
	0x48, 0x8d, 0x3d, 0x83, 0x2c, 0x01, 0x00, 0xe8,
	0xb3, 0x3c, 0x00, 0x00, 0x48, 0x89, 0xc3, 0x48
};
static constexpr uint8_t kMpDefHelperTemplate[243] = {
	0x41, 0x80, 0xbd, 0xef, 0x00, 0x00, 0x00, 0x00, 0x0f, 0x84, 0xe0, 0x00,
	0x00, 0x00, 0x49, 0x8b, 0x9d, 0xa8, 0x00, 0x00, 0x00, 0x48, 0x85, 0xdb,
	0x0f, 0x84, 0xd0, 0x00, 0x00, 0x00, 0x81, 0xbb, 0xe0, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x80, 0x3f, 0x0f, 0x8f, 0xc0, 0x00, 0x00, 0x00, 0x4c, 0x8b,
	0x35, 0x00, 0x00, 0x00, 0x00, 0x4c, 0x8b, 0x25, 0x00, 0x00, 0x00, 0x00,
	0x4c, 0x8b, 0x3d, 0x00, 0x00, 0x00, 0x00, 0x49, 0x8b, 0x7d, 0x30, 0x4c,
	0x89, 0xe6, 0x41, 0xff, 0xd6, 0x83, 0xf8, 0x04, 0x0f, 0x82, 0x98, 0x00,
	0x00, 0x00, 0x75, 0x51, 0x49, 0x8b, 0x7d, 0x38, 0x4c, 0x89, 0xe6, 0x41,
	0xff, 0xd6, 0x83, 0xf8, 0x05, 0x72, 0x42, 0x8d, 0x50, 0xff, 0x49, 0x8b,
	0x7d, 0x38, 0x4c, 0x89, 0xfe, 0x41, 0xff, 0xd6, 0x48, 0x85, 0xc0, 0x74,
	0x30, 0x49, 0x89, 0xc4, 0x49, 0x8b, 0x7d, 0x30, 0x4c, 0x89, 0xfe, 0x6a,
	0x03, 0x5a, 0x41, 0xff, 0xd6, 0x48, 0x85, 0xc0, 0x74, 0x1b, 0x41, 0x8b,
	0x4c, 0x24, 0x18, 0x3b, 0x48, 0x18, 0x73, 0x11, 0x49, 0x8b, 0x7d, 0x30,
	0x48, 0x8b, 0x35, 0x00, 0x00, 0x00, 0x00, 0x4c, 0x89, 0xe2, 0x41, 0xff,
	0xd6, 0x49, 0x8b, 0x7d, 0x30, 0x4c, 0x89, 0xfe, 0x6a, 0x02, 0x5a, 0x41,
	0xff, 0xd6, 0x48, 0x85, 0xc0, 0x74, 0x33, 0x81, 0xb8, 0xe0, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x80, 0x3f, 0x7e, 0x27, 0x41, 0x80, 0xbd, 0xee, 0x00,
	0x00, 0x00, 0x00, 0x75, 0x08, 0x41, 0xc6, 0x85, 0xf5, 0x00, 0x00, 0x00,
	0x01, 0x83, 0x63, 0x14, 0xfd, 0x83, 0x48, 0x14, 0x02, 0x4c, 0x89, 0xef,
	0x48, 0x89, 0xc2, 0x31, 0xf6, 0xe8, 0x00, 0x00, 0x00, 0x00, 0xe9, 0x05,
	0x00, 0x00, 0x00
};

// Page Z20: MonitorPanel::-[MPDisplayMode isHiDPI] (+0x0ec, page 0x2000, zero RIP-rel operands)
//   Apple's -[MPDisplayMode isHiDPI] checks scale == 2.0f || (scale > 1.1 && horizDPI >= 146 && vertDPI >= 146),
//   which excludes 15.6"/17" 1080p laptops (127-141 DPI) and 24"/27"/32" desktop monitors (92-110 DPI)
//   from populating _hqModesForChiclets for fractional scales (1.125x-1.875x).
//   Fix (21 bytes in-place at +0x0ec): return scale > 1.0f (float > 0x3f800000) for all displays.
static constexpr size_t kMpModeHiDpiPatOff   = 0x0cd;
static constexpr size_t kMpModeHiDpiPatchOff = 0x0ec;
static constexpr uint8_t kMpModeHiDpiPat[43] = {
	0x55, 0x48, 0x89, 0xe5, 0x0f, 0xb6, 0x47, 0x14, 0xd1, 0xe8, 0x83, 0xe0,
	0x01, 0x5d, 0xc3, 0x55, 0x48, 0x89, 0xe5, 0x8b, 0x47, 0x14, 0xc1, 0xe8,
	0x19, 0x83, 0xe0, 0x01, 0x5d, 0xc3, 0x00, 0x55, 0x48, 0x89, 0xe5, 0xf3,
	0x0f, 0x10, 0x87, 0xe0, 0x00, 0x00, 0x00
};
static constexpr uint8_t kMpModeHiDpiPatch[21] = {
	0x55, 0x48, 0x89, 0xe5,                         // push %rbp; mov %rsp, %rbp
	0x31, 0xc0,                                     // xorl %eax, %eax
	0x81, 0xbf, 0xe0, 0x00, 0x00, 0x00,             // cmpl $1.0f, 0xe0(%rdi)
	0x00, 0x00, 0x80, 0x3f,
	0x0f, 0x9f, 0xc0,                               // setg %al
	0x5d, 0xc3                                      // pop %rbp; ret
};

// Page Z21: WebCore::TileGrid::revalidateTiles (+0xda3, cave +0xb60..+0xbcb, zero RIP-rel operands)
//   On fractional scales where 512 * scale is non-integer (1.20x->614.4, 1.333x->682.67,
//   1.429x->731.43, 1.60x->819.2), WebKit allocates ceilf(512 * scale) IOSurfaces cleared to
//   transparent black and paints [0, 512 * scale], leaving the trailing pixel column/row partially
//   transparent and producing 1px black/white grid seams in Safari (GitHub Issue #5).
//   Fix: at the 4-mode convergence (+0xda3), call an intra-page helper in the cold WTF
//   RELEASE_ASSERT cave (+0xb60, 108B) that snaps each tile dimension >= 256 down by 0..7 pt
//   until ceilf(float(dim) * m_scale) == float(dim) * m_scale (fallback 510 pt). Integer scales
//   (1.0x/2.0x) and exact-512 scales (1.125x/1.25x/1.50x/1.75x/1.875x) remain untouched.
static constexpr size_t kWcTileConvOff  = 0xda3;
static constexpr size_t kWcTileTrap1Off = 0xb6e;
static constexpr size_t kWcTileTrap4Off = 0xbbf;
static constexpr size_t kWcTileCaveOff  = 0xb60;
static constexpr uint8_t kWcTileConvPat[30] = {
	0x48, 0x8b, 0x45, 0xd0, 0x45, 0x89, 0xf5, 0x49, 0x09, 0xdd, 0x48, 0xc1,
	0xeb, 0x20, 0xb1, 0x01, 0x44, 0x39, 0xa8, 0xb0, 0x00, 0x00, 0x00, 0x75,
	0x26, 0x39, 0x98, 0xb4, 0x00, 0x00
};
static constexpr uint8_t kWcTileTrapPat[13] = {
	0xbf, 0x7f, 0x00, 0x00, 0x00, 0xb9, 0x08, 0x00, 0x00, 0x00, 0xcc, 0x0f,
	0x0b
};
static constexpr uint8_t kWcTileCallPatch[14] = {
	0x48, 0x8b, 0x45, 0xd0,                         // movq -0x30(%rbp), %rax
	0x48, 0xc1, 0xeb, 0x20,                         // shrq $0x20, %rbx
	0xe8, 0xb0, 0xfd, 0xff, 0xff,                   // callq +0xb60
	0x90                                            // nop
};
static constexpr uint8_t kWcTileSnapHelper[108] = {
	0xf3, 0x0f, 0x10, 0x80, 0xb8, 0x00, 0x00, 0x00, 0x48, 0x8b, 0x48, 0x18,
	0xf3, 0x0f, 0x59, 0x41, 0x34, 0x66, 0x0f, 0x3a, 0x0a, 0xc8, 0x09, 0x0f,
	0x2e, 0xc1, 0x74, 0x41, 0x50, 0x6a, 0x02, 0x41, 0x5d, 0x44, 0x89, 0xf2,
	0x83, 0xfa, 0x7f, 0x7e, 0x29, 0x6a, 0x08, 0x59, 0xf3, 0x0f, 0x2a, 0xca,
	0xf3, 0x0f, 0x59, 0xc8, 0x66, 0x0f, 0x3a, 0x0a, 0xd1, 0x08, 0xf3, 0x0f,
	0x5c, 0xca, 0x66, 0x0f, 0x7e, 0xc8, 0x01, 0xc0, 0x3d, 0x00, 0x00, 0x00,
	0x77, 0x72, 0x07, 0xff, 0xca, 0xe2, 0xdd, 0x83, 0xc2, 0x08, 0x87, 0xda,
	0x41, 0xff, 0xcd, 0x75, 0xcb, 0x41, 0x89, 0xd6, 0x58, 0x49, 0x89, 0xdd,
	0x49, 0xc1, 0xe5, 0x20, 0x44, 0x89, 0xf2, 0x49, 0x09, 0xd5, 0xc3, 0x90,
};

// Page Z34: dyld_shared_cache WebCore::TileGrid::tileRectForTileIndex (WebCore+0x2be4000)
//   Snaps edge-clamped tileW & tileH UP by 0..7 pt so round(dim * effScale) is within <1/256 px
//   of an exact physical integer, eliminating the 1px dark vertical line next to the scrollbar
//   in WKWebView apps on fractional scales. Split across five 27B dead int3/ud2 trap caves.
static constexpr size_t kWcEdgePreOff   = 0x74a;
static constexpr size_t kWcEdgeCallOff  = 0x75d;
static constexpr size_t kWcEdgeCave1Off = 0x8c8;
static constexpr size_t kWcEdgeCave2Off = 0xa31;
static constexpr size_t kWcEdgeCave3Off = 0xde2;
static constexpr size_t kWcEdgeCave4Off = 0xe51;
static constexpr size_t kWcEdgeCave5Off = 0xfc1;
static constexpr uint8_t kWcEdgeOrig30[30] = {
	0x29, 0xc2, 0x66, 0x0f, 0x3a, 0x16, 0xc6, 0x01, 0x29, 0xce, 0x48, 0xc1,
	0xe1, 0x20, 0x89, 0xc0, 0x48, 0x09, 0xc8, 0x48, 0xc1, 0xe6, 0x20, 0x48,
	0x09, 0xf2, 0x48, 0x83, 0xc4, 0x68,
};
static constexpr uint8_t kWcEdgeCallPatch[7] = {
	0xe8, 0x66, 0x01, 0x00, 0x00, 0x90, 0x90,
};
static constexpr uint8_t kWcEdgeCave1[26] = {
	0x48, 0x8b, 0x4d, 0x80, 0xf3, 0x0f, 0x10, 0x81, 0xb8, 0x00, 0x00, 0x00,
	0x48, 0x8b, 0x49, 0x18, 0xf3, 0x0f, 0x59, 0x41, 0x34, 0xe9, 0x4f, 0x01,
	0x00, 0x00,
};
static constexpr uint8_t kWcEdgeCave2[24] = {
	0x66, 0x0f, 0x3a, 0x0a, 0xc8, 0x09, 0x0f, 0x2e, 0xc1, 0x0f, 0x84, 0x8c,
	0x05, 0x00, 0x00, 0x6a, 0x02, 0x41, 0x58, 0xe9, 0x99, 0x03, 0x00, 0x00,
};
static constexpr uint8_t kWcEdgeCave3[27] = {
	0x6a, 0x08, 0x59, 0xf3, 0x0f, 0x2a, 0xca, 0xf3, 0x0f, 0x59, 0xc8, 0x66,
	0x0f, 0x3a, 0x0a, 0xd1, 0x08, 0xf3, 0x0f, 0x5c, 0xca, 0x66, 0x0f, 0x7e,
	0xcf, 0xeb, 0x54,
};
static constexpr uint8_t kWcEdgeCave4[26] = {
	0x01, 0xff, 0x81, 0xff, 0x00, 0x00, 0x00, 0x77, 0x0f, 0x82, 0x62, 0x01,
	0x00, 0x00, 0xff, 0xc2, 0xe2, 0x82, 0x83, 0xea, 0x08, 0xe9, 0x56, 0x01,
	0x00, 0x00,
};
static constexpr uint8_t kWcEdgeCave5[19] = {
	0x87, 0xf2, 0x41, 0xff, 0xc8, 0x0f, 0x85, 0x16, 0xfe, 0xff, 0xff, 0x48,
	0xc1, 0xe6, 0x20, 0x48, 0x09, 0xf2, 0xc3,
};

// Page Z26: AppKit::-[NSCoordinateSpace backingAlignedRect:options:] (+0x9ad, zero RIP-rel operands)
//   Tahoe VisualProviders (NSButtonAppearanceBasedVisualProvider, NSPopUpButton, etc.) align
//   control/image/title rects via -[NSCoordinateSpace backingAlignedRect:options:], which still
//   applied the raw fractional backing transform (e.g. 1.125x -> 0.8889 pt fractions), fighting
//   AppKit's 1.0 pt AutoLayout/NSViewAlignRect grid and triggering infinite layout loops in Apple
//   Music (GitHub Issue #6). Replace fractional scale transforms with (1, 0, 0, +-1, 0, 0) in-place,
//   preserving the sign of d (flipped) and leaving integer scales (1x/2x) untouched.
static constexpr size_t kAkCoordSpaceOff = 0x9ad;
static constexpr uint8_t kAkCoordSpacePat[48] = {
	0x0f, 0x28, 0x45, 0x90, 0x0f, 0x29, 0x85, 0x70, 0xff, 0xff, 0xff, 0x0f,
	0x28, 0x45, 0xa0, 0x0f, 0x29, 0x45, 0x80, 0x0f, 0x28, 0x85, 0x40, 0xff,
	0xff, 0xff, 0x0f, 0x29, 0x45, 0xb0, 0x0f, 0x28, 0x85, 0x50, 0xff, 0xff,
	0xff, 0x0f, 0x29, 0x45, 0xc0, 0x0f, 0x28, 0x85, 0x60, 0xff, 0xff, 0xff,
};
static constexpr uint8_t kAkCoordSpacePatch[99] = {
	0x48, 0x89, 0xe7, 0x0f, 0x28, 0x45, 0x90, 0x0f, 0x28, 0x4d, 0xa0, 0x0f,
	0x29, 0x07, 0x0f, 0x29, 0x4f, 0x10, 0x48, 0x8d, 0x8d, 0x40, 0xff, 0xff,
	0xff, 0x0f, 0x28, 0x01, 0x66, 0x0f, 0x3a, 0x0b, 0xc8, 0x09, 0x66, 0x0f,
	0x2e, 0xc1, 0x74, 0x23, 0xba, 0x00, 0x00, 0xf0, 0x3f, 0x8b, 0x41, 0x1c,
	0x25, 0x00, 0x00, 0x00, 0x80, 0x09, 0xd0, 0x0f, 0x57, 0xc0, 0x0f, 0x29,
	0x01, 0x0f, 0x29, 0x41, 0x10, 0x0f, 0x29, 0x41, 0x20, 0x89, 0x51, 0x04,
	0x89, 0x41, 0x1c, 0x0f, 0x28, 0x01, 0x0f, 0x28, 0x49, 0x10, 0x0f, 0x28,
	0x51, 0x20, 0x0f, 0x29, 0x47, 0x20, 0x0f, 0x29, 0x4f, 0x30, 0x0f, 0x29,
	0x57, 0x40, 0x90,
};

// Page Z27: AppKit::NSCellImageRectWithSize_centeredInRect_scaling_coordinateSpace (+0x079, +0x3e4, zero RIP-rel)
//   Skips convertSizeToBacking:/convertRectToBacking:/convertRectFromBacking: so centered button
//   image rects align to the 1.0 pt AutoLayout grid instead of fractional 1/scale sub-points.
static constexpr size_t kAkCellImgP1Off   = 0x065;
static constexpr size_t kAkCellImgP2Off   = 0x3d3;
static constexpr size_t kAkCellImgJmp1Off = 0x079;
static constexpr size_t kAkCellImgJmp2Off = 0x3e4;
static constexpr uint8_t kAkCellImgP1[22] = {
	0x49, 0x89, 0xd6, 0x49, 0x89, 0xf7, 0x66, 0x0f, 0x28, 0xe0, 0x48, 0x89,
	0xfb, 0x4c, 0x8d, 0x6d, 0x10, 0x48, 0x85, 0xd2, 0x74, 0x69,
};
static constexpr uint8_t kAkCellImgP2[19] = {
	0x66, 0x0f, 0x14, 0xd8, 0x66, 0x0f, 0x11, 0x1b, 0x66, 0x44, 0x0f, 0x11,
	0x43, 0x10, 0x4d, 0x85, 0xf6, 0x74, 0x3a,
};

// Page Z28: AppKit::-[NSButtonAppearanceBasedVisualProvider _imageVerticalAdjustmentForBezel] (+0x62e, zero RIP-rel)
//   Replaces ceil(0.5 * scale) / scale (e.g. 0.8889 pt at 1.125x) with 1.0 / floor(scale)
//   (exact 1.0 pt on 1x & fractional scales, preserving 0.5 pt on 2x Retina displays).
static constexpr size_t kAkBtnVAdjOff = 0x62e;
static constexpr uint8_t kAkBtnVAdjPat[19] = {
	0xf2, 0x0f, 0x59, 0xc8, 0x66, 0x0f, 0x3a, 0x0b, 0xc9, 0x0a, 0xf2, 0x0f,
	0x5e, 0xc8, 0xf2, 0x0f, 0x11, 0x4d, 0xd0,
};
static constexpr uint8_t kAkBtnVAdjPatch[14] = {
	0xf2, 0x0f, 0x58, 0xc9, 0x66, 0x0f, 0x3a, 0x0b, 0xc0, 0x09, 0xf2, 0x0f,
	0x5e, 0xc8,
};

// Page Z29: AppKit::-[NSButtonAppearanceBasedVisualProvider cellSizeForBounds:coordinateSpace:compressionOptions:]
//   (+0xcab/+0xcb8/+0xcee/+0xcfb, zero RIP-rel): NOPs fractional 1/scale step div/mul so button
//   cellSize rounds to exact 1.0 pt integers instead of fractional 1/scale values (e.g. 16.8889 pt).
static constexpr size_t kAkBtnCellSz1Off = 0xca3;
static constexpr size_t kAkBtnCellSz2Off = 0xce6;
static constexpr uint8_t kAkBtnCellSzPat[32] = {
	0x66, 0x0f, 0x28, 0xc1, 0xf2, 0x0f, 0x5c, 0xc2, 0xf2, 0x0f, 0x5e, 0xc5,
	0x0f, 0x57, 0xdb, 0x66, 0x0f, 0x3a, 0x0b, 0xd8, 0x0a, 0xf2, 0x0f, 0x59,
	0xdd, 0xf2, 0x0f, 0x58, 0xda, 0x66, 0x0f, 0x57,
};
static constexpr uint8_t kAkBtnCellSzPat2[29] = {
	0x60, 0xff, 0xff, 0xff, 0xf2, 0x0f, 0x5c, 0xcb, 0xf2, 0x0f, 0x5e, 0xcc,
	0x0f, 0x57, 0xc0, 0x66, 0x0f, 0x3a, 0x0b, 0xc1, 0x0a, 0xf2, 0x0f, 0x59,
	0xc4, 0xf2, 0x0f, 0x58, 0xc3,
};
static constexpr uint8_t kAkNop4[4] = { 0x90, 0x90, 0x90, 0x90 };

// Pages Z30 & Z31: SwiftUICore CGDrawingLayer & RBDrawingLayer init(options:) (25G450)
//   On macOS 26 Tahoe, System Settings and modern SwiftUI apps render text/vectors into
//   SwiftUICore's CGDrawingLayer (+0x11f810) and RBDrawingLayer (+0x120200), which default
//   to contentsAlignsToPixels = NO. When positioned at fractional physical pixels (e.g.
//   20.0 pt * 1.333x = 26.67 px), Metal bilinearly blurs the entire text layer.
//   Fix: redirect the setOpaque: call in both initializers to an intra-page helper placed
//   after the 2-byte ud2 trap in each class's unimplemented -init stub (+0xe60 / +0x930),
//   invoking [self setOpaque:] then [self setContentsAlignsToPixels:YES] (guarded by "Alig").
static constexpr size_t kSuicCgPat1Off = 0x87b;
static constexpr size_t kSuicCgSelOff  = 0x898;
static constexpr size_t kSuicCgPat2Off = 0x8d6;
static constexpr size_t kSuicCgCallOff = 0x8dc;
static constexpr size_t kSuicCgCaveOff = 0xe60;
static constexpr size_t kSuicCgPat3Off = 0xe72;
static constexpr size_t kSuicCgUd2Off  = 0xe84;

static constexpr size_t kSuicRbPat1Off = 0x290;
static constexpr size_t kSuicRbSelOff  = 0x2ae;
static constexpr size_t kSuicRbPat2Off = 0x2e8;
static constexpr size_t kSuicRbCallOff = 0x2ee;
static constexpr size_t kSuicRbCaveOff = 0x930;
static constexpr size_t kSuicRbPat3Off = 0x942;
static constexpr size_t kSuicRbUd2Off  = 0x954;

static constexpr uint8_t kSuicDrawAlignHelper[41] = {
	0x0f, 0x0b, 0x57, 0xe8, 0x00, 0x00, 0x00, 0x00, 0x5f, 0x48, 0x8b, 0x35,
	0x00, 0x00, 0x00, 0x00, 0x48, 0x81, 0xc6, 0xeb, 0x1a, 0x20, 0x00, 0x81,
	0x7e, 0x0b, 0x41, 0x6c, 0x69, 0x67, 0x75, 0x08, 0x6a, 0x01, 0x5a, 0xe9,
	0x00, 0x00, 0x00, 0x00, 0xc3,
};
static constexpr uint8_t kSuicCgDrawPat1[32] = {
	0x43, 0x89, 0x4c, 0x05, 0x00, 0x66, 0x43, 0x89, 0x54, 0x05, 0x04, 0x43,
	0x89, 0x74, 0x05, 0x08, 0x43, 0x88, 0x7c, 0x05, 0x0c, 0x4c, 0x89, 0x6d,
	0xc8, 0x48, 0x89, 0x45, 0xd0, 0x48, 0x8b, 0x35,
};
static constexpr uint8_t kSuicCgDrawPat2[7] = {
	0x48, 0x89, 0xc7, 0x44, 0x89, 0xfa, 0xe8,
};
static constexpr uint8_t kSuicCgDrawPat3[14] = {
	0xbe, 0x1a, 0x00, 0x00, 0x00, 0xb9, 0x06, 0x00, 0x00, 0x00, 0x45, 0x31,
	0xc0, 0xe8,
};
static constexpr uint8_t kSuicRbDrawPat1[33] = {
	0x45, 0x89, 0x64, 0x05, 0x04, 0x8b, 0x4d, 0xd4, 0x41, 0x89, 0x4c, 0x05,
	0x08, 0x45, 0x88, 0x74, 0x05, 0x0c, 0x4c, 0x89, 0x6d, 0xa8, 0x48, 0x8b,
	0x45, 0xb8, 0x48, 0x89, 0x45, 0xb0, 0x48, 0x8b, 0x35,
};
static constexpr uint8_t kSuicRbDrawPat2[7] = {
	0x48, 0x89, 0xc7, 0x44, 0x89, 0xf2, 0xe8,
};
static constexpr uint8_t kSuicRbDrawPat3[14] = {
	0xbe, 0x1a, 0x00, 0x00, 0x00, 0xb9, 0x06, 0x00, 0x00, 0x00, 0x45, 0x31,
	0xc0, 0xe8,
};

// Page Z32: CoreDisplay::CGXDisplayFade (0x92000, build-independent dynamic RIP relocation)
//   When switching live from a smaller logical resolution to a larger one (e.g. 1280x720 ->
//   1600x900), macOS starts the async fade-in from black immediately while WallpaperImageExtension
//   still needs ~220ms to re-render the wallpaper at the new size, exposing an ugly black
//   right/bottom L-shaped strip as the screen fades back in.
//   Fix: skip the non-functional os_signpost block (+0x60d..+0x67a, 110B cave) and redirect
//   the initial `addsd 1/60(%rip), %xmm0` timer setup at +0x700 to an intra-page helper (+0x610).
//   For async fade-ins from black (sync == 0 && start == 1.0f && end == 0.0f), asynchronously
//   shift gFadeState->startTime forward by +0.30s (without blocking WindowServer's RunLoop so
//   WallpaperImageExtension & Dock finish resizing behind the black curtain) and cap duration
//   to min(duration, 0.25s) for a crisp, clean fade-in with zero exposed black wallpaper edges.
static constexpr size_t kCdFadeCaveOff   = 0x60d;
static constexpr size_t kCdFadePat1Off   = 0x61d;
static constexpr size_t kCdFadePat2Off   = 0x67b;
static constexpr size_t kCdFadeRefOff    = 0x688;
static constexpr size_t kCdFadePat3Off   = 0x68f;
static constexpr size_t kCdFadeTickOff   = 0x700;
static constexpr size_t kCdFadePat4Off   = 0x708;
static constexpr size_t kCdFadeMovqOff   = 0x16;
static constexpr uint8_t kCdFadePat1[11] = {
	0x84, 0xc0, 0x74, 0x5a, 0xf3, 0x0f, 0x2c, 0x45, 0xbc, 0x85, 0xc0,
};
static constexpr uint8_t kCdFadePat2[16] = {
	0x66, 0x0f, 0x57, 0xc0, 0xf2, 0x0f, 0x10, 0x4d, 0xb0, 0x66, 0x0f, 0x2e,
	0xc8, 0x48, 0x8b, 0x05,
};
static constexpr uint8_t kCdFadePat3[10] = {
	0x75, 0x43, 0x7a, 0x41, 0xc6, 0x40, 0x05, 0x00, 0xf3, 0x0f,
};
static constexpr uint8_t kCdFadePat4[15] = {
	0x48, 0x8d, 0x3d, 0x5d, 0x01, 0x00, 0x00, 0x45, 0x31, 0xff, 0x31, 0xf6,
	0x41, 0xff, 0xd4,
};
static constexpr uint8_t kCdFadeTickPrefix[4] = { 0xf2, 0x0f, 0x58, 0x05 };
static constexpr uint8_t kCdFadeHelperTemplate[96] = {
	0xeb, 0x6c, 0x90, 0x84, 0xdb, 0x75, 0x35, 0x81, 0x7d, 0xa0, 0x00, 0x00,
	0x80, 0x3f, 0x75, 0x2c, 0x83, 0x7d, 0xbc, 0x00, 0x75, 0x26, 0x48, 0x8b,
	0x0d, 0x00, 0x00, 0x00, 0x00, 0xf2, 0x0f, 0x58, 0x05, 0x23, 0x00, 0x00,
	0x00, 0xf2, 0x0f, 0x11, 0x41, 0x10, 0xf2, 0x0f, 0x10, 0x0d, 0x1e, 0x00,
	0x00, 0x00, 0xf2, 0x0f, 0x5d, 0x49, 0x18, 0xf2, 0x0f, 0x11, 0x49, 0x18,
	0xf2, 0x0f, 0x58, 0x05, 0x14, 0x00, 0x00, 0x00, 0xc3, 0x0f, 0x1f, 0x00,
	0x33, 0x33, 0x33, 0x33, 0x33, 0x33, 0xd3, 0x3f, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0xd0, 0x3f, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x91, 0x3f,
};
static constexpr uint8_t kCdFadeCallPatch[8] = {
	0xe8, 0x0b, 0xff, 0xff, 0xff, 0x90, 0x90, 0x90,
};

// AppKit __TEXT offsets (Build 25G429 / 25G450 — Issue #6: Apple Music 1.125x AutoLayout loop):
//   Page Z22 (0x0c3000): -[NSTableView _cacheTableColumnPositions] (+0xf30 / +0xf3b)
//   Page Z23 (0x0e4000): -[NSTableCellView viewWillDraw] (+0x5fa / +0x645)
//   Page Z24 (0xf50000): -[_NSSimpleImageView positionFromAlignmentRectFrame] (+0xec5, zero RIP-rel)
//   Page Z25 (0xc71000): -[NSTableView _sizeTableColumnsToFitWidth:...] (+0x8b8/+0xac0/+0xb3a/+0xc9a/+0xe1e/+0xe61)
//   All four paths still aligned NSTableColumn widths, NSTableCellView imageView origins, and
//   _NSSimpleImageView/NSButtonImageView frames onto the fractional 1/backingScaleFactor grid
//   (e.g. 0.8889 / 16.8889 / 480.4444 pt at 1.125x), fighting AppKit's 1.0 pt AutoLayout grid
//   (Pages R/S/U/X/Y/Z5) and triggering infinite _postWindowNeedsLayout loops in Apple Music.
//   Fix: redirect convertPointTo/FromBacking: -> _convertPointTo/FromIntegralizationSpace:
//   (matching Page Y _crackPoint:) and replace layout-only backingScaleFactor loads with 1.0
//   while leaving layer contentsScale & rendering untouched.
static constexpr size_t kAkTblColPosOff    = 0xf30;
static constexpr uint8_t kAkTblColPosPat[22] = {
	0x48, 0x8b, 0x05, 0x59, 0xc0, 0xa9, 0x39, 0x48, 0x89, 0x45, 0xb8,
	0x48, 0x8b, 0x05, 0x56, 0xc0, 0xa9, 0x39, 0x48, 0x89, 0x45, 0xc0
};
static constexpr uint8_t kAkTblColPosToDisp[4]   = { 0x09, 0x3f, 0xab, 0x39 };
static constexpr uint8_t kAkTblColPosFromDisp[4] = { 0x1e, 0x3e, 0xab, 0x39 };

static constexpr size_t kAkTblCellToOff   = 0x5fa;
static constexpr size_t kAkTblCellFromOff = 0x645;
static constexpr uint8_t kAkTblCellToPat[16] = {
	0x48, 0x8b, 0x35, 0x8f, 0xb9, 0xa7, 0x39, 0x48,
	0x89, 0xdf, 0x41, 0xff, 0xd5, 0x66, 0x0f, 0x28
};
static constexpr uint8_t kAkTblCellFromPat[16] = {
	0x48, 0x8b, 0x35, 0x4c, 0xb9, 0xa7, 0x39, 0x48,
	0x89, 0xdf, 0x41, 0xff, 0xd5, 0x66, 0x0f, 0x28
};
static constexpr uint8_t kAkTblCellToDisp[4]   = { 0x3f, 0x38, 0xa9, 0x39 };
static constexpr uint8_t kAkTblCellFromDisp[4] = { 0x14, 0x37, 0xa9, 0x39 };

static constexpr size_t kAkSimpleImgCallOff = 0xec5;
static constexpr size_t kAkSimpleImgMidOff  = 0xecc;
static constexpr size_t kAkSimpleImgPostOff = 0xed5;
static constexpr uint8_t kAkSimpleImgPrePat[3]  = { 0x48, 0x8b, 0x35 };
static constexpr uint8_t kAkSimpleImgMidPat[5]  = { 0x48, 0x89, 0xdf, 0xff, 0x15 };
static constexpr uint8_t kAkSimpleImgPostPat[37] = {
	0x66, 0x48, 0x0f, 0x7e, 0xc0, 0x48, 0x0f, 0xba, 0xf0, 0x3f, 0x4c, 0x39,
	0xf0, 0x0f, 0x8d, 0xf3, 0x0c, 0x00, 0x00, 0x66, 0x0f, 0x57, 0xc9, 0x66,
	0x0f, 0x2e, 0xc1, 0x66, 0x0f, 0x6f, 0x6d, 0xb0, 0x66, 0x0f, 0x6f, 0x4d,
	0x90
};
// movl $0x3ff00000, %eax; shlq $32, %rax; movq %rax, %xmm0; nop; nop  (xmm0 = 1.0)
static constexpr uint8_t kAkLoadOneXmm0Patch16[16] = {
	0xb8, 0x00, 0x00, 0xf0, 0x3f, 0x48, 0xc1, 0xe0,
	0x20, 0x66, 0x48, 0x0f, 0x6e, 0xc0, 0x90, 0x90
};
static constexpr uint8_t kAkLoadOneXmm0Patch22[22] = {
	0xb8, 0x00, 0x00, 0xf0, 0x3f, 0x48, 0xc1, 0xe0,
	0x20, 0x66, 0x48, 0x0f, 0x6e, 0xc0, 0x90, 0x90,
	0x90, 0x90, 0x90, 0x90, 0x90, 0x90
};

static constexpr size_t kAkTblFit1Off = 0x8b8;
static constexpr size_t kAkTblFit2Off = 0xac0;
static constexpr size_t kAkTblFit3Off = 0xb3a;
static constexpr size_t kAkTblFit4Off = 0xc9a;
static constexpr size_t kAkTblFit5Off = 0xe1e;
static constexpr size_t kAkTblFit6Off = 0xe61;
static constexpr uint8_t kAkTblFit1Pat[26] = {
	0x48, 0x8b, 0x05, 0xd1, 0xe6, 0xee, 0x38, 0x48, 0x89, 0x85, 0x20, 0xff,
	0xff, 0xff, 0xf2, 0x0f, 0x11, 0x45, 0xc8, 0x48, 0x8b, 0x05, 0xc6, 0xe6,
	0xee, 0x38
};
static constexpr uint8_t kAkTblFit2Pat[21] = {
	0x48, 0x8b, 0x35, 0xd1, 0x79, 0xee, 0x38, 0x48, 0x89, 0xc7, 0xff, 0x15,
	0x40, 0x8b, 0x64, 0x38, 0xf2, 0x0f, 0x11, 0x45, 0xc0
};
static constexpr uint8_t kAkTblFit3Pat[27] = {
	0x48, 0x8b, 0x3d, 0xdf, 0x47, 0xcd, 0x38, 0x48, 0x8b, 0x35, 0x48, 0xc5,
	0xee, 0x38, 0x31, 0xd2, 0xff, 0x15, 0xc0, 0x8a, 0x64, 0x38, 0xf2, 0x0f,
	0x11, 0x45, 0xc0
};
static constexpr uint8_t kAkTblFit4Pat[22] = {
	0x48, 0x8b, 0x05, 0xef, 0xe2, 0xee, 0x38, 0x48, 0x89, 0x45, 0x80, 0x48,
	0x8b, 0x05, 0xec, 0xe2, 0xee, 0x38, 0x48, 0x89, 0x85, 0x68
};
static constexpr uint8_t kAkTblFit5Pat[12] = {
	0x48, 0x8b, 0x05, 0x73, 0xe1, 0xee, 0x38, 0x48, 0x89, 0x45, 0xc8, 0x4c
};
static constexpr uint8_t kAkTblFit6Pat[12] = {
	0x48, 0x8b, 0x35, 0x28, 0xe1, 0xee, 0x38, 0x41, 0xff, 0xd5, 0x66, 0x0f
};
static constexpr uint8_t kAkTblFit8b8Disp[4] = { 0x81, 0x65, 0xf0, 0x38 };
static constexpr uint8_t kAkTblFit8cbDisp[4] = { 0x8e, 0x64, 0xf0, 0x38 };
static constexpr uint8_t kAkTblFitC9aDisp[4] = { 0x9f, 0x61, 0xf0, 0x38 };
static constexpr uint8_t kAkTblFitCa5Disp[4] = { 0xb4, 0x60, 0xf0, 0x38 };
static constexpr uint8_t kAkTblFitE1eDisp[4] = { 0x3b, 0x5f, 0xf0, 0x38 };
static constexpr uint8_t kAkTblFitE61Disp[4] = { 0xd8, 0x5f, 0xf0, 0x38 };

// Pages Z33a / Z33b: dyld_shared_cache WebCore::RenderTableCell::paintCollapsedBorders
//   Same LayoutUnit floor-truncation fix as Safari Cryptex WebCore, for WKWebView apps.
//   Z33a (WebCore+0x1cf000): top (+0x549, 26B, %r14d) & bottom (+0x57c, 28B, -0x8c(%rbp))
//   Z33b (WebCore+0x1d0000): left (+0x2f4, 27B, -0x50(%rbp)) & right (+0x320, 30B, -0x90(%rbp))
static constexpr size_t kWcBdrTopOff    = 0x549;
static constexpr size_t kWcBdrBotOff    = 0x57c;
static constexpr size_t kWcBdrTopAncOff = 0x649;
static constexpr size_t kWcBdrBotAncOff = 0x69c;
static constexpr uint8_t kWcBdrTopAnc[3] = { 0x45, 0x01, 0xd6 };
static constexpr uint8_t kWcBdrBotAnc[7] = { 0x44, 0x2b, 0xb5, 0x74, 0xff, 0xff, 0xff };
static constexpr uint8_t kWcBdrTopOrig[26] = {
	0x66, 0x0f, 0x3a, 0x0a, 0xd2, 0x09, 0xf3, 0x0f, 0x5e, 0xd6, 0x66, 0x0f, 0x57, 0xe4,
	0xf3, 0x0f, 0xc2, 0xe2, 0x04, 0x66, 0x0f, 0x7e, 0xe6, 0x83, 0xe6, 0x01,
};
static constexpr uint8_t kWcBdrTopPatch[26] = {
	0x66, 0x0f, 0x3a, 0x0a, 0xe2, 0x0a, 0x0f, 0x2e, 0xd4, 0x74, 0x03, 0x41, 0xff, 0xc6,
	0xf3, 0x0f, 0x2c, 0xf4, 0x85, 0xf6, 0x40, 0x0f, 0x95, 0xc6, 0x90, 0x90,
};
static constexpr uint8_t kWcBdrBotOrig[28] = {
	0x0f, 0x57, 0xd2, 0x66, 0x0f, 0x3a, 0x0a, 0xd3, 0x09, 0xf3, 0x0f, 0x5e, 0xd6, 0x0f,
	0x57, 0xdb, 0xf3, 0x0f, 0xc2, 0xda, 0x04, 0x66, 0x0f, 0x7e, 0xd9, 0x83, 0xe1, 0x01,
};
static constexpr uint8_t kWcBdrBotPatch[28] = {
	0x66, 0x0f, 0x3a, 0x0a, 0xd3, 0x0a, 0x0f, 0x2e, 0xda, 0x74, 0x06, 0xff, 0x85, 0x74,
	0xff, 0xff, 0xff, 0xf3, 0x0f, 0x2c, 0xca, 0x85, 0xc9, 0x0f, 0x95, 0xc1, 0x90, 0x90,
};

static constexpr size_t kWcBdrLeftOff     = 0x2f4;
static constexpr size_t kWcBdrRightOff    = 0x320;
static constexpr size_t kWcBdrLeftJmpOff  = 0x30f;
static constexpr size_t kWcBdrRightJmpOff = 0x33e;
static constexpr uint8_t kWcBdrLeftJmp[5]  = { 0xe9, 0xa2, 0xf2, 0xff, 0xff };
static constexpr uint8_t kWcBdrRightJmp[5] = { 0xe9, 0x95, 0xf2, 0xff, 0xff };
static constexpr uint8_t kWcBdrLeftOrig[27] = {
	0x66, 0x0f, 0x3a, 0x0a, 0xc0, 0x09, 0xf3, 0x0f, 0x5e, 0xc6, 0x0f, 0x57, 0xd2, 0xf3,
	0x0f, 0xc2, 0xd0, 0x04, 0x66, 0x41, 0x0f, 0x7e, 0xd4, 0x41, 0x83, 0xe4, 0x01,
};
static constexpr uint8_t kWcBdrLeftPatch[27] = {
	0x66, 0x0f, 0x3a, 0x0a, 0xd0, 0x0a, 0x0f, 0x2e, 0xc2, 0x74, 0x03, 0xff, 0x45, 0xb0,
	0xf3, 0x44, 0x0f, 0x2c, 0xe2, 0x45, 0x85, 0xe4, 0x41, 0x0f, 0x95, 0xc4, 0x90,
};
static constexpr uint8_t kWcBdrRightOrig[30] = {
	0x0f, 0x57, 0xc0, 0x66, 0x0f, 0x3a, 0x0a, 0xc1, 0x09, 0xf3, 0x0f, 0x5e, 0xc6, 0x0f,
	0x57, 0xc9, 0xf3, 0x0f, 0xc2, 0xc8, 0x04, 0x66, 0x41, 0x0f, 0x7e, 0xcf, 0x41, 0x83,
	0xe7, 0x01,
};
static constexpr uint8_t kWcBdrRightPatch[30] = {
	0x66, 0x0f, 0x3a, 0x0a, 0xc1, 0x0a, 0x0f, 0x2e, 0xc8, 0x74, 0x06, 0xff, 0x85, 0x70,
	0xff, 0xff, 0xff, 0xf3, 0x44, 0x0f, 0x2c, 0xf8, 0x45, 0x85, 0xff, 0x41, 0x0f, 0x95,
	0xc7, 0x90,
};

static constexpr uint32_t kUplWireFlags = 0x1441;
static constexpr int kVmKernMemoryTag   = 0x14;

static_assert(offsetof(SkaleaPlugin::SkaleaVnopVerifyArgs, a_vp) == 0x08, "vnop_verify a_vp");
static_assert(offsetof(SkaleaPlugin::SkaleaVnopVerifyArgs, a_foffset) == 0x10, "vnop_verify a_foffset");
static_assert(offsetof(SkaleaPlugin::SkaleaVnopVerifyArgs, a_buf) == 0x18, "vnop_verify a_buf");
static_assert(offsetof(SkaleaPlugin::SkaleaVnopVerifyArgs, a_bufsize) == 0x20, "vnop_verify a_bufsize");
static_assert(offsetof(SkaleaPlugin::SkaleaVnopVerifyArgs, a_verifykind) == 0x48, "vnop_verify a_verifykind");

static const char *kPathApfs[] {
	"/System/Library/Extensions/apfs.kext/Contents/MacOS/apfs"
};
static KernelPatcher::KextInfo kKextApfs {
	"com.apple.filesystems.apfs",
	kPathApfs,
	arrsize(kPathApfs),
	{true}, // Loaded = true (already loaded in BootKernelExtensions.kc)
	{},
	KernelPatcher::KextInfo::Unloaded
};

} // namespace

void SkaleaPlugin::init() {
	betaOverride = checkKernelArgument("-skaleabeta");
	wireLock = IOLockAlloc();
	verifyLock = IOLockAlloc();
	queueLock = IOSimpleLockAlloc();
	vnodeCacheLock = IOSimpleLockAlloc();
	if (wireLock && verifyLock && queueLock && vnodeCacheLock) {
		wireCall = thread_call_allocate(wireThreadCall, this);
	}
	if (!wireLock || !verifyLock || !queueLock || !vnodeCacheLock || !wireCall) {
		SYSLOG("skalea", "failed to allocate locks or wiring thread_call");
		return;
	}

	lilu.onPatcherLoadForce([](void *user, KernelPatcher &patcher) {
		static_cast<SkaleaPlugin *>(user)->onPatcherLoad(patcher);
	}, this);

	// The APFS hook only serves the Finder and Screen Sharing patches.
	if (getKernelVersion() == KernelVersion::Tahoe || getKernelVersion() == KernelVersion::Sequoia) {
		lilu.onKextLoad(&kKextApfs, 1, [](void *user, KernelPatcher &patcher, size_t index,
		                                  mach_vm_address_t address, size_t size) {
			static_cast<SkaleaPlugin *>(user)->onApfsLoad(patcher, index, address, size);
		}, this);
	}
}

void SkaleaPlugin::setServiceInstance(IOService *service) {
	serviceInstance = service;
}

void SkaleaPlugin::publishTelemetry() {
	auto *svc = serviceInstance;
	if (!svc)
		return;

	if (getKernelVersion() == KernelVersion::Sequoia) {
		publishSequoiaTelemetry();
		return;
	}

	uint32_t patchedMask = (patchedAlloc ? 1u : 0u)
	                     | (patchedCall ? 2u : 0u)
	                     | (patchedCave ? 4u : 0u)
	                     | (patchedIosurfDest ? 8u : 0u)
	                     | (patchedMetalDest ? 16u : 0u)
	                     | (patchedQcBackdrop ? 32u : 0u)
	                     | (patchedQcLayerImg ? 64u : 0u)
	                     | (patchedSlCaptureCopy ? 128u : 0u)
	                     | (patchedQcRenderShapes ? 256u : 0u)
	                     | (patchedQcPrepLayer ? 512u : 0u)
	                     | (patchedQcLayerImgScale ? 1024u : 0u)
	                     | (patchedQcFilterRoi ? 2048u : 0u)
	                     | (patchedQcSetScale ? 4096u : 0u)
	                     | (patchedSlDrawMeshSize ? 8192u : 0u)
	                     | (patchedSlRenderAffine ? 16384u : 0u)
	                     | (patchedSlRender3D ? 32768u : 0u)
	                     | (patchedQcPrepRoiOpaque ? 65536u : 0u)
	                     | (patchedAkViewInteg ? 131072u : 0u)
	                     | (patchedAkWinAlign ? 262144u : 0u)
	                     | (patchedSlUpdDilate ? 524288u : 0u)
	                     | (patchedAkScrAlign ? 1048576u : 0u)
	                     | (patchedCdScaleRgn ? 2097152u : 0u)
	                     | (patchedCgScaleRgn ? 4194304u : 0u)
	                     | (patchedAkWinPtInteg ? 8388608u : 0u)
	                     | (patchedAkViewPtInteg ? 16777216u : 0u)
	                     | (patchedAkSetFrame ? 33554432u : 0u)
	                     | (patchedAkInitFrame ? 67108864u : 0u)
	                     | (patchedSlMclOffset ? 134217728u : 0u)
	                     | (patchedAkViewAlign ? 268435456u : 0u)
	                     | (patchedCgXformRgn ? 536870912u : 0u)
	                     | (patchedAkPocketSpan ? 1073741824u : 0u);
	uint32_t patchedCount = (patchedAlloc ? 1u : 0u)
	                      + (patchedCall ? 1u : 0u)
	                      + (patchedCave ? 1u : 0u)
	                      + (patchedIosurfDest ? 1u : 0u)
	                      + (patchedMetalDest ? 1u : 0u)
	                      + (patchedQcBackdrop ? 1u : 0u)
	                      + (patchedQcLayerImg ? 1u : 0u)
	                      + (patchedSlCaptureCopy ? 1u : 0u)
	                      + (patchedQcRenderShapes ? 1u : 0u)
	                      + (patchedQcPrepLayer ? 1u : 0u)
	                      + (patchedQcLayerImgScale ? 1u : 0u)
	                      + (patchedQcFilterRoi ? 1u : 0u)
	                      + (patchedQcSetScale ? 1u : 0u)
	                      + (patchedSlDrawMeshSize ? 1u : 0u)
	                      + (patchedSlRenderAffine ? 1u : 0u)
	                      + (patchedSlRender3D ? 1u : 0u)
	                      + (patchedQcPrepRoiOpaque ? 1u : 0u)
	                      + (patchedAkViewInteg ? 1u : 0u)
	                      + (patchedAkWinAlign ? 1u : 0u)
	                      + (patchedSlUpdDilate ? 1u : 0u)
	                      + (patchedAkScrAlign ? 1u : 0u)
	                      + (patchedCdScaleRgn ? 1u : 0u)
	                      + (patchedCgScaleRgn ? 1u : 0u)
	                      + (patchedAkWinPtInteg ? 1u : 0u)
	                      + (patchedAkViewPtInteg ? 1u : 0u)
	                      + (patchedAkSetFrame ? 1u : 0u)
	                      + (patchedAkInitFrame ? 1u : 0u)
	                      + (patchedSlMclOffset ? 1u : 0u)
	                      + (patchedAkViewAlign ? 1u : 0u)
	                      + (patchedCgXformRgn ? 1u : 0u)
	                      + (patchedAkPocketSpan ? 1u : 0u);

	const bool coreActive = patchedAlloc && patchedCall && patchedCave
	                     && patchedIosurfDest && patchedMetalDest
	                     && patchedQcSetScale && patchedQcRenderShapes
	                     && patchedQcPrepLayer && patchedQcPrepRoiOpaque
	                     && patchedSlUpdDilate && patchedAkViewInteg
	                     && patchedCdScaleRgn && patchedCgScaleRgn
	                     && patchedAkWinPtInteg && patchedAkViewPtInteg
	                     && patchedAkSetFrame && patchedAkInitFrame
	                     && patchedSlMclOffset
	                     && patchedAkViewAlign && patchedCgXformRgn
	                     && patchedAkPocketSpan;
	const char *status = "waiting";
	if (buildMatchState == 2) {
		status = "unsupported-build";
	} else if (patchedCount == 31 || coreActive) {
		status = "active";
	} else if (patchedCount > 0) {
		status = "partial";
	}

	svc->setProperty("Skalea_Version", xStringify(MODULE_VERSION));
	svc->setProperty("Skalea_Status", status);
	svc->setProperty("Skalea_Build", matchedBuild[0] ? matchedBuild : "pending");
	svc->setProperty("Skalea_ZenButtons", patchedZenButtons ? "patched" : "inactive");
	svc->setProperty("Skalea_ScreenShare", patchedScreenShare ? "patched" : "inactive");
	svc->setProperty("Skalea_ButtonClip", patchedButtonClip ? "patched" : "inactive");
	svc->setProperty("Skalea_PixelAlignment", patchedDrawing ? "patched" : "inactive");
	svc->setProperty("Skalea_Progress", patchedProgress ? "patched" : "inactive");
	svc->setProperty("Skalea_Checkbox", patchedCheckbox ? "patched" : "inactive");
	svc->setProperty("Skalea_SectionMatch", patchedSectionMatch ? "patched" : "inactive");
	svc->setProperty("Skalea_PocketDepth", patchedPocketDepth ? "patched" : "inactive");
	svc->setProperty("Skalea_LiveResize", patchedLiveResize ? "patched" : "inactive");
	svc->setProperty("Skalea_FinderDrag", patchedFinderDrag ? "patched" : "inactive");
	svc->setProperty("Skalea_FinderThumb", patchedFinderThumb ? "patched" : "inactive");
	svc->setProperty("Skalea_ApfsVerify", hookedApfsVerify ? "hooked" : "inactive");
	svc->setProperty("Skalea_CrackAlign", patchedCrackAlign ? "patched" : "inactive");
	svc->setProperty("Skalea_AkBaseline", patchedAkBaseline ? "patched" : "inactive");
	svc->setProperty("Skalea_ThumbScale", patchedQlThumbScale ? "patched" : "inactive");
	svc->setProperty("Skalea_QcLayerCull", patchedQcLayerCull ? "patched" : "inactive");
	svc->setProperty("Skalea_QcBgSub", patchedQcBgSub ? "patched" : "inactive");
	svc->setProperty("Skalea_QcAsyncFlush", patchedQcAsyncFlush ? "patched" : "inactive");
	svc->setProperty("Skalea_QcMaskEdge", patchedQcMaskEdge ? "patched" : "inactive");
	svc->setProperty("Skalea_SuicRectSize", patchedSuicRectSize ? "patched" : "inactive");
	svc->setProperty("Skalea_SuiRectSize", patchedSuiRectSize ? "patched" : "inactive");
	svc->setProperty("Skalea_QcBlurAccel", patchedQcBlurAccel ? "patched" : "inactive");
	svc->setProperty("Skalea_MpTiles", patchedMpTiles ? "patched" : "inactive");
	svc->setProperty("Skalea_MpHiDpi", patchedMpHiDpi ? "patched" : "inactive");
	svc->setProperty("Skalea_WebCoreTiles", patchedWcTiles ? "patched" : "inactive");
	svc->setProperty("Skalea_TableColPos", patchedTableColPos ? "patched" : "inactive");
	svc->setProperty("Skalea_TableCellAlign", patchedTableCellAlign ? "patched" : "inactive");
	svc->setProperty("Skalea_SimpleImgAlign", patchedSimpleImgAlign ? "patched" : "inactive");
	svc->setProperty("Skalea_TableColFit", patchedTableColFit ? "patched" : "inactive");
	svc->setProperty("Skalea_CoordSpace", patchedCoordSpace ? "patched" : "inactive");
	svc->setProperty("Skalea_CellImgRect", patchedCellImgRect ? "patched" : "inactive");
	svc->setProperty("Skalea_BtnVAdj", patchedBtnVAdj ? "patched" : "inactive");
	svc->setProperty("Skalea_BtnCellSz", patchedBtnCellSz ? "patched" : "inactive");
	svc->setProperty("Skalea_SuicCgDraw", patchedSuicCgDraw ? "patched" : "inactive");
	svc->setProperty("Skalea_SuicRbDraw", patchedSuicRbDraw ? "patched" : "inactive");
	svc->setProperty("Skalea_CdFadeSettle", patchedCdFadeSettle ? "patched" : "inactive");
	svc->setProperty("Skalea_SafariTiles", patchedSafariTiles ? "patched" : "inactive");
	svc->setProperty("Skalea_SafariEdgeTiles", patchedSafariEdgeTiles ? "patched" : "inactive");
	svc->setProperty("Skalea_SafariBorders", patchedSafariBorders ? "patched" : "inactive");
	svc->setProperty("Skalea_WebCoreEdgeTiles", patchedWcEdgeTiles ? "patched" : "inactive");
	svc->setProperty("Skalea_WebCoreBorders",
	                 (patchedWcBordersTopBot && patchedWcBordersLeftRight) ? "patched"
	                 : ((patchedWcBordersTopBot || patchedWcBordersLeftRight) ? "partial" : "inactive"));
	svc->setProperty("Skalea_PatchedPages", patchedCount, 32);
	svc->setProperty("Skalea_PatchedMask", patchedMask, 32);
	svc->setProperty("Skalea_WiredChunks", wiredCount, 32);
	svc->setProperty("Skalea_Scales", "1.125,1.20,1.25,1.333,1.429,1.50,1.60,1.75,1.875");
}

void SkaleaPlugin::publishSequoiaTelemetry() {
	auto *svc = serviceInstance;
	// Before the build is known, or on an unsupported one, every patch shows as inactive.
	const SequoiaTable &table = sequoiaBuildTable ? *sequoiaBuildTable : kSequoiaTables[0];
	uint32_t applied = 0;
	uint32_t total[kSequoiaMaxGroups] {};
	uint32_t done[kSequoiaMaxGroups] {};
	for (size_t i = 0; i < table.entryCount; ++i) {
		total[table.patches[i].group]++;
		if (sequoiaApplied[i]) {
			done[table.patches[i].group]++;
			applied++;
		}
	}

	const char *status = "waiting";
	if (buildMatchState == 2)
		status = "unsupported-build";
	else if (applied == table.entryCount)
		status = "active";
	else if (applied > 0)
		status = "partial";

	svc->setProperty("Skalea_Version", xStringify(MODULE_VERSION));
	svc->setProperty("Skalea_Status", status);
	svc->setProperty("Skalea_Build", matchedBuild[0] ? matchedBuild : "pending");
	for (size_t g = 0; g < table.groupCount; ++g) {
		char key[48];
		snprintf(key, sizeof(key), "Skalea_%s", table.groups[g]);
		svc->setProperty(key, done[g] == total[g] ? "patched" : done[g] ? "partial" : "inactive");
	}
	svc->setProperty("Skalea_ZenButtons", patchedZenButtons ? "patched" : "inactive");
	// Finder and Screen Sharing pages are patched when they are first used.
	static_assert(kStandaloneSiteCount == sizeof(sequoiaStandalone), "one flag per site");
	bool screenShare = false;
	for (size_t i = 0; i < kStandaloneSiteCount; ++i)
		screenShare |= table.sites[i].file != kStandaloneFinder && sequoiaStandalone[i];
	svc->setProperty("Skalea_FinderThumb", sequoiaStandalone[0] ? "patched" : "inactive");
	svc->setProperty("Skalea_FinderDrag", sequoiaStandalone[1] ? "patched" : "inactive");
	svc->setProperty("Skalea_ScreenShare", screenShare ? "patched" : "inactive");
	svc->setProperty("Skalea_ApfsVerify", hookedApfsVerify ? "hooked" : "inactive");
	svc->setProperty("Skalea_AppliedPatches", applied, 32);
	svc->setProperty("Skalea_TotalPatches", table.entryCount, 32);
	svc->setProperty("Skalea_WiredChunks", wiredCount, 32);
	svc->setProperty("Skalea_Scales", "1.125,1.20,1.25,1.333,1.429,1.50,1.60,1.75,1.875");
}

void SkaleaPlugin::onPatcherLoad(KernelPatcher &patcher) {
	auto osVer = patcher.solveSymbol(KernelPatcher::KernelID, "_osversion");
	if (osVer) {
		osVersionPtr = reinterpret_cast<const char *>(osVer);
	} else {
		patcher.clearError();
		SYSLOG("skalea", "failed to resolve _osversion");
	}

	auto ubcSym = patcher.solveSymbol(KernelPatcher::KernelID, "_ubc_getobject");
	if (ubcSym) {
		ubcGetObject = reinterpret_cast<UbcGetObjectFn>(ubcSym);
	} else {
		patcher.clearError();
		SYSLOG("skalea", "failed to resolve _ubc_getobject");
	}

	auto ioplSym = patcher.solveSymbol(KernelPatcher::KernelID, "_vm_object_iopl_request");
	if (ioplSym) {
		vmObjectIoplRequest = reinterpret_cast<VmObjectIoplRequestFn>(ioplSym);
	} else {
		patcher.clearError();
		SYSLOG("skalea", "failed to resolve _vm_object_iopl_request");
	}

	if (!ubcGetObject || !vmObjectIoplRequest) {
		SYSLOG("skalea", "shared-cache wiring symbols missing; aborting hook to prevent SIGBUS");
		return;
	}

	KernelPatcher::RouteRequest shutdownReq {
		"_IOSystemShutdownNotification",
		onSystemShutdown,
		orgSystemShutdown
	};
	if (!patcher.routeMultipleLong(KernelPatcher::KernelID, &shutdownReq, 1, 0, 0, true, false)) {
		patcher.clearError();
		SYSLOG("skalea", "failed to route _IOSystemShutdownNotification; aborting hook");
		return;
	}

	KernelPatcher::RouteRequest csReq {
		"_cs_validate_page",
		onCsValidatePage,
		orgCsValidatePage
	};
	if (!patcher.routeMultipleLong(KernelPatcher::KernelID, &csReq, 1, 0, 0, true, false)) {
		patcher.clearError();
		SYSLOG("skalea", "failed to route _cs_validate_page");
		return;
	}

	KernelPatcher::RouteRequest csRangeReq {
		"_cs_validate_range",
		onCsValidateRange,
		orgCsValidateRange
	};
	// The Finder and Screen Sharing patches need this on Tahoe. On Sequoia file pages
	// arrive one at a time through _cs_validate_page: in the 24H232 kernel only
	// _load_machfile and a function without callers use _cs_validate_range.
	if (getKernelVersion() == KernelVersion::Tahoe &&
	    !patcher.routeMultipleLong(KernelPatcher::KernelID, &csRangeReq, 1, 0, 0, true, false)) {
		patcher.clearError();
		SYSLOG("skalea", "failed to route _cs_validate_range (non-fatal)");
	}

	DBGLOG("skalea", "hooks installed (verified build %s, beta=%d)", kVerifiedBuild, betaOverride ? 1 : 0);
}

void SkaleaPlugin::onApfsLoad(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) {
	if (index != kKextApfs.loadIndex || hookedApfsVerify)
		return;

	KernelPatcher::RouteRequest verifyReq {
		"_apfs_vnop_verify",
		onApfsVnopVerify,
		orgApfsVnopVerify
	};
	if (patcher.routeMultipleLong(index, &verifyReq, 1, address, size, true, false)) {
		hookedApfsVerify = true;
		DBGLOG("skalea", "hooked _apfs_vnop_verify for SSV compressed executable verification");
	} else {
		patcher.clearError();
		SYSLOG("skalea", "failed to route _apfs_vnop_verify (non-fatal)");
	}
	publishTelemetry();
}

bool SkaleaPlugin::checkOsBuild() {
	if (buildMatchState == 1)
		return true;
	if (buildMatchState == 2)
		return false;

	if (!osVersionPtr || osVersionPtr[0] == '\0')
		return false;

	size_t i = 0;
	for (; i < sizeof(matchedBuild) - 1 && osVersionPtr[i] != '\0'; ++i) {
		matchedBuild[i] = osVersionPtr[i];
	}
	matchedBuild[i] = '\0';

	if (i < 5)
		return false;

	// Sequoia patches are fixed offsets, so -skaleabeta cannot widen this.
	if (getKernelVersion() == KernelVersion::Sequoia) {
		sequoiaBuildTable = sequoiaTable(matchedBuild);
		buildMatchState = sequoiaBuildTable ? 1 : 2;
		if (buildMatchState == 2)
			SYSLOG("skalea", "unsupported build %s (no Sequoia patches for it)", matchedBuild);
		return buildMatchState == 1;
	}

	// Tahoe uses Darwin 25 across all 26.x releases. The individual page
	// signatures below still determine which patches can be applied.
	const bool tahoe = getKernelVersion() == KernelVersion::Tahoe &&
		matchedBuild[0] == '2' && matchedBuild[1] == '5' &&
		matchedBuild[2] >= 'A' && matchedBuild[2] <= 'Z' &&
		matchedBuild[3] >= '0' && matchedBuild[3] <= '9';
	if (tahoe || betaOverride) {
		buildMatchState = 1;
		if (!hasKnownLayout(matchedBuild))
			SYSLOG("skalea", "untested build %s; page signatures may only partially match", matchedBuild);
		DBGLOG("skalea", "build %s accepted (beta=%d)", matchedBuild, betaOverride ? 1 : 0);
		return true;
	}

	buildMatchState = 2;
	SYSLOG("skalea", "unsupported build %s (expected macOS Tahoe)", matchedBuild);
	return false;
}

bool SkaleaPlugin::isSharedCacheVnode(vnode_t vp) {
	if (!vp)
		return false;

	const uint32_t vid = vnode_vid(vp);
	const size_t negIdx = (reinterpret_cast<uintptr_t>(vp) >> 6) & (NonScVnodeCacheSize - 1);

	if (vnodeCacheLock) {
		IOSimpleLockLock(vnodeCacheLock);
		for (size_t i = 0; i < scVnodeCount; ++i) {
			if (scVnodes[i].vp == vp && scVnodes[i].vid == vid) {
				IOSimpleLockUnlock(vnodeCacheLock);
				return true;
			}
		}
		if (nonScVnodes[negIdx].vp == vp && nonScVnodes[negIdx].vid == vid) {
			IOSimpleLockUnlock(vnodeCacheLock);
			return false;
		}
		IOSimpleLockUnlock(vnodeCacheLock);
	}

	char path[256];
	int len = static_cast<int>(sizeof(path));
	if (vn_getpath(vp, path, &len) != 0)
		return false;

	const bool matched = UserPatcher::matchSharedCachePath(path);
	if (vnodeCacheLock) {
		IOSimpleLockLock(vnodeCacheLock);
		if (matched) {
			bool present = false;
			for (size_t i = 0; i < scVnodeCount; ++i) {
				if (scVnodes[i].vp == vp && scVnodes[i].vid == vid) {
					present = true;
					break;
				}
			}
			if (!present) {
				if (scVnodeCount < ScVnodeCacheSize) {
					scVnodes[scVnodeCount++] = {vp, vid};
				} else {
					scVnodes[0] = {vp, vid};
				}
			}
		} else {
			nonScVnodes[negIdx] = {vp, vid};
		}
		IOSimpleLockUnlock(vnodeCacheLock);
	}
	return matched;
}

void SkaleaPlugin::enqueueWireChunk(vnode_t vp, uint64_t pageOffset) {
	if (!vp || !queueLock || !wireCall)
		return;

	uint64_t chunkOff = pageOffset & ~(ChunkSize - 1ULL);
	uint32_t vid = vnode_vid(vp);
	bool overflow = false;

	IOSimpleLockLock(queueLock);
	bool exists = false;
	for (size_t i = 0; i < chunkCount; ++i) {
		if (chunks[i].vp == vp && chunks[i].vid == vid && chunks[i].offset == chunkOff) {
			exists = true;
			break;
		}
	}
	if (!exists) {
		if (chunkCount < MaxWiredChunks) {
			auto &c = chunks[chunkCount++];
			c.vp = vp;
			c.vid = vid;
			c.offset = chunkOff;
			c.state = ChunkPending;
			c.attempts = 0;
			c.upl = nullptr;
		} else {
			overflow = true;
		}
	}
	IOSimpleLockUnlock(queueLock);

	if (overflow) {
		SYSLOG("skalea", "wired chunk table full (%zu); chunk 0x%llx not wired", MaxWiredChunks, chunkOff);
	} else {
		// Always wake the wire thread even if the 64KB chunk is already wired by a sibling page
		// so IORegistry telemetry (Skalea_PatchedMask / Skalea_PatchedPages) refreshes immediately.
		thread_call_enter(wireCall);
	}
}

void SkaleaPlugin::wireThreadCall(thread_call_param_t param0, thread_call_param_t) {
	static_cast<SkaleaPlugin *>(param0)->processWireQueue();
}

void SkaleaPlugin::processWireQueue() {
	IOLockLock(wireLock);
	if (shuttingDown) {
		IOLockUnlock(wireLock);
		return;
	}

	IOSimpleLockLock(queueLock);
	size_t count = chunkCount;
	IOSimpleLockUnlock(queueLock);

	bool retryNeeded = false;
	for (size_t i = 0; i < count; ++i) {
		auto &c = chunks[i];
		if (c.state != ChunkPending)
			continue;

		if (vnode_getwithvid(c.vp, c.vid) != 0) {
			c.state = ChunkDone;
			continue;
		}

		int resid = 0;
		int rdErr = vn_rdwr(UIO_READ, c.vp, reinterpret_cast<caddr_t>(readScratch),
		                    static_cast<int>(ChunkSize), static_cast<off_t>(c.offset),
		                    UIO_SYSSPACE, IO_NODELOCKED, kauth_cred_get(), &resid, nullptr);
		if (rdErr == 0) {
			void *obj = ubcGetObject(c.vp, 0);
			void *upl = nullptr;
			if (obj && vmObjectIoplRequest(obj, c.offset, static_cast<uint32_t>(ChunkSize),
			                               &upl, nullptr, nullptr, kUplWireFlags, kVmKernMemoryTag) == 0 && upl) {
				c.upl = upl;
				vnode_ref(c.vp);
				c.state = ChunkWired;
				wiredCount++;
				DBGLOG("skalea", "wired CoreDisplay shared-cache chunk 0x%llx (total=%u)", c.offset, wiredCount);
			} else {
				c.attempts++;
				if (c.attempts >= MaxWireAttempts) {
					SYSLOG("skalea", "giving up wiring chunk 0x%llx after %u attempts", c.offset, c.attempts);
					c.state = ChunkDone;
				} else {
					retryNeeded = true;
				}
			}
		} else {
			c.attempts++;
			if (c.attempts >= MaxWireAttempts) {
				c.state = ChunkDone;
			} else {
				retryNeeded = true;
			}
		}

		vnode_put(c.vp);
	}

	if (retryNeeded && !shuttingDown) {
		uint64_t deadline = 0;
		clock_interval_to_deadline(1, 1000000000U, &deadline);
		thread_call_enter_delayed(wireCall, deadline);
	}

	publishTelemetry();
	IOLockUnlock(wireLock);
}

void SkaleaPlugin::releaseWiredChunks() {
	if (!wireLock)
		return;
	IOLockLock(wireLock);
	if (!shuttingDown) {
		shuttingDown = true;
		if (wireCall)
			thread_call_cancel(wireCall);

		IOSimpleLockLock(queueLock);
		size_t count = chunkCount;
		IOSimpleLockUnlock(queueLock);

		for (size_t i = 0; i < count; ++i) {
			auto &c = chunks[i];
			if (c.state == ChunkWired && c.upl) {
				ubc_upl_commit(c.upl);
				vnode_rele(c.vp);
				c.upl = nullptr;
				c.state = ChunkDone;
			}
		}
	}
	IOLockUnlock(wireLock);
}

void SkaleaPlugin::onSystemShutdown(uint32_t messageType, uint32_t reason) {
	if (reason == 1) {
		skaleaPlugin.releaseWiredChunks();
	}
	FunctionCast(onSystemShutdown, skaleaPlugin.orgSystemShutdown)(messageType, reason);
}

static inline bool overlapsFinderPatch(int64_t foffset, size_t bufsize) {
	if (foffset < 0 || bufsize < 0x1000ULL || bufsize > SkaleaPlugin::VerifyScratchSize)
		return false;
	if ((static_cast<uint64_t>(foffset) & 0xfffULL) != 0 || (bufsize & 0xfffULL) != 0)
		return false;
	const uint64_t start = static_cast<uint64_t>(foffset);
	const uint64_t end = start + bufsize;
	if (end < start)
		return false;
	return (start <= 0x23d000ULL && end >= 0x23e000ULL) ||
	       (start <= 0x4b2000ULL && end >= 0x4b3000ULL) ||
	       (start <= 0x6af000ULL && end >= 0x6b0000ULL);
}

static inline bool overlapsVncPatch(int64_t foffset, size_t bufsize) {
	if (foffset < 0 || bufsize < 0x1000ULL || bufsize > SkaleaPlugin::VerifyScratchSize)
		return false;
	if ((static_cast<uint64_t>(foffset) & 0xfffULL) != 0 || (bufsize & 0xfffULL) != 0)
		return false;
	const uint64_t start = static_cast<uint64_t>(foffset);
	const uint64_t end = start + bufsize;
	if (end < start)
		return false;
	return (start <= 0x24000ULL && end >= 0x25000ULL) ||
	       (start <= 0x25000ULL && end >= 0x26000ULL) ||
	       (start <= 0x55000ULL && end >= 0x56000ULL);
}

static inline bool overlapsSsaPatch(int64_t foffset, size_t bufsize) {
	if (foffset < 0 || bufsize < 0x1000ULL || bufsize > SkaleaPlugin::VerifyScratchSize)
		return false;
	if ((static_cast<uint64_t>(foffset) & 0xfffULL) != 0 || (bufsize & 0xfffULL) != 0)
		return false;
	const uint64_t start = static_cast<uint64_t>(foffset);
	const uint64_t end = start + bufsize;
	if (end < start)
		return false;
	return (start <= 0x2a000ULL && end >= 0x2b000ULL) ||
	       (start <= 0x2b000ULL && end >= 0x2c000ULL);
}

static inline bool overlapsSafariWcPatch(int64_t foffset, size_t bufsize, uint64_t targetPage) {
	if (!targetPage || foffset < 0 || bufsize < 0x1000ULL || bufsize > SkaleaPlugin::VerifyScratchSize)
		return false;
	if ((static_cast<uint64_t>(foffset) & 0xfffULL) != 0 || (bufsize & 0xfffULL) != 0)
		return false;
	const uint64_t start = static_cast<uint64_t>(foffset);
	const uint64_t end = start + bufsize;
	if (end < start)
		return false;
	return start <= targetPage && end >= targetPage + 0x1000ULL;
}

bool SkaleaPlugin::isPatchedSafariWc(const uint8_t *page, uint64_t offset, vnode_t vp) {
	if (!skaleaPlugin.patchedSafariTiles || offset != skaleaPlugin.safariWcPageOff)
		return false;
	if (!pageHasSafariWcPatchedSite(page, skaleaPlugin.safariWcCallOff,
	                                skaleaPlugin.safariWcCave1Off, skaleaPlugin.safariWcCave2Off))
		return false;
	if (vp == skaleaPlugin.safariWcVp && vnode_vid(vp) == skaleaPlugin.safariWcVid)
		return true;
	return isSafariWebCorePath(vp);
}

bool SkaleaPlugin::isPatchedSafariWcEdge(const uint8_t *page, uint64_t offset, vnode_t vp) {
	if (!skaleaPlugin.patchedSafariEdgeTiles || offset != skaleaPlugin.safariWcEdgePageOff)
		return false;
	if (!pageHasSafariWcEdgePatchedSite(page, skaleaPlugin.safariWcEdgeCallOff,
	                                    skaleaPlugin.safariWcEdgeCaveOff))
		return false;
	if (vp == skaleaPlugin.safariWcVp && vnode_vid(vp) == skaleaPlugin.safariWcVid)
		return true;
	return isSafariWebCorePath(vp);
}

bool SkaleaPlugin::isPatchedSafariWcBorder(const uint8_t *page, uint64_t offset, vnode_t vp) {
	if (!skaleaPlugin.patchedSafariBorders || offset != skaleaPlugin.safariWcBorderPageOff)
		return false;
	if (!pageHasSafariWcBorderPatchedSite(page, skaleaPlugin.safariWcBorderSiteOff))
		return false;
	if (vp == skaleaPlugin.safariWcVp && vnode_vid(vp) == skaleaPlugin.safariWcVid)
		return true;
	return isSafariWebCorePath(vp);
}

bool SkaleaPlugin::fixSafariWebCore(uint8_t *page, uint64_t offset, vnode_t vp) {
	if (!isSafariWebCoreWindow(offset))
		return false;
	size_t callOff = 0, cave1Off = 0, cave2Off = 0;
	if (!findSafariWcOrigSites(page, callOff, cave1Off, cave2Off))
		return false;
	if (!isSafariWebCorePath(vp))
		return false;

	skaleaPlugin.safariWcPageOff = offset;
	skaleaPlugin.safariWcCallOff = callOff;
	skaleaPlugin.safariWcCave1Off = cave1Off;
	skaleaPlugin.safariWcCave2Off = cave2Off;
	memcpy(skaleaPlugin.safariWcOrigCave1, page + cave1Off, sizeof(kSafariWcCave1));
	memcpy(skaleaPlugin.safariWcOrigCave2, page + cave2Off, sizeof(kSafariWcCave2));
	skaleaPlugin.safariWcVp = vp;
	skaleaPlugin.safariWcVid = vnode_vid(vp);

	uint8_t c1[sizeof(kSafariWcCave1)];
	memcpy(c1, kSafariWcCave1, sizeof(c1));
	const int32_t relJmp = static_cast<int32_t>(cave2Off) - static_cast<int32_t>(cave1Off + kSafariWcCave1JmpOff + 5);
	memcpy(c1 + kSafariWcCave1JmpOff + 1, &relJmp, sizeof(relJmp));

	uint8_t callPatch[12];
	memcpy(callPatch, kSafariWcCallPatchPrefix, sizeof(kSafariWcCallPatchPrefix));
	const int32_t relCall = static_cast<int32_t>(cave1Off) - static_cast<int32_t>(callOff + 12);
	memcpy(callPatch + 8, &relCall, sizeof(relCall));

	memcpy(page + cave1Off, c1, sizeof(c1));
	memcpy(page + cave2Off, kSafariWcCave2, sizeof(kSafariWcCave2));
	memcpy(page + callOff, callPatch, sizeof(callPatch));

	__sync_synchronize();
	if (!skaleaPlugin.patchedSafariTiles) {
		skaleaPlugin.patchedSafariTiles = true;
		if (skaleaPlugin.wireCall)
			thread_call_enter(skaleaPlugin.wireCall);
	}
	DBGLOG("skalea", "patched Safari Cryptex WebCore TileGrid at page 0x%llx", offset);
	return true;
}

bool SkaleaPlugin::fixSafariWebCoreEdgeTiles(uint8_t *page, uint64_t offset, vnode_t vp) {
	if (!isSafariWebCoreWindow(offset))
		return false;
	size_t callOff = 0, caveOff = 0;
	if (!findSafariWcEdgeOrigSites(page, callOff, caveOff))
		return false;
	if (!isSafariWebCorePath(vp))
		return false;

	skaleaPlugin.safariWcEdgePageOff = offset;
	skaleaPlugin.safariWcEdgeCallOff = callOff;
	skaleaPlugin.safariWcEdgeCaveOff = caveOff;
	memcpy(skaleaPlugin.safariWcEdgeOrigCave, page + caveOff, sizeof(kSafariWcEdgeCave));
	skaleaPlugin.safariWcVp = vp;
	skaleaPlugin.safariWcVid = vnode_vid(vp);

	uint8_t callPatch[11];
	memcpy(callPatch, kSafariWcEdgeCallPrefix, sizeof(kSafariWcEdgeCallPrefix));
	const int32_t relCall = static_cast<int32_t>(caveOff) - static_cast<int32_t>(callOff + 11);
	memcpy(callPatch + 7, &relCall, sizeof(relCall));

	memcpy(page + caveOff, kSafariWcEdgeCave, sizeof(kSafariWcEdgeCave));
	memcpy(page + callOff, callPatch, sizeof(callPatch));

	__sync_synchronize();
	if (!skaleaPlugin.patchedSafariEdgeTiles) {
		skaleaPlugin.patchedSafariEdgeTiles = true;
		if (skaleaPlugin.wireCall)
			thread_call_enter(skaleaPlugin.wireCall);
	}
	DBGLOG("skalea", "patched Safari Cryptex WebCore TileGrid edge tiles at page 0x%llx", offset);
	return true;
}

bool SkaleaPlugin::fixSafariWebCoreBorders(uint8_t *page, uint64_t offset, vnode_t vp) {
	if (!isSafariWebCoreWindow(offset))
		return false;
	size_t siteOff = 0;
	if (!findSafariWcBorderOrigSite(page, siteOff))
		return false;
	if (!isSafariWebCorePath(vp))
		return false;

	skaleaPlugin.safariWcBorderPageOff = offset;
	skaleaPlugin.safariWcBorderSiteOff = siteOff;
	skaleaPlugin.safariWcVp = vp;
	skaleaPlugin.safariWcVid = vnode_vid(vp);

	memcpy(page + siteOff + 0x0c, kSafariWcBdrTopPatch, sizeof(kSafariWcBdrTopPatch));
	memcpy(page + siteOff + 0x47, kSafariWcBdrBotPatch, sizeof(kSafariWcBdrBotPatch));
	memcpy(page + siteOff + 0x87, kSafariWcBdrLeftPatch, sizeof(kSafariWcBdrLeftPatch));
	memcpy(page + siteOff + 0xcd, kSafariWcBdrRightPatch, sizeof(kSafariWcBdrRightPatch));

	__sync_synchronize();
	if (!skaleaPlugin.patchedSafariBorders) {
		skaleaPlugin.patchedSafariBorders = true;
		if (skaleaPlugin.wireCall)
			thread_call_enter(skaleaPlugin.wireCall);
	}
	DBGLOG("skalea", "patched Safari Cryptex WebCore paintCollapsedBorders at page 0x%llx", offset);
	return true;
}

// Finder, AppleVNCServer and ScreensharingAgent are APFS-compressed (UF_COMPRESSED / decmpfs)
// executables on the Sealed System Volume. When macOS evicts a neighboring clean page (e.g.
// during sleep/memory pressure) while a Skalea-patched page in the same 16 KB verification
// block stays resident in UBC, decmpfs_pagein_compressed calls apfs_vnop_verify over the full
// 16 KB UPL buffer. Without this hook, APFS SSV SHA-256 verification fails with EBADMSG (94)
// and kills the process with SIGBUS. We copy the buffer into a private scratch buffer, restore
// ONLY our exact verified patch bytes in that private copy (never touching live UBC RAM), and
// let Apple's full cryptographic SSV verification run on the restored block.
int SkaleaPlugin::onApfsVnopVerify(SkaleaVnopVerifyArgs *ap) {
	if (getKernelVersion() == KernelVersion::Sequoia)
		return onSequoiaVnopVerify(ap);

	if (ap && ap->a_vp && ap->a_buf && skaleaPlugin.verifyLock && skaleaPlugin.checkOsBuild()) {
		const bool isFinder = (skaleaPlugin.patchedFinderDrag || skaleaPlugin.patchedFinderThumb) &&
		                      ap->a_vp == skaleaPlugin.finderVp &&
		                      vnode_vid(ap->a_vp) == skaleaPlugin.finderVid &&
		                      overlapsFinderPatch(ap->a_foffset, ap->a_bufsize);
		const bool isVnc = skaleaPlugin.patchedScreenShare &&
		                   ap->a_vp == skaleaPlugin.vncVp &&
		                   vnode_vid(ap->a_vp) == skaleaPlugin.vncVid &&
		                   overlapsVncPatch(ap->a_foffset, ap->a_bufsize);
		const bool isSsa = skaleaPlugin.patchedScreenShare &&
		                   ap->a_vp == skaleaPlugin.ssaVp &&
		                   vnode_vid(ap->a_vp) == skaleaPlugin.ssaVid &&
		                   overlapsSsaPatch(ap->a_foffset, ap->a_bufsize);
		const bool isSafariWc = (skaleaPlugin.patchedSafariTiles || skaleaPlugin.patchedSafariEdgeTiles ||
		                         skaleaPlugin.patchedSafariBorders) &&
		                        ap->a_vp == skaleaPlugin.safariWcVp &&
		                        vnode_vid(ap->a_vp) == skaleaPlugin.safariWcVid &&
		                        (overlapsSafariWcPatch(ap->a_foffset, ap->a_bufsize, skaleaPlugin.safariWcPageOff) ||
		                         overlapsSafariWcPatch(ap->a_foffset, ap->a_bufsize, skaleaPlugin.safariWcEdgePageOff) ||
		                         overlapsSafariWcPatch(ap->a_foffset, ap->a_bufsize, skaleaPlugin.safariWcBorderPageOff));
		if (isFinder || isVnc || isSsa || isSafariWc) {
			const uint64_t start = static_cast<uint64_t>(ap->a_foffset);
			bool hasPatchedPage = false;
			for (size_t off = 0; off + 0x1000ULL <= ap->a_bufsize; off += 0x1000ULL) {
				const uint64_t pgOff = start + off;
				const uint8_t *pg = ap->a_buf + off;
				if ((isFinder &&
				     ((pgOff == 0x23d000ULL && skaleaPlugin.patchedFinderThumb &&
				       isPatchedFinderThumbBytes(pg, pgOff, skaleaPlugin.matchedBuild)) ||
				      ((pgOff == 0x4b2000ULL || pgOff == 0x6af000ULL) && skaleaPlugin.patchedFinderDrag &&
				       isPatchedFinderDragBytes(pg, pgOff, skaleaPlugin.matchedBuild)))) ||
				    (isVnc && isPatchedVncBytes(pg, pgOff, skaleaPlugin.matchedBuild)) ||
				    (isSsa && isPatchedSsaBytes(pg, pgOff, skaleaPlugin.matchedBuild)) ||
				    (isSafariWc &&
				     ((skaleaPlugin.patchedSafariTiles && pgOff == skaleaPlugin.safariWcPageOff &&
				       pageHasSafariWcPatchedSite(pg, skaleaPlugin.safariWcCallOff,
				                                  skaleaPlugin.safariWcCave1Off, skaleaPlugin.safariWcCave2Off)) ||
				      (skaleaPlugin.patchedSafariEdgeTiles && pgOff == skaleaPlugin.safariWcEdgePageOff &&
				       pageHasSafariWcEdgePatchedSite(pg, skaleaPlugin.safariWcEdgeCallOff,
				                                      skaleaPlugin.safariWcEdgeCaveOff)) ||
				      (skaleaPlugin.patchedSafariBorders && pgOff == skaleaPlugin.safariWcBorderPageOff &&
				       pageHasSafariWcBorderPatchedSite(pg, skaleaPlugin.safariWcBorderSiteOff))))) {
					hasPatchedPage = true;
					break;
				}
			}

			if (hasPatchedPage) {
				IOLockLock(skaleaPlugin.verifyLock);
				memcpy(skaleaPlugin.verifyScratch, ap->a_buf, ap->a_bufsize);
				for (size_t off = 0; off + 0x1000ULL <= ap->a_bufsize; off += 0x1000ULL) {
					const uint64_t pgOff = start + off;
					uint8_t *pg = skaleaPlugin.verifyScratch + off;
					if (isFinder) {
						if (pgOff == 0x23d000ULL && skaleaPlugin.patchedFinderThumb &&
						    isPatchedFinderThumbBytes(pg, pgOff, skaleaPlugin.matchedBuild)) {
							constexpr size_t pOff = 0x257 - 0x237;
							memcpy(pg + 0x257, kFinderThumbOrig + pOff, sizeof(kFinderThumbJmp));
						} else if (pgOff == 0x4b2000ULL && skaleaPlugin.patchedFinderDrag &&
						           isPatchedFinderDragBytes(pg, pgOff, skaleaPlugin.matchedBuild)) {
							constexpr size_t pOff = 0xef5 - 0xe27;
							memcpy(pg + 0xef5, kFinderDragOrig + pOff, sizeof(kFinderNoWindow));
						} else if (pgOff == 0x6af000ULL && skaleaPlugin.patchedFinderDrag &&
						           isPatchedFinderDragBytes(pg, pgOff, skaleaPlugin.matchedBuild)) {
							constexpr size_t pOff = 0x6f0 - 0x6ad;
							memcpy(pg + 0x6f0, kFinderUpdateOrig + pOff, sizeof(kFinderNop5));
						}
					} else if (isVnc && isPatchedVncBytes(pg, pgOff, skaleaPlugin.matchedBuild)) {
						if (pgOff == 0x24000ULL)
							memcpy(pg + 0x0e6, kVncSite1Orig, sizeof(kVncSite1Orig));
						else if (pgOff == 0x25000ULL)
							memcpy(pg + 0x39a, kVncSite2Orig, sizeof(kVncSite2Orig));
						else if (pgOff == 0x55000ULL)
							memcpy(pg + 0x762, kVncSite3Orig, sizeof(kVncSite3Orig));
					} else if (isSsa && isPatchedSsaBytes(pg, pgOff, skaleaPlugin.matchedBuild)) {
						if (pgOff == 0x2a000ULL) {
							memcpy(pg + 0xb62, kSsaSite1Orig, sizeof(kSsaSite1Orig));
							memcpy(pg + 0xe0f, kSsaSite2Orig, sizeof(kSsaSite2Orig));
						} else if (pgOff == 0x2b000ULL) {
							memcpy(pg + 0xf32, kSsaSite3Orig, sizeof(kSsaSite3Orig));
						}
					} else if (isSafariWc) {
						if (skaleaPlugin.patchedSafariTiles && pgOff == skaleaPlugin.safariWcPageOff &&
						    pageHasSafariWcPatchedSite(pg, skaleaPlugin.safariWcCallOff,
						                               skaleaPlugin.safariWcCave1Off, skaleaPlugin.safariWcCave2Off)) {
							memcpy(pg + skaleaPlugin.safariWcCallOff, kSafariWcOrigCall12, sizeof(kSafariWcOrigCall12));
							memcpy(pg + skaleaPlugin.safariWcCave1Off, skaleaPlugin.safariWcOrigCave1, sizeof(kSafariWcCave1));
							memcpy(pg + skaleaPlugin.safariWcCave2Off, skaleaPlugin.safariWcOrigCave2, sizeof(kSafariWcCave2));
						} else if (skaleaPlugin.patchedSafariEdgeTiles && pgOff == skaleaPlugin.safariWcEdgePageOff &&
						           pageHasSafariWcEdgePatchedSite(pg, skaleaPlugin.safariWcEdgeCallOff,
						                                          skaleaPlugin.safariWcEdgeCaveOff)) {
							memcpy(pg + skaleaPlugin.safariWcEdgeCallOff, kSafariWcEdgeOrig11, sizeof(kSafariWcEdgeOrig11));
							memcpy(pg + skaleaPlugin.safariWcEdgeCaveOff, skaleaPlugin.safariWcEdgeOrigCave, sizeof(kSafariWcEdgeCave));
						} else if (skaleaPlugin.patchedSafariBorders && pgOff == skaleaPlugin.safariWcBorderPageOff &&
						           pageHasSafariWcBorderPatchedSite(pg, skaleaPlugin.safariWcBorderSiteOff)) {
							const size_t s = skaleaPlugin.safariWcBorderSiteOff;
							memcpy(pg + s + 0x0c, kSafariWcBdrTopOrig, sizeof(kSafariWcBdrTopOrig));
							memcpy(pg + s + 0x47, kSafariWcBdrBotOrig, sizeof(kSafariWcBdrBotOrig));
							memcpy(pg + s + 0x87, kSafariWcBdrLeftOrig, sizeof(kSafariWcBdrLeftOrig));
							memcpy(pg + s + 0xcd, kSafariWcBdrRightOrig, sizeof(kSafariWcBdrRightOrig));
						}
					}
				}
				SkaleaVnopVerifyArgs copyArgs = *ap;
				copyArgs.a_buf = skaleaPlugin.verifyScratch;
				const int err = FunctionCast(onApfsVnopVerify, skaleaPlugin.orgApfsVnopVerify)(&copyArgs);
				IOLockUnlock(skaleaPlugin.verifyLock);
				return err;
			}
		}
	}

	return FunctionCast(onApfsVnopVerify, skaleaPlugin.orgApfsVnopVerify)(ap);
}

// Sequoia recognizes the patched pages by their exact bytes and offset alone, so no
// vnode has to be tracked. APFS still hashes everything else as it is on disk.
int SkaleaPlugin::onSequoiaVnopVerify(SkaleaVnopVerifyArgs *ap) {
	// vnop_verify_args ends before a_verifykind here (72 bytes, 24H232 KDK).
	constexpr size_t argsSize = offsetof(SkaleaVnopVerifyArgs, a_verifykind);
	static_assert(argsSize == 72, "Sequoia vnop_verify_args size");

	// A verification context covers one exact range, so such a call must not be split.
	if (ap && ap->a_vp && ap->a_buf && ap->a_foffset >= 0 && skaleaPlugin.verifyLock &&
	    (ap->a_bufsize <= VerifyScratchSize || !ap->a_verify_ctxp) &&
	    skaleaPlugin.checkOsBuild() &&
	    standaloneHasPatch(sequoiaBuildTable->sites, ap->a_buf, static_cast<uint64_t>(ap->a_foffset), ap->a_bufsize)) {
		SkaleaVnopVerifyArgs part {};
		memcpy(&part, ap, argsSize);
		IOLockLock(skaleaPlugin.verifyLock);
		const int err = standaloneVerify(sequoiaBuildTable->sites, ap->a_buf, static_cast<uint64_t>(ap->a_foffset), ap->a_bufsize,
			skaleaPlugin.verifyScratch, VerifyScratchSize,
			[&part](uint64_t offset, const uint8_t *data, size_t size) {
				part.a_foffset = static_cast<int64_t>(offset);
				part.a_buf = const_cast<uint8_t *>(data);
				part.a_bufsize = size;
				return FunctionCast(onApfsVnopVerify, skaleaPlugin.orgApfsVnopVerify)(&part);
			});
		IOLockUnlock(skaleaPlugin.verifyLock);
		return err;
	}

	return FunctionCast(onApfsVnopVerify, skaleaPlugin.orgApfsVnopVerify)(ap);
}

// A patched page is validated again while it stays resident. vn_getpath can fail then, and
// hashing our bytes would get the process killed, so a vnode is looked up by path only once.
// Callers patch a page only after this returned true, so a patched vnode is remembered.
bool SkaleaPlugin::isStandaloneVnode(unsigned file, vnode_t vp) {
	static_assert(sizeof(standaloneVnodes) / sizeof(VnodeCacheEntry) == kStandaloneFileCount, "one vnode per file");
	const uint32_t vid = vnode_vid(vp);
	IOSimpleLockLock(vnodeCacheLock);
	const bool known = standaloneVnodes[file].vp == vp && standaloneVnodes[file].vid == vid;
	IOSimpleLockUnlock(vnodeCacheLock);
	if (known)
		return true;

	char path[256];
	int len = sizeof(path);
	if (vn_getpath(vp, path, &len) != 0 || strcmp(path, kStandalonePaths[file]) != 0)
		return false;
	IOSimpleLockLock(vnodeCacheLock);
	standaloneVnodes[file] = {vp, vid};
	IOSimpleLockUnlock(vnodeCacheLock);
	return true;
}

static inline bool isStandalonePatchRange(uint64_t start, const void *data, size_t size) {
	if (size < 0x1000ULL)
		return false;
	const uint64_t end = start + size;
	if (end < start)
		return false;
	if ((start <= 0x24000ULL && end >= 0x25000ULL) ||
	    (start <= 0x25000ULL && end >= 0x26000ULL) ||
	    (start <= 0x2a000ULL && end >= 0x2b000ULL) ||
	    (start <= 0x2b000ULL && end >= 0x2c000ULL) ||
	    (start <= 0x55000ULL && end >= 0x56000ULL) ||
	    (start <= 0x23d000ULL && end >= 0x23e000ULL) ||
	    (start <= 0x4b2000ULL && end >= 0x4b3000ULL) ||
	    (start <= 0x6af000ULL && end >= 0x6b0000ULL))
		return true;
	if (start < 0x1800000ULL && end > 0x400000ULL) {
		const auto *base = static_cast<const uint8_t *>(data);
		for (size_t off = 0; off + 0x1000ULL <= size; off += 0x1000ULL) {
			if (isSafariWebCoreWindow(start + off) &&
			    (pageLooksLikeSafariWcSite(base + off) ||
			     pageLooksLikeSafariWcEdgeSite(base + off) ||
			     pageLooksLikeSafariWcBorderSite(base + off)))
				return true;
		}
	}
	if (start < 0x2800000ULL && end > 0x1000000ULL) {
		const auto *base = static_cast<const uint8_t *>(data);
		for (size_t off = 0; off + 0x1000ULL <= size; off += 0x1000ULL) {
			if (isGeckoXulWindow(start + off) &&
			    (pageHasZenSite(base + off, false) || pageHasZenSite(base + off, true)))
				return true;
		}
	}
	return false;
}

int SkaleaPlugin::onCsValidateRange(vnode_t vp, void *pager, uint64_t rangeOffset,
                                    const void *data, size_t size, unsigned *tainted) {
	if (vp && data && isStandalonePatchRange(rangeOffset, data, size) &&
	    skaleaPlugin.checkOsBuild() && !skaleaPlugin.isSharedCacheVnode(vp)) {
		// Validate per 4 KB page so multi-page cluster validations (e.g. 16 KB ranges
		// spanning an already-patched Finder/Zen page alongside a newly faulted neighbor
		// page) never call orgCsValidateRange on our patched page and poison the whole
		// cluster with SIGBUS / KERN_MEMORY_ERROR.
		auto *base = const_cast<uint8_t *>(static_cast<const uint8_t *>(data));
		unsigned accTainted = 0;
		for (size_t off = 0; off < size; ) {
			const size_t step = (size - off >= 0x1000ULL) ? 0x1000ULL : (size - off);
			const uint64_t pgOff = rangeOffset + off;
			uint8_t *pg = base + off;

			if (step == 0x1000ULL &&
			    ((skaleaPlugin.patchedFinderDrag &&
			      isPatchedFinderDrag(pg, pgOff, skaleaPlugin.matchedBuild, vp)) ||
			     (skaleaPlugin.patchedFinderThumb &&
			      isPatchedFinderThumb(pg, pgOff, skaleaPlugin.matchedBuild, vp)) ||
			     (skaleaPlugin.patchedScreenShare &&
			      (isPatchedVnc(pg, pgOff, skaleaPlugin.matchedBuild, vp) ||
			       isPatchedSsa(pg, pgOff, skaleaPlugin.matchedBuild, vp))) ||
			     (skaleaPlugin.patchedZenButtons &&
			      isPatchedZenButtons(pg, pgOff, skaleaPlugin.matchedBuild, vp)) ||
			     (skaleaPlugin.patchedSafariTiles &&
			      isPatchedSafariWc(pg, pgOff, vp)) ||
			     (skaleaPlugin.patchedSafariEdgeTiles &&
			      isPatchedSafariWcEdge(pg, pgOff, vp)) ||
			     (skaleaPlugin.patchedSafariBorders &&
			      isPatchedSafariWcBorder(pg, pgOff, vp)))) {
				off += step;
				continue;
			}

			unsigned subTainted = 0;
			const int subOk = FunctionCast(onCsValidateRange, skaleaPlugin.orgCsValidateRange)(
				vp, pager, pgOff, pg, step, &subTainted);
			accTainted |= subTainted;
			if (!subOk || (subTainted & 3u) != 0) {
				if (tainted) *tainted = accTainted;
				return subOk;
			}

			if (step == 0x1000ULL) {
				if (pgOff == 0x24000ULL || pgOff == 0x25000ULL || pgOff == 0x55000ULL) {
					if (fixAppleVnc(pg, pgOff, skaleaPlugin.matchedBuild, vp)) {
						skaleaPlugin.vncVp = vp;
						skaleaPlugin.vncVid = vnode_vid(vp);
						if (!skaleaPlugin.patchedScreenShare) {
							skaleaPlugin.patchedScreenShare = true;
							if (skaleaPlugin.wireCall)
								thread_call_enter(skaleaPlugin.wireCall);
						}
					}
				} else if (pgOff == 0x2a000ULL || pgOff == 0x2b000ULL) {
					if (fixScreensharingAgent(pg, pgOff, skaleaPlugin.matchedBuild, vp)) {
						skaleaPlugin.ssaVp = vp;
						skaleaPlugin.ssaVid = vnode_vid(vp);
						if (!skaleaPlugin.patchedScreenShare) {
							skaleaPlugin.patchedScreenShare = true;
							if (skaleaPlugin.wireCall)
								thread_call_enter(skaleaPlugin.wireCall);
						}
					}
				} else if (pgOff == 0x23d000ULL) {
					if (fixFinderThumb(pg, pgOff, skaleaPlugin.matchedBuild, vp)) {
						skaleaPlugin.finderVp = vp;
						skaleaPlugin.finderVid = vnode_vid(vp);
						skaleaPlugin.patchedFinderThumb = true;
					}
				} else if (pgOff == 0x4b2000ULL || pgOff == 0x6af000ULL) {
					if (fixFinderDrag(pg, pgOff, skaleaPlugin.matchedBuild, vp)) {
						skaleaPlugin.finderVp = vp;
						skaleaPlugin.finderVid = vnode_vid(vp);
						skaleaPlugin.patchedFinderDrag = true;
					}
				} else if (isGeckoXulWindow(pgOff)) {
					if (fixZenButtons(pg, pgOff, skaleaPlugin.matchedBuild, vp))
						skaleaPlugin.patchedZenButtons = true;
				}
				if (isSafariWebCoreWindow(pgOff)) {
					if (!fixSafariWebCore(pg, pgOff, vp))
						if (!fixSafariWebCoreEdgeTiles(pg, pgOff, vp))
							fixSafariWebCoreBorders(pg, pgOff, vp);
				}
			}
			off += step;
		}
		if (tainted) *tainted = accTainted;
		return 1;
	}

	return FunctionCast(onCsValidateRange, skaleaPlugin.orgCsValidateRange)(
		vp, pager, rangeOffset, data, size, tainted);
}

void SkaleaPlugin::onCsValidatePage(vnode_t vp, void *pager, uint64_t pageOffset,
                                    const void *data, int *validated, int *tainted, int *nx) {
	// If XNU re-validates a standalone Finder/Zen page already patched by Skalea in UBC
	// (e.g. after relaunching Finder), accept our exact patched signature BEFORE calling
	// orgCsValidatePage so XNU never hashes our patch bytes and taints the vnode's cs_blob.
	// Return 0xf (VMP_CS_ALL_TRUE) for *validated to match _cs_validate_page on Tahoe x86_64.
	if (vp && data && skaleaPlugin.checkOsBuild() && !skaleaPlugin.isSharedCacheVnode(vp)) {
		const auto *roPage = static_cast<const uint8_t *>(data);
		if (getKernelVersion() == KernelVersion::Sequoia && skaleaPlugin.hookedApfsVerify && sequoiaBuildTable) {
			auto *site = standaloneFind(sequoiaBuildTable->sites, roPage, pageOffset, true);
			if (site && skaleaPlugin.isStandaloneVnode(site->file, vp)) {
				if (validated) *validated = 0xf;
				if (tainted) *tainted = 0;
				if (nx) *nx = 0;
				return;
			}
		}
		if ((skaleaPlugin.patchedFinderDrag &&
		     isPatchedFinderDrag(roPage, pageOffset, skaleaPlugin.matchedBuild, vp)) ||
		    (skaleaPlugin.patchedFinderThumb &&
		     isPatchedFinderThumb(roPage, pageOffset, skaleaPlugin.matchedBuild, vp)) ||
		    (skaleaPlugin.patchedScreenShare &&
		     (isPatchedVnc(roPage, pageOffset, skaleaPlugin.matchedBuild, vp) ||
		      isPatchedSsa(roPage, pageOffset, skaleaPlugin.matchedBuild, vp))) ||
		    (skaleaPlugin.patchedZenButtons &&
		     isPatchedZenButtons(roPage, pageOffset, skaleaPlugin.matchedBuild, vp)) ||
		    (skaleaPlugin.patchedSafariTiles &&
		     isPatchedSafariWc(roPage, pageOffset, vp)) ||
		    (skaleaPlugin.patchedSafariEdgeTiles &&
		     isPatchedSafariWcEdge(roPage, pageOffset, vp)) ||
		    (skaleaPlugin.patchedSafariBorders &&
		     isPatchedSafariWcBorder(roPage, pageOffset, vp))) {
			if (validated) *validated = 0xf;
			if (tainted) *tainted = 0;
			if (nx) *nx = 0;
			return;
		}
	}

	FunctionCast(onCsValidatePage, skaleaPlugin.orgCsValidatePage)(vp, pager, pageOffset, data, validated, tainted, nx);

	if (!vp || !data)
		return;
	if (!skaleaPlugin.checkOsBuild())
		return;
	auto *page = const_cast<uint8_t *>(static_cast<const uint8_t *>(data));
	if (!skaleaPlugin.isSharedCacheVnode(vp)) {
		// Never wire standalone executable vnodes (Finder/Zen/ScreenSharing) with vm_object_iopl_request:
		// holding an uncommitted IO-wired UPL + vnode_ref on a platform executable poisons
		// subsequent relaunches with SIGKILL (Code Signature Invalid) at base+0x0.
		// If a clean page is ever evicted, macOS re-reads it from disk and
		// onCsValidatePage / onCsValidateRange re-applies the self-contained patch cleanly.
		if (validated && *validated && tainted && !*tainted && nx && !*nx) {
			// Without the APFS hook a patched page would later fail verification (SIGBUS).
			if (getKernelVersion() == KernelVersion::Sequoia && skaleaPlugin.hookedApfsVerify) {
				auto *site = standaloneFind(sequoiaBuildTable->sites, page, pageOffset, false);
				if (site && skaleaPlugin.isStandaloneVnode(site->file, vp)) {
					standaloneApply(*site, page);
					bool &done = skaleaPlugin.sequoiaStandalone[site - sequoiaBuildTable->sites];
					if (!done) {
						done = true;
						if (skaleaPlugin.wireCall)
							thread_call_enter(skaleaPlugin.wireCall);
					}
					return;
				}
			}
			if (fixAppleVnc(page, pageOffset, skaleaPlugin.matchedBuild, vp)) {
				skaleaPlugin.vncVp = vp;
				skaleaPlugin.vncVid = vnode_vid(vp);
				if (!skaleaPlugin.patchedScreenShare) {
					skaleaPlugin.patchedScreenShare = true;
					if (skaleaPlugin.wireCall)
						thread_call_enter(skaleaPlugin.wireCall);
				}
				return;
			}
			if (fixScreensharingAgent(page, pageOffset, skaleaPlugin.matchedBuild, vp)) {
				skaleaPlugin.ssaVp = vp;
				skaleaPlugin.ssaVid = vnode_vid(vp);
				if (!skaleaPlugin.patchedScreenShare) {
					skaleaPlugin.patchedScreenShare = true;
					if (skaleaPlugin.wireCall)
						thread_call_enter(skaleaPlugin.wireCall);
				}
				return;
			}
			if (fixZenButtons(page, pageOffset, skaleaPlugin.matchedBuild, vp)) {
				// Sequoia has no later event that would publish this.
				const bool first = !skaleaPlugin.patchedZenButtons;
				skaleaPlugin.patchedZenButtons = true;
				if (first && getKernelVersion() == KernelVersion::Sequoia && skaleaPlugin.wireCall)
					thread_call_enter(skaleaPlugin.wireCall);
				return;
			}
			if (fixSafariWebCore(page, pageOffset, vp) ||
			    fixSafariWebCoreEdgeTiles(page, pageOffset, vp) ||
			    fixSafariWebCoreBorders(page, pageOffset, vp)) {
				return;
			}
			if (fixFinderThumb(page, pageOffset, skaleaPlugin.matchedBuild, vp)) {
				skaleaPlugin.finderVp = vp;
				skaleaPlugin.finderVid = vnode_vid(vp);
				skaleaPlugin.patchedFinderThumb = true;
				return;
			}
			if (fixFinderDrag(page, pageOffset, skaleaPlugin.matchedBuild, vp)) {
				skaleaPlugin.finderVp = vp;
				skaleaPlugin.finderVid = vnode_vid(vp);
				skaleaPlugin.patchedFinderDrag = true;
			}
		}
		return;
	}

	if (getKernelVersion() == KernelVersion::Sequoia) {
		if (sequoiaApply(*sequoiaBuildTable, page, pageOffset >> 12, skaleaPlugin.sequoiaApplied))
			skaleaPlugin.enqueueWireChunk(vp, pageOffset);
		return;
	}

	bool modified = false;

	if (memcmp(page + 0x0a5, kButtonClipOriginal, sizeof(kButtonClipOriginal)) == 0 &&
	    strcmp(skaleaPlugin.matchedBuild, kTahoe2675) == 0) {
		memcpy(page + 0x13e, kButtonClipHeight, sizeof(kButtonClipHeight));
		skaleaPlugin.patchedButtonClip = true;
		skaleaPlugin.enqueueWireChunk(vp, pageOffset);
		return;
	}

	if (memcmp(page + 0xb00, kDrawingFactory, sizeof(kDrawingFactory)) == 0 &&
	    strcmp(skaleaPlugin.matchedBuild, kTahoe2675) == 0) {
		memcpy(page + 0xb92, kDrawingAlign, sizeof(kDrawingAlign));
		skaleaPlugin.patchedDrawing = true;
		skaleaPlugin.enqueueWireChunk(vp, pageOffset);
		return;
	}

	if (memcmp(page + 0x4ed, kProgressFrameOriginal, sizeof(kProgressFrameOriginal)) == 0 &&
	    memcmp(page + 0x5a8, kProgressOriginal, sizeof(kProgressOriginal)) == 0 &&
	    strcmp(skaleaPlugin.matchedBuild, kTahoe2675) == 0) {
		memcpy(page + 0x507, kProgressFrame, sizeof(kProgressFrame));
		memcpy(page + 0x5b7, kProgressScale, sizeof(kProgressScale));
		skaleaPlugin.patchedProgress = true;
		skaleaPlugin.enqueueWireChunk(vp, pageOffset);
		return;
	}

	// CoreUI DrawOnePartElementFromRenditionWithOperation. Leave both
	// system calls and their original return addresses intact.
	if (matchesLayout(page + 0x4d5, kCheckOriginal, skaleaPlugin.matchedBuild, 0x5d, 0x66) &&
	    hasKnownLayout(skaleaPlugin.matchedBuild)) {
		memcpy(page + 0x4d5, kCheckSetup, sizeof(kCheckSetup));
		memcpy(page + 0x53e, kCheckGeometry, sizeof(kCheckGeometry));
		skaleaPlugin.patchedCheckbox = true;
		skaleaPlugin.enqueueWireChunk(vp, pageOffset);
		return;
	}

	// Page Z10. Validate both the replacement site and branch destination.
	if (memcmp(page + 0x2b6, kSectionMatchOriginal, sizeof(kSectionMatchOriginal)) == 0 &&
	    hasKnownLayout(skaleaPlugin.matchedBuild)) {
		const auto *patch = strcmp(skaleaPlugin.matchedBuild, kTahoe2675) == 0 ?
			kSectionMatch450 : kSectionMatchPatch;
		memcpy(page + 0x32b, patch, sizeof(kSectionMatchPatch));
		skaleaPlugin.patchedSectionMatch = true;
		skaleaPlugin.enqueueWireChunk(vp, pageOffset);
		return;
	}

	// Page Z9. Keep the existing independent Z7 span adjustment.
	if (memcmp(page + 0xdd6, kPocketDepthPattern, sizeof(kPocketDepthPattern)) == 0 &&
	    hasKnownLayout(skaleaPlugin.matchedBuild)) {
		memcpy(page + 0xdec, kPocketDepthDisp, sizeof(kPocketDepthDisp));
		skaleaPlugin.patchedPocketDepth = true;
		skaleaPlugin.enqueueWireChunk(vp, pageOffset);
		return;
	}

	// Page Z8. Never call a helper before all its hosting pages match.
	if (skaleaPlugin.patchedAkWinAlign && skaleaPlugin.patchedAkScrAlign &&
	    skaleaPlugin.patchedAkWinPtInteg && skaleaPlugin.patchedAkViewPtInteg &&
	    skaleaPlugin.patchedAkSetFrame && hasKnownLayout(skaleaPlugin.matchedBuild) &&
	    memcmp(page + 0xbaf, kLiveResizeOriginal, sizeof(kLiveResizeOriginal)) == 0) {
		memcpy(page + 0xbc3, kLiveResizePatch, sizeof(kLiveResizePatch));
		skaleaPlugin.patchedLiveResize = true;
		skaleaPlugin.enqueueWireChunk(vp, pageOffset);
		return;
	}

	// Page A: CoreDisplay::build_mode_list_if_needed allocation (+118 extra mode slots for multi-Hz)
	if (memcmp(page + kAllocPageOff, kAllocPatternPrefix, sizeof(kAllocPatternPrefix)) == 0 &&
	    memcmp(page + kAllocPageOff + 7, kAllocPatternBody, sizeof(kAllocPatternBody)) == 0) {
		page[kAllocPageOff + kAllocPatchDelta] = 0x78;
		skaleaPlugin.patchedAlloc = true;
		modified = true;
		DBGLOG("skalea", "patched CoreDisplay alloc site at page 0x%llx", pageOffset);
	}

	// Page B: CoreDisplay::build_mode_list_if_needed finalize -> call cave at +0x8cd5c
	if (memcmp(page + kCallPageOff, kCallPattern, sizeof(kCallPattern)) == 0) {
		memcpy(page + kCallPageOff + 14, kCallPatch, sizeof(kCallPatch));
		skaleaPlugin.patchedCall = true;
		modified = true;
		DBGLOG("skalea", "patched CoreDisplay finalize site at page 0x%llx", pageOffset);
	}

	// Page C: CoreDisplay.__TEXT tail cave -> write 218-byte multi-Hz fractional HiDPI injector (+0xe40),
	//         155-byte exact K=24 CGRegion scaling helpers (+0xf20), and 36-byte scale table (+0xfc0)
	if (memcmp(page + kCaveAnchorOff, kCaveAnchor, sizeof(kCaveAnchor)) == 0) {
		bool allZero = true;
		const size_t totalCaveBytes = (kCaveScalesOff - kCaveCodeOff) + sizeof(kCaveScales);
		for (size_t i = 0; i < totalCaveBytes; ++i) {
			if (page[kCaveCodeOff + i] != 0) {
				allZero = false;
				break;
			}
		}
		if (allZero) {
			memcpy(page + kCaveCodeOff, kCaveCode, sizeof(kCaveCode));
			memcpy(page + kCaveExtOff, kCaveExtCode, sizeof(kCaveExtCode));
			memcpy(page + kCaveScalesOff, kCaveScales, sizeof(kCaveScales));
			skaleaPlugin.patchedCave = true;
			modified = true;
			DBGLOG("skalea", "installed CoreDisplay multi-Hz cave injector & CGRegion helpers at page 0x%llx", pageOffset);
		}
	}

	// Page D: SkyLight::WSCompositeDestinationCreateWithIOSurface (preserve fractional float scale)
	if (memcmp(page + kIosurfConvOff, kIosurfConvPat, sizeof(kIosurfConvPat)) == 0 &&
	    memcmp(page + kIosurfStoreOff, kIosurfStorePat, sizeof(kIosurfStorePat)) == 0) {
		memcpy(page + kIosurfConvOff + 8, kIosurfConvPatch, sizeof(kIosurfConvPatch));
		memcpy(page + kIosurfStoreOff, kIosurfStorePatch, sizeof(kIosurfStorePatch));
		skaleaPlugin.patchedIosurfDest = true;
		modified = true;
		DBGLOG("skalea", "patched SkyLight IOSurface composite destination scale at page 0x%llx", pageOffset);
	}

	// Page E: SkyLight::WSCompositeDestinationCreateWithMetalTexture (preserve fractional float scale)
	if (memcmp(page + kMetalConvOff, kMetalConvPat, sizeof(kMetalConvPat)) == 0 &&
	    memcmp(page + kMetalStoreOff, kMetalStorePat, sizeof(kMetalStorePat)) == 0) {
		memcpy(page + kMetalConvOff, kMetalConvPatch, sizeof(kMetalConvPatch));
		memcpy(page + kMetalStoreOff, kMetalStorePatch, sizeof(kMetalStorePatch));
		skaleaPlugin.patchedMetalDest = true;
		modified = true;
		DBGLOG("skalea", "patched SkyLight MetalTexture composite destination scale at page 0x%llx", pageOffset);
	}

	// Page F: QuartzCore::CA::OGL::capture_backdrop (exact fractional scaling + NULL safety)
	if (memcmp(page + kQcBackdropScaleOff, kQcBackdropScalePat, sizeof(kQcBackdropScalePat)) == 0 &&
	    memcmp(page + kQcBackdropOff, kQcBackdropPat, sizeof(kQcBackdropPat)) == 0) {
		memcpy(page + kQcBackdropScaleOff, kQcBackdropScalePatch, sizeof(kQcBackdropScalePatch));
		memcpy(page + kQcBackdropPatchOff, kQcBackdropPatch, sizeof(kQcBackdropPatch));
		skaleaPlugin.patchedQcBackdrop = true;
		modified = true;
		DBGLOG("skalea", "patched QuartzCore capture_backdrop fractional scaling at page 0x%llx", pageOffset);
	}

	// Page G: QuartzCore::CA::OGL::prepare_layer_image (avoid scale=0 div/0 in framing resources)
	if (memcmp(page + kQcLayerImgOff, kQcLayerImgPat, sizeof(kQcLayerImgPat)) == 0) {
		page[kQcLayerImgOff + kQcLayerImgDelta] = 0x8f; // jne -> jg
		skaleaPlugin.patchedQcLayerImg = true;
		modified = true;
		DBGLOG("skalea", "patched QuartzCore prepare_layer_image framing guard at page 0x%llx", pageOffset);
	}

	// Page H: SkyLight::do_finish_and_clear_capture_state (clamp copy to IOSurface height & bpr)
	if (memcmp(page + kSlCaptureCopyOff, kSlCaptureCopyPat, sizeof(kSlCaptureCopyPat)) == 0) {
		memcpy(page + kSlCaptureCopyOff, kSlCaptureCopyPatch, sizeof(kSlCaptureCopyPatch));
		skaleaPlugin.patchedSlCaptureCopy = true;
		modified = true;
		DBGLOG("skalea", "patched SkyLight capture copy bounds at page 0x%llx", pageOffset);
	}

	// Page I: QuartzCore::CA::OGL::Renderer::render (dirty_shape, separated bounds clip, clear_shape)
	if (memcmp(page + kQcRenderDirtyOff, kQcRenderDirtyPat, sizeof(kQcRenderDirtyPat)) == 0 &&
	    memcmp(page + kQcRenderBoundsClipPatOff, kQcRenderBoundsClipPat, sizeof(kQcRenderBoundsClipPat)) == 0 &&
	    memcmp(page + kQcRenderClearPatOff, kQcRenderClearPat, sizeof(kQcRenderClearPat)) == 0) {
		memcpy(page + kQcRenderDirtyOff, kQcRenderDirtyPatch, sizeof(kQcRenderDirtyPatch));
		memcpy(page + kQcRenderBoundsClipPatchOff, kQcRenderBoundsClipPatch, sizeof(kQcRenderBoundsClipPatch));
		page[kQcRenderClearInfJmp] = 0x77; // eb 0b -> eb 77 (skip scaling _infinite_shape)
		memcpy(page + kQcRenderClearPatchOff, kQcRenderClearPatch, sizeof(kQcRenderClearPatch));
		skaleaPlugin.patchedQcRenderShapes = true;
		modified = true;
		DBGLOG("skalea", "patched QuartzCore Renderer::render fractional shapes & bounds clip at page 0x%llx", pageOffset);
	}

	// Page J: QuartzCore::CA::OGL::prepare_layer & prepare_layers_roi (occlusion culling + device_scale + ROI union/bounds)
	if (matchesLayout(page + kQcPrepRoiOcclPatOff, kQcPrepRoiOcclPat, skaleaPlugin.matchedBuild, 9) &&
	    memcmp(page + kQcPrepLayerPatOff, kQcPrepLayerPat, sizeof(kQcPrepLayerPat)) == 0 &&
	    memcmp(page + kQcPrepRoiUnionPatOff, kQcPrepRoiUnionPat, sizeof(kQcPrepRoiUnionPat)) == 0 &&
	    memcmp(page + kQcPrepRoiBoundsPatOff, kQcPrepRoiBoundsPat, sizeof(kQcPrepRoiBoundsPat)) == 0) {
		memcpy(page + kQcPrepRoiOcclPatchOff, kQcPrepRoiOcclPatch, sizeof(kQcPrepRoiOcclPatch));
		memcpy(page + kQcPrepLayerPatchOff, kQcPrepLayerPatch, sizeof(kQcPrepLayerPatch));
		memcpy(page + kQcPrepRoiUnionPatchOff, kQcPrepRoiUnionPatch, sizeof(kQcPrepRoiUnionPatch));
		memcpy(page + kQcPrepRoiBoundsPatchOff, kQcPrepRoiBoundsPatch, sizeof(kQcPrepRoiBoundsPatch));
		skaleaPlugin.patchedQcPrepLayer = true;
		modified = true;
		DBGLOG("skalea", "patched QuartzCore prepare_layer & prepare_layers_roi (with occlusion culling) at page 0x%llx", pageOffset);
	}

	// Page K: QuartzCore::CA::OGL::prepare_layer_image (use double device_scale instead of integer_scale=0)
	if (memcmp(page + kQcLayerImgScalePatOff, kQcLayerImgScalePat, sizeof(kQcLayerImgScalePat)) == 0) {
		memcpy(page + kQcLayerImgScalePatchOff, kQcLayerImgScalePatch, sizeof(kQcLayerImgScalePatch));
		skaleaPlugin.patchedQcLayerImgScale = true;
		modified = true;
		DBGLOG("skalea", "patched QuartzCore prepare_layer_image device_scale at page 0x%llx", pageOffset);
	}

	// Page L: QuartzCore::CA::OGL::FilterNode::propagate_roi (ceil double device_scale instead of * 0)
	if (memcmp(page + kQcFilterRoiPatOff, kQcFilterRoiPat, sizeof(kQcFilterRoiPat)) == 0) {
		memcpy(page + kQcFilterRoiPatchOff, kQcFilterRoiPatch, sizeof(kQcFilterRoiPatch));
		skaleaPlugin.patchedQcFilterRoi = true;
		modified = true;
		DBGLOG("skalea", "patched QuartzCore FilterNode::propagate_roi device_scale at page 0x%llx", pageOffset);
	}

	// Page M: QuartzCore::CA::OGL::Renderer::set_device_scale (set 0xd4=1 for fractional scales too!)
	if (memcmp(page + kQcSetScalePatOff, kQcSetScalePat, sizeof(kQcSetScalePat)) == 0) {
		page[kQcSetScalePatOff + kQcSetScaleImmDelta] = 0x01; // cmpl $1, %ecx
		page[kQcSetScalePatOff + kQcSetScaleOpDelta]  = 0x95; // setne 0xd4(%rdi)
		skaleaPlugin.patchedQcSetScale = true;
		modified = true;
		DBGLOG("skalea", "patched QuartzCore set_device_scale needs_scale_transform at page 0x%llx", pageOffset);
	}

	// Page N: SkyLight::DrawMesh scissor size (round(p1*s) - round(p0*s))
	if (memcmp(page + kSlDrawMeshSizePatOff, kSlDrawMeshSizePat, sizeof(kSlDrawMeshSizePat)) == 0) {
		memcpy(page + kSlDrawMeshSizePatchOff, kSlDrawMeshSizePatch, sizeof(kSlDrawMeshSizePatch));
		skaleaPlugin.patchedSlDrawMeshSize = true;
		modified = true;
		DBGLOG("skalea", "patched SkyLight DrawMesh scissor size at page 0x%llx", pageOffset);
	}

	// Page O: SkyLight::DrawMesh scissor origin + RenderAffineMetal scissor (zero 1px seams)
	if (memcmp(page + kSlDrawMeshPosPatOff, kSlDrawMeshPosPat, sizeof(kSlDrawMeshPosPat)) == 0 &&
	    memcmp(page + kSlRenderAffinePatOff, kSlRenderAffinePat, sizeof(kSlRenderAffinePat)) == 0) {
		memcpy(page + kSlDrawMeshPosPatchOff, kSlDrawMeshPosPatch, sizeof(kSlDrawMeshPosPatch));
		memcpy(page + kSlRenderAffinePatchOff, kSlRenderAffinePatch, sizeof(kSlRenderAffinePatch));
		skaleaPlugin.patchedSlRenderAffine = true;
		modified = true;
		DBGLOG("skalea", "patched SkyLight DrawMesh & RenderAffineMetal scissor at page 0x%llx", pageOffset);
	}

	// Page P: SkyLight::Render3DMetal scissor (round(p1*s) - round(p0*s))
	if (memcmp(page + kSlRender3DPatOff, kSlRender3DPat, sizeof(kSlRender3DPat)) == 0) {
		memcpy(page + kSlRender3DPatchOff, kSlRender3DPatch, sizeof(kSlRender3DPatch));
		skaleaPlugin.patchedSlRender3D = true;
		modified = true;
		DBGLOG("skalea", "patched SkyLight Render3DMetal scissor at page 0x%llx", pageOffset);
	}

	// Page Q: QuartzCore::CA::OGL::prepare_layers_roi opaque_shape + dirty-bounds layer culling
	if (memcmp(page + kQcPrepRoiOpaquePatOff, kQcPrepRoiOpaquePat, sizeof(kQcPrepRoiOpaquePat)) == 0) {
		memcpy(page + kQcPrepRoiOpaquePatchOff, kQcPrepRoiOpaquePatch, sizeof(kQcPrepRoiOpaquePatch));
		skaleaPlugin.patchedQcPrepRoiOpaque = true;
		modified = true;
		DBGLOG("skalea", "patched QuartzCore prepare_layers_roi opaque_shape at page 0x%llx", pageOffset);
		if (memcmp(page + kQcPrepRoiCull1PatOff, kQcPrepRoiCull1Pat, sizeof(kQcPrepRoiCull1Pat)) == 0 &&
		    memcmp(page + kQcPrepRoiCull2PatOff, kQcPrepRoiCull2Pat, sizeof(kQcPrepRoiCull2Pat)) == 0) {
			memcpy(page + kQcPrepRoiCull1NopOff, kQcPrepRoiCullNop8, sizeof(kQcPrepRoiCullNop8));
			memcpy(page + kQcPrepRoiCull1PatchOff, kQcPrepRoiBoundsScale, sizeof(kQcPrepRoiBoundsScale));
			memcpy(page + kQcPrepRoiCull2PatchOff, kQcPrepRoiBoundsScale, sizeof(kQcPrepRoiBoundsScale));
			page[kQcPrepRoiCull2PatchOff + sizeof(kQcPrepRoiBoundsScale)] = 0x90;
			page[kQcPrepRoiCull2PatchOff + sizeof(kQcPrepRoiBoundsScale) + 1] = 0x90;
			skaleaPlugin.patchedQcLayerCull = true;
			DBGLOG("skalea", "patched QuartzCore prepare_layers_roi dirty-bounds culling at page 0x%llx", pageOffset);
		}
	}

	// Page Z12: QuartzCore::CA::OGL::render_contents_background opaque contents subtraction
	if (memcmp(page + kQcBgSubPatOff, kQcBgSubPat, sizeof(kQcBgSubPat)) == 0) {
		memcpy(page + kQcBgSubNopOff, kQcBgSubNop9, sizeof(kQcBgSubNop9));
		memcpy(page + kQcBgSubPatchOff, kQcBgSubPatch, sizeof(kQcBgSubPatch));
		skaleaPlugin.patchedQcBgSub = true;
		modified = true;
		DBGLOG("skalea", "patched QuartzCore render_contents_background opaque subtraction at page 0x%llx", pageOffset);
	}

	// Page Z13: QuartzCore::CA::OGL::MetalContext::set_surface async flush (avoid waitUntilCompleted stall)
	if (memcmp(page + kQcAsyncFlushPatOff, kQcAsyncFlushPat, sizeof(kQcAsyncFlushPat)) == 0) {
		page[kQcAsyncFlushPatchOff] = 0x16;
		skaleaPlugin.patchedQcAsyncFlush = true;
		modified = true;
		DBGLOG("skalea", "patched QuartzCore MetalContext::set_surface async flush at page 0x%llx", pageOffset);
	}

	// Page Z15: QuartzCore::CA::OGL::prepare_layer area-guarded MaskCorners fast-path (large surfaces >= 24576 px^2)
	if (memcmp(page + kQcMaskEdgeStartOff, kQcMaskEdgeStartPat, sizeof(kQcMaskEdgeStartPat)) == 0 &&
	    memcmp(page + kQcMaskEdgePreOff, kQcMaskEdgePrePat, sizeof(kQcMaskEdgePrePat)) == 0 &&
	    memcmp(page + kQcMaskEdgePostOff, kQcMaskEdgePostPat, sizeof(kQcMaskEdgePostPat)) == 0) {
		memcpy(page + kQcMaskEdgeStartOff, kQcMaskEdgePatch, sizeof(kQcMaskEdgePatch));
		skaleaPlugin.patchedQcMaskEdge = true;
		modified = true;
		DBGLOG("skalea", "patched QuartzCore prepare_layer area-guarded MaskCorners at page 0x%llx", pageOffset);
	}

	// Page Z16: SwiftUICore::CGRect.roundCoordinatesToPixels use native 1.0 pt rounding grid
	if (memcmp(page + kSuicRectPreOff, kSuicRectPrePat, sizeof(kSuicRectPrePat)) == 0 &&
	    memcmp(page + kSuicRectPostOff, kSuicRectPostPat, sizeof(kSuicRectPostPat)) == 0) {
		memcpy(page + kSuicRectPreOff, kSuicRectNop4, sizeof(kSuicRectNop4));
		memcpy(page + kSuicRectPostOff, kSuicRectNop4, sizeof(kSuicRectNop4));
		skaleaPlugin.patchedSuicRectSize = true;
		modified = true;
		DBGLOG("skalea", "patched SwiftUICore CGRect.roundCoordinatesToPixels 1.0 pt grid at page 0x%llx", pageOffset);
	}

	// Page Z17: SwiftUI::CGRect.roundCoordinatesToPixels use native 1.0 pt rounding grid
	if (memcmp(page + kSuiRectPreOff, kSuiRectPrePat, sizeof(kSuiRectPrePat)) == 0 &&
	    memcmp(page + kSuiRectPostOff, kSuiRectPostPat, sizeof(kSuiRectPostPat)) == 0) {
		memcpy(page + kSuiRectPreOff, kSuicRectNop4, sizeof(kSuicRectNop4));
		memcpy(page + kSuiRectPostOff, kSuicRectNop4, sizeof(kSuicRectNop4));
		skaleaPlugin.patchedSuiRectSize = true;
		modified = true;
		DBGLOG("skalea", "patched SwiftUI CGRect.roundCoordinatesToPixels 1.0 pt grid at page 0x%llx", pageOffset);
	}

	// Page Z18: QuartzCore::CA::OGL::Context::blur_surface (server-side 4x/2x Liquid Glass blur acceleration)
	if (memcmp(page + kQcBlur4PatOff, kQcBlur4Pat, sizeof(kQcBlur4Pat)) == 0 &&
	    memcmp(page + kQcBlur2PatOff, kQcBlur2Pat, sizeof(kQcBlur2Pat)) == 0) {
		memcpy(page + kQcBlur4DispOff, kQcBlur4DispPatch, sizeof(kQcBlur4DispPatch));
		memcpy(page + kQcBlur2DispOff, kQcBlur2DispPatch, sizeof(kQcBlur2DispPatch));
		skaleaPlugin.patchedQcBlurAccel = true;
		modified = true;
		DBGLOG("skalea", "patched QuartzCore blur_surface downsample thresholds at page 0x%llx", pageOffset);
	}

	// Page R: AppKit::_NSViewIntegralizationTransform (1.0 pt AutoLayout integralization)
	if (memcmp(page + kAkViewIntegPatOff, kAkViewIntegPat, sizeof(kAkViewIntegPat)) == 0) {
		memcpy(page + kAkViewIntegPatchOff, kAkViewIntegPatch, sizeof(kAkViewIntegPatch));
		skaleaPlugin.patchedAkViewInteg = true;
		modified = true;
		DBGLOG("skalea", "patched AppKit _NSViewIntegralizationTransform at page 0x%llx", pageOffset);
	}

	// Page S: AppKit::-[NSWindow backingAlignedRect:options:] (1.0 pt window rect alignment)
	//         + dead-space titlebar-aware wrappers (+0xaa4..+0xb22) for Pages Z1/Z2 window-frame snap
	if (memcmp(page + kAkWinAlignPatOff, kAkWinAlignPat, sizeof(kAkWinAlignPat)) == 0) {
		memcpy(page + kAkWinAlignPatchOff, kAkWinAlignAndWrappersPatch, sizeof(kAkWinAlignAndWrappersPatch));
		skaleaPlugin.patchedAkWinAlign = true;
		modified = true;
		DBGLOG("skalea", "patched AppKit NSWindow backingAlignedRect & frame-snap wrappers at page 0x%llx", pageOffset);
	}

	// Page T: SkyLight::get_update_display_region (+1.0 pt display dirty-region dilation)
	if (matchesLayout(page + kSlUpdDilatePatOff, kSlUpdDilatePat, skaleaPlugin.matchedBuild, 26)) {
		memcpy(page + kSlUpdDilatePatchOff, kSlUpdDilatePatch, sizeof(kSlUpdDilatePatch));
		skaleaPlugin.patchedSlUpdDilate = true;
		modified = true;
		DBGLOG("skalea", "patched SkyLight get_update_display_region dirty dilation at page 0x%llx", pageOffset);
	}

	// Page U: AppKit::-[NSScreen backingAlignedRect:options:] (1.0 pt screen rect alignment)
	//         + dead-space titlebar-aware core helper (+0xe27..+0xeda) for Pages Z1/Z2
	if (memcmp(page + kAkScrAlignPatOff, kAkScrAlignPat, sizeof(kAkScrAlignPat)) == 0) {
		memcpy(page + kAkScrAlignPatchOff, kAkScrAlignAndSnapPatch, sizeof(kAkScrAlignAndSnapPatch));
		skaleaPlugin.patchedAkScrAlign = true;
		modified = true;
		DBGLOG("skalea", "patched AppKit NSScreen backingAlignedRect & frame-snap helper at page 0x%llx", pageOffset);
	}

	// Page V: CoreDisplay::CGRegionCreateByScalingRegion (exact 64-bit K=24 fixed-point via Page C)
	if (memcmp(page + kCdScalePrepPatOff, kCdScalePrepPat, sizeof(kCdScalePrepPat)) == 0 &&
	    memcmp(page + kCdScaleRectPatOff, kCdScaleRectPat, sizeof(kCdScaleRectPat)) == 0) {
		memcpy(page + kCdScalePrepPatchOff, kCdScalePrepPatch, sizeof(kCdScalePrepPatch));
		memcpy(page + kCdScaleFastPatchOff, kCdScaleFastPatch, sizeof(kCdScaleFastPatch));
		memcpy(page + kCdScaleRectPatchOff, kCdScaleRectPatch, sizeof(kCdScaleRectPatch));
		skaleaPlugin.patchedCdScaleRgn = true;
		modified = true;
		DBGLOG("skalea", "patched CoreDisplay CGRegionCreateByScalingRegion (K=24) at page 0x%llx", pageOffset);
	}

	// Page W: CoreGraphics::CGRegionCreateByScalingRegion (exact 64-bit K=18 fixed-point in-place)
	if (memcmp(page + kCgScalePrepPatOff, kCgScalePrepPat, sizeof(kCgScalePrepPat)) == 0 &&
	    memcmp(page + kCgScaleLoopPatOff, kCgScaleLoopPat, sizeof(kCgScaleLoopPat)) == 0) {
		memcpy(page + kCgScalePrepPatchOff, kCgScalePrepPatch, sizeof(kCgScalePrepPatch));
		memcpy(page + kCgScaleFastPatchOff, kCgScaleFastPatch, sizeof(kCgScaleFastPatch));
		memcpy(page + kCgScaleSpillPatchOff, kCgScaleSpillPatch, sizeof(kCgScaleSpillPatch));
		memcpy(page + kCgScaleLoopPatchOff, kCgScaleLoopPatch, sizeof(kCgScaleLoopPatch));
		skaleaPlugin.patchedCgScaleRgn = true;
		modified = true;
		DBGLOG("skalea", "patched CoreGraphics CGRegionCreateByScalingRegion (K=18) at page 0x%llx", pageOffset);
	}

	// Page X: AppKit::-[NSWindow _nsib_usesPointIntegralizationForLayout] (return YES + titlebar_h helper)
	if (memcmp(page + kAkWinPtIntegPatOff, kAkWinPtIntegPat, sizeof(kAkWinPtIntegPat)) == 0) {
		memcpy(page + kAkWinPtIntegPatchOff, kAkWinPtIntegPatch, sizeof(kAkWinPtIntegPatch));
		skaleaPlugin.patchedAkWinPtInteg = true;
		modified = true;
		DBGLOG("skalea", "patched AppKit NSWindow _nsib_usesPointIntegralizationForLayout at page 0x%llx", pageOffset);
	}

	// Page Y: AppKit::-[NSView _nsib_usesPointIntegralizationForLayout] (return YES + NSWindow._frame tail)
	//         + -[NSView _crackPoint:] / -[NSView _crackRect:] 1.0 pt integralization alignment (25G429 & 25G450)
	if (memcmp(page + kAkViewPtIntegPatOff, kAkViewPtIntegPat, sizeof(kAkViewPtIntegPat)) == 0) {
		memcpy(page + kAkViewPtIntegPatchOff, kAkViewPtIntegPatch, sizeof(kAkViewPtIntegPatch));
		skaleaPlugin.patchedAkViewPtInteg = true;
		modified = true;
		DBGLOG("skalea", "patched AppKit NSView _nsib_usesPointIntegralizationForLayout at page 0x%llx", pageOffset);
		if (hasKnownLayout(skaleaPlugin.matchedBuild) &&
		    memcmp(page + kAkCrackPtToOff, kAkCrackPtToPat, sizeof(kAkCrackPtToPat)) == 0 &&
		    memcmp(page + kAkCrackPtFromOff, kAkCrackPtFromPat, sizeof(kAkCrackPtFromPat)) == 0 &&
		    memcmp(page + kAkCrackRectToOff, kAkCrackRectToPat, sizeof(kAkCrackRectToPat)) == 0 &&
		    memcmp(page + kAkCrackRectFromOff, kAkCrackRectFromPat, sizeof(kAkCrackRectFromPat)) == 0) {
			memcpy(page + kAkCrackPtToOff + 3, kAkCrackPtToDisp, sizeof(kAkCrackPtToDisp));
			memcpy(page + kAkCrackPtFromOff + 3, kAkCrackPtFromDisp, sizeof(kAkCrackPtFromDisp));
			memcpy(page + kAkCrackRectToOff + 3, kAkCrackRectToDisp, sizeof(kAkCrackRectToDisp));
			memcpy(page + kAkCrackRectFromOff + 3, kAkCrackRectFromDisp, sizeof(kAkCrackRectFromDisp));
			skaleaPlugin.patchedCrackAlign = true;
			DBGLOG("skalea", "patched AppKit NSView _crackPoint/_crackRect alignment at page 0x%llx", pageOffset);
		}
	}

	// Page Z1: AppKit::-[NSWindow _setFrameCommon:display:fromServer:] (snap window dims for round==ceil)
	if (memcmp(page + kAkSetFramePatOff, kAkSetFramePat, sizeof(kAkSetFramePat)) == 0) {
		memcpy(page + kAkSetFramePatchOff, kAkSetFramePatch, sizeof(kAkSetFramePatch));
		skaleaPlugin.patchedAkSetFrame = true;
		modified = true;
		DBGLOG("skalea", "patched AppKit NSWindow _setFrameCommon snap at page 0x%llx", pageOffset);
	}

	// Page Z2: AppKit::-[NSWindow _initContent:styleMask:backing:defer:contentView:] (snap contentRect from birth)
	if (memcmp(page + kAkInitFramePatOff, kAkInitFramePat, sizeof(kAkInitFramePat)) == 0) {
		memcpy(page + kAkInitFramePatchOff, kAkInitFramePatch, sizeof(kAkInitFramePatch));
		skaleaPlugin.patchedAkInitFrame = true;
		modified = true;
		DBGLOG("skalea", "patched AppKit NSWindow _initContent snap at page 0x%llx", pageOffset);
	}

	// Page Z5: AppKit::NSViewAlignRect (1.0 pt -[NSView backingAlignedRect:options:] alignment)
	if (memcmp(page + kAkViewAlignPatOff, kAkViewAlignPat, sizeof(kAkViewAlignPat)) == 0) {
		memcpy(page + kAkViewAlignPatchOff, kAkViewAlignPatch, sizeof(kAkViewAlignPatch));
		skaleaPlugin.patchedAkViewAlign = true;
		modified = true;
		DBGLOG("skalea", "patched AppKit NSViewAlignRect 1.0 pt alignment at page 0x%llx", pageOffset);
	}

	// Page Z14: AppKit::NSBaselineOffsetsCenteringText (scroll-invariant local 1.0 pt baseline rounding)
	if (memcmp(page + kAkBaselinePreOff, kAkBaselinePrePat, sizeof(kAkBaselinePrePat)) == 0 &&
	    memcmp(page + kAkBaselineMidOff, kAkBaselineMidPat, sizeof(kAkBaselineMidPat)) == 0 &&
	    memcmp(page + kAkBaselineEpiOff, kAkBaselineEpiPat, sizeof(kAkBaselineEpiPat)) == 0) {
		memcpy(page + kAkBaselinePatchOff, kAkBaselinePatch, sizeof(kAkBaselinePatch));
		skaleaPlugin.patchedAkBaseline = true;
		modified = true;
		DBGLOG("skalea", "patched AppKit NSBaselineOffsetsCenteringText local baseline rounding at page 0x%llx", pageOffset);
	}

	// Page Z3: SkyLight::___MetalCompositeLayer_block_invoke (flags=2 exact update-region rounding + destination offset rounding)
	if (memcmp(page + kSlMclRgnPatOff, kSlMclRgnPat, sizeof(kSlMclRgnPat)) == 0 &&
	    memcmp(page + kSlMclOffsetPatOff, kSlMclOffsetPat, sizeof(kSlMclOffsetPat)) == 0) {
		page[kSlMclRgnPatOff + kSlMclRgnDelta] = 0x02; // flags=1 -> flags=2 (Page Z6 exact round)
		page[kSlMclOffsetPatOff + kSlMclOffsetDeltaX] = 0x2d; // cvttss2si -> cvtss2si
		page[kSlMclOffsetPatOff + kSlMclOffsetDeltaY] = 0x2d; // cvttss2si -> cvtss2si
		skaleaPlugin.patchedSlMclOffset = true;
		modified = true;
		DBGLOG("skalea", "patched SkyLight MetalCompositeLayer update-region & offset rounding at page 0x%llx", pageOffset);
	}

	// Page Z6: CoreGraphics::CGRegionCreateByTransformingRegion (flags=2 round-before-translate for exact CA update alignment)
	if (memcmp(page + kCgXformFastPatOff, kCgXformFastPat, sizeof(kCgXformFastPat)) == 0 &&
	    memcmp(page + kCgXformRoundPatOff, kCgXformRoundPat, sizeof(kCgXformRoundPat)) == 0) {
		memcpy(page + kCgXformFastPatchOff, kCgXformFastPatch, sizeof(kCgXformFastPatch));
		memcpy(page + kCgXformRoundPatchOff, kCgXformRoundPatch, sizeof(kCgXformRoundPatch));
		skaleaPlugin.patchedCgXformRgn = true;
		modified = true;
		DBGLOG("skalea", "patched CoreGraphics CGRegionCreateByTransformingRegion flags=2 at page 0x%llx", pageOffset);
	}

	// Page Z7: AppKit::NSScrollPocket full-span coverage test (-8.0 pt span tolerance for SwiftUI/AppKit blur)
	if (memcmp(page + kAkPocketSpanPatOff, kAkPocketSpanPat, sizeof(kAkPocketSpanPat)) == 0 &&
	    memcmp(page + kAkPocketSpanTailOff, kAkPocketSpanTailPat, sizeof(kAkPocketSpanTailPat)) == 0) {
		memcpy(page + kAkPocketSpanDispOff, kAkPocketSpanDispPatch, sizeof(kAkPocketSpanDispPatch));
		page[kAkPocketSpanJmpOff] = 0x21; // jmp +0x589 -> jmp +0x58e
		memcpy(page + kAkPocketSpanTailOff, kAkPocketSpanTailPatch, sizeof(kAkPocketSpanTailPatch));
		skaleaPlugin.patchedAkPocketSpan = true;
		modified = true;
		DBGLOG("skalea", "patched AppKit NSScrollPocket span tolerance (-8.0 pt) at page 0x%llx", pageOffset);
	}

	// Page Z11: QuickLookThumbnailing::-[QLThumbnailGenerationRequest initWithSize:scale:representationTypes:]
	if (memcmp(page + kQlThumbScalePatOff, kQlThumbScalePat, sizeof(kQlThumbScalePat)) == 0) {
		memcpy(page + kQlThumbScalePatchOff, kQlThumbScalePatch, sizeof(kQlThumbScalePatch));
		skaleaPlugin.patchedQlThumbScale = true;
		modified = true;
		DBGLOG("skalea", "patched QuickLookThumbnailing fractional scale clamp at page 0x%llx", pageOffset);
	}

	// Page Z19: MonitorPanel::-[MPDisplay determineTrimmedModeList] (unlock native 5-tile Retina UI for Skalea modes)
	if (memcmp(page + kMpTilesPatOff, kMpTilesPat, sizeof(kMpTilesPat)) == 0) {
		if (memcmp(page + kMpMinTrimPatOff, kMpMinTrimPat, sizeof(kMpMinTrimPat)) == 0) {
			page[kMpMinTrimPatchOff] = kMpMinTrimPatch;
		}
		if (memcmp(page + kMpKeepChicletsPatOff, kMpKeepChicletsPat, sizeof(kMpKeepChicletsPat)) == 0) {
			memcpy(page + kMpKeepChicletsPatchOff, kMpKeepChicletsPatch, sizeof(kMpKeepChicletsPatch));
		}
		memcpy(page + kMpTilesPatchOff, kMpTilesPatch, sizeof(kMpTilesPatch));
		if (page[kMpDefObjAtOff] == 0x48 && page[kMpDefObjAtOff + 1] == 0x8b && page[kMpDefObjAtOff + 2] == 0x35 &&
		    page[kMpDefAddOff]   == 0x48 && page[kMpDefAddOff   + 1] == 0x8b && page[kMpDefAddOff   + 2] == 0x35 &&
		    page[kMpDefMsgOff]   == 0xff && page[kMpDefMsgOff   + 1] == 0x15 &&
		    page[kMpDefCntOff]   == 0x4c && page[kMpDefCntOff   + 1] == 0x8b && page[kMpDefCntOff   + 2] == 0x25 &&
		    memcmp(page + kMpDefPatchOff, kMpDefLogPat, sizeof(kMpDefLogPat)) == 0) {
			int32_t relObjAt = 0, relAdd = 0, relMsg = 0, relCnt = 0;
			memcpy(&relObjAt, page + kMpDefObjAtOff + 3, sizeof(relObjAt));
			memcpy(&relAdd,   page + kMpDefAddOff   + 3, sizeof(relAdd));
			memcpy(&relMsg,   page + kMpDefMsgOff   + 2, sizeof(relMsg));
			memcpy(&relCnt,   page + kMpDefCntOff   + 3, sizeof(relCnt));
			const int32_t tgtObjAt = static_cast<int32_t>(0x3000 + kMpDefObjAtOff + 7) + relObjAt;
			const int32_t tgtAdd   = static_cast<int32_t>(0x3000 + kMpDefAddOff   + 7) + relAdd;
			const int32_t tgtMsg   = static_cast<int32_t>(0x3000 + kMpDefMsgOff   + 6) + relMsg;
			const int32_t tgtCnt   = static_cast<int32_t>(0x3000 + kMpDefCntOff   + 7) + relCnt;

			uint8_t helper[sizeof(kMpDefHelperTemplate)];
			memcpy(helper, kMpDefHelperTemplate, sizeof(helper));
			int32_t dMsg   = tgtMsg   - static_cast<int32_t>(0x3000 + kMpDefPatchOff + 0x35);
			int32_t dCnt   = tgtCnt   - static_cast<int32_t>(0x3000 + kMpDefPatchOff + 0x3c);
			int32_t dObjAt = tgtObjAt - static_cast<int32_t>(0x3000 + kMpDefPatchOff + 0x43);
			int32_t dAdd   = tgtAdd   - static_cast<int32_t>(0x3000 + kMpDefPatchOff + 0xa3);
			int32_t dSet   = kMpSetDefVa - static_cast<int32_t>(0x3000 + kMpDefPatchOff + 0xee);
			memcpy(helper + 0x31, &dMsg,   sizeof(dMsg));
			memcpy(helper + 0x38, &dCnt,   sizeof(dCnt));
			memcpy(helper + 0x3f, &dObjAt, sizeof(dObjAt));
			memcpy(helper + 0x9f, &dAdd,   sizeof(dAdd));
			memcpy(helper + 0xea, &dSet,   sizeof(dSet));
			memcpy(page + kMpDefPatchOff, helper, sizeof(helper));
		}
		skaleaPlugin.patchedMpTiles = true;
		modified = true;
		DBGLOG("skalea", "patched MonitorPanel native Retina tiles at page 0x%llx", pageOffset);
	}

	// Page Z20: MonitorPanel::-[MPDisplayMode isHiDPI] (universal scale > 1.0f for 15.6"/17" laptops & external monitors)
	if (memcmp(page + kMpModeHiDpiPatOff, kMpModeHiDpiPat, sizeof(kMpModeHiDpiPat)) == 0) {
		memcpy(page + kMpModeHiDpiPatchOff, kMpModeHiDpiPatch, sizeof(kMpModeHiDpiPatch));
		skaleaPlugin.patchedMpHiDpi = true;
		modified = true;
		DBGLOG("skalea", "patched MonitorPanel MPDisplayMode isHiDPI at page 0x%llx", pageOffset);
	}

	// Page Z21: WebCore::TileGrid::revalidateTiles (snap tile dims to exact physical pixels on fractional scales)
	if (memcmp(page + kWcTileConvOff, kWcTileConvPat, sizeof(kWcTileConvPat)) == 0 &&
	    memcmp(page + kWcTileTrap1Off, kWcTileTrapPat, sizeof(kWcTileTrapPat)) == 0 &&
	    memcmp(page + kWcTileTrap4Off, kWcTileTrapPat, sizeof(kWcTileTrapPat)) == 0) {
		memcpy(page + kWcTileCaveOff, kWcTileSnapHelper, sizeof(kWcTileSnapHelper));
		memcpy(page + kWcTileConvOff, kWcTileCallPatch, sizeof(kWcTileCallPatch));
		skaleaPlugin.patchedWcTiles = true;
		modified = true;
		DBGLOG("skalea", "patched WebCore TileGrid::revalidateTiles at page 0x%llx", pageOffset);
	}

	// Page Z22: AppKit::-[NSTableView _cacheTableColumnPositions] (1.0 pt integralization)
	if (memcmp(page + kAkTblColPosOff, kAkTblColPosPat, sizeof(kAkTblColPosPat)) == 0) {
		memcpy(page + kAkTblColPosOff + 3,  kAkTblColPosToDisp,   sizeof(kAkTblColPosToDisp));
		memcpy(page + kAkTblColPosOff + 14, kAkTblColPosFromDisp, sizeof(kAkTblColPosFromDisp));
		skaleaPlugin.patchedTableColPos = true;
		modified = true;
		DBGLOG("skalea", "patched AppKit NSTableView _cacheTableColumnPositions at page 0x%llx", pageOffset);
	}

	// Page Z23: AppKit::-[NSTableCellView viewWillDraw] (1.0 pt integralization)
	if (memcmp(page + kAkTblCellToOff, kAkTblCellToPat, sizeof(kAkTblCellToPat)) == 0 &&
	    memcmp(page + kAkTblCellFromOff, kAkTblCellFromPat, sizeof(kAkTblCellFromPat)) == 0) {
		memcpy(page + kAkTblCellToOff + 3,   kAkTblCellToDisp,   sizeof(kAkTblCellToDisp));
		memcpy(page + kAkTblCellFromOff + 3, kAkTblCellFromDisp, sizeof(kAkTblCellFromDisp));
		skaleaPlugin.patchedTableCellAlign = true;
		modified = true;
		DBGLOG("skalea", "patched AppKit NSTableCellView viewWillDraw at page 0x%llx", pageOffset);
	}

	// Page Z24: AppKit::-[_NSSimpleImageView positionFromAlignmentRectFrame] (1.0 pt frame alignment)
	if (memcmp(page + kAkSimpleImgCallOff, kAkSimpleImgPrePat, sizeof(kAkSimpleImgPrePat)) == 0 &&
	    memcmp(page + kAkSimpleImgMidOff,  kAkSimpleImgMidPat, sizeof(kAkSimpleImgMidPat)) == 0 &&
	    memcmp(page + kAkSimpleImgPostOff, kAkSimpleImgPostPat, sizeof(kAkSimpleImgPostPat)) == 0) {
		memcpy(page + kAkSimpleImgCallOff, kAkLoadOneXmm0Patch16, sizeof(kAkLoadOneXmm0Patch16));
		skaleaPlugin.patchedSimpleImgAlign = true;
		modified = true;
		DBGLOG("skalea", "patched AppKit _NSSimpleImageView positionFromAlignmentRectFrame at page 0x%llx", pageOffset);
	}

	// Page Z25: AppKit::-[NSTableView _sizeTableColumnsToFitWidth:...] (1.0 pt integralization)
	if (memcmp(page + kAkTblFit1Off, kAkTblFit1Pat, sizeof(kAkTblFit1Pat)) == 0 &&
	    memcmp(page + kAkTblFit2Off, kAkTblFit2Pat, sizeof(kAkTblFit2Pat)) == 0 &&
	    memcmp(page + kAkTblFit3Off, kAkTblFit3Pat, sizeof(kAkTblFit3Pat)) == 0 &&
	    memcmp(page + kAkTblFit4Off, kAkTblFit4Pat, sizeof(kAkTblFit4Pat)) == 0 &&
	    memcmp(page + kAkTblFit5Off, kAkTblFit5Pat, sizeof(kAkTblFit5Pat)) == 0 &&
	    memcmp(page + kAkTblFit6Off, kAkTblFit6Pat, sizeof(kAkTblFit6Pat)) == 0) {
		memcpy(page + kAkTblFit1Off + 3,  kAkTblFit8b8Disp, sizeof(kAkTblFit8b8Disp));
		memcpy(page + kAkTblFit1Off + 22, kAkTblFit8cbDisp, sizeof(kAkTblFit8cbDisp));
		memcpy(page + kAkTblFit2Off,      kAkLoadOneXmm0Patch16, sizeof(kAkLoadOneXmm0Patch16));
		memcpy(page + kAkTblFit3Off,      kAkLoadOneXmm0Patch22, sizeof(kAkLoadOneXmm0Patch22));
		memcpy(page + kAkTblFit4Off + 3,  kAkTblFitC9aDisp, sizeof(kAkTblFitC9aDisp));
		memcpy(page + kAkTblFit4Off + 14, kAkTblFitCa5Disp, sizeof(kAkTblFitCa5Disp));
		memcpy(page + kAkTblFit5Off + 3,  kAkTblFitE1eDisp, sizeof(kAkTblFitE1eDisp));
		memcpy(page + kAkTblFit6Off + 3,  kAkTblFitE61Disp, sizeof(kAkTblFitE61Disp));
		skaleaPlugin.patchedTableColFit = true;
		modified = true;
		DBGLOG("skalea", "patched AppKit NSTableView _sizeTableColumnsToFitWidth at page 0x%llx", pageOffset);
	}

	// Page Z26: AppKit::-[NSCoordinateSpace backingAlignedRect:options:] (1.0 pt alignment on fractional scales)
	if (memcmp(page + kAkCoordSpaceOff, kAkCoordSpacePat, sizeof(kAkCoordSpacePat)) == 0) {
		memcpy(page + kAkCoordSpaceOff, kAkCoordSpacePatch, sizeof(kAkCoordSpacePatch));
		skaleaPlugin.patchedCoordSpace = true;
		modified = true;
		DBGLOG("skalea", "patched AppKit NSCoordinateSpace backingAlignedRect at page 0x%llx", pageOffset);
	}

	// Page Z27: AppKit::NSCellImageRectWithSize_centeredInRect_scaling_coordinateSpace (1.0 pt alignment)
	if (memcmp(page + kAkCellImgP1Off, kAkCellImgP1, sizeof(kAkCellImgP1)) == 0 &&
	    memcmp(page + kAkCellImgP2Off, kAkCellImgP2, sizeof(kAkCellImgP2)) == 0) {
		page[kAkCellImgJmp1Off] = 0xeb;
		page[kAkCellImgJmp2Off] = 0xeb;
		skaleaPlugin.patchedCellImgRect = true;
		modified = true;
		DBGLOG("skalea", "patched AppKit NSCellImageRectWithSize at page 0x%llx", pageOffset);
	}

	// Page Z28: AppKit::-[NSButtonAppearanceBasedVisualProvider _imageVerticalAdjustmentForBezel] (1.0/floor(scale))
	if (memcmp(page + kAkBtnVAdjOff, kAkBtnVAdjPat, sizeof(kAkBtnVAdjPat)) == 0) {
		memcpy(page + kAkBtnVAdjOff, kAkBtnVAdjPatch, sizeof(kAkBtnVAdjPatch));
		skaleaPlugin.patchedBtnVAdj = true;
		modified = true;
		DBGLOG("skalea", "patched AppKit NSButton _imageVerticalAdjustmentForBezel at page 0x%llx", pageOffset);
	}

	// Page Z29: AppKit::-[NSButtonAppearanceBasedVisualProvider cellSizeForBounds:...] (1.0 pt integer cellSize)
	if (memcmp(page + kAkBtnCellSz1Off, kAkBtnCellSzPat, sizeof(kAkBtnCellSzPat)) == 0 &&
	    memcmp(page + kAkBtnCellSz2Off, kAkBtnCellSzPat2, sizeof(kAkBtnCellSzPat2)) == 0) {
		memcpy(page + 0xcab, kAkNop4, sizeof(kAkNop4));
		memcpy(page + 0xcb8, kAkNop4, sizeof(kAkNop4));
		memcpy(page + 0xcee, kAkNop4, sizeof(kAkNop4));
		memcpy(page + 0xcfb, kAkNop4, sizeof(kAkNop4));
		skaleaPlugin.patchedBtnCellSz = true;
		modified = true;
		DBGLOG("skalea", "patched AppKit NSButton cellSizeForBounds at page 0x%llx", pageOffset);
	}

	// Page Z30: SwiftUICore::CGDrawingLayer.init(options:) (enable contentsAlignsToPixels for crisp SwiftUI text)
	if (strcmp(skaleaPlugin.matchedBuild, kTahoe2675) == 0 &&
	    memcmp(page + kSuicCgPat1Off, kSuicCgDrawPat1, sizeof(kSuicCgDrawPat1)) == 0 &&
	    memcmp(page + kSuicCgPat2Off, kSuicCgDrawPat2, sizeof(kSuicCgDrawPat2)) == 0 &&
	    memcmp(page + kSuicCgPat3Off, kSuicCgDrawPat3, sizeof(kSuicCgDrawPat3)) == 0 &&
	    page[kSuicCgUd2Off] == 0x0f && page[kSuicCgUd2Off + 1] == 0x0b) {
		int32_t relSel = 0, relMsg = 0;
		memcpy(&relSel, page + kSuicCgSelOff + 3, sizeof(relSel));
		memcpy(&relMsg, page + kSuicCgCallOff + 1, sizeof(relMsg));
		const int32_t tgtSel = static_cast<int32_t>(kSuicCgSelOff + 7) + relSel;
		const int32_t tgtMsg = static_cast<int32_t>(kSuicCgCallOff + 5) + relMsg;
		uint8_t helper[sizeof(kSuicDrawAlignHelper)];
		memcpy(helper, kSuicDrawAlignHelper, sizeof(helper));
		const int32_t dCall1 = tgtMsg - static_cast<int32_t>(kSuicCgCaveOff + 0x08);
		const int32_t dSel   = tgtSel - static_cast<int32_t>(kSuicCgCaveOff + 0x10);
		const int32_t dJmp2  = tgtMsg - static_cast<int32_t>(kSuicCgCaveOff + 0x28);
		const int32_t dSite  = static_cast<int32_t>(kSuicCgCaveOff + 2) - static_cast<int32_t>(kSuicCgCallOff + 5);
		memcpy(helper + 0x04, &dCall1, sizeof(dCall1));
		memcpy(helper + 0x0c, &dSel,   sizeof(dSel));
		memcpy(helper + 0x24, &dJmp2,  sizeof(dJmp2));
		memcpy(page + kSuicCgCaveOff, helper, sizeof(helper));
		memcpy(page + kSuicCgCallOff + 1, &dSite, sizeof(dSite));
		skaleaPlugin.patchedSuicCgDraw = true;
		modified = true;
		DBGLOG("skalea", "patched SwiftUICore CGDrawingLayer contentsAlignsToPixels at page 0x%llx", pageOffset);
	}

	// Page Z31: SwiftUICore::RBDrawingLayer.init(options:) (enable contentsAlignsToPixels)
	if (strcmp(skaleaPlugin.matchedBuild, kTahoe2675) == 0 &&
	    memcmp(page + kSuicRbPat1Off, kSuicRbDrawPat1, sizeof(kSuicRbDrawPat1)) == 0 &&
	    memcmp(page + kSuicRbPat2Off, kSuicRbDrawPat2, sizeof(kSuicRbDrawPat2)) == 0 &&
	    memcmp(page + kSuicRbPat3Off, kSuicRbDrawPat3, sizeof(kSuicRbDrawPat3)) == 0 &&
	    page[kSuicRbUd2Off] == 0x0f && page[kSuicRbUd2Off + 1] == 0x0b) {
		int32_t relSel = 0, relMsg = 0;
		memcpy(&relSel, page + kSuicRbSelOff + 3, sizeof(relSel));
		memcpy(&relMsg, page + kSuicRbCallOff + 1, sizeof(relMsg));
		const int32_t tgtSel = static_cast<int32_t>(kSuicRbSelOff + 7) + relSel;
		const int32_t tgtMsg = static_cast<int32_t>(kSuicRbCallOff + 5) + relMsg;
		uint8_t helper[sizeof(kSuicDrawAlignHelper)];
		memcpy(helper, kSuicDrawAlignHelper, sizeof(helper));
		const int32_t dCall1 = tgtMsg - static_cast<int32_t>(kSuicRbCaveOff + 0x08);
		const int32_t dSel   = tgtSel - static_cast<int32_t>(kSuicRbCaveOff + 0x10);
		const int32_t dJmp2  = tgtMsg - static_cast<int32_t>(kSuicRbCaveOff + 0x28);
		const int32_t dSite  = static_cast<int32_t>(kSuicRbCaveOff + 2) - static_cast<int32_t>(kSuicRbCallOff + 5);
		memcpy(helper + 0x04, &dCall1, sizeof(dCall1));
		memcpy(helper + 0x0c, &dSel,   sizeof(dSel));
		memcpy(helper + 0x24, &dJmp2,  sizeof(dJmp2));
		memcpy(page + kSuicRbCaveOff, helper, sizeof(helper));
		memcpy(page + kSuicRbCallOff + 1, &dSite, sizeof(dSite));
		skaleaPlugin.patchedSuicRbDraw = true;
		modified = true;
		DBGLOG("skalea", "patched SwiftUICore RBDrawingLayer contentsAlignsToPixels at page 0x%llx", pageOffset);
	}

	// Page Z32: CoreDisplay::CGXDisplayFade (async fade-in settle hold for clean resolution transitions)
	if (memcmp(page + kCdFadePat1Off, kCdFadePat1, sizeof(kCdFadePat1)) == 0 &&
	    memcmp(page + kCdFadePat2Off, kCdFadePat2, sizeof(kCdFadePat2)) == 0 &&
	    memcmp(page + kCdFadePat3Off, kCdFadePat3, sizeof(kCdFadePat3)) == 0 &&
	    memcmp(page + kCdFadeTickOff, kCdFadeTickPrefix, sizeof(kCdFadeTickPrefix)) == 0 &&
	    memcmp(page + kCdFadePat4Off, kCdFadePat4, sizeof(kCdFadePat4)) == 0) {
		int32_t origDisp = 0;
		memcpy(&origDisp, page + kCdFadeRefOff + 3, sizeof(origDisp));
		const int32_t newDisp = origDisp + static_cast<int32_t>((kCdFadeRefOff + 7) - (kCdFadeCaveOff + kCdFadeMovqOff + 7));
		uint8_t helper[sizeof(kCdFadeHelperTemplate)];
		memcpy(helper, kCdFadeHelperTemplate, sizeof(helper));
		memcpy(helper + kCdFadeMovqOff + 3, &newDisp, sizeof(newDisp));
		memcpy(page + kCdFadeCaveOff, helper, sizeof(helper));
		memcpy(page + kCdFadeTickOff, kCdFadeCallPatch, sizeof(kCdFadeCallPatch));
		skaleaPlugin.patchedCdFadeSettle = true;
		modified = true;
		DBGLOG("skalea", "patched CoreDisplay CGXDisplayFade settle hold at page 0x%llx", pageOffset);
	}

	// Page Z33a: WebCore::RenderTableCell::paintCollapsedBorders (top & bottom 1px collapsed borders)
	if (memcmp(page + kWcBdrTopOff, kWcBdrTopOrig, sizeof(kWcBdrTopOrig)) == 0 &&
	    memcmp(page + kWcBdrBotOff, kWcBdrBotOrig, sizeof(kWcBdrBotOrig)) == 0 &&
	    memcmp(page + kWcBdrTopAncOff, kWcBdrTopAnc, sizeof(kWcBdrTopAnc)) == 0 &&
	    memcmp(page + kWcBdrBotAncOff, kWcBdrBotAnc, sizeof(kWcBdrBotAnc)) == 0) {
		memcpy(page + kWcBdrTopOff, kWcBdrTopPatch, sizeof(kWcBdrTopPatch));
		memcpy(page + kWcBdrBotOff, kWcBdrBotPatch, sizeof(kWcBdrBotPatch));
		skaleaPlugin.patchedWcBordersTopBot = true;
		modified = true;
		DBGLOG("skalea", "patched WebCore paintCollapsedBorders (top/bottom) at page 0x%llx", pageOffset);
	}

	// Page Z33b: WebCore::RenderTableCell::paintCollapsedBorders (left & right 1px collapsed borders)
	if (memcmp(page + kWcBdrLeftOff, kWcBdrLeftOrig, sizeof(kWcBdrLeftOrig)) == 0 &&
	    memcmp(page + kWcBdrRightOff, kWcBdrRightOrig, sizeof(kWcBdrRightOrig)) == 0 &&
	    memcmp(page + kWcBdrLeftJmpOff, kWcBdrLeftJmp, sizeof(kWcBdrLeftJmp)) == 0 &&
	    memcmp(page + kWcBdrRightJmpOff, kWcBdrRightJmp, sizeof(kWcBdrRightJmp)) == 0) {
		memcpy(page + kWcBdrLeftOff, kWcBdrLeftPatch, sizeof(kWcBdrLeftPatch));
		memcpy(page + kWcBdrRightOff, kWcBdrRightPatch, sizeof(kWcBdrRightPatch));
		skaleaPlugin.patchedWcBordersLeftRight = true;
		modified = true;
		DBGLOG("skalea", "patched WebCore paintCollapsedBorders (left/right) at page 0x%llx", pageOffset);
	}

	// Page Z34: WebCore::TileGrid::tileRectForTileIndex (snap edge-clamped tile dims UP to exact physical px)
	if (memcmp(page + kWcEdgePreOff, kWcEdgeOrig30, sizeof(kWcEdgeOrig30)) == 0 &&
	    memcmp(page + kWcEdgeCave1Off + 14, kWcTileTrapPat, sizeof(kWcTileTrapPat)) == 0 &&
	    memcmp(page + kWcEdgeCave2Off + 14, kWcTileTrapPat, sizeof(kWcTileTrapPat)) == 0 &&
	    memcmp(page + kWcEdgeCave3Off + 14, kWcTileTrapPat, sizeof(kWcTileTrapPat)) == 0 &&
	    memcmp(page + kWcEdgeCave4Off + 14, kWcTileTrapPat, sizeof(kWcTileTrapPat)) == 0 &&
	    memcmp(page + kWcEdgeCave5Off + 14, kWcTileTrapPat, sizeof(kWcTileTrapPat)) == 0) {
		memcpy(page + kWcEdgeCave1Off, kWcEdgeCave1, sizeof(kWcEdgeCave1));
		memcpy(page + kWcEdgeCave2Off, kWcEdgeCave2, sizeof(kWcEdgeCave2));
		memcpy(page + kWcEdgeCave3Off, kWcEdgeCave3, sizeof(kWcEdgeCave3));
		memcpy(page + kWcEdgeCave4Off, kWcEdgeCave4, sizeof(kWcEdgeCave4));
		memcpy(page + kWcEdgeCave5Off, kWcEdgeCave5, sizeof(kWcEdgeCave5));
		memcpy(page + kWcEdgeCallOff, kWcEdgeCallPatch, sizeof(kWcEdgeCallPatch));
		skaleaPlugin.patchedWcEdgeTiles = true;
		modified = true;
		DBGLOG("skalea", "patched WebCore TileGrid::tileRectForTileIndex edge tiles at page 0x%llx", pageOffset);
	}

	if (modified) {
		skaleaPlugin.enqueueWireChunk(vp, pageOffset);
	}
}
