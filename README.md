# Iris Slide

Copyright &copy; 2025 Iris Developers, 2026 Aptix Bio; MIT Software License.

Iris Slide is the open-source decoder and encoder of Iris whole slide image files, maintained at [Aptix-Bio](https://github.com/Aptix-Bio/Iris-Slide). It provides:
- Reading and writing Iris whole slide image (WSI) files (*.iris*)
- Decoding tile image data, and JPEG or AVIF associated images
- [Enhancing the quality](#the-slides-model-and-codebook) of slide image tiles relative to lossless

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
* [htj2k_rpcl.av1.iris](https://examples.iris.aptix.bio/test-slides/htj2k_rpcl.av1.iris) (50.3 MB, [log](https://examples.iris.aptix.bio/test-slides/htj2k_rpcl.av1.log)): AV1 tiles at quality 80 with the slide's cipher, its model and a 16-entry codebook
* [htj2k_rpcl_z5.av1.iris](https://examples.iris.aptix.bio/test-slides/htj2k_rpcl_z5.av1.iris) (70.1 MB, [log](https://examples.iris.aptix.bio/test-slides/htj2k_rpcl_z5.av1.log)): AV1 tiles at quality 80 in a five-plane Z-stack, emulated from the same slide by blurring each plane by its distance from focus, with the slide's model
* [htj2k_rpcl.jpeg.iris](https://examples.iris.aptix.bio/test-slides/htj2k_rpcl.jpeg.iris) (94.1 MB, [log](https://examples.iris.aptix.bio/test-slides/htj2k_rpcl.jpeg.log)): JPEG tiles at quality 80 with the slide's cipher
* [htj2k_rpcl.jpeg90.dicom.zip](https://examples.iris.aptix.bio/test-slides/htj2k_rpcl.jpeg90.dicom.zip) (161.0 MB, [log](https://examples.iris.aptix.bio/test-slides/htj2k_rpcl.jpeg90.dicom.log)): the same slide as a DICOM whole-slide image of JPEG quality 90 tiles (4:2:2), the reference the Iris slides are compared with. It holds all eight levels of its pyramid, one instance a level, as each Iris slide holds eight layers; each level below the finest is reduced from the lossless source as the encoder reduces its layers

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/figures/example_slides.dark.svg">
  <img alt="Each example slide's stored size and its quality relative to the lossless source, a pair of bars each: Iris AV1, the Iris Z-stack of 5 planes in AV1, Iris JPEG and the DICOM JPEG reference" src="docs/figures/example_slides.light.svg">
</picture>

Each example's stored size (top axis) and its quality relative to the lossless source (bottom axis): the PSNR of the finest layer's tiles as a viewer decodes them, the Z-stack's in-focus plane, before a viewer's GPU block encode, against the source's lossless HTJ2K tiles. Every size counts the whole pyramid: the Iris slides' eight layers and the DICOM reference's eight levels. The AV1 slide with its cipher is about 69 % smaller than the DICOM JPEG reference at 0.25 dB higher PSNR. [docs/figures/example_slides.py](docs/figures/example_slides.py) draws it from the hosted logs.

All four are made from one H&E whole-slide image of rhabdomyosarcoma, *DICOM converted whole slide hematoxylin and eosin images of rhabdomyosarcoma from Children's Oncology Group trials* (Clunie et al., NCI Imaging Data Commons collection RMS-Mutation-Prediction, [doi:10.5281/zenodo.8225131](https://doi.org/10.5281/zenodo.8225131)), licensed under [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). Changes: re-encoded from the DICOM source's lossless HTJ2K tiles into Iris files and a JPEG DICOM pyramid, the Z-stack's planes emulated due to lack of available Z-stack lossless sources, and the source's patient and specimen identifiers replaced by a synthetic test patient's, which each Iris slide carries as its clinical stream.

# Encoding Slide Files

The Iris Slide encoder reads a DICOM whole-slide image base layer (highest resolution) and writes it as an Iris slide with every layer derived from the original DICOM base layer.

**Key Features:**
- **Sources**: a DICOM whole-slide series' highest-resolution instance, typically HTJ2K (DICOM 1.2.840.10008.1.2.4.201) - read from a read-only memory map.
- **Tiles**: 256-pixel tiles re-cut from frames of any size, encoded as AV1 (libaom; BT.601 at full range, 8-bit 4:2:0, one bare stream per tile) or JPEG (quality and chroma subsampling set by the caller, 90 and 4:2:2 by default).
- **Layers**: each lower layer derived by a 2x Mitchell-Netravali reduction in fixed-point arithmetic down to the first that fits one tile; a layer step of any power of two from 2 between written layers (default 2)
- **Deterministic and bounded**: the same source and options give a byte-identical file; memory held at once stays within a budget (half of physical memory by default), and while the operating system reports memory pressure the encoder holds less, down to the least the slide needs
- **Identity**: from DICOM only the pixel spacing, magnification, ICC profile and, for a Z-stack, the focal-plane spacing (DistanceBetweenFocalPlanes, written as MICRONS_PLANE) are carried: the spacing, magnification and plane spacing into IFE's [METADATA](https://iris.aptix.bio/ife/#ife-metadata) block and the profile into its [ICC_PROFILE](https://iris.aptix.bio/ife/#ife-icc-profile) block; the caller's I2S attributes are the slide's only [ATTRIBUTES](https://iris.aptix.bio/ife/#ife-attributes)
- **[The Slide's Model and Codebook](#the-slides-model-and-codebook)**: the encoder trains a small cell-wise model on the slide's own tiles, a multilayer perceptron (MLP) taking each 4 x 4 cell's 8 x 8 patch through 32 hidden units to 48 corrections, fits a vector quantization (VQ) codebook of corrections to what the model leaves, and writes both into the slide's [CIPHER](https://iris.aptix.bio/ife/#ife-cipher) block, so a viewer brings smaller-on-disk tiles up to higher quality than traditional JPEG (relative to lossless). Stored as AV1 with its cipher, a slide is about 55 to 70 % smaller than the same slide as JPEG quality 90 and draws at that quality (the full reference is [docs/slide_model.md](docs/slide_model.md))

## How the codec sits on the Iris File Extension

The [Iris File Extension](https://github.com/Aptix-Bio/Iris-File-Extension) owns the file; Iris Slide owns the pixels. The encoder reads sources, compresses tiles on its own threads and hands each stream to an `Iris::File::Builder`, which claims space in a sparse, never-remapped arena and writes every block. A slide reads through an `Iris::File::Parser`, which maps the file and hands back bounds-checked streams for the codec to decode. The codec maps no file and computes no offset itself.

```mermaid
flowchart LR
    subgraph codec["Iris Slide"]
        src["source: DICOM (JPEG, JPEG 2000, HTJ2K)"] --> enc["Encoder: a task per tile, bicubic layers, JPEG or AV1 tiles, the slide's model and codebook"]
        slide["Slide: decode tiles and images"]
    end
    subgraph ife["Iris File Extension"]
        builder["Builder: claim + fill, frames, header"]
        parser["Parser: mapping, validation, spans"]
    end
    enc -- "append_tile / append_image / place the structure / append the cipher" --> builder
    builder --> file[(".iris file")]
    file --> parser -- "tile() / image()" --> slide
```

The Builder writes each block where the head is when it is asked, so the encoder chooses the layout: blocks that never change first, those an edit replaces last — tiles, tile table, metadata, ICC profile, associated images, attributes. A slide is written to a scratch file in the system temp directory and moved into place once it is complete, so a failed encode leaves nothing at the destination.

# The Slide's Model and Codebook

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

> **Full reference: [docs/remote_slides.md](docs/remote_slides.md)** — using remote slides (pseudo code, then the C++, Python and JavaScript APIs), how a remote read works, and the details: opening, planning and sizing requests, failures and retries, the cache and what is refused.

A slide in an object store (Cloudflare R2, Amazon S3, Google Cloud Storage) or on a network share is read without downloading the whole file: Iris Slide asks for the byte ranges reads need and keeps them in a local cache of the file. In Python a remote slide opens as a local one does, and its reads wait for their tiles:

```python
from Iris import Slide

slide = Slide.open_remote_slide("https://examples.iris.aptix.bio/decode-goldens/iris/grid_8x8.jpeg.iris")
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
A plain `cmake -B build` builds Release, fully optimised, when no `CMAKE_BUILD_TYPE` is given; pass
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



# API Examples

## Encoder Usage

**Command Line:**
```shell
# A DICOM slide's highest-resolution instance to ./output/<name>.av1.iris: AV1 tiles at quality 80, with the
# slide's cipher (the reference model and codebook)
./IrisSlideEncoder -s slide.dcm -o ./output/

# JPEG tiles at quality 95, full chroma, a layer every 4x, 8 threads, at most 4 GiB held
./IrisSlideEncoder -s slide.dcm -o ./output/ -e jpeg -q 95 --subsampling 444 --layer-step 4 -c 8 --memory-budget 4
```

**Available Arguments:**
- `-s, --source`: the slide, a DICOM whole-slide instance (JPEG, JPEG 2000 or HTJ2K frames)
- `-o, --outdir`: the folder `<source stem>.<encoding>.iris` is written to (default: the source's)
- `-e, --encoding`: the tile encoding, `jpeg` or `av1` (default `av1`)
- `--effort`: how hard the encoder works on each tile, `0` (fastest, the default) to `6` (the slowest, and usually the smallest at the same quality); `av1` only, through libaom's speed setting
- `-q, --quality`: tile quality, 1-100 (default 80)
- `--subsampling`: chroma subsampling, `444`, `422` or `420` (default `422` for `jpeg`; `av1` tiles are `420` alone, the default they take)
- `--layer-step`: the scale between written layers, a power of two from 2 (default 2)
- `--memory-budget`: GiB held at once at most (default: half of physical memory); under the system's memory pressure the encoder holds less
- `-c, --concurrency`: worker threads (default: every core)
- `--model`: the slide's model, trained on its own tiles and written in its CIPHER block: `reference` (the default) or `none`
- `--precision`: the reference model's arithmetic: `uint8` quantized, the same slide on every machine, or `fp16` (default `uint8` for one focal plane, `fp16` for a Z-stack); the encoder infers through ONNX Runtime, so the reference model needs a build with `IRIS_SLIDE_ONNX_RUNTIME=ON`
- `--codebook`: the codebook's entries, added after the model; `0` for the model alone (default 16)
- `--lambda`: the codebook's rate weight, a cell's entry costing its squared error plus λ times its bits (default 30)
- `--samples`: the tissue tiles the model trains on, a quarter held out (default 64)
- `--validate`: `on` to run the trained model through ONNX Runtime before it is embedded (default `off`; needs a build with `IRIS_SLIDE_ONNX_RUNTIME=ON`)
- `--ssim`: `on` to score the finest layer's SSIM through ONNX Runtime and write it in the encode's log beside the PSNR, which is always scored (default `off`; needs a build with `IRIS_SLIDE_ONNX_RUNTIME=ON`)

The cipher's options are described in full in [docs/slide_model.md](docs/slide_model.md#options).

**Python:**
```python
from Iris import Encoder
written = Encoder.encode_slide_file('slide.dcm', './output/')   # raises RuntimeError on failure
```

**C++:**
```cpp
#include "IrisSlideCore.hpp"
IrisSlide::Encoder encoder;
IrisSlide::Result result = IrisSlide::create_encoder({.source = "slide.dcm", .destination = "./output"}, encoder);
if (result.succeeded()) result = IrisSlide::dispatch_encoder(encoder);
IrisSlide::EncoderProgress progress;   // poll encoder_progress until progress.state leaves ACTIVE
```

A caller with I2S attributes passes their pairs and version in `EncoderDesc::attributes`; they become
the slide's `METADATA_I2S` attributes:

```cpp
IrisSlide::EncoderDesc desc {.source = "slide.dcm", .destination = "./output"};
desc.attributes.type    = IrisSlide::METADATA_I2S;
desc.attributes.version = i2s_version;   // the I2S version, major << 8 | minor: I2S 0.1 is 1
for (const auto& [key, value] : i2s_pairs)
    desc.attributes[key] = std::u8string(value.begin(), value.end());
```

## Reading Slides

**C++:**
```cpp
#include <Iris/IrisSlideCore.hpp>
#include <Iris/IrisSlideTiles.hpp>

auto slide = open_slide({.filePath = "slide.iris"});
SlideInfo info;
get_slide_info(slide, info);

// Read tiles
Iris::Buffer pixels;   // empty: the call makes the buffer
TileReadInfo read;     // what it wrote: tile length, focal plane, layer scale, ...
Iris::Result result = read_tile({.slide = slide, .layer = 0, .tile = 0}, pixels, read);

// Or get a tile as the file stores it, still encoded, with nothing copied: read_* decodes, get_* does not
TileGetInfo got;       // the stream, weak and read-only, valid while the slide is open; its bytes, encoding, ...
result = get_tile({.slide = slide, .layer = 0, .tile = 0}, got);
```

**Python:**
```python
from Iris import Slide

slide = Slide.open_slide('slide.iris')
result, info = slide.get_info()

# Read tiles
tile_data = slide.read_slide_tile(layer=0, tile=0)

# Or get a tile's stream as the file stores it, still encoded (bytes, a copy)
stream, got = slide.get_tile(layer=0, tile=0)
```

**JavaScript:**
```javascript
import createModule from 'https://cdn.jsdelivr.net/npm/iris-slide@latest/iris-slide.js';

// A hosted example slide (Example Slides, above); its bucket allows cross-origin range reads.
const url = 'https://examples.iris.aptix.bio/test-slides/htj2k_rpcl.jpeg.iris';

(async () => {
  const irisSlide = await createModule();
  const validationResult = await irisSlide.validateFileStructure(url);
  if (validationResult.severity === irisSlide.Severity.FAILURE) {
    throw new Error(`Validation failed: ${validationResult.message}`);
  }

  const slide = await irisSlide.openIrisSlide(url);
  const info = slide.getSlideInfo();
})();
```
## Adding a Cipher to a Slide

`append_cipher` (`IrisSlideCipherAppend.hpp`) appends an ONNX model, and optionally a codebook and each tile's indices, to a slide already written, in place; copy the slide first to keep it unchanged ([details](docs/slide_model.md#adding-a-cipher-to-a-slide-already-written)).

**C++:**
```cpp
#include <Iris/IrisSlideCipherAppend.hpp>

IrisSlide::CipherAppendInfo appended;   // where the cipher went: its offset, its size, the tiles with streams
Iris::Result result = IrisSlide::append_cipher({.slide = "copy.iris", .layers = {.start = 3, .number = 1},
    .model = {.contract = Iris::File::constants::ModelContracts::MODEL_CONTRACT_RGB_CORRECTIONS,
              .serialized = Iris::Wrap_weak_buffer_fom_data(onnx.data(), onnx.size())}}, appended);
```

**Python:**
```python
from Iris import Slide
info = Slide.append_cipher('copy.iris', layer_start=3, layer_count=1, model=onnx_bytes,
                           model_contract=Slide.ModelContract.MODEL_CONTRACT_RGB_CORRECTIONS)
```

For complete examples and advanced usage, see the [full documentation](https://github.com/Aptix-Bio/Iris-Headers) and [API reference](https://github.com/Aptix-Bio/Iris-Headers/blob/main/include/IrisSlideCore.hpp).

# Detailed API Documentation

## C++ Detailed Examples

### Basic Setup and Validation
```cpp
// Import the Iris Slide header
// This import includes the types header automatically
#include <filesystem>
#include <Iris/IrisSlideCore.hpp>
```

You may choose to perform your own file system validations and recovery routines. Iris will, however catch all of these (and the main API methods are declared `noexcept`).

```cpp
if (!std::filesystem::exists(file_path)) {
    printf(file_path.string() + " file does not exist\n");
    return EXIT_FAILURE;
}
if (!is_iris_slide_file(file_path.string())) {
    printf(file_path.string() + " is not a valid Iris slide file\n");
    return EXIT_FAILURE;
}
IrisResult result = validate_slide(SlideOpenInfo{
    .filePath = file_path.string()
    // Default values for any undefined parameters
});

if (result.failed()) {
    printf(result.message);
    return EXIT_FAILURE;
}
```

Should a runtime error occur, it will be reported in the form of an `IrisResult` message, as seen in the `IrisResult validate_slide(const SlideOpenInfo&) noexcept;` call.

### Opening and Reading Slides
Successful loading of a slide file will return a valid `IrisSlide::Slide` object; failure will return a `nullptr`.

```cpp
auto slide = open_slide(SlideOpenInfo{
    .filePath = file_path.string(),
    .context = nullptr,
    .writeAccess = false
});
if (!slide) return EXIT_FAILURE;
```

Once opened, the slide `IrisSlide::SlideInfo` structure can be loaded using the `Result get_slide_info(const Slide&, SlideInfo&) noexcept` call and used as an initialized structure containing all the information needed to navigate the slide file and read elements.

```cpp
SlideInfo info;
IrisResult result = get_slide_info(slide, info);
if (result.failed()) {
    printf(result.message);
    return EXIT_FAILURE;
}
```

### Reading Tile Data
The `SlideTileReadInfo` struct provides a simple mechanism for reading slide image data. The `info.extent` struct is extremely simple to navigate. Please refer to the `struct Extent` type in the [IrisTypes.hpp](https://github.com/Aptix-Bio/Iris-Headers/blob/main/include/IrisTypes.hpp) core header file for more information about slide extents.

```cpp
struct SlideTileReadInfo read_info{
    .slide = slide,
    .layer = 0,
    .optionalDestination = NULL, /*wrapper can go here*/
    .desiredFormat = Iris::FORMAT_R8G8B8A8,
};
for (auto& layer : info.extent.layers) {
    for (int y_index = 0; y_index < layer.yTiles; ++y_index) {
        for (int x_index = 0; x_index < layer.xTiles; ++x_index) {
            // Read the tile slide tile
            Iris::Buffer rgba = read_slide_tile(read_info);
            
            // Do something with the tile pixel values in rgba

            // Do not worry about clean up;
            // The Iris::Buffer will deallocate it.
        }
    }
    read_info.layer++;
}
```
> [!NOTE]
> Iris::Buffer is a reference counted buffer wrapper that can be safely copied will internally manage the memory lifetime. If externally managing memory you can wrap an existing buffer in a weak Iris::Buffer for API compatability but without lifetime management. 

### Advanced Memory Management
Decompressed slide data can be optionally read into preallocated memory. If the optional destination buffer is insufficiently sized, Iris will instead allocate a new buffer and return that new buffer with the pixel data.

> [!NOTE]
> If writing into externally managed memory, `Iris::Buffer` should weakly reference the underlying memory using `Wrap_weak_buffer_from_data()` as strongly referenced `Iris::Buffer` objects deallocate underlying memory when they pass out of scope.

```cpp
// In this example we have some preallocated buffer we want
// to write our slide pixel data into. A GPU buffer is a great
// example and the GPU API manages that memory:
char* GPU_DST;

// We will write in R8G8B8A8 format for simplicity
Iris::Format format = Iris::FORMAT_R8G8B8A8;
// get_tile_read_info says how many bytes the tile decodes to (here, 4 bytes a pixel)
TileReadInfo info;
Iris::Result result = get_tile_read_info({.slide = slide, .layer = 0, .tile = 0}, info);
if (result.failed()) return result;   // the message names the tile and why it cannot be read
size_t tile_bytes = info.bytes;
Iris::Buffer wrapper = Wrap_weak_buffer_from_data(GPU_DST, tile_bytes);

// Read the data
struct SlideTileReadInfo read_info{
    .slide = slide,
    .optionalDestination = wrapper,
    .desiredFormat = format,
};
Buffer result = read_slide_tile(read_info);

// If there was insufficient space in the provided
// destination buffer, a new buffer will be allocated.
if (wrapper != result) {
    printf("Insufficient sized buffer, new buffer was allocated");
}
```

### SIMD-Accelerated Format Conversion
Iris can decompress into different pixel byte orderings and exchange data ownership via the `Iris::Buffer` strength. The codec uses **Google Highway SIMD instructions** for high-performance format conversions, including:

- **Channel Reordering**: RGB ↔ BGR byte swapping using vectorized operations
- **Alpha Channel Operations**: Adding/removing alpha channels with SIMD acceleration
- **Format Conversion**: Converting between R8G8B8, B8G8R8, R8G8B8A8, and B8G8R8A8 formats
- **Tile Downsampling**: 2x and 4x averaging downsampling with vectorized arithmetic

The SIMD implementations automatically adapt to your CPU's capabilities (SSE2, AVX2, AVX-512, ARM NEON) for optimal performance. Format conversions are performed in-place when possible to minimize memory allocation.

For more information about the Iris Buffer, which was designed primarily as a networking buffer, please see [IrisBuffer.hpp](https://github.com/Aptix-Bio/Iris-Headers/blob/main/priv/IrisBuffer.hpp) and [IrisSIMD.hpp](https://github.com/Aptix-Bio/Iris-Headers/blob/main/priv/IrisSIMD.hpp)  in the core headers.

## Python Detailed Examples

### Setup and Validation
Import the Python API and Iris Slide Module.

```python
# Import the Iris Slide Module
from Iris import Slide
slide_path = 'path/to/slide_file.iris'
```

Perform a deep validation of the slide file structure. This will navigate the internal offset-chain and check for violations of the IFE standard.

```python
result = Slide.validate_slide_path(slide_path)
if result.failed():
    raise Exception(f'Invalid slide file path: {result.message}')
print(f"Slide file '{slide_path}' successfully passed validation")
```

### Opening and Reading Slide Information
Open a slide file. The following conditional will always return True if the slide has already passed validation but you may skip validation and it will return with a null slide object (but without providing the Result debug info).

```python
slide = Slide.open_slide(slide_path)
if (not slide): 
    raise Exception('Failed to open slide file')
```

Get the slide abstraction, read off the slide dimensions, and then print it to the console.

```python
# Get the slide abstraction
result, info = slide.get_info()
if result.failed():
    raise Exception(f'Failed to read slide information: {result.message}')

# Print the slide extent to the console
extent = info.extent
print(f"Slide file {extent.width} px by {extent.height}px at the highest-resolution layer, with an encoding of {info.encoding}. The layer extents are as follows:")
print(f'There are {len(extent.layers)} layers comprising the following dimensions:')
for i, layer in enumerate(extent.layers):
    print(f' Layer {i}: {layer.x_tiles} x-tiles, {layer.y_tiles} y-tiles, {layer.scale:0.0f}x scale')
```

### Creating Composite Images
Generate a quick low-power view of the slide using Pillow images.

```python
from PIL import Image
layer_index = 0  # Lowest power layer is layer zero (0)
layer_extent = extent.layers[layer_index]
# One canvas pixel per tile pixel: the layer's tile grid. extent.width and height are the slide's
# size at its highest-resolution layer, the last entry of extent.layers.
composite = Image.new('RGBA', (256 * layer_extent.x_tiles, 256 * layer_extent.y_tiles))
for y in range(layer_extent.y_tiles):
    for x in range(layer_extent.x_tiles):
        tile_index = y*layer_extent.x_tiles+x
        composite.paste(Image.fromarray(slide.read_slide_tile(layer_index, tile_index)), (256*x, 256*y))
composite.show()
```

> [!CAUTION]
> Despite Iris' native fast read speed, higher resolution layers may take substantial time and memory for Pillow to create a full image as it does not create tiled images. I do not recommend doing this above layer 0 or 1 as it may be onerous for PIL.Image

### Metadata and Associated Images
Investigate the metadata attribute array and view a thumbnail image:

```python
result, info = slide.get_info()
if result.failed():
    raise Exception(f'Failed to read slide information: {result.message}')

print("Slide metadata attributes")
for attribute in info.metadata.attributes:
    print(f"{attribute}: {info.metadata.attributes[attribute]}")

from PIL import Image
if ('thumbnail' in info.metadata.associated_images):
    image = Image.fromarray(slide.read_associated_image('thumbnail'))
    image.show()
```

### Python Encoder API
The Python module encodes a DICOM whole-slide image as an Iris slide; every failure raises `RuntimeError` naming what failed.

```python
from Iris import Encoder

written = Encoder.encode_slide_file(
    source='slide.dcm',     # a DICOM whole-slide instance: JPEG, JPEG 2000 or HTJ2K frames
    outdir='./output/',     # writes ./output/slide.av1.iris: AV1 tiles at quality 80, with the slide's cipher
    layer_step=2,           # a power of two from 2 between written layers
)                           # an option left out takes the encoder's default (every core for concurrency)
```

**Parameters:** `source`, `outdir` (default: the source's folder), `encoding` (`'av1'`, the default, or `'jpeg'`), `quality` (default 80), `subsampling` (left out, the encoding's default: `'422'` for JPEG, `'420'` for AV1, its only chroma), `effort` (AV1 only: `0`, the fastest and the default, to `6`, the slowest and usually the smallest), `layer_step`, `memory_budget` (bytes; 0 is half of physical memory, held lower while the system reports memory pressure), `concurrency` (at least 1; left out, every core), `i2s_attributes` (the slide's Iris Interoperability Specification attributes as key and value text, written as its `METADATA_I2S` attributes; a key that is not ASCII or a value that is not UTF-8 is refused naming it), `i2s_version` (the I2S version, `major << 8 | minor`, so I2S 0.1 is 1; required with `i2s_attributes`), `model` (`'reference'`, the default, or `'none'`), `codebook_entries` (16; 0 for the model alone), `codebook_lambda` (30), `samples` (64), `validate` (run the trained model through ONNX Runtime first; needs a build with `IRIS_SLIDE_ONNX_RUNTIME=ON`), `show_progress`. A trainer of the caller's own is C++'s for now ([why](docs/slide_model.md#options)). The lower-level calls are `create_encoder`, `dispatch_encoder`, `encoder_progress` and `interrupt_encoder`.

## JavaScript Detailed Examples

### Iris RESTful API
Iris RESTful has a simple API (and supports DICOMweb WADO-RS), outlined here, and explained in greater detail within the [Iris RESTful API Explained Section](https://github.com/IrisDigitalPathology/Iris-RESTful-Server/blob/main/README.md#api-explained). This will return the slide metadata in JSON format and slide tile image data.

```
Iris RESTful
GET <URL>/slides/<slide-name>/metadata
GET <URL>/slides/<slide-name>/layers/<layer>/tiles/<tile>

Supported WADO-RS
GET <URL>/studies/<study>/series/<UID>/metadata
GET <URL>/studies/<study>/series/<UID>/instances/<layer>/metadata
GET <URL>/studies/<study>/series/<UID>/instances/<layer>/frames/<tile>
```

### Iris JavaScript WASM API
Load the Iris-Slide NPM WebAssembly module via jsDelivr (or download the [latest javascript release](https://github.com/Aptix-Bio/Iris-Slide/releases/latest) and include your local copy):

```html
<!DOCTYPE html>
<script type="module">
    import createModule 
    from 'https://cdn.jsdelivr.net/npm/iris-slide@latest/iris-slide.js';
    
    // Compile the WASM module and stall execution until ready
    const irisSlide = await createModule();
    console.log("Iris-Slide has been loaded");
    
    // ...Your code goes here...
</script>
```

Once loaded, you can access image data in a manner similar to the C++ and Python Iris-Slide API. Importantly, the metadata will be returned in IrisSlide::Abstraction C++ types (file metadata abstractions) exposed using Emscripten bindings. Refer to the included TypeScript file for those definitions. Image tile data will be returned as an image (MIME) source and can be used directly as an image data source.



### Validation and File Opening
Perform a deep validation of the slide file structure. This will navigate the internal offset-chain and check for violations of the IFE standard. This can be omitted if you are confident of the source.

```js
(async () => {
  const irisSlide = await createModule();
  console.log("Iris-Slide has been loaded");
  const url = "https://irisdigitalpathology.s3.us-east-2.amazonaws.com/example-slides/cervix_2x_jpeg.iris";

  try {
      const validationResult = await irisSlide.validateFileStructure(url);
      if (validationResult.severity === irisSlide.Severity.FAILURE) {
          throw new Error(`Validation failed: ${validationResult.message}`);
      }
      console.log(`Slide file at ${url} successfully passed validation`);
  } catch (error) {
      console.log(`Slide file at ${url} failed validation: ${error.message}`);
  }
})();
```

Open a slide file. The following conditional will succeed without throwing an exception if the slide has already passed validation but you may skip validation to reduce server requests.

```js
(async () => {
  const irisSlide = await createModule();
  console.log("Iris-Slide has been loaded");
  const url = "https://irisdigitalpathology.s3.us-east-2.amazonaws.com/example-slides/cervix_2x_jpeg.iris";

  try {
      const validationResult = await irisSlide.validateFileStructure(url);
      if (validationResult.severity === irisSlide.Severity.FAILURE) {
          throw new Error(`Validation failed: ${validationResult.message}`);
      }
      
      const slide = await irisSlide.openIrisSlide(url);
      if (!slide) {
          throw new Error("Failed to open slide");
      }

      // ...Do something with slide

      slide.delete();
  } catch (error) {
      console.error(error);
  }
})();
```

### Reading Slide Information
Get the slide abstraction, read off the slide dimensions, and then print it to the console.

```js
(async () => {
  const irisSlide = await createModule();
  const url = "https://irisdigitalpathology.s3.us-east-2.amazonaws.com/example-slides/cervix_4x_jpeg.iris";

  try {
      const validationResult = await irisSlide.validateFileStructure(url);
      if (validationResult.severity === irisSlide.Severity.FAILURE) {
          throw new Error(`Validation failed: ${validationResult.message}`);
      }
      
      const slide = await irisSlide.openIrisSlide(url);
      if (!slide) {
          throw new Error("Failed to open slide");
      }

      // Let's get the slide dimensions and print them to the console.
      const info = slide.getSlideInfo();
      const extent = info.extent;
      console.log(`Slide file ${extent.width} px by ${extent.height}px at the highest-resolution layer. The layer extents are as follows:`);
      console.log(`There are ${extent.layers.size()} layers comprising the following dimensions:`)
      for (var i = 0; i < extent.layers.size(); i++) {
          const layer = extent.layers.get(i);
          console.log(`  Layer ${i}: ${layer.xTiles} x-tiles, ${layer.yTiles} y-tiles, ${layer.scale}x scale`);
      }
      slide.delete();
  } catch (error) {
      console.error(error);
  }
})();
```

### Single Tile Display
Generate a quick view of one of the images (`tileImage`) somewhere earlier in the HTML page.

```html
<img id="tileImage" width="128" height="128" alt="Loading..." style="border: 1px solid black;"/>
<!-- ... Somewhere Earlier -->
<script type="module">
    import createModule from 'https://cdn.jsdelivr.net/npm/iris-slide@latest/iris-slide.js';
    
    (async () => {
      try {
          const irisSlide = await createModule();
          const url = "https://example.com/slide.iris";
          
          const validationResult = await irisSlide.validateFileStructure(url);
          if (validationResult.severity === irisSlide.Severity.FAILURE) {
              throw new Error(`Validation failed: ${validationResult.message}`);
          }
          
          const slide = await irisSlide.openIrisSlide(url);
          if (!slide) {
              throw new Error("Failed to open slide");
          }
          
          const layer = 0;
          const tile = 0;
          const tileBlob = await slide.getSlideTile(layer, tile);

          // Now pass the image off to the 'tileImage' element.
          const objectUrl = URL.createObjectURL(tileBlob);
          const imgElement = document.getElementById("tileImage");
          imgElement.src = objectUrl;

          // Clean up after the image is loaded
          imgElement.onload = () => {
              URL.revokeObjectURL(objectUrl);
              slide.delete();
          };
      } catch (error) {
          console.error(error);
      }
    })();
</script>
```

### Complete Tile Grid Example
Bringing it all together, the following full HTML page source will show a low power view of the image using a tile grid view similar to the above view that Pillow.Images produces in the Python API example.

```html
<!DOCTYPE html>
<html lang="en">
<head>
  <meta charset="UTF-8">
  <title>Iris-Slide WASM: Tile Grid</title>

  <style>
    /* The grid container: auto-flows row by row */
    #tileGrid {
      display: grid;
      justify-content: start;      /* left-align if container is wide */
      align-content: start;        /* top-align if container is tall */
    }
    #tileGrid img {
      width: 128px;
      height: 128px;
      object-fit: cover;           /* crop or letterbox if needed */
      background: #f0f0f0;         /* placeholder color */
    }
  </style>
</head>

<body>
  <h1>Iris-Slide WASM: Tile Grid</h1>
  <div id="loadTimeText">Load time: —</div>
  <div id="tileGrid"></div>

  <script type="module">
  import createModule from 'https://cdn.jsdelivr.net/npm/iris-slide@latest/iris-slide.js';
  
  // ————— Main Entry Point —————
  (async () => {
    const irisSlide = await createModule();
    const url = "https://irisdigitalpathology.s3.us-east-2.amazonaws.com/example-slides/cervix_4x_jpeg.iris";
    try {
      // Validate file structure
      const validationResult = await irisSlide.validateFileStructure(url);
      if (validationResult.severity === irisSlide.Severity.FAILURE) {
        throw new Error(`Validation failed: ${validationResult.message}`);
      }
      
      const slide = await irisSlide.openIrisSlide(url);
      if (!slide) {
        throw new Error("Failed to open slide");
      }

      // 1) Read layer info
      const layer = 1;
      const info = slide.getSlideInfo();
      const extent = info.extent.layers.get(layer);
      const { xTiles, yTiles } = extent;
      const nTiles = xTiles * yTiles;

      // 2) Configure the grid container
      const gridEl = document.getElementById("tileGrid");
      gridEl.style.gridTemplateColumns = `repeat(${xTiles}, 128px)`;
      gridEl.style.gridTemplateRows = `repeat(${yTiles}, 128px)`;

      // 3) Fetch all tiles in parallel (or chunked if you prefer)
      const startAll = performance.now();
      const objectUrls = await Promise.all(
        Array.from({ length: nTiles }, async (_, idx) => {
          const blob = await slide.getSlideTile(layer, idx);
          return URL.createObjectURL(blob);
        })
      );
      const endAll = performance.now();
      document.getElementById("loadTimeText").textContent =
        `All tiles fetched in ${Math.round(endAll - startAll)} ms`;

      // 4) Insert <img> elements in tile order
      objectUrls.forEach(u => {
        const img = new Image(128, 128);
        img.src = u;
        gridEl.appendChild(img);
      });

      // 5) Cleanup on unload
      window.addEventListener("beforeunload", () => {
        // Revoke all blob URLs
        objectUrls.forEach(u => URL.revokeObjectURL(u));
        // Free the slide
        slide.delete();
      });

    } catch (err) {
      console.error(err);
      alert("Error: " + err.message);
    }
  })();
  </script>
</body>
</html>
```
