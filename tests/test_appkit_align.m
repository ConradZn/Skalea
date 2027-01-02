// Runs the patches of sequoia/appkit_align.py on the AppKit of this process only, before
// and after. Windows are deferred and never ordered in: a shown window with a scale the
// display does not have has crashed WindowServer.
//   python3 -I tests/appkit_align_bytes.py
//   clang -arch x86_64 -Wall -Ibuild tests/test_appkit_align.m -framework Cocoa -framework QuartzCore -o build/test_appkit_align
//   build/test_appkit_align
#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>
#undef NDEBUG
#include <assert.h>
#include <mach-o/dyld.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#import <objc/runtime.h>
#include "test_appkit_align.h"

static uint8_t *image;
static double gScale;
static double scaleHook(id self, SEL cmd) { return gScale; }

@interface NSButtonCell (Private)
- (void)drawImage:(NSImage *)image withFrame:(NSRect)frame inView:(NSView *)view;
@end

static void poke(uint32_t at, const void *bytes, size_t size) {
	mach_vm_address_t addr = (mach_vm_address_t)(image + at) & ~0xfffull;
	mach_vm_size_t len = (((mach_vm_address_t)(image + at) + size + 0xfff) & ~0xfffull) - addr;
	assert(mach_vm_protect(mach_task_self(), addr, len, 0, VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY) == 0);
	memcpy(image + at, bytes, size);
	assert(mach_vm_protect(mach_task_self(), addr, len, 0, VM_PROT_READ | VM_PROT_EXECUTE) == 0);
}

static void patches(BOOL on) {
	for (size_t i = 0; i < sizeof(kPatches) / sizeof(kPatches[0]); i++) {
		const uint8_t *now = image + kPatches[i].at;
		assert(memcmp(now, kPatches[i].from, kPatches[i].size) == 0 || memcmp(now, kPatches[i].to, kPatches[i].size) == 0);
		poke(kPatches[i].at, on ? kPatches[i].to : kPatches[i].from, kPatches[i].size);
	}
}

static NSWindow *make(void) {
	NSWindow *w = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 200, 200) styleMask:NSWindowStyleMaskBorderless
	                                            backing:NSBackingStoreBuffered defer:YES];
	w.releasedWhenClosed = NO;
	assert(w.windowNumber <= 0 && !w.visible);
	return w;
}

static NSImage *bitmap(double w, double h, int pw, int ph, BOOL checker) {
	NSBitmapImageRep *rep = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL pixelsWide:pw pixelsHigh:ph
	    bitsPerSample:8 samplesPerPixel:4 hasAlpha:YES isPlanar:NO colorSpaceName:NSDeviceRGBColorSpace bytesPerRow:pw * 4 bitsPerPixel:32];
	for (int i = 0; i < pw * ph; i++) {
		const uint8_t v = !checker || ((i % pw) + (i / pw)) % 2 ? 255 : 0;
		memcpy(rep.bitmapData + 4 * i, (uint8_t[4]){v, v, v, 255}, 4);
	}
	rep.size = NSMakeSize(w, h);
	NSImage *img = [[NSImage alloc] initWithSize:rep.size];
	[img addRepresentation:rep];
	return img;
}

enum { N = 240 };
static CGContextRef canvas(uint8_t *pixels) {
	memset(pixels, 0, N * N * 4);
	CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
	CGContextRef c = CGBitmapContextCreate(pixels, N, N, 8, N * 4, space, kCGImageAlphaPremultipliedLast);
	CGColorSpaceRelease(space);
	return c;
}

static NSView *imageView(NSView *button) {
	for (NSView *v in button.subviews)
		if (strstr(class_getName(v.class), "ImageView")) return v;
	return nil;
}

// Size of the image view in NSButton against the size of the image it holds (a badge
// button makes its own smaller symbol).
typedef struct { int count, wrong, offGrid; double grey, drift; NSRect frames[2000]; } Views;
static void views(Views *r, NSImage *img, BOOL checker) {
	static const NSBezelStyle kStyles[] = {NSBezelStylePush, NSBezelStyleFlexiblePush, NSBezelStyleSmallSquare, NSBezelStyleToolbar,
	                                       NSBezelStyleAccessoryBarAction, NSBezelStyleBadge};
	static uint8_t pixels[N * N * 4];
	memset(r, 0, sizeof(*r));
	for (int s = 0; s < 6; s++) for (int h = 0; h < 10; h++) for (int pos = NSImageOnly; pos <= NSImageRight; pos++) @autoreleasepool {
		NSWindow *w = make();
		w.contentView.wantsLayer = YES;
		NSButton *b = [[NSButton alloc] initWithFrame:NSMakeRect(20, 20, 80 + h, 20 + h)];
		b.title = @"Play";
		b.image = img;
		b.bezelStyle = kStyles[s];
		b.imagePosition = pos;
		[w.contentView addSubview:b];
		[w layoutIfNeeded];
		NSView *v = imageView(b);
		assert(v);
		const NSRect f = v.frame;
		const NSSize size = [(NSImage *)[v valueForKey:@"image"] size];
		const double pw = f.size.width * gScale, ph = f.size.height * gScale;
		r->wrong += fabs(pw - size.width * gScale) > 0.51 || fabs(ph - size.height * gScale) > 0.51;
		r->offGrid += fabs(f.origin.x * gScale - round(f.origin.x * gScale)) > 1e-6 || fabs(f.origin.y * gScale - round(f.origin.y * gScale)) > 1e-6;
		assert(r->count < 2000);
		r->frames[r->count++] = f;
		if (checker) { // how far from black and white a checkerboard of device pixels ends up
			CGContextRef c = canvas(pixels);
			CGContextScaleCTM(c, gScale, gScale);
			NSRect to = NSMakeRect(0, 0, f.size.width, f.size.height);
			NSGraphicsContext.currentContext = [NSGraphicsContext graphicsContextWithCGContext:c flipped:NO];
			[img drawInRect:to];
			NSGraphicsContext.currentContext = nil;
			double grey = 0;
			int inside = 0;
			for (int i = 0; i < N * N; i++) if (pixels[4 * i + 3]) inside++, grey += MIN(pixels[4 * i], 255 - pixels[4 * i]) / 127.5;
			r->grey += grey / inside;
			CGContextRelease(c);
		}
		assert(w.windowNumber <= 0);
		[w close];
	}
	r->grey /= r->count;
}

// Draws through the cell; returns covered area in pixels.
static double drawn(uint8_t *pixels, double w, double h, NSRect frame, NSBezelStyle style) {
	NSWindow *win = make();
	NSButton *b = [[NSButton alloc] initWithFrame:NSMakeRect(0, 0, 160, 160)];
	[win.contentView addSubview:b];
	NSButtonCell *cell = b.cell;
	cell.imageScaling = NSImageScaleNone;
	cell.bezelStyle = style;
	NSImage *img = bitmap(w, h, 2 * w, 2 * h, NO);
	cell.image = img;
	CGContextRef c = canvas(pixels);
	CGContextTranslateCTM(c, 0, N);
	CGContextScaleCTM(c, gScale, -gScale);
	NSGraphicsContext.currentContext = [NSGraphicsContext graphicsContextWithCGContext:c flipped:YES];
	[cell drawImage:img withFrame:frame inView:b];
	NSGraphicsContext.currentContext = nil;
	CGContextRelease(c);
	[win close];
	double area = 0;
	for (int i = 0; i < N * N; i++) area += pixels[4 * i + 3] / 255.0;
	return area;
}

static int clipped(void) { // the image fits its frame and still loses something
	static uint8_t pixels[N * N * 4];
	int lost = 0;
	for (int size = 7; size < 65; size++) for (int dx = 0; dx < 4; dx++) for (int room = 0; room < 2; room++) @autoreleasepool {
		const double area = drawn(pixels, size, size, NSMakeRect(20 + dx / gScale, 20 + dx / gScale, size + room, size + room), NSBezelStyleFlexiblePush);
		lost += size * size * gScale * gScale - area > 0.2 * size * gScale;
	}
	return lost;
}

static void overflow(void) { // images that are too large are clipped as before
	static uint8_t a[N * N * 4], b[N * N * 4];
	for (int i = 0; i < 60; i++) @autoreleasepool {
		const double w = 20 + (i % 3) * 7, h = 20 + (i / 3 % 3) * 7;
		const NSRect frame = NSMakeRect(20 + i % 5, 20 + i % 4, 20 + (i % 2) * 0.5, 20 + (i % 7) * 0.25);
		if (w <= frame.size.width && h <= frame.size.height) continue;
		patches(NO);
		const double before = drawn(a, w, h, frame, NSBezelStyleFlexiblePush);
		patches(YES);
		const double after = drawn(b, w, h, frame, NSBezelStyleFlexiblePush);
		assert(before > 0 && before < w * h * gScale * gScale - 1);
		// The only difference allowed: one side overflows and the other is equal but for the conversion error.
		if (w > frame.size.width && h > frame.size.height) assert(memcmp(a, b, sizeof(a)) == 0);
		assert(after >= before - 1e-6 && after - before < 0.75 * MAX(w, h) * gScale);
	}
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
		const double real = make().backingScaleFactor;
		printf("scale of this display %.4f (not faked)\n", real);
		static const double kScales[] = {0, 1, 2, 1.125, 1.25, 4 / 3.0, 1.5, 1.6, 1.75};
		static Views before, after;
		int viewsFixed = 0, clipsFixed = 0;
		for (size_t s = 0; s < sizeof(kScales) / sizeof(kScales[0]); s++) {
			gScale = kScales[s];
			if (s == 0) gScale = real;
			if (s == 1) {
				method_setImplementation(class_getInstanceMethod(NSWindow.class, @selector(backingScaleFactor)), (IMP)scaleHook);
				method_setImplementation(class_getInstanceMethod(NSScreen.class, @selector(backingScaleFactor)), (IMP)scaleHook);
			}
			const BOOL whole = gScale == floor(gScale);
			const int px = lround(16 * gScale);
			const BOOL exact = fabs(16 * gScale - px) < 1e-9;
			printf("== %.4f%s\n", gScale, s == 0 ? " real" : "");
			NSImage *images[] = {bitmap(16, 16, px, px, YES), [NSImage imageWithSystemSymbolName:@"gear" accessibilityDescription:nil],
			                     bitmap(13, 11, 26, 22, NO)};
			for (int i = 0; i < 3; i++) {
				patches(NO);
				views(&before, images[i], i == 0 && exact);
				patches(YES);
				views(&after, images[i], i == 0 && exact);
				printf("  %gx%g pt image, %d views: off by more than half a pixel %d -> %d, origin off the pixel grid %d -> %d",
				       images[i].size.width, images[i].size.height, after.count, before.wrong, after.wrong, before.offGrid, after.offGrid);
				if (i == 0 && exact) printf(", blur of a pixel checkerboard %.4f -> %.4f", before.grey, after.grey);
				printf("\n");
				assert(after.wrong == 0 && after.offGrid == before.offGrid);
				viewsFixed += before.wrong;
				for (int k = 0; k < after.count; k++) { // the origin never moves; at 1x and 2x nothing changes
					assert(NSEqualPoints(before.frames[k].origin, after.frames[k].origin));
					if (whole) assert(NSEqualRects(before.frames[k], after.frames[k]));
				}
			}
			patches(NO);
			const int lost = clipped();
			patches(YES);
			const int left = clipped();
			printf("  drawImage: clipped although it fits, of 464: %d -> %d\n", lost, left);
			assert(left == 0 && (!whole || lost == 0));
			clipsFixed += lost;
			overflow();
		}
		assert(viewsFixed > 0 && clipsFixed > 0); // else the test shows nothing
		patches(NO);
		puts("ok");
	}
}
