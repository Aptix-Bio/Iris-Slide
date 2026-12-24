# Copyright (c) 2026 Aptix Bio
#
# The slide model's figure in docs/slide_model.md: quality against the stored slide's size, drawn from
# quality_against_size.json (the measured numbers) into quality_against_size.svg. Quality is the PSNR of
# the tiles' pixels before a viewer's GPU block encode, the output Iris Slide hands a caller. Run by hand
# when the numbers change, with matplotlib 3.x:
#   python3 docs/figures/quality_against_size.py
# The SVG keeps its text as text and carries no date, so the same numbers give the same file. Its colors
# are CSS variables with a light and a dark set, chosen by the reader's color scheme, so one file suits
# both themes. Its background is transparent, so the page shows through.
"""Draws quality_against_size.svg from quality_against_size.json."""

import json
import math
from pathlib import Path

import matplotlib

matplotlib.use("svg")
import matplotlib.pyplot as plt  # noqa: E402
from matplotlib.axes import Axes  # noqa: E402

HERE = Path(__file__).resolve().parent
DATA = HERE / "quality_against_size.json"
FIGURE = HERE / "quality_against_size.svg"

# Each color the chart uses: (CSS variable, light, dark). Matplotlib draws with the light values; each is
# then replaced in the SVG by its variable. All text is ink: black on a light page, white on a dark one. The two series colors are validated together for
# color-vision deficiency and contrast on a light and a dark page (ΔE 24.7 protan light, 26.8 dark).
COLORS = {"ink": ("#000000", "#ffffff"), "muted": ("#52514e", "#9198a1"),
           "grid": ("#e4e3df", "#30363d"), "av1": ("#2a78d6", "#3987e5"), "jpeg": ("#eb6834", "#d95926")}
LIGHT = {name: light for name, (light, _) in COLORS.items()}
CODECS = {"av1": ("AV1", "o"), "jpeg": ("JPEG", "s")}
DRAWN = {"model": ("+ model", "-"), "decoded": ("decoded", ":")}
TICK_DB = 0.5   # the PSNR axis is marked every half a decibel, over the range the numbers span


def themed(svg: str) -> str:
    """The SVG with each light color replaced by its variable, and the variables' light and dark sets. Matplotlib
    leaves black fills unwritten (black text among them), so the root's fill is ink for them to inherit."""
    for name, light in LIGHT.items():
        svg = svg.replace(light, f"var(--{name})")
    light_set = "".join(f"--{name}:{light};" for name, (light, _) in COLORS.items())
    dark_set = "".join(f"--{name}:{dark};" for name, (_, dark) in COLORS.items())
    style = f"<style>svg{{{light_set}fill:var(--ink)}}@media (prefers-color-scheme: dark){{svg{{{dark_set}}}}}</style>"
    opening = svg.index(">", svg.index("<svg")) + 1
    return svg[:opening] + style + svg[opening:]


def name_rungs(axis: Axes, rungs: list[dict[str, float]], bar_psnr: float) -> None:
    """Each rung's quality and slide size, written beside its point."""
    for r in rungs:
        axis.annotate(f"q{r['quality']}, {r['slide_mb']:.1f} MB", (r["slide_mb"], r["psnr_db"] - bar_psnr),
                      textcoords="offset points", xytext=(9, 0), va="center", fontsize=9,
                      color=LIGHT["ink"])   # level with the point, to its right: clear of the rising line and of the bar


def main() -> None:
    data = json.loads(DATA.read_text(encoding="utf-8"))
    bar = data["bar"]
    reference = next(r["slide_mb"] for r in data["rungs"] if r["codec"] == "jpeg" and r["quality"] == 90 and r["drawn"] == "decoded")
    plt.rcParams.update({"svg.fonttype": "none", "svg.hashsalt": "slide-model", "font.size": 10,
                         "axes.edgecolor": LIGHT["muted"], "axes.labelcolor": LIGHT["ink"],
                         "xtick.color": LIGHT["muted"], "ytick.color": LIGHT["muted"],
                         "xtick.labelcolor": LIGHT["ink"], "ytick.labelcolor": LIGHT["ink"]})
    figure, axis = plt.subplots(figsize=(9, 5.4))
    axis.grid(True, axis="y", color=LIGHT["grid"], linewidth=0.8)
    axis.set_axisbelow(True)
    for spine in ("top", "right", "left"):
        axis.spines[spine].set_visible(False)
    axis.axhline(0.0, color=LIGHT["muted"], linestyle="--", linewidth=1.2, label=f"the bar: {bar['label']}")
    for codec, (name, marker) in CODECS.items():
        for drawn, (suffix, line) in DRAWN.items():
            rungs = sorted((r for r in data["rungs"] if r["codec"] == codec and r["drawn"] == drawn), key=lambda r: -r["slide_mb"])
            filled = LIGHT[codec] if drawn == "model" else "none"
            axis.plot([r["slide_mb"] for r in rungs], [r["psnr_db"] - bar["psnr_db"] for r in rungs], color=LIGHT[codec],
                      linestyle=line, linewidth=2, marker=marker, markersize=8, markerfacecolor=filled, markeredgewidth=1.8,
                      label=f"{name} {suffix}")
            if drawn == "model":   # each rung named once, beside its point with the model
                name_rungs(axis, rungs, bar["psnr_db"])
    axis.annotate(f"Original: JPEG q90, {reference:.1f} MB", (reference, 0.0), textcoords="offset points", xytext=(-8, 6),
                  ha="right", fontsize=9, fontweight="bold", color=LIGHT["ink"])   # the slide every rung is compared with
    axis.set_xlim(25, 185)   # size grows to the right, as an axis is read; room for the largest rung's label
    gains = [r["psnr_db"] - bar["psnr_db"] for r in data["rungs"]]
    lowest, highest = math.floor(min(gains) / TICK_DB), math.ceil(max(gains) / TICK_DB)
    ticks = [step * TICK_DB for step in range(lowest, highest + 1)]
    axis.set_yticks(ticks, ["0" if tick == 0 else f"{tick:+.1f}" for tick in ticks])
    axis.set_xticks([50, 75, 100, 125, 150, 175])
    axis.set_xlabel(f"stored slide size (MB); JPEG q90 is {reference:.1f} MB")
    axis.set_ylabel("PSNR against the bar (dB), before a viewer's block encode")
    handles, labels = axis.get_legend_handles_labels()   # the series in columns by codec, the bar last
    order = [1, 2, 3, 4, 0]
    axis.legend([handles[i] for i in order], [labels[i] for i in order], loc="lower center", bbox_to_anchor=(0.5, 1.0),
                ncol=3, frameon=False, labelcolor=LIGHT["ink"])
    figure.tight_layout()
    figure.savefig(FIGURE, transparent=True, metadata={"Date": None})
    FIGURE.write_text(themed(FIGURE.read_text(encoding="utf-8")), encoding="utf-8")


if __name__ == "__main__":
    main()
