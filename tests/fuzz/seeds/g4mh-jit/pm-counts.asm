; Two counters over a loop, read in it: the instructions before each STSR,
; whose count translated code brings up to now.
    .section ".text", text
    mov     0x01001001, r10     ; HE, CND 10H, CEN: instructions
    ldsr    r10, 0, 14
    mov     0x01000001, r11     ; cycles
    ldsr    r11, 1, 14
    mov     20, r12
turn:
    add     r12, r13
    stsr    16, r14, 14
    add     r14, r15
    add     -1, r12
    bnz     turn
    ldsr    r0, 0, 14
    stsr    16, r16, 14
    stsr    17, r17, 14
    halt
