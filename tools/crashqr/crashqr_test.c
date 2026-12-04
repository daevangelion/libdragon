/*
 * Host driver for test_crashqr.py: compiles src/crashqr.c for the host.
 *   crashqr_test draw : each stdin line is a text; stdout gets one status byte
 *                       (1 painted, 0 rejected) and, if painted, the 231x231
 *                       pixel symbol at scale 3 (0 dark, 255 light).
 *   crashqr_test wide : as draw at 6x3 pixels per module (the inspector's),
 *                       462x231 bytes per symbol.
 *   crashqr_test pack : each stdin line, numbers hex:
 *                         kind code nframes flags vec count tlbvalid unit appunit
 *                         buildlen build(16 hex) pc ra badhi badlo sr cause epc
 *                         ehhi ehlo ctxhi ctxlo units frame gprwide g0..g31
 *                         e0..e3 pcentry unitentry nextra x1..xn
 *                         f1..fn message
 *                       (entry = index hihi hilo lo0 lo1 mask; message hex or '-')
 *                       prints the packed text.
 * Derived from the author's own tr64 engine (engine/test/qr-test.c at 919541d).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "crashqr.h"
static uint16_t fb[CRASHQR_EDGE * 6 * CRASHQR_EDGE * 3];
static int draw(unsigned sx, unsigned sy)
{
    static char line[4096];
    static unsigned char out[CRASHQR_EDGE * 6 * CRASHQR_EDGE * 3];
    unsigned w = CRASHQR_EDGE * sx, h = CRASHQR_EDGE * sy;
    while (fgets(line, sizeof(line), stdin)) {
        size_t n = strcspn(line, "\r\n");
        int ok;
        memset(fb, 0x55, sizeof(fb));
        ok = crashqr_draw(fb, w, 0, 0, sx, sy, line, (unsigned)n, 0x0001u, 0xffffu);
        putchar(ok);
        if (ok) {
            for (unsigned i = 0; i < w * h; ++i) {
                if (fb[i] != 0x0001u && fb[i] != 0xffffu) { fprintf(stderr, "stray pixel %04x at %u\n", fb[i], i); return 1; }
                out[i] = fb[i] == 0x0001u ? 0 : 255;
            }
            for (unsigned i = w * h; i < sizeof(fb) / 2; ++i)
                if (fb[i] != 0x5555u) { fprintf(stderr, "painted outside the symbol\n"); return 1; }
            fwrite(out, 1, w * h, stdout);
        } else {
            for (unsigned i = 0; i < sizeof(fb) / 2; ++i)
                if (fb[i] != 0x5555u) { fprintf(stderr, "rejected text painted pixels\n"); return 1; }
        }
    }
    return 0;
}
static uint64_t hex(char **p) { return strtoull(*p, p, 16); }
static void entry(char **p, crashqr_tlb_t *e)
{
    e->index = (uint8_t)hex(p);
    uint64_t hi = hex(p); e->hi = hi << 32 | hex(p);
    e->lo0 = (uint32_t)hex(p); e->lo1 = (uint32_t)hex(p); e->mask = (uint32_t)hex(p);
}
static int pack(void)
{
    static char line[8192];
    while (fgets(line, sizeof(line), stdin)) {
        static crashqr_t r;
        char *p = line, *end, text[CRASHQR_CHARS + 1], message[512];
        uint64_t hi, build;
        memset(&r, 0, sizeof(r));
        r.kind = (uint8_t)hex(&p); r.code = (uint8_t)hex(&p); r.nframes = (uint8_t)hex(&p); r.flags = (uint8_t)hex(&p);
        r.vec = (uint8_t)hex(&p); r.count = (uint8_t)hex(&p); r.tlb_valid = (uint8_t)hex(&p); r.unit = (uint8_t)hex(&p);
        r.app_unit = (uint8_t)hex(&p); r.build_len = (uint8_t)hex(&p);
        build = hex(&p);
        for (unsigned i = 0; i < 8; ++i) r.build_id[i] = (uint8_t)(build >> (56 - 8 * i));
        r.pc = (uint32_t)hex(&p); r.ra = (uint32_t)hex(&p);
        hi = hex(&p); r.badvaddr = hi << 32 | hex(&p);
        r.sr = (uint32_t)hex(&p); r.cause = (uint32_t)hex(&p); r.epc = (uint32_t)hex(&p);
        hi = hex(&p); r.entryhi = hi << 32 | hex(&p); hi = hex(&p); r.context = hi << 32 | hex(&p);
        r.units = (uint32_t)hex(&p); r.frame = (uint32_t)hex(&p); r.gpr_wide = (uint32_t)hex(&p);
        for (unsigned i = 0; i < 32; ++i) r.gpr[i] = (uint32_t)hex(&p);
        for (unsigned i = 0; i < 4; ++i) r.epc_words[i] = (uint32_t)hex(&p);
        entry(&p, &r.pc_entry); entry(&p, &r.unit_entry);
        r.nextra = (uint8_t)hex(&p);
        for (unsigned i = 0; i < r.nextra && i < CRASHQR_EXTRA; ++i) r.extra[i] = (uint32_t)hex(&p);
        if (r.nframes > CRASHQR_FRAMES) r.nframes = CRASHQR_FRAMES;
        for (unsigned i = 0; i < r.nframes; ++i) r.frames[i] = (uint32_t)hex(&p);
        while (*p == ' ') ++p;
        end = p + strcspn(p, "\r\n"); *end = 0;
        if (strcmp(p, "-")) {
            size_t n = strlen(p) / 2;
            for (size_t i = 0; i < n; ++i) { char h[3] = {p[2 * i], p[2 * i + 1], 0}; message[i] = (char)strtoul(h, NULL, 16); }
            message[n] = 0; r.message = message;
        }
        unsigned n = crashqr_text(text, &r);
        if (n > CRASHQR_CHARS || strlen(text) != n) { fprintf(stderr, "pack length %u\n", n); return 1; }
        puts(text);
    }
    return 0;
}
int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "draw")) return draw(3, 3);
    if (argc == 2 && !strcmp(argv[1], "wide")) return draw(6, 3);
    if (argc == 2 && !strcmp(argv[1], "pack")) return pack();
    fprintf(stderr, "usage: crashqr_test draw|wide|pack\n");
    return 2;
}
