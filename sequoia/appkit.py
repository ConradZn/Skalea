# AppKit: layout and view alignment on the 1.0 pt grid instead of 1/backingScaleFactor.
# Fractional grids make AutoLayout oscillate. All of ak_point_grid must agree:
# a window on one grid and its views on the other is the failing case.
# Rendering (convert*ToBacking:, _backingTransform) keeps the real scale.
# The Chromium/Electron window-snapping helpers of Tahoe pages S/U/X are not here.
lib("AppKit")

# Page R: NSViewGetTransformToBacking(view, forIntegralization). r15b selects the
# backing scale: 0 when forIntegralization, else 1. ZF is from testb %r15b at
# 0xc90677; movzbl does not change it.
patch("view_integralization", at=0xc9067d, orig="41 bf 01 00 00 00 44 0f 45 f8", group="ak_point_grid", asm="""
    sete %r15b
    movzbl %r15b, %r15d
""")

# Page S: -[NSWindow backingAlignedRect:options:]: round the rect directly.
# rbx = result, r14 = options. The nil-self path at 0x36827a is unchanged.
patch("window_align", at=0x368208, orig="48 8d 45 10 48 8b 15 1d 2b b4 3a 0f 10 00 0f 10 48 10 0f 11 4c 24 10 0f 11 04 24 4c 8d 65 c0 4c 89 e7", group="ak_point_grid", asm="""
    movups 0x10(%rbp), %xmm0
    movups 0x20(%rbp), %xmm1
    movups %xmm1, 0x10(%rsp)
    movups %xmm0, (%rsp)
    movq %rbx, %rdi
    movq %r14, %rsi
    callq IMG(0x10ba248)
    jmp IMG(0x3682ac)
""")

# Page U: -[NSScreen backingAlignedRect:options:]. rbx = result, r15 = options.
patch("screen_align", at=0xa512f8, orig="48 8b 15 31 9a 45 3a 0f 28 45 10 0f 28 4d 20 0f 11 4c 24 10 0f 11 04 24 4c 8d 65 a0 4c 89 e7", group="ak_point_grid", asm="""
    movups 0x10(%rbp), %xmm0
    movups 0x20(%rbp), %xmm1
    movups %xmm1, 0x10(%rsp)
    movups %xmm0, (%rsp)
    movq %rbx, %rdi
    movq %r15, %rsi
    callq IMG(0x10ba248)
    jmp IMG(0xa51365)
""")

# Page X: -[NSWindow _nsib_usesPointIntegralizationForLayout] returns YES.
patch("window_points", at=0xfc2cc, orig="48 8b 05 b5 ad 12 3e", group="ak_point_grid", asm="""
    movl $1, %eax
    popq %rbp
    retq
""")

# Page Y: -[NSView _nsib_usesPointIntegralizationForLayout] returns YES.
patch("view_points", at=0xab7fe, orig="48 8b 05 2b b4 17 3e", group="ak_point_grid", asm="""
    movl $1, %eax
    popq %rbp
    retq
""")

# Page Y: _crackPoint: and _crackRect: use _convert{Point,Rect}{To,From}IntegralizationSpace:
# instead of convert*{To,From}Backing:. Same ABI; only the selector slot changes.
patch("crack_point_to", at=0xabc94, orig="48 8b 35 fd 16 e0 3a", group="ak_point_grid", asm="""
    movq IMG(0x3aec6e28)(%rip), %rsi
""")
patch("crack_point_from", at=0xabd05, orig="48 8b 35 94 16 e0 3a", group="ak_point_grid", asm="""
    movq IMG(0x3aec6d50)(%rip), %rsi
""")
patch("crack_rect_to", at=0xac045, orig="48 8b 15 e4 ec df 3a", group="ak_point_grid", asm="""
    movq IMG(0x3aeaad28)(%rip), %rdx
""")
patch("crack_rect_from", at=0xac129, orig="48 8b 15 10 ec df 3a", group="ak_point_grid", asm="""
    movq IMG(0x3aeaad38)(%rip), %rdx
""")

# Page Z5: NSViewAlignRect asks for the integralization transform. Only dl is read.
patch("view_align", at=0xc90053, orig="89 ca", group="ak_point_grid", asm="""
    movb $1, %dl
""")

# Page Z14: NSBaselineOffsetsCenteringText rounds the baseline (xmm1) locally. Through
# backingAlignedRect: it would depend on the scroll position. Only useful with
# ak_point_grid.
patch("baseline", at=0x9893eb, orig="48 8b 15 96 89 51 3a 66 0f 10 45 c0", group="ak_baseline", asm="""
    roundsd $8, %xmm1, %xmm1
    jmp IMG(0x98942a)
""")
