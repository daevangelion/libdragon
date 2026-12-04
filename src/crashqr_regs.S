/**
 * @file crashqr_regs.S
 * @brief Crash record as a QR code: register capture outside an exception
 * @ingroup crashqr
 *
 * crashqr_save_regs(reg_block_t *a0): the 32 GPRs as they are at the call,
 * Status, Cause, BadVAddr (live) and EPC = $ra, the caller's PC. HI, LO and
 * the FPU registers are left alone (the record does not carry them).
 * Derived from the author's own tr64 engine (plat/n64/fatal-capture.S at
 * 919541d), contributed to libdragon under its licence.
 */
#include "regs.S"

#define RB_SR       272
#define RB_CR       276
#define RB_EPC      280
#define RB_BADVADDR 544

    .section .text.crashqr_save_regs, "ax", @progbits
    .set noreorder
    .set noat
    .p2align 2
    .globl crashqr_save_regs
    .func crashqr_save_regs
crashqr_save_regs:
    sd $0,   0(a0)
    sd $1,   8(a0)
    sd $2,  16(a0)
    sd $3,  24(a0)
    sd $4,  32(a0)
    sd $5,  40(a0)
    sd $6,  48(a0)
    sd $7,  56(a0)
    sd $8,  64(a0)
    sd $9,  72(a0)
    sd $10, 80(a0)
    sd $11, 88(a0)
    sd $12, 96(a0)
    sd $13,104(a0)
    sd $14,112(a0)
    sd $15,120(a0)
    sd $16,128(a0)
    sd $17,136(a0)
    sd $18,144(a0)
    sd $19,152(a0)
    sd $20,160(a0)
    sd $21,168(a0)
    sd $22,176(a0)
    sd $23,184(a0)
    sd $24,192(a0)
    sd $25,200(a0)
    sd $26,208(a0)
    sd $27,216(a0)
    sd $28,224(a0)
    sd $29,232(a0)
    sd $30,240(a0)
    sd $31,248(a0)
    mfc0 t0, C0_SR
    nop
    sw t0, RB_SR(a0)
    mfc0 t0, C0_CAUSE
    nop
    sw t0, RB_CR(a0)
    dmfc0 t0, $8
    nop
    sd t0, RB_BADVADDR(a0)
    jr ra
    sw ra, RB_EPC(a0)
    .endfunc
