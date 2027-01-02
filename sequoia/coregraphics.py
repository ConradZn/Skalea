# CoreGraphics region scaling. Both groups need their cave; neither calls anything.
lib("CoreGraphics")

# Page W: CGRegionCreateByScalingRegion truncates the scale to 8.8 fixed point.
# Use 64-bit 40.24 with the same 1/256 edge tolerance (near edge +1/256, far
# edge +255/256). The Tahoe patch uses 2^18, which loses exact edges above about
# 2048 (3075 at 4/3 gives 4099 instead of 4100).
# The scale moves from the 32-bit slot -0x7c to the 8 bytes at -0x80, the
# unused bottom of the frame.
patch("scale_prep", at=0xd5171, orig="f2 0f 59 05 77 03 7c 00 f2 44 0f 2c f8", group="cg_scale_region", asm="""
    jmp CAVE(scale_prep)
""")
cave("scale_prep", group="cg_scale_region", asm="""
    movabsq $0x4170000000000000, %rax
    movq %rax, %xmm1
    mulsd %xmm1, %xmm0
    cvtsd2si %xmm0, %r15
    jmp IMG(0xd517e)
""")
# The shape_length == 5 branch (0xd518f..0xd51e2) is left alone: a 5-int shape has
# shape[shape[1]] == 0x7fffffff, and the test at 0xd5167 already returned it.
patch("scale_spill", at=0xd5229, orig="44 89 7d 84", group="cg_scale_region", asm="""
    movq %r15, -0x80(%rbp)
""")
# shape_enum_next only writes its four outputs, so they are not stored back.
patch("scale_loop", at=0xd52c4, orig="44 8b 65 90 8b 45 84 44 0f af e0 41 ff c4 41 c1 fc 08 44 89 65 90 44 8b 7d 94 44 0f af f8 41 ff c7 41 c1 ff 08 44 89 7d 94 8b 5d 98 0f af d8 b9 ff 00 00 00 01 cb c1 fb 08 89 5d 98 44 8b 6d 9c 44 0f af e8 41 01 cd 41 c1 fd 08 44 89 6d 9c", group="cg_scale_region", asm="""
    movq -0x80(%rbp), %rax
    movl $0x10000, %ecx
    movslq -0x70(%rbp), %r12
    imulq %rax, %r12
    addq %rcx, %r12
    sarq $24, %r12
    movslq -0x6c(%rbp), %r15
    imulq %rax, %r15
    addq %rcx, %r15
    sarq $24, %r15
    movl $0xff0000, %ecx
    movslq -0x68(%rbp), %rbx
    imulq %rax, %rbx
    addq %rcx, %rbx
    sarq $24, %rbx
    movslq -0x64(%rbp), %r13
    imulq %rax, %r13
    addq %rcx, %r13
    sarq $24, %r13
""")

# Page Z6: CGRegionCreateByTransformingRegion, new flags == 2:
# round(coord * scale) + round(translation), nearest. Flags 0 (inward) and
# 1 (outward) run the original instructions. Pairs with the SkyLight Z3 patch that
# passes 2; without this patch SkyLight's 2 would act as 0 (inward).
# Rectilinear branch. In: xmm5 = a*x0, xmm3 = y0, edx = x1, eax = y1,
# xmm10 = a, xmm12 = d, xmm9 = tx, xmm13 = ty. Out at 0x8de52: xmm1/xmm2 =
# min/max x, xmm3/xmm0 = min/max y.
patch("xform_rect", at=0x8dc77, orig="f2 41 0f 58 e9", group="xform_round", asm="""
    jmp CAVE(xform_rect)
""")
cave("xform_rect", group="xform_round", asm="""
    cmpl $2, %r9d
    je 1f
    addsd %xmm9, %xmm5
    jmp IMG(0x8dc7c)
1:
    roundsd $8, %xmm5, %xmm5
    roundsd $8, %xmm9, %xmm4
    addsd %xmm4, %xmm5
    xorps %xmm2, %xmm2
    cvtsi2sd %edx, %xmm2
    mulsd %xmm10, %xmm2
    roundsd $8, %xmm2, %xmm2
    addsd %xmm4, %xmm2
    movapd %xmm2, %xmm1
    minsd %xmm5, %xmm1
    maxsd %xmm5, %xmm2
    mulsd %xmm12, %xmm3
    roundsd $8, %xmm3, %xmm3
    roundsd $8, %xmm13, %xmm4
    addsd %xmm4, %xmm3
    xorps %xmm0, %xmm0
    cvtsi2sd %eax, %xmm0
    mulsd %xmm12, %xmm0
    roundsd $8, %xmm0, %xmm0
    addsd %xmm4, %xmm0
    movapd %xmm0, %xmm4
    minsd %xmm3, %xmm4
    maxsd %xmm3, %xmm0
    movapd %xmm4, %xmm3
    jmp IMG(0x8de52)
""")
# Rotated or skewed transforms: flags 2 rounds the bounding box to nearest.
patch("xform_bounds", at=0x8ddec, orig="41 83 f9 01 75 31", group="xform_round", asm="""
    jmp CAVE(xform_bounds)
""")
cave("xform_bounds", group="xform_round", asm="""
    cmpl $1, %r9d
    je IMG(0x8ddf2)
    cmpl $2, %r9d
    jne IMG(0x8de23)
    roundsd $8, %xmm1, %xmm1
    roundsd $8, %xmm5, %xmm2
    roundsd $8, %xmm3, %xmm3
    roundsd $8, %xmm0, %xmm0
    jmp IMG(0x8de52)
""")
