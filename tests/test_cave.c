#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <math.h>
#include <assert.h>

extern const uint8_t skalea_cave_start[];
extern const uint8_t skalea_cave_end[];

typedef struct __attribute__((packed)) {
    uint32_t pad0;          // 0x00
    uint32_t pixelWidth;    // 0x04
    uint32_t pixelHeight;   // 0x08
    uint32_t refresh;       // 0x0c
    uint32_t pad1;          // 0x10
    uint32_t flags;         // 0x14
    uint8_t  pad2[0x10];    // 0x18..0x27
    uint8_t  hidden;        // 0x28
    uint8_t  pad3[3];       // 0x29..0x2b
    float    scale;         // 0x2c
    uint8_t  rest[0x38];    // 0x30..0x67
} ModeEntry;

_Static_assert(sizeof(ModeEntry) == 0x68, "ModeEntry must be 0x68 bytes");

typedef struct {
    uint8_t pad[0x184];
    uint32_t mode_count;    // 0x184
    void *modes;            // 0x188
} MockMPPriv;

__attribute__((noinline))
static void invoke_with_fake_frame(MockMPPriv *mp, ModeEntry *modes, int orig_count, int cur_count) {
    // Allocate frame matching CoreDisplay's -0x1fc(%rbp) = orig_count
    volatile uint8_t frame_space[0x220];
    (void)frame_space;
    register MockMPPriv *r_rax __asm__("rax") = mp;
    register ModeEntry *r_rcx __asm__("rcx") = modes;
    register int r_r15d __asm__("r15") = cur_count;
    // Call via inline asm setting up a dedicated rbp with -0x1fc(rbp) = orig_count
    uint8_t fake_stack[0x240];
    memset(fake_stack, 0, sizeof(fake_stack));
    uint8_t *fake_rbp = fake_stack + 0x220;
    *(int32_t *)(fake_rbp - 0x1fc) = orig_count;
    __asm__ volatile(
        "pushq %%rbp\n\t"
        "movq %[frbp], %%rbp\n\t"
        "callq _skalea_cave_start\n\t"
        "popq %%rbp\n\t"
        : "+a"(r_rax), "+c"(r_rcx), "+r"(r_r15d)
        : [frbp] "r"(fake_rbp)
        : "memory", "cc"
    );
}

int main() {
    size_t len = (size_t)(skalea_cave_end - skalea_cave_start);
    printf("Cave stub size: %zu bytes (max available in CoreDisplay tail: 448 bytes)\n", len);
    assert(len <= 448);

    ModeEntry modes[40];
    memset(modes, 0, sizeof(modes));
    // Mode 0: Native 1920x1080 @ 1.0x
    modes[0].pixelWidth = 1920;
    modes[0].pixelHeight = 1080;
    modes[0].flags = 0x02000007;
    modes[0].scale = 1.0f;
    modes[0].rest[0x28] = 2; // depthCount at +0x58
    // Mode 1: 1280x720 @ 1.0x
    modes[1].pixelWidth = 1280;
    modes[1].pixelHeight = 720;
    modes[1].flags = 0x00000001;
    modes[1].scale = 1.0f;
    // Mode 2: Apple 2.0x clone of mode 0 (960x540 @ 2.0x)
    modes[2] = modes[0];
    modes[2].flags = 0x02000003;
    modes[2].scale = 2.0f;

    MockMPPriv mp;
    memset(&mp, 0, sizeof(mp));

    invoke_with_fake_frame(&mp, modes, 2, 3);

    printf("mp.modes=%p (expected %p), mp.mode_count=%u (expected 11)\n", mp.modes, (void*)modes, mp.mode_count);
    assert(mp.modes == modes);
    assert(mp.mode_count == 11);

    for (uint32_t i = 0; i < mp.mode_count; i++) {
        int lw = (int)roundf(modes[i].pixelWidth / modes[i].scale);
        int lh = (int)roundf(modes[i].pixelHeight / modes[i].scale);
        printf("  mode[%2u]: logical %4dx%-4d  pixel %4dx%-4d  scale=%.4f  flags=0x%08x  depths=%u\n",
               i, lw, lh, modes[i].pixelWidth, modes[i].pixelHeight, modes[i].scale, modes[i].flags, modes[i].rest[0x28]);
    }

    printf("\nC byte array for Skalea.kext (%zu bytes):\n", len);
    for (size_t i = 0; i < len; i++) {
        if (i % 12 == 0) printf("    ");
        printf("0x%02x,", skalea_cave_start[i]);
        if (i % 12 == 11 || i + 1 == len) printf("\n");
        else printf(" ");
    }
    return 0;
}
