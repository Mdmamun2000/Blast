import matplotlib; matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib.patches import FancyBboxPatch, Rectangle
import os
# Draws the protocol diagrams used in the report. Usage: python3 experiments/diagrams.py
OUT = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "figures")
INK = "#1f2937"; BLUE = "#1d4ed8"; RED = "#b91c1c"; GREY = "#6b7280"
plt.rcParams.update({"font.family": "DejaVu Sans", "font.size": 10})

def box(ax, x, y, w, h, text, fc, fs=12, bold=True):
    ax.add_patch(FancyBboxPatch((x - w/2, y - h/2), w, h, boxstyle="round,pad=0.02,rounding_size=0.08",
                                fc=fc, ec=INK, lw=1.3))
    ax.text(x, y, text, ha="center", va="center", fontsize=fs, weight="bold" if bold else "normal", color=INK)

def arrow(ax, x1, y1, x2, y2, color=INK, ls="-", lw=1.6):
    ax.annotate("", xy=(x2, y2), xytext=(x1, y1),
                arrowprops=dict(arrowstyle="-|>", color=color, lw=lw, ls=ls, mutation_scale=14))

# ---------- Figure: sequence diagram ----------
fig, ax = plt.subplots(figsize=(8, 8.2))
ax.set_xlim(0, 10); ax.set_ylim(0.7, 17.6); ax.axis("off")
S, R = 3.0, 7.6
box(ax, S, 17.0, 2.2, 0.7, "File sender", "#e0e7ff")
box(ax, R, 17.0, 2.4, 0.7, "File receiver", "#e0e7ff")
ax.plot([S, S], [0.9, 16.6], color=GREY, ls="--", lw=1); ax.plot([R, R], [0.9, 16.6], color=GREY, ls="--", lw=1)
msgs = [  # (y, dir, label, lost, note)
 (16.0, 1, "FILE_HDR (name, size, record size, M)", False),
 (15.1, -1, "FILE_HDR_ACK (status, agreed record size, M)", False),
 (13.9, 1, "DATA {(1,16)}  r1 … r16", False),
 (13.1, 1, "DATA {(17,32)}  r17 … r32", True),
 (12.3, 1, "DATA {(33,48)}  r33 … r48", False),
 (11.3, 1, "IS_BLAST_OVER (seq 1, 1, 48)", False),
 (10.4, -1, "REC_MISS (seq 1, {(17,32)})", False),
 (9.4, 1, "DATA {(17,32)}  r17 … r32   (resent)", False),
 (8.4, 1, "IS_BLAST_OVER (seq 2, 1, 48)", True),
 (7.1, 1, "IS_BLAST_OVER (seq 2, 1, 48)   (resent)", False),
 (6.2, -1, "REC_MISS (seq 2, { })   → blast complete", False),
 (4.6, 1, "DISCONNECT", False),
 (3.7, -1, "DISCONNECT_ACK", False),
]
for y, d, lab, lost in msgs:
    x1, x2 = (S, R) if d == 1 else (R, S)
    if lost:
        xe = S + 0.72 * (R - S)
        ax.plot([S, xe], [y, y], color=RED, ls="--", lw=1.5)
        ax.text(xe, y, "✕", color=RED, ha="center", va="center", fontsize=15, weight="bold")
        ax.text(xe + 0.25, y - 0.05, "lost", color=RED, ha="left", va="center", fontsize=9, style="italic")
    else:
        arrow(ax, x1, y, x2, y, color=BLUE)
    ax.text((S + R) / 2, y + 0.18, lab, ha="center", va="bottom", fontsize=9.5, color=INK)
ax.annotate("", xy=(S - 0.15, 7.1), xytext=(S - 0.15, 8.4), arrowprops=dict(arrowstyle="<->", color=RED, lw=1))
ax.text(S - 0.3, 7.75, "timeout\n300 ms", color=RED, ha="right", va="center", fontsize=9)
ax.add_patch(Rectangle((R - 0.12, 1.0), 0.24, 2.5, fc="#fde68a", ec="#b45309"))
ax.text(R + 0.3, 2.25, "linger 3 s:\nstill answers\nIS_BLAST_OVER\nand DISCONNECT", fontsize=9, va="center")
for y0, y1, lab in [(14.7, 16.4, "Phase 1\nsetup"), (5.6, 14.4, "Phase 2\nblasts\n(repeat\nper blast)"), (3.2, 5.0, "Phase 3\nclose")]:
    ax.add_patch(Rectangle((0.15, y0), 0.12, y1 - y0, fc="#9ca3af", ec="none"))
    ax.text(0.45, (y0 + y1) / 2, lab, va="center", fontsize=9, color=INK)
plt.tight_layout(); plt.savefig(f"{OUT}/sequence.png", dpi=200); plt.close()

# ---------- Figure: receiver state machine ----------
fig, ax = plt.subplots(figsize=(8.4, 3.4))
ax.set_xlim(0, 12.4); ax.set_ylim(0.1, 4.6); ax.axis("off")
box(ax, 1.4, 3.6, 1.8, 0.8, "IDLE", "#dcfce7"); box(ax, 6.2, 3.6, 1.8, 0.8, "ACTIVE", "#e0e7ff"); box(ax, 11.0, 3.6, 1.8, 0.8, "LINGER", "#fef3c7")
arrow(ax, 2.35, 3.6, 5.25, 3.6); ax.text(3.8, 3.72, "FILE_HDR /\nsend FILE_HDR_ACK", ha="center", va="bottom", fontsize=9)
arrow(ax, 7.15, 3.6, 10.05, 3.6); ax.text(8.6, 3.72, "DISCONNECT /\nsend DISCONNECT_ACK", ha="center", va="bottom", fontsize=9)
ax.plot([11.0, 11.0, 1.4], [3.2, 2.55, 2.55], color=INK, lw=1.6); arrow(ax, 1.4, 2.55, 1.4, 3.2)
ax.text(6.2, 2.4, "linger timer (3 s) expires / free transfer state", ha="center", va="top", fontsize=9)
for x, t in [(1.4, "ignores DATA and\nqueries; waits for\nFILE_HDR"),
             (6.2, "DATA: pwrite records, set got[r]\nIS_BLAST_OVER: send REC_MISS\nrepeat FILE_HDR: re-send ACK"),
             (10.7, "IS_BLAST_OVER: send REC_MISS\nrepeat DISCONNECT: re-send ACK\nnew FILE_HDR: free state,\nstart next transfer (→ ACTIVE)")]:
    ax.text(x, 1.15, t, ha="center", va="center", fontsize=8.8, color=INK,
            bbox=dict(boxstyle="round,pad=0.35", fc="white", ec="#9ca3af"))
plt.tight_layout(); plt.savefig(f"{OUT}/receiver_fsm.png", dpi=200); plt.close()

# ---------- Figure: sender state machine ----------
fig, ax = plt.subplots(figsize=(8.4, 3.9))
ax.set_xlim(0, 12); ax.set_ylim(0.2, 5.9); ax.axis("off")
pos = {"CONNECT": (1.5, 4.2), "BLAST": (5.0, 4.2), "QUERY": (8.6, 4.2), "CLOSE": (8.6, 1.3), "DONE": (11.0, 1.3)}
cols = {"CONNECT": "#dcfce7", "BLAST": "#e0e7ff", "QUERY": "#e0e7ff", "CLOSE": "#fef3c7", "DONE": "#f3f4f6"}
for k, (x, y) in pos.items(): box(ax, x, y, 1.9 if k != "DONE" else 1.3, 0.8, k, cols[k], fs=11)
arrow(ax, 2.45, 4.2, 4.05, 4.2); ax.text(3.25, 4.35, "FILE_HDR_ACK", ha="center", va="bottom", fontsize=8.5)
arrow(ax, 5.95, 4.2, 7.65, 4.2); ax.text(6.8, 4.35, "blast sent /\nIS_BLAST_OVER", ha="center", va="bottom", fontsize=8.5)
# self loops
for x, y, lab in [(1.5, 4.6, "timeout (1 s) /\nre-send FILE_HDR"), (8.6, 4.6, "timeout (300 ms) /\nre-send query")]:
    ax.annotate("", xy=(x + 0.35, y), xytext=(x - 0.35, y),
                arrowprops=dict(arrowstyle="-|>", color=RED, lw=1.3, connectionstyle="arc3,rad=-1.4", mutation_scale=12))
    ax.text(x, y + 0.95, lab, ha="center", va="center", fontsize=8.5, color=RED)
ax.annotate("", xy=(8.95, 0.9), xytext=(8.25, 0.9),
            arrowprops=dict(arrowstyle="-|>", color=RED, lw=1.3, connectionstyle="arc3,rad=1.4", mutation_scale=12))
ax.text(7.4, 0.55, "timeout (300 ms) /\nre-send DISCONNECT", ha="center", va="center", fontsize=8.5, color=RED)
ax.annotate("", xy=(5.0, 3.8), xytext=(8.6, 3.8),
            arrowprops=dict(arrowstyle="-|>", color=INK, lw=1.4, connectionstyle="arc3,rad=-0.35", mutation_scale=14))
ax.text(6.5, 2.2, "REC_MISS(list ≠ ∅) / resend listed records\nREC_MISS(∅), more data / next blast", ha="center", fontsize=8.5)
arrow(ax, 8.6, 3.8, 8.6, 1.7); ax.text(8.75, 2.75, "REC_MISS(∅),\nlast blast /\nDISCONNECT", fontsize=8.5, va="center")
arrow(ax, 9.55, 1.3, 10.35, 1.3); ax.text(9.95, 1.85, "DISCONNECT_ACK\n(or 10 tries)", ha="center", fontsize=8.5)
plt.tight_layout(); plt.savefig(f"{OUT}/sender_fsm.png", dpi=200); plt.close()

# ---------- Figure: DATA packet layout ----------
fig, ax = plt.subplots(figsize=(8.4, 1.5))
ax.set_xlim(0, 12); ax.set_ylim(0.4, 2.0); ax.axis("off")
parts = [("type\n1 B", 1.0, "#e5e7eb"), ("N\n1 B", 0.9, "#e5e7eb"),
         ("st₁ | end₁\n8 B", 1.5, "#dbeafe"), ("…", 0.6, "#dbeafe"), ("stₙ | endₙ\n8 B", 1.5, "#dbeafe"),
         ("records of segment 1", 2.6, "#dcfce7"), ("…", 0.6, "#dcfce7"), ("records of segment N", 2.6, "#dcfce7")]
x = 0.3
for t, w, c in parts:
    ax.add_patch(Rectangle((x, 1.0), w, 0.9, fc=c, ec=INK)); ax.text(x + w/2, 1.45, t, ha="center", va="center", fontsize=9); x += w
ax.text(0.3 + 0.95, 0.65, "header", ha="center", fontsize=8.5, color=GREY)
ax.text(1.9 + 1.8, 0.65, "segment list (N ≤ 16)", ha="center", fontsize=8.5, color=GREY)
ax.text(5.5 + 2.9, 0.65, "≤ 16 records and ≤ 8192 data bytes", ha="center", fontsize=8.5, color=GREY)
plt.tight_layout(); plt.savefig(f"{OUT}/data_packet.png", dpi=200); plt.close()
print("diagrams written to figures/")
