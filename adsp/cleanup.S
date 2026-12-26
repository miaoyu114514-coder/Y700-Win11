// Local ARM64 leaf for qcpil.sys 5392.1359.0.0, called instead of the
// single load at +8f0c. Return only the decision for the existing CBNZ.
// No write, no new outgoing call, no change to the PAS result or WDF state.
// Matches the caller's prologue at +8e00 (FP/LR, then saved X19/X20).
.text
.balign 4
.Lguard:
    ldr     w8, [x21, #0x10c]
    cbnz    w8, .Ldone
    // Match the image-relative error return site. Compare the low word
    // only: the saved link is signed. Never change the LR or its signature.
    ldr     w9, [sp, #8]
    adr     x10, .Lguard + (0x4a05c - 0x3b7b4)
    cmp     w9, w10
    b.ne    .Ldone
    ldr     w9, [sp, #16]
    tbz     w9, #31, .Ldone
    // Only this tablet's reserved ADSP region, never general host memory.
    ldr     x9, [x21, #0xe8]
    mov     w10, #0x9ee00000
    cmp     x9, x10
    b.ne    .Ldone
    ldr     w9, [x21, #0xf0]
    mov     w10, #0x03a80000
    cmp     w9, w10
    cset    w8, eq
.Ldone:
    ret
