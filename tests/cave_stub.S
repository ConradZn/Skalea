.text
.globl _skalea_cave_start
.globl _skalea_cave_code_end
.globl _skalea_cave_scales
.globl _skalea_cave_end

/* CoreDisplay Page C layout (0x128000):
 *   0xe40 .. 0xf1f (224 B): _skalea_cave_start .. _skalea_cave_code_end
 *   0xf20 .. 0xfba (155 B): kCaveExtCode (Page V CGRegionCreateByScalingRegion helpers)
 *   0xfc0 .. 0xfe3 ( 36 B): _skalea_cave_scales (9 x float32 fractional scales)
 */
_skalea_cave_start:
    pushq   %rbx
    pushq   %rdx
    pushq   %rsi
    pushq   %rdi
    pushq   %r8
    pushq   %r9
    pushq   %r10
    pushq   %r11
    pushq   %r12

    /* r8d = orig_count = *(int32_t*)(rbp - 0x1fc) */
    movl    -0x1fc(%rbp), %r8d
    testl   %r8d, %r8d
    jle     L_done

    /* Pass 1: find native panel dimensions (pixelWidth, pixelHeight).
     * Prefer first base mode with pixelWidth >= 1280 and native flag (0x02000000).
     * Fallback: first base mode with pixelWidth >= 1280. */
    movq    %rcx, %rbx
    xorq    %r9, %r9
    xorq    %r10, %r10
    movl    %r8d, %edx
L_scan:
    cmpl    $1280, 0x04(%rbx)
    jb      L_scan_next
    testq   %r10, %r10
    cmoveq  %rbx, %r10
    testb   $0x02, 0x17(%rbx)
    je      L_scan_next
    movq    %rbx, %r9
    jmp     L_found
L_scan_next:
    addq    $0x68, %rbx
    decl    %edx
    jne     L_scan
    movq    %r10, %r9
L_found:
    testq   %r9, %r9
    je      L_done

    /* r11 = packed (pixelWidth | (pixelHeight << 32)) of the native panel */
    movq    0x04(%r9), %r11

    /* Pass 2: clone EVERY non-interlaced base 1x mode matching native (pixelWidth, pixelHeight)
     * so all supported refresh rates (50/60/100/120/144/240 Hz...) receive all 9 fractional scales.
     * Cap at 12 base modes (12 * 9 = 108 slots <= 118 extra slots from Page A 0x78 alloc). */
    movq    %rcx, %r9
    pushq   $12
    popq    %r12
L_base_loop:
    cmpq    %r11, 0x04(%r9)
    jne     L_base_next
    testb   $0x40, 0x14(%r9)    /* skip interlaced base modes */
    jne     L_base_next

    leaq    _skalea_cave_scales(%rip), %r10
    pushq   $9
    popq    %rdx
L_inject:
    movslq  %r15d, %rdi
    imulq   $0x68, %rdi, %rdi
    addq    %rcx, %rdi
    movq    %r9, %rsi
    movq    %rdi, %rbx
    pushq   %rcx
    pushq   $0x68
    popq    %rcx
    cld
    rep     movsb
    popq    %rcx

    /* Clear bit 31 (unavailable), bit 25 (native), bit 2 (default); set bits 0|1 (valid|safe) */
    andl    $0x7dfffffb, 0x14(%rbx)
    orl     $0x00000003, 0x14(%rbx)
    movb    $0x0, 0x28(%rbx)

    /* Write fractional float scale at +0x2c */
    movl    (%r10), %esi
    movl    %esi, 0x2c(%rbx)

    addq    $4, %r10
    incl    %r15d
    decl    %edx
    jne     L_inject

    decl    %r12d
    je      L_done
L_base_next:
    addq    $0x68, %r9
    decl    %r8d
    jne     L_base_loop

L_done:
    popq    %r12
    popq    %r11
    popq    %r10
    popq    %r9
    popq    %r8
    popq    %rdi
    popq    %rsi
    popq    %rdx
    popq    %rbx

    /* Displaced instructions from CoreDisplay::build_mode_list_if_needed +0x0df */
    movq    %rcx, 0x188(%rax)
    movl    %r15d, 0x184(%rax)
    retq
_skalea_cave_code_end:

/* Place _skalea_cave_scales at offset +0x180 from _skalea_cave_start (0x128e40 + 0x180 = 0x128fc0) */
.space 0x180 - (_skalea_cave_code_end - _skalea_cave_start), 0x90

_skalea_cave_scales:
    .long   0x3f900000  /* 1.125f      -> 1707x960  @ 1920x1080 */
    .long   0x3f999999  /* 1.200f -1u  -> 1600x900  @ 1920x1080 (ceil <= 1920x1080) */
    .long   0x3fa00000  /* 1.250f      -> 1536x864  @ 1920x1080 */
    .long   0x3faaaaaa  /* 1.333f -1u  -> 1440x810  @ 1920x1080 (ceil <= 1920x1080) */
    .long   0x3fb6db6d  /* 1.429f -1u  -> 1344x756  @ 1920x1080 (ceil <= 1920x1080) */
    .long   0x3fc00000  /* 1.500f      -> 1280x720  @ 1920x1080 */
    .long   0x3fcccccc  /* 1.600f -1u  -> 1200x675  @ 1920x1080 (ceil <= 1920x1080) */
    .long   0x3fe00000  /* 1.750f      -> 1097x617  @ 1920x1080 */
    .long   0x3ff00000  /* 1.875f      -> 1024x576  @ 1920x1080, 1600x1067 @ 3000x2000 */
_skalea_cave_end:
