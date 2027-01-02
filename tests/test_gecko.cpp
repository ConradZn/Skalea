// Runs the window-button size function of the installed Firefox 162.0.2 in this
// process, with its calls stubbed, before and after the Sequoia page patch.
// Also checks that exactly one page of XUL matches. Nothing outside changes.
//
//   clang++ -std=c++14 -O1 -Wall -Wextra -Isrc tests/test_gecko.cpp \
//     -framework CoreGraphics -o build/test_gecko && build/test_gecko

#undef NDEBUG
#include <CoreGraphics/CoreGraphics.h>
#include <assert.h>
#include <fcntl.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <initializer_list>

#include "sequoia_gecko.hpp"

// Offsets in the x86_64 slice, which starts at 0x4000 of the universal file.
enum : uint64_t {
	kSlice = 0x4000, kImage = 0xb300000, kCode = kGeckoPage - kSlice,
	kFunction = 0x144ad30, kGuardGot = 0xa83a820, kNullRectGot = 0xa83a550, kMsgSendGot = 0xa83b058,
	kGetWidget = 0x17096e0, kMsgSendStret = 0x8396aa8, kRectUnion = 0x8394f96
};

static CGRect gButtons[3];
static bool gHave[3];
static int gCalls;

static void *getWindow(void *, int) { return gButtons; }
static void *vtable[0x250 / 8 + 1];
static struct Widget { void **vt; uint8_t pad[0x49], kind; } widget;
static void *getWidget(void *) { return &widget; }
static void *standardWindowButton(void *self, void *, long which) {
	assert(self == gButtons && which >= 0 && which < 3);
	++gCalls;
	return gHave[which] ? &gButtons[which] : nullptr;
}
static CGRect frame(CGRect *self, void *) { return *self; }

static uint8_t *image;

static void writable(uint64_t at) {
	void *page = image + (at & ~0xfffULL);
	assert(mmap(page, 0x1000, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_FIXED | MAP_PRIVATE | MAP_ANON, -1, 0) == page);
}

static void stub(uint64_t at, const void *target) {
	uint8_t code[12] = {0x48, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xe0};
	memcpy(code + 2, &target, sizeof(target));
	memcpy(image + at, code, sizeof(code));
}

struct Pixels { int width, height; };

static Pixels run(int appUnitsPerDevPixel) {
	uint8_t device[0x20] = {}, context[0x40] = {}, style[0x28] = {}, display[2] = {}, element[0x28] = {};
	const void *p;
	memcpy(device + 0x14, &appUnitsPerDevPixel, 4);
	p = device; memcpy(context + 0x30, &p, 8);
	p = display; memcpy(style + 0x20, &p, 8);
	p = style; memcpy(element + 0x20, &p, 8);
	gCalls = 0;
	// Callee-saved registers and the stack pointer must come back unchanged.
	uint64_t regs[5] = {0x1111, 0x2222, 0x3333, 0x4444, 0}, result;
	__asm__ volatile(
		"leaq -128(%%rsp), %%rsp\n"
		"pushq %%rbx; pushq %%r12; pushq %%r13; pushq %%r14; pushq %%r15; pushq %%rbp\n"
		"movq %[regs], %%r13; movq 0(%%r13), %%rbx; movq 8(%%r13), %%r12; movq 16(%%r13), %%r14; movq 24(%%r13), %%r15\n"
		"pushq %%r13; pushq %%r13; movq %%rsp, %%rbp\n"
		"callq *%%rax\n"
		"cmpq %%rsp, %%rbp; sete 32(%%r13)\n"
		"movq %%rbx, 0(%%r13); movq %%r12, 8(%%r13); movq %%r14, 16(%%r13); movq %%r15, 24(%%r13)\n"
		"popq %%r13; popq %%r13; popq %%rbp; popq %%r15; popq %%r14; popq %%r13; popq %%r12; popq %%rbx\n"
		"leaq 128(%%rsp), %%rsp\n"
		: "=a"(result)
		: "a"(image + kFunction), "D"(nullptr), "S"(context), "d"(element), "c"(0x24), [regs] "r"(regs)
		: "r8", "r9", "r10", "r11", "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7", "memory", "cc");
	assert(regs[0] == 0x1111 && regs[1] == 0x2222 && regs[2] == 0x3333 && regs[3] == 0x4444 && regs[4] == 1);
	assert(gCalls == 3);
	return {static_cast<int>(result), static_cast<int>(result >> 32)};
}

int main(int argc, char **argv) {
	const char *path = argc > 1 ? argv[1] : "/Applications/Firefox.app/Contents/MacOS/XUL";
	const int fd = open(path, O_RDONLY);
	assert(fd >= 0);
	struct stat st;
	assert(fstat(fd, &st) == 0);
	auto *file = static_cast<const uint8_t *>(mmap(nullptr, st.st_size, PROT_READ, MAP_PRIVATE, fd, 0));
	assert(file != MAP_FAILED);

	// With the kext loaded the page may already read back patched.
	static uint8_t original[0x1000], patched[0x1000];
	memcpy(original, file + kGeckoPage, 0x1000);
	const bool live = geckoMatches(original, kGeckoPage, true);
	if (live) {
		memcpy(original + 0x060, kGeckoUnionOrig, sizeof(kGeckoUnionOrig));
		memcpy(original + 0x134, kGeckoNullOrig, sizeof(kGeckoNullOrig));
		memcpy(original + 0x1b1, kGeckoPad1Orig, sizeof(kGeckoPad1Orig));
		memcpy(original + 0x253, kGeckoPad2Orig, sizeof(kGeckoPad2Orig));
	}
	assert(geckoMatches(original, kGeckoPage, false) && !geckoMatches(original, kGeckoPage, true));
	assert(!geckoMatches(original, kGeckoPage + 0x1000, false));
	memcpy(patched, original, 0x1000);
	geckoApply(patched);
	assert(geckoMatches(patched, kGeckoPage, true) && !geckoMatches(patched, kGeckoPage, false));
	// The jump to 0x144adf8 crosses into the previous page: right after the packing.
	static const uint8_t tail[] = {0x48, 0x8b, 0x43, 0x30, 0x83, 0x78, 0x14, 0x1f, 0x0f, 0x9c, 0xc1, 0x41,
		0xd3, 0xe4, 0x41, 0xd3, 0xe6, 0x49, 0xc1, 0xe4, 0x20, 0x4d, 0x09, 0xe6, 0x48, 0xb9};
	assert(memcmp(file + kSlice + 0x144ade0, tail, sizeof(tail)) == 0);

	image = static_cast<uint8_t *>(mmap(nullptr, kImage, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0));
	assert(image != MAP_FAILED);
	for (uint64_t at : {uint64_t(kCode - 0x1000), uint64_t(kCode), uint64_t(kGetWidget), uint64_t(kMsgSendStret),
	                    uint64_t(kRectUnion), uint64_t(kGuardGot), uint64_t(kMsgSendGot),
	                    uint64_t(0xae607e0), uint64_t(0xae62b48)}  /* the last two hold selectors */)
		writable(at);
	memcpy(image + kCode - 0x1000, file + kGeckoPage - 0x1000, 0x1000);
	stub(kGetWidget, reinterpret_cast<void *>(getWidget));
	stub(kMsgSendStret, reinterpret_cast<void *>(frame));
	stub(kRectUnion, reinterpret_cast<void *>(CGRectUnion));
	static uint64_t guard = 0x5ca1ab1e;
	const void *guardPtr = &guard, *nullRect = &CGRectNull, *send = reinterpret_cast<void *>(standardWindowButton);
	memcpy(image + kGuardGot, &guardPtr, 8);
	memcpy(image + kNullRectGot, &nullRect, 8);
	memcpy(image + kMsgSendGot, &send, 8);
	widget.vt = vtable;
	assert(reinterpret_cast<uint8_t *>(&widget) + 0x51 == &widget.kind);
	vtable[0x248 / 8] = reinterpret_cast<void *>(getWindow);

	for (int i = 0; i < 3; ++i)
		gButtons[i] = CGRectMake(20 * i + 7, 6, 14, 16);
	static const int scales[] = {60, 53, 50, 48, 45, 42, 40, 38, 34, 32, 30, 20};
	for (int mask = 1; mask < 8; ++mask) {
		CGRect all = CGRectNull;
		for (int i = 0; i < 3; ++i) {
			gHave[i] = mask >> i & 1;
			if (gHave[i])
				all = CGRectUnion(all, gButtons[i]);
		}
		for (int units : scales) {
			memcpy(image + kCode, original, 0x1000);
			const Pixels before = run(units);
			memcpy(image + kCode, patched, 0x1000);
			const Pixels after = run(units);
			const int shift = units < 31;
			assert(before.width == static_cast<int>(all.size.width) << shift &&
			       before.height == static_cast<int>(all.size.height) << shift);
			assert(after.width == lrint(all.size.width * 60 / units) && after.height == lrint(all.size.height * 60 / units));
			if (units == 60 || units == 30)
				assert(after.width == before.width && after.height == before.height);
			if (mask == 7)
				printf("app units %2d (%.3fx): %3d x %2d -> %3d x %2d\n", units, 60.0 / units,
				       before.width, before.height, after.width, after.height);
		}
	}

	size_t matches = 0;
	for (off_t off = 0; off + 0x1000 <= st.st_size; off += 0x1000)
		matches += geckoMatches(file + off, off, false) || geckoMatches(file + off, off, true);
	assert(matches == 1);
	printf("OK%s\n", live ? " (page is live-patched)" : "");
	return 0;
}
