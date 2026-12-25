.text
.globl _skalea_cave_start
.globl _skalea_cave_end

_skalea_cave_start:
    pushq   %rbx
    pushq   %rdx
    pushq   %rsi
    pushq   %rdi
    pushq   %r8
    pushq   %r9
    pushq   %r10

    /* r8d = orig_count = *(int32_t*)(rbp - 0x1fc) */
    movl    -0x1fc(%rbp), %r8d
    testl   %r8d, %r8d
    jle     L_done

    /* Scan base 1x modes [0 .. orig_count-1] in %rcx (0x68 bytes each)
     * Prefer first mode with pixelWidth >= 1280 and (flags & 0x02000000) native flag.
     * Fallback: first mode with pixelWidth >= 1280. */
    movq    %rcx, %rbx
    xorq    %r9, %r9
    xorq    %r10, %r10
    movl    %r8d, %edx
L_scan:
    cmpl    $1280, 0x04(%rbx)
    jb      L_scan_next
    testq   %r10, %r10
    cmoveq  %rbx, %r10
    testl   $0x02000000, 0x14(%rbx)
    je      L_scan_next
    movq    %rbx, %r9
    jmp     L_found
L_scan_next:
    addq    $0x68, %rbx
    decl    %edx
    jne     L_scan
    movq    %r10, %r9
L_found:
    testq   %r9, %r9
    je      L_done

    /* Append 9 fractional native-pixel HiDPI modes starting at modes[r15d] */
    leaq    L_scales(%rip), %r10
    movl    $9, %r8d
L_inject:
    movslq  %r15d, %rdx
    imulq   $0x68, %rdx, %rdx
    leaq    (%rcx,%rdx), %rdi
    movq    %r9, %rsi
    movq    %rdi, %rbx
    pushq   %rcx
    movl    $0x68, %ecx
    cld
    rep     movsb
    popq    %rcx

    /* Clear bit 31 (unavailable), bit 25 (native), bit 2 (default); set bits 0|1 (valid|safe) */
    movl    0x14(%rbx), %edx
    andl    $0x7dfffffb, %edx
    orl     $0x00000003, %edx
    movl    %edx, 0x14(%rbx)
    movb    $0x0, 0x28(%rbx)

    /* Write fractional float scale at +0x2c */
    movl    (%r10), %edx
    movl    %edx, 0x2c(%rbx)

    addq    $4, %r10
    incl    %r15d
    decl    %r8d
    jne     L_inject

L_done:
    popq    %r10
    popq    %r9
    popq    %r8
    popq    %rdi
    popq    %rsi
    popq    %rdx
    popq    %rbx

    /* Displaced instructions from CoreDisplay::build_mode_list_if_needed +0x0df */
    movq    %rcx, 0x188(%rax)
    movl    %r15d, 0x184(%rax)
    retq

.p2align 2
L_scales:
    .long   0x3f900000  /* 1.125f      -> 1707x960  @ 1920x1080 */
    .long   0x3f999999  /* 1.200f -1u  -> 1600x900  @ 1920x1080 (ceil <= 1920x1080) */
    .long   0x3fa00000  /* 1.250f      -> 1536x864  @ 1920x1080 */
    .long   0x3faaaaaa  /* 1.333f -1u  -> 1440x810  @ 1920x1080 (ceil <= 1920x1080) */
    .long   0x3fb6db6d  /* 1.429f -1u  -> 1344x756  @ 1920x1080 (ceil <= 1920x1080) */
    .long   0x3fc00000  /* 1.500f      -> 1280x720  @ 1920x1080 */
    .long   0x3fcccccc  /* 1.600f -1u  -> 1200x675  @ 1920x1080 (ceil <= 1920x1080) */
    .long   0x3fe00000  /* 1.750f      -> 1097x617  @ 1920x1080 */
    .long   0x3ff00000  /* 1.875f      -> 1024x576  @ 1920x1080, 1600x1067 @ 3000x2000 */
_skalea_cave_end:
