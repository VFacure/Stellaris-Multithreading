// mimalloc (Microsoft, MIT, third_party/mimalloc-2.1.7) as the extension builds it: one translation unit, with the
// project's settings here and nowhere else (tools/build.ps1 compiles this file, never the library's static.c alone).
//
// Encoded free lists (C-107). Each free block's link to the next is stored encoded with per-page keys, and a link
// that does not decode to a block of the same page is reported (mi_register_error) and dropped instead of followed.
// A write into a freed block then costs a few blocks of one page instead of the game. MI_SECURE stays 0: its guard
// pages and its abort on corruption are not wanted in a game.
#define MI_ENCODE_FREELIST 1
#include "../third_party/mimalloc-2.1.7/src/static.c"

// Read by heap_swap_checks_free_lists(), so a test can tell which mimalloc it was linked with.
const int smt_mimalloc_free_list_checks = 1;
