/**
 * @file crashqr_capture.c
 * @brief Crash record as a QR code: capture of the crash facts
 * @ingroup crashqr
 *
 * Derived from the author's own tr64 engine (plat/n64/fatal.c at 919541d),
 * contributed to libdragon under its licence.
 *
 * Every read on this path is one that cannot fault: KSEG0 and KSEG1 addresses
 * are translated by mask, KSEG2 ones through TLBP and TLBR, and only a valid
 * entry's physical address below 8 MiB is read (through KSEG1). TLBP, TLBR
 * and the Index writes change EntryHi and the other TLB registers: the record
 * takes the exception-entry values from the stash first, the probes use the
 * current ASID, and EntryHi, PageMask and Index are restored at the end.
 */
#include <string.h>
#include "crashqr.h"
#include "tlbcode_internal.h"
#include "cop0.h"
/* Crash-path code that stays linked for good: size over speed. */
#pragma GCC optimize ("Os")

/** @brief One exception as inthandler.S records it at entry. */
typedef struct {
    uint32_t vec, epc;
    uint64_t context, entryhi;
    uint32_t cause, pad;
} crashqr_slot_t;
/** @brief Exception-entry stash: the last two exceptions that were not
 *  interrupts, system calls or coprocessor-unusable (inthandler.S). */
typedef struct {
    uint32_t count, scratch, pad[2];
    crashqr_slot_t slot[2];
} crashqr_stash_t;
_Static_assert(sizeof(crashqr_slot_t) == 32 && offsetof(crashqr_stash_t, slot) == 16 &&
    offsetof(crashqr_slot_t, epc) == 4 && offsetof(crashqr_slot_t, context) == 8 &&
    offsetof(crashqr_slot_t, entryhi) == 16 && offsetof(crashqr_slot_t, cause) == 24,
    "crash QR stash layout: keep in sync with inthandler.S");
_Static_assert(sizeof(crashqr_stash_t) == 80, "crash QR stash size: keep in sync with inthandler.S");
/** @brief Defined and written by inthandler.S. */
extern crashqr_stash_t __crashqr_stash;

/* TLB code build id (n64_tlbcode.ld; tlbcode pack fills it). */
extern const uint8_t __tlbcode_build_id[] __attribute__((weak));
/* The GNU build id note (n64.ld; ld --build-id, n64.mk passes it). */
extern const uint8_t __build_id_start[] __attribute__((weak));
extern const uint8_t __build_id_end[] __attribute__((weak));

#define UNIT_BASE 0xc1000000u
#define UNIT_SLOTS 32u

/** @brief The application hook (the inspector runs it itself, after its first frame). */
crashqr_hook_t __crashqr_hook;
/** @brief EntryHi.ASID the probes use: the one current at the capture. */
static uint32_t probe_asid;

void crashqr_set_hook(crashqr_hook_t h) { __crashqr_hook = h; }

static int narrow(uint64_t v) { return (uint32_t)(v >> 32) == ((v & 0x80000000u) ? 0xffffffffu : 0u); }

static void tlb_read(unsigned i, crashqr_tlb_t *e)
{
    uint64_t hi, lo0, lo1; uint32_t mask; unsigned tries = 0;
    /* An FPGA core can skip a TLBR while a lookup of its own is in flight,
     * leaving the registers as they were: EntryHi.ASID is preset to 0xFF
     * (TLBR loads the entry's own ASID) and the read repeated while it is
     * still there. */
    do {
        __asm__ volatile("mtc0 %5,$10; mtc0 %4,$0; nop; nop; tlbr; nop; nop; nop; dmfc0 %0,$10; dmfc0 %1,$2; dmfc0 %2,$3; mfc0 %3,$5"
            : "=r"(hi), "=r"(lo0), "=r"(lo1), "=r"(mask) : "r"(i), "r"(0xffu));
    } while ((hi & 0xffu) == 0xffu && ++tries < 16);
    e->index = (uint8_t)i; e->hi = hi; e->lo0 = (uint32_t)lo0; e->lo1 = (uint32_t)lo1; e->mask = mask;
}

static int is_mapped(uint32_t va) { return va >= 0xc0000000u && va < 0xe0000000u; }

/* Probe KSEG2 address va; fills e (index 0xFF when nothing maps it). */
static int tlb_find(uint32_t va, crashqr_tlb_t *e)
{
    uint32_t index; uint64_t wide = (uint64_t)(int64_t)(int32_t)(va & ~0x1fffu) | probe_asid;
    memset(e, 0, sizeof(*e)); e->index = 0xff;
    if (!is_mapped(va)) return 0;
    __asm__ volatile("dmtc0 %1,$10; nop; nop; tlbp; nop; nop; nop; mfc0 %0,$0" : "=r"(index) : "r"(wide));
    if (index & 0x80000000u) return 0;
    tlb_read(index & 31u, e); return 1;
}

/* Physical address of va: 1 for KSEG0/KSEG1, 2 through a valid TLB entry (e filled), else 0. */
static int translate(uint32_t va, crashqr_tlb_t *e, uint32_t *pa)
{
    e->index = 0xff;
    if (va >= 0x80000000u && va < 0xc0000000u) { *pa = va & 0x1fffffffu; return 1; }
    if (!tlb_find(va, e)) return 0;
    uint32_t off = (e->mask | 0x1fffu) >> 1, lo = (va & (off + 1u)) ? e->lo1 : e->lo0;
    if (!(lo & 2u)) return 0;
    *pa = ((lo & 0x3fffffc0u) << 6) | (va & off); return 2;
}

/* Four words at va read from RDRAM through KSEG1 (what the instruction cache fills from). */
static int read_kseg1(uint32_t va, uint32_t *w)
{
    crashqr_tlb_t scratch; uint32_t pa;
    if ((va & 3u) || !translate(va, &scratch, &pa) || pa > 0x007ffff0u) return 0;
    for (unsigned i = 0; i < 4; ++i) w[i] = *(volatile uint32_t *)(uintptr_t)(0xa0000000u | (pa + 4u * i));
    return 1;
}

static uint32_t unit_slot(uint32_t a)
{ return a >= UNIT_BASE && a < UNIT_BASE + (UNIT_SLOTS << 19) ? (a - UNIT_BASE) >> 19 : UNIT_SLOTS; }

/* The stash slot recorded for this exception (same EPC and ExcCode): the newer
 * of the last two when it matches (a repeat when the older matches too), else
 * the older (the newer one is then a nested exception). */
static void stash(crashqr_t *rec)
{
    uint32_t count = __crashqr_stash.count;
    const crashqr_slot_t *newer = &__crashqr_stash.slot[(count - 1u) & 1u], *older = &__crashqr_stash.slot[count & 1u], *s = NULL;
    int new_match = count >= 1 && newer->epc == rec->epc && C0_GET_CAUSE_EXC_CODE(newer->cause) == rec->code;
    int old_match = count >= 2 && older->epc == rec->epc && C0_GET_CAUSE_EXC_CODE(older->cause) == rec->code;
    rec->count = (uint8_t)(count > 255u ? 255u : count);
    if (new_match) {
        s = newer;
        if (old_match) rec->flags |= CRASHQR_F_REPEAT;
    } else if (old_match) {
        s = older; rec->flags |= CRASHQR_F_NESTED;
    }
    if (!s) return;
    rec->flags |= CRASHQR_F_STASH; rec->vec = (uint8_t)s->vec;
    rec->entryhi = s->entryhi; rec->context = s->context;
}

void crashqr_capture(crashqr_t *rec, int kind, const reg_block_t *regs, const char *message)
{
    uint32_t slot, mask = 0, i, n = 0, pa, pagemask, index;
    uint64_t entryhi;
    __asm__ volatile("dmfc0 %0,$10; mfc0 %1,$5; mfc0 %2,$0" : "=r"(entryhi), "=r"(pagemask), "=r"(index));
    probe_asid = (uint32_t)entryhi & 0xffu;
    memset(rec, 0, sizeof(*rec));
    rec->kind = (uint8_t)kind; rec->message = message;
    rec->code = kind == CRASHQR_EXCEPTION ? (uint8_t)C0_GET_CAUSE_EXC_CODE(regs->cr) : 0;
    rec->epc = regs->epc;
    rec->pc = regs->epc + ((kind == CRASHQR_EXCEPTION && (regs->cr & C0_CAUSE_BD)) ? 4u : 0u);
    rec->ra = (uint32_t)regs->gpr[31]; rec->sr = regs->sr; rec->cause = regs->cr;
    rec->badvaddr = regs->badvaddr;
    rec->app_unit = 0xff;
    rec->entryhi = entryhi;
    __asm__ volatile("dmfc0 %0,$4" : "=r"(rec->context));
    if (kind == CRASHQR_EXCEPTION) stash(rec);
    else rec->count = (uint8_t)(__crashqr_stash.count > 255u ? 255u : __crashqr_stash.count);
    for (i = 1; i < 32; ++i) {
        rec->gpr[i] = (uint32_t)regs->gpr[i];
        if (!narrow(regs->gpr[i])) rec->gpr_wide |= 1u << i;
    }
    rec->gpr_wide &= ~(3u << 26);       /* k0 and k1 are not saved */
    if (read_kseg1(rec->epc - 4u, rec->epc_words)) rec->flags |= CRASHQR_F_EPC_WORDS;
    if (tlb_find(rec->pc, &rec->pc_entry)) rec->flags |= CRASHQR_F_PC_MAPPED;
    if (tlbcode_address_valid)
        for (i = 0; i < UNIT_SLOTS; ++i) if (tlbcode_address_valid(UNIT_BASE + (i << 19))) mask |= 1u << i;
    rec->units = mask;
    slot = unit_slot(rec->pc); if (slot == UNIT_SLOTS) slot = unit_slot(rec->ra);
    if (slot == UNIT_SLOTS) for (i = 0; i < UNIT_SLOTS; ++i) if (mask >> i & 1u) { slot = i; break; }
    rec->unit = (uint8_t)(slot == UNIT_SLOTS ? 0xff : slot);
    rec->unit_entry.index = 0xff;
    if (slot < UNIT_SLOTS) {
        uint32_t base = UNIT_BASE + (slot << 19);
        if (translate(base, &rec->unit_entry, &pa) == 2) {
            rec->flags |= CRASHQR_F_UNIT_MAPPED; rec->frame = pa & ~0xfffu;
        }
    }
    for (i = 0; i < 32; ++i) {
        crashqr_tlb_t e;
        tlb_read(i, &e);
        if ((e.lo0 | e.lo1) & 2u) ++n;
    }
    rec->tlb_valid = (uint8_t)n;
    if (__tlbcode_build_id) {
        memcpy(rec->build_id, __tlbcode_build_id, 8);
        for (i = 0; i < 8; ++i) if (rec->build_id[i]) { rec->build_len = 8; break; }
    }
    if (!rec->build_len && __build_id_start && __build_id_end - __build_id_start >= 24) {
        /* Elf32_Nhdr: namesz 4 ("GNU\0"), descsz, type 3 (NT_GNU_BUILD_ID), then the id. */
        const uint32_t *note = (const uint32_t *)__build_id_start;
        if (note[0] == 4 && note[1] >= 8 && note[2] == 3) {
            memcpy(rec->build_id, __build_id_start + 16, 8);
            rec->build_len = 8;
        }
    }
    __asm__ volatile("dmtc0 %0,$10; mtc0 %1,$5; mtc0 %2,$0; nop; nop" :: "r"(entryhi), "r"(pagemask), "r"(index));
    if (__crashqr_hook) __crashqr_hook(rec);
}
