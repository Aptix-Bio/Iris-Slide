# Iris Slide

Copyright &copy; 2025 Iris Developers, 2026 Aptix Bio; MIT Software License.

Iris Slide is the open-source decoder and encoder of Iris whole slide image files, maintained at [Aptix-Bio](https://github.com/Aptix-Bio/Iris-Slide). It provides:
- Reading and writing Iris whole slide image (WSI) files (*.iris*)
- Decoding tile image data, and JPEG or AVIF associated images
- [Enhancing the quality](#the-slides-model-and-codebook) of slide image tiles relative to lossless sources

This repository provides extremely fast slide access through a simple API. Available as:
- [Pre-compiled binaries](https://github.com/Aptix-Bio/Iris-Slide/releases)
- [CMake source builds](README.md#building-from-source)
- [Python packages](README.md#python)
- [JavaScript WASM module](https://www.jsdelivr.com/package/npm/iris-slide)

> [!TIP]
> **Iris files can directly replace deep zoom images (DZI)** in your OpenSeaDragon-based image stacks. Use our [Iris RESTful Server](https://github.com/IrisDigitalPathology/Iris-RESTful-Server) and [OpenSeaDragon IrisTileSource](https://github.com/openseadragon/openseadragon/blob/master/src/iristilesource.js) for seamless integration.

> [!NOTE]
> **For scanner manufacturers**: The [Iris File Extension (IFE) repository](https://github.com/Aptix-Bio/Iris-File-Extension) provides the specification for custom encoder/decoder development.

> [!WARNING]
> **This tool is in Beta**: There may be minor bugs present (some major) with edge conditions. If you notice them, please [open an issue](https://github.com/Aptix-Bio/Iris-Slide/issues) and we will address them as soon as we are able.

# Example Slides
The following slides are publicly available at [examples.iris.aptix.bio/test-slides](https://examples.iris.aptix.bio/test-slides/SHA256SUMS), each listed with its SHA-256 in [SHA256SUMS](https://examples.iris.aptix.bio/test-slides/SHA256SUMS) and hosted beside the log its encode wrote:
* [htj2k_rpcl.av1.iris](https://examples.iris.aptix.bio/test-slides/htj2k_rpcl.av1.iris) (55.8 MB, [log](https://examples.iris.aptix.bio/test-slides/htj2k_rpcl.av1.log)): AV1 tiles at quality 80 with the slide's cipher, its model and a 16-entry codebook
* [htj2k_rpcl_z5.av1.iris](https://examples.iris.aptix.bio/test-slides/htj2k_rpcl_z5.av1.iris) (70.1 MB, [log](https://examples.iris.aptix.bio/test-slides/htj2k_rpcl_z5.av1.log)): AV1 tiles at quality 80 in a five-plane Z-stack, emulated from the same slide by blurring each plane by its distance from focus, with the slide's model
* [htj2k_rpcl.jpeg.iris](https://examples.iris.aptix.bio/test-slides/htj2k_rpcl.jpeg.iris) (94.4 MB, [log](https://examples.iris.aptix.bio/test-slides/htj2k_rpcl.jpeg.log)): JPEG tiles at quality 80 with the slide's cipher
* [htj2k_rpcl.jpeg90.dicom.zip](https://examples.iris.aptix.bio/test-slides/htj2k_rpcl.jpeg90.dicom.zip) (161.0 MB, [log](https://examples.iris.aptix.bio/test-slides/htj2k_rpcl.jpeg90.dicom.log)): the same slide as a DICOM whole-slide image of JPEG quality 90 tiles (4:2:2), the reference the Iris slides are compared with. It holds all eight levels of its pyramid, one instance a level, as each Iris slide holds eight layers; each level below the finest is reduced from the lossless source as the encoder reduces its layers

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/figures/example_slides.dark.svg">
  <img alt="Each example slide's stored size and its quality relative to the lossless source, a pair of bars each: Iris AV1, the Iris Z-stack of 5 planes in AV1, Iris JPEG and the DICOM JPEG reference" src="docs/figures/example_slides.light.svg">
</picture>

Each example's stored size (top axis) and its quality relative to the lossless source (bottom axis): the PSNR of the finest layer's tiles as a viewer decodes them, the Z-stack's in-focus plane, before a viewer's GPU block encode, against the source's lossless HTJ2K tiles. Every size counts the whole pyramid: the Iris slides' eight layers and the DICOM reference's eight levels. The AV1 slide with its cipher is about 65 % smaller than the DICOM JPEG reference at 0.26 dB higher PSNR. [docs/figures/example_slides.py](docs/figures/example_slides.py) draws it from the hosted logs.

All four are made from one H&E whole-slide image of rhabdomyosarcoma, *DICOM converted whole slide hematoxylin and eosin images of rhabdomyosarcoma from Children's Oncology Group trials* (Clunie et al., NCI Imaging Data Commons collection RMS-Mutation-Prediction, [doi:10.5281/zenodo.8225131](https://doi.org/10.5281/zenodo.8225131)), licensed under [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). Changes: re-encoded from the DICOM source's lossless HTJ2K tiles into Iris files and a JPEG DICOM pyramid, the Z-stack's planes emulated due to lack of available Z-stack lossless sources, and the source's patient and specimen identifiers replaced by a synthetic test patient's, which each Iris slide carries as its clinical stream.

# Reading Slides

> [!NOTE]
> **Full guide: [docs/reading.md](docs/reading.md)** — opening slides from C++, Python and JavaScript, local or remote, and reading their tiles, metadata, associated images and clinical record, with complete examples.

Install the Python package, then open one of the [hosted RMS slides](#slides-to-test-with) straight from the bucket and look at it. Nothing is downloaded up front: the slide's structure arrives in two range requests, and each tile the first time it is read.

```shell
pip install iris-slide pillow            # or: conda install -c conda-forge iris-slide pillow
```

```python
from Iris import Slide
from PIL import Image

slide = Slide.open_remote_slide('https://examples.iris.aptix.bio/rms-dataset/2485.iris')
result, info = slide.get_info()
print(f'{info.extent.width} x {info.extent.height} pixels')

# Layer 0, the lowest resolution, is the whole slide in one tile.
thumbnail, read = slide.read_tile(0, 0)
Image.fromarray(thumbnail).show()

# A full-resolution tile on tissue: the last layer, 63 tiles across and 37 down.
layer = len(info.extent.layers) - 1
grid = info.extent.layers[layer]
pixels, read = slide.read_tile(layer, 37 * grid.x_tiles + 63)
Image.fromarray(pixels).show()
```

A file on disk opens the same way, with `Slide.open_slide('slide.iris')`. The guide draws a whole slide from its tiles and covers C++ and JavaScript.

# Encoding Slide Files

> [!NOTE]
> **Full guide: [docs/encoding.md](docs/encoding.md)** — every option, what an encode does, the builds it runs on, what a slide carries from its source, and its clinical record and attributes.

The Iris Slide encoder reads a DICOM whole-slide image's highest-resolution instance (JPEG, JPEG 2000 or HTJ2K frames) and writes an Iris slide: 256-pixel AV1 or JPEG tiles, every lower layer reduced from the source, and by default the slide's own model and codebook, which bring smaller tiles back close to the source ([The Slide's Model and Codebook](#the-slides-model-and-codebook)).

## Encoding Speed

![Seconds per GB of HTJ2K source on each build, over 15 slides](docs/figures/encode_speed.svg)

Each bar is a build's total time over 15 H&E slides (32.1 GB of lossless HTJ2K source) with the encoder's defaults, every build at one commit; its error bar runs from the fastest slide to the slowest. Measured 2026-12-18 on Windows 11 with an AMD Ryzen 7 5800X and an NVIDIA GeForce RTX 5070. What each build runs where: [docs/encoding.md](docs/encoding.md#builds-and-their-speed).

## Options

The options most encodes set; [every option](docs/encoding.md#options) is in the full guide.

| Python | Command line | Default | What it sets |
|---|---|---|---|
| `source` | `-s, --source` | — | the DICOM whole-slide instance (JPEG, JPEG 2000 or HTJ2K frames) |
| `outdir` | `-o, --outdir` | the source's folder | where `<source stem>.<encoding>.iris` is written |
| `encoding` | `-e, --encoding` | `av1` | the tile encoding, `av1` or `jpeg` |
| `quality` | `-q, --quality` | 80 | base quality before enhancement, 1 to 100 |
| `tier` | `--tier` | `first` | where one-plane AV1 tiles are made: `first` (the fastest the build carries that starts), `parent`, `vulkan` or `cpu` ([Encoding Speed](#encoding-speed)) |
| `concurrency` | `-c, --concurrency` | every core | worker threads |
| `model` | `--model` | `reference` | the slide's enhancements model, `reference` or `none` |

**Python:**
```python
from pathlib import Path
from Iris import Encoder

# One slide with the encoder's defaults: AV1 tiles at quality 80 with the slide's model and codebook.
# Returns the file written, ./output/slide.av1.iris; any failure raises RuntimeError naming it.
written = Encoder.encode_slide_file('slide.dcm', './output/')

# A folder of scans, each with its own options (docs/encoding.md lists every option).
for source in sorted(Path('scans').glob('*.dcm')):
    try:
        written = Encoder.encode_slide_file(
            str(source), './output/',
            quality=70,          # smaller tiles; the slide's model brings them back toward the source
            layer_step=4,        # a written layer every 4x
            concurrency=8,       # worker threads (default: every core)
            show_progress=False,
        )
        print(f'{source.name} -> {written}')
    except RuntimeError as error:
        print(f'{source.name} failed: {error}')

# Or drive one encode yourself: start it, watch its progress, interrupt it if you need to.
import time
encoder = Encoder.create_encoder('slide.dcm', './output/', encoding='jpeg', quality=90)
Encoder.dispatch_encoder(encoder)
progress = Encoder.encoder_progress(encoder)
while progress.state == Encoder.EncoderState.ACTIVE:
    print(f'{progress.fraction:.0%}, {progress.resident_bytes / 2**30:.1f} GiB held', end='\r')
    time.sleep(0.5)
    progress = Encoder.encoder_progress(encoder)
if progress.state != Encoder.EncoderState.DONE:
    raise RuntimeError(progress.error)
print(f'wrote {progress.file}')
```

**Command line:**
```shell
./IrisSlideEncoder -s slide.dcm -o ./output/                    # AV1 at quality 80, with the slide's model and codebook
./IrisSlideEncoder -s slide.dcm -o ./output/ -e jpeg -q 95       # JPEG tiles at quality 95
```

Each encode writes `<name>.<encoding>.log` beside the slide: its settings, its time and its quality, as `key = value` lines.

# The Slide's Model and Codebook

> [!NOTE]
> **Full reference: [docs/slide_model.md](docs/slide_model.md)** — what a slide carries, how an encode builds it, the model contract, the reference model, the codebook, bringing your own model, validation in ONNX Runtime, and every option.

An Iris slide can carry, beside its tiles, a small model and a codebook of corrections that a viewer adds to each decoded tile, so a slide stored at a lower quality draws close to its source again. Both live in the slide's **CIPHER** block ([Iris File Extension 1.1](https://github.com/Aptix-Bio/Iris-File-Extension)), and both are optional: any reader draws the tiles as decoded without them.

**Smaller slides.** The cipher lets a slide be stored at a lower quality and still come back to the quality of JPEG quality 90. On a slide from NCI's Imaging Data Commons, measured before a viewer's block encode, AV1 at quality 80 with its model is about 70 % smaller than JPEG quality 90 (49.3 MB against 157.9 MB) and 1.2 dB closer to the lossless source, and AV1 at quality 70 with its model still reaches JPEG quality 90's quality at about 78 % smaller (34.4 MB). Across 16 test slides, measured as a GPU viewer draws them after its block encode, with PSNR, SSIM and LPIPS each held to JPEG quality 90's, AV1 with its cipher is 55 % smaller summed over the slides.

![PSNR against JPEG q90 as decoded, before a viewer's block encode, by stored size of the test slide, JPEG and AV1, decoded and with the model](docs/figures/quality_against_size.svg)

Each stored quality of the test slide by its size in MB (smaller to the left) and its PSNR against JPEG quality 90 as decoded, the dashed line at 0. Open marks are the tiles as decoded, filled marks the tiles with the slide's model: decoded, nothing smaller than JPEG quality 90 reaches it, and with the model every quality shown clears it ([how it is measured](docs/slide_model.md#the-reference-model)).

**One encode writes all of it, by default.** The encoder chooses tissue tiles, trains the model on them, fits the codebook to what the model leaves, picks and codes each finest-layer tile's corrections as it compresses the tile, and lays the cipher down before the tile table that points at it, so the slide is sealed once. On the test slide at AV1 quality 80 this adds about 1 MB to a 49 MB slide and raises two held-out windows from 35.16 and 35.03 dB to 35.76 and 35.57 dB after the GPU's ASTC 4 × 4 encode.

**Reading applies it.** `read_tile` returns each tile corrected by the slide's model and codebook wherever the slide carries them, through ONNX Runtime, which picks the device it runs on; `TileReadInfo::correction` says which form a read returned, and `TileCorrection::DECODED` asks for the tile as decoded ([reading a slide's cipher](docs/slide_model.md#reading-a-slides-cipher)).

**The reference model** is Iris Slide's default: a small model trained by Iris Slide's own C++, which gives the same model on every CPU platform ([details](docs/slide_model.md#the-reference-model)).

![The reference model](docs/reference_model.svg)

**Bring your own model.** The format carries any ONNX model that meets its contract, so any architecture, trained with any library, can replace the reference model. Give the encoder a trainer: it is handed the samples and a completion, which it calls once, `Result` first, from any thread, as an Asio asynchronous operation calls its completion handler ([the API and its rules](docs/slide_model.md#bring-your-own-model)). With `--validate on` the encoder runs the model through ONNX Runtime before embedding it ([validation](docs/slide_model.md#validation-in-onnx-runtime)). A model trained elsewhere joins a slide already written through `append_cipher` ([adding a cipher](docs/slide_model.md#adding-a-cipher-to-a-slide-already-written)).

```shell
./IrisSlideEncoder -s slide.dcm -o ./output/                              # AV1 at quality 80, the reference model and codebook
./IrisSlideEncoder -s slide.dcm -o ./output/ --model none                  # no cipher
```

# Remote Slides

> [!NOTE]
> **Full reference: [docs/remote_slides.md](docs/remote_slides.md)** — using remote slides (pseudo code, then the C++, Python and JavaScript APIs), how a remote read works, and the details: opening, planning and sizing requests, failures and retries, the cache and what is refused.

A slide in an object store (Cloudflare R2, Amazon S3, Google Cloud Storage) or on a network share is read without downloading the whole file: Iris Slide asks for the byte ranges reads need and keeps them in a local cache of the file. In Python a remote slide opens as a local one does, and its reads wait for their tiles:

```python
from Iris import Slide

slide = Slide.open_remote_slide("https://examples.iris.aptix.bio/rms-dataset/2485.iris")   # Slides to test with, below
pixels, info = slide.read_tile(3, 0)                                    # waits for the tile
slide.async_read_tile(3, 1, lambda future: print(future.result()[1]))   # returns at once
```

A remote read works in five steps:

1. A read of a tile not held yet queues the tile.
2. The queue is drained using the file's structure, read when the slide opened and cached locally.
3. A scheduler builds a request, one byte range over a run of wanted tiles, sized from the link's measured bandwidth and round trip.
4. The reply is written straight into the local cache, and each tile becomes readable as soon as its bytes arrive.
5. The caller is told which tiles arrived, on its own thread.

The C++ library holds no network library: the caller brings a network function that reads a byte range into the memory the library names (`include/IrisSlideRemote.hpp`). `open_remote_slide` opens the slide through it, as `open_slide` opens a local file, and returns once the structure has arrived. The `Slide` keeps no network function, and its reads never wait: a tile not yet arrived reads as not resident and is queued. The caller then calls `fetch_tiles` with its network function until it hands out nothing, which puts a request for every run of wanted tiles in flight at once, and `drain_on_received_callbacks` on its own thread to learn which tiles arrived. After a pan, `want_tiles` names the tiles still in view, so the queued tiles that left it are let go before they are fetched and handed back to the caller. Python offers the same calls for a network function of the caller's own (`Slide.open_remote_slide(source, network_fn=...)`, `Slide.fetch_tiles`, `Slide.drain_on_received_callbacks`, `Slide.want_tiles`).

## Slides to test with

Fifteen H&E whole-slide images of rhabdomyosarcoma are hosted at [examples.iris.aptix.bio/rms-dataset](https://examples.iris.aptix.bio/rms-dataset/SHA256SUMS) for remote reads: the host serves byte ranges to any origin, so a browser can read them too. Each is `<number>.iris`, beside the log its encode wrote, with its SHA-256 in [SHA256SUMS](https://examples.iris.aptix.bio/rms-dataset/SHA256SUMS). They were encoded by Iris Slide's encoder built by Iris-Core, Aptix's private rendering engine, with the encoder's defaults (AV1 tiles at quality 80 with the slide's model and codebook), and each carries a stand-in clinical record, marked as test data, as its clinical stream.

| Slide | Stored size | Encode log |
|---|---|---|
| [RMS2176](https://examples.iris.aptix.bio/rms-dataset/2176.iris) | 208.8 MB | [log](https://examples.iris.aptix.bio/rms-dataset/2176.log) |
| [RMS2191](https://examples.iris.aptix.bio/rms-dataset/2191.iris) | 349.6 MB | [log](https://examples.iris.aptix.bio/rms-dataset/2191.log) |
| [RMS2252](https://examples.iris.aptix.bio/rms-dataset/2252.iris) | 248.2 MB | [log](https://examples.iris.aptix.bio/rms-dataset/2252.log) |
| [RMS2272](https://examples.iris.aptix.bio/rms-dataset/2272.iris) | 200.0 MB | [log](https://examples.iris.aptix.bio/rms-dataset/2272.log) |
| [RMS2279](https://examples.iris.aptix.bio/rms-dataset/2279.iris) | 150.3 MB | [log](https://examples.iris.aptix.bio/rms-dataset/2279.log) |
| [RMS2283](https://examples.iris.aptix.bio/rms-dataset/2283.iris) | 280.7 MB | [log](https://examples.iris.aptix.bio/rms-dataset/2283.log) |
| [RMS2293](https://examples.iris.aptix.bio/rms-dataset/2293.iris) | 255.0 MB | [log](https://examples.iris.aptix.bio/rms-dataset/2293.log) |
| [RMS2366](https://examples.iris.aptix.bio/rms-dataset/2366.iris) | 436.5 MB | [log](https://examples.iris.aptix.bio/rms-dataset/2366.log) |
| [RMS2402](https://examples.iris.aptix.bio/rms-dataset/2402.iris) | 57.5 MB | [log](https://examples.iris.aptix.bio/rms-dataset/2402.log) |
| [RMS2408](https://examples.iris.aptix.bio/rms-dataset/2408.iris) | 75.2 MB | [log](https://examples.iris.aptix.bio/rms-dataset/2408.log) |
| [RMS2417](https://examples.iris.aptix.bio/rms-dataset/2417.iris) | 140.8 MB | [log](https://examples.iris.aptix.bio/rms-dataset/2417.log) |
| [RMS2449](https://examples.iris.aptix.bio/rms-dataset/2449.iris) | 355.5 MB | [log](https://examples.iris.aptix.bio/rms-dataset/2449.log) |
| [RMS2485](https://examples.iris.aptix.bio/rms-dataset/2485.iris) | 54.2 MB | [log](https://examples.iris.aptix.bio/rms-dataset/2485.log) |
| [RMS2494](https://examples.iris.aptix.bio/rms-dataset/2494.iris) | 188.0 MB | [log](https://examples.iris.aptix.bio/rms-dataset/2494.log) |
| [RMS2508](https://examples.iris.aptix.bio/rms-dataset/2508.iris) | 191.5 MB | [log](https://examples.iris.aptix.bio/rms-dataset/2508.log) |

The slides are from *DICOM converted whole slide hematoxylin and eosin images of rhabdomyosarcoma from Children's Oncology Group trials* (Clunie et al., NCI Imaging Data Commons collection RMS-Mutation-Prediction, [doi:10.5281/zenodo.8225131](https://doi.org/10.5281/zenodo.8225131)), licensed under [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/), the images of Milewski et al., *Predicting molecular subtype and survival of rhabdomyosarcoma patients using deep learning of H&E images: a report from the Children's Oncology Group*, Clinical Cancer Research 29(2):364–378, 2023 ([doi:10.1158/1078-0432.CCR-22-1663](https://doi.org/10.1158/1078-0432.CCR-22-1663)). Changes: each source's lossless JPEG 2000 frames converted to lossless HTJ2K and re-encoded into an Iris file, and the source's patient and specimen identifiers replaced by the stand-in record.

# Installation

**Requirements:**
- C++ 20 Standard Library
- On Windows, Visual Studio 2022 with its C++ Clang tools for Windows: libaom is compiled by Visual Studio's clang-cl, whichever compiler builds Iris-Slide ([development/PIPELINE.md](development/PIPELINE.md) rule 5)
- [libjpeg-turbo](https://github.com/libjpeg-turbo/libjpeg-turbo), [dav1d](https://code.videolan.org/videolan/dav1d) for AV1 tiles, and [libavif](https://github.com/AOMediaCodec/libavif) for AVIF associated images
- [libdicom](https://github.com/ImagingDataCommons/libdicom), [OpenJPEG](https://github.com/uclouvain/openjpeg), [libaom](https://aomedia.googlesource.com/aom) and [libyuv](https://chromium.googlesource.com/libyuv/libyuv) (for the encoder only)

## Building From Source

[![MacOS CI](https://img.shields.io/github/actions/workflow/status/Aptix-Bio/Iris-Slide/ci.yml?style=for-the-badge&logo=github&label=MacOS)](https://github.com/Aptix-Bio/Iris-Slide/actions/workflows/ci.yml)
[![Ubuntu CI](https://img.shields.io/github/actions/workflow/status/Aptix-Bio/Iris-Slide/ci.yml?style=for-the-badge&logo=github&label=Ubuntu)](https://github.com/Aptix-Bio/Iris-Slide/actions/workflows/ci.yml)
[![Windows CI](https://img.shields.io/github/actions/workflow/status/Aptix-Bio/Iris-Slide/ci.yml?style=for-the-badge&logo=github&label=Windows)](https://github.com/Aptix-Bio/Iris-Slide/actions/workflows/ci.yml)

**Basic Build:** every dependency comes from `vcpkg.json`; the first configure
fetches the pinned vcpkg into `dependencies/` and builds the packages once
(`pkg-config` is needed on macOS and Linux; on Windows, Visual Studio's C++ Clang tools). See
[development/PIPELINE.md](development/PIPELINE.md).
```shell
git clone --depth 1 https://github.com/Aptix-Bio/Iris-Slide.git
cd Iris-Slide
cmake --workflow --preset release
cmake --install build/release
```
A plain `cmake -B build` builds Release, fully optimized, when no `CMAKE_BUILD_TYPE` is given; pass
`-DCMAKE_BUILD_TYPE=Debug` (or the `debug` preset) for a debug build.

### Build Configuration Options

The build system provides several configurable options to customize your build:

| Option | Default | Description |
|--------|---------|-------------|
| `IRIS_BUILD_SHARED` | `ON` | Build shared library (.so/.dylib/.dll) |
| `IRIS_BUILD_STATIC` | `ON` | Build static library (.a/.lib) |
| `IRIS_BUILD_ENCODER` | `ON` | Build the encoder executable for converting WSI files |
| `IRIS_BUILD_PYTHON` | `OFF` | Build Python bindings |
| `IRIS_SYSTEM_DEPENDENCIES` | `OFF` | Find the dependencies installed on the system instead of through vcpkg |
| `IRIS_SLIDE_ONNX_RUNTIME` | `ON` where Iris Slide is the project built, except on Intel macOS, for which ONNX Runtime's package holds no library | Link ONNX Runtime, so `read_tile` returns each tile corrected by the slide's cipher ([reading a slide's cipher](docs/slide_model.md#reading-a-slides-cipher)) and the encoder can check a trained model before embedding it (`--validate on`; [validation](docs/slide_model.md#validation-in-onnx-runtime)). Off, tiles read as decoded |
| `IRIS_SLIDE_OPEN_GPU` | `ON` | With the encoder, build the open build's `vulkan` tier, AV1 tiles through Vulkan video (`src/video-ext/`, [ARCHITECTURE D49](development/ARCHITECTURE.md)); it needs vk-bootstrap and volk, and glslang at build time for its shader (vcpkg's `open-gpu` feature, or installed with `IRIS_SYSTEM_DEPENDENCIES`). Left out where `IRIS_SLIDE_DEVICE_CMAKE` names a parent build's device. Off, the encoder needs neither |

## Python
[![Conda Version](https://img.shields.io/conda/vn/conda-forge/iris-slide.svg?style=for-the-badge&logo=anaconda)](https://anaconda.org/conda-forge/iris-slide) 
[![PyPI Version](https://img.shields.io/pypi/v/Iris-Slide?color=blue&style=for-the-badge&logo=pypi)](https://pypi.org/project/Iris-Slide/)
[![Python CI](https://img.shields.io/github/actions/workflow/status/Aptix-Bio/Iris-Slide/distribute-pypi.yml?style=for-the-badge&logo=python&label=Python%20CI)](https://github.com/Aptix-Bio/Iris-Slide/actions/workflows/python-CI.yml)


```shell
# Conda (recommended)
conda install -c conda-forge iris-slide

# PyPI
pip install iris-slide
```

## JavaScript
[![NPM Version](https://img.shields.io/npm/v/iris-slide?style=for-the-badge&logo=npm)](https://www.npmjs.com/package/iris-slide)
[![jsDelivr](https://img.shields.io/jsdelivr/npm/hm/iris-slide?style=for-the-badge&color=orange&logo=jsdelivr)](https://www.jsdelivr.com/package/npm/iris-slide)
[![JavaScript CI](https://img.shields.io/github/actions/workflow/status/Aptix-Bio/Iris-Slide/ci.yml?style=for-the-badge&logo=javascript&label=JavaScript%20CI)](https://github.com/Aptix-Bio/Iris-Slide/actions/workflows/ci.yml)

**Option 1: Iris RESTful Server** (recommended for server deployments)
- Extremely high performance (multi-threaded with dual stack)
- Server-side serialization with virtual memory mapping
- Compatible with [OpenSeaDragon IrisTileSource](https://github.com/openseadragon/openseadragon/blob/master/src/iristilesource.js)

**Option 2: WebAssembly Module** (for client-side/bucket storage)
```html
<script type="module">
import createModule from 'https://cdn.jsdelivr.net/npm/iris-slide@latest/iris-slide.js';
const irisSlide = await createModule();
</script>
```

> [!IMPORTANT] 
> RESTful server has substantially better performance. WASM is useful for bucket storage (S3, GCS) where custom servers can't be deployed. **There is a substantial performance cost to client side deserialization relative to IrisRESTful.** This WASM API is a unique feature of Iris but is not our preferred method of HTTP streaming.



# Documentation

| Guide | What it covers |
|---|---|
| [docs/reading.md](docs/reading.md) | opening a slide and reading its tiles, metadata and associated images, with complete examples in C++, Python and JavaScript |
| [docs/encoding.md](docs/encoding.md) | what an encode does, the C++ API, the builds and what each runs where, what a slide carries from its source |
| [docs/slide_model.md](docs/slide_model.md) | the slide's model and codebook, bringing your own model, adding a cipher to a slide already written |
| [docs/remote_slides.md](docs/remote_slides.md) | reading a slide over a network by byte ranges, from C++, Python and JavaScript |
