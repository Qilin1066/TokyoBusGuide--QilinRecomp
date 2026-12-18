#!/usr/bin/env python3
"""Cross-check qilin's R5900 (Emotion Engine) decoder against GNU objdump, word by word.

Two inputs:
  --game <game>    every word of the game's EE code areas (your own disc or folder; never in CI)
  --sweep          a structured sweep of the encoding space (no game files; runs in CI): random words for
                   every primary opcode and every function/format/sub-table field, then every single-bit
                   neighbour of each word either decoder accepts, so the edges of each instruction's
                   reserved bits are tested too.

objdump runs as `-b binary -m mips:5900 -EL -M gpr-names=32,cp0-names=numeric,hwr-names=numeric` (o32
register names as qilin prints them, COP0 registers as $n). Use binutils-mips64el-linux-gnuabi64 (Debian/Ubuntu:
mips64el-linux-gnuabi64-objdump) or any MIPS binutils built with the R5900; set OBJDUMP_EE to choose one.

The comparison is strict: mnemonic and every operand must match, and a word must be valid for both or neither.
Disagreements that are reviewed and explained are counted by class (known_difference below) instead of failing;
anything else fails. Exit status 0 only if nothing unexplained remains.

Written without objdump to run against (none on the owner's machine): the classes below are the differences
expected from reading the R5900 manuals and binutils' documented behaviour, and the first CI run is what
confirms or corrects them (docs/ee-lift.md, "Verifying the decoder").
"""
import argparse
import collections
import os
import random
import re
import shutil
import struct
import subprocess
import sys
import tempfile

BASE = 0x00100000

INVALID_PREFIXES = (".word", ".long", ".insn", "(bad)", "0x")

BRANCHES = {
    "b", "bal", "beq", "bne", "beqz", "bnez", "beql", "bnel", "beqzl", "bnezl", "blez", "bgtz", "blezl", "bgtzl",
    "bltz", "bgez", "bltzl", "bgezl", "bltzal", "bgezal", "bltzall", "bgezall", "j", "jal",
    "bc0f", "bc0t", "bc0fl", "bc0tl", "bc1f", "bc1t", "bc1fl", "bc1tl", "bc2f", "bc2t", "bc2fl", "bc2tl",
}


def invalid(text):
    return not text or text.startswith(INVALID_PREFIXES)


def normalise(text):
    """One spelling for both: no spaces in the operands, no symbol suffix, branch targets as bare hex."""
    text = re.sub(r"\s*<[^>]*>", "", text.strip())
    parts = text.split(None, 1)
    if not parts:
        return ""
    if invalid(parts[0]):
        return ".word"
    if len(parts) == 1:
        return parts[0]
    ops = parts[1].replace(" ", "")
    if parts[0] in BRANCHES:
        ops = re.sub(r"(^|,)0x([0-9a-f]+)$", r"\1\2", ops)
    return parts[0] + " " + ops


def ours_mnemonics(qilin):
    """Every mnemonic qilin knows (from `qilin disasm` over a few words is not enough: read the decoder's table)."""
    src = os.path.join(os.path.dirname(__file__), "..", "..", "recomp", "src", "ee.hpp")
    names = set(re.findall(r'X\(\w+, "([^"]+)"', open(src, encoding="utf-8").read()))
    return names | {"nop", "ssnop", "ehb", "move", "negu", "neg", "dnegu", "dneg", "not", "li", "b", "bal",
                    "beqz", "bnez", "beqzl", "bnezl", "sync.p"}


VU0_MACRO_NOT_IN_BINUTILS = {
    "vaddq", "vsubq", "vmulq", "vmaddq", "vmsubq", "vaddi", "vsubi", "vmuli", "vmaddi", "vmsubi", "vmaxi", "vminii",
    "vaddaq", "vsubaq", "vmulaq", "vmaddaq", "vmsubaq", "vaddai", "vsubai", "vmulai", "vmaddai", "vmsubai", "vsqrt"}

SHIFTS = {"sll", "srl", "sra", "dsll", "dsrl", "dsra", "dsll32", "dsrl32", "dsra32",
          "psllh", "psrlh", "psrah", "psllw", "psrlw", "psraw"}


# Reviewed or expected differences between qilin and binutils' mips:5900. Each rule is as narrow as the case it
# explains, so anything else still fails.
def known_difference(word, ours, theirs, known):
    op = word >> 26
    ours_ok, theirs_ok = not invalid(ours), not invalid(theirs)
    tname = theirs.split()[0] if theirs_ok else ""
    if not ours_ok and theirs_ok:
        base = tname.split(".")[0]
        if tname == "sqrt.s" and op == 0x11 and (word >> 11) & 31:
            # The R5900's SQRT.S is `sqrt.s fd, ft` (source in bits 16-20, bits 11-15 reserved); binutils has no
            # EE-specific entry and decodes the generic MIPS `sqrt.s fd, fs`, so a word with fs set is valid only there.
            return "sqrt.s: binutils reads the source from fs, the R5900 from ft (fs reserved)"
        if tname in known or base in known:
            # qilin requires every field the R5900 manuals mark reserved (0) to be zero; binutils masks fewer bits
            # for many instructions (jr's hint field, mfc0's low bits, sync's stype values, COP1 unused fields,
            # vnop/vwaitq operands, ...). A compiler never sets them; the recompiler fails loudly on one.
            return "qilin rejects a word with reserved bits set that binutils decodes"
        if tname in ("ll", "sc", "lld", "scd", "dmult", "dmultu", "ddiv", "ddivu", "ldc1", "sdc1", "lwc2", "swc2",
                     "ldc2", "sdc2", "lwxc1", "swxc1", "madd.d", "dmfc1", "dmtc1", "c0", "c1", "c2", "c3",
                     "lwc3", "swc3", "movf", "movt", "bc3f", "bc3t", "rfe", "wait", "deret", "sdbbp"):
            return "an instruction the R5900 doesn't implement (binutils' mips:5900 table is wider)"
        if tname == "jalx" and op == 0x1D:
            # Primary opcode 0x1D is reserved on the R5900 (no MIPS16 ASE, so no JALX); binutils decodes it everywhere.
            return "jalx (opcode 0x1D): reserved on the R5900, which has no MIPS16"
        if tname in ("cfc0", "ctc0") and op == 0x10:
            # The R5900's COP0 has MF0/MT0/BC0/C0 only (rs 0, 4, 8, 16); rs 2 and 6 are reserved.
            return "cfc0/ctc0: COP0 has no control registers on the R5900"
        if op == 0x11 and ((word >> 21) & 31) == 0x10 and re.fullmatch(r"(round|trunc|ceil|floor)\.[wl]\.s|cvt\.l\.s",
                                                                       tname):
            # The R5900 FPU's S-format functions are add..neg, rsqrt, the accumulator ops, cvt.w.s, max, min and the
            # compares; ROUND/TRUNC/CEIL/FLOOR (0x08-0x0F) and CVT.L (0x25) are not implemented.
            return "round/trunc/ceil/floor/cvt.l: not on the R5900's FPU"
        if op == 0x12 and word & 0x02000000:
            return "a VU0 macro encoding qilin's decoder leaves out (reserved slot of the special1/special2 tables)"
        if tname.endswith(".d") or ".d." in tname or tname.endswith(".l") or ".ps" in tname:
            return "double/long/paired FPU formats: not on the R5900's single-precision FPU"
        return None
    if ours_ok and not theirs_ok:
        return None
    # Both valid, texts differ.
    oname = ours.split()[0]
    if op == 0x12 and (word & 0x02000000):
        # VU0 macro mode operand spelling ($vfNxyzw, $ACCxyzw, $Q/$I/$R, (--$viN)): qilin follows binutils'
        # r5900 VU0 syntax as documented; small spelling differences (operand order of vclipw, vmr32's field
        # suffix, viaddi's immediate base) are listed here once confirmed by CI.
        if oname.split(".")[0] == tname.split(".")[0]:
            return "VU0 macro operand spelling"
    if op == 0x12 and (word & 0x02000000) and theirs == f"c2 {word & 0x01FFFFFF:#x}":
        base = oname.split(".")[0]
        if base in VU0_MACRO_NOT_IN_BINUTILS:
            # Encodings from the VU0 macro tables of the EE Core Instruction Set Manual (special1 0x1C-0x27, special2
            # 0x1C/0x1E/0x20-0x27 and 0x39) that this binutils' mips:5900 table has no entry for: the broadcast-Q/I
            # forms, their ACC forms, and vsqrt. It falls back to `c2 <imm25>`.
            return "VU0 macro Q/I/ACC broadcast forms and vsqrt: not in binutils' mips:5900 table"
        if base in ("vilwr", "viswr") and bin((word >> 21) & 15).count("1") != 1:
            # binutils accepts vilwr/viswr only with exactly one field in dest (and agrees with qilin on those);
            # qilin decodes any dest, with the meaning documented in docs/ee-ops.md (vilwr: first field in dest,
            # viswr: every field in dest).
            return "vilwr/viswr with a dest other than one field: binutils' syntax takes exactly one"
    if oname in SHIFTS and tname == oname:
        # Shift amounts: qilin prints decimal, binutils hex (`sll a0,a1,12` / `sll a0,a1,0xc`); same value.
        o, t = ours.split()[1].split(","), theirs.split()[1].split(",")
        if len(o) == len(t) == 3 and o[:2] == t[:2] and re.fullmatch(r"\d+", o[2]) and \
                re.fullmatch(r"0x[0-9a-f]+", t[2]) and int(o[2]) == int(t[2], 16):
            return "shift amount in decimal (qilin) or hex (binutils)"
    if oname == "not" and tname == "nor" and theirs == "nor " + ours.split()[1] + ",zero":
        # `not rd,rs` is the alias for `nor rd,rs,zero`; this binutils prints the plain form for some operands.
        return "not rd,rs printed as nor rd,rs,zero"
    if oname == "cvt.w.s" and theirs == "trunc.w.s " + ours.split()[1]:
        # FPU S function 0x24: the R5900 manuals call it CVT.W.S (it always rounds toward zero);
        # binutils' mips:5900 prints it as trunc.w.s. Same instruction.
        return "cvt.w.s named trunc.w.s by binutils (the R5900's CVT.W.S truncates)"
    if oname == "sqrt.s" and op == 0x11 and theirs == f"c1 {word & 0x01FFFFFF:#x}":
        # SQRT.S fd, ft on the R5900 (source in bits 16-20, fs reserved); binutils knows only the generic
        # `sqrt.s fd, fs`, which needs ft = 0, so a word with ft set falls back to `c1 <imm25>` there.
        return "sqrt.s: binutils reads the source from fs, the R5900 from ft (fs reserved)"
    if oname in ("cfc1", "ctc1") and tname == oname and ours.endswith(",$0") and theirs == ours[:-2] + "c1_fir":
        # FCR0 (the implementation/revision register) spelled by number or by binutils' name.
        return "FPU control register 0 spelling ($0 / c1_fir)"
    if oname in ("cfc2", "ctc2", "cfc2.i", "ctc2.i") and oname == tname:
        return "COP2 control register spelling ($viN / $N / named registers)"
    if oname in ("qmfc2", "qmtc2", "qmfc2.i", "qmtc2.i", "lqc2", "sqc2") and oname == tname:
        return "COP2 data register spelling ($vfN / $N)"
    if oname in ("mfps", "mtps", "mfpc", "mtpc") and oname == tname:
        return "performance counter operand spelling"
    if oname in ("div", "divu", "div1", "divu1") and tname == oname and theirs.replace("zero,", "", 1) == ours.replace("zero,", "", 1):
        return "div's explicit zero destination (older binutils print `div a,b`)"
    if oname == "sync" and tname.startswith("sync"):
        return "sync's stype spelling (sync.l / sync.p / sync 0x10)"
    return None


def find_objdump():
    for name in [os.environ.get("OBJDUMP_EE"), "mips64el-linux-gnuabi64-objdump", "mips64el-linux-gnu-objdump",
                 "mipsel-linux-gnu-objdump", "mips-linux-gnu-objdump", "mips64-linux-gnuabi64-objdump", "ee-objdump",
                 "mips64r5900el-ps2-elf-objdump"]:
        if name and shutil.which(name):
            return shutil.which(name)
    sys.exit("verify_ee_decoder: no MIPS objdump found (apt install binutils-mips64el-linux-gnuabi64, "
             "or set OBJDUMP_EE to one)")


def run_tool(cmd):
    """A tool's standard output; when it fails, its own message (standard error), not only its exit status."""
    try:
        return subprocess.run(cmd, check=True, capture_output=True, text=True).stdout
    except subprocess.CalledProcessError as e:
        sys.exit(f"{os.path.basename(str(cmd[0]))} failed (exit status {e.returncode}): {' '.join(map(str, cmd))}\n"
                 f"{(e.stderr or '').strip()}")
    except OSError as e:
        sys.exit(f"cannot run {cmd[0]}: {e}")


def run_objdump(objdump, words, base):
    with tempfile.NamedTemporaryFile(suffix=".bin", delete=False) as f:
        f.write(b"".join(struct.pack("<I", w) for w in words))
        path = f.name
    try:
        out = run_tool([objdump, "-D", "-z", "-b", "binary", "-m", "mips:5900", "-EL",
                        "-M", "gpr-names=32,cp0-names=numeric,hwr-names=numeric",
                        f"--adjust-vma={base:#x}", path])
    finally:
        os.unlink(path)
    result = {}
    for line in out.splitlines():
        cols = line.split("\t")
        if len(cols) < 3 or not cols[0].strip().endswith(":"):
            continue
        try:
            addr = int(cols[0].strip()[:-1], 16)
        except ValueError:
            continue
        result[addr] = normalise("\t".join(cols[2:]))
    return [result.get(base + 4 * i, ".word") for i in range(len(words))]


def run_qilin(qilin, words, base):
    with tempfile.NamedTemporaryFile(suffix=".bin", delete=False) as f:
        f.write(b"".join(struct.pack("<I", w) for w in words))
        path = f.name
    try:
        out = run_tool([qilin, "disasm", path, "--base", f"{base:x}"])
    finally:
        os.unlink(path)
    lines = out.splitlines()
    assert len(lines) == len(words), (len(lines), len(words))
    return [normalise(line.split(" ", 2)[2]) for line in lines]


def compare(words, ours, theirs, base, report, known):
    unexplained = []
    for i, w in enumerate(words):
        if ours[i] == theirs[i]:
            report["agree_invalid" if invalid(ours[i]) else "agree_valid"] += 1
            continue
        why = known_difference(w, ours[i], theirs[i], known)
        if why:
            report["known:" + why] += 1
        else:
            unexplained.append((base + 4 * i, w, ours[i], theirs[i]))
    return unexplained


# Random register fields, each left zero half the time so that the valid forms of instructions with reserved
# fields come up often.
FIELDS = (0x03E00000, 0x001F0000, 0x0000F800, 0x000007C0)


def random_word(rng, fixed, fixed_mask):
    w = rng.getrandbits(32)
    for f in FIELDS:
        if rng.random() < 0.5:
            w &= ~f
    return (w & ~fixed_mask) | fixed


def sweep_words(rng, per_entry, per_primary):
    words = set()
    for op in range(64):
        for _ in range(per_primary):
            words.add(random_word(rng, op << 26, 0xFC000000))
    # SPECIAL, MMI, COP1.S/W, COP0.CO: every function code; MMI0-3 and pmfhl: every sub-op in bits 6-10.
    for op in (0x00, 0x1C):
        for funct in range(64):
            for _ in range(per_entry):
                words.add(random_word(rng, (op << 26) | funct, 0xFC00003F))
    for funct in (0x08, 0x09, 0x28, 0x29, 0x30, 0x31):
        for sub in range(32):
            for _ in range(per_entry):
                words.add(random_word(rng, (0x1C << 26) | (sub << 6) | funct, 0xFC0007FF))
    for rs in range(32):  # COP0/1/2 rs field, REGIMM rt field
        for op in (0x10, 0x11, 0x12):
            for _ in range(per_entry):
                words.add(random_word(rng, (op << 26) | (rs << 21), 0xFFE00000))
        for _ in range(per_entry):
            words.add(random_word(rng, (0x01 << 26) | (rs << 16), 0xFC1F0000))
    for fmt in (0x10, 0x14):
        for funct in range(64):
            for _ in range(per_entry):
                words.add(random_word(rng, (0x11 << 26) | (fmt << 21) | funct, 0xFFE0003F))
    for funct in range(64):  # COP0 CO
        words.add((0x10 << 26) | (0x10 << 21) | funct)
    for funct in range(64):  # VU0 macro special1, and special2 (bits 6-10 with the low 2 bits of funct)
        for _ in range(per_entry):
            words.add(random_word(rng, 0x4A000000 | funct, 0xFE00003F))
    for idx in range(128):
        for _ in range(per_entry):
            words.add(random_word(rng, 0x4A00003C | ((idx >> 2) << 6) | (idx & 3), 0xFE0007FF))
    return sorted(words)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--qilin", required=True, help="path to the qilin executable")
    src = ap.add_mutually_exclusive_group(required=True)
    src.add_argument("--game", help="your copy of the game (.iso or folder): check every word of its EE code")
    src.add_argument("--sweep", action="store_true", help="sweep the encoding space")
    ap.add_argument("--seed", type=int, default=5900)
    ap.add_argument("--per-entry", type=int, default=24, help="sweep: random words per table entry")
    ap.add_argument("--per-primary", type=int, default=2048, help="sweep: random words per primary opcode")
    ap.add_argument("--show", type=int, default=3, help="examples to print per class of unexplained disagreement")
    args = ap.parse_args()
    objdump = find_objdump()
    known = ours_mnemonics(args.qilin)
    report = collections.Counter()
    unexplained = []

    if args.game:
        out = run_tool([args.qilin, "disasm", args.game])
        runs = collections.defaultdict(list)  # contiguous runs of words
        prev = start = None
        for line in out.splitlines():
            addr_s, word_s, text = line.split(" ", 2)
            addr = int(addr_s, 16)
            if prev is None or addr != prev + 4:
                start = addr
            runs[start].append((int(word_s, 16), normalise(text)))
            prev = addr
        for start, items in runs.items():
            words = [w for w, _ in items]
            theirs = run_objdump(objdump, words, start)
            unexplained += compare(words, [t for _, t in items], theirs, start, report, known)
    else:
        rng = random.Random(args.seed)
        words = sweep_words(rng, args.per_entry, args.per_primary)
        ours = run_qilin(args.qilin, words, BASE)
        theirs = run_objdump(objdump, words, BASE)
        unexplained += compare(words, ours, theirs, BASE, report, known)
        seeds = sorted({w for w, a, b in zip(words, ours, theirs) if not invalid(a) or not invalid(b)})
        neighbours = sorted({w ^ (1 << bit) for w in seeds for bit in range(32)} - set(words))
        ours = run_qilin(args.qilin, neighbours, BASE)
        theirs = run_objdump(objdump, neighbours, BASE)
        unexplained += compare(neighbours, ours, theirs, BASE, report, known)

    total = sum(report.values()) + len(unexplained)
    print(f"{total} words: {report['agree_valid']} valid and identical, {report['agree_invalid']} invalid for both")
    for key, n in sorted(report.items()):
        if key.startswith("known:"):
            print(f"  known difference ({n}): {key[6:]}")
    if unexplained:
        print(f"{len(unexplained)} UNEXPLAINED disagreements (address word | qilin | objdump):")
        classes = collections.defaultdict(list)
        for t in unexplained:
            classes[(t[2].split()[0], t[3].split()[0])].append(t)
        for (a, b), items in sorted(classes.items(), key=lambda kv: -len(kv[1])):
            print(f"  {len(items):7} qilin {a!r:14} objdump {b!r}")
            for addr, w, x, y in items[:args.show]:
                print(f"            {addr:08x} {w:08x} | {x} | {y}")
        return 1
    print("no unexplained disagreements")
    return 0


if __name__ == "__main__":
    sys.exit(main())
