// Shows what System Settings > Displays gets from MonitorPanel, before and after
// the patches of sequoia/monitorpanel.py. They are applied only to this process's
// copy of MonitorPanel, and no display mode is changed.
// Needs macOS 15.8.2 (24H232), x86_64h, with Skalea's fractional modes present.
//
//   python3 -I tests/monitorpanel_bytes.py
//   clang -arch x86_64 -O1 -Wall -Ibuild tests/test_monitorpanel.m -framework Foundation \
//     -framework CoreGraphics -o build/test_monitorpanel && build/test_monitorpanel [-v]

#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>
#import <objc/message.h>
#import <objc/runtime.h>
#undef NDEBUG
#include <assert.h>
#include <dlfcn.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include "test_monitorpanel.h"

typedef struct { // _CGSDisplayModeDescription
	int number, flags, width, height, depth, rowBytes, bpp, bps, spp, rate, dpiX, dpiY;
	char encoding[129];
	int version, length, fixedRate, ioFlags, ioNumber, pixelsWide, pixelsHigh;
	float scale;
} Desc;
_Static_assert(sizeof(Desc) == 0xd4 && offsetof(Desc, scale) == 0xd0, "Desc");

static uint8_t *image;

static void apply(const char *group, bool on) {
	for (size_t i = 0; i < sizeof(kPatches) / sizeof(*kPatches); i++) {
		if (strcmp(kPatches[i].group, group)) continue;
		uint8_t *at = image + kPatches[i].at;
		const uint8_t *from = on ? kPatches[i].from : kPatches[i].to, *to = on ? kPatches[i].to : kPatches[i].from;
		mach_vm_address_t page = (mach_vm_address_t)at & ~0xfffull;
		mach_vm_size_t size = (((mach_vm_address_t)at + kPatches[i].size + 0xfff) & ~0xfffull) - page;
		if (memcmp(at, to, kPatches[i].size) == 0) continue;
		assert(memcmp(at, from, kPatches[i].size) == 0);
		assert(mach_vm_protect(mach_task_self(), page, size, 0, VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY) == 0);
		memcpy(at, to, kPatches[i].size);
		assert(mach_vm_protect(mach_task_self(), page, size, 0, VM_PROT_READ | VM_PROT_EXECUTE) == 0);
	}
}

// ---- a made-up panel: same modes, other density, connection and rates ------

// dpi 0: the real one. stock: without Skalea's modes, and with 2 the default is the
// 2x native mode as on a Retina panel; 3 also doubles every size, which makes it 4K.
static struct { int dpi, builtin, stock; bool oneRate; } fake;
static void (*realModes)(id, SEL, Desc *, int *);
static unsigned (*realStatus)(id, SEL, unsigned);

static void fakeModes(id self, SEL _cmd, Desc *modes, int *count) {
	realModes(self, _cmd, modes, count);
	if (!fake.dpi) return;
	int kept = 0;
	for (int i = 0; i < *count; i++) {
		Desc m = modes[i];
		if (fake.oneRate && m.rate != 60) continue;
		if (fake.stock && m.scale > 1 && m.scale < 2) continue;
		m.dpiX = m.dpiX * fake.dpi / 158;
		m.dpiY = m.dpiY * fake.dpi / 158;
		if (fake.stock >= 2) {
			m.flags &= ~2;
			if (m.scale == 2 && m.pixelsWide == 1920 && m.pixelsHigh == 1080 && m.rate == 60 && !(m.flags & 0x40000000))
				m.flags = 0x02000007;
			else if (m.scale == 2 && !(m.flags & 0x200)) // the other 16:9 ones
				m.flags = (m.flags & ~0xe0000000) | 1;
		}
		if (fake.stock == 3) {
			m.width *= 2, m.height *= 2, m.pixelsWide *= 2, m.pixelsHigh *= 2;
			m.dpiX *= 2, m.dpiY *= 2;
		}
		modes[kept++] = m;
	}
	*count = kept;
}

static unsigned fakeStatus(id self, SEL _cmd, unsigned query) {
	return fake.dpi && query == 5 ? fake.builtin : realStatus(self, _cmd, query);
}

static long get(id object, const char *name) {
	return ((char (*)(id, SEL))objc_msgSend)(object, sel_registerName(name));
}
static NSArray *list(id display, const char *name, NSUInteger type) {
	return ((id (*)(id, SEL, NSUInteger))objc_msgSend)(display, sel_registerName(name), type);
}
static Desc *desc(id mode) { return ((Desc * (*)(id, SEL))objc_msgSend)(mode, sel_registerName("modeDescription")); }

// The decision of DisplaysExt (0x57930, 0x54eb0): tiles or a plain list.
static bool tiles(id display) {
	if (get(display, "isBuiltInRetina")) return true;
	NSArray *modes = list(display, "modesOfType:", 0);
	if (!get(display, "is4K") || (modes.count != 4 && modes.count != 5)) return false;
	for (id mode in modes)
		if (desc(mode)->scale == 1.0f && !((char (*)(id, SEL, id))objc_msgSend)(display, sel_registerName("isModeNative:"), mode))
			return false;
	return true;
}

static bool verbose;

static NSArray *show(id display, const char *title, bool *gotTiles) {
	((void (*)(id, SEL))objc_msgSend)(display, sel_registerName("refreshModes"));
	NSArray *names = list(display, "resolutionsOfType:", 0);
	*gotTiles = tiles(display);
	printf("%-34s %s  4K %ld  retina %ld  modes %lu  %s\n", title, *gotTiles ? "TILES" : "list ", get(display, "is4K"),
	       get(display, "isBuiltInRetina"), (unsigned long)list(display, "modesOfType:", 0).count,
	       [names componentsJoinedByString:@", "].UTF8String);
	if (verbose)
		for (int type = 1; type <= 5; type++)
			printf("    type %d: %s\n", type, [list(display, "resolutionsOfType:", type) componentsJoinedByString:@", "].UTF8String);
	return names;
}

// Everything DisplaysExt reads, to compare two states.
static NSString *state(id display) {
	NSMutableString *out = [NSMutableString stringWithFormat:@"%ld %ld %ld;", get(display, "is4K"), get(display, "isHiDPI"),
	                                                         get(display, "isBuiltInRetina")];
	for (NSUInteger type = 0; type <= 5; type++) {
		for (id mode in list(display, "modesOfType:", type)) [out appendFormat:@" %d", desc(mode)->number];
		[out appendFormat:@" | %@;", [list(display, "resolutionsOfType:", type) componentsJoinedByString:@","]];
	}
	return out;
}

// The mode that bestDisplayMode(forResolutionString:) of DisplaysExt picks for a
// tile: the first one of modesForResolution: with the current refresh rate.
static Desc *clicked(id display, NSString *name, int rate) {
	for (id mode in ((id (*)(id, SEL, id))objc_msgSend)(display, sel_registerName("modesForResolution:"), name))
		if (desc(mode)->rate == rate) return desc(mode);
	return NULL;
}

static void *hook(Class class, const char *name, void *with) {
	return (void *)method_setImplementation(class_getInstanceMethod(class, sel_registerName(name)), with);
}

int main(int argc, char **argv) {
	@autoreleasepool {
		verbose = argc > 1;
		assert(dlopen("/System/Library/PrivateFrameworks/MonitorPanel.framework/MonitorPanel", RTLD_NOW));
		Class hw = objc_getClass("MPDisplayHW");
		Dl_info info;
		assert(dladdr((void *)class_getMethodImplementation(objc_getClass("MPDisplay"), sel_registerName("refreshModes")), &info));
		image = info.dli_fbase;
		int32_t modeBefore = CGDisplayModeGetIODisplayModeID(CGDisplayCopyDisplayMode(CGMainDisplayID()));
		realModes = hook(hw, "getDisplayModeDescriptions:count:", fakeModes);
		realStatus = hook(hw, "displayStatusQuery:", fakeStatus);
		// An MPDisplay of our own: no manager, no notifications.
		id display = ((id (*)(id, SEL, int))objc_msgSend)([objc_getClass("MPDisplay") alloc],
			sel_registerName("initWithCGSDisplayID:"), CGMainDisplayID());
		assert(display);

		for (int kind = 0; kind < 1 + 2 * 2 * 7; kind++) {
			static const int dpis[] = {82, 92, 102, 110, 127, 141, 158};
			memset(&fake, 0, sizeof(fake));
			char title[64] = "this panel";
			if (kind) {
				fake.dpi = dpis[(kind - 1) % 7];
				fake.builtin = (kind - 1) / 7 % 2 == 0;
				fake.oneRate = (kind - 1) / 14;
				snprintf(title, sizeof(title), "%s %d dpi, %s", fake.builtin ? "built-in" : "external", fake.dpi,
				         fake.oneRate ? "60 Hz" : "48+60 Hz");
			}
			bool was, is;
			apply("mp_hidpi", false); apply("mp_tiles", false);
			show(display, title, &was);
			apply("mp_hidpi", true);
			show(display, "  mp_hidpi", &is);
			apply("mp_tiles", true);
			NSArray *names = show(display, "  mp_hidpi + mp_tiles", &is);
			assert(!was);
			// Below 141 dpi only 3 sizes are picked, and that stays a list.
			assert(is == (!fake.dpi || fake.dpi >= 141));
			if (!is) continue;
			assert(names.count == 4);
			for (NSString *name in names) {
				Desc *mode = clicked(display, name, 60);
				assert(mode && mode->pixelsWide == 1920 && mode->pixelsHigh == 1080); // sharp
				assert(([name hasPrefix:[NSString stringWithFormat:@"%d ", mode->width]] && ![name containsString:@"("]));
				if (verbose) printf("    click %s: mode %d, scale %g, %d Hz\n", name.UTF8String, mode->number, mode->scale, mode->rate);
			}
		}

		// Displays without fractional modes must not change at all.
		for (int kind = 0; kind < 2 * 2 * 2 * 3; kind++) {
			memset(&fake, 0, sizeof(fake));
			fake.dpi = kind & 1 ? 158 : 110;
			fake.builtin = kind >> 1 & 1;
			fake.oneRate = kind >> 2 & 1;
			fake.stock = 1 + kind / 8;
			char title[64];
			snprintf(title, sizeof(title), "stock %d, %s, %d dpi, %s", fake.stock, fake.builtin ? "built-in" : "external", fake.dpi,
			         fake.oneRate ? "60" : "48+60");
			bool was, is;
			apply("mp_hidpi", false); apply("mp_tiles", false);
			show(display, title, &was);
			NSString *before = state(display);
			apply("mp_hidpi", true); apply("mp_tiles", true);
			((void (*)(id, SEL))objc_msgSend)(display, sel_registerName("refreshModes"));
			is = tiles(display);
			assert(was == is && [before isEqual:state(display)]);
		}
		// Nothing of the other displays may stick to the object.
		memset(&fake, 0, sizeof(fake));
		bool is;
		show(display, "this panel again", &is);
		assert(is);
		puts("ok");
		assert(modeBefore == CGDisplayModeGetIODisplayModeID(CGDisplayCopyDisplayMode(CGMainDisplayID())));
	}
	return 0;
}
