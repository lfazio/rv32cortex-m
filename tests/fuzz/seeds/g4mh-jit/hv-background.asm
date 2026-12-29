; A channel of another guest's, above EIBG.BGPR: the host is told of it by
; BGEIINT, at EBASE + 0D0H, while the guest that runs has its own open.
    .section ".text", text
    mov     1, r11
    ldsr    r11, 16, 1          ; HVCFG.HVE
    mov     0xFFFC0000, r10
    st.w    r11, 0x2F0[r10]     ; IHVCFG.IHVE
    mov     0x8500, r12
    st.w    r12, 0x110[r10]     ; EIBD4: guest 5
    mov     8, r12
    st.w    r12, 0x280[r10]     ; EIBG: priorities 0 to 7
    mov     0x1003, r13
    st.h    r13, 8[r10]         ; EIC4: EIRF, EIP 3
    mov     0x20000200, r14
    ldsr    r14, 3, 1           ; EBASE
    mov     0x8020, r12
    ldsr    r12, 5, 0           ; PSW: EBV, ID
    mov     0x80000300, r15
    ldsr    r15, 18, 0          ; EIPSWH: guest 3
    mov     0x03F08020, r12
    ldsr    r12, 5, 9           ; GMPSW: EIMASK open to every priority
    mov     0x8000, r12
    ldsr    r12, 1, 0           ; EIPSW: the host open for as long
    mov     0x20000100, r16
    ldsr    r16, 0, 0
    eiret
    .align  256
    mov     6, r17
turn:
    add     1, r18
    cmp     3, r17
    bnz     closed
    ei
closed:
    add     -1, r17
    bnz     turn
    halt
    .align  512
    halt
    .align  16
    halt
    .align  16
    halt
    .align  16
    halt
    .align  16
    halt
    .align  16
    halt
    .align  16
    halt
    .align  16
    halt
    .align  16
    halt
    .align  16
    halt
    .align  16
    halt
    .align  16
    halt
    .align  16
    halt
    .align  16
    stsr    18, r24, 0          ; +0D0H: whose, and which
    stsr    13, r25, 0
    halt
