// Runs the patch of sequoia/coreui.py on the CoreUI of this process only. Draws into
// bitmaps: there is no window.
//   python3 -I tests/coreui_webcore_bytes.py
//   clang -arch x86_64 -Wall -Wno-deprecated-declarations -Ibuild tests/test_coreui.m -framework Cocoa -framework Carbon -o build/test_coreui
#import <Carbon/Carbon.h>
#import <Cocoa/Cocoa.h>
#undef NDEBUG
#include <assert.h>
#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <mach/mach.h>
#include "test_coreui.h"

extern kern_return_t mach_vm_protect(vm_map_t, mach_vm_address_t, mach_vm_size_t, boolean_t, vm_prot_t);
static uint8_t *image;
static void poke(uint32_t at, const void *bytes, size_t size) {
	mach_vm_address_t addr = (mach_vm_address_t)(image + at) & ~0xfffull;
	mach_vm_size_t len = (((mach_vm_address_t)(image + at) + size + 0xfff) & ~0xfffull) - addr;
	assert(mach_vm_protect(mach_task_self(), addr, len, 0, VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY) == 0);
	memcpy(image + at, bytes, size);
	assert(mach_vm_protect(mach_task_self(), addr, len, 0, VM_PROT_READ | VM_PROT_EXECUTE) == 0);
}
static void apply(bool on) {
	for (size_t i = 0; i < sizeof(kPatches) / sizeof(*kPatches); i++) {
		const uint8_t *now = image + kPatches[i].at;
		// A cave (zeros on disk) may hold the shorter one of the running kext.
		bool cave = true;
		for (uint32_t k = 0; k < kPatches[i].size; k++) cave &= !kPatches[i].from[k];
		assert(cave || !memcmp(now, kPatches[i].from, kPatches[i].size) || !memcmp(now, kPatches[i].to, kPatches[i].size));
		poke(kPatches[i].at, on ? kPatches[i].to : kPatches[i].from, kPatches[i].size);
	}
}
static void find(const char *name) {
	for (uint32_t i = 0; i < _dyld_image_count(); i++)
		if (strstr(_dyld_get_image_name(i), name)) image = (uint8_t *)_dyld_get_image_header(i);
	assert(image);
}

// From kPopup on: controls the patches must leave alone.
enum { kPoints = 40, kHelp = 6, kSlider = 7, kCombo = 8, kDial = 9, kComboRtl = 10, kPopup = 11, kPush = 12, kField = 13, kKinds = 14 };
static const char *kNames[] = {"check", "check small", "check mini", "radio", "radio small", "radio mini", "help", "slider", "combo", "dial", "combo right to left", "popup", "push", "text field"};

static NSBitmapImageRep *draw(int kind, int state, double scale, bool hitheme) {
	const int px = ceil(kPoints * scale);
	NSBitmapImageRep *rep = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL pixelsWide:px pixelsHigh:px
		bitsPerSample:8 samplesPerPixel:4 hasAlpha:YES isPlanar:NO colorSpaceName:NSDeviceRGBColorSpace bytesPerRow:px * 4 bitsPerPixel:32];
	CGContextRef c = [NSGraphicsContext graphicsContextWithBitmapImageRep:rep].CGContext;
	CGContextScaleCTM(c, scale, scale);
	if (hitheme) {
		static OSStatus (*button)(const HIRect *, const HIThemeButtonDrawInfo *, CGContextRef, HIThemeOrientation, HIRect *);
		if (!button) button = dlsym(RTLD_DEFAULT, "HIThemeDrawButton");
		const ThemeButtonKind kinds[] = {kThemeCheckBox, kThemeSmallCheckBox, kThemeMiniCheckBox, kThemeRadioButton, kThemeSmallRadioButton, kThemeMiniRadioButton};
		HIThemeButtonDrawInfo info = {0, kThemeStateActive, kinds[kind], state ? kThemeButtonOn : kThemeButtonOff, 0};
		HIRect r = CGRectMake(10, 10, 18, 18);
		assert(button(&r, &info, c, kHIThemeOrientationNormal, NULL) == 0);
		return rep;
	}
	NSControl *v;
	if (kind == kSlider || kind == kDial) {
		NSSlider *sl = [[NSSlider alloc] initWithFrame:NSMakeRect(0, 0, kPoints, kPoints)];
		if (kind == kDial) sl.sliderType = NSSliderTypeCircular;
		v = sl;
		v.doubleValue = 0.5;
	} else if (kind == kCombo || kind == kComboRtl) {
		v = [[NSComboBox alloc] initWithFrame:NSMakeRect(0, 0, kPoints, kPoints)];
		if (kind == kComboRtl) v.userInterfaceLayoutDirection = NSUserInterfaceLayoutDirectionRightToLeft;
	} else if (kind == kPopup) {
		v = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(0, 0, kPoints, kPoints) pullsDown:NO];
	} else if (kind == kPush) {
		NSButton *b = [[NSButton alloc] initWithFrame:NSMakeRect(0, 0, kPoints, kPoints)];
		b.bezelStyle = NSBezelStyleRounded;
		b.title = @"";
		v = b;
	} else if (kind == kField) {
		v = [[NSTextField alloc] initWithFrame:NSMakeRect(0, 0, kPoints, kPoints)];
	} else {
		NSButton *b = [[NSButton alloc] initWithFrame:NSMakeRect(0, 0, kPoints, kPoints)];
		b.buttonType = kind == kHelp ? NSButtonTypeMomentaryLight : kind < 3 ? NSButtonTypeSwitch : NSButtonTypeRadio;
		if (kind == kHelp) b.bezelStyle = NSBezelStyleHelpButton;
		else b.controlSize = (NSControlSize[]){NSControlSizeRegular, NSControlSizeSmall, NSControlSizeMini}[kind % 3];
		b.title = @"";
		b.state = state;
		v = b;
	}
	[NSGraphicsContext saveGraphicsState];
	NSGraphicsContext.currentContext = [NSGraphicsContext graphicsContextWithCGContext:c flipped:YES];
	[v.cell drawWithFrame:v.bounds inView:v];
	[NSGraphicsContext restoreGraphicsState];
	return rep;
}

// What was drawn, whatever its position: the sum of the alpha in pt^2 and its spread
// (standard deviation) in pt. Scaling keeps both; cutting off or enlarging does not.
typedef struct { double sum, x, y; } Ink;
static Ink ink(NSBitmapImageRep *rep, double scale) {
	double s = 0, sx = 0, sy = 0, sxx = 0, syy = 0;
	for (int y = 0; y < rep.pixelsHigh; y++)
		for (int x = 0; x < rep.pixelsWide; x++) {
			const double a = rep.bitmapData[y * rep.bytesPerRow + x * 4 + 3] / 255.;
			s += a, sx += a * x, sy += a * y, sxx += a * x * x, syy += a * y * y;
		}
	assert(s > 0);
	return (Ink){s / scale / scale, sqrt(sxx / s - sx * sx / s / s) / scale, sqrt(syy / s - sy * sy / s / s) / scale};
}
static double error(Ink a, Ink b) {
	return fmax(fabs(a.sum / b.sum - 1), fmax(fabs(a.x / b.x - 1), fabs(a.y / b.y - 1)));
}
static bool same(NSBitmapImageRep *a, NSBitmapImageRep *b) {
	return !memcmp(a.bitmapData, b.bitmapData, a.bytesPerRow * a.pixelsHigh);
}

int main(int argc, char **argv) {
	@autoreleasepool {
		[NSApplication sharedApplication];
		draw(0, 0, 1, false);
		find("/CoreUI.framework/Versions/A/CoreUI");
		int bad = 0, total = 0;
		double old = 0, new = 0;
		const double scales[] = {1, 2, 1.125, 1.2, 1.25, 4 / 3., 10 / 7., 1.5, 1.6, 1.75, 1.875};
		for (int hi = 0; hi < 2; hi++)
			for (int kind = 0; kind < (hi ? 6 : kKinds); kind++)
				for (int state = 0; state < 2; state++) {
					apply(false);
					const Ink want = ink(draw(kind, state, 2, hi), 2);
					for (size_t s = 0; s < sizeof(scales) / sizeof(*scales); s++) {
						const double scale = scales[s];
						apply(false);
						NSBitmapImageRep *before = draw(kind, state, scale, hi);
						assert(same(before, draw(kind, state, scale, hi))); // repeatable
						apply(true);
						NSBitmapImageRep *after = draw(kind, state, scale, hi);
						if (s < 2 || kind >= kPopup) { // whole scales and other controls: same pixels
							assert(same(before, after));
							continue;
						}
						if (kind >= kHelp) { // help button and slider thumb: closer to 2x than before
							const Ink b = ink(before, scale), a = ink(after, scale);
							if (argc > 1 || error(a, want) >= error(b, want))
								printf("%s %d at %.3f: error %.1f%% before, %.1f%% after\n", kNames[kind], state, scale, 100 * error(b, want), 100 * error(a, want));
							assert(!same(before, after) && error(a, want) < error(b, want));
							if (kind >= kCombo) // combo box and dial: drawn as at 2x, so close at every scale
								assert(error(a, want) < 0.07);
							continue;
						}
						const Ink b = ink(before, scale), a = ink(after, scale);
						const bool isBad = scale == 1.5 && error(a, want) > 0.07;
						bad += isBad;
						if (scale == 1.5) assert(error(b, want) > 0.07);
						else old += error(b, want), new += error(a, want), total++;
						if (isBad || (argc > 1 && scale == 1.5))
							printf("%s%s %d at %.3f: want %.1f pt2 %.2f %.2f, before %.1f %.2f %.2f, after %.1f %.2f %.2f%s\n",
							       hi ? "HITheme " : "", kNames[kind], state, scale, want.sum, want.x, want.y, b.sum, b.x, b.y, a.sum, a.x, a.y, isBad ? " BAD" : "");
						assert(!same(before, after));
						if (argc > 1 && scale == 1.5 && !hi) {
							NSString *dir = @(argv[1]);
							[[before representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:[dir stringByAppendingFormat:@"/k%d_%d_before.png", kind, state] atomically:YES];
							[[after representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:[dir stringByAppendingFormat:@"/k%d_%d_after.png", kind, state] atomically:YES];
						}
					}
				}
		// Some sizes still lose a pixel row at 1.125 or 1.333: CoreUI puts them at -1.
		printf("1.5: %d bad. Other scales: mean error %.1f%% before, %.1f%% after\n", bad, 100 * old / total, 100 * new / total);
		assert(bad == 0 && new * 3 < old);
		puts("ok");
	}
	return 0;
}
