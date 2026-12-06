"""cg/3d/chr/mot/<body type>/*.motma - character motions (skeletal animation).

A .motma is a pBin with a MOT chunk (FIPA "FMS" holding FMOT and FNTD) and an 8-byte MTA chunk.
FMOT (big-endian): u16 bone count and u16 curve count at 0x28, then one table of u32 offsets (all from
0x28): the bones', then the curves'.
  Bone: u16 channel count, u16 node (the model's FNDL node number), f32 (the motion's length on some
  bones, else 0), then per channel u8 channel, u24 curve. Channels: 0-2 rotation X/Y/Z (radians, applied
  X then Y then Z as the model's nodes are), 3-5 translation X/Y/Z, 6-8 scale X/Y/Z.
  The bones are named in FNTD (kind 5, in bone order): Hips, Spine, Head...
  Curve: u8 value size code (3 = f32, 4 = the top 3 bytes of an f32, 5 = the top 2 bytes, i.e. 7 minus
  the code is the bytes per value) + 3 unused bytes, u32 key count, f32 first and last frame, then per
  segment (keys - 1): u8 kind + 3 unused bytes, f32 length in frames; then 8 bytes (u8 0 + 3 unused,
  f32 1.0); then each segment's values and finally the last key's value. Segment kinds: 2 cubic (a, b,
  c, d: a t^3 + b t^2 + c t + d over t = 0..1 across the segment), 1 linear (from, to), 0 constant.
  Checked on all 566,606 curves of the 6,621 .motma files: every curve's size matches, and segments
  join up (99.9%; the rest are deliberate snaps and 2-byte rounding).
"""
import struct

from . import model as M

NVALUES = {2: 4, 1: 2, 0: 1}


def _value(buf, o, size):
    return struct.unpack(">f", buf[o:o + size] + bytes(4 - size))[0]


def parse_curve(buf, o):
    """{"start", "end", "segments": [(kind, frames, values)], "last"}"""
    size = 7 - buf[o]
    n = struct.unpack_from(">I", buf, o + 4)[0]
    start, end = struct.unpack_from(">2f", buf, o + 8)
    segs = [(buf[o + 16 + 8 * s], struct.unpack_from(">f", buf, o + 20 + 8 * s)[0]) for s in range(max(n - 1, 0))]
    q = o + 16 + 8 * len(segs) + 8
    out = []
    for kind, frames in segs:
        k = NVALUES[kind]
        out.append((kind, frames, [_value(buf, q + size * i, size) for i in range(k)]))
        q += size * k
    return {"start": start, "end": end, "segments": out, "last": _value(buf, q, size)}


def sample(curve, frame):
    """The curve's value at a frame (held before its first and after its last key)."""
    t = curve["start"]
    if frame <= t or not curve["segments"]:
        if curve["segments"]:
            kind, _, v = curve["segments"][0]
            return v[3] if kind == 2 else v[1] if kind == 1 else v[0]
        return curve["last"]
    for kind, frames, v in curve["segments"]:
        if frame <= t + frames:
            u = (frame - t) / frames if frames else 0.0
            if kind == 2:
                return ((v[0] * u + v[1]) * u + v[2]) * u + v[3]
            if kind == 1:
                return v[0] + (v[1] - v[0]) * u
            return v[0]
        t += frames
    return curve["last"]


def load(buf):
    """{"bones": [{"name", "node", "channels": {channel: curve}}], "length": frames}"""
    secs = None
    for tag, off, size in M.chunks(buf):
        if buf[off:off + 4] == b"FIPA":
            secs = {t: o for t, o, _ in M.fipa_sections(buf, off)}
            break
    if not secs or "FMOT" not in secs:
        raise ValueError("not a motion")
    F = secs["FMOT"]
    T = F + 0x28
    nb, nc = struct.unpack_from(">2H", buf, T)
    table = struct.unpack_from(f">{nb + nc}I", buf, T + 4)
    curves = [parse_curve(buf, T + table[nb + k]) for k in range(nc)]
    names = M.parse_names(buf, secs["FNTD"]).get(5, {}) if "FNTD" in secs else {}
    bones = []
    for k in range(nb):
        o = T + table[k]
        n, node = struct.unpack_from(">2H", buf, o)
        ch = {}
        for i in range(n):
            w = struct.unpack_from(">I", buf, o + 8 + 4 * i)[0]
            ch[w >> 24] = curves[w & 0xFFFFFF]
        bones.append({"name": names.get(k, f"bone{k}"), "node": node, "channels": ch})
    length = max((c["end"] for c in curves), default=0.0)
    return {"bones": bones, "length": length}


# ---- finding a model's motions

def load_pack(buf):
    """A .pmotma motion pack (a pBin of MOTMA chunks, each a whole .motma) -> [motion]"""
    out = []
    for tag, off, size in M.chunks(buf):
        try:
            out.append(load(buf[off:off + size]))
        except (ValueError, struct.error, IndexError, KeyError):
            out.append(None)
    return out


def _hips_height(m):
    for b in m["bones"]:
        if 4 in b["channels"]:
            return sample(b["channels"][4], 0.0)
    return None


def body_type(mdl, chr_dir, kind=None):
    """The motion folder (cg/3d/chr/mot/MOCnn or MOAnn) a character model moves with: of the folders
    whose bones the model all has, the one whose standing hip height is closest to the model's.
    The player's models (kind "PCC") use MOC02, as the game loads. (The game picks the folder from its
    own tables; the height match splits the villagers into their four body types.)"""
    from pathlib import Path
    names = set(mdl.get("node_names", {}).values())
    by_name = {n: i for i, n in mdl.get("node_names", {}).items()}
    if kind == "PCC":
        # the player: the game loads the MOC02 pack (mot/P/moc02) for them
        pack = Path(chr_dir) / "mot" / "P" / "moc02" / "moc02.pmotma"
        moves = load_pack(pack.read_bytes()) if pack.exists() else []
        if moves and moves[0] and {b["name"] for b in moves[0]["bones"]} <= names:
            return "MOC02"
    rest_hips = None
    if "Hips" in by_name:
        rest_hips = M.world_matrices(mdl["nodes"])[by_name["Hips"]][1][3]
    best = None
    for d in sorted((Path(chr_dir) / "mot").glob("MO[AC][0-9][0-9]")):
        first = next(iter(sorted(d.glob("*.motma"))), None)
        if first is None:
            continue
        try:
            m = load(first.read_bytes())
        except (ValueError, struct.error, IndexError, KeyError):
            continue
        bones = {b["name"] for b in m["bones"]}
        if not bones or not bones <= names:
            continue
        h = _hips_height(m)
        diff = abs(h - rest_hips) if rest_hips is not None and h is not None else 9.0
        # (hip heights within 0.02 count as the same; then the folder moving more of its bones wins,
        # which tells the player's body, MOC02, from the villagers' of the same height, MOC03)
        score = (len(bones) < 5, 0.0 if diff < 0.02 else diff, -len(bones))
        if best is None or score < best[0]:
            best = (score, d.name)
    return best[1] if best else None


def pack_path(model_path, body):
    """The motion pack the game loads with a character: animals and pets their own
    (mot/P/BST/BST001.pmotma), people their body type's (mot/P/moc02/moc02.pmotma)."""
    from pathlib import Path
    p = Path(model_path)
    chr_dir = p.parents[2]
    kind = p.parent.name
    if kind in ("BST", "CRT", "PET"):
        q = chr_dir / "mot" / "P" / kind / f"{p.stem}.pmotma"
        return q if q.exists() else None
    if body and body.startswith("MOC"):
        q = chr_dir / "mot" / "P" / body.lower() / f"{body.lower()}.pmotma"
        return q if q.exists() else None
    return None
