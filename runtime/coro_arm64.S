/* ARM64 cooperative coroutine switcher for iOS/Darwin and AArch64 POSIX hosts.
 *
 *   void s4r_switch(void **save, void *next);
 *
 * Saves callee-saved registers (d8-d15, x19-x28, fp/x29, lr/x30) onto the
 * current stack (160 bytes = 20 uintptr_t slots, 16-byte aligned), stores SP
 * into *save, switches SP to next, restores callee-saved registers, and
 * returns to the restored lr.
 *
 * Initial frame layout in host_coro_new() (runtime/host_posix.c):
 *   sp = top - 20;
 *   top[-1] = (uintptr_t)coro_entry;   // restored into x30 (lr)
 *   top[-2] = 0;                       // restored into x29 (fp)
 */
#if defined(__aarch64__)
.text
.align 4
#ifdef __APPLE__
.globl _s4r_switch
_s4r_switch:
#else
.globl s4r_switch
s4r_switch:
#endif
    sub sp, sp, #160
    stp d8,  d9,  [sp, #0]
    stp d10, d11, [sp, #16]
    stp d12, d13, [sp, #32]
    stp d14, d15, [sp, #48]
    stp x19, x20, [sp, #64]
    stp x21, x22, [sp, #80]
    stp x23, x24, [sp, #96]
    stp x25, x26, [sp, #112]
    stp x27, x28, [sp, #128]
    stp x29, x30, [sp, #144]

    mov x9, sp
    str x9, [x0]
    mov sp, x1

    ldp d8,  d9,  [sp, #0]
    ldp d10, d11, [sp, #16]
    ldp d12, d13, [sp, #32]
    ldp d14, d15, [sp, #48]
    ldp x19, x20, [sp, #64]
    ldp x21, x22, [sp, #80]
    ldp x23, x24, [sp, #96]
    ldp x25, x26, [sp, #112]
    ldp x27, x28, [sp, #128]
    ldp x29, x30, [sp, #144]
    add sp, sp, #160
    ret
#endif
