# Summarise every experiment CSV, compare with a simple loss model, and draw the result charts.
# Usage (from the repo root): python3 experiments/analyze.py
# Reads results.csv and experiments/data/*.csv; writes experiments/stats.json and figures/*.png
import csv, json, os, statistics as st, math
import matplotlib; matplotlib.use("Agg")
import matplotlib.pyplot as plt
D = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(D)
PROJ = os.path.join(ROOT, "results.csv")
EXP = os.path.join(D, "data"); FIG = os.path.join(ROOT, "figures")
FILE_BYTES = 12000021
plt.rcParams.update({"font.family": "DejaVu Sans", "font.size": 10, "axes.spines.top": False, "axes.spines.right": False})
C1, C2, C3 = "#1d4ed8", "#b45309", "#047857"

def load(path):
    rows = list(csv.DictReader(open(path)))
    for r in rows:
        for k in r: r[k] = float(r[k]) if r[k] not in ("",) else None
    return rows

def summ(rows):
    ok = [r for r in rows if r["ok"] == 1]
    tp = [r["throughput_mbps"] for r in ok]
    drop = sum(r["tx_dropped"] + r["rx_dropped"] for r in rows)
    tot = sum(r["tx_total"] + r["rx_total"] for r in rows)
    return dict(n=len(rows), ok=len(ok), mean=st.mean(tp), min=min(tp), max=max(tp), median=st.median(tp),
                time=st.mean(r["time_s"] for r in ok), timeouts=st.mean(r["timeouts"] for r in ok),
                resent=st.mean(r["records_resent"] for r in ok), pkts=st.mean(r["data_pkts"] for r in ok),
                lost=drop / len(rows), measured_loss=100 * drop / tot if tot else 0)

def by_loss(rows):
    g = {}
    for r in rows: g.setdefault(r["loss"], []).append(r)
    return {l: summ(v) for l, v in sorted(g.items())}

def model(p, n_rec=23438, rs=512, M=1000, T=0.3):
    """Independent loss p on every packet. Returns expected resent records, timeouts and time."""
    per_pkt = min(16, 8192 // rs)
    blasts = []
    left = n_rec
    while left > 0:
        b = min(M, left); blasts.append(math.ceil(b / per_pkt)); left -= b
    q = 1 - (1 - p) ** 2                       # query or its reply lost
    resent = n_rec * p / (1 - p) if p < 1 else float("inf")
    rounds = 0.0
    for n in blasts:                            # rounds until every packet of the blast got through
        r = 1.0; k = 1
        while True:
            term = 1 - (1 - p ** k) ** n
            r += term; k += 1
            if term < 1e-9 or k > 200: break
        rounds += r
    timeouts = rounds * q / (1 - q)
    return dict(resent=resent, timeouts=timeouts, time=timeouts * T, queries=rounds)

S = {}
base = load(PROJ)
S["baseline"] = {f"{k:g}": v for k, v in by_loss(base).items()}
S["baseline_runs"] = len(base); S["baseline_ok"] = sum(r["ok"] == 1 for r in base)
S["model300"] = {f"{l:g}": model(l) for l in sorted({r["loss"] for r in base})}
for name in sorted(os.listdir(EXP)):
    rows = load(os.path.join(EXP, name)); key = name[:-4]
    S[key] = {f"{k:g}": v for k, v in by_loss(rows).items()} if key.startswith("SWEEP") else summ(rows)
    S[key + "_runs"] = len(rows)
S["model50"] = {f"{l:g}": model(l, T=0.05) for l in [0, 0.01, 0.02, 0.05, 0.1, 0.15, 0.2, 0.3]}
for T in [50, 100, 300, 1000]: S[f"modelT_{T}"] = model(0.10, T=T / 1000)
for M in [200, 500, 1000, 2000, 5000, 10000]: S[f"modelM_{M}"] = model(0.10, M=M)
for rs in [256, 512, 1024]: S[f"modelRS_{rs}"] = model(0.10, n_rec=math.ceil(FILE_BYTES / rs), rs=rs)
all_runs = sum(v for k, v in S.items() if k.endswith("_runs"))
all_ok = S["baseline_ok"] + sum(1 for n in os.listdir(EXP) for r in load(os.path.join(EXP, n)) if r["ok"] == 1)
S["all_runs"], S["all_ok"] = all_runs, all_ok
json.dump(S, open(os.path.join(D, "stats.json"), "w"), indent=1)

def errfig(ax, xs, ss, color, label, marker="o"):
    m = [s["mean"] for s in ss]
    ax.errorbar(xs, m, yerr=[[a - s["min"] for a, s in zip(m, ss)], [s["max"] - a for a, s in zip(m, ss)]],
                color=color, marker=marker, capsize=4, lw=1.8, ms=5, label=label)

# Fig: baseline throughput vs loss (+ 50 ms sweep)
fig, ax = plt.subplots(figsize=(7, 4.2))
ls = sorted(float(k) for k in S["baseline"])
errfig(ax, [l * 100 for l in ls], [S["baseline"][f"{l:g}"] for l in ls], C1, "timeout 300 ms (baseline, Oct.)")
if "SWEEP_50" in S:
    l2 = sorted(float(k) for k in S["SWEEP_50"])
    errfig(ax, [l * 100 for l in l2], [S["SWEEP_50"][f"{l:g}"] for l in l2], C3, "timeout 50 ms", marker="s")
ax.set_yscale("log"); ax.set_xlabel("Packet loss rate (%)"); ax.set_ylabel("Throughput (Mbit/s, log scale)")
ax.grid(True, which="both", alpha=0.25); ax.legend(frameon=False)
plt.tight_layout(); plt.savefig(f"{FIG}/throughput_vs_loss.png", dpi=200); plt.close()

# Fig: time vs model
fig, ax = plt.subplots(figsize=(7, 3.8))
ax.plot([l * 100 for l in ls], [S["baseline"][f"{l:g}"]["time"] for l in ls], "o-", color=C1, label="measured transfer time")
ax.plot([l * 100 for l in ls], [S["model300"][f"{l:g}"]["time"] for l in ls], "--", color=C2, label="model: expected timeouts × 300 ms")
ax.set_xlabel("Packet loss rate (%)"); ax.set_ylabel("Transfer time (s)"); ax.grid(True, alpha=0.25); ax.legend(frameon=False)
plt.tight_layout(); plt.savefig(f"{FIG}/time_vs_model.png", dpi=200); plt.close()

# Fig: tuning (3 panels)
fig, axs = plt.subplots(1, 3, figsize=(10, 3.4), sharey=False)
for ax, keys, xs, xl in [(axs[0], [f"T_{t}" for t in [50, 100, 300, 1000]], ["50", "100", "300", "1000"], "Timeout (ms)"),
                         (axs[1], [f"M_{m}" for m in [200, 500, 1000, 2000, 5000, 10000]], ["200", "500", "1k", "2k", "5k", "10k"], "Blast size M (records)"),
                         (axs[2], [f"RS_{r}" for r in [256, 512, 1024]], ["256", "512", "1024"], "Record size (bytes)")]:
    ss = [S[k] for k in keys]; x = list(range(len(ss)))
    errfig(ax, x, ss, C1, None)
    ax.set_xticks(x); ax.set_xticklabels(xs); ax.set_xlabel(xl); ax.grid(True, alpha=0.25)
axs[0].set_ylabel("Throughput (Mbit/s)")
plt.tight_layout(); plt.savefig(f"{FIG}/tuning.png", dpi=200); plt.close()
print(f"{all_ok}/{all_runs} transfers correct; wrote stats.json and charts to figures/")
