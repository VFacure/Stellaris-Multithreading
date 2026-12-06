// The strike craft prefetch relay (strike_craft_prefetch.hpp). The strike craft pass's per-item loop's redirected
// `call rel32` reaches it through a `jmp qword ptr [rip]` placed near the site (call_redirect.hpp), so the return
// address on the stack is the loop's own, after the call. Every engine thread runs the loop.
//
//   1. save the argument registers (rcx, rdx, r8, r9, xmm0-xmm3) in the relay's frame
//   2. call the C++ side with the loop's place (ebx), its claim's end (esi) and its list holder (r12): it issues the
//      prefetches. rbx, rsi and r12 are callee-saved, so the C++ side leaves them as the loop has them.
//   3. restore the argument registers, free the frame, and jump to the engine's per-item routine. It starts with the
//      engine's stack and every argument register as the loop left them, and returns straight to the loop.
//
// Frame, from rsp after the prologue: 0 shadow space, 32 xmm0-xmm3, 96 rcx, 104 rdx, 112 r8, 120 r9, 128 unused
// (alignment). The loop's return address is at 136. On entry rsp is 8 past a 16-byte boundary; 136 bytes put it on one
// for the call.
    .text

    .globl smt_strike_craft_prefetch_relay
    .def smt_strike_craft_prefetch_relay; .scl 2; .type 32; .endef
    .seh_proc smt_strike_craft_prefetch_relay
smt_strike_craft_prefetch_relay:
    subq $136, %rsp
    .seh_stackalloc 136
    .seh_endprologue
    movq %rcx, 96(%rsp)
    movq %rdx, 104(%rsp)
    movq %r8, 112(%rsp)
    movq %r9, 120(%rsp)
    movups %xmm0, 32(%rsp)
    movups %xmm1, 48(%rsp)
    movups %xmm2, 64(%rsp)
    movups %xmm3, 80(%rsp)
    movl %ebx, %ecx
    movl %esi, %edx
    movq %r12, %r8
    callq smt_strike_craft_prefetch_ahead
    movq 96(%rsp), %rcx
    movq 104(%rsp), %rdx
    movq 112(%rsp), %r8
    movq 120(%rsp), %r9
    movups 32(%rsp), %xmm0
    movups 48(%rsp), %xmm1
    movups 64(%rsp), %xmm2
    movups 80(%rsp), %xmm3
    addq $136, %rsp
    jmpq *smt_strike_craft_prefetch_target(%rip)
    .seh_endproc
