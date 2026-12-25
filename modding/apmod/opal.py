"""script/**/*.opb — compiled event scripts ("OPAL" bytecode).

Layout (big-endian):
  0x00  "OPAL", u32 0x01040000, u32 -1, u32 table offset (0x1C), u32 code offset, u32 statement count,
        u32 debug table offset (header-only files, 28 bytes, have no statements)
  0x1C  statement count x u32: each statement's offset into the code
  code  statements: u32 command word, then its argument words (up to the next statement's offset)
  then  a debug table, 40 bytes per statement: u32 x4 0, u32 source line, u32 statement index,
        16-byte source file name
The command word's low 31 bits are the command; the top bit makes the VM wait until the command
reports it has finished (e.g. a message box being closed). The VM (main.dol 0x802FD8D0) runs statements
by index: command 0 = goto statement N, command 1 = wait N frames, everything else is handed to the
game's command table (main.dol 0x804ABA00 + 4 x command, dispatcher 0x80216324). Each handler reads
its own argument words; a float argument is written as 0x02000000 followed by the float.
"""
import re
import struct

from apmod import gamefiles

# Command names. "?" marks names inferred from use but not yet confirmed in-game; the rest are
# confirmed by the scripts they appear in (see README). Actors are character ids (0 = player,
# 17 = Hamilton, 58 = Finn, ...: the talk-file numbers). Floats may be plain or tagged (0x02000000 +
# float); "#n" is a tagged integer (0x01000000 + n).
NAMES = {
    0x000: "goto", 0x001: "wait_frames",
    0x00D: "switch", 0x00E: "case",                          # switch(0) after a choice; case(value, statement)
    0x022: "wait", 0x023: "wait_loaded",                    # wait(seconds)
    # 0x42-0x57: commands of the developers' debug setup scripts (script/config); empty in the
    # retail game (each handler only returns "done"), so they do nothing in an event
    0x044: "debug_bag_slot", 0x045: "debug_give_item", 0x052: "debug_event_seen",
    0x082: "actor_load", 0x083: "actor_unload", 0x084: "actor_hide?", 0x085: "actor_show?",
    0x086: "actor_pos", 0x087: "actor_pos3", 0x08B: "actor_motion",
    # actor_walk(actor, x, z, mode): starts walking there and goes straight on (mode 0 walks, 1 glides
    # without a walk animation, confirmed in-game); actor_move_wait(actor) waits until the actor has stopped (turns too)
    0x088: "actor_walk", 0x08A: "actor_move_wait",
    0x08D: "actor_motion_wait?", 0x08F: "motion_load", 0x091: "actor_rot", 0x095: "actor_face",
    0x097: "actor_turn", 0x098: "actor_turn_to", 0x099: "actor_turn_wait", 0x09D: "actor_look_at?",
    0x0A2: "msg_bank_load", 0x0A3: "msg_bank_unload", 0x0A4: "sys_msg", 0x0A5: "msg", 0x0A7: "choice",
    # cam_dir is the direction from the point looked at back to the camera; cam_move_pos/dir(x, y, z,
    # ~seconds, ease) glide there and go straight on; cam_move_wait(0) waits for the camera
    0x0C2: "cam_pos", 0x0C3: "cam_dir", 0x0C6: "cam_move_pos", 0x0C7: "cam_move_wait", 0x0C8: "cam_move_dir",
    0x0D2: "cam_talk",                                     # cam_talk(0, chara): framing used by talk events
    0x0E2: "fade_in", 0x0E3: "fade_out", 0x0E8: "fade_in_start?",
    0x102: "set_flag",                                      # set_flag(flag, #value)
    0x122: "set_var", 0x124: "add_var",                     # world variable (see evtp.WORLD): set_var(40, #1000)
    0x142: "set_chara_var", 0x144: "add_chara_var", 0x145: "sub_chara_var",  # (chara, var, #value); var 1 = affection
    0x284: "prop_load", 0x285: "prop_unload", 0x2A4: "sound?",
    0x304: "player_pos_after?", 0x305: "player_rot_after?",
    0x306: "give_item",                                     # give_item(item, count): handler 0x8020BD38 -> 0x8010D8A0
}
CODES = {v: k for k, v in NAMES.items()}
TAG_INT, TAG_FLOAT = 0x01000000, 0x02000000
DEBUG_ONLY = range(0x42, 0x58)                              # no-ops outside the debug scripts


def parse(buf):
    if buf[:4] != b"OPAL":
        raise ValueError("not an OPAL script")
    if len(buf) <= 0x1C:
        return {"format": "apmod/opal", "statements": [], "_head": buf.hex(), "_debug": ""}
    ver, minus1, tab, code, n, dbg = struct.unpack_from(">6I", buf, 4)
    clen = dbg - code
    offs = list(struct.unpack_from(f">{n}I", buf, tab)) + [clen]
    stmts = []
    for i in range(n):
        words = struct.unpack_from(f">{(offs[i + 1] - offs[i]) // 4}I", buf, code + offs[i])
        stmts.append({"cmd": words[0] & 0x7FFFFFFF, "wait": bool(words[0] >> 31), "args": list(words[1:])})
    return {"format": "apmod/opal", "statements": stmts, "_ver": ver,
            "_debug": buf[code + clen:].hex()}


def build(doc):
    if "_head" in doc:
        return bytes.fromhex(doc["_head"])
    code, offs = bytearray(), []
    for s in doc["statements"]:
        offs.append(len(code))
        code += struct.pack(f">{1 + len(s['args'])}I", s["cmd"] | (0x80000000 if s["wait"] else 0), *s["args"])
    n = len(offs)
    head = b"OPAL" + struct.pack(">6I", doc["_ver"], 0xFFFFFFFF, 0x1C, 0x1C + 4 * n, n, 0x1C + 4 * n + len(code))
    return head + struct.pack(f">{n}I", *offs) + bytes(code) + bytes.fromhex(doc["_debug"])


def _fl(w):
    x = struct.unpack(">f", struct.pack(">I", w))[0]
    for prec in range(6, 10):                       # shortest text that gives back the same float
        t = f"{x:.{prec}g}"
        if _f32(t) == w:
            return t
    return repr(x)


def fmt_arg(words, i):
    """Render argument word i (floats are 0x02000000 + value)."""
    w = words[i]
    if w in (0x01000000, 0x02000000) and i + 1 < len(words):
        if w == 0x02000000:
            return f"{_fl(words[i + 1])}f", 2
        return f"#{words[i + 1] - (1 << 32) if words[i + 1] >> 31 else words[i + 1]}", 2
    if 0x3A000000 <= (w & 0x7FFFFFFF) < 0x48000000:                       # looks like a plain float
        return f"~{_fl(w)}f", 1
    if w >= 0x80000000:
        return str(w - 0x100000000), 1
    if w >= 0x01000000:
        return f"0x{w:08x}", 1
    return str(w), 1


def listing(doc, names=NAMES, labels=False):
    out = []
    for i, s in enumerate(doc["statements"]):
        args, j = [], 0
        while j < len(s["args"]) and len(args) < 24:
            a, k = fmt_arg(s["args"], j)
            args.append(a)
            j += k
        more = " ..." if j < len(s["args"]) else ""
        name = names.get(s["cmd"], f"cmd_{s['cmd']:03x}")
        if labels:
            out.append(f"{'' if s['wait'] else '!'}{name}({', '.join(args)}{more})   // {i}")
        else:
            out.append(f"{i:4d}  {'*' if s['wait'] else ' '}{name}({', '.join(args)}{more})")
    return "\n".join(out)


JUMP_ARG = {0x000: 0, 0x00B: 0, 0x00C: 0, 0x00E: 1}         # which argument of a jump is a statement number


def relabel(st, prefix="", end="", first=0, last=None):
    """Statements first..last (last not included) of a script as assembler lines, with labels for their
    jumps; a jump to last or past it goes to the label end."""
    last = len(st) if last is None else last
    lines = [x.split("   //")[0] for x in listing({"statements": st}, labels=True).split("\n")]
    targets = {s["args"][JUMP_ARG[s["cmd"]]] for s in st[first:last] if s["cmd"] in JUMP_ARG}
    if targets and (not prefix or min(targets) < first or max(targets) >= last and not end):
        raise ValueError(f"statements {first} to {last} jump: they need a label prefix and an end label, "
                         "and no jump to before them")
    out = []
    for i in range(first, last):
        s, line = st[i], lines[i]
        if i in targets:
            out.append(f"{prefix}{i}:")
        if s["cmd"] in JUMP_ARG:
            n = s["args"][JUMP_ARG[s["cmd"]]]
            head, args = line.split("(", 1)
            a = args[:-1].split(", ")
            a[JUMP_ARG[s["cmd"]]] = end if n >= last else f"{prefix}{n}"
            line = f"{head}({', '.join(a)})"
        out.append(line)
    return out


def expand(text, script_root):
    """A mod's script with its game_script lines replaced by the game's own statements, read from the
    player's disc, so a mod can keep parts of a scene without containing them:
      game_script(LC_L000015, 0, 60)            statements 0 to 59 of that script (no jumps in them)
      game_script(LC_L000015, 0, 440, v, done)  with jumps: labels v0, v1, ..., and jumps out go to done"""
    if "game_script" not in text:
        return text
    from pathlib import Path
    out = []
    for line in text.split("\n"):
        m = re.fullmatch(r"\s*game_script\((.*)\)\s*", line.split("//", 1)[0])
        if not m:
            out.append(line)
            continue
        a = re.fullmatch(r"\s*(\w+)\s*,\s*(\d+)\s*,\s*(\d+)\s*(?:,\s*([A-Za-z_]\w*)\s*,\s*([A-Za-z_]\w*)\s*)?", m[1])
        if not a:
            raise ValueError(f"can't read {line.strip()!r}: game_script(NAME, from, to) or (NAME, from, to, prefix, end)")
        found = gamefiles.named(script_root, f"{a[1]}.opb")
        if not found:
            raise ValueError(f"{line.strip()}: the game has no event script {a[1]}")
        st = parse(found[0].read_bytes())["statements"]
        if not int(a[2]) < int(a[3]) <= len(st):
            raise ValueError(f"{line.strip()}: {a[1]} has {len(st)} statements")
        out += relabel(st, a[4] or "", a[5] or "", int(a[2]), int(a[3]))
    return "\n".join(out)


def _f32(x):
    return struct.unpack(">I", struct.pack(">f", float(x)))[0]


def assemble(text):
    """Text -> statements. One command per line: name(args) or cmd_0a5(args); "#" starts a comment;
    "label:" names the next statement and goto(label) / case(value, label) jump to it. A leading "!"
    makes the command not wait for completion (as the game's own goto/switch/case are written).
    Arguments: 12 or -3 (plain integer), 1.5f (float, tagged as the game writes most floats), ~1.5f
    (untagged float), #5 (tagged integer), label names (statement numbers)."""
    lines, labels = [], {}
    for raw in text.splitlines():
        line = raw.split("//", 1)[0].strip()
        if not line:
            continue
        m = re.fullmatch(r"([A-Za-z_]\w*):", line)
        if m:
            labels[m.group(1)] = len(lines)
            continue
        lines.append(line)
    stmts = []
    for n, line in enumerate(lines):
        m = re.fullmatch(r"(!?)([A-Za-z_][\w?]*)\((.*)\)", line)
        if not m:
            raise ValueError(f"script line {n}: can't read {line!r}")
        nowait, name, argtext = m.groups()
        if name in CODES:
            cmd = CODES[name]
        elif re.fullmatch(r"cmd_[0-9a-fA-F]+", name):
            cmd = int(name[4:], 16)
        else:
            raise ValueError(f"script line {n}: unknown command {name!r}")
        args = []
        for a in [x.strip() for x in argtext.split(",") if x.strip()]:
            if a in labels:
                args.append(labels[a])
            elif a.startswith("#"):
                args += [TAG_INT, int(a[1:]) & 0xFFFFFFFF]
            elif re.fullmatch(r"~-?[\d.]+(e-?\d+)?f", a):
                args.append(_f32(a[1:-1]))
            elif re.fullmatch(r"-?[\d.]+(e-?\d+)?f", a):
                args += [TAG_FLOAT, _f32(a[:-1])]
            elif re.fullmatch(r"-?\d+", a) or re.fullmatch(r"0x[0-9a-fA-F]+", a):
                args.append(int(a, 0) & 0xFFFFFFFF)
            else:
                raise ValueError(f"script line {n}: unknown label or value {a!r}")
        stmts.append({"cmd": cmd, "wait": not nowait and cmd not in (0x000, 0x00D, 0x00E), "args": args})
    return stmts


def debug_table(name, count):
    """A debug table like the compiler's (source line = statement index + 1)."""
    nm = name.encode()[:15].ljust(16, b"\0")
    return b"".join(struct.pack(">6I", 0, 0, 0, 0, i + 1, i) + nm for i in range(count))


def from_text(text, name, ver=0x01040000):
    stmts = assemble(text)
    return build({"statements": stmts, "_ver": ver, "_debug": debug_table(name + ".op", len(stmts)).hex()})


def usage(script_root):
    """{command: (most common argument word count, an example line)} from the game's own scripts."""
    import collections
    from pathlib import Path
    counts, example = collections.defaultdict(collections.Counter), {}
    for path in Path(script_root).glob("**/*.opb"):
        for st in parse(path.read_bytes())["statements"]:
            counts[st["cmd"]][len(st["args"])] += 1
            if st["cmd"] not in example and len(st["args"]) < 30:
                example[st["cmd"]] = listing({"statements": [st]}, labels=True).split("   //")[0]
    return {c: (n.most_common(1)[0][0], example.get(c, "")) for c, n in counts.items()}


def check(stmts, known):
    """Problems with assembled statements, judged against usage()."""
    out = []
    for i, st in enumerate(stmts):
        if st["cmd"] in DEBUG_ONLY:
            out.append(f"statement {i}: {NAMES.get(st['cmd'], hex(st['cmd']))} is a debug-only command "
                       "that does nothing in the retail game")
        elif st["cmd"] not in known:
            out.append(f"statement {i}: command 0x{st['cmd']:03x} is never used by the game")
        elif len(st["args"]) != known[st["cmd"]][0]:
            out.append(f"statement {i}: {NAMES.get(st['cmd'], hex(st['cmd']))} has {len(st['args'])} argument "
                       f"words, the game's use {known[st['cmd']][0]}, e.g. {known[st['cmd']][1]} "
                       "(~ marks an untagged float)")
    return out
