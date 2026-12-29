; What a write to the MPU discards: an area of data moves at each turn, and the
; subroutine called there, translated by then, loses its execute permission at
; the end. Called once more it is MIP, and r18 is the 12 turns, not 13.
    .section ".text", text
    mov     0xC0AD, r8          ; E, RG, WG; read and execute, both modes
    mov     0xC09B, r9          ; read and write
    mov     0x20000000, r10
    mov     0x200000FC, r11
    ldsr    r0, 16, 5           ; area 0: this
    ldsr    r10, 20, 5
    ldsr    r11, 21, 5
    ldsr    r8, 22, 5
    mov     1, r12              ; area 1: the subroutine
    mov     0x20000100, r10
    mov     0x2000010C, r11
    ldsr    r12, 16, 5
    ldsr    r10, 20, 5
    ldsr    r11, 21, 5
    ldsr    r8, 22, 5
    mov     2, r13              ; area 2: all behind it
    mov     0x20000200, r10
    mov     0xFFFFFFFC, r11
    ldsr    r13, 16, 5
    ldsr    r10, 20, 5
    ldsr    r11, 21, 5
    ldsr    r8, 22, 5
    mov     3, r14              ; area 3: data
    ldsr    r14, 16, 5
    ldsr    r10, 20, 5
    ldsr    r9, 22, 5
    ldsr    r14, 0, 5           ; MPM.MPE, SVP
    mov     12, r17
turn:
    jarl    once, lp
    add     16, r10
    ldsr    r10, 21, 5          ; MPUA of area 3
    add     -1, r17
    bnz     turn
    ldsr    r12, 16, 5
    ldsr    r9, 22, 5           ; area 1: data
    jarl    once, lp
    halt
    .align  256
once:
    add     1, r18
    jmp     [lp]
