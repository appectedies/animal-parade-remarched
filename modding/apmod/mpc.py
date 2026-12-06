"""msg/*.mpc and msglang/<lang>/<gender>/*.mpc — event and festival dialogue (MSGP files).

Layout (all big-endian):
  0x00  "MSGP", u32 0x01000001, u32 count, u32 table offset (0x14), u32 text base
  0x14  count x (u32 message id, u32 offset from text base, u32 length)
  ....  one MSGB block per message:
          "MSGB", u32 0x01000001, u32 lines, u32 pages, u32 widest line, u32 most lines on a page,
          u32 header size (0x20), u32 text bytes, then UTF-16BE text
Pages are separated by %g%. The four counts size the message window; they're recomputed from the
text when a message changes (code widths below, fitted to the game's own values; lines holding only
control codes such as %k% don't count).

Control codes: %k% wait for a button, %g% new page, %a% player's name, %A% (another) name,
%Nc%...%0c% text color N, %NIt% item N's name, %Ni% icon N, %N.Nw% pause, %ns% / %cs% (unknown),
%H%, %L%, %T%, %B% names of other characters.
"""
import re
import struct

from .binutil import b64, unb64

HEADER = 0x20
WIDTH = {"%A%": 11, "%ND%": 11, "%Ni%": 1, "%NIt%": 12, "%a%": 8, "%NRc%": 12, "%H%": 7, "%L%": 8,
         "%NBk%": 12, "%Ip%": 12, "%NPrp%": 12, "%Np%": 12, "%NCs%": 12, "%T%": 8, "%B%": 8,
         "%Md%": 6, "%Uc%": 4, "%Ib%": 14}
_SILENT = re.compile(r"%(k|g|\d+(\.\d+)?w|ns|cs|\d*c|e)%")


def _width(line):
    w = 0
    for tok in re.findall(r"%[^%\n]*%|[^%]|%", line):
        if len(tok) > 1:
            w += WIDTH.get(re.sub(r"\d+(\.\d+)?", "N", tok), 0)
        else:
            w += 1
    return w


def counts(text):
    """(lines, pages, widest line, most lines on a page) for a message's text."""
    pages = text.split("%g%")
    lines = [[x for x in p.split("\n") if _SILENT.sub("", x) != ""] for p in pages]
    return (sum(len(p) for p in lines), len(pages),
            max([_width(x) for p in lines for x in p] or [0]), max([len(p) for p in lines] or [0]))


def parse(buf):
    if buf[:4] != b"MSGP":
        raise ValueError("not a MSGP message file")
    n, tab, base = struct.unpack_from(">3I", buf, 8)
    messages = []
    for k in range(n):
        mid, off, length = struct.unpack_from(">3I", buf, tab + 12 * k)
        block = buf[base + off:base + off + length]
        if block[:4] != b"MSGB":
            raise ValueError(f"message {mid}: not a MSGB block")
        hs, tl = struct.unpack_from(">2I", block, 24)
        text = block[hs:hs + tl].decode("utf-16-be")
        messages.append({"id": mid, "text": text, "_block": b64(block)})
    return {"format": "apmod/mpc", "_head": b64(buf[4:8]), "messages": messages}


def _block(text):
    raw = text.encode("utf-16-be")
    lines, pages, width, most = counts(text)
    return b"MSGB" + struct.pack(">7I", 0x01000001, lines, pages, width, most, HEADER, len(raw)) + raw


def build(doc):
    msgs = doc["messages"]
    blocks = []
    for m in msgs:
        old = unb64(m["_block"]) if "_block" in m else None
        if old is not None:
            hs, tl = struct.unpack_from(">2I", old, 24)
            if old[hs:hs + tl].decode("utf-16-be") == m["text"]:
                blocks.append(old)
                continue
        blocks.append(_block(m["text"]))
    tab = 0x14
    base = tab + 12 * len(msgs)
    out = bytearray(b"MSGP" + unb64(doc["_head"]) + struct.pack(">3I", len(msgs), tab, base))
    off = 0
    for m, blk in zip(msgs, blocks):
        out += struct.pack(">3I", m["id"], off, len(blk))
        off += len(blk)
    for blk in blocks:
        out += blk
    return bytes(out)
