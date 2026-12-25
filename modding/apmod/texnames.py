"""Readable texture names: every texture in the game's files named after where it is stored, e.g.
"cg/3d/fld/fld_p/FLD011/T_flower_A" for Dolphin's "tex1_256x256_bfd2ea753af39eee_14". The native port
reads texture-pack files under either name. The rules match the port's
nWiiRuntime/src/hle/texture_names.cpp (keep them in step):

  base = the file's path under files/ without its extension
  TPL file                  base            (base_<i> when the TPL holds more than one image)
  U8 archive (.arc)         base/<member path without extension>, then by the member's own kind
  pBin (.cmp .pBin .dpt...) FTEX chunks: base/<texture file name from the FNTD names (characters other
                            than A-Z a-z 0-9 _ - . made "_"), else its number>
                            (a second FTEX chunk: base/<n>/...); TPL chunks base/<n>; nested pBins
                            base/<n>, or in a crop archive (DAT + CMP chunks) base/<model number>
                            (base/<group>_<number> for groups other than 0)
  FIPA (.tex)               base/<section number>
  font (.brfna, .brfnt)     base/<glyph sheet number> (an archived font's sheets decompressed first)
  effect bank (.breft)      base/<texture name> (made safe as for pBins), e.g. cg/effect/EFF_SYS/sys_012
  sys/main.dol (the game's program, next to files/): every TPL built into it, sys/main/<k> (k = 0, 1...
                            in file order; the one there is the sky and circus picture shown at launch)

Dolphin's name: "<w>x<h>_<XXH64 of the level-0 data>[_<XXH64 of the palette entries the texture
uses, lowest to highest index>]_<format>", XXH64 with seed 0.
"""
import os
import re
import struct

from . import model, tpl, u8

KINDS = {".tpl", ".arc", ".cmp", ".pbin", ".dpt", ".drm", ".dob", ".tex", ".ptex", ".brfna", ".brfnt", ".breft"}


def _xxh64(data):
    try:
        import xxhash
    except ImportError:
        raise SystemExit("this needs the xxhash module: pip install xxhash")
    return xxhash.xxh64(data, seed=0).hexdigest()


def dolphin_name(fmt, w, h, data, pal):
    if fmt in tpl.PALETTED and pal is not None:
        if fmt == 8:
            idx = [v for b in data for v in (b >> 4, b & 15)]
        elif fmt == 9:
            idx = list(data)
        else:
            idx = [(data[i] << 8 | data[i + 1]) & 0x3FFF for i in range(0, len(data) - 1, 2)]
        lo, hi = (min(idx), max(idx)) if idx else (0, 0)
        p = bytes(pal) + bytes(max(0, 2 * (hi + 1) - len(pal)))
        return f"{w}x{h}_{_xxh64(data)}_{_xxh64(p[2 * lo:2 * (hi + 1)])}_{fmt}"
    return f"{w}x{h}_{_xxh64(data)}_{fmt}"


# readable name -> (wrap S, wrap T) from its TPL image header (0 clamp, 1 repeat, 2 mirror); the game
# doesn't always use it (3D models repeat, layouts set their own), see pack-wrap
TPL_WRAP = {}


def _tpl(buf, off, name, out):
    try:
        imgs = tpl.parse_tpl(buf, off)
    except (ValueError, struct.error):
        return
    count, table = struct.unpack_from(">II", buf, off + 4)
    for i, fmt, w, h, data, pal, pal_fmt, _ in imgs:
        nm = name if len(imgs) == 1 else f"{name}_{i}"
        out.append((nm, (fmt, w, h, data, pal, pal_fmt)))
        ih = struct.unpack_from(">I", buf, off + table + 8 * i)[0]
        TPL_WRAP[nm] = struct.unpack_from(">II", buf, off + ih + 0xC)


def _safe(name):
    """A model's texture name as a file name: characters other than letters, digits, "_", "-" and "."
    become "_" (some are like "temp:komono:file1")."""
    return re.sub(r"[^A-Za-z0-9_.-]", "_", name) if name else name


def _ftex(buf, off, base, names, out):
    for k, (tag, so, size) in enumerate(model.fipa_sections(buf, off) or []):
        nm = _safe(names.get(k)) if names else None
        _tpl(buf, so, f"{base}/{nm or k}", out)


def _fipa_kind(buf, off):
    return buf[off + 4:off + 8].rstrip(b"\0 ")


def _pbin(buf, base, out):
    try:
        ch = model.chunks(buf)
    except (ValueError, struct.error):
        return
    names = {}
    for tag, off, size in ch:
        if buf[off:off + 4] == b"FIPA" and _fipa_kind(buf, off) == b"FMS":
            by = {t: o for t, o, _ in model.fipa_sections(buf, off) or []}
            if "FNTD" in by:
                try:
                    names = model.parse_names(buf, by["FNTD"]).get("texture_files", {})
                except (ValueError, struct.error, IndexError):
                    names = {}
                break
    ids = None
    if len(ch) > 1 and ch[0][0] == "DAT" and all(t == "CMP" for t, _, _ in ch[1:]):
        n = struct.unpack_from(">I", buf, ch[0][1])[0]
        if n == len(ch) - 1:
            ids = struct.unpack_from(f">{n}I", buf, ch[0][1] + 4)
    nf = nt = npb = 0
    for k, (tag, off, size) in enumerate(ch):
        if buf[off:off + 4] == b"FIPA" and _fipa_kind(buf, off) == b"FTEX":
            _ftex(buf, off, f"{base}/{nf}" if nf else base, None if nf else names, out)
            nf += 1
        elif buf[off:off + 4] == tpl.TPL_MAGIC:
            _tpl(buf, off, f"{base}/{nt}", out)
            nt += 1
        elif buf[off:off + 4] == b"pBin":
            if ids:
                i = ids[k - 1]
                sub = f"{i >> 16}_{i & 0xFFFF}" if i >> 16 else str(i & 0xFFFF)
            else:
                sub = str(npb)
            _pbin(buf[off:off + size], f"{base}/{sub}", out)
            npb += 1


def _huffman(buf, off):
    """Nintendo CX Huffman data (header byte 0x2X, X = 4 or 8 bits a symbol) at buf[off:] -> bytes."""
    hdr = struct.unpack_from("<I", buf, off)[0]
    bits, size = hdr & 0xF, hdr >> 8
    if hdr & 0xF0 != 0x20 or bits not in (4, 8):
        raise ValueError("not Huffman data")
    tree = off + 4
    pos, cur, out, acc, nacc = tree + (buf[tree] + 1) * 2, tree + 1, bytearray(), 0, 0
    while len(out) < size:
        word = struct.unpack_from("<I", buf, pos)[0]
        pos += 4
        for i in range(31, -1, -1):
            bit, node = (word >> i) & 1, buf[cur]
            nxt = (cur & ~1) + (node & 0x3F) * 2 + 2 + bit
            if node & (0x80 >> bit):  # (bit 7: the left child is a symbol, bit 6: the right one)
                acc |= buf[nxt] << nacc
                nacc += bits
                if nacc == 8:
                    out.append(acc)
                    acc = nacc = 0
                    if len(out) >= size:
                        break
                cur = tree + 1
            else:
                cur = nxt
    return bytes(out)


def _font(buf, base, out):
    """Glyph sheets of an NW4R font: RFNT, or RFNA (each sheet Huffman-compressed after a u32 size)."""
    archived = buf[:4] == b"RFNA"
    n, o = struct.unpack_from(">H", buf, 0xE)[0], 0x10
    for _ in range(n):
        tag, size = buf[o:o + 4], struct.unpack_from(">I", buf, o + 4)[0]
        if tag == b"TGLP":
            ssize, count, fmt, _, _, w, h, img = struct.unpack_from(">IHHHHHHI", buf, o + 12)
            p = img
            for k in range(count):
                if archived:
                    csize = struct.unpack_from(">I", buf, p)[0]
                    data = _huffman(buf, p + 4) if fmt & 0x8000 else buf[p + 4:p + 4 + ssize]
                    p += 4 + csize
                else:
                    data = buf[p:p + ssize]
                    p += ssize
                f = fmt & 0x7FFF
                if f in tpl.FORMATS and len(data) >= tpl.tex_size(f, w, h):
                    out.append((f"{base}/{k}", (f, w, h, bytes(data[:tpl.tex_size(f, w, h)]), None, None)))
            return
        if size < 8:
            return
        o += size


def _breft(buf, base, out):
    """NW4R effect texture bank (REFT, versions 10 and 11): named textures, each a 0x20 (v10) or 0x40
    (v11) byte header (+4 u16 width, height, u32 data size, u8 format, palette format, u16 palette
    entries), then the data and its palette."""
    hdr = 0x20 if buf[7] < 11 else 0x40
    table = 0x18 + struct.unpack_from(">I", buf, 0x18)[0]
    count = struct.unpack_from(">H", buf, table + 4)[0]
    p = table + 8
    for _ in range(count):
        nlen = struct.unpack_from(">H", buf, p)[0]
        name = buf[p + 2:p + 2 + nlen].split(b"\0")[0].decode("ascii", "replace")
        off = struct.unpack_from(">I", buf, p + 2 + nlen)[0]
        p += 2 + nlen + 8
        t = table + off
        w, h, dsize, fmt, pfmt, pcnt = struct.unpack_from(">HHIBBH", buf, t + 4)
        if fmt not in tpl.FORMATS or not (1 <= w <= 1024 and 1 <= h <= 1024):
            continue
        size = tpl.tex_size(fmt, w, h)
        if t + hdr + size > len(buf):
            continue
        data = bytes(buf[t + hdr:t + hdr + size])
        pal = bytes(buf[t + hdr + dsize:t + hdr + dsize + pcnt * 2]) if fmt in tpl.PALETTED else None
        out.append((f"{base}/{_safe(name)}", (fmt, w, h, data, pal, pfmt if pal else None)))


def _any(buf, base, out):
    if buf[:4] == tpl.TPL_MAGIC:
        _tpl(buf, 0, base, out)
    elif buf[:4] == b"U\xaa8-":
        for p, o, s in u8.files(buf):
            _any(buf[o:o + s], base + "/" + os.path.splitext(p)[0], out)
    elif buf[:4] == b"pBin":
        _pbin(buf, base, out)
    elif buf[:4] == b"FIPA" and _fipa_kind(buf, 0) == b"FTEX":
        _ftex(buf, 0, base, None, out)
    elif buf[:4] == b"REFT":
        try:
            _breft(buf, base, out)
        except (struct.error, IndexError):
            pass
    elif buf[:4] in (b"RFNT", b"RFNA"):
        try:
            _font(buf, base, out)
        except (ValueError, struct.error, IndexError):
            pass


def textures(files_root):
    """[(readable name, (fmt, w, h, data, palette, palette format))] for every texture in the game's files."""
    out = []
    for dp, dirs, fs in os.walk(files_root):
        dirs.sort()
        for f in sorted(fs):
            if os.path.splitext(f)[1].lower() not in KINDS:
                continue
            p = os.path.join(dp, f)
            with open(p, "rb") as fh:
                buf = fh.read()
            _any(buf, os.path.splitext(os.path.relpath(p, files_root))[0].replace(os.sep, "/"), out)
    out += _dol_images(os.path.join(os.path.dirname(os.path.abspath(files_root)), "sys", "main.dol"))
    return out


def _dol_images(path):
    """The TPLs built into the game's program, as sys/main/<k>"""
    if not os.path.isfile(path):
        return []
    with open(path, "rb") as fh:
        buf = fh.read()
    out, k, pos = [], 0, buf.find(tpl.TPL_MAGIC)
    while pos >= 0:
        mine = []
        if pos % 4 == 0:  # (the program's data is 4-byte aligned; the port looks only there too)
            _tpl(buf, pos, f"sys/main/{k}", mine)
        if mine:
            out += mine
            k += 1
        pos = buf.find(tpl.TPL_MAGIC, pos + 4)
    return out


def _rank(name):
    """Sort key for the name to show when one image is stored in several places: a named texture
    before a numbered one, the shared cg/ folders before the per-language copies (English first),
    then the shortest."""
    last = name.rsplit("/", 1)[-1]
    lang = name.startswith("cg_la/") or name.startswith("event_la/") or "/param_la/" in name
    return (last.isdigit(), lang and "/eng/" not in name, lang, len(name), name)


def by_dolphin_name(files_root, stopped=lambda: False):
    """{Dolphin name: (best readable name, [all its readable names], texture)}; stopped() is asked on
    the way: True gives up (InterruptedError)"""
    groups = {}
    for name, tex in textures(files_root):
        if stopped():
            raise InterruptedError
        fmt, w, h, data, pal, _ = tex
        groups.setdefault(dolphin_name(fmt, w, h, data, pal), (tex, []))[1].append(name)
    return {k: (min(v[1], key=_rank), sorted(v[1]), v[0]) for k, v in groups.items()}
