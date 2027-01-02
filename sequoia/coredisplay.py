# CoreDisplay, macOS 15.8.2 (24H232).
lib("CoreDisplay")

# ---- cd_modes: Tahoe pages A, B, C ----------------------------------------
# build_mode_list_if_needed(MPPriv *). One MPDisplayModeInfo is 0x68 bytes:
#   0x00 IO mode id, 0x04/0x08 pixel width/height, 0x0c refresh 16.16,
#   0x14 IOKit mode flags, 0x28 hidden, 0x2c float scale,
#   0x38 depth indexes (8), 0x58 their count, 0x5c VRR, 0x64 link mode.
# MPPriv: 0x184 count, 0x188 array.
#
# The three pieces only work together: without mode_alloc the injector writes
# past the array, and mode_finalize calls the cave. mode_alloc and mode_finalize
# are in the same 4 KB page (0x9c000).

# calloc(2 * n + 2, 0x68) -> calloc(2 * n + 0x78, 0x68). At most 2 * n slots are
# used before the injector, which adds at most 12 * 9 = 108.
patch("mode_alloc", at=0x9c142, orig="42 8d 3c 75 02 00 00 00", group="cd_modes", asm="""
    leal 0x78(,%r14,2), %edi
""")

# Every path to the two stores comes through here: no modes, no 2x clones, 2x
# clones appended, 2x clones prepended. %rax = array, %r13 = MPPriv,
# %r15d = count. The caller-saved registers are dead afterwards.
patch("mode_finalize", at=0x9cea7, orig="49 89 85 88 01 00 00 45 89 bd 84 01 00 00",
      group="cd_modes", asm="""
    call CAVE(mode_inject)
""")

# Appends 9 fractional scales of every progressive 1x mode that has the native
# pixel size, for up to 12 refresh rates. Existing entries keep their index,
# which is the public mode number.
#
# Unlike Tahoe's, this looks at the whole array and takes only entries with scale
# 1.0. When the 2x clones are usable Sequoia moves them in front of the 1x modes,
# so the first "base count" entries are not the 1x modes.
cave("mode_inject", group="cd_modes", asm="""
    testl %r15d, %r15d
    jle 8f

    # Native size: the first 1x mode at least 1280 wide with the native flag
    # (0x02000000), or else the first 1x mode at least 1280 wide.
    movl %r15d, %r8d
    movq %rax, %rdx
    xorl %r9d, %r9d
1:
    cmpl $0x3f800000, 0x2c(%rdx)
    jne 2f
    cmpl $1280, 0x4(%rdx)
    jb 2f
    testb $0x02, 0x17(%rdx)
    jne 3f
    testq %r9, %r9
    cmoveq %rdx, %r9
2:
    addq $0x68, %rdx
    decl %r8d
    jne 1b
    movq %r9, %rdx
    testq %rdx, %rdx
    je 8f
3:
    movq 0x4(%rdx), %r11        # width | height << 32
    movl %r15d, %r8d            # original entries left
    movq %rax, %r9
    movl $12, %r10d             # refresh rates left
4:
    cmpl $0x3f800000, 0x2c(%r9)
    jne 7f
    cmpq %r11, 0x4(%r9)
    jne 7f
    testb $0x40, 0x14(%r9)      # interlaced
    jne 7f
    xorl %edx, %edx
5:
    movslq %r15d, %rdi
    imulq $0x68, %rdi, %rdi
    addq %rax, %rdi
    movq %r9, %rsi
    movl $13, %ecx
    cld
    rep movsq                   # leaves %rdi at the end of the new entry
    andl $0x7dfffffb, -0x54(%rdi)   # 0x14: not native, not default
    orl $0x3, -0x54(%rdi)           # valid, safe
    movb $0, -0x40(%rdi)            # 0x28
    leaq Lmode_scales(%rip), %rsi
    movl (%rsi,%rdx,4), %ecx
    movl %ecx, -0x3c(%rdi)          # 0x2c
    incl %r15d
    incl %edx
    cmpl $9, %edx
    jne 5b
    decl %r10d
    je 8f
7:
    addq $0x68, %r9
    decl %r8d
    jne 4b
8:
    movq %rax, 0x188(%r13)
    movl %r15d, 0x184(%r13)
    ret
    .p2align 2, 0xcc
Lmode_scales:                   # size in points on 1920x1080
    .long 0x3f900000            # 1.125      1707x960
    .long 0x3f999999            # 1.2 - ulp  1600x900
    .long 0x3fa00000            # 1.25       1536x864
    .long 0x3faaaaaa            # 1.333      1440x810
    .long 0x3fb6db6d            # 1.429      1344x756
    .long 0x3fc00000            # 1.5        1280x720
    .long 0x3fcccccc            # 1.6 - ulp  1200x675
    .long 0x3fe00000            # 1.75       1097x617
    .long 0x3ff00000            # 1.875      1024x576
""")

# ---- cd_region: Tahoe page V ----------------------------------------------
# CGRegionCreateByScalingRegion truncates the scale to 8.8 fixed point, so 1.429
# becomes 365/256 and a full-screen region ends at 1917x1078 instead of 1920x1080.
# Scale in float32 instead, rounding to nearest even like the SkyLight scissors.
#
# All pieces only work together: region_scale leaves float bits in %r13d, and the
# other two sites read them.
#
# Unlike Tahoe's, a scale below 1 still rounds outwards as the original does
# (+1/256 for the low edge, +255/256 for the high one). DisplayPipe's
# RunGPUDisplayPipe calls this with 1/scale to turn damage into points, and
# rounding to nearest would drop one-pixel damage there, in plain 2x modes too.
patch("region_scale", at=0xb93d6, orig="f2 0f 59 05 02 d2 03 00 f2 44 0f 2c e8",
      group="cd_region", asm="""
    cvtsd2ss %xmm0, %xmm0
    movd %xmm0, %r13d
""")

# shape_length == 5, {INT_MIN, 4, x, y, INT_MAX}: an empty shape that keeps an
# offset. CGRegionIsEmpty is true for it, so the function returns before this
# code. It is converted only because %r13d no longer holds an integer here.
patch("region_offset", at=0xb93f0,
      orig="41 8b 5e 08 41 0f af dd ff c3 c1 fb 08 45 0f af 6e 0c 41 ff c5 41 c1 fd 08",
      group="cd_region", asm="""
    call CAVE(region_offset_scale)
""")

# One rectangle: -0x70 bottom, -0x6c right, -0x68 top, -0x64 left. The code after
# the site reads the four results from %eax, %ecx, %edx and %esi or from the stack.
patch("region_rect", at=0xb949a,
      orig="8b 45 9c 41 0f af c5 ff c0 c1 f8 08 89 45 9c 8b 4d 98 41 0f af cd ff c1"
           "c1 f9 08 89 4d 98 8b 55 94 41 0f af d5 44 01 fa c1 fa 08 89 55 94 8b 75"
           "90 41 0f af f5 44 01 fe c1 fe 08 89 75 90", group="cd_region", asm="""
    movdqu -0x70(%rbp), %xmm0
    call CAVE(region_edges)
    movdqu %xmm0, -0x70(%rbp)
    movl -0x64(%rbp), %eax
    movl -0x68(%rbp), %ecx
    movl -0x6c(%rbp), %edx
    movl -0x70(%rbp), %esi
""")

# %xmm0 = int32 {high, high, low, low} edges, %r13d = float32 scale bits.
# Returns the scaled edges in %xmm0. Uses %xmm1.
cave("region_edges", group="cd_region", asm="""
    movd %r13d, %xmm1
    pshufd $0, %xmm1, %xmm1
    cvtdq2ps %xmm0, %xmm0
    mulps %xmm1, %xmm0
    cmpl $0x3f800000, %r13d     # both are positive floats
    jb 1f
    roundps $8, %xmm0, %xmm0
    jmp 2f
1:
    movups Lregion_bias(%rip), %xmm1
    addps %xmm1, %xmm0
    roundps $9, %xmm0, %xmm0
2:
    movups Lregion_max(%rip), %xmm1
    minps %xmm1, %xmm0          # an unbounded edge stays positive
    cvtps2dq %xmm0, %xmm0
    ret
    .p2align 4, 0xcc
Lregion_bias:
    .long 0x3f7f0000, 0x3f7f0000, 0x3b800000, 0x3b800000   # 255/256, 1/256
Lregion_max:
    .long 0x4effffff, 0x4effffff, 0x4effffff, 0x4effffff   # 2147483520
""")

# %r14 = shape. Returns %ebx = x, %r13d = y, as the replaced code did.
cave("region_offset_scale", group="cd_region", asm="""
    movq 0x8(%r14), %xmm0
    pshufd $0x40, %xmm0, %xmm0  # {x, x, x, y}: lanes 2 and 3 are low edges
    call CAVE(region_edges)
    pextrd $2, %xmm0, %ebx
    pextrd $3, %xmm0, %r13d
    ret
""")
