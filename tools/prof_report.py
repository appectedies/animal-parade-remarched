"""Summarise an NWII_PROF run (prof_samples.txt + prof_maps.txt in RUN_DIR).

  python3 prof_report.py RUN_DIR BINARY [TOP] [--idle-pc 8025ace8] [--lines TID|render]

Per thread: samples by host function (shared-library functions by nearest exported symbol). For
the game thread (most samples), samples whose guest PC is the OS idle loop are reported apart as
waiting, so the rest is the game's real work. --lines lists one thread's samples by source line
(inlined code included; needs line tables: add `target_compile_options(nwiiruntime PRIVATE -g1)`).
"""
import bisect, collections, subprocess, sys

args = [a for a in sys.argv[1:] if not a.startswith("--")]
run, binary = args[0], args[1]
top = int(args[2]) if len(args) > 2 else 25
idle_pc = sys.argv[sys.argv.index("--idle-pc") + 1] if "--idle-pc" in sys.argv else "8025ace8"
maps = []
for line in open(f"{run}/prof_maps.txt"):
    f = line.split()
    if len(f) >= 6:
        a, b = (int(x, 16) for x in f[0].split("-"))
        maps.append((a, b, int(f[2], 16), " ".join(f[5:])))
if not any(p == binary for a, b, off, p in maps):
    # a capture from another machine (the Steam Deck): its path for the build is read as BINARY
    import os.path
    other = {p for a, b, off, p in maps if os.path.basename(p) == os.path.basename(binary)}
    if len(other) == 1:
        o = other.pop()
        maps = [(a, b, off, binary if p == o else p) for a, b, off, p in maps]
base = min(a - off for a, b, off, p in maps if p == binary)


def symbols(path, dynamic):
    cmd = ["nm", "-C", "--defined-only", "-n"] + (["-D"] if dynamic else []) + [path]
    out = []
    for line in subprocess.run(cmd, capture_output=True, text=True).stdout.splitlines():
        f = line.split(" ", 2)
        if len(f) == 3 and f[1] in "tTwWi":
            out.append((int(f[0], 16), f[2]))
    return out


syms = {binary: symbols(binary, False)}
bases = {}


def name(ip):
    for a, b, off, p in maps:
        if a <= ip < b:
            break
    else:
        return "?"
    if not p.startswith("/"):
        return f"[{p}]"
    if p not in syms:
        syms[p] = symbols(p, True)
    if p not in bases:
        bases[p] = min(x - o for x, y, o, q in maps if q == p)
    s = syms[p]
    i = bisect.bisect_right([x for x, _ in s], ip - bases[p]) - 1
    label = s[i][1][:90] if i >= 0 else "?"
    return label if p == binary else f"[{p.split('/')[-1]}] {label}"


rows = [l.split()[:3] for l in open(f"{run}/prof_samples.txt")]  # (extra columns: NWII_PROF_STACKS callers)
threads = collections.Counter(r[0] for r in rows).most_common()
game = threads[0][0]
for tid, n in threads:
    if n < 20:
        continue
    work, idle = collections.Counter(), 0
    for t, ip, pc in rows:
        if t != tid:
            continue
        if tid == game and pc == idle_pc:
            idle += 1
        else:
            work[name(int(ip, 16))] += 1
    head = f"== thread {tid}: {n} samples"
    if tid == game:
        head += f" (game; {idle} waiting in the idle loop = {100 * idle / n:.0f}%)"
    print(head)
    w = sum(work.values())
    for k, v in work.most_common(top):
        print(f"{100 * v / n:6.1f}% {k}")

if "--lines" in sys.argv:
    want = sys.argv[sys.argv.index("--lines") + 1]
    tid = threads[1][0] if want == "render" else want
    lo = min(a for a, b, o, p in maps if p == binary); hi = max(b for a, b, o, p in maps if p == binary)
    c = collections.Counter(int(ip, 16) - base for t, ip, pc in rows if t == tid and lo <= int(ip, 16) < hi)
    addrs = c.most_common(4000)
    out = subprocess.run(["addr2line", "-C", "-e", binary] + [hex(a) for a, _ in addrs],
                         capture_output=True, text=True).stdout.splitlines()
    lines = collections.Counter()
    for (a, k), l in zip(addrs, out):
        lines["/".join(l.split(" ")[0].split("/")[-2:])] += k
    n = sum(1 for r in rows if r[0] == tid)
    print(f"== lines, thread {tid}")
    for l, k in lines.most_common(top):
        print(f"{100 * k / n:6.1f}% {l}")
