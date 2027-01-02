// Bridging header of test_swiftui.swift.
#import <QuartzCore/QuartzCore.h>
#include <assert.h>
#include <mach-o/dyld.h>
#include <mach/mach.h>
#include <string.h>
#include "swiftui_patches.h"

extern kern_return_t mach_vm_protect(vm_map_t, mach_vm_address_t, mach_vm_size_t, boolean_t, vm_prot_t);

static uint8_t *image_of(const char *lib) {
	for (uint32_t i = 0; i < _dyld_image_count(); i++)
		if (strcmp(strrchr(_dyld_get_image_name(i), '/') + 1, lib) == 0)
			return (uint8_t *)_dyld_get_image_header(i);
	return NULL;
}

// Turns the patches on or off in this process only, also when the kext already has them on.
static void set_patches(bool on) {
	for (size_t i = 0; i < sizeof(kPatches) / sizeof(kPatches[0]); i++) {
		uint8_t *at = image_of(kPatches[i].lib) + kPatches[i].at;
		const size_t size = kPatches[i].size;
		const mach_vm_address_t page = (mach_vm_address_t)at & ~0xfffull;
		const mach_vm_size_t length = (((mach_vm_address_t)at + size + 0xfff) & ~0xfffull) - page;
		assert(memcmp(at, kPatches[i].from, size) == 0 || memcmp(at, kPatches[i].to, size) == 0);
		assert(mach_vm_protect(mach_task_self(), page, length, 0, VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY) == 0);
		memcpy(at, on ? kPatches[i].to : kPatches[i].from, size);
		assert(mach_vm_protect(mach_task_self(), page, length, 0, VM_PROT_READ | VM_PROT_EXECUTE) == 0);
	}
}

// PlatformDrawableOptions as the factory at SwiftUICore+0xbe600 reads it; flag 1 = RBDrawingLayer.
typedef struct { uint8_t a; uint32_t b; uint8_t c; uint32_t flags; uint8_t d; } DrawableOptions;
_Static_assert(offsetof(DrawableOptions, flags) == 12 && offsetof(DrawableOptions, d) == 16, "options");
static CALayer *core_layer(bool accelerated) {
	const DrawableOptions options = {.flags = accelerated};
	void *(*make)(const DrawableOptions *) = (void *)(image_of("SwiftUICore") + 0xbe600);
	return (__bridge_transfer CALayer *)make(&options);
}

static bool selector_distance_ok(void) {
	const char *opaque = sel_getName(@selector(setOpaque:));
	return strcmp(opaque + 0x8e694, "setContentsAlignsToPixels:") == 0 &&
	       (const char *)(void *)NSSelectorFromString(@"setContentsAlignsToPixels:") == opaque + 0x8e694;
}
