"""Disassemble part of main.dol: python3 tools/dol_dis.py START [END|+LEN] [DOL]

Addresses in hex (0x8xxxxxxx). Uses llvm-objdump (PowerPC 750); bl targets are shown as addresses.
"""
import os
import struct, subprocess, sys, tempfile, os

dol = sys.argv[3] if len(sys.argv) > 3 else os.environ["AP_DOL"]
start = int(sys.argv[1], 16)
end = sys.argv[2] if len(sys.argv) > 2 else "+0x100"
end = start + int(end[1:], 16) if end.startswith("+") else int(end, 16)
d = open(dol, "rb").read()
offs = struct.unpack(">18I", d[0:72]); addrs = struct.unpack(">18I", d[72:144]); sizes = struct.unpack(">18I", d[144:216])
for o, a, s in zip(offs, addrs, sizes):
    if s and a <= start < a + s:
        blob = d[o + start - a: o + min(end, a + s) - a]
        break
else:
    sys.exit("address not in a DOL section")
with tempfile.TemporaryDirectory() as t:
    raw, elf = os.path.join(t, "code.bin"), os.path.join(t, "code.elf")
    open(raw, "wb").write(blob)
    subprocess.run(["llvm-objcopy", "-I", "binary", "-O", "elf32-powerpc", "--rename-section", ".data=.text,code",
                    raw, elf], check=True)
    out = subprocess.run(["llvm-objdump", "-d", "--triple=powerpc-unknown-unknown", "--mcpu=750", "--no-show-raw-insn",
                          elf],
                         capture_output=True, text=True).stdout
    import re
    for line in out.splitlines():
        m = re.match(r"\s*([0-9a-f]+):\s+(.*)", line)
        if not m:
            continue
        text = re.sub(r"\s*<_binary_[^>]*>", "", m.group(2)).replace("\t", " ")
        # branch targets come out relative to the blob: rebase them
        b = re.match(r"(b\w*\s+(?:\d+,\s*)?)0x([0-9a-f]+)$", text)
        if b:
            text = b.group(1) + "%08X" % ((int(b.group(2), 16) + start) & 0xFFFFFFFF)
        print(f"{int(m.group(1), 16) + start:08X}  {text}")
