"""U8 archives (.arc: 2D layouts in cg/2d/lyt and cg_la/2d/<lang>/<gender>/lyt hold their images as
arc/timg/*.tpl). Only in-place replacement is supported: the new file must be exactly as long as the
old one (a TPL re-encoded at the same size and format always is)."""
import struct


def files(buf):
    """[(path, offset, size)] of every file in the archive."""
    if buf[:4] != b"\x55\xAA\x38\x2D":
        raise ValueError("not a U8 archive")
    root = struct.unpack_from(">I", buf, 4)[0]
    total = struct.unpack_from(">I", buf, root + 8)[0]
    strtab = root + total * 12

    def name(o):
        return buf[strtab + o:buf.index(b"\0", strtab + o)].decode("ascii", "replace")
    out, stack = [], []
    for i in range(1, total):
        t_no, off, size = struct.unpack_from(">3I", buf, root + 12 * i)
        while stack and i >= stack[-1][1]:
            stack.pop()
        nm = name(t_no & 0xFFFFFF)
        full = "/".join([s[0] for s in stack] + [nm])
        if t_no >> 24 == 1:
            stack.append((nm, size))
        else:
            out.append((full, off, size))
    return out


def find(buf, name):
    """(offset, size) of the file whose name (or path ending) is name."""
    hits = [(o, s) for p, o, s in files(buf) if p == name or p.endswith("/" + name)]
    if len(hits) != 1:
        raise ValueError(f"{name}: {'not found' if not hits else 'ambiguous'} in the archive")
    return hits[0]


def replace(buf, name, data):
    off, size = find(buf, name)
    if len(data) != size:
        raise ValueError(f"{name}: new data is {len(data)} bytes, the archive's is {size}")
    out = bytearray(buf)
    out[off:off + size] = data
    return bytes(out)
