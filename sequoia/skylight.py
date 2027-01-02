# SkyLight patches for 24H232. Each group is one logical fix.
lib("SkyLight")

# ---------------------------------------------------------------------------
# D + E: the composite destination stores its scale as (float)(int)scale, which
# turns 1.25 into 1.0. Carry the float bits through %r15d / %r12d instead (both
# are only read by the store at the end). As in the original, a scale <= 1.0 is
# already masked to 0 before this point.
# conv and store only work together.

# WSCompositeDestinationCreateWithIOSurface: cvttss2si %xmm1, %r15
patch("iosurf_conv", at=0x3e1c38, orig="f3 4c 0f 2c f9", group="sl_dest", asm="""
    movd    %xmm1, %r15d
""")
# movl %r15d,%eax; xorps; cvtsi2ss %rax,%xmm0; movss %xmm0,0x68(%r14)
patch("iosurf_store", at=0x3e1c9f, group="sl_dest",
      orig="44 89 f8 0f 57 c0 f3 48 0f 2a c0 f3 41 0f 11 46 68", asm="""
    movl    %r15d, 0x68(%r14)
""")
# WSCompositeDestinationCreateWithMetalTexture: cvttss2si -0x90(%rbp), %r12
patch("metal_conv", at=0x18110e, orig="f3 4c 0f 2c a5 70 ff ff ff", group="sl_dest", asm="""
    movl    -0x90(%rbp), %r12d
""")
patch("metal_store", at=0x1811ad, group="sl_dest",
      orig="44 89 e0 0f 57 c0 f3 48 0f 2a c0 f3 41 0f 11 45 68", asm="""
    movl    %r12d, 0x68(%r13)
""")

# ---------------------------------------------------------------------------
# H: do_finish_and_clear_capture_state copies raw_height rows of raw_bpr bytes out
# of an IOSurface that may be shorter or narrower (only the other direction is
# checked), and reads past its end. Copy surface_height rows of
# min(raw_bpr, surface_bpr) bytes.
# %r15 surface, %r14 raw base, %rbx raw bpr, -0x80 surface bpr, -0x88 surface
# height. %r12d and %r13 are reloaded right after this range; the surface stays in
# %r15, so the original spill to -0x88 is not needed.
# IMG: 0x429840 IOSurfaceLock, 0x4297d4 IOSurfaceGetBaseAddress, 0x42a1b8 memcpy,
# 0x429870 IOSurfaceUnlock (stubs, same targets as the original calls).
patch("capture_copy", at=0xf1478, group="sl_capture",
      orig="4c 89 ff be 01 00 00 00 31 d2 e8 b9 83 33 00 4c 89 bd 78 ff ff ff 4c 89 ff"
           "e8 3e 83 33 00 45 85 ed 4c 8b 7d 80 74 1c 49 89 c4 4c 89 f7 4c 89 e6 48 89"
           "da e8 08 8d 33 00 4d 01 fc 49 01 de 49 ff cd 75 e7 48 8b bd 78 ff ff ff be"
           "01 00 00 00 31 d2 e8 a2 83 33 00", asm="""
    movq    %r15, %rdi
    xorl    %edx, %edx
    leal    1(%rdx), %esi
    callq   IMG(0x429840)
    movq    %r15, %rdi
    callq   IMG(0x4297d4)
    movq    -0x88(%rbp), %r13
    testq   %r13, %r13
    je      2f
    movq    %rax, %r12
1:  movq    %r14, %rdi
    movq    %r12, %rsi
    movq    %rbx, %rdx
    cmpq    -0x80(%rbp), %rdx
    cmovaq  -0x80(%rbp), %rdx
    callq   IMG(0x42a1b8)
    addq    -0x80(%rbp), %r12
    addq    %rbx, %r14
    decq    %r13
    jne     1b
2:  movq    %r15, %rdi
    xorl    %edx, %edx
    leal    1(%rdx), %esi
    callq   IMG(0x429870)
""")

# ---------------------------------------------------------------------------
# N + O + P: Metal scissor rects were round(x0*s) with size round((x1-x0)*s), which
# leaves or doubles a pixel between neighbours. Use round(x1*s) - round(x0*s), with
# the same rounding (nearest even) for origin and size.

# N, DrawMesh, size. %ecx,%r8d origin; %edi,%edx size in points; %xmm4 scale.
# Outputs: -0x114 height in points (original store kept), -0x10c / -0x108 pixel
# size. %xmm0 and %xmm4-%xmm7 are live and untouched.
patch("drawmesh_size", at=0x2bd763, group="sl_scissor",
      orig="0f 28 1d a6 4c 17 00 0f 28 d1 0f 54 d3 44 0f 28 35 18 50 17 00 41 0f 56 d6"
           "f3 0f 58 d1 0f 57 c9 66 0f 3a 0a ca 0b 89 95 ec fe ff ff 0f 57 d2 f3 0f 2a"
           "d2 f3 0f 2c c1 89 85 f4 fe ff ff f3 0f 59 d4 0f 28 ca 0f 54 cb 41 0f 56 ce"
           "f3 0f 58 ca 66 0f 3a 0a c9 0b f3 0f 2c c1 89 85 f8 fe ff ff", asm="""
    movl    %edx, -0x114(%rbp)
    movd    %ecx, %xmm1
    pinsrd  $1, %r8d, %xmm1
    movd    %edi, %xmm2
    pinsrd  $1, %edx, %xmm2
    paddd   %xmm1, %xmm2
    cvtdq2ps %xmm1, %xmm1
    cvtdq2ps %xmm2, %xmm2
    movsldup %xmm4, %xmm3
    mulps   %xmm3, %xmm1
    mulps   %xmm3, %xmm2
    roundps $8, %xmm1, %xmm1
    roundps $8, %xmm2, %xmm2
    cvttps2dq %xmm1, %xmm1
    cvttps2dq %xmm2, %xmm2
    psubd   %xmm1, %xmm2
    movd    %xmm2, -0x10c(%rbp)
    pextrd  $1, %xmm2, -0x108(%rbp)
""")
# O, DrawMesh, origin: half-away rounding of %xmm0 -> roundps $8.
patch("drawmesh_origin", at=0x2bdb77, group="sl_scissor",
      orig="0f 28 c8 0f 54 0d 8f 48 17 00 0f 56 0d 08 4c 17 00 0f 58 c8 66 0f 3a 08 c1 0b", asm="""
    roundps $8, %xmm0, %xmm0
""")
# O, RenderAffineMetal. %xmm5 = {y, x}, %ebx height, %r14d width, %xmm9 scale (live).
# The original ends with jmp 0x2be185.
patch("affine_scissor", at=0x2be0f4, group="sl_scissor",
      orig="0f 5b c5 f3 41 0f 12 c9 0f 59 c8 0f 28 05 0a 43 17 00 0f 54 c1 0f 56 05 80"
           "46 17 00 0f 57 d2 f3 41 0f 2a d6 0f 58 c1 f3 41 0f 59 d1 0f 28 0d 29 42 17"
           "00 f3 0f 10 1d 11 58 17 00 0f 54 d9 0f 28 e1 0f 55 e2 0f 56 e3 f3 0f 58 e2"
           "0f 57 d2 66 0f 3a 0a d4 0b f3 44 0f 2c f2 66 0f 3a 08 c0 0b 0f 57 d2 f3 0f"
           "2a d3 f3 0f 5b e8 f3 41 0f 59 d1 0f 55 ca 0f 56 cb f3 0f 58 ca 0f 57 c0 66"
           "0f 3a 0a c1 0b f3 0f 2c d8 eb 09", asm="""
    movd    %ebx, %xmm2
    pinsrd  $1, %r14d, %xmm2
    paddd   %xmm5, %xmm2
    cvtdq2ps %xmm5, %xmm0
    cvtdq2ps %xmm2, %xmm2
    movsldup %xmm9, %xmm1
    mulps   %xmm1, %xmm0
    mulps   %xmm1, %xmm2
    roundps $8, %xmm0, %xmm0
    roundps $8, %xmm2, %xmm2
    cvttps2dq %xmm0, %xmm5
    cvttps2dq %xmm2, %xmm2
    psubd   %xmm5, %xmm2
    movd    %xmm2, %ebx
    pextrd  $1, %xmm2, %r14d
    jmp     IMG(0x2be185)
""")
# P, Render3DMetal. %esi,%edx origin; %r15d,%ebx size; %xmm4 scale, which the
# original spills to -0x1e0 for later. %eax and %ecx are live. Ends with jmp 0x2bf1f8.
patch("render3d_scissor", at=0x2bf142, group="sl_scissor",
      orig="0f 57 d2 f3 0f 2a d6 f3 0f 59 d4 0f 28 05 bc 32 17 00 0f 28 da 0f 54 d8 0f"
           "28 0d 2f 36 17 00 0f 56 d9 f3 0f 58 da 0f 57 d2 66 0f 3a 0a d3 0b f3 0f 2c"
           "f2 0f 57 d2 f3 0f 2a d2 f3 0f 59 d4 0f 28 da 0f 54 d8 0f 56 d9 f3 0f 58 da"
           "0f 57 d2 66 0f 3a 0a d3 0b f3 0f 2c d2 0f 57 d2 f3 41 0f 2a d7 f3 0f 59 d4"
           "0f 28 da 0f 54 d8 0f 56 d9 f3 0f 58 da 0f 57 d2 66 0f 3a 0a d3 0b f3 44 0f"
           "2c fa 0f 57 d2 f3 0f 2a d3 0f 29 a5 20 fe ff ff f3 0f 59 d4 0f 54 c2 0f 56"
           "c1 f3 0f 58 c2 66 0f 3a 0a c0 0b f3 0f 2c d8 eb 0f", asm="""
    movaps  %xmm4, -0x1e0(%rbp)
    movd    %esi, %xmm0
    pinsrd  $1, %edx, %xmm0
    movd    %r15d, %xmm2
    pinsrd  $1, %ebx, %xmm2
    paddd   %xmm0, %xmm2
    cvtdq2ps %xmm0, %xmm0
    cvtdq2ps %xmm2, %xmm2
    movsldup %xmm4, %xmm1
    mulps   %xmm1, %xmm0
    mulps   %xmm1, %xmm2
    roundps $8, %xmm0, %xmm0
    roundps $8, %xmm2, %xmm2
    cvttps2dq %xmm0, %xmm0
    cvttps2dq %xmm2, %xmm2
    psubd   %xmm0, %xmm2
    movd    %xmm0, %esi
    pextrd  $1, %xmm0, %edx
    movd    %xmm2, %r15d
    pextrd  $1, %xmm2, %ebx
    jmp     IMG(0x2bf1f8)
""")

# ---------------------------------------------------------------------------
# T: get_update_display_region. On every display update, grow the update (-0x50) and
# flush (-0x58) regions by 1 pt so pixels at fractional edges are repainted. Apple
# does this at 0x2e9400 for fullscreen zoom only, without clipping, and
# MetalContext::SetScissor takes unsigned coordinates and clamps right/bottom only.
# So jumping into that block (the Tahoe patch) could produce negative scissors at the
# left/top screen edge. The cave instead computes
#     region = (outset(region, 1) & all displays) | region
# which never adds anything outside the displays, then tail-calls CGXIsZoomed, the
# call it replaces, so the zoom block behaves as before. The branch before the site
# already limits this to display updates.
# Both parts only work together: never install the call without the cave.
patch("dilate_call", at=0x2e93d3, orig="e8 6d 1c e5 ff", group="sl_dilate", asm="""
    callq   CAVE(dilate)
""")
# Uses the caller's %rbp frame; %rbx, %r12, %r13, %r14 are live there and preserved.
# IMG: 0x234260 WS::Displays::CDManager(), virtual 0xe8 = retained region of all
# displays (used the same way at 0x2e95da), 0x431b80 double -1.0, and stubs/functions
# 0x428f9a CGRegionCreateWithInset, 0x428f88 CGRegionCreateIntersectionWithRegion,
# 0x428f94 CGRegionCreateUnionWithRegion, 0x4289f4 CFRelease, 0x13b045 CGXIsZoomed.
cave("dilate", group="sl_dilate", asm="""
    pushq   %rbx
    pushq   %r14
    pushq   %r15
    callq   IMG(0x234260)
    movq    (%rax), %rcx
    movq    %rax, %rdi
    callq   *0xe8(%rcx)
    testq   %rax, %rax
    je      4f
    movq    %rax, %rbx
    leaq    -0x50(%rbp), %r14
    callq   5f
    leaq    -0x58(%rbp), %r14
    callq   5f
    movq    %rbx, %rdi
    callq   IMG(0x4289f4)
4:  popq    %r15
    popq    %r14
    popq    %rbx
    jmp     IMG(0x13b045)

5:  pushq   %r13
    movq    (%r14), %r15
    testq   %r15, %r15
    je      6f
    movsd   IMG(0x431b80)(%rip), %xmm0
    movaps  %xmm0, %xmm1
    movq    %r15, %rdi
    callq   IMG(0x428f9a)
    testq   %rax, %rax
    je      6f
    movq    %rax, %r13
    movq    %rax, %rdi
    movq    %rbx, %rsi
    callq   IMG(0x428f88)
    movq    %r13, %rdi
    movq    %rax, %r13
    callq   IMG(0x4289f4)
    testq   %r13, %r13
    je      6f
    movq    %r15, %rdi
    movq    %r13, %rsi
    callq   IMG(0x428f94)
    testq   %rax, %rax
    je      7f
    movq    %rax, (%r14)
    movq    %r15, %rdi
    callq   IMG(0x4289f4)
7:  movq    %r13, %rdi
    callq   IMG(0x4289f4)
6:  popq    %r13
    retq
""")

# ---------------------------------------------------------------------------
# Z3: on Sequoia this code is in MetalCompositeCoreAnimation itself.
# flags=2 means "round before translate" and needs the CoreGraphics half of the
# group (CGRegionCreateByTransformingRegion). Without it, 2 is treated like 0
# (round inward) and update regions lose edge pixels.

# Flags of the region given to CARenderOGLSetUpdateRegion: 1 -> 2. The two calls
# after it (backdrop invalidation and clip) keep 1.
patch("update_region_flags", at=0xc4b2d, orig="be 01 00 00 00", group="xform_round", asm="""
    movl    $2, %esi
""")
# CARenderOGLSetDestinationOffset arguments: cvttss2si -> cvtss2si.
patch("dest_offset", at=0xc4939, orig="f3 0f 2c f0 f3 0f 2c d1", group="xform_round", asm="""
    cvtss2si %xmm0, %esi
    cvtss2si %xmm1, %edx
""")
# WSWindowTransformCreateTransformedRegion, non-affine path: "flags == 1" rounds
# outward, anything else inward. Make it "flags != 0", so that 2 keeps the stock
# outward rounding here. All callers pass 0 or 1, which behave as before.
patch("nonaffine_flags", at=0x3673e5, orig="83 fb 01 75 31", group="xform_round", asm="""
    testl   %ebx, %ebx
    je      IMG(0x36741b)
""")

# ---- sl_shadow: Sequoia only -----------------------------------------------
# determine_shadow_blur_shader_options(bool, unsigned radius, int, desc&) looks
# the radius (points * window scale, in pixels) up in a map and asserts when it is
# missing, which kills WindowServer. The map holds ceil(2.8 * i) and twice that
# for i = 1...128: every radius 1x and 2x can produce, but not most of what a
# fractional scale produces (85 of 128 at 1.5x). Fill it with every i = 1...718
# instead. The option bits are computed by the same code as before, from the
# nearest supported radius, so known radii get the same value. 718 is the largest
# radius of the original map.
patch("shadow_every_radius", at=0x1829ee,
      orig="0f 57 c0 f3 0f 2a c0 f3 0f 59 05 b7 0e 2b 00 66 0f 3a 0a c0 0a f3 4c 0f 2c e8",
      group="sl_shadow", asm="""
    movl %eax, %r13d
""")
patch("shadow_radius_limit", at=0x182a7c, orig="3d 81 00 00 00", group="sl_shadow", asm="""
    cmpl $719, %eax
""")
