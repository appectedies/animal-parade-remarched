"""Who calls the hot library functions: an NWII_PROF_STACKS=1 capture, by first caller in the game.

  python3 prof_stacks.py CAPTURE_DIR BINARY TID [TOP]

For thread TID, samples whose leaf is outside the game binary (memcpy, malloc, free, the GL
driver...) are grouped by library function and by the first return address inside the binary,
shown as file:line (needs line tables: target_compile_options(nwiiruntime PRIVATE -g1)).
"""
import bisect, collections, subprocess, sys

d, binary, tid = sys.argv[1], sys.argv[2], sys.argv[3]
top = int(sys.argv[4]) if len(sys.argv) > 4 else 30
maps = []
for line in open(f"{d}/prof_maps.txt"):
    f = line.split()
    if len(f) >= 6:
        a, b = (int(x, 16) for x in f[0].split("-"))
        maps.append((a, b, int(f[2], 16), f[5]))
base = min(a - off for a, b, off, p in maps if p == binary)
lo = min(a for a, b, off, p in maps if p == binary)
hi = max(b for a, b, off, p in maps if p == binary)


def symbols(path, dynamic):
    out = []
    cmd = ["nm", "-C", "--defined-only", "-n"] + (["-D"] if dynamic else []) + [path]
    for line in subprocess.run(cmd, capture_output=True, text=True).stdout.splitlines():
        f = line.split(" ", 2)
        if len(f) == 3 and f[1] in "tTwWi":
            out.append((int(f[0], 16), f[2]))
    return out


libsyms = {}


def libname(ip):
    for a, b, off, p in maps:
        if a <= ip < b and p.startswith("/"):
            if p not in libsyms:
                libsyms[p] = (min(a2 - o2 for a2, b2, o2, p2 in maps if p2 == p), symbols(p, True))
            lbase, syms = libsyms[p]
            rel = ip - lbase
            i = bisect.bisect_right([s[0] for s in syms], rel) - 1
            return f"{p.split('/')[-1]}:{syms[i][1] if i >= 0 else '?'}"
    return "?"


by_lib = collections.Counter()
by_caller = collections.Counter()
callers = []
for line in open(f"{d}/prof_samples.txt"):
    f = line.split()
    if f[0] != tid or len(f) < 4:
        continue
    ip = int(f[1], 16)
    if lo <= ip < hi:
        continue
    stack = [int(x, 16) for x in f[3:]]
    first = next((x for x in stack if lo <= x < hi), None)
    lib = libname(ip)
    by_lib[lib] += 1
    if first is not None:
        callers.append((lib, first - base - 1))  # (a return address: the call is just before it)

uniq = sorted({c for _, c in callers})
names = {}
if uniq:
    # -i: the inline chain; the first non-library frame from the inside out names the real caller
    for u in uniq:
        out = subprocess.run(["addr2line", "-f", "-C", "-i", "-e", binary, hex(u)],
                             capture_output=True, text=True).stdout.splitlines()
        pairs = [(out[k], out[k + 1]) for k in range(0, len(out) - 1, 2)]
        pick = next(((fn, loc) for fn, loc in pairs if "/bits/" not in loc and "/ext/" not in loc), pairs[0] if pairs else ("?", "?"))
        fn, loc = pick
        names[u] = f"{loc.split('/')[-2] + '/' + loc.split('/')[-1] if '/' in loc else loc}  ({fn[:60]})"
for lib, c in callers:
    by_caller[(lib, names.get(c, hex(c)))] += 1
total = sum(1 for l in open(f"{d}/prof_samples.txt") if l.split()[0] == tid)
print(f"thread {tid}: {total} samples, {sum(by_lib.values())} outside the game binary")
for k, v in by_lib.most_common(10):
    print(f"  {100 * v / total:5.1f}% {k}")
print("by caller:")
for (lib, c), v in by_caller.most_common(top):
    print(f"  {100 * v / total:5.1f}% {lib.split(':')[-1][:28]:28s} <- {c}")
