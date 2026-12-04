#define N64_TLBCODE_BOOT 1
#define _start _start_tlbcode
#include "entrypoint.S"

    .section .intvectors.tlbcode, "ax"
    .set noreorder
    # Each vector passes its number to inthandler in k1 (crash QR stash).
    .macro mapped_vector n
    lui k0, %hi(inthandler)
    addiu k0, k0, %lo(inthandler)
    jr k0
    ori k1, $0, \n
    .endm
    .org 0
    mapped_vector 0
    .org 0x80
    mapped_vector 1
    .org 0x100
    mapped_vector 2
    .org 0x180
    mapped_vector 3
