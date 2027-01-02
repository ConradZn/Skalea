# CoreUI: artwork drawn unscaled at a fractional scale: window buttons, slider
# thumbs and ticks, stepper arrows, legacy checkboxes and radio buttons, and, with
# patches of their own at the end, combo boxes and circular sliders.
# Tahoe: the "checkbox" patch (kCheckSetup, kCheckGeometry, tests/checkbox30.s).
lib("CoreUI")

# For a scale such as 1.5 CoreUI takes the 2x artwork. DrawCheckBox() and
# DrawRadioButton() compute the right rectangle for it (artwork * scale / 2), and
# _DrawOnePartElementFromRenditionWithOperation then ignores the size of that
# rectangle and draws the artwork unscaled, centred on it: 36x36 px in a bitmap of
# 27x27 px at 1.5. NSButtonCell shows a box with its edges cut off, HIThemeDrawButton
# one that is too large. See tests/test_coreui.m.
#
# Differences from Tahoe:
#   - Every size (36x36, 28x32, 20x22 px), not only 36 px, and radio buttons, which
#     have the same code and the same fault.
#   - The artwork must be at least half a pixel too large in both directions. At 1x
#     and 2x the two sizes are equal and nothing changes.
#   - The window buttons (a 32x32 px image in a 21x24 px bitmap at 1.5, so the
#     circles lose their sides), sliders and steppers, which Tahoe does not have to
#     fix. Each of these computes artwork * scale / 2 like the two above, and
#     passes equal sizes at 1x and 2x.
#   - DrawSimple() also draws the help button, which is fixed with it. Other callers
#     (bevel buttons) are left alone.

# %xmm1 = size the artwork is centred with, -0x60(%rbp) = size it is drawn with,
# -0xb0(%rbp) = size of the rectangle, -0x70(%rbp) = its origin. The code after the
# site loads all argument registers again; %rax, %rcx, %xmm2 and the flags are free.
patch("cui_one_part", at=0x2c714, orig="66 0f 28 85 50 ff ff ff", group="cui_check", asm="""
    call CAVE(cui_one_part_fit)
""")

cave("cui_one_part_fit", group="cui_check", asm="""
    movapd -0xb0(%rbp), %xmm0
    leaq IMG(0x10a995)(%rip), %rax      # -_drawSpecificRenditionKey:rendition:inFrame:...
    cmpq %rax, 0x8(%rbp)
    jne 9f
    movq (%rbp), %rcx
    leaq IMG(0x10a4d9)(%rip), %rax      # -_drawSpecificRenditionKey:inFrame:...
    cmpq %rax, 0x8(%rcx)
    jne 9f
    movq (%rcx), %rcx
    leaq IMG(0x10a5e1)(%rip), %rax      # -drawInFrame:isFocused:focusRingColor:context:effects:
    cmpq %rax, 0x8(%rcx)
    jne 9f
    movq (%rcx), %rcx
    movq 0x8(%rcx), %rcx
    leaq IMG(0x4b7eb)(%rip), %rax       # CUICoreThemeRenderer::DrawCheckBox
    cmpq %rax, %rcx
    je 1f
    leaq IMG(0x5015c)(%rip), %rax       # CUICoreThemeRenderer::DrawRadioButton
    cmpq %rax, %rcx
    je 1f
    leaq IMG(0x35525)(%rip), %rax       # CUICoreThemeRenderer::DrawTitlebarButton
    cmpq %rax, %rcx
    je 1f
    leaq IMG(0x3b765)(%rip), %rax       # CUICoreThemeRenderer::DrawSliderThumb
    cmpq %rax, %rcx
    je 1f
    leaq IMG(0x4f230)(%rip), %rax       # CUICoreThemeRenderer::DrawLittleArrows
    cmpq %rax, %rcx
    je 1f
    leaq IMG(0x3739d)(%rip), %rax       # CUICoreThemeRenderer::DrawSimple (slider ticks)
    cmpq %rax, %rcx
    jne 9f
1:
    movapd -0x60(%rbp), %xmm2
    subpd %xmm0, %xmm2
    cmpnltpd Lcui_half(%rip), %xmm2     # too large by 0.5 px or more
    movmskpd %xmm2, %eax
    cmpl $3, %eax
    jne 9f
    movapd %xmm0, %xmm1
    movapd %xmm0, -0x60(%rbp)
9:
    ret
    .p2align 4, 0xcc
Lcui_half:
    .double 0.5, 0.5
""")

# The combo box (three-part art) and the circular slider (DrawDialCore) take the 2x
# artwork too and draw it at its own pixel size, without any rectangle of the right
# size to borrow. Both are drawn here the way they are at 2x, into a rectangle that
# is 2/scale times as large, with the context scaled down by scale/2. Only for
# scales between 1 and 2; every other scale takes Apple's instructions.

# CUICoreThemeRenderer::DrawSimple(), the call of -[CUIThemeFacet drawInFrame:isFocused:
# focusRingColor:context:effects:]. %r14 = descriptor (widget id at 0x0, 0x189 to 0x18d =
# the combo boxes, scale at 0xe0; 0xc0 is the layout direction), %r8 = context, the frame
# is on the stack, %rax is free. The nop keeps the return address, 0x3739d, which
# cui_one_part_fit looks for.
patch("cui_combo", at=0x37397, orig="ff 15 9b a8 a4 34", group="cui_combo", asm="""
    nop
    call CAVE(cui_combo_fit)
""")

cave("cui_combo_fit", group="cui_combo", asm="""
    movq (%r14), %rax
    subq $0x189, %rax
    cmpq $4, %rax
    ja 9f
    movsd 0xe0(%r14), %xmm0
    ucomisd Lcombo_one(%rip), %xmm0
    jbe 9f                              # 1x or less
    ucomisd Lcombo_two(%rip), %xmm0
    jae 9f                              # 2x or more
    pushq %rbp
    movq %rsp, %rbp
    pushq %rdi                          # -0x8
    pushq %rsi                          # -0x10
    pushq %rdx                          # -0x18
    pushq %rcx                          # -0x20
    pushq %r8                           # -0x28
    pushq %r9                           # -0x30
    subq $0x30, %rsp                    # frame at 0, factor at 0x20
    mulsd Lcombo_half(%rip), %xmm0
    movsd %xmm0, 0x20(%rsp)
    movq %r8, %rdi
    call IMG(0x10dcde)                  # CGContextSaveGState
    movq -0x28(%rbp), %rdi
    movsd 0x20(%rsp), %xmm0
    movapd %xmm0, %xmm1
    call IMG(0x10dce4)                  # CGContextScaleCTM
    movsd 0x20(%rsp), %xmm1
    unpcklpd %xmm1, %xmm1
    movupd 0x10(%rbp), %xmm0
    divpd %xmm1, %xmm0
    movupd %xmm0, (%rsp)
    movupd 0x20(%rbp), %xmm0
    divpd %xmm1, %xmm0
    movupd %xmm0, 0x10(%rsp)
    movq -0x8(%rbp), %rdi
    movq -0x10(%rbp), %rsi
    movq -0x18(%rbp), %rdx
    movq -0x20(%rbp), %rcx
    movq -0x28(%rbp), %r8
    movq -0x30(%rbp), %r9
    call *IMG(0x34a81c38)(%rip)         # objc_msgSend
    movq -0x28(%rbp), %rdi
    call IMG(0x10dcd2)                  # CGContextRestoreGState
    leave
    ret
9:
    jmp *IMG(0x34a81c38)(%rip)          # objc_msgSend, the frame is where it expects it
    .p2align 3, 0xcc
Lcombo_one:
    .double 1.0
Lcombo_two:
    .double 2.0
Lcombo_half:
    .double 0.5
""")

# CUICoreThemeRenderer::DrawDial(), the call of CUIRenderer::DrawDialCore(descriptor,
# image, alpha, blend, image, alpha, blend). The descriptor has the rectangle at 0x8,
# the context at 0x48 and the scale at 0xe0. The scale is 2 during the call, as the
# indicator's inset is floor(2 * scale); rectangle and scale are put back afterwards.
patch("cui_dial", at=0x52e80, orig="e8 1b 00 00 00", group="cui_dial", asm="""
    call CAVE(cui_dial_fit)
""")

cave("cui_dial_fit", group="cui_dial", asm="""
    movsd 0xe0(%rsi), %xmm2
    ucomisd Ldial_one(%rip), %xmm2
    jbe 9f
    ucomisd Ldial_two(%rip), %xmm2
    jae 9f
    pushq %rbp
    movq %rsp, %rbp
    pushq %rdi                          # -0x8
    pushq %rsi                          # -0x10
    pushq %rdx                          # -0x18
    pushq %rcx                          # -0x20
    pushq %r8                           # -0x28
    pushq %r9                           # -0x30
    subq $0x40, %rsp                    # rectangle at 0, alphas 0x20, factor 0x30, scale 0x38
    movsd %xmm0, 0x20(%rsp)
    movsd %xmm1, 0x28(%rsp)
    movsd %xmm2, 0x38(%rsp)
    movabsq $0x4000000000000000, %rax   # 2.0
    movq %rax, 0xe0(%rsi)
    mulsd Ldial_half(%rip), %xmm2
    movsd %xmm2, 0x30(%rsp)
    movq 0x48(%rsi), %rdi
    call IMG(0x10dcde)                  # CGContextSaveGState
    movq -0x10(%rbp), %rax
    movq 0x48(%rax), %rdi
    movsd 0x30(%rsp), %xmm0
    movapd %xmm0, %xmm1
    call IMG(0x10dce4)                  # CGContextScaleCTM
    movq -0x10(%rbp), %rax
    movsd 0x30(%rsp), %xmm1
    unpcklpd %xmm1, %xmm1
    movupd 0x8(%rax), %xmm0
    movupd %xmm0, (%rsp)
    divpd %xmm1, %xmm0
    movupd %xmm0, 0x8(%rax)
    movupd 0x18(%rax), %xmm0
    movupd %xmm0, 0x10(%rsp)
    divpd %xmm1, %xmm0
    movupd %xmm0, 0x18(%rax)
    movsd 0x20(%rsp), %xmm0
    movsd 0x28(%rsp), %xmm1
    movq -0x8(%rbp), %rdi
    movq -0x10(%rbp), %rsi
    movq -0x18(%rbp), %rdx
    movq -0x20(%rbp), %rcx
    movq -0x28(%rbp), %r8
    movq -0x30(%rbp), %r9
    call IMG(0x52ea0)                   # CUIRenderer::DrawDialCore
    movq -0x10(%rbp), %rax
    movupd (%rsp), %xmm0
    movupd %xmm0, 0x8(%rax)
    movupd 0x10(%rsp), %xmm0
    movupd %xmm0, 0x18(%rax)
    movsd 0x38(%rsp), %xmm0
    movsd %xmm0, 0xe0(%rax)
    movq 0x48(%rax), %rdi
    call IMG(0x10dcd2)                  # CGContextRestoreGState
    leave
    ret
9:
    jmp IMG(0x52ea0)                    # CUIRenderer::DrawDialCore
    .p2align 3, 0xcc
Ldial_one:
    .double 1.0
Ldial_two:
    .double 2.0
Ldial_half:
    .double 0.5
""")
