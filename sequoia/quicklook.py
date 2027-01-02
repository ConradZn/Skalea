# Z11: -[QLThumbnailGenerationRequest initWithSize:scale:representationTypes:]
# Skips the integer-pixel clamp that resets a fractional scale (je -> jmp).
lib("QuickLookThumbnailing")
patch("thumb_scale", at=0x4f27, orig="0f 84 aa 00 00 00", group="ql_thumb", asm="""
    .byte 0xe9, 0xab, 0x00, 0x00, 0x00
    nop
""")
