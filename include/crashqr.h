/**
 * @file crashqr.h
 * @brief Crash record as a QR code
 * @ingroup crashqr
 *
 * A crash screen that has to be photographed (a console without a debug link)
 * carries the facts of the crash as one QR code: ISO/IEC 18004 version 13,
 * error correction M (69x69 modules, 483 alphanumeric characters), fixed mask
 * 4. The text is `LDCR.1.` followed by the RFC 9285 base-45 form of a binary
 * record and a closing `.`. `crashqr-decode` (installed with the tools) turns
 * the text, or a photograph of the symbol, back into the facts and resolves
 * the addresses to functions and source lines with the ELF of the build.
 *
 * The record (big-endian, at most 316 bytes):
 *
 * | Offset | Bytes | Field |
 * |-------:|------:|-------|
 * |   0 |   1 | kind: 1 exception, 2 assertion, 3 error |
 * |   1 |   1 | bits 7-5 frame count, bits 4-0 Cause.ExcCode (exceptions) |
 * |   2 |   1 | build id length in bytes (0 to 8) |
 * |   3 |   8 | build id (by default the first bytes of the TLB code build id, else of the GNU build id) |
 * |  11 |   4 | PC (EPC, + 4 for a fault in a branch delay slot) |
 * |  15 |   4 | RA ($ra, or the app's return address for errors) |
 * |  19 |   8 | BadVAddr as saved at exception entry |
 * |  27 |   4 | Status |
 * |  31 |   4 | Cause |
 * |  35 |   4 | EPC |
 * |  39 |   8 | EntryHi (at exception entry with #CRASHQR_F_STASH, else live at the capture) |
 * |  47 |   8 | Context (idem) |
 * |  55 |   4 | TLB code units loaded: bit n is the unit at 0xC1000000 + n * 0x80000 |
 * |  59 |   1 | flags (#CRASHQR_F_STASH ...) |
 * |  60 |   1 | exception vector (with #CRASHQR_F_STASH): 0 0x000, 1 0x080, 2 0x100, 3 0x180 |
 * |  61 |   1 | exceptions taken since boot (not interrupts, syscalls or CpU), saturated |
 * |  62 |   1 | TLB entries with a valid half |
 * |  63 |   1 | TLB code unit slot of the PC, else of RA, else the lowest loaded; 0xFF none |
 * |  64 |   1 | application unit or overlay id (0xFF none) |
 * |  65 |   4 | bit i: the upper half of $i is not the sign extension of the lower |
 * |  69 | 116 | $1-$25, $28-$31, low 32 bits |
 * | 185 |  16 | the words at EPC-4 .. EPC+8, read from RDRAM through KSEG1 |
 * | 201 |  17 | TLB entry mapping the PC: index (0xFF none), EntryHi low 32 bits, EntryHi bits 63:62 (as 0xC000) and 39:32, EntryLo0, EntryLo1, PageMask >> 13 |
 * | 218 |  17 | TLB entry mapping the unit's first page, same layout |
 * | 235 |   4 | physical address of the unit's first page |
 * | 239 |   1 | number of application words (0 to 4) |
 * | 240 | 4 each | application words |
 * | after | 3 each | frames (call sites): top 2 bits select base 0x80000000, 0xC0000000 or 0xC1000000; low 22 bits (address - base) / 4 |
 * | after | rest | message bytes |
 *
 * Up to 32 message bytes are kept in preference to frames; frames come next,
 * then the rest of the message.
 *
 * Nothing on the capture, pack and draw path allocates memory or reads the
 * ROM. Reads of code memory go through KSEG1 at physical addresses checked
 * by a TLB probe, so they cannot fault. #crashqr_backtrace is the exception:
 * it uses libdragon's backtrace engine.
 *
 * The inspector (debug builds) captures a record for every crash it shows,
 * logs it without frames, and draws the symbol on its "Crash QR" page (START
 * switches to it and back). The application hook and the frame walk run
 * after its first frame; when one faults, the inspector goes on without it.
 * An application with its own fatal screen calls #crashqr_capture
 * (or #crashqr_save_regs first, outside an exception), fills in its walk,
 * then #crashqr_text and #crashqr_draw.
 */
#ifndef __LIBDRAGON_CRASHQR_H
#define __LIBDRAGON_CRASHQR_H

#include <stdbool.h>
#include <stdint.h>
#include "exception.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Modules on a side of the symbol (version 13). */
#define CRASHQR_MODULES 69u
/** @brief Light modules around the symbol. */
#define CRASHQR_QUIET 4u
/** @brief Side of the symbol in modules, quiet zone included. */
#define CRASHQR_EDGE (CRASHQR_MODULES + 2u * CRASHQR_QUIET)
/** @brief Alphanumeric characters one symbol holds. */
#define CRASHQR_CHARS 483u
/** @brief Frames a record holds at most. */
#define CRASHQR_FRAMES 7u
/** @brief Call sites #crashqr_backtrace drops at most before the first frame. */
#define CRASHQR_SKIP_MAX 8u
/** @brief Application words a record holds at most. */
#define CRASHQR_EXTRA 4u
/** @brief Bytes of the fixed part of the record. */
#define CRASHQR_FIXED 240u
/** @brief Bytes left for application words, frames and the message. */
#define CRASHQR_ROOM 76u
/** @brief Message bytes kept in preference to frames. */
#define CRASHQR_MESSAGE_FIRST 32u

/** @brief Record kinds. */
enum {
    CRASHQR_EXCEPTION = 1,      ///< CPU exception
    CRASHQR_ASSERT = 2,         ///< failed assertion
    CRASHQR_ERROR = 3,          ///< application or library fatal error
};

/** @brief Record flags. */
enum {
    CRASHQR_F_STASH = 1u << 0,          ///< the exception-entry stash matched this exception (EPC and ExcCode)
    CRASHQR_F_NESTED = 1u << 1,         ///< another exception was taken after it (the older stash slot matched)
    CRASHQR_F_PC_MAPPED = 1u << 2,      ///< a TLB probe of the PC found an entry
    CRASHQR_F_UNIT_MAPPED = 1u << 3,    ///< a TLB probe of the unit's first page found a valid entry
    CRASHQR_F_EPC_WORDS = 1u << 4,      ///< epc_words were read
    CRASHQR_F_REPEAT = 1u << 7,         ///< the exception before it had the same EPC and ExcCode
};

/** @brief One TLB entry as TLBR returns it; index 0xFF is none. */
typedef struct {
    uint8_t index;
    uint64_t hi;
    uint32_t lo0, lo1, mask;
} crashqr_tlb_t;

/** @brief The facts of one crash. */
typedef struct crashqr_s {
    uint8_t kind, code, nframes, flags, vec, count, tlb_valid, unit;
    uint8_t build_len;          ///< bytes of build_id in use (0 to 8)
    uint8_t build_id[8];        ///< identifies the ELF: crashqr-decode looks for <hex>.elf
    uint8_t app_unit;           ///< application unit or overlay id, 0xFF none
    uint8_t nextra;             ///< application words in use (0 to #CRASHQR_EXTRA)
    const char *message;        ///< NUL-terminated, or NULL
    uint32_t pc, ra, sr, cause, epc, units, frame, gpr_wide;
    uint64_t badvaddr, entryhi, context;
    uint32_t gpr[32], epc_words[4];
    crashqr_tlb_t pc_entry, unit_entry;
    uint32_t frames[CRASHQR_FRAMES];
    uint32_t extra[CRASHQR_EXTRA];
} crashqr_t;

/**
 * @brief Application hook, called at the end of every capture.
 *
 * It may set build_id/build_len, message, app_unit and extra/nextra (and
 * change any other field). It runs on the crash path: no allocation, no
 * blocking, no ROM access. The inspector runs it after its first frame is on
 * the screen (a fault in it leaves the record as captured).
 */
typedef void (*crashqr_hook_t)(crashqr_t *rec);

/** @brief Install the application hook (NULL removes it). */
void crashqr_set_hook(crashqr_hook_t hook);

/**
 * @brief Capture the facts of a crash from a register block.
 *
 * @param rec       Output record (overwritten)
 * @param kind      #CRASHQR_EXCEPTION for an exception's own registers (the
 *                  stash, ExcCode and the delay-slot PC apply), else
 *                  #CRASHQR_ASSERT or #CRASHQR_ERROR
 * @param regs      Registers: an exception's (exception_t::regs) or a block
 *                  filled by #crashqr_save_regs
 * @param message   Message carried by the record, or NULL
 */
void crashqr_capture(crashqr_t *rec, int kind, const reg_block_t *regs, const char *message);

/**
 * @brief Save the caller's registers outside an exception.
 *
 * Fills gpr (all 32 as they are at the call), sr, cr, badvaddr (live) and
 * epc (the return address: the PC in the caller). #crashqr_capture with this
 * block records the caller; set rec->ra afterwards to the return address of
 * the failing call when there is a better one.
 */
void crashqr_save_regs(reg_block_t *regs);

/**
 * @brief Fill rec->frames with libdragon's backtrace engine.
 *
 * Starts at rec->pc with the stack of regs. Unlike the rest of this module it
 * may read the symbol table in ROM (to find a function's start and to step
 * over a nested interrupt frame).
 * Applications with their own walker set rec->frames and rec->nframes instead.
 *
 * @param rec           The record (pc and kind set by #crashqr_capture)
 * @param regs          The registers given to #crashqr_capture
 * @param interrupted   regs are an exception's (exception_t::regs, whatever
 *                      the record's kind; false for #crashqr_save_regs): its
 *                      RA walks on from a leaf function at the PC
 * @param skip          call sites to drop first (up to #CRASHQR_SKIP_MAX): the
 *                      plumbing between the PC and the origin of an assertion
 *                      or error, so that the frames start at the origin
 * @return the number of frames stored
 */
int crashqr_backtrace(crashqr_t *rec, const reg_block_t *regs, bool interrupted, unsigned skip);

/**
 * @brief Write the symbol text of a record.
 *
 * @param out   #CRASHQR_CHARS + 1 bytes
 * @return the length (NUL excluded)
 */
unsigned crashqr_text(char *out, const crashqr_t *rec);

/**
 * @brief Paint a symbol into a 16-bit framebuffer.
 *
 * Paints CRASHQR_EDGE * xscale by CRASHQR_EDGE * yscale pixels at (x, y),
 * quiet zone included: light everywhere except the dark modules. Uses about
 * 700 bytes of stack.
 *
 * @param fb        Pixels (RGBA16 or any 16-bit format)
 * @param stride    Pixels per row of fb
 * @param text      Characters of the QR alphanumeric set only
 * @return false (nothing painted) when text is too long or has another character
 */
bool crashqr_draw(uint16_t *fb, unsigned stride, unsigned x, unsigned y, unsigned xscale, unsigned yscale,
                  const char *text, unsigned length, uint16_t dark, uint16_t light);

#ifdef __cplusplus
}
#endif

#endif
