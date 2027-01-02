# MonitorPanel, macOS 15.8.2 (24H232). Loaded by DisplaysExt.appex, the
# System Settings > Displays extension.
lib("MonitorPanel")

# ---- mp_hidpi: Tahoe page Z20 ---------------------------------------------
# -[MPDisplayMode isHiDPI] is scale == 2 || [self isRetina], and isRetina wants
# scale > 1.1 and at least 146 dpi both ways. Below 146 dpi the fractional modes
# lose their "(HiDPI)" label and look the same as the 1x modes of that size.
# Return scale > 1 instead. %rdi = self; %rbp is already pushed.
patch("mp_is_hidpi", at=0x2008, orig="f3 0f 10 87 e0 00 00 00 0f 2e 05 ad 5f 01 00 75 09",
      group="mp_hidpi", asm="""
    xorl %eax, %eax
    cmpl $0x3f800000, 0xe0(%rdi)    # positive float, so the integer order is the same
    setg %al
    popq %rbp
    retq
""")

# ---- mp_tiles: Tahoe page Z19 ---------------------------------------------
# -[MPDisplay determineTrimmedModeList], after _hqModesForChiclets (0xef) has its
# final value. DisplaysExt shows tiles when
#   isBuiltInRetina, which is _isBuiltIn (0xee) && _isHiDPI (0xec), or
#   is4K (0xf5) and modesOfType:0 holds 4 or 5 modes, where 1x ones are native.
# Both come from the default mode, which is 1x here, so a panel with enough HiDPI
# modes for tiles still gets the plain list. Set the flag of the display's kind.
#
# Unlike Tahoe's, this runs before addMatchingModesToTrimmed is decided. An
# external display must skip that (is4K && hqModesForChiclets does), or the modes
# of a second refresh rate push the count past 5. refreshModes sets both flags
# again from the default mode when it finds one; without one the set flag stays,
# which only affects the tiles and labels.
#
# As on a real Retina panel, _isHiDPI also names the display "Built-in Retina
# Display" and drops "(HiDPI)" from the labels. In "Show all resolutions" a 1x mode
# then shares one entry with the HiDPI mode of its size, and the HiDPI one wins.
#
# Not ported: the lower minimum of 3 tiles and the kept flag with 1x modes of other
# sizes (they would drop refresh rates on 4K displays with 3 sizes), and the fifth
# tile with the made-up default mode. The tiles do not need them on this panel.
#
# %r15 = self. %rax is dead on both paths. The original falls through unless
# is4K && hqModesForChiclets, and nothing jumps into the middle.
patch("mp_promote", at=0x351b,
      orig="41 80 bf f5 00 00 00 00 74 0a 41 80 bf ef 00 00 00 00 75 2a",
      group="mp_tiles", asm="""
    call CAVE(mp_promote_flags)
    jne IMG(0x3559)
""")

# Returns with ZF clear when is4K && hqModesForChiclets. All flags are 0 or 1.
cave("mp_promote_flags", group="mp_tiles", asm="""
    cmpb $0, 0xef(%r15)
    je 2f
    cmpb $0, 0xec(%r15)         # a HiDPI default mode: leave it alone
    jne 2f
    cmpb $0, 0xee(%r15)
    je 1f
    movb $1, 0xec(%r15)
    jmp 2f
1:
    movb $1, 0xf5(%r15)
2:
    movb 0xf5(%r15), %al
    testb %al, 0xef(%r15)
    ret
""")
