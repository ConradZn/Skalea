// SkyLight's shadow blur option lookup (sl_shadow), run in this process only.
//   clang -arch x86_64 -Isrc tests/test_shadow.c -o build/test_shadow && build/test_shadow
// The original asserts on a radius that 1x and 2x never produce.
#include <assert.h>
#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <mach/mach.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

extern kern_return_t mach_vm_protect(vm_map_t, mach_vm_address_t, mach_vm_size_t, boolean_t, vm_prot_t);

static uint8_t *image;
typedef uint64_t (*Options)(int, unsigned, int, void *);

static const uint8_t kLoop[] = {0x0f, 0x57, 0xc0, 0xf3, 0x0f, 0x2a, 0xc0, 0xf3, 0x0f, 0x59, 0x05, 0xb7, 0x0e,
                                0x2b, 0x00, 0x66, 0x0f, 0x3a, 0x0a, 0xc0, 0x0a, 0xf3, 0x4c, 0x0f, 0x2c, 0xe8};
static const uint8_t kLimit[] = {0x3d, 0x81, 0x00, 0x00, 0x00};

static void poke(uint32_t at, const void *bytes, size_t size) {
	mach_vm_address_t page = (mach_vm_address_t)(image + at) & ~0xfffull;
	mach_vm_size_t length = (((mach_vm_address_t)(image + at) + size + 0xfff) & ~0xfffull) - page;
	assert(mach_vm_protect(mach_task_self(), page, length, 0, VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY) == 0);
	memcpy(image + at, bytes, size);
	assert(mach_vm_protect(mach_task_self(), page, length, 0, VM_PROT_READ | VM_PROT_EXECUTE) == 0);
}

// The replacement bytes, as gen_sequoia.py assembles them.
static void patch(void) {
	uint8_t loop[sizeof(kLoop)] = {0x41, 0x89, 0xc5};
	memset(loop + 3, 0x90, sizeof(loop) - 3);
	const uint8_t limit[] = {0x3d, 0xcf, 0x02, 0x00, 0x00};
	poke(0x1829ee, loop, sizeof(loop));
	poke(0x182a7c, limit, sizeof(limit));
}

static uint64_t options(unsigned radius) {
	static uint8_t description[0x80];
	return ((Options)(image + 0x1828e3))(0, radius, 1, description);
}

// Radii of the original map.
static int known(unsigned r) {
	for (unsigned i = 1; i <= 128; i++) {
		const unsigned v = (unsigned)ceilf((float)i * 2.8f);
		if (r == v || r == 2 * v) return 1;
	}
	return 0;
}

int main(void) {
	assert(dlopen("/System/Library/PrivateFrameworks/SkyLight.framework/SkyLight", RTLD_NOW));
	for (uint32_t i = 0; i < _dyld_image_count(); i++)
		if (strstr(_dyld_get_image_name(i), "/SkyLight.framework/"))
			image = (uint8_t *)_dyld_get_image_header(i);
	assert(image);
	// With the patch loaded this process already has it; start from the original.
	if (image[0x1829ee] == 0x41) poke(0x1829ee, kLoop, sizeof(kLoop));
	if (image[0x182a7d] == 0xcf) poke(0x182a7c, kLimit, sizeof(kLimit));
	assert(memcmp(image + 0x1829ee, kLoop, sizeof(kLoop)) == 0);
	assert(memcmp(image + 0x182a7c, kLimit, sizeof(kLimit)) == 0);

	// Original values, from a child so that its map does not stay.
	static uint64_t before[1437];
	int fd[2];
	assert(pipe(fd) == 0);
	pid_t child = fork();
	if (child == 0) {
		for (unsigned r = 1; r < 1437; r++)
			if (known(r)) before[r] = options(r);
		assert(write(fd[1], before, sizeof(before)) == (ssize_t)sizeof(before));
		_exit(0);
	}
	close(fd[1]);
	for (size_t got = 0; got < sizeof(before);) {
		ssize_t n = read(fd[0], (uint8_t *)before + got, sizeof(before) - got);
		assert(n > 0);
		got += (size_t)n;
	}
	int status = 0;
	waitpid(child, &status, 0);

	// 85 = 57 points at 1.5x.
	child = fork();
	if (child == 0) {
		assert(freopen("/dev/null", "w", stderr));
		options(85);
		_exit(0);
	}
	waitpid(child, &status, 0);
	assert(!known(85) && WIFSIGNALED(status));
	printf("[PASS] original: radius 85 aborts\n");

	patch();
	int same = 0, added = 0;
	for (unsigned r = 1; r < 1437; r++) {
		if (r > 718 && (r & 1)) continue; // only doubles above 718
		const uint64_t v = options(r);
		if (known(r)) {
			assert(v == before[r]);
			same++;
		} else {
			added++;
		}
	}
	options(0);
	// A radius that is new gets the bits of the next known radius with the same
	// nearest supported radius.
	assert(options(85) == options(87));
	printf("[PASS] patched: %d known radii unchanged, %d more answered, none aborts\n", same, added);
	return 0;
}
