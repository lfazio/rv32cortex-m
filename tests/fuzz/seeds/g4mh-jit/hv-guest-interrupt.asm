; A channel bound to a guest, requested by the host and taken by the guest
; in a loop of its, at GMEBASE; the handler ends with EIRET.
    .section ".text", text
    mov     1, r11
    ldsr    r11, 16, 1          ; HVCFG.HVE
    mov     0xFFFC0000, r10     ; INTC1, this PE
    st.w    r11, 0x2F0[r10]     ; IHVCFG.IHVE
    mov     0x8300, r12
    st.w    r12, 0x10C[r10]     ; EIBD3: guest 3
    mov     0x1002, r13
    st.h    r13, 6[r10]         ; EIC3: EIRF, EIP 2, unmasked
    mov     0x20000200, r14
    ldsr    r14, 19, 9          ; GMEBASE
    mov     0x80000300, r15
    ldsr    r15, 18, 0          ; EIPSWH: guest 3
    ldsr    r0, 1, 0            ; EIPSW
    mov     0x03F08020, r12
    ldsr    r12, 5, 9           ; GMPSW: EIMASK open to every priority
    mov     0x20000100, r16
    ldsr    r16, 0, 0           ; EIPC
    mov     0x80002800, r20
    eiret
    .align  256
    mov     12, r17
turn:
    add     1, r18
    st.w    r18, 0[r20]
    cmp     6, r17
    bnz     closed
    ei                          ; taken here, GMPSW.ID being set till now
closed:
    add     -1, r17
    bnz     turn
    halt
    .align  512
table:
    halt
    .align  256
    add     1, r22              ; +100H: EIINT of priority 0
    eiret
    .align  32
    add     1, r23              ; +120H: 2
    eiret
