// Checks the Sequoia Finder and Screen Sharing patches on private copies of the
// installed files: each site exists once, the patch changes only its own bytes, and
// the verify hook hands APFS the exact original data. Nothing outside changes.
//
//   clang++ -std=c++14 -O1 -Wall -Wextra -Isrc tests/test_standalone.cpp \
//     -framework CoreGraphics -o build/test_standalone && build/test_standalone
//   build/test_standalone 24H350 build/24H350/root   # the files of another build

#undef NDEBUG
#include <CoreGraphics/CoreGraphics.h>
#include <assert.h>
#include <stdio.h>
#include <sys/mman.h>
#include <fstream>
#include <iterator>
#include <vector>

#include <string>

#include "sequoia_patch.hpp"

using Bytes = std::vector<uint8_t>;
static constexpr size_t kScratch = 0x10000;

static Bytes load(const char *path) {
	std::ifstream in(path, std::ios::binary);
	return Bytes(std::istreambuf_iterator<char>(in), {});
}

// Runs the patched scale test of one Screen Sharing site. Returns 1 when it chooses
// native bounds, 0 when it keeps the logical ones. `inMirror` is what the stub says.
struct Exits { uint32_t native, other, call; };
static int gMirror;
static int mirrorStub(uint32_t) { return gMirror; }
static double gScaleStub;
static float scaleStub(uint32_t) { return static_cast<float>(gScaleStub); }

static void jumpTo(uint8_t *at, const void *target) {
	uint8_t code[12] = {0x48, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xe0};
	memcpy(code + 2, &target, sizeof(target));
	memcpy(at, code, sizeof(code));
}

static uint8_t *gImage;
static uint64_t gRecord[8];

static int runSite(uint32_t entry, Exits x, float scale, bool mirror, bool third) {
	gMirror = mirror;
	gScaleStub = scale;
	static const uint8_t native[] = {0xb8, 1, 0, 0, 0, 0xc3}, other[] = {0x31, 0xc0, 0xc3};
	memcpy(gImage + x.native, native, sizeof(native));
	memcpy(gImage + x.other, other, sizeof(other));
	jumpTo(gImage + x.call, third ? reinterpret_cast<void *>(scaleStub) : reinterpret_cast<void *>(mirrorStub));
	const void *code = gImage + entry;
	int result;
	void *record = third ? gRecord : nullptr; // the first two sites index with rbx
	uint64_t mirrored = mirror;
	// rbp points into a private frame that the sites index with small registers;
	// r12/r15 hold the "in mirror set" flag of the third sites, rbx their record.
	static uint8_t frameBytes[0x400];
	void *frame = frameBytes + 0x200;
	__asm__ volatile(
		"leaq -128(%%rsp), %%rsp\n"
		"pushq %%rbx; pushq %%rbp; pushq %%r12; pushq %%r13; pushq %%r14; pushq %%r15\n"
		"movq %[rec], %%rbx; movq %[mir], %%r12; movq %[mir], %%r15; xorl %%r13d, %%r13d; xorl %%r14d, %%r14d\n"
		"movq %[frm], %%rbp\n"
		"callq *%%rax\n"
		"popq %%r15; popq %%r14; popq %%r13; popq %%r12; popq %%rbp; popq %%rbx\n"
		"leaq 128(%%rsp), %%rsp\n"
		: "=a"(result), [rec] "+D"(record), [mir] "+S"(mirrored), [frm] "+d"(frame), "+Yz"(scale)
		: "a"(code)
		: "rcx", "r8", "r9", "r10", "r11", "xmm1", "xmm2", "cc", "memory");
	return result;
}

// The first call in the patched bytes of a site, as an offset in the slice.
static uint32_t firstCall(const StandaloneSite &s, uint32_t entry) {
	for (uint32_t i = 0; i + 5 <= s.patchSize; ++i)
		if (s.patch[i] == 0xe8) {
			int32_t rel;
			memcpy(&rel, s.patch + i + 1, sizeof(rel));
			return entry + i + 5 + rel;
		}
	assert(false);
	return 0;
}

int main(int argc, char **argv) {
	const SequoiaTable *table = argc > 1 ? sequoiaTable(argv[1]) : &kSequoiaTables[0];
	assert(table);
	const StandaloneSite *sites = table->sites;
	const std::string root = argc > 2 ? argv[2] : "";
	Bytes files[kStandaloneFileCount];
	for (int f = 0; f < kStandaloneFileCount; ++f) {
		files[f] = load((root + kStandalonePaths[f]).c_str());
		assert(files[f].size() > 0x8000);
		// A running kext's patches can show in the file that is read back.
		for (size_t i = 0; i < kStandaloneSiteCount; ++i)
			if (sites[i].file == f && sites[i].page + 0x1000 <= files[f].size() &&
			    standaloneMatches(sites[i], &files[f][sites[i].page], true))
				standaloneRestore(sites[i], &files[f][sites[i].page]);
	}
	static uint8_t scratch[kScratch];

	for (const StandaloneSite *p = sites; p != sites + kStandaloneSiteCount; ++p) {
		const StandaloneSite &s = *p;
		const Bytes &file = files[s.file];
		assert((s.page & 0xfff) == 0 && s.patchAt >= s.start);
		assert(s.patchAt + s.patchSize <= s.start + s.size && s.start + s.size <= 0x1000);
		assert(s.page + 0x1000 <= file.size());
		// Exactly one page of the three files matches, in the original state only.
		int hits = 0;
		for (const auto &other : files)
			for (size_t at = 0; at + 0x1000 <= other.size(); at += 0x1000)
				hits += standaloneMatches(s, &other[at], false) + standaloneMatches(s, &other[at], true);
		assert(hits == 1);

		const Bytes original(&file[s.page], &file[s.page] + 0x1000);
		assert(standaloneFind(sites, original.data(), s.page, false) == &s);
		assert(!standaloneFind(sites, original.data(), s.page, true));
		assert(!standaloneFind(sites, original.data(), s.page + 0x1000, false));
		Bytes page = original;
		standaloneApply(s, page.data());
		assert(standaloneFind(sites, page.data(), s.page, true) == &s && !standaloneFind(sites, page.data(), s.page, false));
		for (size_t i = 0; i < 0x1000; ++i)
			assert(page[i] == original[i] || (i >= s.patchAt && i < size_t(s.patchAt + s.patchSize)));
		// Any changed byte of the site rejects the page in both states.
		for (size_t i = s.start; i < size_t(s.start + s.size); ++i) {
			Bytes bad = original, badPatched = page;
			bad[i] ^= 0x40;
			badPatched[i] ^= 0x40;
			assert(!standaloneFind(sites, bad.data(), s.page, false) && !standaloneFind(sites, badPatched.data(), s.page, true));
		}
		standaloneRestore(s, page.data());
		assert(page == original);
	}

	// The verify hook: patch everything, then ask for many ranges around each site.
	for (int f = 0; f < kStandaloneFileCount; ++f) {
		const Bytes &file = files[f];
		Bytes live = file;
		for (const StandaloneSite *p = sites; p != sites + kStandaloneSiteCount; ++p)
			if (p->file == f)
				standaloneApply(*p, &live[p->page]);
		const Bytes before = live;
		const size_t whole = live.size() & ~size_t(0xfff);
		for (const StandaloneSite *p = sites; p != sites + kStandaloneSiteCount; ++p) {
		const StandaloneSite &s = *p;
			if (s.file != f)
				continue;
			for (size_t size : {0x1000, 0x4000, 0x8000, 0x10000, 0x14000, 0x40000, 0x110000}) {
				for (size_t back = 0; back < size; back += 0x4000) {
					const size_t start = (s.page & ~size_t(size < 0x4000 ? 0xfff : 0x3fff)) - back;
					if (start > s.page || start + size > whole)
						continue;
					assert(standaloneHasPatch(sites, &live[start], start, size));
					size_t next = start;
					const int err = standaloneVerify(sites, &live[start], start, size, scratch, kScratch,
						[&](uint64_t offset, const uint8_t *data, size_t n) {
							assert(offset == next && n && n <= (size > kScratch ? kScratch : size));
							assert(size < 0x4000 || (offset & 0x3fff) == 0);
							assert(memcmp(data, &file[offset], n) == 0);
							next += n;
							return 0;
						});
					assert(err == 0 && next == start + size);
				}
			}
			int calls = 0;
			assert(standaloneVerify(sites, &live[s.page], s.page, 0x1000, scratch, kScratch,
				[&](uint64_t, const uint8_t *, size_t) { ++calls; return 94; }) == 94 && calls == 1);
			// Damage elsewhere in the page still reaches APFS.
			Bytes bad(&live[s.page], &live[s.page] + 0x1000);
			bad[s.start ? 0 : 0xfff] ^= 1;
			assert(standaloneVerify(sites, bad.data(), s.page, 0x1000, scratch, kScratch,
				[&](uint64_t offset, const uint8_t *data, size_t n) { return memcmp(data, &file[offset], n) ? 94 : 0; }) == 94);
		}
		assert(live == before);
		assert(!standaloneHasPatch(sites, file.data(), 0, whole));
	}

	// Run the patched Screen Sharing decisions with their calls and exits stubbed.
	struct Case { int site; uint32_t entry; Exits exits; bool third; } cases[] = {
		{2, 0x1f422, {0x1f4c8, 0x1f52d, 0x8a394}, false},
		{3, 0x206da, {0x20774, 0x20786, 0x8a394}, false},
		{4, 0x4ff98, {0x5003c, 0x5004f, 0x75b8c}, true},
		{5, 0x24e11, {0x24ec2, 0x25276, 0x4e7fc}, false},
		{6, 0x250c5, {0x2516f, 0x25185, 0x4e7fc}, false},
		{7, 0x261ce, {0x2626c, 0x2627f, 0x4317f}, true},
	};
	gImage = static_cast<uint8_t *>(mmap(nullptr, 0x100000, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANON, -1, 0));
	assert(gImage != MAP_FAILED);
	for (const auto &c : cases) {
		const auto &s = sites[c.site];
		const uint32_t slicePage = s.page - 0x4000;
		// The other offsets move with the patch: the code around it is the same in every build.
		const uint32_t entry = slicePage + s.patchAt, delta = entry - c.entry;
		assert(argc > 1 || delta == 0);
		const Exits exits = {c.exits.native + delta, c.exits.other + delta, firstCall(s, entry)};
		assert(argc > 1 || exits.call == c.exits.call);
		memset(gImage, 0xcc, 0x100000);
		memcpy(gImage + slicePage, &files[s.file][s.page], 0x1000);
		standaloneApply(s, gImage + slicePage);
		for (float scale : {0.f, 0.5f, 1.f, 1.125f, 1.2f, 1.25f, 1.3333334f, 1.4285715f, 1.5f, 1.6f, 1.75f, 1.875f, 2.f, 3.f}) {
			for (bool mirror : {false, true}) {
				const bool fractional = scale > 1.f && scale < 2.f;
				const uint64_t untouched = 0x1122334455667788;
				gRecord[0] = untouched;
				const int got = runSite(entry, exits, scale, mirror, c.third);
				assert(got == (fractional || (scale == 1.f && mirror)));
				if (c.third) {
					// The record holds the scale as a big-endian double.
					const uint64_t swapped = __builtin_bswap64(gRecord[0]);
					double value;
					memcpy(&value, &swapped, 8);
					assert(fractional ? value == 1.0 : gRecord[0] == untouched);
				}
			}
		}
	}
	puts("standalone: ok");
	return 0;
}
