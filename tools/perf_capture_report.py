"""Summarise an F9 performance capture (perf-captures/<date-time>/).

  python3 perf_capture_report.py CAPTURE_DIR [BINARY]

Frame pacing from frames.txt (the game targets 30 fps = 33.3 ms per frame), renderer time per
frame, then the per-thread CPU profile (prof_report.py: game-thread waiting vs work).
"""
import os, subprocess, sys
import statistics as st

d = sys.argv[1]
binary = sys.argv[2] if len(sys.argv) > 2 else os.path.join(
    os.path.dirname(os.path.abspath(__file__)), "..", "out-nwii", "build", "AnimalParade")
rows = [l.split() for l in open(os.path.join(d, "frames.txt")) if not l.startswith("#")]
t = [float(r[0]) for r in rows]
draws = [int(r[1]) for r in rows]
parse = [int(r[2]) / 1000 for r in rows]
render = [int(r[3]) / 1000 for r in rows]
gaps = [(b - a) * 1000 for a, b in zip(t, t[1:])]
span = t[-1] - t[0]
print(f"{len(t)} frames over {span:.1f} s = {(len(t) - 1) / span:.1f} fps (target 30)")
late = [g for g in gaps if g > 40]
print(f"frame time: median {st.median(gaps):.1f} ms, p95 {sorted(gaps)[int(len(gaps) * .95)]:.1f} ms, "
      f"worst {max(gaps):.1f} ms; {len(late)} frames over 40 ms ({100 * len(late) / len(gaps):.0f}%)")
worst = sorted(range(len(gaps)), key=lambda i: -gaps[i])[:5]
print("worst hitches:", ", ".join(f"{gaps[i]:.0f} ms at {t[i + 1]:.2f}s ({draws[i + 1]} draws)" for i in worst))
print(f"draws per frame: median {st.median(draws)}, max {max(draws)}")
print(f"renderer per frame: parse+decode median {st.median(parse):.1f} ms (p95 {sorted(parse)[int(len(parse) * .95)]:.1f}), "
      f"draw median {st.median(render):.1f} ms (p95 {sorted(render)[int(len(render) * .95)]:.1f})")
# presents.txt (window captures): how many refreshes each game frame stayed on screen, and the
# in-between/real split (at 120 Hz with interpolation: 2 + 2 when smooth)
pp = os.path.join(d, "presents.txt")
if os.path.exists(pp):
    pr = [l.split() for l in open(pp) if not l.startswith("#")]
    runs, cur, n, m = [], None, 0, 0
    for _, f, k in pr:
        if f != cur:
            if cur is not None: runs.append((n, m))
            cur, n, m = f, 0, 0
        n += 1; m += k == "m"
    if runs and len(pr) < 50000:  # (offscreen runs present without waiting: not meaningful)
        from collections import Counter
        c = Counter(f"{n - m}r+{m}m" if m else f"{n}r" for n, m in runs[1:])
        print("on screen per game frame (refreshes):", ", ".join(f"{k} x{v}" for k, v in c.most_common(6)))
print(flush=True)
here = os.path.dirname(os.path.abspath(__file__))
subprocess.run([sys.executable, os.path.join(here, "prof_report.py"), d, binary, "12"])
