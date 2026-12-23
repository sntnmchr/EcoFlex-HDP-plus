"""Figures of Section IV (experimental results).

    python3 eval/figures/plot_results.py

reads the values in eval/figures/data/*.csv and writes six PDF files to eval/figures/out/:
    fig_seq_time.pdf      execution time of the three recognition tasks, CPU or sequencer
    fig_encoding_ways.pdf encoding time for each sample of the three datasets: CPU, sequencer with one
                          sample in one transfer, sequencer with up to 4096 samples in one transfer
    fig_sample_time.pdf   time for each sample of the three datasets and its parts
    fig_resources.pdf     LUTs and flip-flops of the four designs
    fig_accuracy.pdf      accuracy for random and trained vectors
    fig_power.pdf         power of the board read on a USB power meter
Each figure is one column wide (3.5 in). Needs numpy, pandas and matplotlib.
The bar charts follow the look of the charts in the DATE 2024 paper: light fill colours
without hatches, a light dashed grid behind the bars, and the legend in a frame under the axes.
The accuracy figure (points and lines) keeps its marks and colours and takes the same grid and legend.
The font is Liberation Sans (Arial or Helvetica if it is not installed); the PDF
files embed it as TrueType, so they hold no Type 3 fonts.
"""
from pathlib import Path

import matplotlib
import matplotlib.pyplot as plt
import numpy as np
import pandas as pd
from matplotlib.lines import Line2D
from matplotlib.patches import Patch

HERE = Path(__file__).resolve().parent
DATA = HERE / "data"
OUT = HERE / "out"
OUT.mkdir(exist_ok=True)

STYLE = {
    "font.family": ["sans-serif"],
    "font.sans-serif": ["Liberation Sans", "Arial", "Helvetica", "DejaVu Sans"],
    "font.size": 8.0,
    "axes.labelsize": 8.0,
    "axes.titlesize": 8.0,
    "axes.titlelocation": "left",
    "axes.linewidth": 0.6,
    "axes.spines.right": False,
    "axes.spines.top": False,
    "legend.fontsize": 7.0,
    "legend.frameon": False,
    "xtick.labelsize": 7.0,
    "ytick.labelsize": 7.0,
    "xtick.major.size": 3.0,
    "ytick.major.size": 3.0,
    "xtick.major.width": 0.6,
    "ytick.major.width": 0.6,
    "patch.linewidth": 0.6,
    "hatch.linewidth": 0.5,
    "mathtext.fontset": "custom",          # the italic W of the counter width in the same font as the text
    "mathtext.rm": "Liberation Sans",
    "mathtext.it": "Liberation Sans:italic",
    "mathtext.bf": "Liberation Sans:bold",
    "pdf.fonttype": 42,
    "ps.fonttype": 42,
    "savefig.dpi": 400.0,
}

BITS = (256, 512, 1024)
# Fill colours of the bar charts. The light blue and the light red are those of the charts in the DATE 2024 paper.
C_HPU, C_CPU, C_POST = "#B4D7E5", "#E48782", "#F3CE86"   # transfer and HPU; CPU; CPU after the transfer
C_ALL = "#B4DBA9"                                          # a whole time that is not split into parts
C_RES = ("#9F86C9", "#C7B5E3", "#E9E1F4")                  # blocks of the design: Bound unit, HD cores, others
GRID = "#CCCCCC"
GREY = "#6B6B6B"
DASH = (0, (5, 1.5, 1, 1.5))   # reference lines: dash-dot, to differ from the dashed grid
ON_GRID = dict(facecolor="white", edgecolor="none", pad=0.8)   # background of a text that lies on the grid


def bar_look(ax):
    """Light dashed grid behind the bars."""
    ax.grid(True, linestyle=(0, (3, 2)), linewidth=0.5, color=GRID)
    ax.set_axisbelow(True)


def legend_below(fig, handles, ncol, **kw):
    """Legend in a frame under the axes."""
    kw.setdefault("handlelength", 1.4 if all(isinstance(h, Patch) for h in handles) else 2.0)
    return fig.legend(handles=handles, loc="lower center", bbox_to_anchor=(0.56, 0.0), ncol=ncol, frameon=True, fancybox=True,
                      edgecolor=GRID, framealpha=1.0, borderpad=0.5, **kw)


def draw_seq_time():
    """Learning phase of the recognition tasks: mean of the second and third of three runs.
    The times reported in the DATE 2024 paper (column reported_s) are given in the text and not drawn."""
    d = pd.read_csv(DATA / "seq_time.csv").set_index(["task", "method"])
    fig, axs = plt.subplots(1, 3, figsize=(3.5, 2.2), gridspec_kw=dict(wspace=0.75, left=0.125, right=0.995, top=0.91, bottom=0.335))
    for ax, (task, title) in zip(axs, (("image", "Image"), ("voice", "Voice"), ("language", "Language"))):
        cpu, seq = d.loc[(task, "cpu")], d.loc[(task, "sequencer")]
        bar_look(ax)
        for x, r in enumerate((cpu, seq)):
            ax.bar(x, r.transfer_hpu_s, 0.62, color=C_HPU, edgecolor="none")
            ax.bar(x, r.cpu_s, 0.62, bottom=r.transfer_hpu_s, color=C_CPU, edgecolor="none")
        ax.text(1, seq.exec_s * 1.12 + 0.01 * cpu.exec_s, f"{cpu.exec_s / seq.exec_s:.1f}×\nshorter", ha="center", va="bottom", fontsize=7, linespacing=1.0, bbox=ON_GRID)
        ax.set_xticks([0, 1], ["CPU", "Seq."])
        ax.set_xlim(-0.6, 1.6)
        ax.set_ylim(0, cpu.exec_s * 1.07)
        ax.set_title(title)
    axs[0].set_ylabel("Execution time (s)")
    fig.supxlabel("Configuration signals from the CPU or the sequencer (Seq.)", fontsize=8, y=0.13)
    legend_below(fig, [Patch(facecolor=C_CPU, label="CPU"), Patch(facecolor=C_HPU, label="Transfer and HPU")],
                 ncol=2, columnspacing=1.5)
    return fig


def draw_sample_time():
    """Time for each sample (median of five runs), split into the CPU before the transfer, the transfer and the HPU, and the CPU after it."""
    d = pd.read_csv(DATA / "sample_time.csv").set_index(["dataset", "bits", "phase"])
    fig, axs = plt.subplots(3, 1, figsize=(3.5, 3.9), sharex=True, gridspec_kw=dict(hspace=0.32, left=0.135, right=0.995, top=0.935, bottom=0.24))
    phases = ("Encoding", "Learning", "Inference")
    off, bw = (-0.28, 0.0, 0.28), 0.24
    titles = {"cardio": "CARDIO (21 features)", "emg": "EMG (12 features)", "ucihar": "UCIHAR (561 features)"}
    for ax, task in zip(axs, titles):
        top = 0.0
        bar_look(ax)
        for g, ph in enumerate(phases):
            for o, bits in zip(off, BITS):
                r = d.loc[(task, bits, ph)]
                ax.bar(g + o, r.cpu_input_us, bw, color=C_CPU, edgecolor="none")
                ax.bar(g + o, r.transfer_hpu_us, bw, bottom=r.cpu_input_us, color=C_HPU, edgecolor="none")
                if r.cpu_result_us > 0:
                    ax.bar(g + o, r.cpu_result_us, bw, bottom=r.cpu_input_us + r.transfer_hpu_us, color=C_POST, edgecolor="none")
                top = max(top, r.cpu_input_us + r.transfer_hpu_us + r.cpu_result_us)
        ax.set_ylim(0, top * 1.08)
        ax.set_xlim(-0.55, 2.55)
        ax.set_title(titles[task])
    axs[-1].set_xticks([g + o for g in range(3) for o in off], [str(b) for _ in range(3) for b in BITS])
    for g, ph in enumerate(phases):
        axs[-1].text(g, -0.25, ph, transform=axs[-1].get_xaxis_transform(), ha="center", va="top", fontsize=8)
    fig.supxlabel("Phase and vector length (bits)", fontsize=8, y=0.112)
    fig.supylabel("Time for each sample (µs)", fontsize=8, x=0.008, y=0.6)
    legend_below(fig, [Patch(facecolor=C_CPU, label="CPU: writes the input"), Patch(facecolor=C_HPU, label="Transfer and HPU"),
                       Patch(facecolor=C_POST, label="CPU: reads the results, searches")], ncol=2, columnspacing=1.2)
    return fig


def draw_resources():
    """LUTs and flip-flops after place and route for XC7Z020; the grey line is the 53,200 LUTs of the device."""
    d = pd.read_csv(DATA / "resources.csv").set_index(["bits", "counter_bits", "resource"])
    cfgs = ((256, 16), (512, 16), (1024, 16), (1024, 26))
    g = C_RES
    fig, axs = plt.subplots(1, 2, figsize=(3.5, 2.45), sharey=True, gridspec_kw=dict(wspace=0.08, left=0.125, right=0.995, top=0.915, bottom=0.37))
    for ax, key, title in zip(axs, ("lut", "ff"), ("(a) LUTs", "(b) Flip-flops")):
        bar_look(ax)
        for x, (bits, cw) in enumerate(cfgs):
            r = d.loc[(bits, cw, key)] / 1000
            ax.bar(x, r.bound_unit, 0.66, color=g[0], edgecolor="none")
            ax.bar(x, r.hd_cores, 0.66, bottom=r.bound_unit, color=g[1], edgecolor="none")
            ax.bar(x, r.others, 0.66, bottom=r.bound_unit + r.hd_cores, color=g[2], edgecolor="none")
        ax.set_xticks(range(4), [f"{b}\n{c}" for b, c in cfgs])
        ax.set_xlim(-0.6, 3.6)
        ax.set_title(title)
    axs[0].set_ylim(0, 58)
    axs[0].set_ylabel("Number (thousands)")
    axs[0].axhline(53.2, color=GREY, linewidth=0.9, linestyle="-")
    axs[0].text(-0.5, 53.9, "53,200 LUTs in XC7Z020", fontsize=7, color=GREY, ha="left", va="bottom", bbox=ON_GRID)
    fig.supxlabel("Vector length (upper) and counter width $W$ (lower), bits", fontsize=8, y=0.125)
    legend_below(fig, [Patch(facecolor=g[0], label="Bound unit"), Patch(facecolor=g[1], label="HD cores"), Patch(facecolor=g[2], edgecolor=GRID, linewidth=0.4, label="Others")],
                 ncol=3, columnspacing=1.5)
    return fig


def draw_accuracy():
    """Accuracy on the test data: small points are single seeds, large markers and lines are the means over the seeds."""
    d = pd.read_csv(DATA / "accuracy.csv")
    major = pd.read_csv(DATA / "largest_class.csv").set_index("dataset").largest_class_pct
    kinds = (("random", GREY, "o", -0.14), ("trained", "#AA3377", "s", 0.0), ("trained_with_class_vectors", "#228833", "^", 0.14))
    rng = np.random.default_rng(1)
    fig, axs = plt.subplots(1, 3, figsize=(3.5, 2.6), sharey=True, gridspec_kw=dict(wspace=0.06, left=0.125, right=0.995, top=0.915, bottom=0.34))
    for ax, task in zip(axs, ("cardio", "emg", "ucihar")):
        t = d[d.dataset == task]
        bar_look(ax)
        if major[task] > 55:
            ax.axhline(major[task], color=GREY, linewidth=0.9, linestyle=DASH, zorder=1)
        alone = t.vectors.nunique() == 1
        for kind, color, marker, dx in kinds:
            k = t[t.vectors == kind]
            if k.empty:
                continue
            dx = 0.0 if alone else dx
            vals = [k[k.bits == b].accuracy.values for b in BITS]
            for x, v in enumerate(vals):
                ax.plot(x + dx + rng.uniform(-0.05, 0.05, len(v)), v, linestyle="none", marker="o", markersize=2.4, color=color, alpha=0.45, markeredgewidth=0)
            ax.plot(np.arange(3) + dx, [v.mean() for v in vals], color=color, linewidth=1.0, marker=marker, markersize=4.2, markeredgecolor="white", markeredgewidth=0.4)
        ax.set_xticks(range(3), [str(b) for b in BITS])
        ax.set_xlim(-0.5, 2.5)
        ax.set_title(task.upper())
    axs[0].set_ylim(53, 100)
    axs[0].set_ylabel("Accuracy (%)")
    fig.supxlabel("Vector length (bits)", fontsize=8, y=0.165)
    legend_below(fig, [Line2D([], [], color=GREY, marker="o", markersize=4.2, linewidth=1.0, label="Random vectors"),
                       Line2D([], [], color="#AA3377", marker="s", markersize=4.2, linewidth=1.0, label="Trained vectors"),
                       Line2D([], [], color="#228833", marker="^", markersize=4.2, linewidth=1.0, label="Trained vectors and class vectors"),
                       Line2D([], [], color=GREY, linewidth=0.9, linestyle=DASH, label="Always the largest class")],
                 ncol=2, columnspacing=1.2)
    return fig


def draw_encoding_ways():
    """Encoding time for each sample (median of five runs, 1024 bits) in three cases on the same bitstream.
    A: the CPU generates the configuration signals with the library of the DATE 2024 paper, one execution of the HPU for each sample.
    B: the sequencer generates the signals, one transfer for each sample. C: the sequencer, up to 4096 samples in one transfer.
    encoding_ways.csv is the file from the board (cmp14.csv), unchanged. Setting 1: receive buffer without the CPU cache, as in
    the DATE version. Setting 2: with the CPU cache. A and B are taken from setting 1 and C from setting 2 (for the encoding of B
    and C the two settings agree within 1.2%). The quantity A_build of the file is not drawn: it includes the reset of the DMA
    unit, which B and C also do before every transfer."""
    d = pd.read_csv(DATA / "encoding_ways.csv").set_index(["dataset", "setting", "quantity"])["median"]
    fig, axs = plt.subplots(1, 3, figsize=(3.5, 2.1), gridspec_kw=dict(wspace=0.5, left=0.16, right=0.995, top=0.835, bottom=0.33))
    titles = {"cardio": "CARDIO\n21 features", "emg": "EMG\n12 features", "ucihar": "UCIHAR\n561 features"}
    for ax, task in zip(axs, titles):
        a, b, c = d[(task, 1, "A_encoding")], d[(task, 1, "B_encoding")], d[(task, 2, "C_encoding")]
        bar_look(ax)
        ax.bar([0, 1, 2], [a, b, c], 0.62, color=C_ALL, edgecolor="none")
        for x, v in ((1, b), (2, c)):
            ax.text(x, v + 0.025 * a, f"{a / v:.1f}×", ha="center", va="bottom", fontsize=7, bbox=ON_GRID)
        ax.set_xticks([0, 1, 2], ["CPU\n1", "Seq.\n1", "Seq.\n4096"])
        ax.set_xlim(-0.6, 2.6)
        ax.set_ylim(0, a * 1.07)
        ax.set_title(titles[task], linespacing=1.15)
    axs[0].set_ylabel("Encoding time\nfor each sample (µs)", linespacing=1.15)
    fig.supxlabel("Configuration signals from the CPU or the sequencer (Seq.)\nand number of samples in one DMA transfer", fontsize=8, y=0.01, linespacing=1.15)
    return fig


def draw_power():
    """Power of the whole board, read on a USB power meter at the 5 V input while each load was repeated on the board.
    power.csv holds the readings of that run, unchanged. Left: the learning of the three recognition tasks on the design with
    26-bit counters, with the configuration signals from the CPU and with the sequencer. Right: the learning and the inference
    of the three datasets on the designs with 16-bit counters for three vector lengths (sequencer, up to 4096 samples in one
    transfer). The dash-dot lines are the power of the same design while no program runs."""
    p = pd.read_csv(DATA / "power.csv").set_index(["bits", "counter_bits", "state"])["power_w"]
    fig, (a, b) = plt.subplots(1, 2, figsize=(3.5, 2.2), sharey=True,
                               gridspec_kw=dict(width_ratios=(1, 1.4), wspace=0.07, left=0.115, right=0.995, top=0.905, bottom=0.365))
    w = 0.36
    for ax in (a, b):
        bar_look(ax)
    tasks = ("image", "voice", "language")
    for i, task in enumerate(tasks):
        a.bar(i - w / 2, p[(1024, 26, f"{task} legacy")], w, color=C_CPU, edgecolor="none")
        a.bar(i + w / 2, p[(1024, 26, f"{task} seq")], w, color=C_HPU, edgecolor="none")
    a.plot([-0.55, 2.55], [p[(1024, 26, "idle")]] * 2, color=GREY, linewidth=0.9, linestyle=DASH)
    a.set_xticks(range(3), [s.capitalize() for s in tasks])
    a.set_xlim(-0.6, 2.6)
    a.set_title("Recognition tasks")
    a.set_ylabel("Power of the board (W)")
    wb = 0.27
    sets = ("cardio", "emg", "ucihar")
    for g, bits in enumerate((1024, 512, 256)):
        for k, ds in enumerate(sets):
            x = g + (k - 1) * wb
            b.bar(x, p[(bits, 16, f"hw {ds}")], wb, color=C_HPU, edgecolor="white", linewidth=0.4)
            b.text(x, 0.12, ds.upper(), rotation=90, ha="center", va="bottom", fontsize=7)
        b.plot([g - 1.6 * wb, g + 1.6 * wb], [p[(bits, 16, "idle")]] * 2, color=GREY, linewidth=0.9, linestyle=DASH)
    b.set_xticks(range(3), ["1024", "512", "256"])
    b.set_xlim(-0.55, 2.55)
    b.set_xlabel("Vector length (bits)")
    b.set_title("Classification datasets")
    a.set_ylim(0, 4.6)
    a.set_yticks(range(5))
    handles = [Patch(facecolor=C_CPU, label="Signals from the CPU"), Patch(facecolor=C_HPU, label="Sequencer"),
               Line2D([], [], color=GREY, linewidth=0.9, linestyle=DASH, label="No program running")]
    legend_below(fig, handles, ncol=2, columnspacing=1.2)
    return fig


FIGURES = {
    "fig_seq_time": draw_seq_time,
    "fig_encoding_ways": draw_encoding_ways,
    "fig_sample_time": draw_sample_time,
    "fig_resources": draw_resources,
    "fig_accuracy": draw_accuracy,
    "fig_power": draw_power,
}


def main():
    matplotlib.rcParams.update(STYLE)
    for name, draw in FIGURES.items():
        fig = draw()
        fig.savefig(OUT / f"{name}.pdf")
        plt.close(fig)
        print("wrote", OUT / f"{name}.pdf")


if __name__ == "__main__":
    main()
