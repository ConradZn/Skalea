# QuartzCore (CA::OGL renderer) at fractional device scales: work that Apple skips only when
# the device scale is an integer. Needs the qc_scale group of quartzcore.py (renderer layout,
# scale_shape, needs_scale). Integer scales keep Apple's results.
lib("QuartzCore")

# Tahoe's page Z12, render_contents_background: take the shape that a layer's opaque sublayers
# cover (LayerNode + 0xe8, in points) out of the clip before the layer's own background and
# contents are drawn. Apple skips that when integer_scale == 0, so they are drawn in full behind
# the sublayers. Opaque siblings do not count. r15d = integer_scale.
patch("bg_cull_enable", at=0xa70c8, group="qc_bg_cull", orig="45 85 ff 0f 84 c4 01 00 00", asm="""
    nop
""")

# Same: points to pixels, shrunk by 2 px so that partly covered edge pixels are still drawn.
# r9 = renderer, r13 = shape. Out: rbx = renderer, r13 = new reference (released at 0xa71f8).
patch("bg_cull_shape", at=0xa7130, group="qc_bg_cull", orig="41 8b b1 d8 00 00 00 41 8b 91 dc 00 00 00 4c 89 ef 4c 89 cb e8 b5 36 21 00 4c 8d b5 48 fd ff ff 49 89 06 4c 89 f7 44 89 fe 44 89 fa e8 c4 38 21 00 41 0f b7 44 24 3c 0f b7 55 cc 4d 8b 2e", asm="""
    movq %r9, %rbx
    movq %r13, %rdi
    movq %r9, %rsi
    movl $-2, %edx
    callq CAVE(scale_shape)
    movq %rax, %r13
    movzwl 0x3c(%r12), %eax
    movzwl -0x34(%rbp), %edx
""")

# Not ported, see README: Tahoe's pages Z13 (set_surface finish -> flush, here the je at 0x5b546),
# Z15 (prepare_layer edge test, here 0x1385ec) and Z18 (blur_surface thresholds, here the loads at
# 0x129ca0 and 0x129e83). The code is the same as Tahoe's, but it is not a cost of fractional scales
# on Sequoia, or patching it changes pixels. tests/test_quartzcore_perf.m measures them.
