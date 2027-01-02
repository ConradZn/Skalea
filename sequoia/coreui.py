# CoreUI: artwork drawn unscaled at a fractional scale: window buttons, slider
# thumbs and ticks, stepper arrows, legacy checkboxes and radio buttons.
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
