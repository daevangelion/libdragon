/**
 * @file crashqr_backtrace.c
 * @brief Crash record as a QR code: frames from libdragon's backtrace engine
 * @ingroup crashqr
 *
 * Its own file so that a program that brings its own walker does not link
 * the backtrace engine and the symbol table reader.
 */
#include "crashqr.h"
#include "backtrace_internal.h"
#include "tlbcode_internal.h"

static bool is_code(uint32_t a)
{
    return (a & 3) == 0 && ((a >= 0x80000400 && a < 0x80800000) ||
        (tlbcode_address_valid && tlbcode_address_valid(a)));
}

int crashqr_backtrace(crashqr_t *rec, const reg_block_t *regs, bool interrupted, unsigned skip)
{
    void *bt[CRASHQR_FRAMES + 1 + CRASHQR_SKIP_MAX];
    uint32_t *sp = (uint32_t *)(uint32_t)regs->gpr[29], *fp = (uint32_t *)(uint32_t)regs->gpr[30];
    uint32_t *ra = (uint32_t *)(uint32_t)regs->gpr[31];
    int n, first = 1, size;
    if (skip > CRASHQR_SKIP_MAX) skip = CRASHQR_SKIP_MAX;
    size = CRASHQR_FRAMES + 1 + (int)skip;
    if (rec->kind == CRASHQR_EXCEPTION && !is_code(rec->pc)) {
        /* A jump to a bad address (a null function pointer): the caller is at RA-8. */
        n = __backtrace_from(bt, size, ra - 2, sp, fp, NULL);
        first = 0;
    } else {
        /* RA of interrupted registers walks on from a leaf function at the PC. */
        n = __backtrace_from(bt, size, (uint32_t *)rec->pc, sp, fp, interrupted ? ra : NULL);
    }
    /* bt[0] is the PC the walk started from (unless that was RA-8). */
    rec->nframes = 0;
    for (int i = first + (int)skip; i < n && rec->nframes < CRASHQR_FRAMES; ++i) rec->frames[rec->nframes++] = (uint32_t)bt[i];
    return rec->nframes;
}
