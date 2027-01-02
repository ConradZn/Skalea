# QuartzCore (CA::OGL renderer) at fractional device scales, macOS 15.8.2 (24H232).
#
# CA::OGL::Renderer (same layout as Tahoe):
#   0x30 double device_scale    0xd0 int integer_scale (0 when device_scale is fractional)
#   0xd4 bool needs_scale       0xd8/0xdc int origin    0xe0/0xe4 int size    0xec bool separated
#
# Page M sets needs_scale for fractional scales, which turns on the scaling code of every
# reader of 0xd4. All of that code multiplied by integer_scale, i.e. by 0, so M, the readers
# and the caves only work together: one group. Integer scales keep Apple's results.
lib("QuartzCore")
G = "qc_scale"

# Shape *scale_shape(Shape *shape /*rdi*/, Renderer * /*rsi*/, int dilate /*edx*/)
# Returns a new reference to (shape + origin) * scale. Integer scales: CA::shape_scale, as
# before. Fractional scales: each rect is rounded outwards and grown by dilate pixels
# (negative: shrunk; rects that vanish are dropped by CA::shape_union).
# Shapes with an infinite axis would overflow in scale_and_dilate: only the finite axis is
# scaled, or, when shrinking (opaque shapes), the result is empty, which just culls less.
cave("scale_shape", group=G, asm="""
    pushq %rbp
    movq %rsp, %rbp
    pushq %r14
    pushq %rbx
    pushq %r12
    subq $0x18, %rsp
    movq %rsi, %rbx
    movl %edx, %r12d
    movl 0xd8(%rbx), %esi
    movl 0xdc(%rbx), %edx
    callq IMG(0x2ba7fe)              # CA::Shape::translate(int, int) const
    movq %rax, %r14
    movl 0xd0(%rbx), %esi
    testl %esi, %esi
    je 1f
    movq %rax, -0x20(%rbp)
    movl %esi, %edx
    leaq -0x20(%rbp), %rdi
    callq IMG(0x2baa25)              # CA::shape_scale(CA::Shape **, int, int)
    movq -0x20(%rbp), %rax
    jmp 5f
1:  movq %r14, %rdi
    leaq -0x30(%rbp), %rsi
    callq IMG(0x44616)               # CA::Shape::get_bounds(CA::Bounds &) const
    cmpl $0x3ffffffe, -0x28(%rbp)
    jg 2f
    cmpl $0x3ffffffe, -0x24(%rbp)
    jg 2f
    cvtsd2ss 0x30(%rbx), %xmm0
    movaps %xmm0, %xmm1
    movl %r12d, %esi
    movl %r12d, %edx
    movq %r14, %rdi
    callq IMG(0x2ba3cc)              # CA::Shape::scale_and_dilate(float, float, int, int) const
    jmp 4f
2:  movl $1, %eax                    # empty shape
    testl %r12d, %r12d
    js 4f
    movq %rbx, %rdi
    leaq -0x30(%rbp), %rsi
    callq CAVE(scale_bounds)
    leaq -0x30(%rbp), %rdi
    callq IMG(0x444e2)               # CA::Shape::new_shape(CA::Bounds const &)
4:  movq %rax, %rbx
    movq %r14, %rdi
    callq IMG(0x85afc)               # CA::Shape::unref()
    movq %rbx, %rax
5:  addq $0x18, %rsp
    popq %r12
    popq %rbx
    popq %r14
    popq %rbp
    retq
""")

# void scale_bounds(Renderer * /*rdi*/, int bounds[4] /*rsi: x, y, w, h*/)
# Scales by device_scale, rounding outwards. Infinite and empty axes are left alone.
# Clobbers only ecx, edx and xmm0-2 (rax and r8 are live at the call sites).
cave("scale_bounds", group=G, asm="""
    movsd 0x30(%rdi), %xmm2
    movl 8(%rsi), %edx
    testl %edx, %edx
    jle 1f
    cmpl $0x3ffffffe, %edx
    jg 1f
    addl 0(%rsi), %edx
    cvtsi2sdl 0(%rsi), %xmm0
    cvtsi2sdl %edx, %xmm1
    mulsd %xmm2, %xmm0
    mulsd %xmm2, %xmm1
    roundsd $9, %xmm0, %xmm0
    roundsd $10, %xmm1, %xmm1
    cvttsd2si %xmm0, %ecx
    cvttsd2si %xmm1, %edx
    subl %ecx, %edx
    movl %ecx, 0(%rsi)
    movl %edx, 8(%rsi)
1:  movl 12(%rsi), %edx
    testl %edx, %edx
    jle 2f
    cmpl $0x3ffffffe, %edx
    jg 2f
    addl 4(%rsi), %edx
    cvtsi2sdl 4(%rsi), %xmm0
    cvtsi2sdl %edx, %xmm1
    mulsd %xmm2, %xmm0
    mulsd %xmm2, %xmm1
    roundsd $9, %xmm0, %xmm0
    roundsd $10, %xmm1, %xmm1
    cvttsd2si %xmm0, %ecx
    cvttsd2si %xmm1, %edx
    subl %ecx, %edx
    movl %ecx, 4(%rsi)
    movl %edx, 12(%rsi)
2:  retq
""")

# Page M, Renderer::set_device_scale: needs_scale = integer_scale != 1 (was >= 2).
patch("set_device_scale", at=0x8af9a, group=G, orig="83 f9 02 0f 9d 87 d4 00 00 00", asm="""
    cmpl $1, %ecx
    setne 0xd4(%rdi)
""")

# Page I, Renderer::render, dirty shape, integer_scale == 0 branch. Apple used the bounding
# box of the dirty shape and dropped the origin. rdi = update shape, rbx = renderer. The rest
# of Apple's branch (up to 0x108054, where r14b marks the shape as owned) is now dead.
patch("render_dirty", at=0x107f41, group=G, orig="66 0f 57 c0 4c 8d bd f0 e2 ff ff 66 41 0f 29 07 4c 89 fe e8 bd c6 f3 ff", asm="""
    movq %rbx, %rsi
    xorl %edx, %edx
    callq CAVE(scale_shape)
    movq %rax, -0x1d60(%rbp)
    jmp IMG(0x108054)
""")

# Page I, Renderer::render, clip of separated rendering: size * device_scale, rounded up,
# instead of the integral_device_scale () >= 1 assertion and the integer product.
patch("render_separated_clip", at=0x108060, group=G, orig="8b 83 d0 00 00 00 85 c0 0f 8e 60 09 00 00 48 c7 85 f0 e2 ff ff 00 00 00 00 f3 0f 7e 83 e0 00 00 00 66 0f 6e c8 66 0f 70 c9 50 66 0f 38 40 c8 66 0f d6 8d f8 e2 ff ff", asm="""
    movq $0, -0x1d10(%rbp)
    cvtdq2pd 0xe0(%rbx), %xmm0
    movddup 0x30(%rbx), %xmm1
    mulpd %xmm1, %xmm0
    roundpd $10, %xmm0, %xmm0
    cvttpd2dq %xmm0, %xmm0
    movq %xmm0, -0x1d08(%rbp)
""")

# Page I, Renderer::render, clear shape. With integer_scale == 0 Apple cleared the infinite
# shape (the whole destination) on every partial update. Only reached from the je at 0x1083b6.
patch("render_clear", at=0x108422, group=G, orig="4c 8b a5 98 e2 ff ff", asm="""
    jmp CAVE(render_clear)
""")

# In: r15 = clear shape (al: owned), rbx = renderer. Out: r15 = scaled shape, al = 1, and the
# r12/r14 reloads that the integer branch does.
cave("render_clear", group=G, asm="""
    movl %eax, %r14d
    movq %r15, %rdi
    movq %rbx, %rsi
    xorl %edx, %edx
    callq CAVE(scale_shape)
    movq %rax, %r12
    testb %r14b, %r14b
    je 1f
    movq %r15, %rdi
    callq IMG(0x85afc)               # CA::Shape::unref()
1:  movq %r12, %r15
    movq -0x1d68(%rbp), %r12
    movq -0x1da0(%rbp), %r14
    movb $1, %al
    testq %r15, %r15
    je IMG(0x108429)
    jmp IMG(0x108430)
""")

# Page G, prepare_layer_image: framing resources only for integer scales >= 2 (jne -> jg);
# 0 was passed on as the framing scale.
patch("layer_image_framing", at=0xa136a, group=G, orig="0f 85 7d 1d 00 00", asm="""
    jg IMG(0xa30ed)
""")

# Page K, prepare_layer_image: device_scale for the layer transform (r10 = renderer).
patch("layer_image_transform", at=0xa3a4a, group=G, orig="0f 57 c0 f2 41 0f 2a 82 d0 00 00 00", asm="""
    movsd 0x30(%r10), %xmm0
""")

# Page J, prepare_layer: device_scale for the layer transform (r14 = renderer).
patch("layer_transform", at=0x139727, group=G, orig="0f 57 c0 f2 41 0f 2a 86 d0 00 00 00", asm="""
    movsd 0x30(%r14), %xmm0
""")

# Page J, prepare_layers_roi: keep occlusion culling on when integer_scale == 0
# (was cmovel %ecx, %edx). Needs roi_opaque.
patch("roi_occlusion", at=0xa42a9, group=G, orig="0f 44 d1", asm="""
    nop
""")

# Page J, prepare_layers_roi: update shape added to the ROI, grown by 1 px.
# rax = renderer, r14 = shape; r15 is reloaded at 0xa4427.
patch("roi_update", at=0xa43b7, group=G, orig="44 8b b8 d0 00 00 00 8b b0 d8 00 00 00 8b 90 dc 00 00 00 4c 89 f7 e8 2c 64 21 00 48 89 45 90 48 89 df 44 89 fe 44 89 fa e8 41 66 21 00", asm="""
    movq %r14, %rdi
    movq %rax, %rsi
    movl $1, %edx
    callq CAVE(scale_shape)
    movq %rax, -0x70(%rbp)
""")

# Page J, prepare_layers_roi: contents rect times device_scale (rax = renderer).
patch("roi_bounds", at=0xa4552, group=G, orig="8b 80 d0 00 00 00 83 f8 01 74 53 0f 57 d2 f2 0f 2a d0", asm="""
    movsd 0x30(%rax), %xmm2
""")

# Page Q, prepare_layers_roi: opaque shape that is subtracted from the ROI, shrunk by 2 px so
# that partly covered edge pixels are never culled. rax = renderer, r14 = shape.
patch("roi_opaque", at=0xa48d9, group=G, orig="44 8b b8 d0 00 00 00 8b b0 d8 00 00 00 8b 90 dc 00 00 00 4c 89 f7 e8 0a 5f 21 00 48 89 45 c0 48 8d 7d c0 44 89 fe 44 89 fa 4c 8b bd 60 ff ff ff e8 17 61 21 00", asm="""
    movq %r14, %rdi
    movq %rax, %rsi
    movl $-2, %edx
    callq CAVE(scale_shape)
    movq %rax, -0x40(%rbp)
    movq -0xa0(%rbp), %r15
""")

# Page Q, prepare_layers_roi: no longer skip the layer bounds test when integer_scale == 0.
# Needs roi_cull_clip and roi_cull_test.
patch("roi_cull_enable", at=0xa499b, group=G, orig="0f 84 e1 fa ff ff", asm="""
    nop
""")

# Page Q: layer bounds + origin at -0x70(%rbp) (= rbx) to pixels; rdi = renderer, r8 live.
patch("roi_cull_clip", at=0xa4a16, group=G, orig="83 f9 01 74 36 3d fe ff ff 3f 7f 12 66 0f 7e c2 0f af d1 89 55 90 89 c2 0f af d1 89 55 98 48 c1 e8 20 3d fe ff ff 3f 7f 12 66 0f 3a 16 c2 01 0f af d1 89 55 94 0f af c1 89 45 9c", asm="""
    movq %rbx, %rsi
    callq CAVE(scale_bounds)
""")

# Page Q: same for the second test; rdi = renderer, rax and r8 live.
patch("roi_cull_test", at=0xa4b06, group=G, orig="83 f9 01 74 38 81 fa fe ff ff 3f 7f 12 66 0f 7e c6 0f af f1 89 75 90 89 d6 0f af f1 89 75 98 48 c1 ea 20 81 fa fe ff ff 3f 7f 12 66 0f 3a 16 c6 01 0f af f1 89 75 94 0f af d1 89 55 9c", asm="""
    movq %rbx, %rsi
    callq CAVE(scale_bounds)
""")

# Page L, FilterNode::propagate_roi: renderer size (xmm1 = w, h; xmm0 = 0, 0, w, h) times
# device_scale, rounded up; infinite sizes are kept. r13 = renderer.
patch("filter_roi", at=0xae61c, group=G, orig="41 8b 85 d0 00 00 00 83 f8 01 74 45 66 0f 7e c9 81 f9 ff ff ff 3f 7d 13 0f af c8 66 0f ef c9 66 0f 3a 0e c1 03 66 0f 3a 22 c1 02 66 0f 3a 16 c1 03 81 f9 fe ff ff 3f 7f 18 66 0f 3a 16 c2 01 0f af d0 66 0f 3a 22 c2 01 0f af c8 66 0f 3a 22 c1 03", asm="""
    movsd 0x30(%r13), %xmm2
    movd %xmm1, %ecx
    cmpl $0x3fffffff, %ecx
    jge 1f
    cvtsi2sdl %ecx, %xmm1
    mulsd %xmm2, %xmm1
    roundsd $10, %xmm1, %xmm1
    cvttsd2si %xmm1, %ecx
    pinsrd $2, %ecx, %xmm0
    1: pextrd $3, %xmm0, %ecx
    cmpl $0x3ffffffe, %ecx
    jg 2f
    cvtsi2sdl %ecx, %xmm1
    mulsd %xmm2, %xmm1
    roundsd $10, %xmm1, %xmm1
    cvttsd2si %xmm1, %ecx
    pinsrd $3, %ecx, %xmm0
    2:
""")

# Page F, capture_backdrop: integer_scale == 0 branch (was je 0xb0366). Apple
# used the bounding box of the dirty shape without origin and no valid shape.
patch("backdrop_shapes", at=0xb01a0, group=G, orig="0f 84 c0 01 00 00", asm="""
    je CAVE(backdrop_shapes)
""")

# In: rdi = -0x370(%rbp) = dirty or valid shape, r12 = renderer, r14 = BackdropGroup (valid shape
# at 0x1e0), r13d = saved edx. Continues in the integer branch with rbx = scaled valid shape,
# or, without a valid shape, at its exit with rdi = 0, which is handled there.
cave("backdrop_shapes", group=G, asm="""
    movq %r12, %rsi
    movl $1, %edx
    callq CAVE(scale_shape)
    movq %rax, -0x370(%rbp)
    movq 0x1e0(%r14), %rdi
    testq %rdi, %rdi
    je 1f
    movq %r12, %rsi
    movl $1, %edx
    callq CAVE(scale_shape)
    movq %rax, %rbx
    jmp IMG(0xb0203)
1:  movb $1, %bl                     # -0x370(%rbp) is owned
    jmp IMG(0xb031f)
""")
