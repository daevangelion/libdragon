#!/usr/bin/env python3
"""Host proof of the crash QR encoder (src/crashqr.c) and record.

    python3 test_crashqr.py [--cc CC] [--build DIR] [--seed N] [--per-length N] [--records N]

Every symbol is painted by the real C encoder (compiled for the host) and
checked three ways, none of which shares code with it:
  * bit-exact module matrix against the `segno` reference encoder (version 13,
    level M, mask 4, alphanumeric mode),
  * decoded text equal to the input by zxing-cpp and by OpenCV's
    QRCodeDetectorAruco,
  * for records, crashqr-decode.py recovers every field.
The inspector's 6x3 pixel modules are checked against the 3x3 rendering.
Needs numpy, segno, zxing-cpp and opencv-python-headless (a virtualenv);
a missing module is a failure, not a skip.

segno quirk: when the terminator ends exactly on a byte boundary segno
appends a whole extra zero byte (segno/encoder.py write_padding_bits), where
ISO/IEC 18004 7.4.10 adds padding bits only if the stream does not end on a
codeword boundary; the reference is run both ways.

Derived from the author's own tr64 engine (test/run/qr-tests.py and
qr_reference.py at 919541d).
"""
import argparse
import importlib.util
import os
from pathlib import Path
import random
import subprocess
import sys
import tempfile
import time

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
try:
    import cv2
    import numpy
    import segno
    import segno.encoder
    import zxingcpp
except ImportError as error:
    sys.exit(f"test_crashqr: {error}. Create a venv and `pip install numpy opencv-python-headless segno zxing-cpp`, "
             "then run with that interpreter.")

spec = importlib.util.spec_from_file_location("crashqr_decode", HERE / "crashqr-decode.py")
decode = importlib.util.module_from_spec(spec)
spec.loader.exec_module(decode)
ALNUM = decode.ALPHABET
SCALE, EDGE, MODULES, QUIET = 3, 77, 69, 4
SIDE = SCALE * EDGE
MAX_BYTES = 316
FIXED = 240
CHARS = 483
MESSAGE_FIRST = 32
GPRS = [i for i in range(1, 32) if i not in (26, 27)]


def aligned(length):
    """Terminator ends on a codeword boundary: 4 mode + 11 count + data + 4."""
    bits = 15 + 11 * (length // 2) + 6 * (length % 2) + 4
    return bits < 2672 and bits % 8 == 0


def reference(text, fixed=True, mask=4):
    original = segno.encoder.write_padding_bits
    if fixed:
        segno.encoder.write_padding_bits = lambda buff, version, length: buff.extend([0] * (-length % 8))
    try:
        code = segno.make(text, version=13, error="M", mask=mask, boost_error=False, micro=False, mode="alphanumeric")
    finally:
        segno.encoder.write_padding_bits = original
    return numpy.array([[1 if bit else 0 for bit in row] for row in code.matrix], dtype=numpy.uint8)


def draw(exe, texts, mode="draw"):
    """[(painted, uint8 matrix of 0/1 dark modules, uint8 image)] for each text."""
    sx = 6 if mode == "wide" else 3
    data = subprocess.run([exe, mode], input="".join(t + "\n" for t in texts).encode(),
                          capture_output=True, check=True).stdout
    out, at = [], 0
    for _ in texts:
        painted = data[at]
        at += 1
        if not painted:
            out.append((0, None, None))
            continue
        image = numpy.frombuffer(data[at:at + SIDE * EDGE * sx], dtype=numpy.uint8).reshape(SIDE, EDGE * sx)
        at += SIDE * EDGE * sx
        rows = [SCALE * (QUIET + i) + SCALE // 2 for i in range(MODULES)]
        cols = [sx * (QUIET + i) + sx // 2 for i in range(MODULES)]
        matrix = (image[numpy.ix_(rows, cols)] == 0).astype(numpy.uint8)
        blocks = image.reshape(EDGE, SCALE, EDGE, sx)
        if (blocks.min(axis=(1, 3)) != blocks.max(axis=(1, 3))).any():
            raise AssertionError("module is not a uniform block")
        quiet = numpy.ones((EDGE, EDGE), bool)
        quiet[QUIET:QUIET + MODULES, QUIET:QUIET + MODULES] = False
        if (blocks[:, 0, :, 0][quiet] != 255).any():
            raise AssertionError("quiet zone is not light")
        out.append((1, matrix, image))
    if at != len(data):
        raise AssertionError("driver output length")
    return out


class Stats:
    def __init__(self):
        self.symbols = self.exact = self.shipped_equal = self.zxing = self.opencv = self.aligned = 0


def check_symbols(exe, texts, stats, detector):
    for start in range(0, len(texts), 400):
        batch = texts[start:start + 400]
        for text, (painted, matrix, image) in zip(batch, draw(exe, batch)):
            if not painted:
                raise AssertionError(f"encoder rejected valid text {text!r}")
            stats.symbols += 1
            if not (matrix == reference(text, True)).all():
                raise AssertionError(f"module matrix differs from segno (spec padding) for {text!r}")
            stats.exact += 1
            if aligned(len(text)):
                stats.aligned += 1
            elif not (matrix == reference(text, False)).all():
                raise AssertionError(f"module matrix differs from shipped segno for {text!r}")
            else:
                stats.shipped_equal += 1
            found = zxingcpp.read_barcodes(image, formats=zxingcpp.BarcodeFormat.QRCode)
            if len(found) != 1 or found[0].text != text:
                raise AssertionError(f"zxing-cpp decoded {[f.text for f in found]} for {text!r}")
            stats.zxing += 1
            got, _, _ = detector.detectAndDecode(image)
            if got != text:
                raise AssertionError(f"OpenCV decoded {got!r} for {text!r}")
            stats.opencv += 1


def random_text(rng, length):
    return "".join(rng.choice(ALNUM) for _ in range(length))


def good_frame(rng):
    return rng.choice([0x80000000 + rng.randrange(0, 0x400000, 4),
                       0xC0000000 + rng.randrange(0, 0x50000, 4),
                       0xC1000000 + rng.randrange(0, 0x1000000, 4)])


def random_entry(rng):
    index = rng.choice([0xFF, rng.randrange(32)])
    hi = rng.randrange(4) << 62 | rng.randrange(256) << 32 | rng.getrandbits(32)
    return {"index": index, "hi": hi, "lo0": rng.getrandbits(32), "lo1": rng.getrandbits(32),
            "mask": rng.choice([0, 0x1FE000, rng.randrange(0x1000) << 13])}


def random_record(rng):
    nframes = rng.randint(0, 7)
    frames = [good_frame(rng) for _ in range(nframes)]
    cut = None
    if frames and rng.random() < 0.15:  # an unrepresentable address ends the list
        cut = rng.randrange(len(frames))
        frames[cut] = rng.choice([0x00000001, 0x80000002, 0xC2000000, 0xA0000000, 0xFFFFFFFC])
    message = bytes(rng.choice(range(1, 256)) if rng.random() < 0.1 else
                    rng.choice(b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghij0123456789 :/._-\n")
                    for _ in range(rng.choice([0, 1, 2, 5, 20, 31, 32, 33, 39, 43, 44, 45, 60, 100])))
    nextra = rng.choice([0, 0, 1, 2, 4])
    return {"kind": rng.choice([1, 2, 3]), "code": rng.randrange(32), "nframes": nframes,
            "flags": rng.getrandbits(8), "vec": rng.randrange(4), "count": rng.randrange(256),
            "tlb_valid": rng.randrange(33), "unit": rng.choice([0xFF, rng.randrange(32)]),
            "app_unit": rng.choice([0xFF, rng.randrange(255)]),
            "build_len": rng.choice([0, 8, rng.randrange(9)]), "build": rng.getrandbits(64),
            "pc": rng.choice([0, 1, 0xFFFFFFFF, good_frame(rng), rng.getrandbits(32)]),
            "ra": rng.choice([0, good_frame(rng), rng.getrandbits(32)]),
            "badvaddr": rng.choice([rng.getrandbits(64), 0xFFFFFFFFFFFFC0C0, rng.getrandbits(32)]),
            "sr": rng.getrandbits(32), "cause": rng.getrandbits(32), "epc": rng.getrandbits(32),
            "entryhi": rng.getrandbits(64), "context": rng.getrandbits(64),
            "units": rng.choice([0, 0xFFFFFFFF, rng.getrandbits(21), rng.getrandbits(32)]),
            "frame": rng.choice([0, rng.randrange(0, 0x400000, 4096)]), "gpr_wide": rng.getrandbits(32),
            "gpr": [rng.getrandbits(32) for _ in range(32)],
            "epc_words": [rng.getrandbits(32) for _ in range(4)],
            "pc_entry": random_entry(rng), "unit_entry": random_entry(rng),
            "extra": [rng.getrandbits(32) for _ in range(nextra)],
            "frames": frames, "message": message, "cut": cut}


def entry_tokens(e):
    return f"{e['index']:x} {e['hi'] >> 32:x} {e['hi'] & 0xFFFFFFFF:x} {e['lo0']:x} {e['lo1']:x} {e['mask']:x}"


def record_line(r):
    words = lambda key: " ".join(f"{w:x}" for w in r[key])
    return (f"{r['kind']:x} {r['code']:x} {r['nframes']:x} {r['flags']:x} {r['vec']:x} {r['count']:x} {r['tlb_valid']:x} "
            f"{r['unit']:x} {r['app_unit']:x} {r['build_len']:x} {r['build']:x} {r['pc']:x} {r['ra']:x} "
            f"{r['badvaddr'] >> 32:x} {r['badvaddr'] & 0xFFFFFFFF:x} {r['sr']:x} {r['cause']:x} {r['epc']:x} "
            f"{r['entryhi'] >> 32:x} {r['entryhi'] & 0xFFFFFFFF:x} {r['context'] >> 32:x} {r['context'] & 0xFFFFFFFF:x} "
            f"{r['units']:x} {r['frame']:x} {r['gpr_wide']:x} {words('gpr')} {words('epc_words')} "
            f"{entry_tokens(r['pc_entry'])} {entry_tokens(r['unit_entry'])} "
            f"{len(r['extra']):x} " + "".join(f"{w:x} " for w in r["extra"])
            + "".join(f"{f:x} " for f in r["frames"]) + (r["message"].hex() or "-"))


def kept(r):
    """Frames and message the packer keeps: application words first, the message up to 32 bytes,
    frames next, the message last."""
    room = MAX_BYTES - FIXED - 4 * len(r["extra"])
    length = min(len(r["message"]), room)
    left = room - min(length, MESSAGE_FIRST)
    frames = []
    for index, frame in enumerate(r["frames"][:r["nframes"]]):
        if index == r["cut"] or 3 * (len(frames) + 1) > left:
            break
        frames.append(frame)
    return frames, r["message"][:min(length, room - 3 * len(frames))].decode("latin-1")


def check_records(exe, records):
    lines = "".join(record_line(r) + "\n" for r in records)
    texts = subprocess.run([exe, "pack"], input=lines.encode(), capture_output=True, check=True).stdout.decode().splitlines()
    if len(texts) != len(records):
        raise AssertionError("pack output count")
    for r, text in zip(records, texts):
        if len(text) > CHARS or any(c not in ALNUM for c in text) or not text.startswith("LDCR.1.") or not text.endswith("."):
            raise AssertionError(f"bad packed text {text!r}")
        f = decode.parse(text)
        frames, message = kept(r)
        want = {"kind_code": r["kind"], "exccode": r["code"], "build": r["build"].to_bytes(8, "big")[:r["build_len"]].hex(),
                "pc": r["pc"], "ra": r["ra"], "badvaddr": r["badvaddr"], "sr": r["sr"], "cause": r["cause"], "epc": r["epc"],
                "entryhi": r["entryhi"], "context": r["context"], "units_mask": r["units"], "flags": r["flags"],
                "vec": r["vec"], "exc_count": r["count"], "tlb_valid": r["tlb_valid"], "unit_slot": r["unit"],
                "app_unit": r["app_unit"], "gpr_wide": r["gpr_wide"], "frame": r["frame"],
                "gpr": {i: r["gpr"][i] for i in GPRS}, "epc_words": r["epc_words"],
                "extra": r["extra"], "frames": frames, "message": message,
                "pc_entry": {**r["pc_entry"], "index": None if r["pc_entry"]["index"] == 0xFF else r["pc_entry"]["index"]},
                "unit_entry": {**r["unit_entry"], "index": None if r["unit_entry"]["index"] == 0xFF else r["unit_entry"]["index"]}}
        for key in ("pc_entry", "unit_entry"):  # the packer keeps hi bits 63:62, 39:32 and 31:0
            hi = want[key]["hi"]
            want[key]["hi"] = (hi >> 62) << 62 | ((hi >> 32) & 0xFF) << 32 | (hi & 0xFFFFFFFF)
        for key, value in want.items():
            if f[key] != value:
                raise AssertionError(f"{key}: packed {f[key]!r} expected {value!r} (text {text})")
    return texts


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--cc", default=os.environ.get("CC", "cc"))
    parser.add_argument("--build", type=Path, help="directory for the host driver (default: a temporary one)")
    parser.add_argument("--seed", type=int, default=64)
    parser.add_argument("--per-length", type=int, default=4, help="random texts for every length 1..483")
    parser.add_argument("--records", type=int, default=3000)
    args = parser.parse_args()
    scratch = None
    if args.build is None:
        scratch = tempfile.TemporaryDirectory(prefix="crashqr-")
        args.build = Path(scratch.name)
    args.build.mkdir(parents=True, exist_ok=True)
    exe = str(args.build / "crashqr_test")
    for bits in ("-m32", None):
        command = [*args.cc.split(), "-std=gnu99", "-O2", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "include"),
                   str(ROOT / "src/crashqr.c"), str(HERE / "crashqr_test.c"), "-o", exe]
        if bits:
            command.insert(1, bits)
        # The record does not depend on the host's pointer size; prefer the target's (32 bits).
        if subprocess.run(command, capture_output=True).returncode == 0:
            break
    else:
        subprocess.run(command, check=True)
    rng = random.Random(args.seed)
    started = time.time()
    detector = cv2.QRCodeDetectorAruco()
    stats = Stats()
    texts = [random_text(rng, n) for n in range(1, CHARS + 1) for _ in range(args.per_length)]
    texts += [c * n for c in ALNUM for n in (1, 2, 3, CHARS - 1, CHARS)]
    texts += [ALNUM, ALNUM * 3 + ALNUM[:19], "LDCR.1.", "A" * 241 + "B" * 242]
    check_symbols(exe, texts, stats, detector)
    records = [random_record(rng) for _ in range(args.records)]
    record_texts = check_records(exe, records)
    check_symbols(exe, record_texts, stats, detector)
    # The inspector's 6x3 pixel modules: the same matrix, decodable.
    sample = record_texts[:50]
    for text, (painted, matrix, image), (_, narrow, _) in zip(sample, draw(exe, sample, "wide"), draw(exe, sample)):
        if not painted or not (matrix == narrow).all():
            raise AssertionError("6x3 rendering differs from the 3x3 one")
        found = zxingcpp.read_barcodes(cv2.resize(image, (SIDE, SIDE), interpolation=cv2.INTER_AREA),
                                       formats=zxingcpp.BarcodeFormat.QRCode)
        if len(found) != 1 or found[0].text != text:
            raise AssertionError("6x3 rendering does not decode")
    # Negative controls: the comparison must be able to fail.
    probe = texts[len(texts) // 2]
    ((_, matrix, _),) = draw(exe, [probe])
    if (matrix == reference(probe, True, mask=5)).all():
        raise AssertionError("negative control: a different mask compared equal")
    if (matrix == reference(probe[:-1] + ("A" if probe[-1] != "A" else "B"), True)).all():
        raise AssertionError("negative control: a different text compared equal")
    for bad in ["A" * (CHARS + 1), "lower", "A\tB", "A~", "é"]:
        if draw(exe, [bad])[0][0]:
            raise AssertionError(f"encoder accepted {bad!r}")
    # Decoder input: a wrapped or padded text decodes the same; a truncated one is rejected.
    whole = record_texts[0]
    if decode.parse(f"  {whole[:100]}\r\n{whole[100:200]}\n\t{whole[200:]}\n ") != decode.parse(whole):
        raise AssertionError("decoder: a wrapped, padded text parsed differently")
    try:
        decode.parse(whole[:-1])
    except decode.DecodeError:
        pass
    else:
        raise AssertionError("decoder accepted a text without its closing '.'")
    print(f"crashqr PASS: {stats.symbols} symbols ({len(texts)} text, {len(record_texts)} records) bit-exact against segno "
          f"({stats.shipped_equal} equal to segno as shipped, {stats.aligned} byte-aligned-terminator cases equal with its "
          f"padding corrected), decoded equal by zxing-cpp {stats.zxing} and OpenCV {stats.opencv}; {len(sample)} 6x3 "
          f"renderings equal and decoded; 5 rejections, 2 negative controls; record lengths "
          f"{min(map(len, record_texts))}..{max(map(len, record_texts))} of {CHARS}; {time.time() - started:.0f} s")
    if scratch:
        scratch.cleanup()


if __name__ == "__main__":
    main()
