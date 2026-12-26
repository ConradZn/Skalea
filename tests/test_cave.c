#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <math.h>
#include <assert.h>

extern const uint8_t skalea_cave_start[];
extern const uint8_t skalea_cave_code_end[];
extern const uint8_t skalea_cave_scales[];
extern const uint8_t skalea_cave_end[];

typedef struct __attribute__((packed)) {
    uint32_t modeID;        // 0x00
    uint32_t pixelWidth;    // 0x04
    uint32_t pixelHeight;   // 0x08
    uint32_t refresh;       // 0x0c (16.16 fixed-point Hz)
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
    register MockMPPriv *r_rax __asm__("rax") = mp;
    register ModeEntry *r_rcx __asm__("rcx") = modes;
    register int r_r15d __asm__("r15") = cur_count;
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

static void print_bytes(const char *name, const uint8_t *buf, size_t len) {
    printf("\nstatic constexpr uint8_t %s[%zu] = {\n", name, len);
    for (size_t i = 0; i < len; i++) {
        if (i % 12 == 0) printf("\t");
        printf("0x%02x", buf[i]);
        if (i + 1 < len) printf(",");
        if (i % 12 == 11 || i + 1 == len) printf("\n");
        else printf(" ");
    }
    printf("};\n");
}

int main() {
    size_t code_len = (size_t)(skalea_cave_code_end - skalea_cave_start);
    size_t scales_off = (size_t)(skalea_cave_scales - skalea_cave_start);
    size_t scales_len = (size_t)(skalea_cave_end - skalea_cave_scales);
    printf("Cave code size: %zu bytes (max 224 before 0xf20), scales_off=0x%zx (expected 0x180), scales_len=%zu\n",
           code_len, scales_off, scales_len);
    assert(code_len <= 224);
    assert(scales_off == 0x180);
    assert(scales_len == 36);

    // Test 1: Standard 1080p 60Hz single-rate laptop panel
    {
        ModeEntry modes[160];
        memset(modes, 0, sizeof(modes));
        modes[0].modeID = 1; modes[0].pixelWidth = 1920; modes[0].pixelHeight = 1080;
        modes[0].refresh = 60u << 16; modes[0].flags = 0x02000007; modes[0].scale = 1.0f; modes[0].rest[0x28] = 2;
        modes[1].modeID = 2; modes[1].pixelWidth = 1280; modes[1].pixelHeight = 720;
        modes[1].refresh = 60u << 16; modes[1].flags = 0x00000001; modes[1].scale = 1.0f;
        modes[2] = modes[0]; modes[2].flags = 0x02000003; modes[2].scale = 2.0f;

        MockMPPriv mp; memset(&mp, 0, sizeof(mp));
        invoke_with_fake_frame(&mp, modes, 2, 3);
        assert(mp.modes == modes);
        assert(mp.mode_count == 12); // 3 + 1*9
        printf("[Test 1 PASS] 1080p 60Hz -> %u modes\n", mp.mode_count);
    }

    // Test 2: 4K 120Hz monitor (50, 60 [native], 100, 120 Hz + interlaced 60i + 2560x1440)
    {
        ModeEntry modes[160];
        memset(modes, 0, sizeof(modes));
        // Base 0: 4K 50Hz (no native bit!)
        modes[0].modeID = 5;  modes[0].pixelWidth = 3840; modes[0].pixelHeight = 2160; modes[0].refresh = 50u << 16;  modes[0].flags = 0x00000003; modes[0].scale = 1.0f;
        // Base 1: 4K 60Hz (native bit set!)
        modes[1].modeID = 1;  modes[1].pixelWidth = 3840; modes[1].pixelHeight = 2160; modes[1].refresh = 60u << 16;  modes[1].flags = 0x02000007; modes[1].scale = 1.0f;
        // Base 2: 4K 60Hz interlaced (must be skipped!)
        modes[2].modeID = 9;  modes[2].pixelWidth = 3840; modes[2].pixelHeight = 2160; modes[2].refresh = 60u << 16;  modes[2].flags = 0x00000043; modes[2].scale = 1.0f;
        // Base 3: 4K 100Hz (no native bit!)
        modes[3].modeID = 13; modes[3].pixelWidth = 3840; modes[3].pixelHeight = 2160; modes[3].refresh = 100u << 16; modes[3].flags = 0x00000003; modes[3].scale = 1.0f;
        // Base 4: 4K 120Hz (no native bit!)
        modes[4].modeID = 14; modes[4].pixelWidth = 3840; modes[4].pixelHeight = 2160; modes[4].refresh = 120u << 16; modes[4].flags = 0x00000003; modes[4].scale = 1.0f;
        // Base 5: 1440p 120Hz (different pixel dims -> must NOT be cloned!)
        modes[5].modeID = 20; modes[5].pixelWidth = 2560; modes[5].pixelHeight = 1440; modes[5].refresh = 120u << 16; modes[5].flags = 0x00000003; modes[5].scale = 1.0f;
        // Apple 2x clone of 4K 120Hz
        modes[6] = modes[4]; modes[6].scale = 2.0f;

        MockMPPriv mp; memset(&mp, 0, sizeof(mp));
        invoke_with_fake_frame(&mp, modes, 6, 7);
        assert(mp.modes == modes);
        assert(mp.mode_count == 7 + 4 * 9); // 43 modes: 4 distinct 4K refresh rates * 9 scales

        int found120_175 = 0, found100_175 = 0, found60_175 = 0, found50_175 = 0;
        for (uint32_t i = 7; i < mp.mode_count; i++) {
            assert(modes[i].pixelWidth == 3840 && modes[i].pixelHeight == 2160);
            assert((modes[i].flags & 0x00000040) == 0); // never interlaced
            assert((modes[i].flags & 0x02000004) == 0); // native/default cleared
            assert((modes[i].flags & 0x00000003) == 3); // valid|safe set
            if (fabsf(modes[i].scale - 1.75f) < 0.001f) {
                uint32_t hz = modes[i].refresh >> 16;
                if (hz == 120 && modes[i].modeID == 14) found120_175++;
                if (hz == 100 && modes[i].modeID == 13) found100_175++;
                if (hz == 60  && modes[i].modeID == 1)  found60_175++;
                if (hz == 50  && modes[i].modeID == 5)  found50_175++;
            }
        }
        assert(found120_175 == 1 && found100_175 == 1 && found60_175 == 1 && found50_175 == 1);
        printf("[Test 2 PASS] 4K 50/60/100/120Hz -> %u modes (all 4 Hz cloned at 1.75x, interlaced & 1440p skipped)\n", mp.mode_count);
    }

    // Test 3: Cap test (15 native refresh rates -> capped strictly at 12 * 9 = 108 injected modes)
    {
        ModeEntry modes[200];
        memset(modes, 0, sizeof(modes));
        for (int i = 0; i < 15; i++) {
            modes[i].modeID = (uint32_t)(i + 1);
            modes[i].pixelWidth = 3840; modes[i].pixelHeight = 2160;
            modes[i].refresh = (uint32_t)(30 + i * 10) << 16;
            modes[i].flags = (i == 3) ? 0x02000007 : 0x00000003;
            modes[i].scale = 1.0f;
        }
        MockMPPriv mp; memset(&mp, 0, sizeof(mp));
        invoke_with_fake_frame(&mp, modes, 15, 15);
        assert(mp.mode_count == 15 + 12 * 9);
        printf("[Test 3 PASS] 15-rate overflow cap -> %u modes (capped cleanly at 12*9 = 108)\n", mp.mode_count);
    }

    print_bytes("kCaveCode", skalea_cave_start, code_len);
    print_bytes("kCaveScales", skalea_cave_scales, scales_len);
    return 0;
}
