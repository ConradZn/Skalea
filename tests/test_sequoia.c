// Runs the Sequoia CoreDisplay patches inside this process's own copy of CoreDisplay.
// Needs macOS 15.8.2 (24H232), x86_64h. Nothing outside this process changes.
//
//   python3 -I tests/sequoia_bytes.py
//   clang -O1 -Wall -Ibuild tests/test_sequoia.c \
//     -F/System/Library/PrivateFrameworks -framework CoreGraphics -framework SkyLight -o build/test_sequoia && build/test_sequoia

#include <CoreGraphics/CoreGraphics.h>
#undef NDEBUG
#include <assert.h>
#include <dlfcn.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <mach-o/dyld.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "test_sequoia.h"

typedef struct __attribute__((packed)) {
	uint32_t modeID, width, height, refresh, maxDepth, flags;
	uint8_t pad1[0x10];
	uint8_t hidden, pad2[3];
	float scale;
	uint32_t pad3[2], depths[8], depthCount;
	uint8_t vrr, pad4[3];
	float vrrMin;
	uint8_t link, pad5[3];
} Mode;
_Static_assert(sizeof(Mode) == 0x68 && offsetof(Mode, scale) == 0x2c && offsetof(Mode, depthCount) == 0x58, "Mode");

enum { kAlloc = 0x9c142, kAllocEnd = 0x9c14a, kClone = 0x9cce2,
       kFinalizeEnd = 0x9ceb5,
       kOffset = 0xb93f0, kOffsetEnd = 0xb9409 };

static uint8_t *image;

static void poke(uint32_t at, const void *bytes, size_t size) {
	mach_vm_address_t page = (mach_vm_address_t)(image + at) & ~0xfffull;
	mach_vm_size_t length = (((mach_vm_address_t)(image + at) + size + 0xfff) & ~0xfffull) - page;
	assert(mach_vm_protect(mach_task_self(), page, length, 0, VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY) == 0);
	memcpy(image + at, bytes, size);
	assert(mach_vm_protect(mach_task_self(), page, length, 0, VM_PROT_READ | VM_PROT_EXECUTE) == 0);
}

// ---- running a fragment of build_mode_list_if_needed on a made-up frame ----

struct Regs { uint64_t rax, rbx, rcx, r12, r13, r14, r15, rbp, rdi; } regs;
void *fragment;
uint64_t savedStack;
void run_fragment(void);
void fragment_end(void);
__asm__(
	".globl _run_fragment\n_run_fragment:\n"
	"	pushq %rbp\n	pushq %rbx\n	pushq %r12\n	pushq %r13\n	pushq %r14\n	pushq %r15\n"
	"	subq $0x288, %rsp\n"                 // 16-byte aligned, room for outgoing arguments
	"	movq %rsp, _savedStack(%rip)\n"
	"	movq _regs+8(%rip), %rbx\n	movq _regs+24(%rip), %r12\n	movq _regs+32(%rip), %r13\n"
	"	movq _regs+40(%rip), %r14\n	movq _regs+48(%rip), %r15\n	movq _regs+56(%rip), %rbp\n"
	"	jmpq *_fragment(%rip)\n"
	".globl _fragment_end\n_fragment_end:\n"
	"	movq %rbx, _regs+8(%rip)\n	movq %r12, _regs+24(%rip)\n	movq %r13, _regs+32(%rip)\n"
	"	movq %r14, _regs+40(%rip)\n	movq %r15, _regs+48(%rip)\n	movq %rbp, _regs+56(%rip)\n	movq %rdi, _regs+64(%rip)\n"
	"	cmpq _savedStack(%rip), %rsp\n	je 1f\n	ud2\n1:\n"
	"	addq $0x288, %rsp\n"
	"	popq %r15\n	popq %r14\n	popq %r13\n	popq %r12\n	popq %rbx\n	popq %rbp\n	ret\n");

static void hook_end(uint32_t at) {
	uint8_t jump[14] = {0xff, 0x25};
	void *to = (void *)fragment_end;
	memcpy(jump + 6, &to, 8);
	poke(at, jump, sizeof(jump));
}

// The array size the patched code asks calloc for.
static uint32_t slots_for(uint32_t ioModeCount) {
	memset(&regs, 0, sizeof(regs));
	regs.r14 = ioModeCount;
	fragment = image + kAlloc;
	run_fragment();
	return (uint32_t)regs.rdi;
}

enum { kCanary = 16 };
typedef struct { Mode *modes; uint32_t count, slots; } List;

// clone: 0 no 2x clones, 1 append them, 2 prepend them (as on HiDPI displays).
static List build(const Mode *base, uint32_t count, int clone) {
	List list = {.slots = slots_for(count)};
	list.modes = malloc((list.slots + kCanary) * sizeof(Mode));
	memset(list.modes, 0, list.slots * sizeof(Mode));
	memset(list.modes + list.slots, 0xa5, kCanary * sizeof(Mode));
	memcpy(list.modes, base, count * sizeof(Mode));

	_Alignas(16) uint8_t frame[0x300] = {0};
	uint8_t *rbp = frame + 0x2c0;
	uint8_t priv[0x400] = {0};
	*(uint32_t *)(rbp - 0x20c) = *(uint32_t *)(rbp - 0x200) = count;
	*(uint8_t *)(rbp - 0x1e9) = 0;
	*(uint32_t *)(rbp - 0x1fc) = 1; // unrelated flag on Sequoia
	*(Mode **)(rbp - 0x208) = list.modes;
	*(void **)(rbp - 0x1f8) = priv;
	*(uint64_t *)(rbp - 0x218) = 0x1122334455667788;
	*(uint64_t *)(rbp - 0x220) = 0x39018f80;

	memset(&regs, 0, sizeof(regs));
	regs.rbx = clone == 2;
	regs.r14 = clone != 0;
	regs.r15 = 2;
	regs.r12 = 0x1122334455667788;
	regs.r13 = (uint64_t)priv;
	regs.rbp = (uint64_t)rbp;
	fragment = image + kClone;
	run_fragment();

	assert(regs.r13 == (uint64_t)priv && regs.rbp == (uint64_t)rbp);
	assert(regs.r14 == 0x39018f80 && regs.r12 == 0x1122334455667788);
	assert(*(Mode **)(priv + 0x188) == list.modes);
	list.count = *(uint32_t *)(priv + 0x184);
	assert(list.count == (uint32_t)regs.r15 && list.count <= list.slots);
	for (size_t i = 0; i < kCanary * sizeof(Mode); i++)
		assert(((uint8_t *)(list.modes + list.slots))[i] == 0xa5);
	return list;
}

static Mode mode(uint32_t id, uint32_t width, uint32_t height, uint32_t hz, uint32_t flags) {
	Mode m = {.modeID = id, .width = width, .height = height, .refresh = hz << 16, .maxDepth = 1, .flags = flags,
	          .scale = 1.0f, .depths = {0, 1}, .depthCount = 2, .link = 1};
	return m;
}

static const float kScales[9] = {1.125f, 1.2f, 1.25f, 1.333333f, 1.428571f, 1.5f, 1.6f, 1.75f, 1.875f};

// The entries from "first" on are 9 scales each of the given base modes, in order.
static void check_added(List list, uint32_t first, const Mode *const *bases, uint32_t baseCount) {
	assert(list.count == first + 9 * baseCount);
	for (uint32_t i = first; i < list.count; i++) {
		Mode want = *bases[(i - first) / 9], got = list.modes[i];
		assert(fabsf(got.scale - kScales[(i - first) % 9]) < 1e-5f);
		want.flags = (want.flags & ~0x82000004u) | 3;
		want.hidden = 0;
		want.scale = got.scale;
		assert(memcmp(&want, &got, sizeof(Mode)) == 0);
	}
}

static void test_modes(void) {
	// The 44 IO modes of the built-in display, a 1920x1080 panel (EDID), in IOKit order.
	static const struct { uint16_t w, h; uint32_t flags; } kPanel[] = {
		{1920,1080,0x02000003}, {0,0,0} /* 48 Hz 1920x1080 */, {3360,1890,3}, {2880,1620,7}, {2560,1440,3}, {2048,1152,3},
		{2560,1600,0x200203}, {1920,1200,0x200203}, {1280,720,0x200003}, {1680,944,3}, {1600,900,3}, {1440,810,3},
		{1280,720,3}, {1152,648,3}, {1024,576,3}, {640,480,0x203}, {800,600,0x203}, {1024,768,0x203}, {1280,960,0x203},
		{1344,1008,0x203}, {1344,756,3}, {1440,900,0x200203}, {1680,1050,0x200203}};
	Mode panel[44];
	uint32_t n = 0;
	for (uint32_t i = 0; i < 23; i++, n++)
		panel[n] = i == 1 ? mode(0x80001001, 1920, 1080, 48, 3)
		                  : mode(0x80001000 + i, kPanel[i].w, kPanel[i].h, 60, kPanel[i].flags);
	for (uint32_t i = 2; i < 23; i++, n++)
		panel[n] = mode(0x80001015 + i, kPanel[i].w, kPanel[i].h, 48, kPanel[i].flags & ~4u);
	assert(n == 44);
	const Mode *native[] = {&panel[0], &panel[1]};

	List list = build(panel, n, 2);
	assert(list.modes[0].scale == 2.0f && list.modes[22].scale == 1.0f); // 22 clones in front, as on this Mac
	assert(list.modes[4].width == 2560 && list.modes[4].height == 1440 && list.modes[4].scale == 2.0f);
	check_added(list, 66, native, 2);

	// Against the running system, when it is not patched yet: same entries at the same mode numbers.
	extern CGError CGSGetNumberOfDisplayModes(CGDirectDisplayID, int *);
	extern CGError CGSGetDisplayModeDescriptionOfLength(CGDirectDisplayID, int, void *, int);
	int live = 0, same = 0;
	CGSGetNumberOfDisplayModes(CGMainDisplayID(), &live);
	for (int i = 0; i < live && i < 132; i++) {
		uint32_t d[0xd4 / 4] = {0};
		CGSGetDisplayModeDescriptionOfLength(CGMainDisplayID(), i, d, sizeof(d));
		const Mode *m = &list.modes[i / 2];
		same += d[0xc4 / 4] == m->modeID && d[0xc8 / 4] == m->width && d[0xcc / 4] == m->height &&
		        d[0xc0 / 4] == m->flags && *(float *)&d[0xd0 / 4] == m->scale;
	}
	printf("[PASS] panel: 66 + 18 modes, %d of %d live mode numbers unchanged\n", same, live);

	list = build(panel, n, 1);
	assert(memcmp(list.modes, panel, sizeof(panel)) == 0);
	check_added(list, 66, native, 2);
	list = build(panel, n, 0);
	assert(memcmp(list.modes, panel, sizeof(panel)) == 0);
	check_added(list, 44, native, 2);
	printf("[PASS] 2x clones appended, and no 2x clones\n");

	Mode m[200];
	m[0] = mode(5, 3840, 2160, 50, 3);
	m[1] = mode(1, 3840, 2160, 60, 0x82000007);
	m[2] = mode(9, 3840, 2160, 60, 0x43); // interlaced
	m[3] = mode(14, 3840, 2160, 120, 3);
	m[4] = mode(20, 2560, 1440, 120, 3);
	m[1].hidden = 1;
	for (int clone = 0; clone < 3; clone++) {
		list = build(m, 5, clone);
		const Mode *want[] = {&m[0], &m[1], &m[3]};
		check_added(list, clone ? 10 : 5, want, 3);
	}
	printf("[PASS] 4K: three refresh rates, interlaced and 2560x1440 skipped\n");

	m[0] = mode(1, 1024, 768, 60, 0x02000003); // native, but narrower than 1280
	m[1] = mode(2, 1920, 1080, 60, 3);
	const Mode *fallback[] = {&m[1]};
	list = build(m, 2, 0);
	check_added(list, 2, fallback, 1);
	assert(build(m, 1, 0).count == 1);
	assert(build(m, 0, 0).count == 0);
	assert(build(m, 0, 2).count == 0);
	printf("[PASS] no native flag, no wide mode, empty list\n");

	for (uint32_t count = 1; count <= 200; count++) {
		const Mode *want[12];
		for (uint32_t i = 0; i < count; i++)
			m[i] = mode(i + 1, 3840, 2160, 24 + i, i == count / 2 ? 0x02000007 : 3);
		for (uint32_t i = 0; i < 12; i++) want[i] = &m[i];
		for (int clone = 0; clone < 3; clone++) {
			list = build(m, count, clone);
			uint32_t rates = count < 12 ? count : 12;
			if (clone == 2) // the code clears the default flag of the 1x original
				for (uint32_t i = 0; i < count; i++) m[i].flags &= ~4u;
			check_added(list, clone ? 2 * count : count, want, rates);
			free(list.modes);
		}
	}
	printf("[PASS] worst case for 1 to 200 IO modes stays inside the array\n");
}

// ---- CGRegionCreateByScalingRegion -----------------------------------------

typedef struct Region *RegionRef;
static RegionRef (*scaleRegion)(RegionRef, double);
static RegionRef (*regionWithRect)(CGRect);
static RegionRef (*regionUnion)(RegionRef, RegionRef);
static CGRect (*regionBounds)(RegionRef);
static bool (*regionIsEmpty)(RegionRef);
static bool (*regionEqual)(RegionRef, RegionRef);
static void (*regionRelease)(RegionRef);

static CGRect scaled(CGRect rect, double scale) {
	RegionRef a = regionWithRect(rect), b = scaleRegion(a, scale);
	CGRect r = regionIsEmpty(b) ? CGRectNull : regionBounds(b);
	regionRelease(a), regionRelease(b);
	return r;
}

static CGRect next_rect(uint32_t *seed) {
	uint32_t v[4];
	for (int i = 0; i < 4; i++) v[i] = (*seed = *seed * 1103515245 + 12345) >> 16;
	return CGRectMake((int)(v[0] % 4000) - 500, (int)(v[1] % 3000) - 500, 1 + v[2] % 2000, 1 + v[3] % 1500);
}

enum { kSamples = 2000 };
static CGRect before[3][kSamples];
static const double kPlain[3] = {2.0, 3.0, 0.5};

// The code for an empty shape with an offset, which the function itself never reaches.
static void offset(float scale, int x, int y, int wantX, int wantY) {
	int shape[5] = {INT32_MIN, 4, x, y, INT32_MAX};
	uint32_t bits;
	memcpy(&bits, &scale, 4);
	memset(&regs, 0, sizeof(regs));
	regs.r14 = (uint64_t)shape;
	regs.r13 = bits;
	fragment = image + kOffset;
	run_fragment();
	assert((int)regs.rbx == wantX && (int)regs.r13 == wantY && regs.r14 == (uint64_t)shape);
}

static void test_regions_before(void) {
	CGRect r = scaled(CGRectMake(0, 0, 1344, 756), (double)0x1.6db6dap0f);
	printf("original: 1344x756 at 1.429 gives %gx%g\n", r.size.width, r.size.height);
	assert(r.size.width < 1920);
	for (int k = 0; k < 3; k++) {
		uint32_t seed = 1;
		for (int i = 0; i < kSamples; i++) before[k][i] = scaled(next_rect(&seed), kPlain[k]);
	}
}

static void test_regions(void) {
	static const struct { uint32_t bits; int w, h; } kFull[] = {
		{0x3f900000, 1707, 960}, {0x3f999999, 1600, 900}, {0x3fa00000, 1536, 864}, {0x3faaaaaa, 1440, 810},
		{0x3fb6db6d, 1344, 756}, {0x3fc00000, 1280, 720}, {0x3fcccccc, 1200, 675}, {0x3fe00000, 1097, 617},
		{0x3ff00000, 1024, 576}};
	for (int k = 0; k < 9; k++) {
		float s;
		memcpy(&s, &kFull[k].bits, 4);
		CGRect r = scaled(CGRectMake(0, 0, kFull[k].w, kFull[k].h), s);
		assert(r.origin.x == 0 && r.origin.y == 0);
		assert(r.size.width == rintf(kFull[k].w * s) && r.size.height == rintf(kFull[k].h * s));
		assert(r.size.width >= 1920 && r.size.width <= 1921 && r.size.height >= 1080 && r.size.height <= 1081);
		uint32_t seed = 7;
		for (int i = 0; i < kSamples; i++) {
			CGRect in = next_rect(&seed), out = scaled(in, s);
			assert(CGRectGetMinX(out) == rintf((float)CGRectGetMinX(in) * s));
			assert(CGRectGetMaxX(out) == rintf((float)CGRectGetMaxX(in) * s));
			assert(CGRectGetMinY(out) == rintf((float)CGRectGetMinY(in) * s));
			assert(CGRectGetMaxY(out) == rintf((float)CGRectGetMaxY(in) * s));
			// pixels back to points must cover what was drawn
			CGRect back = scaled(out, 1.0f / s);
			assert(!CGRectIsNull(back));
			assert(CGRectGetMinX(back) * s <= CGRectGetMinX(out) + 0.02 && CGRectGetMaxX(back) * s >= CGRectGetMaxX(out) - 0.02);
			assert(CGRectGetMinY(back) * s <= CGRectGetMinY(out) + 0.02 && CGRectGetMaxY(back) * s >= CGRectGetMaxY(out) - 0.02);
		}
	}
	printf("[PASS] rectangles at all nine scales, and back to points\n");

	for (int k = 0; k < 3; k++) {
		uint32_t seed = 1;
		for (int i = 0; i < kSamples; i++)
			assert(CGRectEqualToRect(before[k][i], scaled(next_rect(&seed), kPlain[k])));
	}
	printf("[PASS] 2x, 3x and 0.5x give what the original gives\n");

	// Two touching and one separate rectangle, through the union path.
	RegionRef a = regionWithRect(CGRectMake(0, 0, 101, 33)), b = regionWithRect(CGRectMake(0, 33, 101, 20));
	RegionRef c = regionWithRect(CGRectMake(301, 7, 3, 5)), ab = regionUnion(a, b), abc = regionUnion(ab, c);
	RegionRef got = scaleRegion(abc, 1.5);
	RegionRef wantA = regionWithRect(CGRectMake(0, 0, 152, 80)), wantC = regionWithRect(CGRectMake(452, 10, 4, 8));
	assert(regionEqual(got, regionUnion(wantA, wantC)));
	printf("[PASS] several rectangles, no seam\n");

	hook_end(kOffsetEnd); // nothing calls the function after this
	offset(1.5f, 101, 301, 152, 452);
	offset(2.0f, -7, 301, -14, 602);
	offset(0.5f, 7, -3, 3, -2);
	printf("[PASS] empty shape with an offset\n");
}

int main(void) {
	setbuf(stdout, NULL);
	void *lib = dlopen("/System/Library/Frameworks/CoreDisplay.framework/CoreDisplay", RTLD_NOW);
	assert(lib);
	for (uint32_t i = 0; i < _dyld_image_count(); i++)
		if (strstr(_dyld_get_image_name(i), "/CoreDisplay.framework/"))
			image = (uint8_t *)_dyld_get_image_header(i);
	assert(image);
	// The scaling function is the one inside CoreDisplay; dlsym could find CoreGraphics's.
	scaleRegion = (void *)(image + 0xb9323);
	regionWithRect = dlsym(RTLD_DEFAULT, "CGRegionCreateWithRect");
	regionUnion = dlsym(RTLD_DEFAULT, "CGRegionCreateUnionWithRegion");
	regionBounds = dlsym(RTLD_DEFAULT, "CGRegionGetBoundingBox");
	regionIsEmpty = dlsym(RTLD_DEFAULT, "CGRegionIsEmpty");
	regionEqual = dlsym(RTLD_DEFAULT, "CGRegionEqualToRegion");
	regionRelease = dlsym(RTLD_DEFAULT, "CGRegionRelease");
	assert(regionWithRect && regionUnion && regionBounds && regionIsEmpty && regionEqual && regionRelease);

	const size_t count = sizeof(kPatches) / sizeof(kPatches[0]);
	// With Skalea loaded this process already has the patches; start from the originals.
	for (size_t i = 0; i < count; i++)
		if (memcmp(image + kPatches[i].at, kPatches[i].to, kPatches[i].size) == 0)
			poke(kPatches[i].at, kPatches[i].from, kPatches[i].size);
	for (size_t i = 0; i < count; i++)
		if (memcmp(image + kPatches[i].at, kPatches[i].from, kPatches[i].size) != 0) {
			printf("%s: this CoreDisplay is not the original 24H232 one\n", kPatches[i].name);
			return 1;
		}
	test_regions_before();
	for (size_t i = 0; i < count; i++) poke(kPatches[i].at, kPatches[i].to, kPatches[i].size);
	hook_end(kAllocEnd);
	hook_end(kFinalizeEnd);

	test_regions();
	test_modes();
	return 0;
}
