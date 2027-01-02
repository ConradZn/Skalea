// Runs the patch of sequoia/webcore.py on the WebCore of this process only. A WebView
// (WebKitLegacy, WebCore in process) without a window makes real page tiles, and
// CARenderer composites them into a texture. Nothing is shown and no window exists.
//   python3 -I tests/coreui_webcore_bytes.py
//   clang -arch x86_64 -Wall -Wno-deprecated-declarations -Ibuild tests/test_webcore.m -framework Cocoa -framework WebKit -framework QuartzCore -framework Metal -o build/test_webcore
//   build/test_webcore <scale> <0 original | 1 patched>      prints tile size and seam pixels
//   build/test_webcore logic                                  the patched fragment alone
#import <Cocoa/Cocoa.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#import <WebKit/WebKit.h>
#undef NDEBUG
#include <assert.h>
#include <mach-o/dyld.h>
#include <mach/mach.h>
#include "test_webcore.h"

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
		assert(!memcmp(now, kPatches[i].from, kPatches[i].size) || !memcmp(now, kPatches[i].to, kPatches[i].size));
		poke(kPatches[i].at, on ? kPatches[i].to : kPatches[i].from, kPatches[i].size);
	}
}
static void find(const char *name) {
	for (uint32_t i = 0; i < _dyld_image_count(); i++)
		if (strstr(_dyld_get_image_name(i), name)) image = (uint8_t *)_dyld_get_image_header(i);
	assert(image);
}

@interface WebView (Private)
- (void)_setCustomBackingScaleFactor:(CGFloat)scale;
@end

static CALayer *tiled(CALayer *layer) {
	if ([NSStringFromClass(layer.class) isEqualToString:@"WebTiledBackingLayer"]) return layer;
	for (CALayer *sub in layer.sublayers) {
		CALayer *found = tiled(sub);
		if (found) return found;
	}
	return nil;
}
static void spin(double seconds) {
	[NSRunLoop.currentRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:seconds]];
	[CATransaction flush];
}

static int page(double scale, bool patched) {
	[NSApplication sharedApplication];
	WebView *view = [[WebView alloc] initWithFrame:NSMakeRect(0, 0, 1300, 900)];
	find("/WebCore.framework/Versions/A/WebCore");
	apply(patched);
	view.wantsLayer = YES;
	[view _setCustomBackingScaleFactor:scale];
	[view.mainFrame loadHTMLString:@"<body style='margin:0'><div style='will-change:transform;width:1300px;height:5000px;background:white'>.</div>" baseURL:nil];
	spin(2);
	[view displayIfNeeded];
	spin(0.5);
	assert(!view.window && NSApp.windows.count == 0);

	CALayer *layer = tiled(view.layer);
	assert(layer);
	int width = 0, height = 0, count = 0;
	double right = 0, bottom = 0;
	for (CALayer *container in layer.sublayers)
		for (CALayer *tile in container.sublayers) {
			assert(tile.contentsScale == (float)scale);
			if (tile.position.x == 0 && tile.position.y == 0) width = tile.bounds.size.width, height = tile.bounds.size.height;
			right = MAX(right, tile.position.x + tile.bounds.size.width);
			bottom = MAX(bottom, tile.position.y + tile.bounds.size.height);
			[tile displayIfNeeded];
			count++;
		}
	assert(count >= 4);

	const int pw = floor(MIN(right, 1300) * scale), ph = floor(bottom * scale);
	id<MTLDevice> device = MTLCreateSystemDefaultDevice();
	id<MTLCommandQueue> queue = [device newCommandQueue];
	MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:pw height:ph mipmapped:NO];
	d.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
	d.storageMode = MTLStorageModeManaged;
	id<MTLTexture> texture = [device newTextureWithDescriptor:d];
	[layer removeFromSuperlayer];
	CALayer *root = [CALayer layer], *zoom = [CALayer layer];
	root.bounds = CGRectMake(0, 0, pw, ph);
	root.anchorPoint = zoom.anchorPoint = layer.anchorPoint = CGPointZero;
	root.position = zoom.position = layer.position = CGPointZero;
	root.backgroundColor = CGColorGetConstantColor(kCGColorBlack);
	zoom.affineTransform = CGAffineTransformMakeScale(scale, scale);
	[zoom addSublayer:layer];
	[root addSublayer:zoom];
	CARenderer *renderer = [CARenderer rendererWithMTLTexture:texture options:@{kCARendererMetalCommandQueue: queue}];
	renderer.layer = root;
	renderer.bounds = root.bounds;
	spin(0.2);
	[renderer beginFrameAtTime:CACurrentMediaTime() timeStamp:NULL];
	[renderer addUpdateRect:renderer.bounds];
	[renderer render];
	[renderer endFrame];
	id<MTLCommandBuffer> buffer = [queue commandBuffer];
	id<MTLBlitCommandEncoder> blit = [buffer blitCommandEncoder];
	[blit synchronizeResource:texture];
	[blit endEncoding];
	[buffer commit];
	[buffer waitUntilCompleted];
	uint32_t *pixels = malloc(pw * ph * 4);
	[texture getBytes:pixels bytesPerRow:pw * 4 fromRegion:MTLRegionMake2D(0, 0, pw, ph) mipmapLevel:0];
	int dark = 0, white = 0, lowest = 255;
	for (int y = 4; y < ph - 4; y++)
		for (int x = 40; /* right of the text that makes WebCore use tiles */ x < pw - 4; x++) {
			const int g = pixels[y * pw + x] >> 8 & 255;
			if (g < 250) dark++, lowest = MIN(lowest, g);
			else white++;
		}
	printf("scale %.4f %s: tile %dx%d pt = %.2fx%.2f px, %d tiles, seam pixels %d of %d, darkest %d\n", scale,
	       patched ? "patched " : "original", width, height, width * scale, height * scale, count, dark, dark + white, lowest);
	assert(white > dark);
	return 0;
}

// The patched site on made-up objects: image + site up to the next instruction.
static uint64_t snap(float scale, uint32_t w, uint32_t h) {
	uint8_t controller[0x40] = {0}, grid[0xc0] = {0};
	*(float *)(controller + 0x24) = scale;
	*(void **)(grid + 0x18) = controller;
	*(float *)(grid + 0xb8) = 1.37f; // pinch zoom, must not matter
	uint64_t rax = (uint64_t)h << 32 | w, r14 = 0;
	void *site = image + kPatches[0].at;
	__asm__ volatile(
		"	subq $0x80, %%rsp\n	pushq %%rbx\n	pushq %%r14\n"
		"	movq %3, %%rbx\n	callq *%%rcx\n"
		"	movq %%r14, %%rdx\n	popq %%r14\n	popq %%rbx\n	addq $0x80, %%rsp\n	movq %%rdx, %1\n"
		: "+a"(rax), "=&S"(r14), "+c"(site) : "D"(grid)
		: "rdx", "r8", "r9", "r10", "r11", "xmm0", "xmm1", "xmm2", "cc", "memory");
	assert(r14 == rax >> 32);
	return rax;
}
static int logic(void) {
	[WebView class];
	find("/WebCore.framework/Versions/A/WebCore");
	apply(true);
	poke(kPatches[0].at + kPatches[0].size, (uint8_t[]){0xc3}, 1); // ret, this process only
	static const struct { float scale; uint32_t size; } want[] = {{1, 512}, {2, 512}, {1.125f, 512}, {1.25f, 512}, {1.5f, 512}, {1.75f, 512}, {1.875f, 512},
		{1.2f, 510}, {4 / 3.f, 510}, {10 / 7.f, 511}, {1.6f, 510}, {0, 512}, {NAN, 512}, {INFINITY, 512}, {1.0123f, 0}};
	for (size_t i = 0; i < sizeof(want) / sizeof(*want); i++)
		for (int ulp = -1; ulp <= 1; ulp++) { // the scales in use are truncated, 0x3faaaaaa
			float scale = want[i].scale;
			if (isfinite(scale) && scale) *(uint32_t *)&scale += ulp;
			const uint64_t n = snap(scale, 512, 512);
			if (want[i].size) assert(n == ((uint64_t)want[i].size << 32 | want[i].size));
			assert((uint32_t)n >= 505 && (uint32_t)n <= 512);
			for (uint32_t d = 505; d <= 512; d++) assert(snap(scale, d, 1000) == (1000ull << 32 | (uint32_t)n)); // kept size, new scale
			for (uint32_t d = 513; d < 4200; d += 7) assert(snap(scale, d, d + 1) == ((uint64_t)(d + 1) << 32 | d)); // page sizes stay
			assert(snap(scale, 1, 0) == 1 && snap(scale, 504, 0x7fffffff) == (0x7fffffffull << 32 | 504));
		}
	puts("logic ok");
	return 0;
}

int main(int argc, char **argv) {
	@autoreleasepool {
		if (argc == 2 && !strcmp(argv[1], "logic")) return logic();
		if (argc != 3) return 2;
		return page(atof(argv[1]), atoi(argv[2]));
	}
}
