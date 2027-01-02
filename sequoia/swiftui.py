# SwiftUI: sharp text at fractional pixel positions. Tahoe pages Z30 and Z31 and the
# CGDrawingLayer factory patch. Pages Z16 and Z17 are left out, see the end.
#
# SwiftUI draws text and shapes into bitmaps of whole pixels, but at 1.5 the layers
# can start at half a pixel (a button label does), and the compositor then blurs the
# whole bitmap. CALayer.contentsAlignsToPixels makes it snap the contents to the pixel
# grid when it composites. Layout does not change. A layer that is on the grid looks
# the same.
#
# No image here has a selector reference for setContentsAlignsToPixels:, and the strings
# are more than 2 GB away. 0x8e694 is its distance from setOpaque: in the selector
# table of the 24H232 x86_64h cache (tests/test_swiftui.swift checks it).

lib("SwiftUI")

# CGDrawingView.init(options:), the only place that makes this CGDrawingLayer:
# objc_msgSend(layer, init). %rax = layer afterwards, the next instruction saves it.
patch("sui_view_init", at=0xcd841f, orig="e8 f8 38 2f 00", group="sui_align", asm="""
    call CAVE(sui_view_layer)
""")

cave("sui_view_layer", group="sui_align", asm="""
    pushq %rbx
    call IMG(0xfcbd1c)                  # objc_msgSend, init
    movq %rax, %rbx
    movq %rax, %rdi
    movq IMG(0x301d8b90)(%rip), %rsi    # setOpaque:
    addq $0x8e694, %rsi                 # setContentsAlignsToPixels:
    movl $1, %edx
    call IMG(0xfcbd1c)
    movq %rbx, %rax
    popq %rbx
    ret
""")

lib("SwiftUICore")

# The drawing layer factory of CAHostingLayer (SwiftUI without a hosting view). Its
# CGDrawingLayer and RBDrawingLayer paths have met here. %r13 = layer; the site is
# objc_msgSend(layer, setAnchorPoint:) and the code after it reloads %rax and %rdx.
patch("sui_core_anchor", at=0xbe77d, orig="e8 3a 9c 91 00", group="sui_core_align", asm="""
    call CAVE(sui_core_layer)
""")

cave("sui_core_layer", group="sui_core_align", asm="""
    subq $8, %rsp
    call IMG(0x9d83bc)                  # objc_msgSend, setAnchorPoint:
    movq %r13, %rdi
    movq IMG(0x32a2e118)(%rip), %rsi    # setOpaque:
    addq $0x8e694, %rsi                 # setContentsAlignsToPixels:
    movl $1, %edx
    addq $8, %rsp
    jmp IMG(0x9d83bc)
""")

# Pages Z16 and Z17 (CGRect.roundCoordinatesToNearestOrUp at SwiftUICore+0x91f5f0 on a
# 1 pt grid) are not ported. Measured at 1.5 in never-ordered hosting views (ScrollView,
# grouped Form, List at three widths, 200 scroll steps):
#   - The relayout on every scroll step that they stop on Tahoe does not happen here,
#     and the view and layout counts are about the same with a 1 pt grid.
#   - What is there: a document view can be 1/3 pt wider than its clip view.
#   - The 1 pt grid does harm: of twelve lines one pixel high, three get height 0 and
#     the others become 1.5 pixels. Text would leave the pixel grid as well.
