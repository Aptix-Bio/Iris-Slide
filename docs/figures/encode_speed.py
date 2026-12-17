# Copyright (c) 2026 Aptix Bio
#
# The encoding-speed figure, shown in the README and in docs/encoding.md: each build's encode time per GB of HTJ2K source, drawn from
# encode_speed.json (each slide's measured time and source size) into encode_speed.svg. A bar is a build's whole
# run over the 15-slide RMS set, its total time over its total source; its error bar runs from the fastest slide to the slowest. Run by
# hand when the numbers change, with matplotlib 3.x:
#   python3 docs/figures/encode_speed.py
# The SVG keeps its text as text and carries no date, so the same numbers give the same file; its colors are
# quality_against_size.py's, themed the same way, so one file suits a light and a dark reader.
"""Draws encode_speed.svg from encode_speed.json."""

import json
from pathlib import Path

import matplotlib

matplotlib.use("svg")
import matplotlib.pyplot as plt  # noqa: E402

from quality_against_size import LIGHT, themed  # noqa: E402

HERE = Path(__file__).resolve().parent
DATA = HERE / "encode_speed.json"
FIGURE = HERE / "encode_speed.svg"
BAR_HEIGHT = 0.6   # in rows
BYTES_PER_GB = 1_000_000_000   # decimal gigabytes, as the source's size is stated
CAP = 4   # the error bar's end marks, in points


def main() -> None:
    data = json.loads(DATA.read_text(encoding="utf-8"))
    builds, slides = data["builds"], data["slides"]
    rates = {b["key"]: [s["seconds"][b["key"]] / (s["source_bytes"] / BYTES_PER_GB) for s in slides] for b in builds}
    plt.rcParams.update({"svg.fonttype": "none", "svg.hashsalt": "encode-speed", "font.size": 10,
                         "axes.edgecolor": LIGHT["muted"], "axes.labelcolor": LIGHT["ink"],
                         "xtick.color": LIGHT["muted"], "ytick.color": LIGHT["ink"], "text.color": LIGHT["ink"]})
    figure, axis = plt.subplots(figsize=(8, 2.2))
    figure.patch.set_facecolor(LIGHT["surface"])
    axis.set_facecolor(LIGHT["surface"])
    rows = list(range(len(builds)))[::-1]   # the first build on top
    gigabytes = sum(s["source_bytes"] for s in slides) / BYTES_PER_GB
    means = [sum(s["seconds"][b["key"]] for s in slides) / gigabytes for b in builds]   # the set's seconds per GB
    spread = [[m - min(rates[b["key"]]) for m, b in zip(means, builds)], [max(rates[b["key"]]) - m for m, b in zip(means, builds)]]
    axis.barh(rows, means, height=BAR_HEIGHT, color=LIGHT["av1"])
    bars = axis.errorbar(means, rows, xerr=spread, fmt="none", ecolor=LIGHT["ink"], elinewidth=1.2, capsize=CAP)
    for collection in bars.lines[2]:   # the spread's lines, named for what they draw in place of matplotlib's numbered id
        collection.set_gid("spread")
    axis.set_yticks(rows, [b["name"] for b in builds], fontsize=10)   # each build's detail is docs/encoding.md's
    for row, build, m in zip(rows, builds, means):
        high = max(rates[build["key"]])
        axis.annotate(f"{m:.1f} s/GB", (high, row), textcoords="offset points", xytext=(8, 0),
                      va="center", fontsize=9, color=LIGHT["ink"])
    axis.set_xlim(0, max(max(r) for r in rates.values()) * 1.2)   # room for the longest bar's label
    axis.set_xlabel(f"seconds per GB of HTJ2K source ({len(slides)} slides, {gigabytes:.1f} GB)")
    axis.grid(axis="x", color=LIGHT["grid"], linewidth=0.8)
    axis.set_axisbelow(True)
    for side in ("top", "right", "left"):
        axis.spines[side].set_visible(False)
    axis.tick_params(axis="y", length=0)
    figure.tight_layout()
    figure.savefig(FIGURE, facecolor=LIGHT["surface"], metadata={"Date": None})
    FIGURE.write_text(themed(FIGURE.read_text(encoding="utf-8")), encoding="utf-8", newline="\n")


if __name__ == "__main__":
    main()
