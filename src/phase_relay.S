// The per-subsystem clock's relay (phase_clock.hpp). A span's thunk loads r11 with its PhaseSlot and jumps here, in
// place of the phase routine: a redirected `call rel32` at a site, or the routine's own entry through the detour
// library. The relay is an ordinary function with unwind data, so an exception or a stack walk passes through it.
//
//   1. save the argument registers (rcx, rdx, r8, r9, xmm0-xmm3); record this thread's relayed caller (the caller's
//      return address, and the relay's own return point) and keep the one recorded before: smt_phase_caller_swap
//      (engine_caller.hpp); open the span: smt_phase_enter(slot)
//   2. copy the caller's stack arguments (12 slots: arguments 5 to 16) under a fresh shadow space
//   3. call the slot's target with the saved registers. A detour the target reaches by a jump sees the relay's return
//      point as its return address; engine_caller gives it the recorded caller instead.
//   4. save the results (rax, xmm0); close the span: smt_phase_leave(slot); restore the caller recorded before; return
//      the results
//
// Frame, from rsp after the prologue: 0 shadow space, 32 stack arguments, 128 rcx rdx r8 r9 (rax after the call),
// 160 xmm0-xmm3 (xmm0 after the call), 224 the relayed caller recorded before, 232 unused (alignment). The caller's
// return address is at 264: 240 frame + 24 pushes. Its fifth argument is at 304: + 8 return address + 32 shadow space.
    .text
    .globl smt_phase_relay
    .def smt_phase_relay; .scl 2; .type 32; .endef
    .seh_proc smt_phase_relay
smt_phase_relay:
    pushq %rbx
    .seh_pushreg %rbx
    pushq %rsi
    .seh_pushreg %rsi
    pushq %rdi
    .seh_pushreg %rdi
    subq $240, %rsp
    .seh_stackalloc 240
    .seh_endprologue
    movq %rcx, 128(%rsp)
    movq %rdx, 136(%rsp)
    movq %r8, 144(%rsp)
    movq %r9, 152(%rsp)
    movups %xmm0, 160(%rsp)
    movups %xmm1, 176(%rsp)
    movups %xmm2, 192(%rsp)
    movups %xmm3, 208(%rsp)
    movq %r11, %rbx
    movq 264(%rsp), %rcx
    leaq .Lsmt_phase_relay_resume(%rip), %rdx
    callq smt_phase_caller_swap
    movq %rax, 224(%rsp)
    movq %rbx, %rcx
    callq smt_phase_enter
    leaq 304(%rsp), %rsi
    leaq 32(%rsp), %rdi
    movl $12, %ecx
    rep movsq
    movq 128(%rsp), %rcx
    movq 136(%rsp), %rdx
    movq 144(%rsp), %r8
    movq 152(%rsp), %r9
    movups 160(%rsp), %xmm0
    movups 176(%rsp), %xmm1
    movups 192(%rsp), %xmm2
    movups 208(%rsp), %xmm3
    callq *(%rbx)
.Lsmt_phase_relay_resume:
    movq %rax, 128(%rsp)
    movups %xmm0, 160(%rsp)
    movq %rbx, %rcx
    callq smt_phase_leave
    movq 224(%rsp), %rcx
    leaq .Lsmt_phase_relay_resume(%rip), %rdx
    callq smt_phase_caller_swap
    movq 128(%rsp), %rax
    movups 160(%rsp), %xmm0
    addq $240, %rsp
    popq %rdi
    popq %rsi
    popq %rbx
    retq
    .seh_endproc
