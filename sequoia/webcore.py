# WebCore (Safari 18.6, in the shared cache): 1 px seams between page tiles.
# Tahoe page Z21.
lib("WebCore")

# A page is cut into tiles of 512x512 pt. When 512 * scale is not whole (1.2, 1.333,
# 1.429, 1.6) a tile has to be stored in a whole number of pixels: its last row and
# column are covered only in part, and a line can show between the tiles (seen at 1.333
# with tests/test_webcore.m). So use the largest size from 505 to 512 that is whole in
# pixels. At 1, 1.125, 1.25, 1.5, 1.75 and 2 that is 512, the value
# WebCore has already, so nothing changes at those scales.
#
# Differences from Tahoe:
#   - Only a size of 512, the default. Other sizes are the width or height of the
#     whole page (TileController::computeTileSize): one tile, no seam. Making that
#     smaller would add a second column 1 pt wide. A page that is 511 or 512 pt on an
#     axis that does not scroll looks like the default and does get that column.
#   - Uses the device scale alone (TileController+0x24). TileGrid+0xb8 is the pinch
#     zoom, and the container layer is scaled by its inverse, so a tile has
#     size * device scale pixels at any zoom.
#   - Allows 1/64 px of error, because the scales are not exact (0x3faaaaaa * 510).

# TileGrid::revalidateTiles(), after the only call of computeTileSize(). %rax = size
# (width low, height high), %rbx = this. The site sets %r14 = height. It is straight
# after a call, so all other caller saved registers and the flags are free.
patch("wc_tile_size", at=0x26eab10, orig="49 89 c6 49 c1 ee 20", group="wc_tiles", asm="""
    call CAVE(wc_tile_snap)
""")

cave("wc_tile_snap", group="wc_tiles", asm="""
    movq %rax, %r14
    shrq $0x20, %r14
    movq 0x18(%rbx), %rcx               # controller, tested before the call
    movss 0x24(%rcx), %xmm0             # device scale
    movl $512, %ecx
1:
    cvtsi2ssl %ecx, %xmm1
    mulss %xmm0, %xmm1
    roundss $8, %xmm1, %xmm2
    subss %xmm2, %xmm1
    andps Lwc_abs(%rip), %xmm1
    movss Lwc_error(%rip), %xmm2
    ucomiss %xmm1, %xmm2
    ja 2f
    decl %ecx
    cmpl $505, %ecx
    jge 1b
    movl $512, %ecx                     # no such size: as it was
2:
    # 505 to 511 come only from here, when WebCore keeps the size it has.
    leal -505(%rax), %edx
    cmpl $7, %edx
    ja 3f
    movl %ecx, %eax
    jmp 4f
3:
    movl %eax, %eax
4:
    leal -505(%r14), %edx
    cmpl $7, %edx
    ja 5f
    movl %ecx, %r14d
5:
    movq %r14, %rdx
    shlq $0x20, %rdx
    orq %rdx, %rax
    ret
    .p2align 4, 0xcc
Lwc_abs:
    .long 0x7fffffff, 0x7fffffff, 0x7fffffff, 0x7fffffff
Lwc_error:
    .long 0x3c800000
""")
