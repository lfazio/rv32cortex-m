; SPDX-License-Identifier: Apache-2.0
;
; hyper.handlers.asm - the two vector tables of hyper.c, the host's and its
; guests', and the change of one guest for another.
;
; The host's sends what a guest makes to _from_guest: HVTRAP (020H), a
; background interrupt (0D0H) and a protection violation (090H), which is at FE
; level and has its own three registers. Anything else goes to the same slot of
; crt0's table, which reports it and halts. The guests' table handles an
; interrupt and a violation of the guest's own entries, and gives the rest to
; the host by HVTRAP 31, a cause it does not know and prints.
;
; Linked after the C by scripts/g4mh-build-guest.sh. .text is aligned to 512 by
; the tables, EBASE ignoring the low nine bits.

	.section .text, text
	.extern _entry
	.extern _g_running
	.extern _hyper_trap
	.extern __gp_data
	.public _hyper_vectors
	.public _guest_vectors
	.public _hyper_enter
	.public _hyper_save
	.public _refused_store

	.align 512
_hyper_vectors:
	jr   _entry
	.align 16
	jr   _entry + 0x010         ; SYSERR
	.align 16
	jr   _from_guest_ei         ; +020H: HVTRAP
	.align 16
	jr   _entry + 0x030
	.align 16
	jr   _entry + 0x040
	.align 16
	jr   _entry + 0x050
	.align 16
	jr   _entry + 0x060
	.align 16
	jr   _entry + 0x070
	.align 16
	jr   _entry + 0x080
	.align 16
	jr   _from_guest_fe         ; +090H: MIP, MDP
	.align 16
	jr   _entry + 0x0A0
	.align 16
	jr   _entry + 0x0B0
	.align 16
	jr   _entry + 0x0C0
	.align 16
	jr   _from_guest_ei         ; +0D0H: BGEIINT
	.align 16
	jr   _entry + 0x0E0
	.align 16
	jr   _entry + 0x0F0
	.align 16
	jr   _entry + 0x100
	.align 16
	jr   _entry + 0x110
	.align 16
	jr   _entry + 0x120
	.align 16
	jr   _entry + 0x130

	.align 512
_guest_vectors:
	hvtrap 31
	.align 16
	hvtrap 31                   ; +010H
	.align 16
	hvtrap 31
	.align 16
	hvtrap 31
	.align 16
	hvtrap 31
	.align 16
	hvtrap 31
	.align 16
	hvtrap 31                   ; +060H: RIE
	.align 16
	hvtrap 31
	.align 16
	hvtrap 31
	.align 16
	jr   _guest_mdp             ; +090H
	.align 16
	hvtrap 31                   ; +0A0H: PIE
	.align 16
	hvtrap 31
	.align 16
	hvtrap 31
	.align 16
	hvtrap 31
	.align 16
	hvtrap 31
	.align 16
	hvtrap 31
	.align 16
	hvtrap 31                   ; +100H: priority 0
	.align 16
	hvtrap 31
	.align 16
	hvtrap 31
	.align 16
	jr   _guest_interrupt       ; +130H: priority 3
	.align 16

; Which guest it is, a guest asks the host's HVSB: where its area is.
_guest_interrupt:
	add  -8, sp
	st.w r6, 0x00000000[sp]
	st.w r7, 0x00000004[sp]
	stsr 20, r6, 1
	ld.w 0x00000000[r6], r7
	add  1, r7
	st.w r7, 0x00000000[r6]
	ld.w 0x00000000[sp], r6
	ld.w 0x00000004[sp], r7
	add  8, sp
	eiret

; Over the store, if it is refused_store's; it is another's fault if not.
_guest_mdp:
	add  -8, sp
	st.w r6, 0x00000000[sp]
	st.w r7, 0x00000004[sp]
	stsr 2,  r6, 0              ; FEPC
	mov  #_refused_store, r7
	cmp  r6, r7
	bne  _guest_lost
	add  4, r6
	ldsr r6, 2, 0
	stsr 20, r6, 1              ; HVSB
	stsr 14, r7, 0              ; FEIC
	st.w r7, 0x00000008[r6]
	ld.w 0x00000004[r6], r7
	add  1, r7
	st.w r7, 0x00000004[r6]
	ld.w 0x00000000[sp], r6
	ld.w 0x00000004[sp], r7
	add  8, sp
	feret
_guest_lost:
	hvtrap 31

; void refused_store(volatile unsigned *at, unsigned v): four bytes long.
_refused_store:
	st.w r7, 0x00000000[r6]
	jmp  [r31]

; The host's registers for what the interrupted program had: EIWR and FEWR.
_from_guest_fe:
	ldsr r30, 29, 0             ; FEWR
	mov  #_g_running, r30
	ld.w 0x00000000[r30], r30
	st.w r1, 0x00000004[r30]
	st.w r6, 0x00000018[r30]
	stsr 29, r1, 0
	st.w r1, 0x00000078[r30]
	stsr 2,  r1, 0              ; FEPC
	st.w r1, 0x00000080[r30]
	stsr 19, r1, 0              ; FEPSWH
	st.w r1, 0x00000084[r30]
	stsr 14, r1, 0              ; FEIC
	br   _from_guest
_from_guest_ei:
	ldsr r30, 28, 0             ; EIWR
	mov  #_g_running, r30
	ld.w 0x00000000[r30], r30
	st.w r1, 0x00000004[r30]
	st.w r6, 0x00000018[r30]
	stsr 28, r1, 0
	st.w r1, 0x00000078[r30]
	stsr 0,  r1, 0              ; EIPC
	st.w r1, 0x00000080[r30]
	stsr 18, r1, 0              ; EIPSWH
	st.w r1, 0x00000084[r30]
	stsr 13, r1, 0              ; EIIC
; r30 is the context, r1 the cause.
_from_guest:
	st.w r2, 0x00000008[r30]
	st.w r3, 0x0000000C[r30]
	st.w r4, 0x00000010[r30]
	st.w r5, 0x00000014[r30]
	st.w r7, 0x0000001C[r30]
	st.w r8, 0x00000020[r30]
	st.w r9, 0x00000024[r30]
	st.w r10, 0x00000028[r30]
	st.w r11, 0x0000002C[r30]
	st.w r12, 0x00000030[r30]
	st.w r13, 0x00000034[r30]
	st.w r14, 0x00000038[r30]
	st.w r15, 0x0000003C[r30]
	st.w r16, 0x00000040[r30]
	st.w r17, 0x00000044[r30]
	st.w r18, 0x00000048[r30]
	st.w r19, 0x0000004C[r30]
	st.w r20, 0x00000050[r30]
	st.w r21, 0x00000054[r30]
	st.w r22, 0x00000058[r30]
	st.w r23, 0x0000005C[r30]
	st.w r24, 0x00000060[r30]
	st.w r25, 0x00000064[r30]
	st.w r26, 0x00000068[r30]
	st.w r27, 0x0000006C[r30]
	st.w r28, 0x00000070[r30]
	st.w r29, 0x00000074[r30]
	st.w r31, 0x0000007C[r30]
	mov  r30, r6
	jarl _hyper_save, r31
	mov  #_g_host_sp, r7
	ld.w 0x00000000[r7], sp
	mov  #__gp_data, gp
	mov  r1, r7
	jarl _hyper_trap, r31
	mov  #_g_running, r7
	st.w r10, 0x00000000[r7]
	mov  r10, r6
	br   _resume

; void hyper_enter(struct context *c): the host's stack is where it is now.
_hyper_enter:
	mov  #_g_host_sp, r7
	st.w sp, 0x00000000[r7]
_resume:
	mov  r6, r30
	addi 0xB8, r30, r7
	ldm.gsr [r7]
	addi 0x88, r30, r7
	ldm.mp [r7], e0-e3
	ld.w 0x00000080[r30], r7
	ldsr r7, 0, 0               ; EIPC
	ld.w 0x00000084[r30], r7
	ldsr r7, 18, 0              ; EIPSWH
	mov  0x8000, r7
	ldsr r7, 1, 0               ; EIPSW: the host open while a guest runs
	ld.w 0x00000004[r30], r1
	ld.w 0x00000008[r30], r2
	ld.w 0x0000000C[r30], r3
	ld.w 0x00000010[r30], r4
	ld.w 0x00000014[r30], r5
	ld.w 0x00000018[r30], r6
	ld.w 0x0000001C[r30], r7
	ld.w 0x00000020[r30], r8
	ld.w 0x00000024[r30], r9
	ld.w 0x00000028[r30], r10
	ld.w 0x0000002C[r30], r11
	ld.w 0x00000030[r30], r12
	ld.w 0x00000034[r30], r13
	ld.w 0x00000038[r30], r14
	ld.w 0x0000003C[r30], r15
	ld.w 0x00000040[r30], r16
	ld.w 0x00000044[r30], r17
	ld.w 0x00000048[r30], r18
	ld.w 0x0000004C[r30], r19
	ld.w 0x00000050[r30], r20
	ld.w 0x00000054[r30], r21
	ld.w 0x00000058[r30], r22
	ld.w 0x0000005C[r30], r23
	ld.w 0x00000060[r30], r24
	ld.w 0x00000064[r30], r25
	ld.w 0x00000068[r30], r26
	ld.w 0x0000006C[r30], r27
	ld.w 0x00000070[r30], r28
	ld.w 0x00000074[r30], r29
	ld.w 0x0000007C[r30], r31
	ld.w 0x00000078[r30], r30
	eiret

; void hyper_save(struct context *c): the guest's own system registers, and
; the entries it has of the MPU.
_hyper_save:
	addi 0xB8, r6, r7
	stm.gsr [r7]
	addi 0x88, r6, r7
	stm.mp e0-e3, [r7]
	jmp  [r31]

	.section .data, data
	.align 4
_g_host_sp:
	.dw  0
