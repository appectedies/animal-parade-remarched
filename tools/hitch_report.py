"""Summarise a hitch capture (perf-captures/hitch-<date-time>/, [system] hitch_capture).

  python3 hitch_report.py HITCH_DIR [BINARY]

What was on screen around the hitch (pictures shown, game frames finished), the events in and
around it (files read, shaders compiled, HD textures loaded and uploaded, late game ticks), and
the CPU profile of just the held stretch, per thread (tools/prof_report.py). BINARY is the build
that made the capture: by default the PC build, or for a Steam Deck capture the Deck folder's
AnimalParade (copied to this PC): the capture's own path for it is mapped to BINARY.
"""
import os, re, subprocess, sys, tempfile

d = sys.argv[1]
here = os.path.dirname(os.path.abspath(__file__))
binary = sys.argv[2] if len(sys.argv) > 2 else os.path.join(here, "..", "out-nwii", "build", "AnimalParade")
binary = os.path.abspath(binary)

info = open(os.path.join(d, "hitch.txt")).read().strip()
m = re.search(r"held ([\d.]+) ms from t=([\d.]+)", info)
held, start = float(m.group(1)) / 1000, float(m.group(2))
end = start + held
print(info)
print(f"held stretch: {start:.3f} - {end:.3f} s\n")


def rows(name):
    return [l.split() for l in open(os.path.join(d, name)) if not l.startswith("#")]


# pictures finished by the renderer around it (time, draws, parse ms, draw ms)
fr = [(float(r[0]), int(r[1]), int(r[2]) / 1000, int(r[3]) / 1000) for r in rows("frames.txt")]
near = [f for f in fr if start - 0.3 <= f[0] <= end + 0.3]
print("renderer pictures from 0.3 s before to 0.3 s after (time, gap ms, draws, parse ms, draw ms):")
prev = None
for f in near:
    gap = (f[0] - prev) * 1000 if prev is not None else 0
    print(f"  {f[0]:8.3f} {gap:6.1f} {f[1]:6d} {f[2]:6.1f} {f[3]:6.1f}")
    prev = f[0]

print("\nevents from 1 s before to 0.5 s after:")
for line in open(os.path.join(d, "events.txt")):
    if line.startswith("#"):
        continue
    t, what = line.split(" ", 1)
    t = float(t)
    if start - 1 <= t <= end + 0.5:
        mark = "*" if start <= t <= end else " "
        print(f" {mark}{t:8.3f} {what.rstrip()[:150]}")

# the held stretch's samples alone, for prof_report.py
times = [float(l) for l in open(os.path.join(d, "prof_times.txt"))]
samples = open(os.path.join(d, "prof_samples.txt")).read().splitlines()
with tempfile.TemporaryDirectory() as tmp:
    with open(os.path.join(tmp, "prof_samples.txt"), "w") as out:
        n = 0
        for t, s in zip(times, samples):
            if start <= t <= end:
                out.write(s + "\n")
                n += 1
    with open(os.path.join(d, "prof_maps.txt")) as src, open(os.path.join(tmp, "prof_maps.txt"), "w") as out:
        for line in src:
            f = line.split(None, 5)  # (the path is the rest of the line: it may have spaces)
            if len(f) == 6 and os.path.basename(f[5].strip()) == "AnimalParade":
                line = " ".join(f[:5]) + " " + binary + "\n"
            out.write(line)
    print(f"\nCPU samples in the held stretch: {n}", flush=True)
    if n:
        subprocess.run([sys.executable, os.path.join(here, "prof_report.py"), tmp, binary, "12"])
