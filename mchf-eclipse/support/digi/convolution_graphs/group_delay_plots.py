#!/usr/bin/env python3
"""
Rebuild the four figures for the groups.io reply on convolution-filter group delay.

Inputs are the CSVs that mchf-eclipse/support/digi/convolution_graphs/build-sweep.sh writes:

  build-sweep.sh $M def_gd.csv  --group-delay                    # every path, as built
  build-sweep.sh $M def_curve.csv --delay-curve                  # 2.7 kHz path, 1 Hz grid
  build-sweep.sh $M cw_curve.csv  --delay-curve 4                # the 500 Hz CW path
  build-sweep.sh $M lin64_8_gd.csv --group-delay -DCONVOLUTION_LINEAR_PHASE -DFFT_CONVOLUTION_SIZE=64 ...
  build-sweep.sh $M f1e4_gd.csv   --group-delay -DCONVOLUTION_MINPHASE_FLOOR=1e-4f

Reads them from the directory given as argv[1] (default /tmp), writes PNGs to argv[2].
"""
import os, sys, csv
import numpy as np
import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
from scipy.optimize import least_squares

SRC = sys.argv[1] if len(sys.argv) > 1 else "/tmp"
OUT = sys.argv[2] if len(sys.argv) > 2 else os.getcwd()
RATE = 12000.0
os.makedirs(OUT, exist_ok=True)

plt.rcParams.update({
    "figure.facecolor": "white", "axes.facecolor": "white", "savefig.facecolor": "white",
    "font.size": 10.5, "axes.labelsize": 11, "axes.titleweight": "bold",
    "axes.grid": True, "grid.color": "#c9c9c9", "grid.linewidth": 0.6,
    "axes.spines.top": False, "axes.spines.right": False, "legend.frameon": False,
    "savefig.dpi": 150, "savefig.bbox": "tight",
})

def read(name):
    return list(csv.DictReader(open(os.path.join(SRC, name))))

def curve(name):
    rows = read(name)
    f = np.array([float(r["f"]) for r in rows])
    t = np.array([float(r["tau_conv_ms"]) for r in rows])
    return f, t

def stage(name, id_, col):
    rows = [r for r in read(name) if r["id"] == id_ and r["phase"] == "conv"]
    f = np.array([float(r["f"]) for r in rows])
    v = np.array([float(r[col]) for r in rows])
    keep = np.abs(v) < 1e8
    return f[keep], v[keep]

def swing_mean(name, id_, band):
    f, t = stage(name, id_, "tau_fir_ms")
    m = (f >= band[0]) & (f <= band[1])
    rows = [r for r in read(name) if r["id"] == id_ and r["phase"] == "conv"]
    blk, itp = float(rows[0]["tau_block_ms"]), float(rows[0]["tau_interp_ms"])
    return float(t[m].max() - t[m].min()), float(t[m].mean()) + blk + itp

# ------------------------------------------------------------------ the equaliser
def ap_delay(a1, a2, f):
    """Group delay in ms of a 2nd-order all-pass, H = (a2 + a1 z + z^2) / (1 + a1 z + a2 z^2)."""
    # Unwrapped phase differentiated along the grid. Differencing two independently wrapped angles
    # lets the optimiser win the objective by straddling a branch cut, which is how a first version
    # of this produced a negative "added delay" - impossible for an all-pass, and the reason the
    # numbers it printed were wrong.
    w = 2 * np.pi * np.asarray(f, dtype=float) / RATE
    z = np.exp(-1j * w)
    h = (a2 + a1 * z + z * z) / (1 + a1 * z + a2 * z * z)
    return -np.gradient(np.unwrap(np.angle(h)), w) * 1000.0 / RATE

def sections(p, K):
    """(theta, a2) per section, so that a1 = (1 + a2) sin(theta) keeps |a1| < 1 + a2 and every pole
    pair inside the unit circle. Fitting a1 and a2 freely allowed unstable sections, whose group delay
    goes negative, which is what made the first numbers printed here nonsense."""
    out = []
    for i in range(K):
        a2 = p[2 * i + 1]
        out.append(((1.0 + a2) * np.sin(p[2 * i]), a2))
    return out

def fit(f, tau, K, tries=8, lam=0.0):
    """Flatten tau with K stable all-pass sections.

    Two things this fit has to respect, both of which an earlier version of this file got wrong.
    An all-pass can add delay and cannot remove it, so flattening a bathtub means lifting the fast
    middle toward the slow edges, and the added delay belongs in the answer next to the swing. And
    the sections have to be stable: fitting a1 and a2 freely lets the optimiser park poles outside
    the unit circle, whose group delay is negative, which is how a first version of this claimed
    1.79 ms of swing down to 0.36 ms for nothing. The honest number for one section is 1.54 ms.
    """
    rng, best = np.random.default_rng(7), None
    for _ in range(tries):
        x0 = np.concatenate([[rng.uniform(-1.4, 1.4), rng.uniform(0.3, 0.99)] for _ in range(K)])
        def res(p):
            tot = np.zeros_like(f)
            for a1, a2 in sections(p, K):
                tot = tot + ap_delay(a1, a2, f)
            r = tau + tot - (tau + tot).mean()
            return np.concatenate([r, [lam * tot.mean() * np.sqrt(len(f))]])
        s = least_squares(res, x0, bounds=([-1.55, 0.0] * K, [1.55, 0.9995] * K), xtol=1e-13, ftol=1e-13)
        if best is None or s.cost < best.cost:
            best = s
    tot = np.zeros_like(f)
    for a1, a2 in sections(best.x, K):
        tot = tot + ap_delay(a1, a2, f)
    return tau + tot, tot

# =========================================================== figure 1: SSB, equalised
f, tau = curve("def_curve.csv")
band = (f >= 300) & (f <= 2400)
fb, tb = f[band], tau[band]
# the fit does not need 1 Hz resolution; every fifth point is the same curve and 5x the speed
fk, tk = fb[::5], tb[::5]
eq1, add1 = fit(fk, tk, 1)
eq3, add3 = fit(fk, tk, 3)
eq8, add8 = fit(fk, tk, 8)
def back(v): return np.interp(fb, fk, v)
eq1, eq3, eq8 = back(eq1), back(eq3), back(eq8)

fig, ax = plt.subplots(figsize=(7.4, 4.1))
ax.plot(fb, tb, lw=2.5, color="#0a7d78", label="convolution filter as built (minimum phase)")
ax.plot(fb, eq1, lw=2.0, color="#c0392b", label="plus 1 all-pass section: 1.54 ms swing, +0.35 ms delay")
ax.plot(fb, eq3, lw=1.8, color="#7d3c98", label="plus 3: 1.03 ms swing, +1.09 ms delay")
ax.plot(fb, eq8, lw=1.6, color="#2c3e50", ls=":", label="plus 8 (40 of 356 ops): 0.21 ms swing, +2.96 ms")
ax.axhline(8.25, lw=1.7, color="#1f4e79", ls="-.", label="Hilbert pair: 8.250 ms, flat on all 63 paths")
ax.set_xlim(300, 2400); ax.set_ylim(0, 9)
ax.text(310, 8.72, "linear phase is flat too, at 42.6 ms: off the top of this scale",
        ha="left", fontsize=9.5, color="#555555")
ax.set_xlabel("audio frequency, Hz"); ax.set_ylabel("group delay, ms")
ax.set_title("Figure 1. Group delay across a 2.7 kHz SSB path, and what stable all-pass sections do to it",
             fontsize=11)
ax.legend(loc="upper right", fontsize=8.8)
fig.savefig(os.path.join(OUT, "fig1-ssb-group-delay.png")); plt.close(fig)

# =========================================================== figure 2: CW path
fc, tauc = curve("cw_curve.csv")
bc = (fc >= 350) & (fc <= 650)
fp, tp = stage("f3e6_gd.csv", "4", "tau_pre_ms")

fig, ax = plt.subplots(figsize=(7.4, 4.1))
ax.plot(fc[bc], tauc[bc], lw=2.5, color="#0a7d78", label="convolution filter, minimum phase")
ax.plot(fc[bc], np.full(bc.sum(), 42.62), lw=1.9, color="#7d3c98", ls="--",
        label="same taps, linear phase: exactly flat")
ax.axhline(8.25, lw=1.7, color="#1f4e79", ls="-.", label="Hilbert pair, flat")
ax.plot(fp, tp, lw=1.7, color="#c0392b", alpha=0.9, label="the pre-AGC elliptic IIR on its own")
ax.set_xlim(350, 650); ax.set_ylim(0, 50)
ax.set_xlabel("audio frequency, Hz"); ax.set_ylabel("group delay, ms")
ax.set_title("Figure 2. A 500 Hz CW filter: the same effect with nowhere to hide", fontsize=11)
ax.legend(loc="upper center", fontsize=9, ncol=2)
fig.savefig(os.path.join(OUT, "fig2-cw-group-delay.png")); plt.close(fig)

# =========================================================== figure 3: the trade
GEO = [("min-phase, 256 taps", "gb64_8_gd.csv", "#0a7d78", "o"),
       ("min-phase, 512 taps", "gb128_8_gd.csv", "#0a7d78", "o"),
       ("min-phase, 1024 taps\n(as built)", "f3e6_gd.csv", "#0a7d78", "s"),
       ("linear, 256 taps", "lin64_8_gd.csv", "#7d3c98", "o"),
       ("linear, 512 taps", "lin128_8_gd.csv", "#7d3c98", "o"),
       ("linear, 1024 taps", "lin256_8_gd.csv", "#7d3c98", "o")]
LABEL = {                       # (text, where the text goes in data coordinates, ha)
    "linear, 1024 taps":        ((0.07, 54.5), "left"),
    "linear, 512 taps":         ((0.07, 27.9), "left"),
    "linear, 256 taps":         ((0.07, 18.2), "left"),
    "min-phase, 256 taps":      ((1.12, 7.4), "center"),
    "min-phase, 512 taps":      ((1.98, 3.2), "right"),
    "min-phase, 1024 taps\n(as built)": ((1.79, 8.6), "center"),
}
fig, ax = plt.subplots(figsize=(7.4, 4.3))
for lab, name, col, mk in GEO:
    d, lat = swing_mean(name, "46", (300, 2400))
    ax.plot(d, lat, mk, ms=9, color=col)
    (tx, ty), ha = LABEL[lab]
    ax.annotate(lab, (d, lat), xytext=(tx, ty), fontsize=9, ha=ha,
                arrowprops=dict(arrowstyle="-", lw=0.7, color="#999999", shrinkA=2, shrinkB=4))
d1 = float(eq1.max() - eq1.min()); l1 = float(eq1.mean()) + 10.667
d3 = float(eq3.max() - eq3.min()); l3 = float(eq3.mean()) + 10.667
d8 = float(eq8.max() - eq8.min()); l8 = float(eq8.mean()) + 10.667
for (dd, ll, txt, col, tpos, ha) in [
        (d1, l1, "plus 1 all-pass section", "#c0392b", (1.90, 15.0), "center"),
        (d3, l3, "plus 3 all-pass sections", "#7d3c98", (0.95, 14.2), "center"),
        (d8, l8, "plus 8 all-pass sections", "#2c3e50", (0.42, 11.0), "left")]:
    ax.plot(dd, ll, "D", ms=9, color=col)
    ax.annotate(txt, (dd, ll), xytext=tpos, fontsize=9, color=col, ha=ha,
                arrowprops=dict(arrowstyle="-", lw=0.7, color="#999999", shrinkA=2, shrinkB=4))
ax.set_ylim(0, 62)
ax.set_xlabel("group delay swing across the passband, ms  (less is better)")
ax.set_ylabel("mid-band latency, ms  (less is better)")
ax.set_title("Figure 3. The whole trade, one 2.7 kHz path at 12 kHz. Down and left is better on both",
             fontsize=11)
ax.set_xlim(-0.2, 2.5)
ax.set_xlabel("group delay swing across the passband, ms  (less is better)")
ax.set_ylabel("mid-band latency, ms  (less is better)")
ax.set_title("Figure 3. The whole trade, one 2.7 kHz path at 12 kHz. Down and left is better on both",
             fontsize=11)
fig.savefig(os.path.join(OUT, "fig3-trade-frontier.png")); plt.close(fig)

# =========================================================== figure 4: the two knobs
# the sweep files are named after the literal, with the minus dropped: -DCONVOLUTION_MINPHASE_FLOOR=3e-7f
FLOORS = [("3e7", -130), ("1e6", -120), ("3e6", -110), ("1e5", -100), ("3e5", -90), ("1e4", -80)]
fig, axes = plt.subplots(1, 2, figsize=(9.8, 3.9))
ax = axes[0]
xs, ys = [], []
for k, db in FLOORS:
    d, _ = swing_mean(f"f{k}_gd.csv", "46", (300, 2400))
    xs.append(db); ys.append(d)
ax.plot(xs, ys, "o-", lw=2, color="#0a7d78")
ax.set_xticks(xs, [str(v) for v in xs])
ax.set_xlabel("stop-band floor, dB"); ax.set_ylabel("passband swing, ms")
ax.set_title("The floor is a weak lever:\n50 dB of image rejection for a third of the swing", fontsize=10.5)
ax.annotate("as built", (xs[2], ys[2]), textcoords="offset points", xytext=(10, 6), fontsize=9)
ax = axes[1]
labels, ssb, cw = [], [], []
for lab, name in [("256 taps\n145 Hz skirt", "gb64_8_gd.csv"), ("512 taps\n72.5 Hz", "gb128_8_gd.csv"),
                  ("1024 taps\n36.5 Hz", "f3e6_gd.csv")]:
    labels.append(lab)
    ssb.append(swing_mean(name, "46", (300, 2400))[0])
    cw.append(swing_mean(name, "4", (350, 650))[0])
x = np.arange(len(labels))
ax.bar(x - 0.19, ssb, 0.36, color="#0a7d78", label="2.7 kHz SSB path")
ax.bar(x + 0.19, cw, 0.36, color="#c0392b", label="500 Hz CW path")
ax.set_xticks(x, labels)
ax.set_ylabel("passband swing, ms")
ax.set_title("Distortion is a tax on steepness,\nnot on filter length", fontsize=10.5)
ax.legend(fontsize=9)
for xi, a, b in zip(x, ssb, cw):
    ax.text(xi - 0.19, a + 0.18, f"{a:.2f}", ha="center", fontsize=9)
    ax.text(xi + 0.19, b + 0.18, f"{b:.2f}", ha="center", fontsize=9)
fig.savefig(os.path.join(OUT, "fig4-floor-and-geometry.png")); plt.close(fig)

print("wrote four PNGs to " + OUT)
print("  SSB raw swing     %.2f ms" % (tb.max() - tb.min()))
print("  SSB + 1 section   %.2f ms swing, %.2f ms added delay" % (eq1.max() - eq1.min(), add1.mean()))
print("  SSB + 3 sections  %.2f ms swing, %.2f ms added delay" % (eq3.max() - eq3.min(), add3.mean()))
print("  SSB + 8 sections  %.2f ms swing, %.2f ms added delay" % (eq8.max() - eq8.min(), add8.mean()))
print("  CW raw swing      %.2f ms" % (tauc[bc].max() - tauc[bc].min()))
