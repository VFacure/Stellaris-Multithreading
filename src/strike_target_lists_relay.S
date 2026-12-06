// The strike target lists' filler relays (strike_target_lists.hpp). The search's redirected builder call reaches its
// relay through a `jmp qword ptr [rip]` placed near the site (call_redirect.hpp), so the return address on the stack is
// the search's own, after its builder call, and the builder's arguments are in rcx (the fleet) and rdx (the vector).
//
// The relay moves nothing on the stack. It loads the search's own return address, smt_strike_target_lists_return_slot
// bytes above its return address (the search's frame), into r8, puts the list's number in r9 and jumps to the filler,
// which returns straight to the search.
    .text

    .globl smt_strike_target_lists_fill_a_relay
    .def smt_strike_target_lists_fill_a_relay; .scl 2; .type 32; .endef
    .seh_proc smt_strike_target_lists_fill_a_relay
smt_strike_target_lists_fill_a_relay:
    .seh_endprologue
    movq smt_strike_target_lists_return_slot(%rip), %rax
    movq (%rsp,%rax), %r8
    xorl %r9d, %r9d
    jmp smt_strike_target_lists_fill
    .seh_endproc

    .globl smt_strike_target_lists_fill_b_relay
    .def smt_strike_target_lists_fill_b_relay; .scl 2; .type 32; .endef
    .seh_proc smt_strike_target_lists_fill_b_relay
smt_strike_target_lists_fill_b_relay:
    .seh_endprologue
    movq smt_strike_target_lists_return_slot(%rip), %rax
    movq (%rsp,%rax), %r8
    movl $1, %r9d
    jmp smt_strike_target_lists_fill
    .seh_endproc
