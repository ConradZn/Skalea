# AppKit: window sizes that Chromium can show at a fractional scale.
# Tahoe pages Z1, Z2 and Z8, and the helpers inside pages S, U, X, Y and Z14.
lib("AppKit")

# Chromium asks for a frame of round(points * scale) pixels (halves go up) and
# converts the size back to points by rounding down. A frame whose point size then
# differs from the content size of the window is dropped. That is every size with
# 0 < frac(points * scale) < 0.5, for example 400 pt at 1.333 (533.33 px):
#   - a new window waits for its first frame with alpha 0 and stays invisible,
#   - a live resize stops for 500 ms when it meets such a size.
# Seen on 15.8.2 with Electron 45 at 1.25 and 1.333 (scale faked in the process).
# So make the content 1 to 3 pt smaller when it has such a size. At 1.5 there is no
# such size (the product is whole or ends in .5) and nothing is ever changed.
#
# Differences from Tahoe:
#   - Halves round up as in Chromium. Tahoe rounds them to even and so also
#     shrinks good sizes: a quarter of all sizes at 1.5.
#   - Only NativeWidgetMacNSWindow and its subclasses: the class that drops frames.
#     That leaves out NSPanel, ViewBridge and everything else without a name test.
#   - No page Z2: Chromium creates these windows with a 1x1 pt content rect (from
#     its source, not measured) and gives them their size with setFrame:.
#   - Windows lower than 128 pt are included; they stay invisible too.
#   - The web view does not have to be a good size, only the window, so there is no
#     second test for a height less 115 pt.
#   - Uses the scale of the screen the frame is going to, not the one it is on.

# Page Z1: -[NSWindow _setFrameCommon:display:fromServer:], after the frame has been
# constrained and integralized and its screen has been found, and before the size is
# used. %rax = new screen, %r14 = frame, -0x140(%rbp) = self,
# -0x158(%rbp) = fromServer. The code after the site reloads everything else.
patch("win_set_frame", at=0x8ae3a, orig="48 89 85 80 fe ff ff", group="ak_win_snap", asm="""
    call CAVE(win_set_frame_snap)
""")

# The window server already has a frame that comes from it, so that one is kept.
cave("win_set_frame_snap", group="ak_win_snap", asm="""
    movq %rax, -0x180(%rbp)
    cmpb $0, -0x158(%rbp)
    jne 1f
    pushq %rax
    movq %rax, %rdi
    movq IMG(0x3aea0f38)(%rip), %rsi    # backingScaleFactor, 0 for a nil screen
    call IMG(0x10bbaea)                 # objc_msgSend
    popq %rax
    movq -0x140(%rbp), %rdi
    movq %r14, %rsi
    jmp CAVE(win_snap)
1:
    ret
""")

# Page Z8: -[NSWindow _validFrameForFrame:resizedFromEdge:]. Correct the proposed
# size before AppKit and the delegate see it, and move the dragged edges only. With
# the _setFrameCommon: patch alone the top left corner stays and the opposite edge moves.
# %rbx = result (holds the proposed frame), %r14 = self, %r15 = edges. The site
# copies the size to -0x40(%rbp) and leaves its address in %rdx.
patch("win_valid_frame", at=0xfb56aa, orig="0f 28 45 20 48 8d 55 c0 0f 29 02", group="ak_win_snap", asm="""
    call CAVE(win_valid_frame_snap)
    leaq -0x40(%rbp), %rdx
""")

cave("win_valid_frame_snap", group="ak_win_snap", asm="""
    subq $0x48, %rsp
    movq %r14, %rdi
    movq IMG(0x3aea0f38)(%rip), %rsi    # backingScaleFactor
    call IMG(0x10bbaea)                 # objc_msgSend
    movups (%rbx), %xmm1
    movups 0x10(%rbx), %xmm2
    movups %xmm1, 0x20(%rsp)
    movups %xmm2, 0x30(%rsp)
    movq %r14, %rdi
    leaq 0x20(%rsp), %rsi
    call CAVE(win_snap)
    movsd 0x30(%rsp), %xmm0
    movsd 0x38(%rsp), %xmm1
    movups (%rbx), %xmm2
    movups 0x10(%rbx), %xmm3
    movups %xmm2, (%rsp)
    movups %xmm3, 0x10(%rsp)
    movq %rbx, %rdi
    movq %r15, %rsi
    call IMG(0x38e323)                  # NSAdjustRectToSizeOnEdges: same size, same rect
    movups 0x10(%rbx), %xmm0
    movups %xmm0, -0x40(%rbp)
    addq $0x48, %rsp
    ret
""")

# win_snap(window %rdi, NSRect *frame %rsi, double scale %xmm0). Keeps the top left corner.
cave("win_snap", group="ak_win_snap", asm="""
    pushq %rbp
    movq %rsp, %rbp
    pushq %rbx
    pushq %r14
    subq $0x50, %rsp
    cvtsd2ss %xmm0, %xmm0
    roundss $9, %xmm0, %xmm1
    ucomiss %xmm0, %xmm1
    je 9f                               # 1x, 2x, no screen
    movss %xmm0, 0x40(%rsp)
    movq %rsi, %rbx
    movq %rdi, %r14
    leaq Lwin_class(%rip), %rdi
    call IMG(0x10bbade)                 # objc_lookUpClass
    testq %rax, %rax
    je 9f
    movq %r14, %rdi
    movq %rax, %rsi
    call IMG(0x10bbb0e)                 # objc_opt_isKindOfClass
    testb %al, %al
    je 9f
    movups (%rbx), %xmm0
    movups 0x10(%rbx), %xmm1
    movups %xmm0, (%rsp)
    movups %xmm1, 0x10(%rsp)
    leaq 0x20(%rsp), %rdi
    movq %r14, %rsi
    movq IMG(0x3aeaf4a0)(%rip), %rdx    # contentRectForFrameRect:
    call IMG(0x10bbb02)                 # objc_msgSend_stret
    movss 0x40(%rsp), %xmm2
    movss Lwin_half(%rip), %xmm5
    movsd 0x30(%rsp), %xmm0
    call 1f
    movsd 0x10(%rbx), %xmm1
    subsd %xmm0, %xmm1
    movsd %xmm1, 0x10(%rbx)
    movsd 0x38(%rsp), %xmm0
    call 1f
    movsd 0x18(%rbx), %xmm1
    subsd %xmm0, %xmm1
    movsd %xmm1, 0x18(%rbx)
    addsd 0x8(%rbx), %xmm0
    movsd %xmm0, 0x8(%rbx)
9:
    addq $0x50, %rsp
    popq %r14
    popq %rbx
    popq %rbp
    ret

    # %xmm0 = content size -> what to take off: 0 when the size is good, too small,
    # or has no good size within 7 pt. Scale in %xmm2, 0.5 in %xmm5.
1:
    cvtsd2si %xmm0, %eax
    movl %eax, %ecx
    leal -7(%rax), %edx
2:
    cmpl $16, %ecx
    jl 4f
    cvtsi2ssl %ecx, %xmm3
    mulss %xmm2, %xmm3
    roundss $9, %xmm3, %xmm4
    subss %xmm4, %xmm3                  # fraction, exact
    xorps %xmm4, %xmm4
    ucomiss %xmm4, %xmm3
    je 3f
    ucomiss %xmm5, %xmm3
    jae 3f
    decl %ecx
    cmpl %edx, %ecx
    jge 2b
4:
    xorps %xmm0, %xmm0
    ret
3:
    cmpl %eax, %ecx
    je 4b
    cvtsi2sdl %ecx, %xmm1
    subsd %xmm1, %xmm0
    ret
    .p2align 2, 0xcc
Lwin_half:
    .long 0x3f000000
Lwin_class:
    .asciz "NativeWidgetMacNSWindow"
""")
