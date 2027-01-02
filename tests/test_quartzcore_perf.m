// Runs CA::OGL (the renderer WindowServer uses) in this process at a given device scale: a CARenderer
// draws layer trees into a texture, with and without the patch of sequoia/quartzcore_perf.py in this
// process's own QuartzCore. There is no window.
//   python3 -I tests/quartzcore_perf_bytes.py
//   clang -arch x86_64 -fobjc-arc -O1 -Wall -Ibuild tests/test_quartzcore_perf.m -framework Cocoa -framework Metal -framework QuartzCore -o build/test_quartzcore_perf
//   build/test_quartzcore_perf            the patch: pixels and time
//   build/test_quartzcore_perf dropped    numbers for the Tahoe patches that were not ported
#import <Cocoa/Cocoa.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#undef NDEBUG
#include <assert.h>
#include <mach-o/dyld.h>
#include <mach/mach.h>
#include "test_quartzcore_perf.h"

extern kern_return_t mach_vm_protect(vm_map_t, mach_vm_address_t, mach_vm_size_t, boolean_t, vm_prot_t);
@interface CAFilter : NSObject
+ (id)filterWithType:(NSString *)type;
@end

enum { kSetDeviceScale = 0x8aed0, kCullDilate = 0xa713a, kFinishJump = 0x5b546, kBlur4 = 0x129ca0, kBlur2 = 0x129e83 };
enum { kWidth = 800, kHeight = 600 };

static uint8_t *image;
static id<MTLDevice> device;
static id<MTLCommandQueue> queue;

static void poke(uint32_t at, const void *bytes, size_t size) {
	mach_vm_address_t addr = (mach_vm_address_t)(image + at) & ~0xfffull;
	mach_vm_size_t len = (((mach_vm_address_t)(image + at) + size + 0xfff) & ~0xfffull) - addr;
	assert(mach_vm_protect(mach_task_self(), addr, len, 0, VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY) == 0);
	memcpy(image + at, bytes, size);
	assert(mach_vm_protect(mach_task_self(), addr, len, 0, VM_PROT_READ | VM_PROT_EXECUTE) == 0);
}

static void apply(const char *group, bool on) {
	bool found = false;
	for (size_t i = 0; i < sizeof(kPatches) / sizeof(*kPatches); i++) {
		if (strcmp(kPatches[i].group, group)) continue;
		const uint8_t *now = image + kPatches[i].at;
		assert(!memcmp(now, kPatches[i].from, kPatches[i].size) || !memcmp(now, kPatches[i].to, kPatches[i].size));
		poke(kPatches[i].at, on ? kPatches[i].to : kPatches[i].from, kPatches[i].size);
		found = true;
	}
	assert(found);
}

// ---- layer trees ----

static uint32_t seed;
static uint32_t rnd(void) { seed = seed * 1103515245 + 12345; return (seed >> 16) & 0x7fff; }
static double between(double a, double b) { return a + (b - a) * rnd() / 32767.0; }
static id color(double r, double g, double b, double a) {
	return CFBridgingRelease(CGColorCreateGenericRGB(r, g, b, a));
}

static id picture(int w, int h, unsigned s) {
	uint32_t *p = malloc((size_t)(w * h) * 4);
	for (int i = 0; i < w * h; i++) {
		s = s * 1103515245 + 12345;
		const uint32_t v = ((s >> 16) & 0x3f) + (uint32_t)(i % w * 127 / w);
		p[i] = 0xff000000 | v << 16 | (uint32_t)(i / w * 200 / h) << 8 | v / 2;
	}
	CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
	CGContextRef c = CGBitmapContextCreate(p, w, h, 8, w * 4, space, (CGBitmapInfo)kCGImageAlphaNoneSkipFirst | kCGBitmapByteOrder32Little);
	id result = CFBridgingRelease(CGBitmapContextCreateImage(c));
	CGContextRelease(c);
	CGColorSpaceRelease(space);
	free(p);
	return result;
}

static CALayer *backdrop(void) {
	CALayer *root = [CALayer layer];
	root.frame = CGRectMake(0, 0, kWidth, kHeight);
	root.contents = picture(kWidth, kHeight, 5);
	return root;
}

static CALayer *overlapping(int count) {
	CALayer *root = backdrop();
	for (int i = 0; i < count; i++) {
		CALayer *c = [CALayer layer];
		c.frame = CGRectMake(1 + i, 1 + i, kWidth - 3 - i * 2, kHeight - 3 - i * 2);
		c.opaque = YES;
		c.contents = picture(kWidth, kHeight, i % 4);
		[root addSublayer:c];
	}
	return root;
}

static CALayer *cards(int columns, int count, double w, double h, double radius, unsigned edges) {
	CALayer *root = backdrop();
	for (int i = 0; i < count; i++) {
		CALayer *c = [CALayer layer];
		c.frame = CGRectMake(5 + i % columns * (w + 7), 5 + i / columns * (h + 7), w, h);
		c.masksToBounds = YES;
		c.cornerRadius = radius;
		c.edgeAntialiasingMask = edges;
		for (int k = 0; k < 2; k++) {
			CALayer *s = [CALayer layer];
			s.frame = CGRectMake(-3, k * h / 2, w + 10, h / 2);
			s.contents = picture(90, 22, i + k);
			[c addSublayer:s];
		}
		[root addSublayer:c];
	}
	return root;
}

static CALayer *blurred(double radius, NSString *quality) {
	CALayer *root = backdrop();
	for (int i = 0; i < 4; i++) {
		CALayer *b = [CALayer layer];
		b.frame = CGRectMake(21 + i % 2 * 380, 23 + i / 2 * 190, 331, 151);
		b.contents = picture(331, 151, i);
		id f = [CAFilter filterWithType:@"gaussianBlur"];
		[f setValue:@(radius) forKey:@"inputRadius"];
		[f setValue:quality forKey:@"inputQuality"];
		b.filters = @[f];
		[root addSublayer:b];
	}
	return root;
}

// Mostly opaque layers on whole or fractional points, nested, with everything that may stop a
// layer from covering what is behind it. filters: also shadows and blurs.
static CALayer *randomTree(bool filters, NSMutableArray<CALayer *> *all) {
	CALayer *root = backdrop();
	[all addObject:root];
	for (int i = 0, n = 6 + rnd() % 14; i < n; i++) {
		CALayer *c = [CALayer layer];
		double x = between(-60, 700), y = between(-60, 500), w = between(3, 600), h = between(3, 500);
		if (rnd() % 3) x = floor(x), y = floor(y), w = floor(w), h = floor(h);
		c.frame = CGRectMake(x, y, w, h);
		const uint32_t kind = rnd() % 10;
		if (kind < 6) {
			c.contents = picture(64 + rnd() % 200, 64 + rnd() % 200, i);
			c.opaque = YES;
		} else {
			c.backgroundColor = (__bridge CGColorRef)color(between(0, 1), between(0, 1), 0, kind < 8 ? 1 : 0.4);
		}
		if (rnd() % 5 == 0) c.opacity = between(0.2, 0.95);
		if (rnd() % 4 == 0) c.cornerRadius = between(1, 20);
		if (rnd() % 3 == 0) c.masksToBounds = YES;
		if (rnd() % 3 == 0) c.edgeAntialiasingMask = 0;
		if (rnd() % 5 == 0) {
			c.borderWidth = between(0.5, 4);
			c.borderColor = (__bridge CGColorRef)color(0, 0, 1, between(0.3, 1));
		}
		if (rnd() % 8 == 0) c.transform = CATransform3DMakeRotation(between(0, 6), 0, 0, 1);
		else if (rnd() % 8 == 0) c.transform = CATransform3DMakeScale(between(0.3, 1.7), between(0.3, 1.7), 1);
		if (filters && rnd() % 5 == 0) {
			c.shadowOpacity = 0.6;
			c.shadowRadius = between(1, 12);
		} else if (filters && rnd() % 6 == 0) {
			id f = [CAFilter filterWithType:@"gaussianBlur"];
			[f setValue:@(between(1, 20)) forKey:@"inputRadius"];
			c.filters = @[f];
		}
		[all[rnd() % all.count] addSublayer:c];
		[all addObject:c];
	}
	return root;
}

// ---- rendering ----

typedef struct {
	int passes;       // render target changes in the last frame
	double cpu, wall; // ms per frame, the first one left out
	NSData *pixels;
} Result;

// change: called before the last frame, which then only redraws what it touched.
static Result render(CALayer *layer, double scale, int frames, void (^change)(void)) {
	@autoreleasepool {
		const int w = ceil(kWidth * scale), h = ceil(kHeight * scale);
		MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:w height:h mipmapped:NO];
		d.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
		d.storageMode = MTLStorageModeManaged;
		id<MTLTexture> texture = [device newTextureWithDescriptor:d];
		id<MTLCommandBuffer> clear = [queue commandBuffer];
		MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
		pass.colorAttachments[0].texture = texture;
		pass.colorAttachments[0].loadAction = MTLLoadActionClear;
		pass.colorAttachments[0].storeAction = MTLStoreActionStore;
		[[clear renderCommandEncoderWithDescriptor:pass] endEncoding];
		[clear commit];

		CARenderer *renderer = [CARenderer rendererWithMTLTexture:texture options:@{kCARendererMetalCommandQueue : queue}];
		renderer.layer = layer;
		renderer.bounds = CGRectMake(0, 0, kWidth, kHeight);
		uint8_t **private = *(uint8_t ***)((uint8_t *)(__bridge void *)renderer + 8);
		uint8_t *context = private[5], *oglRenderer = private[6];
		((void (*)(void *, double))(image + kSetDeviceScale))(oglRenderer, scale);
		assert(*(int *)(oglRenderer + 0xd0) == (scale == floor(scale) ? (int)scale : 0));
		assert(oglRenderer[0xd4] == (scale != 1));
		[CATransaction flush];

		Result r = {0};
		for (int i = 0; i < frames; i++) {
			if (change && i == frames - 1) {
				change();
				[CATransaction flush];
			}
			const double start = CACurrentMediaTime();
			[renderer beginFrameAtTime:100 + i timeStamp:NULL];
			if (!change || i < frames - 1) [renderer addUpdateRect:renderer.bounds];
			[renderer render];
			const double rendered = CACurrentMediaTime();
			[renderer endFrame];
			r.passes = *(int *)(context + 0x344);
			id<MTLCommandBuffer> last = [queue commandBuffer];
			if (i == frames - 1) {
				id<MTLBlitCommandEncoder> blit = [last blitCommandEncoder];
				[blit synchronizeResource:texture];
				[blit endEncoding];
			}
			[last commit];
			[last waitUntilCompleted];
			if (i) {
				r.cpu += (rendered - start) * 1e3 / (frames - 1);
				r.wall += (CACurrentMediaTime() - start) * 1e3 / (frames - 1);
			}
		}
		NSMutableData *pixels = [NSMutableData dataWithLength:(NSUInteger)(w * h * 4)];
		[texture getBytes:pixels.mutableBytes bytesPerRow:w * 4 fromRegion:MTLRegionMake2D(0, 0, w, h) mipmapLevel:0];
		r.pixels = pixels;
		renderer.layer = nil;
		return r;
	}
}

static int difference(Result a, Result b) {
	const uint8_t *p = a.pixels.bytes, *q = b.pixels.bytes;
	int most = 0;
	assert(a.pixels.length == b.pixels.length);
	for (size_t i = 0; i < a.pixels.length; i++) most = MAX(most, abs(p[i] - q[i]));
	return most;
}

static int compare(const void *a, const void *b) {
	const double x = *(const double *)a, y = *(const double *)b;
	return (x > y) - (x < y);
}

// Medians of a and b, measured in turns.
static void measure(CALayer *(^tree)(void), double scale, void (^set)(bool), Result out[2]) {
	enum { kRuns = 9 };
	double cpu[2][kRuns], wall[2][kRuns];
	for (int i = 0; i < kRuns * 2; i++) {
		set(i & 1);
		out[i & 1] = render(tree(), scale, 6, nil);
		cpu[i & 1][i / 2] = out[i & 1].cpu;
		wall[i & 1][i / 2] = out[i & 1].wall;
	}
	set(false);
	for (int k = 0; k < 2; k++) {
		qsort(cpu[k], kRuns, sizeof(double), compare);
		qsort(wall[k], kRuns, sizeof(double), compare);
		out[k].cpu = cpu[k][kRuns / 2];
		out[k].wall = wall[k][kRuns / 2];
	}
}

static void row(const char *name, double scale, Result r[2]) {
	printf("  %-24s %gx  passes %d -> %d  cpu %.2f -> %.2f ms  cpu + gpu %.2f -> %.2f ms  largest difference %d\n", name, scale,
	       r[0].passes, r[1].passes, r[0].cpu, r[1].cpu, r[0].wall, r[1].wall, difference(r[0], r[1]));
}

// ---- the patch ----

static const double kScales[] = {1.125, 1.2, 1.25, 4.0 / 3, 10.0 / 7, 1.5, 1.6, 1.75, 1.875, 1, 2};
enum { kScaleCount = sizeof(kScales) / sizeof(*kScales) };

static int fuzz(uint32_t number, bool filters, bool partial, bool patched) {
	Result r[2];
	for (int k = 0; k < 2; k++) {
		apply("qc_bg_cull", k && patched);
		seed = number * 7919 + 1;
		NSMutableArray<CALayer *> *all = [NSMutableArray array];
		CALayer *root = randomTree(filters, all);
		CALayer *moved = all[1 + rnd() % (all.count - 1)];
		const double dx = between(-40, 40), dy = rnd() % 2 ? 3 : between(-9, 9);
		r[k] = render(root, kScales[number % kScaleCount], partial ? 2 : 1, partial ? ^{
			[CATransaction setDisableActions:YES];
			moved.position = CGPointMake(moved.position.x + dx, moved.position.y + dy);
		} : nil);
	}
	apply("qc_bg_cull", false);
	return difference(r[0], r[1]);
}

static void testCull(void) {
	enum { kTrees = 66 };
	// Two runs of the original may already differ by 1 in what is drawn through a surface. Cutting
	// layers into the visible rects makes that a little more common, never larger.
	int noisy[2] = {0, 0};
	for (uint32_t i = 0; i < kTrees; i++) {
		for (int patched = 0; patched < 2; patched++) {
			const int d = fuzz(i, i % 3 == 0, i & 1, patched);
			if (d > 1) printf("  tree %u at %gx: largest difference %d\n", i, kScales[i % kScaleCount], d);
			assert(d <= 1);
			noisy[patched] += d;
		}
	}
	printf("[PASS] bg_cull: %d random trees at 11 scales, full and partial redraw: same pixels +-1\n", kTrees);
	printf("  trees with a difference of 1: original twice %d, original and patched %d\n", noisy[0], noisy[1]);

	// The same trees must notice a shape that is too large.
	for (size_t i = 0; i < sizeof(kPatches) / sizeof(*kPatches); i++)
		assert(kPatches[i].at != 0xa7130 || (kPatches[i].to[9] == 0xba && kPatches[i].to[10] == 0xfe));
	for (int dilate = -2; dilate <= 6; dilate += 2) {
		int bad = 0;
		for (uint32_t i = 0; i < 18; i++) {
			Result r[2];
			for (int k = 0; k < 2; k++) {
				apply("qc_bg_cull", k);
				if (k) poke(kCullDilate, &dilate, 4);
				seed = i * 7919 + 1;
				r[k] = render(randomTree(false, [NSMutableArray array]), kScales[i % 9], 1, nil);
				if (k) poke(kCullDilate, &(int){-2}, 4);
			}
			bad += difference(r[0], r[1]) > 1;
		}
		apply("qc_bg_cull", false);
		printf("  shape grown by %2d px: %d of 18 trees wrong\n", dilate, bad);
		assert(dilate > -2 || bad == 0);
		assert(dilate < 6 || bad > 0);
	}

	Result r[2];
	for (int i = 0; i < 3; i++) {
		const double scale = (const double[]){1, 1.5, 2}[i];
		measure(^{ return overlapping(30); }, scale, ^(bool on) { apply("qc_bg_cull", on); }, r);
		row("30 overlapping layers", scale, r);
		assert(difference(r[0], r[1]) == 0);
	}
}

// ---- Tahoe patches that were not ported ----

static void blurThresholds(bool on) {
	const int32_t four = (int32_t)((on ? 0x3466d0 : 0x346670) - (kBlur4 + 8)); // 2.0 or 3.5
	const int32_t two = (int32_t)((on ? 0x3466f0 : 0x346690) - (kBlur2 + 8));  // 4.0 or 12.25
	poke(kBlur4 + 4, &four, 4);
	poke(kBlur2 + 4, &two, 4);
}

static void dropped(void) {
	Result r[2];
	printf("Z13, no wait every 128 passes:\n");
	assert(!memcmp(image + kFinishJump, "\x74\x25", 2));
	for (int i = 0; i < 2; i++) {
		measure(^{ return cards(10, 75, 71, 43, 8, 0); }, i ? 1.5 : 1, ^(bool on) { poke(kFinishJump, on ? "\x90\x90" : "\x74\x25", 2); }, r);
		row("75 rounded cards", i ? 1.5 : 1, r);
	}
	printf("Z15, passes at 1x -> 1.5x without a patch (AppKit's layers have edgeAntialiasingMask 0):\n");
	for (int i = 0; i < 4; i++) {
		CALayer *(^tree)(void) = ^{ return cards(2, 6, 301, 121, i & 1 ? 0 : 10, i & 2 ? 15 : 0); };
		printf("  %s corners, edge mask %2d: %d -> %d\n", i & 1 ? "square" : "round ", i & 2 ? 15 : 0,
		       render(tree(), 1, 2, nil).passes, render(tree(), 1.5, 2, nil).passes);
	}
	printf("Z18, blur thresholds 2.0 / 4.0:\n");
	for (int i = 0; i < 12; i++) {
		NSString *quality = i / 6 ? @"high" : @"default";
		const double radius = (const double[]){2, 4, 5, 8, 12, 30}[i % 6];
		measure(^{ return blurred(radius, quality); }, 1.5, ^(bool on) { blurThresholds(on); }, r);
		row([NSString stringWithFormat:@"%@ quality, %g pt", quality, radius].UTF8String, 1.5, r);
	}
}

int main(int argc, char **argv) {
	@autoreleasepool {
		setbuf(stdout, NULL);
		for (uint32_t i = 0; i < _dyld_image_count(); i++)
			if (strstr(_dyld_get_image_name(i), "/QuartzCore.framework/")) image = (uint8_t *)_dyld_get_image_header(i);
		assert(image);
		device = MTLCreateSystemDefaultDevice();
		queue = [device newCommandQueue];
		apply("qc_scale", true);
		apply("qc_bg_cull", false);
		if (argc > 1 && !strcmp(argv[1], "dropped")) dropped();
		else testCull();
	}
	return 0;
}
