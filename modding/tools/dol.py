"""Reverse-engineering helpers for main.dol (USA RBIEE9): address mapping, a small PowerPC disassembler,
call-site search and the game's file table. Reads the DOL from the extracted disc; contains no game data.

    python3 -i tools/dol.py            then e.g. show(0x80116e6c, 40), callers(0x80116984), files()[9794]
Set APMOD_DOL to the main.dol path if it isn't in the default place.
"""
import os
import struct

DOL = os.environ["APMOD_DOL"]   # the extracted disc's sys/main.dol
D = open(DOL, "rb").read()
_offs = struct.unpack_from(">18I", D, 0)
_addrs = struct.unpack_from(">18I", D, 0x48)
_sizes = struct.unpack_from(">18I", D, 0x90)
SECS = [(o, a, s, i < 7) for i, (o, a, s) in enumerate(zip(_offs, _addrs, _sizes)) if s]   # (offset, addr, size, is_text)


def a2o(a):
    for so, sa, ss, _ in SECS:
        if sa <= a < sa + ss:
            return so + a - sa


def o2a(o):
    for so, sa, ss, _ in SECS:
        if so <= o < so + ss:
            return sa + o - so


def word(a):
    return struct.unpack_from(">I", D, a2o(a))[0]


def cstr(a):
    o = a2o(a)
    return D[o:D.index(b"\0", o)].decode("latin1")


def s16(x):
    return x - 0x10000 if x & 0x8000 else x


_D = {14: "addi", 15: "addis", 32: "lwz", 33: "lwzu", 34: "lbz", 35: "lbzu", 36: "stw", 37: "stwu", 38: "stb",
      39: "stbu", 40: "lhz", 41: "lhzu", 42: "lha", 43: "lhau", 44: "sth", 45: "sthu", 46: "lmw", 47: "stmw",
      48: "lfs", 49: "lfsu", 50: "lfd", 51: "lfdu", 52: "stfs", 53: "stfsu", 54: "stfd", 55: "stfdu",
      7: "mulli", 8: "subfic", 12: "addic", 13: "addic.", 24: "ori", 25: "oris", 26: "xori", 27: "xoris", 28: "andi.",
      29: "andis.", 10: "cmplwi", 11: "cmpwi"}
_X = {266: "add", 40: "subf", 235: "mullw", 444: "or", 0: "cmpw", 32: "cmplw", 339: "mfspr", 467: "mtspr",
      491: "divw", 459: "divwu", 24: "slw", 536: "srw", 792: "sraw", 824: "srawi", 28: "and", 60: "andc", 316: "xor",
      124: "nor", 922: "extsh", 954: "extsb", 23: "lwzx", 87: "lbzx", 279: "lhzx", 343: "lhax", 151: "stwx",
      215: "stbx", 407: "sthx", 8: "subfc", 136: "subfe", 104: "neg", 26: "cntlzw", 19: "mfcr", 535: "lfsx",
      663: "stfsx", 10: "addc", 138: "adde", 202: "addze", 200: "subfze", 75: "mulhw", 11: "mulhwu"}


def dis(a):
    w = word(a)
    op, rd, ra, rb, imm = w >> 26, (w >> 21) & 31, (w >> 16) & 31, (w >> 11) & 31, s16(w & 0xFFFF)
    if op == 18:
        li = w & 0x3FFFFFC
        li = li - 0x4000000 if li & 0x2000000 else li
        return f"b{'l' if w & 1 else ''} {((0 if w & 2 else a) + li) & 0xFFFFFFFF:08x}"
    if op == 16:
        return f"bc {rd},{ra},{(a + s16(w & 0xFFFC)) & 0xFFFFFFFF:08x}"
    if op in (10, 11):
        return f"{_D[op]} cr{rd >> 2},r{ra},{imm if op == 11 else w & 0xFFFF}"
    if op in (24, 25, 26, 27, 28, 29):
        if w == 0x60000000:
            return "nop"
        return f"{_D[op]} r{ra},r{rd},0x{w & 0xFFFF:x}"
    if op in (14, 15) and ra == 0:
        return f"{'li' if op == 14 else 'lis'} r{rd},{imm if op == 14 else hex(w & 0xFFFF)}"
    if op in _D:
        f = "f" if 48 <= op <= 55 else "r"
        if op >= 32:
            return f"{_D[op]} {f}{rd},{imm}(r{ra})"
        return f"{_D[op]} r{rd},r{ra},{imm}"
    if op == 31:
        xo = (w >> 1) & 0x3FF
        if xo == 444 and rd == rb:
            return f"mr r{ra},r{rd}"
        if xo in (444, 28, 60, 316, 124, 24, 536, 792, 824, 922, 954, 26):    # rA = rS op rB
            return f"{_X[xo]} r{ra},r{rd},{rb if xo == 824 else 'r%d' % rb}"
        if xo in (339, 467):
            spr = ((w >> 16) & 31) | (((w >> 11) & 31) << 5)
            return f"{_X[xo]} r{rd},{ {8: 'lr', 9: 'ctr', 1: 'xer'}.get(spr, spr)}"
        return f"{_X.get(xo, f'x{xo}')} r{rd},r{ra},r{rb}"
    if op == 21:
        return f"rlwinm r{ra},r{rd},{rb},{(w >> 6) & 31},{(w >> 1) & 31}"
    if op == 19:
        return {0x4E800020: "blr", 0x4E800420: "bctr", 0x4E800421: "bctrl", 0x4E800021: "blrl"}.get(w, f"op19 {(w >> 1) & 0x3FF}")
    if op == 59 or op == 63:
        return f"fp {op}/{(w >> 1) & 0x3FF} f{rd},f{ra},f{rb}"
    return f".word {w:08x}"


def show(a, n=30):
    for i in range(n):
        print(f"{a + 4 * i:08x}  {dis(a + 4 * i)}")


def text_words():
    for so, sa, ss, t in SECS:
        if t:
            for o in range(so, so + ss, 4):
                yield sa + o - so, struct.unpack_from(">I", D, o)[0]


def callers(target):
    out = []
    for a, w in text_words():
        if w >> 26 == 18 and w & 1:
            li = w & 0x3FFFFFC
            li = li - 0x4000000 if li & 0x2000000 else li
            if (a + li) & 0xFFFFFFFF == target:
                out.append(a)
    return out


def immediates(values, ops=(14, 10, 11, 7)):
    """Code addresses using one of these 16-bit immediates (li/addi/cmpwi/cmplwi/mulli by default)."""
    values = set(values)
    return [(a, dis(a)) for a, w in text_words() if w >> 26 in ops and (w & 0xFFFF) in values]


def pointers_to(lo, hi):
    """Data words holding a pointer into [lo, hi)."""
    out = []
    for so, sa, ss, t in SECS:
        for o in range(so, so + ss, 4):
            v = struct.unpack_from(">I", D, o)[0]
            if lo <= v < hi:
                out.append((sa + o - so, v))
    return out


FILE_TABLE, FILE_COUNT, DIR_TABLE, DIR_COUNT = 0x80431340, 19577, 0x8047DAD0, 491


def files():
    """main.dol's file table (every file on the disc, by number): [(dir, name)]."""
    dirs = [cstr(word(DIR_TABLE + 4 * i)) for i in range(DIR_COUNT)]
    return [(dirs[word(FILE_TABLE + 16 * i + 12)], cstr(word(FILE_TABLE + 16 * i))) for i in range(FILE_COUNT)]
