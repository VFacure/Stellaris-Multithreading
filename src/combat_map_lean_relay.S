// The missile update's relay (combat_map_lean.hpp). The micro update's fifth loop calls the fleet's missile update with
// the fleet's missile list in rcx and its participants set in rdx; the redirected `call rel32` reaches this relay through
// a `jmp qword ptr [rip]` placed near the site (call_redirect.hpp), so the return address on the stack is the loop's own.
// When the loop's lookup kept the participants it found (smt_combat_map_pending), they go in rdx in place of the empty
// set the loop built, and the slot is cleared; then the relay jumps to the engine's missile update, which starts with
// the loop's stack and return address. Only rax, rdx and the flags change: rax is not an argument of the update, and the
// flags never live across a call. No frame: the relay neither moves rsp nor calls.
    .text

    .globl smt_combat_map_missile_relay
    .def smt_combat_map_missile_relay; .scl 2; .type 32; .endef
smt_combat_map_missile_relay:
    movq smt_combat_map_pending(%rip), %rax
    testq %rax, %rax
    jz 1f
    movq %rax, %rdx
    movq $0, smt_combat_map_pending(%rip)
1:
    jmpq *smt_combat_map_missile_target(%rip)
