"""Convert main.dol to a minimal big-endian PowerPC ELF so Ghidra can import it at the right addresses.

    python3 tools/dol2elf.py [main.dol] [out.elf]      (defaults: APMOD_DOL, ghidra/main.elf)
The ELF holds the game's code: keep it (and the ghidra/ project) local, never share or commit it.
"""
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(__file__))


def convert(dol_bytes):
    offs = struct.unpack_from(">18I", dol_bytes, 0)
    addrs = struct.unpack_from(">18I", dol_bytes, 0x48)
    sizes = struct.unpack_from(">18I", dol_bytes, 0x90)
    bss_addr, bss_size, entry = struct.unpack_from(">3I", dol_bytes, 0xD8)
    secs = [(f".text{i}" if i < 7 else f".data{i - 7}", addrs[i], dol_bytes[offs[i]:offs[i] + sizes[i]], i < 7)
            for i in range(18) if sizes[i]]

    # .bss in a DOL overlaps the small data sections (.sdata/.sdata2 sit inside it); emit only the gaps.
    bss = []
    cur, end = bss_addr, bss_addr + bss_size
    for _, a, data, _ in sorted(secs, key=lambda s: s[1]):
        if a + len(data) <= cur or a >= end:
            continue
        if a > cur:
            bss.append((cur, a - cur))
        cur = max(cur, a + len(data))
    if cur < end:
        bss.append((cur, end - cur))

    names = [""] + [s[0] for s in secs] + [f".bss{i}" for i in range(len(bss))] + [".shstrtab"]
    shstr = b"\0" + b"".join(n.encode() + b"\0" for n in names[1:])
    name_off = {n: shstr.index(b"\0" + n.encode() + b"\0") + 1 for n in names[1:]}

    nph = len(secs) + len(bss)
    data_off = 0x34 + 32 * nph
    body, phdrs, shdrs = bytearray(), [], [b"\0" * 40]
    for name, a, data, is_text in secs:
        off = data_off + len(body)
        body += data
        while len(body) % 4:
            body += b"\0"
        flags = 5 if is_text else 6                                   # R+X / R+W
        phdrs.append(struct.pack(">8I", 1, off, a, a, len(data), len(data), flags, 4))
        shdrs.append(struct.pack(">10I", name_off[name], 1, 6 if is_text else 3, a, off, len(data), 0, 0, 4, 0))
    for i, (a, size) in enumerate(bss):
        phdrs.append(struct.pack(">8I", 1, data_off + len(body), a, a, 0, size, 6, 4))
        shdrs.append(struct.pack(">10I", name_off[f".bss{i}"], 8, 3, a, data_off + len(body), size, 0, 0, 4, 0))
    shstr_off = data_off + len(body)
    body += shstr
    while len(body) % 4:
        body += b"\0"
    shdrs.append(struct.pack(">10I", name_off[".shstrtab"], 3, 0, 0, shstr_off, len(shstr), 0, 0, 1, 0))
    sh_off = data_off + len(body)

    ehdr = b"\x7fELF\x01\x02\x01" + b"\0" * 9 + struct.pack(
        ">2H5I6H", 2, 20, 1, entry, 0x34, sh_off, 0, 0x34, 32, nph, 40, len(shdrs), len(shdrs) - 1)
    return ehdr + b"".join(phdrs) + bytes(body) + b"".join(shdrs)


if __name__ == "__main__":
    import dol
    src = sys.argv[1] if len(sys.argv) > 1 else dol.DOL
    out = sys.argv[2] if len(sys.argv) > 2 else os.path.join(os.path.dirname(__file__), "..", "ghidra", "main.elf")
    os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
    with open(src, "rb") as f:
        elf = convert(f.read())
    with open(out, "wb") as f:
        f.write(elf)
    print(f"wrote {out} ({len(elf)} bytes)")
