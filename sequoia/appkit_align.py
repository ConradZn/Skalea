# AppKit: images in buttons on fractional scales. Both patches are in place, no caves.
#
# What Tahoe pages Z22-Z29 and Z10 do is not ported; see the end of this file.
lib("AppKit")

# In place of Page Z24: -[_NSSimpleImageView positionFromAlignmentRectFrame], the image
# view inside NSButton. AppKit rounds the two edges of the frame to pixels separately.
# On a fractional scale the rect comes in off the pixel grid, edges end in .5 px and
# the conversions leave errors of 1e-15, so a 16 pt image (24 px at 1.5) gets a view of
# 23 px depending on where it is, and is squeezed into it. Round the origin as before,
# but the size on its own:
#   max = round((origin + size) * scale)  ->  round(round(origin * scale) + size * scale)
# This also applies at 1x and 2x, where it differs only for frames that are not on
# whole pixels.
# Same instructions in another order. Tahoe uses a scale of 1 here; at 1.5 that would
# put the image on half pixels.
# %xmm0 = scale, %xmm4 = origin, %xmm5 = size. Afterwards %xmm1, %xmm3 (constants),
# %xmm0 and -0xf0(%rbp) are as before, %xmm5 is the unrounded far corner in pixels and
# %xmm2 the origin in points. 0x89e37d jumps to the start of the range, nothing into it.
patch("image_view_size", at=0x89d307, group="ak_image_size", orig="""
    f2 0f 12 c0 66 0f 58 ec 66 0f 59 e0 66 0f 28 0d a5 a1 8e 00 66 0f 28 d4 66 0f 54 d1
    66 0f 28 1d 65 30 8f 00 66 0f 56 d3 66 0f 58 d4 66 0f 3a 09 d2 0b 66 0f 5e d0
    66 0f 29 95 10 ff ff ff 66 0f 59 e8""", asm="""
    movddup %xmm0, %xmm0
    mulpd %xmm0, %xmm5
    mulpd %xmm0, %xmm4
    movapd IMG(0x11874c0)(%rip), %xmm1      # sign bits
    movapd %xmm4, %xmm2
    andpd %xmm1, %xmm2
    movapd IMG(0x1190390)(%rip), %xmm3      # 0.5 less one bit
    orpd %xmm3, %xmm2
    addpd %xmm4, %xmm2
    roundpd $0xb, %xmm2, %xmm2
    addpd %xmm2, %xmm5
    divpd %xmm0, %xmm2
    movapd %xmm2, -0xf0(%rbp)
""")

# The Tahoe "clipped button" fix: -[NSButtonAppearanceBasedVisualProvider
# drawImage:withFrame:] with NSImageScaleNone clips to the frame when the image is
# larger. The image rect has been to pixels and back, so 16 pt can be
# 16.000000000000004; the image has also moved to whole pixels, so the clip then cuts
# off up to half a pixel on one side. Compare as floats. Seen at 1.125, 1.25, 1.333333,
# 1.6 and 1.75; at 1.5 no such size was found from 7 to 64 pt.
# -0x58(%rbp) = image size, 0x10(%r12) = frame size. Width too large goes to 0xdc5b0b,
# which wants the frame width in %xmm0. Height only goes to 0xdc5b1e, which loads the
# heights, compares them again and goes on to where the original went (0xdc5b30).
# %eax and %xmm2 are free: NSInsetRect was called just before, and both ways out reach
# a call without reading them.
patch("button_image_clip", at=0xdc5ae2, group="ak_image_clip", orig="""
    f2 0f 10 4d a8 f2 41 0f 10 44 24 10 66 0f 2e c8 77 17
    f2 0f 10 4d b0 f2 41 0f 10 44 24 18 66 0f 2e c8 77 2a""", asm="""
    movupd -0x58(%rbp), %xmm1
    cvtpd2ps %xmm1, %xmm1
    movupd 0x10(%r12), %xmm0
    cvtpd2ps %xmm0, %xmm2
    cmpltps %xmm1, %xmm2
    movmskps %xmm2, %eax
    testb $1, %al
    jne IMG(0xdc5b0b)
    testb $2, %al
    jne IMG(0xdc5b1e)
""")

# Not ported, measured on 15.8.2 in windows that were never ordered in, 1.5 not faked:
#   Z22, Z23, Z25 (NSTableView columns, NSTableCellView): the same code is here, in
#     0xc6cc5, 0xe5c31, 0xb40b9e, 0xb4139b and 0xb50700, but it puts columns and cells on
#     whole pixels and nothing loops. With Tahoe's 1 pt grid 35 of 90 columns are on half
#     pixels at 1.5 instead of none.
#   Z26: there is no NSCoordinateSpace. Controls ask the view, which is page Z5.
#   Z27: NSCellImageRectWithSize_centeredInRect_scaling_flipped, 0xa2649. Same as the
#     tables: it rounds to pixels, 1 pt would be half pixels.
#   Z28: 0xdbd4a1 gives ceil(0.5 * scale) / scale, one whole pixel. Right as it is.
#   Z29: there is no cellSizeForBounds:coordinateSpace:compressionOptions: and no
#     rounding of the size to 1/scale. intrinsicContentSize is whole at 1.125 and 1.5.
#   Z10: 0xdd317e rounds all four edges down before it compares, so the 247.000014 pt of
#     Tahoe matches. It controls the title bar separator; NSScrollPocket is not here.
#   Progress indicator: 0xfc0790 gives 48x48 px for 32 pt and 24x24 for 16 pt at 1.5.
