; A host that runs a guest, which calls it three times with a loop between
; two calls: HVTRAP taken at EBASE + 020H, and EIRET back behind it.
    .section ".text", text
    mov     1, r11
    ldsr    r11, 16, 1          ; HVCFG.HVE: the host's mode
    mov     0x20000200, r10
    ldsr    r10, 3, 1           ; EBASE
    ldsr    r10, 19, 9          ; GMEBASE: the same table
    stsr    5, r12, 0
    mov     0x8000, r13
    or      r13, r12
    ldsr    r12, 5, 0           ; PSW.EBV
    mov     0x80000300, r14
    ldsr    r14, 18, 0          ; EIPSWH: guest 3
    mov     0x8020, r15
    ldsr    r15, 1, 0           ; EIPSW: EBV, ID
    mov     0x20000100, r16
    ldsr    r16, 0, 0           ; EIPC
    mov     0x80002800, r20
    mov     0, r22
    eiret
    .align  256
guest:
    mov     8, r17
turn:
    add     1, r18
    st.w    r18, 0[r20]
    ld.w    0[r20], r19
    add     r19, r21
    add     -1, r17
    bnz     turn
    hvtrap  5
    br      guest
    .align  512
table:
    halt
    .align  32
    add     1, r22              ; +020H: HVTRAP's
    cmp     3, r22
    bz      over
    eiret
over:
    halt
