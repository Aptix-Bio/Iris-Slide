# The README's Example Slides figure: each hosted example's stored size (MB, bottom axis) and its
# quality (PSNR in dB, top axis), a pair of adjacent bars per slide on one plot, drawn into
# example_slides.light.svg and example_slides.dark.svg (the README picks one with a <picture> element
# and prefers-color-scheme). Every number comes from the `key = value` log the encoder writes beside a
# slide (src/IrisSlideEncoder.cpp, Encoder_t::write_log); nothing is typed into this script.
#
# What the PSNR measures: `final_psnr_db` is taken over the finest layer's tiles, on the Z-stack's
# in-focus plane (the middle one, the plane a viewer shows), as RGB8. Each tile as a viewer decodes it,
# with the slide's network correction and codebook when the slide carries them, is compared with the
# same tile of the source as decoded (the DICOM source's HTJ2K tiles). This is the quality of the
# pixels before a viewer's GPU block encode. A DICOM reference log carries `container = dicom`, and its
# pair is drawn in the reference color.
#
# The logs are the `.log` files listed in a folder's SHA256SUMS (`<sha256>  <name>` lines), in that
# order, each checked against its SHA-256 there. They are read from the public fixture host by default.
# One argument names another base URL (a local staging server) or a folder holding the logs and their
# SHA256SUMS (before upload). Run by hand with matplotlib 3.x:
#   python3 docs/figures/example_slides.py [BASE_URL_OR_FOLDER]
# The SVGs keep their text as text and carry no date, so the same logs give the same files. The color
# set is quality_against_size.py's, imported so the two figures cannot drift.
"""Draws example_slides.light.svg and example_slides.dark.svg from the encode logs of the hosted example slides."""

import argparse
import hashlib
import re
import urllib.request
from pathlib import Path
from urllib.parse import quote, urlsplit

import matplotlib

matplotlib.use("svg")
import matplotlib.pyplot as plt  # noqa: E402
from matplotlib.colors import to_hex, to_rgb  # noqa: E402
from matplotlib.patches import Patch  # noqa: E402

from quality_against_size import COLOURS  # noqa: E402

HERE = Path(__file__).resolve().parent
DEFAULT_SOURCE = "https://examples.iris.aptix.bio/test-slides/"
SUMS = "SHA256SUMS"
# The fixture host refuses Python's default User-Agent.
USER_AGENT = "Iris-Slide-figures/1.0 (example_slides.py)"
TIMEOUT_SECONDS = 30
BYTES_PER_MB = 1_000_000
REQUIRED = ("slide", "encoding", "quality", "final_psnr_db", "slide_bytes")
DICOM = "dicom"
Z_STACK = re.compile(r"_z(\d+)\.")   # a Z-stack's file name carries its plane count   # the `container` value of the DICOM reference's log
THEMES = {"light": 0, "dark": 1}   # a file's name part, and the index of its color in COLOURS

# The series a pair can belong to: (legend text, color name in COLOURS). The DICOM reference wears the muted ink.
SERIES = {"av1": ("AV1", "av1"), "jpeg": ("JPEG", "jpeg"), DICOM: ("DICOM reference", "muted")}
BAR_HEIGHT = 0.8
PAIR_STEP = 3.0   # one pair to the next: two bars of BAR_HEIGHT side by side, then a gap larger than a bar
TINT = 0.55   # how far the PSNR bar's fill moves from its series color toward the surface
HEADROOM = 1.3   # room right of the longest bar for its printed value
LABEL_OFFSET_POINTS = 5
ROW_INCHES = 1.25


def fetch(url: str) -> bytes:
    """The bytes at an http(s) URL; a failure raises with the URL."""
    if urlsplit(url).scheme not in ("http", "https"):
        raise ValueError(f"{url}: only http and https addresses are read")
    request = urllib.request.Request(url, headers={"User-Agent": USER_AGENT})
    with urllib.request.urlopen(request, timeout=TIMEOUT_SECONDS) as response:
        return response.read()


def logs_from(source: str) -> dict[str, bytes]:
    """Each `.log` listed in the source's SHA256SUMS, in its order, checked against its hash. The source is a
    base URL or a folder."""
    remote = urlsplit(source).scheme in ("http", "https")
    base = source.rstrip("/") + "/"
    sums = (fetch(base + SUMS) if remote else (Path(source) / SUMS).read_bytes()).decode("utf-8")
    logs: dict[str, bytes] = {}
    for line in sums.splitlines():
        if not line.strip():
            continue
        digest, _, name = line.partition("  ")
        name = name.strip().removeprefix("*")
        if not name or not digest:
            raise ValueError(f"{source}: {SUMS} line {line!r} is not '<sha256>  <name>'")
        if not name.endswith(".log"):
            continue
        if "/" in name or name.startswith("."):   # a listed name stays inside the folder
            raise ValueError(f"{source}: {SUMS} name {name!r} leaves the folder")
        data = fetch(base + quote(name)) if remote else (Path(source) / name).read_bytes()
        found = hashlib.sha256(data).hexdigest()
        if found != digest.lower():
            raise ValueError(f"{source}: {name} has SHA-256 {found}, {SUMS} lists {digest}")
        logs[name] = data
    if not logs:
        raise ValueError(f"{source}: {SUMS} lists no .log files")
    return logs


def parse(name: str, data: bytes) -> dict[str, str]:
    """A log's `key = value` lines."""
    values: dict[str, str] = {}
    for number, line in enumerate(data.decode("utf-8").splitlines(), 1):
        if not line.strip():
            continue
        key, separator, value = line.partition("=")
        if not separator:
            raise ValueError(f"{name}: line {number} {line!r} is not 'key = value'")
        values[key.strip()] = value.strip()
    return values


def slide_of(name: str, data: bytes) -> dict:
    """One slide's drawn numbers; a log missing a key, or holding a value that is not a number, is refused."""
    values = parse(name, data)
    for key in REQUIRED:
        if not values.get(key):
            raise ValueError(f"{name}: the key {key} is missing (value {values.get(key)!r})")
    try:
        psnr, size = float(values["final_psnr_db"]), int(values["slide_bytes"])
        quality = int(values["quality"])
    except ValueError as error:
        raise ValueError(f"{name}: a number is malformed ({error})") from error
    series = DICOM if values.get("container") == DICOM else values["encoding"]
    if series not in SERIES:
        raise ValueError(f"{name}: the encoding {values['encoding']!r} has no series; known: {', '.join(SERIES)}")
    return {"series": series, "name": values["slide"], "title": title_of(values["slide"], series, values["encoding"], quality),
            "psnr_db": psnr, "size_mb": size / BYTES_PER_MB}


def title_of(slide: str, series: str, encoding: str, quality: int) -> str:
    """A pair's title: its container, then its encoding and quality; a Z-stack, named `<stem>_z<planes>.`, adds its
    plane count, as Iris (AV1q80), Iris Z-stack (AV1z5q80) and DICOM (JPEGq90)."""
    codec = f"{encoding.upper()}q{quality}"
    if series == DICOM:
        return f"DICOM ({codec})"
    stack = Z_STACK.search(slide)
    return f"Iris Z-stack ({encoding.upper()}z{stack.group(1)}q{quality})" if stack else f"Iris ({codec})"


def draw(slides: list[dict], theme: str) -> None:
    """One plot, a pair of bars a slide: size from the bottom axis, PSNR from the top, written to the theme's file."""
    color = {name: pair[THEMES[theme]] for name, pair in COLOURS.items()}
    tint = lambda name: to_hex([c + (s - c) * TINT for c, s in zip(to_rgb(color[name]), to_rgb(color["surface"]))])
    plt.rcParams.update({"svg.fonttype": "none", "svg.hashsalt": "example-slides", "font.size": 10,
                         "axes.edgecolor": color["muted"], "axes.labelcolor": color["ink"],
                         "xtick.color": color["muted"], "ytick.color": color["ink"]})
    figure, size_axis = plt.subplots(figsize=(10, ROW_INCHES * len(slides) + 1.6), facecolor=color["surface"])
    psnr_axis = size_axis.twiny()   # the same rows, a second x scale
    size_rows = [i * PAIR_STEP for i in range(len(slides))]
    psnr_rows = [row + BAR_HEIGHT for row in size_rows]
    names = [SERIES[s["series"]][1] for s in slides]
    size_values, psnr_values = [s["size_mb"] for s in slides], [s["psnr_db"] for s in slides]
    # Each pair's title and bars link to its slide on the public host, whichever source the logs came from.
    urls = [DEFAULT_SOURCE + quote(s["name"]) for s in slides]
    size_bars = size_axis.barh(size_rows, size_values, height=BAR_HEIGHT, color=[color[n] for n in names])
    psnr_bars = psnr_axis.barh(psnr_rows, psnr_values, height=BAR_HEIGHT, color=[tint(n) for n in names],
                               edgecolor=[color[n] for n in names], linewidth=1.2)
    for bars in (size_bars, psnr_bars):
        for bar, url in zip(bars, urls):
            bar.set_url(url)
    for axis, rows, values, text in ((size_axis, size_rows, size_values, "{:.1f} MB"), (psnr_axis, psnr_rows, psnr_values, "{:.2f} dB")):
        for row, value in zip(rows, values):
            axis.annotate(text.format(value), (value, row), textcoords="offset points", xytext=(LABEL_OFFSET_POINTS, 0),
                          va="center", fontsize=9, color=color["ink"])
        axis.set_xlim(0, max(values) * HEADROOM)
        axis.set_facecolor(color["surface"])
        axis.spines["left"].set_visible(False)
    size_axis.grid(True, axis="x", color=color["grid"], linewidth=0.8)
    size_axis.set_axisbelow(True)
    size_axis.set_xlabel("Stored size (MB)")
    psnr_axis.set_xlabel("Quality relative to lossless (PSNR; dB \u2014 higher better)")
    centers = [row + BAR_HEIGHT / 2 for row in size_rows]
    size_axis.set_yticks(centers, [s["title"] for s in slides])
    for label, url in zip(size_axis.get_yticklabels(), urls):
        label.set_url(url)
    size_axis.tick_params(axis="y", length=0)
    size_axis.set_ylim(size_rows[-1] + 2 * BAR_HEIGHT + 0.5, -BAR_HEIGHT / 2 - 0.4)   # the first slide at the top
    used = [series for series in SERIES if any(s["series"] == series for s in slides)]
    keys = [Patch(facecolor=color[SERIES[series][1]]) for series in used]
    keys += [Patch(facecolor=color["muted"]), Patch(facecolor=tint("muted"), edgecolor=color["muted"], linewidth=1.2)]
    figure.legend(keys, [SERIES[series][0] for series in used] + ["Stored size, bottom axis", "Quality, top axis (tinted)"],
                  loc="lower center", ncol=len(keys), frameon=False, labelcolor=color["ink"], fontsize=9)
    figure.tight_layout(rect=(0, 0.07, 1, 1))
    figure.savefig(HERE / f"example_slides.{theme}.svg", facecolor=color["surface"], metadata={"Date": None})


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", nargs="?", default=DEFAULT_SOURCE,
                        help="a base URL or a folder holding SHA256SUMS and the logs (default: the hosted examples)")
    slides = [slide_of(name, data) for name, data in logs_from(parser.parse_args().source).items()]   # SHA256SUMS order
    for theme in THEMES:
        draw(slides, theme)


if __name__ == "__main__":
    main()
