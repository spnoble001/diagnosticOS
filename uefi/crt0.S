/* Self-contained UEFI x86-64 entry with strict MS x64 ABI preservation.
 * The 4096-byte PE32+ header in .header is stamped post-link by tools/mkpe.py
 * from the resolved ELF64 layout so ld -pie never sees R_X86_64_32 relocations.
 */

.section .header, "a"
.global _image_base
_image_base:
    .fill 0x1000, 1, 0

.section .reloc, "a"
    .long 0                             /* PageRVA */
    .long 12                            /* BlockSize */
    .short 0, 0                         /* IMAGE_REL_BASED_ABSOLUTE padding */

/* Ensure RW .data is always present and non-empty in the linked ELF64. */
.section .data, "aw"
    .quad 0x444941474F533132

.section .text.start, "ax"
.global _start
_start:
    /* MS x64 UEFI ABI:
     *   Args: %rcx = ImageHandle, %rdx = SystemTable
     *   Non-volatile (callee-saved): %rbx, %rbp, %rdi, %rsi, %r12-%r15
     *   Entry %rsp % 16 == 8. Push 4 regs (32B) + sub $40 -> %rsp % 16 == 0
     *   with 32 bytes of shadow space for calling efi_main.
     */
    push %rbx
    push %rsi
    push %rdi
    push %r12
    sub $40, %rsp

    mov %rcx, %rbx
    mov %rdx, %r12

    /* Apply ELF R_X86_64_RELATIVE relocations into RW .data relative to load base. */
    lea _image_base(%rip), %r8
    lea __rela_start(%rip), %rsi
    lea __rela_end(%rip), %rdi
1:
    cmp %rdi, %rsi
    jae 2f
    cmpl $8, 8(%rsi)                    /* R_X86_64_RELATIVE == 8 */
    jne 3f
    mov (%rsi), %rax                    /* r_offset */
    mov 16(%rsi), %r9                   /* r_addend */
    add %r8, %r9
    mov %r9, (%r8, %rax)
3:
    add $24, %rsi
    jmp 1b
2:
    /* Zero .bss explicitly (cld guarantees forward direction). */
    cld
    lea __bss_start(%rip), %rdi
    lea __bss_end(%rip), %rcx
    sub %rdi, %rcx
    xor %eax, %eax
    rep stosb

    mov %rbx, %rcx
    mov %r12, %rdx
    call efi_main

    add $40, %rsp
    pop %r12
    pop %rdi
    pop %rsi
    pop %rbx
    ret
