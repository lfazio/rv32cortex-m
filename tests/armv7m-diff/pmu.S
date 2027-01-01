/* SPDX-License-Identifier: Apache-2.0 */
/*
 * pmu.S - what pmu.c has counted: short sequences, each copied between the store
 * that starts the counters and the one that stops them.
 *
 * r0 to r9 all hold the middle of a buffer, r10 is 1, r11 is 0 and r12 is PMU_CTRL.
 * A sequence has 14 halfwords at most, begins where the pc is a multiple of 4 and
 * may leave anything in any of those registers.
 */
    .syntax unified
    .thumb

    .macro Q code:req
    .pushsection .rodata.pmu_q, "a"
    .word   901f, 902f, 903f
    .popsection
    .pushsection .rodata.pmu_n, "a"
903:
    .asciz  "\code"
    .popsection
    .p2align 2
901:
    \code
902:
    .endm

    .section .rodata.pmu_q, "a"
    .p2align 2
    .global pmu_questions
pmu_questions:

    .text
    .p2align 2

    /* ---- moves, loads and stores ---- */
    Q "nop"
    Q "adds r4,#1;adds r4,#1;adds r4,#1"
    Q "ldr r4,[r3]"
    Q "ldrd r4,r5,[r3]"
    Q "ldm r3,{r4-r7}"
    Q "ldm.w r3,{r4-r7}"
    Q "ldmdb r3,{r4,r5}"
    Q "ldr.w r4,[r3,#1]"
    Q "ldrh.w r4,[r3,#1]"
    Q "ldrsh.w r4,[r3,#3]"
    Q "ldrsb.w r4,[r3,#3]"
    Q "ldrt r4,[r3]"
    Q "ldr r4,[pc,#4];nop;nop;nop"
    Q "str r4,[r3]"
    Q "strb r4,[r3]"
    Q "strd r4,r5,[r3,#4]"
    Q "stm r3!,{r4-r7}"
    Q "str.w r4,[r3,#1]"
    Q "strh.w r4,[r3,#3]"
    Q "push {r4};pop {r4}"
    Q "push {lr};pop.w {lr}"
    Q "ldrex r4,[r3];strex r5,r4,[r3]"
    Q "clrex;strex r5,r4,[r3]"
    Q "clrex;strexb r5,r4,[r3]"
    Q "clrex;stlexh r5,r4,[r3]"
    Q "ldrexb r4,[r3];strexb r5,r4,[r3]"
    Q "ldaex r4,[r3];stlex r5,r4,[r3]"
    Q "ldrexb r4,[r3];clrex"
    Q "stlb r4,[r3];ldah r4,[r3]"
    Q "lda r4,[r3]"
    Q "stl r4,[r3]"
    Q "pld [r3]"
    Q "pli [r3]"
    Q "tt r4,r3"
    Q "vldr s0,[r3]"
    Q "vldr d0,[r3]"
    Q "vldr.16 s0,[r3]"
    Q "vldm r3,{d0-d3}"
    Q "vstr s0,[r3]"
    Q "vpush {s0};vpop {s0}"
    Q "vstr vpr,[r3]"
    Q "vldr vpr,[r3]"

    /* ---- an address made of two, where it lies, and by which register ---- */
    Q "movs r5,#1;ldr r4,[r3,r5]"
    Q "movs r5,#1;str r4,[r3,r5]"
    Q "movs r5,#1;ldrh r4,[r3,r5]"
    Q "movs r5,#1;ldrsh r4,[r3,r5]"
    Q "movs r5,#1;strh r4,[r3,r5]"
    Q "movs r5,#1;ldrb r4,[r3,r5]"
    Q "movs r5,#1;ldrsb r4,[r3,r5]"
    Q "movs r5,#1;strb r4,[r3,r5]"
    Q "movs r5,#2;ldr r4,[r3,r5]"
    Q "movs r5,#2;str r4,[r5,r3]"
    Q "movs r5,#2;ldrh r4,[r3,r5]"
    Q "movs r5,#2;ldrsh r4,[r5,r3]"
    Q "movs r5,#2;strh r4,[r3,r5]"
    Q "movs r5,#1;adds r3,#1;ldrh r4,[r3,r5]"
    Q "movs r5,#1;adds r3,#1;ldr r4,[r3,r5]"
    Q "movs r5,#1;subs r3,#1;ldr r4,[r3,r5]"
    Q "adds r3,#1;ldr r4,[r3,#4]"
    Q "adds r3,#1;str r5,[r3]"
    Q "adds r3,#2;ldr r5,[r3,#4]"
    Q "adds r3,#1;ldrh r4,[r3,#2]"
    Q "adds r3,#1;strh r5,[r3]"
    Q "adds r3,#2;ldrh r5,[r3,#2]"
    Q "adds r3,#1;ldrb r4,[r3,#3]"
    Q "adds r3,#1;strb r5,[r3]"
    Q "str r0,[r0]"
    Q "adds r7,#1;ldr r4,[r3]"
    Q "str r4,[sp,#-8]!;ldr r4,[sp];add sp,#8"
    Q "push {r0};pop {r0}"
    Q "push {r0,lr};pop {r0,r5}"
    Q "stmia r3!,{r0};subs r3,#4;ldmia r3!,{r0}"
    Q "ldr r0,1f;nop;.p2align 2;1:;nop;nop"
    Q "ldr.w r4,[r3,#-1]"
    Q "ldr.w r4,[r3,#1]!"
    Q "ldr.w r4,[r3],#1"
    Q "adds r3,#1;ldr.w r4,[r3],#3"
    Q "adds r3,#1;ldr.w r4,[r3,#-1]"
    Q "adds r3,#1;ldr.w r4,[r3,#1]!"
    Q "adds r3,#1;ldr.w r4,[r3,#-5]!"
    Q "adds r3,#1;ldr.w r4,[r3,#3]"
    Q "adds r3,#2;strh.w r4,[r3,#255]!"
    Q "ldrt r4,[r3,#1]"
    Q "adds r3,#1;ldrht r4,[r3,#1]"
    Q "movs r5,#1;ldr.w r4,[r3,r5]"
    Q "movs r5,#1;ldr.w r4,[r3,r5,lsl #1]"
    Q "movs r5,#1;ldr.w r4,[r3,r5,lsl #2]"
    Q "movs r5,#1;str.w r4,[r3,r5,lsl #3]"
    Q "movs r5,#1;ldrh.w r4,[r3,r5,lsl #1]"
    Q "movs r5,#1;ldrsh.w r4,[r3,r5]"
    Q "movs r5,#1;ldrb.w r4,[r3,r5]"
    Q "movs r5,#3;adds r3,#1;ldr.w r4,[r3,r5]"
    Q "adds r5,#1;ldr.w r4,[r5]"
    Q "ldr.w r4,[pc,#5];nop;nop;nop;nop"
    Q "nop;ldr.w r4,[pc,#4];nop;nop;nop;nop"
    Q "nop;ldr.w r4,[pc,#-2];nop"
    Q "ldrh.w r4,[pc,#3];nop;nop;nop"
    Q "nop;ldrh.w r4,[pc,#-2];nop"
    Q "ldrb.w r4,[pc,#3];nop;nop;nop"
    Q "strb.w r4,[r3,#3]"
    Q ".inst.w 0xF883F000"
    Q "ldrd r4,r5,[r3],#8"
    Q "ldm.w r3,{r0,r1}"
    Q "strd lr,r9,[r3,#508]"
    Q "ttt r4,r3"
    Q "vscclrm {s0,vpr}"

    /* ---- more of what a branch is ---- */
    Q "svc #1"
    Q "cbz r5,1f;nop;nop;1:;nop"
    Q "adr.w r5,1f+1;.short 0x4729;.p2align 2;1:;nop"
    Q "adr.w lr,1f+1;.short 0x4771;.p2align 2;1:;nop"
    Q "adr.w r5,1f+1;push {r0,r5};pop {r0,pc};.p2align 2;1:;nop"
    Q "cmp r4,r4;it ne;ldrne.w pc,[sp],#1"
    Q "cmp r4,r4;it mi;ldrmi r5,[r3]"
    Q "cmp r4,r4;it ge;ldrge r5,[r3]"
    Q "cmp r4,r4;it gt;strgt r5,[r3]"
    Q "cmp r4,r4;it le;strle r5,[r3]"
    Q "b 1f;2:;b 3f;1:;le 2b;3:;nop"
    Q "movs r4,#8;dlstp.32 lr,r4;1:;vadd.i32 q0,q1,q2;letp lr,1b"
    Q "movs r4,#16;dlstp.8 lr,r4;1:;vadd.i32 q0,q1,q2;letp lr,1b"
    Q "movs r4,#17;dlstp.8 lr,r4;1:;vadd.i32 q0,q1,q2;letp lr,1b"
    Q "movs r4,#9;dlstp.16 lr,r4;1:;vadd.i32 q0,q1,q2;letp lr,1b"
    Q ".inst.w 0xF3BF806F"
    Q ".inst.w 0xF3BF856F"
    Q "tbb [pc,r11];.short 1;nop"
    Q ".inst.w 0xE8DF050B;.short 1;nop"
    Q "sub sp,#8;ldr r4,[sp,#4];add sp,#8"
    Q "sub sp,#8;str r4,[sp,#4];add sp,#8"
    Q "stmdb sp!,{r0-r9,lr};ldmia.w sp!,{r0-r9,lr}"
    Q "stmdb sp!,{r0-r9};ldmia.w sp!,{r0-r9}"
    Q "stmdb r3!,{r4,lr};ldmia.w r3!,{r4,lr}"
    Q "ldr.w r4,[sp]"
    Q "ldr.w lr,[r3]"
    Q "str.w lr,[r3]"

    /* ---- and no access ---- */
    Q "mrs r4,control"
    Q "mrs r4,control;msr control,r4;isb"
    Q "mrs r4,psp;msr psp,r4"
    Q "mrs r4,msp;msr msp,r4"
    Q "mrs r4,ipsr;mrs r5,xpsr"
    Q "mrs r4,basepri;msr basepri,r4"
    Q "mrs r4,faultmask;msr faultmask,r4"
    Q "mrs r4,psplim;msr psplim,r4"
    Q "mrs r4,primask;msr primask,r4"
    Q "cpsid i;cpsie i"
    Q "clz r4,r5;rbit r4,r5"
    Q "ubfx r4,r5,#3,#4;bfi r4,r5,#3,#4"
    Q "mvn.w r4,#3;tst.w r4,#3"
    Q "movw r4,#3;movt r4,#3"
    Q "mul r4,r4,r4"
    Q "udiv r4,r4,r4"
    Q "smull r4,r5,r6,r7"
    Q "vadd.f32 s0,s0,s0"
    Q "vcmp.f32 s0,s0"
    Q "vmaxnm.f32 s0,s1,s2"
    Q "vmov r4,s0"
    Q "vmov s0,r4"
    Q "vmov r4,r5,d0"
    Q "vmov d0,r4,r5"
    Q "vmrs r4,vpr"
    Q "vmsr vpr,r11"
    Q "vmrs r4,fpscr"
    Q "mrs r4,apsr"
    Q "msr apsr_nzcvq,r4"
    Q "cpsie i"
    Q "isb"
    Q "dsb"
    Q "dmb"
    Q "sev;wfe"
    Q "yield"
    Q "sg"
    Q "clrm {r4,r5}"
    Q "csinc r4,r5,r6,eq"
    Q "sqrshr r4,r5"
    Q "lsll r4,r5,#3"
    Q "uqshll r4,r5,#3"

    /* ---- branches ---- */
    Q "b 1f;1:;nop"
    Q "b.w 1f;1:;nop"
    Q "cmp r4,r4;bne 1f;1:;nop"
    Q "cmp r4,r4;beq 1f;1:;nop"
    Q "cmp r4,r4;bne.w 1f;1:;nop"
    Q "cmp r4,r4;beq.w 1f;1:;nop"
    Q "cbnz r4,1f;nop;nop;1:;nop"
    Q "cbz r4,1f;nop;nop;1:;nop"
    Q "bl 1f;1:;nop"
    Q "adr.w r5,1f+1;bx r5;.p2align 2;1:;nop"
    Q "adr.w r5,1f+1;blx r5;.p2align 2;1:;nop"
    Q "adr.w lr,1f+1;bx lr;.p2align 2;1:;nop"
    Q "adr.w lr,1f+1;mov pc,lr;.p2align 2;1:;nop"
    Q "adr.w r5,1f+1;mov pc,r5;.p2align 2;1:;nop"
    Q "adr.w r5,1f+1;push.w {r5};pop {pc};.p2align 2;1:;nop"
    Q "adr.w r5,1f+1;push {r4,r5};pop {r4,pc};.p2align 2;1:;nop"
    Q "adr.w r5,1f+1;push {r4,r5};pop.w {r4,pc};.p2align 2;1:;nop"
    Q "adr.w lr,1f+1;stmdb sp!,{r4-r9,lr};ldmia.w sp!,{r4-r9,pc};.p2align 2;1:;nop"
    Q "adr.w lr,1f+1;push {r4-r7,lr};pop {r4-r7,pc};.p2align 2;1:;nop"
    Q "adr.w lr,1f+1;stmdb sp!,{r4,r5,lr};ldmia.w sp!,{r4,r5,pc};.p2align 2;1:;nop"
    Q "adr.w lr,1f+1;push {r4-r6,lr};pop {r4-r6,pc};.p2align 2;1:;nop"
    Q "adr.w lr,1f+1;push {r5,lr};pop {r5,pc};.p2align 2;1:;nop"
    Q "adr.w lr,1f+1;push {r0,r7,lr};pop {r0,r7,pc};.p2align 2;1:;nop"
    Q "adr.w lr,1f+1;stmdb sp!,{r4,r5,lr};ldmia.w sp,{r4,r5,pc};.p2align 2;1:;nop"
    Q "adr.w lr,1f+1;stmia r3,{r4,r5,lr};ldmia.w r3,{r4,r5,pc};.p2align 2;1:;nop"
    Q "adr.w lr,1f+1;stmia r3,{r4-r7,lr};ldmia.w r3!,{r4-r7,pc};.p2align 2;1:;nop"
    Q "adr.w lr,1f+1;stmdb r3,{r4,lr};ldmdb.w r3,{r4,pc};.p2align 2;1:;nop"
    Q "adr.w lr,1f+1;stmdb r3,{r4,r5,lr};ldmdb.w r3,{r4,r5,pc};.p2align 2;1:;nop"
    Q "adr.w lr,1f+1;stmdb sp!,{r4,lr};ldmia.w sp,{r4,pc};.p2align 2;1:;nop"
    Q "adr.w lr,1f+1;stmdb sp!,{r4,r5,lr};add.w sp,#12;ldmdb.w sp!,{r4,r5,pc};.p2align 2;1:;nop"
    Q "cmp r4,r4;it ne;popne {r4,r5,pc}"
    Q "cmp r4,r4;it ne;ldmiane.w sp,{r4,r5,pc}"
    Q "cmp r4,r4;it ne;ldmdbne.w sp!,{r4,r5,pc}"
    Q "cmp r4,r4;it ne;ldmiane.w r3,{r4-r7,pc}"
    Q "adr.w r5,1f+1;push.w {r5};ldr.w pc,[sp],#4;.p2align 2;1:;nop"
    Q "adr.w r5,1f+1;str r5,[r3];ldr.w pc,[r3];.p2align 2;1:;nop"
    Q "adr.w r5,1f+1;strd r4,r5,[r3];ldmia.w r3,{r4,pc};.p2align 2;1:;nop"
    Q "add pc,r11;nop;nop"
    Q "tbb [pc,r11];.short 1;nop"
    Q "tbh [pc,r11,lsl #1];.short 1;nop"

    /* ---- and with a condition that fails, or holds ---- */
    Q "cmp r4,r4;it ne;movne r5,r4"
    Q "cmp r4,r4;it eq;moveq r5,r4"
    Q "cmp r4,r4;itt ne;nopne;nopne"
    Q "cmp r4,r4;it ne;ldrne r5,[r3]"
    Q "cmp r4,r4;it eq;ldreq r5,[r3]"
    Q "cmp r4,r4;it ne;strne r5,[r3]"
    Q "cmp r4,r4;it ne;ldrne.w r5,[r3,#1]"
    Q "cmp r4,r4;it ne;bne 1f;1:;nop"
    Q "cmp r4,r4;it eq;beq 1f;1:;nop"
    Q "cmp r4,r4;it ne;blne 1f;1:;nop"
    Q "cmp r4,r4;it ne;bxne lr"
    Q "cmp r4,r4;it ne;bxne r4"
    Q "cmp r4,r4;it ne;blxne r4"
    Q "cmp r4,r4;it ne;movne pc,lr"
    Q "cmp r4,r4;it ne;movne pc,r5"
    Q "cmp r4,r4;it ne;addne pc,lr"
    Q "cmp r4,r4;it ne;popne {pc}"
    Q "cmp r4,r4;it ne;popne {r4,pc}"
    Q "cmp r4,r4;it ne;ldmiane.w sp!,{r4,pc}"
    Q "cmp r4,r4;it ne;ldmiane.w r3,{r4,pc}"
    Q "cmp r4,r4;it ne;ldmdbne.w r3,{r4,pc}"
    Q "cmp r4,r4;it ne;ldrne.w pc,[sp],#4"
    Q "cmp r4,r4;it ne;ldrne.w pc,[sp,#4]"
    Q "cmp r4,r4;it ne;ldrne.w pc,[r3]"
    Q "cmp r4,r4;it ne;tbbne [pc,r11]"
    Q "cmp r4,r4;it ne;svcne #0"

    /* ---- the loops ---- */
    Q "movs r4,#3;dls lr,r4;1:;nop;le lr,1b"
    Q "movs r4,#1;dls lr,r4;1:;nop;le lr,1b"
    Q "movs r4,#3;wls lr,r4,2f;1:;nop;le lr,1b;2:;nop"
    Q "wls lr,r11,2f;1:;nop;le lr,1b;2:;nop"
    Q "movs r4,#9;dlstp.32 lr,r4;1:;vadd.i32 q0,q1,q2;letp lr,1b"
    Q "movs r4,#9;wlstp.32 lr,r4,2f;1:;vadd.i32 q0,q1,q2;letp lr,1b;2:;nop"
    Q "wlstp.32 lr,r11,2f;1:;vadd.i32 q0,q1,q2;letp lr,1b;2:;nop"
    Q "movs r4,#3;dlstp.32 lr,r4;nop;lctp"
    Q "lctp"
    Q "movs r4,#0;cbz r4,2f;nop;nop;2:;nop"
    Q ".inst.w 0xF040E801;nop"
    Q ".inst.w 0xF042E001;nop;nop"
    Q ".inst.w 0xF084E001;nop;nop"
    Q ".inst.w 0xF060E001;nop;nop"
    Q ".inst.w 0xF070E001;nop;nop"
    Q ".inst.w 0xF0C0C001;nop;nop"

    /* ---- exceptions ---- */
    Q "svc #0"
    Q "svc #0;svc #0"
    Q "udf #1"
    Q "nop;ldr.w r4,[r11,#-4]"
    Q "movw r4,#0xED04;movt r4,#0xE000;mov r5,#0x10000000;str r5,[r4];dsb;isb;nop"
    Q "movw r4,#0xED04;movt r4,#0xE000;mov r5,#0x14000000;str r5,[r4];dsb;isb;nop"

    /* ---- what a vector's predicate leaves out ---- */
    Q "vmov.32 d0[1],r4"
    Q "vmov.16 d0[1],r4"
    Q "vmov.8 q1[9],r4"
    Q "vmov.32 r4,d0[1]"
    Q "vmov.u8 r4,q1[9]"
    Q "vpnot"
    Q "vpst;vaddt.i32 q0,q1,q2"
    Q "mov r4,#-1;vmsr p0,r4;vpst;vaddt.i32 q0,q1,q2"
    Q "movw r4,#0xFFFE;vmsr p0,r4;vpst;vaddt.i32 q0,q1,q2"
    Q "movw r4,#0x7FFF;vmsr p0,r4;vpst;vaddt.i32 q0,q1,q2"
    Q "movw r4,#0x00FF;vmsr p0,r4;vpst;vaddt.i32 q0,q1,q2"
    Q "movw r4,#0x0F0F;vmsr p0,r4;vpst;vaddt.i32 q0,q1,q2"
    Q "movw r4,#0x00FF;vmsr p0,r4;vpste;vaddt.i32 q0,q1,q2;vadde.i32 q0,q1,q2"
    Q "movw r4,#0x0FFF;vmsr p0,r4;vpste;vaddt.i32 q0,q1,q2;vadde.i32 q0,q1,q2"
    Q "vmsr p0,r11;vpst;vldrwt.u32 q0,[r3]"
    Q "vmsr p0,r11;vpst;vstrwt.32 q0,[r3]"
    Q "vmsr p0,r11;vpst;vldrbt.u32 q0,[r3,#1]"
    Q "vmsr p0,r11;vpst;vstrbt.32 q0,[r3,#1]"
    Q "movw r4,#0x00FF;vmsr p0,r4;vpst;vaddvt.u32 r6,q0"
    Q "movw r4,#0x00FF;vmsr p0,r4;vpst;vmulltt.s32 q0,q1,q2"
    Q "movw r4,#0x00FF;vmsr p0,r4;vpst;vqdmladht.s32 q0,q1,q2"
    Q "mov r4,#-1;vmsr p0,r4;vpst;vqdmladht.s32 q0,q1,q2"
    Q "movw r4,#0x00FF;vmsr p0,r4;vpst;vcmpt.i32 eq,q1,q2"
    Q "movw r4,#0x00FF;vmsr p0,r4;vpsel q0,q1,q2"
    Q "movw r4,#0x00FF;vmsr p0,r4;vpst;vpselt q0,q1,q2"
    Q "movw r4,#0x00FF;vmsr p0,r4;vpst;vmovnbt.i32 q0,q1"
    Q "movw r4,#0x00FF;vmsr p0,r4;vpst;vctpt.32 r4"
    Q "movw r4,#0x00FF;vmsr p0,r4;vpst;vidupt.u32 q0,r4,#1"
    Q "movw r4,#0x00FF;vmsr p0,r4;vpst;vmovt.i32 q0,#1"
    Q "movw r4,#0x00FF;vmsr p0,r4;vpst;vmovnbt.i32 q0,q1"
    Q "movw r4,#0x00FF;vmsr p0,r4;vmov.32 d0[1],r4"
    Q "movw r4,#0x00FF;vmsr p0,r4;vpst;nop"
    Q "movs r4,#8;dlstp.8 lr,r4;vadd.i32 q0,q1,q2;nop"
    Q "movs r4,#9;dlstp.8 lr,r4;vadd.i32 q0,q1,q2;nop"
    Q "movs r4,#5;dlstp.8 lr,r4;vldrw.u32 q0,[r3];nop"
    Q "movs r4,#5;dlstp.8 lr,r4;vmov.32 r5,d0[1];nop"
    Q "movs r4,#5;dlstp.8 lr,r4;vmov.32 d3[1],r5;nop"
    Q "movs r4,#5;dlstp.8 lr,r4;vpsel q0,q1,q2;nop"
    Q "movs r4,#9;dlstp.8 lr,r4;vpst;vaddt.i32 q0,q1,q2;nop"
    Q "movs r4,#9;dlstp.8 lr,r4;vpnot;nop"
    Q "movs r4,#9;dlstp.8 lr,r4;vctp.8 r4;nop"
    Q "movs r4,#9;dlstp.8 lr,r4;vpt.i32 eq,q1,q2;nop;nop"
    Q "movs r4,#9;dlstp.8 lr,r4;vadd.f32 s0,s0,s0;nop"
    Q "movs r4,#9;dlstp.8 lr,r4;vmov q0,q1;nop"

    /* ---- and how an access has to lie to be aligned ---- */
    .irp n, 1,2,3,4,5,6,7,8,9,12,15,16
    Q "vldrb.u8 q0,[r3,#\n]"
    Q "vldrb.u16 q0,[r3,#\n]"
    Q "vldrb.u32 q0,[r3,#\n]"
    .endr
    .irp n, 2,4,6,8,10,12,14
    Q "vldrh.u16 q0,[r3,#\n]"
    Q "vldrh.s32 q0,[r3,#\n]"
    Q "vstrh.16 q0,[r3],#\n"
    Q "vstrh.32 q0,[r3,#\n]!"
    .endr
    .irp n, 1,2,3,4,5,8,11,12
    Q "vstrb.8 q0,[r3,#-\n]"
    Q "vstrb.16 q0,[r3,#\n]!"
    Q "vstrb.32 q0,[r3],#\n"
    .endr
    Q "vldrw.u32 q0,[r3,#4]"
    Q "vldrw.u32 q0,[r3,#-8]"
    Q "vldrw.u32 q0,[r3,#12]!"
    Q "vstrw.32 q0,[r3,#4]"
    Q "vstrw.32 q0,[r3],#4"
    Q "adds r3,#4;vld20.32 {q0,q1},[r3]"
    Q "adds r3,#4;vst40.32 {q0,q1,q2,q3},[r3]"
    Q "adds r3,#2;vldrh.s32 q0,[r3,#-2]"
    Q "adds r3,#2;vldrh.s32 q0,[r3,#2]"
    Q "vldrh.s32 q0,[r3,#-6]"
    Q "vldrh.s32 q0,[r3,#-2]"
    Q "vldrb.u16 q0,[r3,#-1]"
    Q "vldrb.u16 q0,[r3,#-3]"
    Q "adds r7,#2;vldrh.s32 q0,[r7]"
    Q "adds r7,#2;vldrh.s32 q0,[r3]"
    Q "add.w r9,#2;vldrh.u16 q0,[r9]"
    Q "add.w r8,#4;vstrw.32 q0,[r8]"
    Q "add.w r9,#4;vstrw.32 q0,[r8]"
    Q "add.w r9,#4;vld20.8 {q0,q1},[r9]"
    Q "vmovlb.s8 q0,q1"
    Q "vmovlt.u16 q0,q1"
    Q "vshllb.s8 q0,q1,#1"
    Q "vshllb.s8 q0,q1,#8"
    Q "vshllt.s16 q0,q1,#1"
    Q "vshllb.u16 q0,q1,#8"
    Q "vshllb.u16 q0,q1,#16"

    .section .rodata.pmu_q, "a"
    .word   0

/* ------------------------------------------------------------------ */

    .text
/* void pmu_go(const void *code, void *buf, const uint32_t *q) */
    .p2align 2
    .thumb_func
    .global pmu_go
pmu_go:
    push    {r3-r11, lr}
    vpush   {d8-d15}
    vldm    r2, {s0-s3}
    vldm    r2, {s4-s7}
    vldm    r2, {s8-s11}
    vldm    r2, {s12-s15}
    vldm    r2, {s16-s19}
    vldm    r2, {s20-s23}
    vldm    r2, {s24-s27}
    vldm    r2, {s28-s31}
    mov     r3, #0x40000            /* LTPSIZE 4: no loop's tail */
    vmsr    fpscr, r3
    vmsr    vpr, r3                 /* and no predicate */
    mov     r3, #0
    vmsr    vpr, r3
    ldr     r4, =pmu_sp
    str     sp, [r4]
    mov     lr, r0
    orr     lr, lr, #1
    ldr     r12, =0xE0003E04
    mov     r10, #1
    mov     r11, #0
    mov     r0, r1
    mov     r2, r1
    mov     r3, r1
    mov     r4, r1
    mov     r5, r1
    mov     r6, r1
    mov     r7, r1
    mov     r8, r1
    mov     r9, r1
    blx     lr
    .p2align 2
    .thumb_func
    .global pmu_back
pmu_back:                           /* whatever it left on the stack */
    ldr     r4, =pmu_sp
    ldr     sp, [r4]
    mov     r3, #0x40000
    vmsr    fpscr, r3
    mov     r3, #0
    vmsr    vpr, r3
    vpop    {d8-d15}
    pop     {r3-r11, pc}

/* A fault goes on where the counters are stopped, privileged. */
    .p2align 2
    .thumb_func
    .global pmu_fault
pmu_fault:
    ldr     r0, =pmu_off
    ldr     r0, [r0]
    str     r0, [sp, #24]
    ldr     r0, [sp, #28]
    and     r0, r0, #0x200
    orr     r0, r0, #0x1000000
    str     r0, [sp, #28]
    ldr     r0, =0xE000ED28
    ldr     r1, [r0]
    str     r1, [r0]
    ldr     r2, =pmu_cfsr
    str     r1, [r2]
    mov     r0, #0
    msr     control, r0
    isb
    bx      lr

    .p2align 2
    .thumb_func
    .global pmu_ret
pmu_ret:
    bx      lr

    .p2align 2
    .thumb_func
    .global pmu_svc
pmu_svc:
    svc     #0
    bx      lr

/* uint32_t pmu_user(uint32_t addr): a load without privilege */
    .p2align 2
    .thumb_func
    .global pmu_user
pmu_user:
    ldr     r1, =pmu_off
    adr     r2, 1f
    str     r2, [r1]
    mrs     r2, control
    orr     r2, r2, #1
    msr     control, r2
    isb
    ldr     r0, [r0]
    udf     #0
    .p2align 2
1:  ldr     r0, =pmu_cfsr
    ldr     r0, [r0]
    bx      lr
    .ltorg
