// Runs the patches of sequoia/appkit_window.py on the AppKit of this process only.
// The scale is faked here, so no window may ever reach the window server: a shown
// window with a scale the display does not have has crashed WindowServer.
//   python3 -I tests/appkit_window_bytes.py
//   clang -arch x86_64 -Ibuild tests/test_appkit_window.m -framework Cocoa -o build/test_appkit_window
#import <Cocoa/Cocoa.h>
#include <assert.h>
#include <dlfcn.h>
#include <libkern/OSCacheControl.h>
#include <mach-o/dyld.h>
#include <mach/mach.h>
#import <objc/runtime.h>
#include "test_appkit_window.h"

static uint8_t *image;
static double gScale = 1;
static double scaleHook(id self, SEL cmd) { return gScale; }

static void poke(uint32_t at, const void *bytes, size_t size) {
	mach_vm_address_t addr = (mach_vm_address_t)(image + at) & ~0xfffull;
	mach_vm_size_t len = (((mach_vm_address_t)(image + at) + size + 0xfff) & ~0xfffull) - addr;
	extern kern_return_t mach_vm_protect(vm_map_t, mach_vm_address_t, mach_vm_size_t, boolean_t, vm_prot_t);
	assert(mach_vm_protect(mach_task_self(), addr, len, 0, VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY) == 0);
	memcpy(image + at, bytes, size);
	assert(mach_vm_protect(mach_task_self(), addr, len, 0, VM_PROT_READ | VM_PROT_EXECUTE) == 0);
}

@interface NativeWidgetMacNSWindow : NSWindow
@end
@implementation NativeWidgetMacNSWindow
- (BOOL)canBecomeKeyWindow { return YES; }
@end
@interface Derived : NativeWidgetMacNSWindow
@end
@implementation Derived
@end
@interface NSWindow (Private)
- (NSRect)_validFrameForFrame:(NSRect)frame resizedFromEdge:(unsigned long)edge;
- (void)_setFrameCommon:(NSRect)frame display:(BOOL)display fromServer:(BOOL)fromServer;
@end

// What Chromium does with the size, see the header of the spec.
static bool good(double points) {
	const float px = (float)(int)points * (float)gScale, f = px - floorf(px);
	return f == 0 || f >= 0.5f;
}
static int want(int points) {
	for (int n = points; n >= 16 && n >= points - 7; n--)
		if (good(n)) return n;
	return points;
}
static NSSize content(NSWindow *w) { return [w contentRectForFrameRect:w.frame].size; }

static NSWindow *make(Class class, NSWindowStyleMask style) {
	NSWindow *w = [[class alloc] initWithContentRect:NSMakeRect(0, 0, 1, 1) styleMask:style
	                                         backing:NSBackingStoreBuffered defer:YES];
	w.releasedWhenClosed = NO;
	assert(w.windowNumber <= 0 && !w.visible); // deferred: no window server window
	return w;
}

static const NSWindowStyleMask kTitled = NSWindowStyleMaskTitled | NSWindowStyleMaskResizable;
static const NSWindowStyleMask kStyles[] = {NSWindowStyleMaskBorderless, kTitled, kTitled | NSWindowStyleMaskFullSizeContentView};
static const uint32_t kScales[] = {0x3f900000, 0x3f999999, 0x3fa00000, 0x3faaaaaa, 0x3fb6db6d, 0x3fc00000, 0x3fcccccc, 0x3fe00000, 0x3ff00000};

// Sets many frames and returns how many differ from the one asked for.
static int sweep(Class class, bool snapped) {
	int changed = 0;
	for (size_t s = 0; s < 3; s++) {
		NSWindow *w = make(class, kStyles[s]);
		for (int i = 0; i < 240; i++) {
			const int cw = 200 + i, ch = i < 120 ? 150 + 3 * i : 40 + i;
			const NSRect ask = [w frameRectForContentRect:NSMakeRect(60, 90, cw, ch)];
			[w setFrame:ask display:NO];
			const NSRect got = w.frame;
			const NSSize c = content(w);
			if (snapped) {
				assert(c.width == want(cw) && c.height == want(ch));
				assert(good(c.width) && good(c.height));
				assert(got.origin.x == ask.origin.x && NSMaxY(got) == NSMaxY(ask));
				[w setFrame:got display:NO]; // asking again changes nothing
				assert(NSEqualRects(got, w.frame));
			}
			changed += !NSEqualRects(got, ask);
		}
		assert(w.windowNumber <= 0);
		[w close];
	}
	return changed;
}

static void resize_edges(void) {
	// 1 left, 2 bottom, 4 right, 8 top
	NSWindow *w = make([Derived class], kTitled);
	[w setFrame:[w frameRectForContentRect:NSMakeRect(200, 200, want(400), want(300))] display:NO];
	const NSRect f0 = w.frame;
	for (unsigned long edge = 1; edge < 16; edge++) {
		if ((edge & 5) == 5 || (edge & 10) == 10) continue;
		for (int d = 1; d < 12; d++) {
			NSRect f = f0;
			if (edge & 5) f.size.width += d;
			if (edge & 10) f.size.height += d;
			if (edge & 1) f.origin.x -= d;
			if (edge & 2) f.origin.y -= d;
			const NSRect got = [w _validFrameForFrame:f resizedFromEdge:edge];
			const NSSize c = [w contentRectForFrameRect:got].size;
			assert(good(c.width) && good(c.height));
			// the edge that is not dragged stays where it is
			if (edge & 1) assert(NSMaxX(got) == NSMaxX(f0)); else assert(NSMinX(got) == NSMinX(f0));
			if (edge & 2) assert(NSMaxY(got) == NSMaxY(f0)); else assert(NSMinY(got) == NSMinY(f0));
		}
	}
	[w close];
}

static int valid_same(Class class) {
	int changed = 0;
	NSWindow *w = make(class, kTitled);
	for (int i = 0; i < 200; i++) {
		const NSRect f = NSMakeRect(50.25 + i, 60.5, 300 + i + (i % 4) * 0.25, 250 + 2 * i + (i % 3) / 3.0);
		changed += !NSEqualRects(f, [w _validFrameForFrame:f resizedFromEdge:4]);
	}
	[w close];
	return changed;
}

int main(void) {
	@autoreleasepool {
		setbuf(stdout, NULL);
		[NSApplication sharedApplication];
		NSApp.activationPolicy = NSApplicationActivationPolicyProhibited;
		for (uint32_t i = 0; i < _dyld_image_count(); i++)
			if (strstr(_dyld_get_image_name(i), "/AppKit.framework/"))
				image = (uint8_t *)_dyld_get_image_header(i);
		assert(image);
		const size_t count = sizeof(kPatches) / sizeof(kPatches[0]);
		// With Skalea loaded this process already has the patches; start from the originals.
		for (size_t i = 0; i < count; i++)
			if (memcmp(image + kPatches[i].at, kPatches[i].to, kPatches[i].size) == 0)
				poke(kPatches[i].at, kPatches[i].from, kPatches[i].size);
		for (size_t i = 0; i < count; i++)
			if (memcmp(image + kPatches[i].at, kPatches[i].from, kPatches[i].size) != 0) {
				printf("%s: this AppKit is not the original 24H232 one\n", kPatches[i].group);
				return 1;
			}
		class_replaceMethod([NSScreen class], @selector(backingScaleFactor), (IMP)scaleHook, "d@:");
		class_replaceMethod([NSWindow class], @selector(backingScaleFactor), (IMP)scaleHook, "d@:");

		gScale = *(const float *)&kScales[3];
		const int bad = sweep([Derived class], false), validBefore = valid_same([Derived class]);
		const int plainBefore = sweep([NSWindow class], false), panelBefore = sweep([NSPanel class], false);
		assert(bad == 0);
		for (size_t i = 0; i < count; i++) poke(kPatches[i].at, kPatches[i].to, kPatches[i].size);

		for (size_t k = 0; k < sizeof(kScales) / sizeof(kScales[0]); k++) {
			gScale = *(const float *)&kScales[k];
			const int n = sweep([Derived class], true);
			assert(sweep([NativeWidgetMacNSWindow class], true) == n);
			resize_edges();
			assert(sweep([NSWindow class], false) == plainBefore && sweep([NSPanel class], false) == panelBefore);
			if (gScale == 1.5) assert(n == 0 && valid_same([Derived class]) == validBefore);
			assert(valid_same([NSWindow class]) == validBefore);
			printf("[PASS] %.4f: %d of 720 frames made smaller, other windows unchanged\n", gScale, n);
		}
		for (double s = 1; s <= 3; s++) {
			gScale = s;
			assert(sweep([Derived class], false) == 0 && valid_same([Derived class]) == validBefore);
		}
		printf("[PASS] 1x, 2x and 3x change nothing\n");

		// A frame from the window server is taken as it is.
		gScale = *(const float *)&kScales[3];
		NSWindow *w = make([Derived class], NSWindowStyleMaskBorderless);
		[w _setFrameCommon:NSMakeRect(10, 20, 400, 301) display:NO fromServer:YES];
		assert(NSEqualSizes(w.frame.size, NSMakeSize(400, 301)));
		[w setFrame:NSMakeRect(10, 20, 400, 301) display:NO];
		assert(NSEqualSizes(w.frame.size, NSMakeSize(399, 300)));
		printf("[PASS] fromServer frame unchanged\n");
		NSWindow *born = [[Derived alloc] initWithContentRect:NSMakeRect(10, 20, 400, 301) styleMask:NSWindowStyleMaskBorderless
		                                              backing:NSBackingStoreBuffered defer:YES];
		printf("[INFO] size given at creation: 400x301 -> %gx%g\n", born.frame.size.width, born.frame.size.height);
	}
	return 0;
}
