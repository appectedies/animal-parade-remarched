"""GameCube/Wii TPL texture decoding, shared with the texture extractor in
"Animal Parade Texture Extraction/tools/extract_textures.py" (same code, without the
Dolphin texture-pack naming)."""

import struct

import numpy as np

TPL_MAGIC = b"\x00\x20\xaf\x30"

# format id -> (name, block width, block height, bits per pixel)
FORMATS = {
    0x0: ("I4", 8, 8, 4),
    0x1: ("I8", 8, 4, 8),
    0x2: ("IA4", 8, 4, 8),
    0x3: ("IA8", 4, 4, 16),
    0x4: ("RGB565", 4, 4, 16),
    0x5: ("RGB5A3", 4, 4, 16),
    0x6: ("RGBA8", 4, 4, 32),
    0x8: ("C4", 8, 8, 4),
    0x9: ("C8", 8, 4, 8),
    0xA: ("C14X2", 4, 4, 16),
    0xE: ("CMPR", 8, 8, 4),
}
PALETTED = {0x8, 0x9, 0xA}


def tex_size(fmt, w, h):
    _, bw, bh, bpp = FORMATS[fmt]
    pw = (w + bw - 1) // bw * bw
    ph = (h + bh - 1) // bh * bh
    return pw * ph * bpp // 8


# ---------------------------------------------------------------- decoding

def untile(vals, w, h, bw, bh):
    """vals: per-pixel array in GX block order -> (h, w, ...) image."""
    bx = (w + bw - 1) // bw
    by = (h + bh - 1) // bh
    extra = vals.shape[1:]
    a = vals.reshape((by, bx, bh, bw) + extra)
    a = a.swapaxes(1, 2).reshape((by * bh, bx * bw) + extra)
    return a[:h, :w]


def nibbles(b):
    out = np.empty(b.size * 2, np.uint8)
    out[0::2] = b >> 4
    out[1::2] = b & 0xF
    return out


def c565(v):
    r = (v >> 11) & 0x1F
    g = (v >> 5) & 0x3F
    b = v & 0x1F
    return np.stack([(r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2),
                     np.full_like(v, 255)], -1).astype(np.uint8)


def c5a3(v):
    v = v.astype(np.uint32)
    opaque = (v & 0x8000) != 0
    r5 = (v >> 10) & 0x1F; g5 = (v >> 5) & 0x1F; b5 = v & 0x1F
    r4 = (v >> 8) & 0xF; g4 = (v >> 4) & 0xF; b4 = v & 0xF
    a3 = (v >> 12) & 0x7
    r = np.where(opaque, (r5 << 3) | (r5 >> 2), r4 * 17)
    g = np.where(opaque, (g5 << 3) | (g5 >> 2), g4 * 17)
    b = np.where(opaque, (b5 << 3) | (b5 >> 2), b4 * 17)
    a = np.where(opaque, 255, (a3 << 5) | (a3 << 2) | (a3 >> 1))
    return np.stack([r, g, b, a], -1).astype(np.uint8)


def cia8(v):
    a = (v >> 8).astype(np.uint8)
    i = (v & 0xFF).astype(np.uint8)
    return np.stack([i, i, i, a], -1)


def palette_rgba(pal_bytes, pal_fmt):
    v = np.frombuffer(pal_bytes, ">u2")
    return {0: cia8, 1: c565, 2: c5a3}.get(pal_fmt, c5a3)(v)


def decode_cmpr(data, w, h):
    # 8x8 block = 2x2 DXT1 sub-blocks of 8 bytes each
    blk = np.frombuffer(data, np.uint8).reshape(-1, 8)
    c0 = (blk[:, 0].astype(np.uint16) << 8) | blk[:, 1]
    c1 = (blk[:, 2].astype(np.uint16) << 8) | blk[:, 3]
    p0 = c565(c0).astype(np.int32)
    p1 = c565(c1).astype(np.int32)
    # GX hardware blends 5/8 + 3/8 (matches Dolphin); 3-colour mode index 3 is
    # the average colour with zero alpha
    four = (c0 > c1)[:, None]
    avg = (p0 + p1) // 2
    p2 = np.where(four, (p0 * 5 + p1 * 3) >> 3, avg)
    p3 = np.where(four, (p0 * 3 + p1 * 5) >> 3, avg)
    p3[:, 3] = np.where(four[:, 0], 255, 0)
    pal = np.stack([p0, p1, p2, p3], 1).astype(np.uint8)  # (n,4,4)
    idx = blk[:, 4:8]
    sh = np.array([6, 4, 2, 0], np.uint8)
    ind = (idx[:, :, None] >> sh) & 3  # (n,4 rows,4 cols)
    px = pal[np.arange(len(blk))[:, None, None], ind]  # (n,4,4,4)
    # arrange sub-blocks: per 8x8 block order is TL, TR, BL, BR
    bx = (w + 7) // 8
    by = (h + 7) // 8
    px = px.reshape(by, bx, 2, 2, 4, 4, 4)  # by,bx,sy,sx,row,col,c
    px = px.transpose(0, 2, 4, 1, 3, 5, 6).reshape(by * 8, bx * 8, 4)
    return px[:h, :w]


def decode(fmt, data, w, h, pal=None, pal_fmt=None):
    name, bw, bh, bpp = FORMATS[fmt]
    if fmt == 0xE:
        return decode_cmpr(data, w, h)
    b = np.frombuffer(data, np.uint8)
    if fmt == 0x6:
        # each 4x4 block: 32 bytes AR pairs then 32 bytes GB pairs
        blk = b.reshape(-1, 2, 16, 2)
        a, r = blk[:, 0, :, 0], blk[:, 0, :, 1]
        g, bb = blk[:, 1, :, 0], blk[:, 1, :, 1]
        vals = np.stack([r, g, bb, a], -1).reshape(-1, 4)
        return untile(vals, w, h, bw, bh)
    if bpp == 4:
        vals = nibbles(b)
    elif bpp == 8:
        vals = b
    else:
        vals = np.frombuffer(data, ">u2")
    img = untile(vals, w, h, bw, bh)
    if fmt == 0x0:
        i = (img * 17).astype(np.uint8)
        return np.stack([i, i, i, i], -1)
    if fmt == 0x1:
        return np.stack([img, img, img, img], -1)
    if fmt == 0x2:
        i = ((img & 0xF) * 17).astype(np.uint8)
        a = ((img >> 4) * 17).astype(np.uint8)
        return np.stack([i, i, i, a], -1)
    if fmt == 0x3:
        return cia8(img)
    if fmt == 0x4:
        return c565(img)
    if fmt == 0x5:
        return c5a3(img)
    # paletted
    if fmt == 0xA:
        img = img & 0x3FFF
    p = palette_rgba(pal, pal_fmt) if pal else np.zeros((1, 4), np.uint8)
    idx = np.minimum(img, len(p) - 1)
    return p[idx]


# ---------------------------------------------------------------- TPL parsing

def parse_tpl(buf, base):
    """Yield (index, fmt, w, h, data, pal, pal_fmt) for a TPL at buf[base:]. Raises on junk."""
    n = len(buf)
    count, table = struct.unpack_from(">II", buf, base + 4)
    if not (1 <= count <= 4096) or table < 12 or base + table + count * 8 > n:
        raise ValueError("bad header")
    out = []
    for i in range(count):
        ih, ph = struct.unpack_from(">II", buf, base + table + i * 8)
        if ih == 0 or base + ih + 36 > n:
            raise ValueError("bad image header")
        h, w, fmt, doff = struct.unpack_from(">HHII", buf, base + ih)
        if fmt not in FORMATS or not (1 <= w <= 1024 and 1 <= h <= 1024):
            raise ValueError("bad image")
        size = tex_size(fmt, w, h)
        if base + doff + size > n:
            raise ValueError("data out of range")
        data = bytes(buf[base + doff:base + doff + size])
        pal = pal_fmt = None
        if fmt in PALETTED:
            if ph == 0 or base + ph + 12 > n:
                raise ValueError("missing palette")
            cnt, _, _, pal_fmt, poff = struct.unpack_from(">HBBII", buf, base + ph)
            if base + poff + cnt * 2 > n or cnt == 0 or cnt > 16384:
                raise ValueError("bad palette")
            pal = bytes(buf[base + poff:base + poff + cnt * 2])
        mips = buf[base + ih + 0x22] > 0  # max LOD
        out.append((i, fmt, w, h, data, pal, pal_fmt, mips))
    return out


# ---------------------------------------------------------------- encoding

def tile(img, bw, bh):
    """Inverse of untile: (h, w, ...) image -> values in GX block order (image padded by edge copy)."""
    h, w = img.shape[:2]
    H, W = -(-h // bh) * bh, -(-w // bw) * bw
    pad = [(0, H - h), (0, W - w)] + [(0, 0)] * (img.ndim - 2)
    img = np.pad(img, pad, mode="edge")
    t = img.reshape(H // bh, bh, W // bw, bw, *img.shape[2:]).swapaxes(1, 2)
    return t.reshape(-1, *img.shape[2:])


def _to565(c):
    c = np.clip(np.rint(c), 0, 255).astype(np.int32)
    return ((c[..., 0] >> 3) << 11) | ((c[..., 1] >> 2) << 5) | (c[..., 2] >> 3)


def encode_cmpr(img):
    """RGBA (h, w, 4) uint8 -> CMPR bytes. Each 4x4 block gets two endpoint colors along its main
    color axis (refined by least squares); blocks with transparent pixels (alpha < 128) use the
    3-color mode, where index 3 is transparent."""
    h, w = img.shape[:2]
    H, W = -(-h // 8) * 8, -(-w // 8) * 8
    im = np.pad(img, [(0, H - h), (0, W - w), (0, 0)], mode="edge").astype(np.float64)
    # sub-blocks in stream order: per 8x8 block TL, TR, BL, BR; rows of 4 pixels
    sub = im.reshape(H // 8, 2, 4, W // 8, 2, 4, 4).transpose(0, 3, 1, 4, 2, 5, 6).reshape(-1, 16, 4)
    rgb, a = sub[..., :3], sub[..., 3]
    trans = a < 128
    has_t = trans.any(1)
    wgt = (~trans).astype(np.float64)
    wsum = np.maximum(wgt.sum(1, keepdims=True), 1)
    mean = (rgb * wgt[..., None]).sum(1) / wsum
    d = (rgb - mean[:, None]) * wgt[..., None]
    cov = np.einsum("nki,nkj->nij", d, d)
    axis = np.ones((len(sub), 3)) / np.sqrt(3)
    for _ in range(8):
        axis = np.einsum("nij,nj->ni", cov, axis)
        axis /= np.maximum(np.linalg.norm(axis, axis=1, keepdims=True), 1e-12)
    proj = np.einsum("nki,ni->nk", rgb - mean[:, None], axis)
    big = np.where(wgt > 0, proj, -np.inf).max(1)
    small = np.where(wgt > 0, proj, np.inf).min(1)
    big = np.where(np.isfinite(big), big, 0)
    small = np.where(np.isfinite(small), small, 0)
    e0 = mean + axis * big[:, None]
    e1 = mean + axis * small[:, None]

    def palette(c0, c1, three):
        p0, p1 = c565(c0).astype(np.float64)[..., :3], c565(c1).astype(np.float64)[..., :3]
        p2 = np.where(three[:, None], np.floor((p0 + p1) / 2), np.floor((p0 * 5 + p1 * 3) / 8))
        p3 = np.where(three[:, None], np.floor((p0 + p1) / 2), np.floor((p0 * 3 + p1 * 5) / 8))
        return np.stack([p0, p1, p2, p3], 1)

    for it in range(3):
        c0, c1 = _to565(e0), _to565(e1)
        # 4-color mode needs c0 > c1, 3-color mode c0 <= c1
        swap = np.where(has_t, c0 > c1, c0 < c1)
        c0, c1 = np.where(swap, c1, c0), np.where(swap, c0, c1)
        three = has_t | (c0 == c1)
        pal = palette(c0.astype(np.uint16), c1.astype(np.uint16), three)
        dist = ((rgb[:, :, None, :] - pal[:, None, :, :]) ** 2).sum(-1)
        dist[:, :, 3] = np.where(three[:, None], np.inf, dist[:, :, 3])
        idx = dist.argmin(2)
        idx = np.where(trans, 3, idx)
        if it == 2:
            break
        # least-squares endpoints for the chosen indices
        wts = np.where(three[:, None], np.array([1.0, 0.0, 0.5, 0])[idx], np.array([1.0, 0.0, 5 / 8, 3 / 8])[idx])
        m = (~trans).astype(np.float64)
        aa, bb = wts * m, (1 - wts) * m
        A11, A22, A12 = (aa * wts).sum(1), (bb * (1 - wts)).sum(1), (aa * (1 - wts)).sum(1)
        det = A11 * A22 - A12 * A12
        X0 = np.einsum("nk,nki->ni", aa, rgb)
        X1 = np.einsum("nk,nki->ni", bb, rgb)
        ok = np.abs(det) > 1e-9
        n0 = (A22[:, None] * X0 - A12[:, None] * X1) / np.where(ok, det, 1)[:, None]
        n1 = (A11[:, None] * X1 - A12[:, None] * X0) / np.where(ok, det, 1)[:, None]
        e0 = np.where(ok[:, None], n0, e0)
        e1 = np.where(ok[:, None], n1, e1)
        e0, e1 = np.where(swap[:, None], e1, e0), np.where(swap[:, None], e0, e1)
    out = np.zeros((len(sub), 8), np.uint8)
    out[:, 0], out[:, 1] = c0 >> 8, c0 & 0xFF
    out[:, 2], out[:, 3] = c1 >> 8, c1 & 0xFF
    rows = idx.reshape(-1, 4, 4)
    out[:, 4:8] = (rows[:, :, 0] << 6) | (rows[:, :, 1] << 4) | (rows[:, :, 2] << 2) | rows[:, :, 3]
    return out.tobytes()


def _intensity(img):
    rgb = img[..., :3].astype(np.float64)
    if np.ptp(rgb) == 0 and np.ptp(img[..., 3]) > 0:
        return img[..., 3].astype(np.float64)          # flat color with an alpha mask
    return rgb @ np.array([0.299, 0.587, 0.114])


def encode(fmt, img):
    """RGBA (h, w, 4) uint8 -> texture data for CMPR, I4, I8, RGB5A3 or RGBA8."""
    img = np.asarray(img, np.uint8)
    if fmt == 0xE:
        return encode_cmpr(img)
    if fmt == 0x0:
        v = tile(np.clip(np.rint(_intensity(img) / 17), 0, 15).astype(np.uint8), 8, 8)
        return ((v[0::2] << 4) | v[1::2]).astype(np.uint8).tobytes()
    if fmt == 0x1:
        return tile(np.clip(np.rint(_intensity(img)), 0, 255).astype(np.uint8), 8, 4).tobytes()
    if fmt == 0x6:
        v = tile(img, 4, 4).reshape(-1, 16, 4)
        ar = np.stack([v[..., 3], v[..., 0]], -1).reshape(-1, 32)
        gb = np.stack([v[..., 1], v[..., 2]], -1).reshape(-1, 32)
        return np.concatenate([ar, gb], 1).astype(np.uint8).tobytes()
    if fmt == 0x5:                                       # RGB5A3: opaque 1RRRRRGGGGGBBBBB, else 0AAARRRRGGGGBBBB
        v = tile(img, 4, 4).astype(np.uint16)
        r, g, b, a = v[:, 0], v[:, 1], v[:, 2], v[:, 3]
        opaque = (0x8000 | (r >> 3) << 10 | (g >> 3) << 5 | (b >> 3))
        alpha = ((a >> 5) << 12 | (r >> 4) << 8 | (g >> 4) << 4 | (b >> 4))
        return np.where(a >= 0xE0, opaque, alpha).astype(">u2").tobytes()
    raise ValueError(f"can't encode texture format {FORMATS.get(fmt, (fmt,))[0]}")


def build_tpl(old_tpl, img, fmt=None):
    """A single-image TPL like old_tpl (same header settings and, by default, the same format)
    holding img. Width and height must be powers of two up to 1024."""
    h, w = img.shape[:2]
    ih = struct.unpack_from(">I", old_tpl, 12)[0]
    same = (h, w) == struct.unpack_from(">HH", old_tpl, ih)      # the original's own size is always fine
    if not same and (w & (w - 1) or h & (h - 1) or not (1 <= w <= 1024 and 1 <= h <= 1024)):
        raise ValueError(f"texture size {w}x{h}: width and height must be powers of two, at most 1024")
    hdr = bytearray(old_tpl[:0x40])
    fmt = struct.unpack_from(">I", hdr, ih + 4)[0] if fmt is None else fmt
    doff = struct.unpack_from(">I", hdr, ih + 8)[0]
    struct.pack_into(">HHI", hdr, ih, h, w, fmt)
    data = encode(fmt, img)
    return bytes(hdr[:doff]) + data + bytes(-(doff + len(data)) % 32)
