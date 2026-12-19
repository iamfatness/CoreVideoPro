import re, sys
from datetime import datetime
run = sys.argv[1]
fmt = "%Y/%m/%d %H:%M:%S.%f"
rows = []
for line in open(f"{run}/gpu.csv", encoding="utf-8", errors="ignore"):
    p = [x.strip() for x in line.split(",")]
    if len(p) < 4: continue
    try:
        rows.append((datetime.strptime(p[0], fmt), float(p[1]), float(p[2]), float(p[3])))
    except ValueError:
        pass
log = open(f"{run}/harness.log", encoding="utf-8", errors="ignore").read()
for m in re.finditer(r'phase=(\S+) window="([^"]+)"\.\."([^"]+)"', log):
    a, b = datetime.strptime(m.group(2), fmt), datetime.strptime(m.group(3), fmt)
    sel = [r for r in rows if a <= r[0] <= b]
    if not sel: print(m.group(1), "no samples"); continue
    n = len(sel)
    print(f"{m.group(1)}: samples={n} gpu_util_avg={sum(r[1] for r in sel)/n:.1f}% "
          f"nvenc_util_avg={sum(r[2] for r in sel)/n:.1f}% nvenc_util_max={max(r[2] for r in sel):.0f}% "
          f"nvenc_sessions_max={max(r[3] for r in sel):.0f} min={min(r[3] for r in sel):.0f}")
