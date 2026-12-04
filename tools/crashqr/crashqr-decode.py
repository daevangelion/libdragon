#!/usr/bin/env python3
"""Decode a libdragon crash QR code and resolve its addresses.

    crashqr-decode [--elf FILE | --elf-dir DIR] [--image PHOTO] [TEXT]

TEXT is what a phone's QR reader shows ("LDCR.1.<base45>."), as an argument
or on standard input. --image reads the symbol from a photograph or a
screenshot instead (needs the Python modules zxing-cpp or opencv-python with
Pillow; TEXT needs neither).

The ELF is --elf, else the build id's file in --elf-dir (default
$CRASHQR_ELF_DIR): <id>.elf, or any *.elf under <id>/, or the *.elf in the
directory that carries the id. The build id is the record's (the first 8
bytes of the TLB code build id, else of the GNU build id that n64.mk links
into every other program, unless the program set its own). Functions and
source lines come from mips64-elf-addr2line in
$N64_GCCPREFIX/bin, else $N64_INST/bin, else PATH (or --addr2line); without
an ELF the facts are still printed (exit status 2).

The record layout is documented in include/crashqr.h. Derived from the
author's own tr64 engine (tools/fatal/decode.py at 919541d), contributed to
libdragon under its licence.
"""
import argparse
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

ALPHABET = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ $%*+-./:"
PREFIX = "LDCR."
FIXED = 240
KINDS = {1: "exception", 2: "assert", 3: "error"}
# VR4300 Cause.ExcCode values.
EXCCODE = {0: "Int interrupt", 1: "Mod TLB modification", 2: "TLBL TLB miss (load or fetch)",
           3: "TLBS TLB miss (store)", 4: "AdEL address error (load or fetch)",
           5: "AdES address error (store)", 6: "IBE bus error (fetch)", 7: "DBE bus error (data)",
           8: "Sys syscall", 9: "Bp breakpoint", 10: "RI reserved instruction",
           11: "CpU coprocessor unusable", 12: "Ov arithmetic overflow", 13: "Tr trap",
           15: "FPE floating point", 23: "Watch"}
UNIT_BASE = 0xC1000000
UNIT_STRIDE = 0x80000
FLAGS = [(0, "stash"), (1, "nested"), (2, "pc-mapped"), (3, "unit-mapped"), (4, "epc-words"), (7, "repeat")]
GPRS = [i for i in range(1, 32) if i not in (26, 27)]
VECTORS = {0: "0x000 (TLB refill, 32-bit)", 1: "0x080 (TLB refill, 64-bit)", 2: "0x100 (cache error)", 3: "0x180 (general)"}


class DecodeError(ValueError):
    pass


def base45_decode(text):
    """RFC 9285 section 4.3, strict: any invalid character or group is an error."""
    try:
        values = [ALPHABET.index(c) for c in text]
    except ValueError as error:
        raise DecodeError(f"character outside the base-45 alphabet: {error}") from None
    if len(values) % 3 == 1:
        raise DecodeError("base-45 text has a dangling character")
    out = bytearray()
    for i in range(0, len(values), 3):
        group = values[i:i + 3]
        if len(group) == 3:
            n = group[0] + group[1] * 45 + group[2] * 2025
            if n > 0xFFFF:
                raise DecodeError("base-45 group above 65535")
            out += n.to_bytes(2, "big")
        else:
            n = group[0] + group[1] * 45
            if n > 0xFF:
                raise DecodeError("base-45 final group above 255")
            out.append(n)
    return bytes(out)


def frame_address(code):
    selector, word = code >> 22, code & 0x3FFFFF
    base = {0: 0x80000000, 1: 0xC0000000, 2: 0xC1000000}.get(selector)
    if base is None:
        raise DecodeError("frame with reserved region selector")
    return base + word * 4


def parse(text):
    """The facts of one "LDCR.<format>.<base45>." text as a dict."""
    # Line breaks and tabs are not in the alphabet (a reader may wrap the
    # text); the space is, so spaces go only at the ends.
    text = re.sub(r"[\t\n\v\f\r]", "", text).strip(" ")
    start = text.find(PREFIX)
    if start < 0:
        raise DecodeError("no LDCR prefix: this is not a libdragon crash QR text")
    match = re.match(r"LDCR\.([0-9A-Z]+)\.", text[start:])
    if not match:
        raise DecodeError("malformed LDCR prefix")
    if match.group(1) != "1":
        raise DecodeError(f"unsupported record format {match.group(1)}; this tool reads 1")
    body = text[start + match.end():]
    if not body.endswith("."):
        raise DecodeError("no closing '.': the text is truncated")
    body = body[:-1]
    body = base45_decode(body)
    if len(body) < FIXED:
        raise DecodeError(f"record has {len(body)} bytes, need at least {FIXED}")
    at = [0]

    def take(n):
        value = int.from_bytes(body[at[0]:at[0] + n], "big")
        at[0] += n
        return value

    kind, packed, build_len = take(1), take(1), take(1)
    if build_len > 8:
        raise DecodeError(f"build id length {build_len}")
    nframes = packed >> 5
    facts = {"format": 1, "kind": KINDS.get(kind, f"unknown({kind})"), "kind_code": kind, "exccode": packed & 31,
             "build": body[3:3 + build_len].hex()}
    at[0] = 11
    for key, size in (("pc", 4), ("ra", 4), ("badvaddr", 8), ("sr", 4), ("cause", 4), ("epc", 4), ("entryhi", 8),
                      ("context", 8), ("units_mask", 4), ("flags", 1), ("vec", 1), ("exc_count", 1), ("tlb_valid", 1),
                      ("unit_slot", 1), ("app_unit", 1), ("gpr_wide", 4)):
        facts[key] = take(size)
    facts["flag_names"] = [name for bit, name in FLAGS if facts["flags"] >> bit & 1]
    facts["gpr"] = {i: take(4) for i in GPRS}
    facts["epc_words"] = [take(4) for _ in range(4)]
    for key in ("pc_entry", "unit_entry"):
        index, lo, up = take(1), take(4), take(2)
        facts[key] = {"index": None if index == 0xFF else index, "hi": (up & 0xC000) << 48 | (up & 0xFF) << 32 | lo,
                      "lo0": take(4), "lo1": take(4), "mask": take(2) << 13}
    facts["frame"] = take(4)
    nextra = take(1)
    if at[0] != FIXED:
        raise DecodeError(f"internal: fixed part is {at[0]} bytes, not {FIXED}")
    if nextra > 4:
        raise DecodeError(f"application word count {nextra}")
    if len(body) < FIXED + 4 * nextra + 3 * nframes:
        raise DecodeError("record shorter than its application words and frames")
    facts["extra"] = [take(4) for _ in range(nextra)]
    facts["frames"] = [frame_address(take(3)) for _ in range(nframes)]
    facts["message"] = body[at[0]:].decode("latin-1")
    return facts


def decode_image(path):
    """Text of the first QR symbol in an image, with zxing-cpp or OpenCV."""
    errors = []
    try:
        import zxingcpp
        from PIL import Image
        results = zxingcpp.read_barcodes(Image.open(path).convert("L"), formats=zxingcpp.BarcodeFormat.QRCode)
        if results:
            return results[0].text
        errors.append("zxing-cpp found no symbol")
    except ImportError as error:
        errors.append(f"zxing-cpp unavailable ({error})")
    try:
        import cv2
        image = cv2.imread(str(path))
        if image is None:
            raise DecodeError(f"cannot read image {path}")
        for detector in (getattr(cv2, "QRCodeDetectorAruco", None), cv2.QRCodeDetector):
            if detector:
                text, _, _ = detector().detectAndDecode(image)
                if text:
                    return text
        errors.append("OpenCV found no symbol")
    except ImportError as error:
        errors.append(f"OpenCV unavailable ({error})")
    raise DecodeError("; ".join(errors))


def find_elf(build, elf, folder):
    if elf:
        return Path(elf)
    if not folder:
        raise DecodeError("no ELF: pass --elf or --elf-dir (or set CRASHQR_ELF_DIR)")
    if not build:
        raise DecodeError("the record has no build id: pass --elf")
    folder = Path(folder)
    for candidate in (folder / f"{build}.elf", folder / f"{build.upper()}.elf"):
        if candidate.is_file():
            return candidate
    for sub in (folder / build, folder / build.upper()):
        if sub.is_dir():
            found = sorted(sub.glob("*.elf"))
            if found:
                return found[0]
    for candidate in sorted(folder.glob("*.elf")):
        if build.lower() in elf_build_ids(candidate.read_bytes()):
            return candidate
    raise DecodeError(f"no ELF for build {build} in {folder}: pass --elf")


def elf_build_ids(data):
    """The record build ids (8 bytes, hex) a big-endian ELF32 carries: .tlbcode_id, the GNU build id note."""
    if data[:4] != b"\x7fELF" or data[4:6] != b"\x01\x02":
        return set()
    word = lambda at, n=4: int.from_bytes(data[at:at + n], "big")
    shoff, shentsize, shnum, shstrndx = word(32), word(46, 2), word(48, 2), word(50, 2)
    header = lambda i: (word(shoff + i * shentsize), word(shoff + i * shentsize + 16), word(shoff + i * shentsize + 20))
    names = header(shstrndx)[1]
    ids = set()
    for i in range(shnum):
        name_at, offset, size = header(i)
        name = data[names + name_at:data.find(b"\0", names + name_at)]
        body = data[offset:offset + size]
        if name == b".tlbcode_id" and len(body) >= 8:
            ids.add(body[:8].hex())
        elif name == b".note.gnu.build-id" and len(body) >= 24 and body[:4] == b"\0\0\0\4" and body[12:16] == b"GNU\0":
            ids.add(body[16:24].hex())
    return ids


def tool(prefix, name):
    for base in prefix:
        if base:
            path = Path(base) / "bin" / f"mips64-elf-{name}"
            if path.is_file():
                return str(path)
    found = shutil.which(f"mips64-elf-{name}")
    if not found:
        raise DecodeError(f"mips64-elf-{name} not found: set N64_GCCPREFIX or N64_INST")
    return found


class Symbols:
    def __init__(self, elf, prefix, addr2line=None):
        self.elf = str(elf)
        self.addr2line = addr2line or tool(prefix, "addr2line")
        self.readelf = tool(prefix, "readelf")
        self.objdump = tool(prefix, "objdump")
        self.sections = self.read_sections()
        self.units = {}
        for name, (base, size, _) in self.sections.items():
            if name.startswith(".tlbcode.") and base >= UNIT_BASE and (base - UNIT_BASE) % UNIT_STRIDE == 0:
                self.units[(base - UNIT_BASE) // UNIT_STRIDE] = (name[9:], base, size)

    def read_sections(self):
        text = subprocess.run([self.readelf, "-S", "-W", self.elf], check=True, capture_output=True, text=True).stdout
        out = {}
        for line in text.splitlines():
            m = re.search(r"\]\s+(\S+)\s+\S+\s+([0-9a-f]{8})\s+([0-9a-f]{6,8})\s+([0-9a-f]+)", line)
            if m:
                out[m.group(1)] = (int(m.group(2), 16), int(m.group(4), 16), int(m.group(3), 16))
        return out

    def contains_build(self, build):
        data = Path(self.elf).read_bytes()
        if build.lower() in elf_build_ids(data):
            return True
        return build.upper().encode() in data or build.lower().encode() in data

    def unit_of(self, address):
        for slot, (name, base, size) in self.units.items():
            if base <= address < base + size:
                return slot, name
        return None

    def resolve(self, address):
        """[(function, 'file:line')] for address, innermost inline level first."""
        lines = subprocess.run([self.addr2line, "-f", "-C", "-i", "-e", self.elf, f"0x{address:08x}"],
                               check=True, capture_output=True, text=True).stdout.splitlines()
        return [(lines[i], lines[i + 1]) for i in range(0, len(lines) - 1, 2)]

    def words(self, address, count=4):
        """The ELF's big-endian words at address, or None."""
        run = subprocess.run([self.objdump, "-s", f"--start-address=0x{address:08x}",
                              f"--stop-address=0x{address + 4 * count:08x}", self.elf], capture_output=True, text=True)
        data = bytearray()
        for line in run.stdout.splitlines():
            m = re.match(r"\s+([0-9a-f]{4,8}) ((?:[0-9a-f]{8} ?){1,4})", line)
            if m:
                data += bytes.fromhex(m.group(2).replace(" ", ""))
        if len(data) != 4 * count:
            return None
        return [int.from_bytes(data[i:i + 4], "big") for i in range(0, len(data), 4)]


def place(symbols, address):
    """'function (file:line)' for address, inline levels joined, plus its code unit."""
    if symbols is None:
        return ""
    shown = [f if loc.startswith("??") else f"{f} ({loc})" for f, loc in symbols.resolve(address)]
    where = symbols.unit_of(address)
    return (" <- ".join(shown) or "unknown") + (f"  [code unit {where[1]}]" if where else "")


def tlb_line(name, entry, address):
    if entry["index"] is None:
        return f"{name:9} no TLB entry maps {address:08X}"
    page = ((entry["mask"] | 0x1FFF) >> 1) + 1
    parts = []
    for lo, label in ((entry["lo0"], "even"), (entry["lo1"], "odd")):
        parts.append(f"{label} pfn {(lo & 0x3FFFFFC0) << 6:08X} C{(lo >> 3) & 7} "
                     f"{'D' if lo & 4 else '-'}{'V' if lo & 2 else '-'}{'G' if lo & 1 else '-'}")
    return f"{name:9} entry {entry['index']}: hi {entry['hi']:016X} page {page // 1024} KiB  " + "  ".join(parts)


def words_line(name, words, expected):
    shown = " ".join(f"{w:08X}" for w in words)
    if expected is None:
        return f"{name:9} {shown}"
    verdict = "equal to the ELF" if list(words) == expected else \
        "DIFFERENT from the ELF: " + " ".join(f"{w:08X}" for w in expected)
    return f"{name:9} {shown}   {verdict}"


def report(facts, symbols):
    lines = []
    out = lines.append
    out(f"libdragon crash report, record format {facts['format']}")
    out(f"build     {facts['build'] or 'none'}")
    kind = facts["kind"]
    if kind == "exception":
        kind += f", Cause.ExcCode {facts['exccode']} = {EXCCODE.get(facts['exccode'], 'unnamed')}"
    out(f"kind      {kind}")
    if symbols and facts["build"] and not symbols.contains_build(facts["build"]):
        out(f"WARNING   the ELF does not contain build id {facts['build']}: addresses may not resolve")
    out(f"PC        {facts['pc']:08X}  {place(symbols, facts['pc'])}")
    ra = facts["ra"]
    out(f"RA        {ra:08X}  " + (f"call site {ra - 8:08X}: {place(symbols, ra - 8)}" if ra >= 0x80000008 else ""))
    out(f"BadVAddr  {facts['badvaddr']:016X}")
    out(f"SR        {facts['sr']:08X}")
    out(f"Cause     {facts['cause']:08X}" + ("  (branch delay slot)" if facts["cause"] & 0x80000000 else ""))
    out(f"EPC       {facts['epc']:08X}" + (f"  {place(symbols, facts['epc'])}" if facts["epc"] != facts["pc"] else ""))
    stashed = "stash" in facts["flag_names"]
    when = "at exception entry" if stashed else "live at the capture"
    out(f"EntryHi   {facts['entryhi']:016X}  ({when})")
    out(f"Context   {facts['context']:016X}  ({when})")
    vector = f"   vector {VECTORS.get(facts['vec'], facts['vec'])}" if stashed else ""
    out(f"flags     {', '.join(facts['flag_names']) or 'none'}{vector}   "
        f"exceptions {facts['exc_count']}   TLB entries valid {facts['tlb_valid']}")
    mask = facts["units_mask"]
    names = [symbols.units[s][0] if symbols and s in symbols.units else f"slot{s}" for s in range(32) if mask >> s & 1]
    out("units     loaded: " + (", ".join(names) or "none"))
    slot = facts["unit_slot"]
    if slot != 0xFF:
        out(f"unit      {symbols.units[slot][0] if symbols and slot in symbols.units else f'slot{slot}'} (slot {slot})")
    if facts["app_unit"] != 0xFF:
        out(f"app unit  {facts['app_unit']}")
    if facts["extra"]:
        out("app words " + " ".join(f"{w:08X}" for w in facts["extra"]))
    out("frames    call sites after the PC, nearest caller first:")
    for i, address in enumerate(facts["frames"], 1):
        out(f"  #{i:<2}     {address:08X}  {place(symbols, address)}")
    if not facts["frames"]:
        out("  none")
    out(f"message   {facts['message']!r}" if facts["message"] else "message   none")
    out("registers (low 32 bits; * = upper half is not the sign extension; $26 and $27 are not saved)")
    row = []
    for i in GPRS:
        row.append(f"${i:<2}{'*' if facts['gpr_wide'] >> i & 1 else ' '}{facts['gpr'][i]:08X}")
        if len(row) == 4:
            out("  " + "  ".join(row))
            row = []
    if row:
        out("  " + "  ".join(row))
    flags = facts["flag_names"]
    unit_base = UNIT_BASE + (slot if slot != 0xFF else 0) * UNIT_STRIDE
    expect = (lambda a: symbols.words(a)) if symbols else (lambda a: None)
    if "epc-words" in flags:
        out(words_line("EPC-4..+8", facts["epc_words"], expect(facts["epc"] - 4)))
    out(tlb_line("PC map", facts["pc_entry"], facts["pc"]))
    if slot != 0xFF:
        out(tlb_line("unit map", facts["unit_entry"], unit_base) +
            (f"   first frame {facts['frame']:08X}" if facts["frame"] else ""))
    return "\n".join(lines)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("text", nargs="?", help="decoded QR text (default: standard input)")
    parser.add_argument("--image", type=Path, help="read the QR symbol from this photograph or screenshot")
    parser.add_argument("--elf", type=Path, help="the ELF of the crashed build")
    parser.add_argument("--elf-dir", default=os.environ.get("CRASHQR_ELF_DIR"),
                        help="directory of ELFs: <build id>.elf, <build id>/*.elf or any *.elf carrying the id")
    parser.add_argument("--addr2line")
    parser.add_argument("--json", action="store_true", help="print the parsed facts as JSON, no symbols")
    args = parser.parse_args(argv)
    prefix = [os.environ.get("N64_GCCPREFIX"), os.environ.get("N64_INST")]
    try:
        text = decode_image(args.image) if args.image else (args.text if args.text is not None else sys.stdin.read())
        facts = parse(text)
    except DecodeError as error:
        print(f"crashqr-decode: {error}", file=sys.stderr)
        return 1
    if args.json:
        print(json.dumps(facts, indent=1))
        return 0
    try:
        symbols = Symbols(find_elf(facts["build"], args.elf, args.elf_dir), prefix, args.addr2line)
    except (DecodeError, OSError, subprocess.CalledProcessError) as error:
        print(report(facts, None))
        print(f"symbols   unavailable: {error}", file=sys.stderr)
        return 2
    try:
        shown = report(facts, symbols)
    except (subprocess.CalledProcessError, OSError) as error:
        print(report(facts, None))
        detail = error.stderr.strip() if isinstance(error, subprocess.CalledProcessError) and error.stderr else error
        print(f"symbols   unavailable: {symbols.elf}: binutils failed: {detail}", file=sys.stderr)
        return 2
    print(shown)
    return 0


if __name__ == "__main__":
    sys.exit(main())
