# mkroute.py <out> <steps...>: a test route on a copy of your save (tests/nand-user): boots,
# loads a save (the town route's start, then stick-up + A until a "Load this file?" Yes takes),
# closes the diary, then the steps: "tick:button[:x:y]" (button hex as in routes, 0 = none; x,y the
# pointer -1..1, x right, y down; without them the pointer is off the screen; a press is let go
# 3 reads later), "tick:stick:sx:sy" (the Nunchuk stick for 3 reads), "tick:+hex" / "tick:-hex"
# (hold / let go). Ticks are KPADRead calls (about 30 a second).
import sys, os
T = os.path.dirname(os.path.abspath(__file__))
out = open(sys.argv[1], 'w')
held = 0
def line(t, hold, x=None, y=None, sx=0.0, sy=0.0):
    pv = 1 if x is not None else 0
    hold = format(int(hold, 16) | held, 'x')
    out.write(f"{t} 0 1 1 {hold} {pv} {x or 0:.3f} {y or 0:.3f} {sx:.3f} {sy:.3f} 0 0.000 0.000 0.000 0.000 0.000 0.000\n")
for l in open(os.path.join(T, '..', 'town-route.txt')):
    f = l.split()
    if int(f[0]) > int(os.environ.get('CUT', 1065 if os.environ.get('FILELIST') else 1075)): continue  # (FILELIST=1: stop on the save list, before its A; CUT=<tick>: elsewhere)
    f[5] = '0'  # (the recorded pointer off the screen: the port's menu mouse would follow it)
    out.write(' '.join(f) + '\n')
if os.environ.get('NOLOAD') or os.environ.get('FILELIST'):  # (stop at the first "Load this file?": steps from tick 1080 on)
    for st in sys.argv[2:]: pass
for base in (() if os.environ.get('NOLOAD') or os.environ.get('FILELIST') else (1150, 1300, 1450, 1600)):
    for k in range(5): line(base + k, '0', sy=1.0)
    line(base + 5, '0')
    line(base + 40, '800'); line(base + 43, '0')
for t in (() if os.environ.get('NOLOAD') or os.environ.get('FILELIST') else (1800, 1900, 2000)): line(t, '400'); line(t + 3, '0')
for st in sys.argv[2:]:
    p = st.split(':'); t = int(p[0]); b = p[1]; x = y = None
    if b == 'stick':
        line(t, '0', sx=float(p[2]), sy=float(p[3])); line(t + 3, '0'); continue
    if b[0] in '+-':
        held = held | int(b[1:], 16) if b[0] == '+' else held & ~int(b[1:], 16)
        b = '0'
    if len(p) >= 4: x = float(p[2]); y = float(p[3])
    line(t, b, x, y)
    if b != '0': line(t + 3, '0', x, y)
