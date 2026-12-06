"""2D layouts (.brlyt inside the cg/2d/lyt archives): which images the layout's materials use, and how
each is wrapped. RLYT: u16 header size at 0xC, u16 section count at 0xE, then sections (tag, u32 size).
txl1: u16 count at +8, u32 name offsets from +0xC (relative to +0xC). mat1: u16 count at +8, u32
material offsets from +0xC (relative to the section); a material: name (0x14), colours (0x28), u32
flags at 0x3C (bits 0-3: texture maps), then 4-byte texture maps (u16 image, u8 wrap S, u8 wrap T;
the wrap's low 2 bits: 0 clamp, 1 repeat, 2 mirror)."""
import struct

WRAP = {0: "clamp", 1: "repeat", 2: "mirror"}


def wraps(buf):
    """{image file name (e.g. "SUB_005_freeW_corner.tpl"): {(wrap S, wrap T)}} for one .brlyt"""
    if buf[:4] != b"RLYT":
        raise ValueError("not a layout")
    hsize, nsec = struct.unpack_from(">HH", buf, 0xC)
    o, names, out = hsize, [], {}
    for _ in range(nsec):
        tag, size = buf[o:o + 4], struct.unpack_from(">I", buf, o + 4)[0]
        if tag == b"txl1":
            n, base = struct.unpack_from(">H", buf, o + 8)[0], o + 0xC
            for i in range(n):
                no = base + struct.unpack_from(">I", buf, base + 8 * i)[0]
                names.append(buf[no:buf.index(b"\0", no)].decode("ascii", "replace"))
        elif tag == b"mat1":
            for i in range(struct.unpack_from(">H", buf, o + 8)[0]):
                mo = o + struct.unpack_from(">I", buf, o + 0xC + 4 * i)[0]
                for k in range(struct.unpack_from(">I", buf, mo + 0x3C)[0] & 0xF):
                    img, ws, wt = struct.unpack_from(">HBB", buf, mo + 0x40 + 4 * k)
                    if img < len(names):
                        out.setdefault(names[img], set()).add((WRAP.get(ws & 3, "?"), WRAP.get(wt & 3, "?")))
        if size < 8:
            break
        o += size
    return out
