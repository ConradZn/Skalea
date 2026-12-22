# CoreUI +0x2c4d5. Preserve original bytes [46,105).
# Lhalf is the existing pair of doubles at CoreUI +0x143ba0.
# Set the displacement at byte 196 relative to +0x2c59d.
.text
Lbase:
 movsd %xmm0,-120(%rbp)
 movaps 16(%rbp),%xmm0
 movaps 32(%rbp),%xmm1
 movaps %xmm0,(%rsp)
 movaps %xmm1,16(%rsp)
 jmp Lempty
Lcalls:
 .long 0x134355-0x2c4d5-(.-Lbase)
 .long 0x133ea4-0x2c4d5-(.-Lbase)
 .long 0x133fac-0x2c4d5-(.-Lbase)
 .long 0x4b95b-0x2c4d5-(.-Lbase)
 .float 36
 .space 46-(.-Lbase),0x90
Lempty:
 .space 59,0x90
Ldraw:
 movlhps %xmm1,%xmm0
 movaps %xmm0,16(%rsp)
 movddup -112(%rbp),%xmm2
 mulpd %xmm2,%xmm0
 movddup -120(%rbp),%xmm1
 divpd %xmm1,%xmm0
 movaps 32(%rbp),%xmm1
 leaq Lcalls(%rip),%rax
 movq %rbp,%rdx
 pushq $4
 popq %rcx
Lcheck:
 movslq (%rax),%rsi
 addq %rax,%rsi
 cmpq %rsi,8(%rdx)
 jne Lnormal
 movq (%rdx),%rdx
 addq $4,%rax
 loop Lcheck
 cvtss2sd (%rax),%xmm3
 ucomisd %xmm3,%xmm0
 jne Lnormal
 minpd %xmm1,%xmm0
 movaps %xmm0,16(%rsp)
Lnormal:
 subpd %xmm0,%xmm1
 mulpd Lhalf(%rip),%xmm1
 roundpd $9,%xmm1,%xmm0
 addpd 16(%rbp),%xmm0
 movaps %xmm0,(%rsp)
 .space 215-(.-Lbase),0x90
Lhalf:
