#!/usr/bin/env python3
"""Cross-check the C++ statistics against scipy (independent implementation)."""
import json, sys
import numpy as np
from scipy import stats

r = json.loads(sys.stdin.read())
bad = 0
def eq(name, got, exp, tol=1e-6):
    global bad
    ok = abs(got - exp) <= tol * max(1.0, abs(exp))
    bad += not ok
    print(f"{'ok  ' if ok else 'FAIL'} {name}: c++={got:.10g} scipy={exp:.10g}")

eq("F sf(5.117;1,9)", r["fsf_5.117_1_9"], stats.f.sf(5.117, 1, 9))
eq("F sf(3.2;3,27)", r["fsf_3.2_3_27"], stats.f.sf(3.2, 3, 27))
eq("t crit(0.05,9)", r["tcrit_0.05_9"], stats.t.ppf(0.975, 9))
eq("t crit(0.05,30)", r["tcrit_0.05_30"], stats.t.ppf(0.975, 30))

d = np.array(r["data"])
n, k = d.shape
g = d.mean()
ss_c = n * ((d.mean(0) - g) ** 2).sum()
ss_s = k * ((d.mean(1) - g) ** 2).sum()
ss_t = ((d - g) ** 2).sum()
ss_e = ss_t - ss_c - ss_s
F = (ss_c / (k - 1)) / (ss_e / ((k - 1) * (n - 1)))
eq("RM-ANOVA F", r["rm3"]["F"], F)
eq("RM-ANOVA p", r["rm3"]["p"], stats.f.sf(F, k - 1, (k - 1) * (n - 1)))
eq("RM-ANOVA partial eta2", r["rm3"]["eta2p"], ss_c / (ss_c + ss_e))

for name, col in (("pair1", 1), ("pair2", 2)):
    t, p = stats.ttest_rel(d[:, col], d[:, 0])
    eq(f"{name} F == t^2 (paired)", r[name]["F"], t * t)
    eq(f"{name} p", r[name]["p"], p)
    diff = d[:, col] - d[:, 0]
    lo, hi = stats.t.interval(0.95, n - 1, loc=diff.mean(), scale=stats.sem(diff))
    eq(f"{name} CI lo", r[name]["ci"][0], lo)
    eq(f"{name} CI hi", r[name]["ci"][1], hi)

p1, p2 = r["pair1"]["p"], r["pair2"]["p"]
ps = sorted([(p1, 0), (p2, 1)])
adj = [0, 0]; run = 0
for rank, (p, i) in enumerate(ps):
    run = max(run, min(1, p * (2 - rank))); adj[i] = run
eq("Holm p1", r["holm"][0], adj[0]); eq("Holm p2", r["holm"][1], adj[1])
ci = stats.binomtest(126, 400).proportion_ci(confidence_level=0.95, method="wilson")
lo, hi = ci.low, ci.high
eq("Wilson lo (126/400)", r["wilson_126_400"][0], lo)
eq("Wilson hi (126/400)", r["wilson_126_400"][1], hi)
print("paths:", r["paths"])
print("STATS CROSS-CHECK", "PASSED" if bad == 0 else f"FAILED ({bad})")
sys.exit(1 if bad else 0)
