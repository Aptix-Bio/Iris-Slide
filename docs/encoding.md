# Encoding Slides

How Iris Slide's encoder turns a DICOM whole-slide image into an Iris slide: what an encode does, how to run it, every
option, the builds it runs on and how fast each is, and what it carries from the source. The slide's model and
codebook, which an encode writes by default, have their own reference, [slide_model.md](slide_model.md).

- [What an encode does](#what-an-encode-does)
- [Quick start](#quick-start)
- [Options](#options)
- [Builds and their speed](#builds-and-their-speed)
- [What a slide carries from its source](#what-a-slide-carries-from-its-source)
- [Clinical records and attributes](#clinical-records-and-attributes)
- [How the encoder sits on the Iris File Extension](#how-the-encoder-sits-on-the-iris-file-extension)

## What an encode does

The encoder reads a DICOM whole-slide image's highest-resolution instance and writes an Iris slide whose every layer
is derived from it.

```mermaid
flowchart LR
    src["DICOM instance<br/>JPEG, JPEG 2000 or HTJ2K frames"] --> tiles["256-pixel tiles<br/>re-cut from the frames"]
    tiles --> layers["lower layers<br/>2x reductions"]
    tiles --> fit["the slide's model<br/>and codebook"]
    layers --> enc["each tile encoded<br/>AV1 or JPEG"]
    fit --> enc
    enc --> slide[(".iris slide")]
```

- **Sources**: a DICOM whole-slide series' highest-resolution instance, typically HTJ2K (DICOM 1.2.840.10008.1.2.4.201),
  read from a read-only memory map.
- **Tiles**: 256-pixel tiles re-cut from frames of any size, encoded as AV1 (BT.601 at full range, 8-bit 4:2:0, one
  bare stream per tile) or JPEG (quality and chroma subsampling set by the caller).
- **Layers**: each lower layer derived by a 2x Mitchell-Netravali reduction in fixed-point arithmetic, down to the
  first that fits one tile; a layer step of any power of two from 2 between written layers (default 2).
- **The slide's model and codebook**: trained and fitted on the slide's own tiles and written into its CIPHER block,
  so a viewer draws smaller-on-disk tiles close to the source again ([slide_model.md](slide_model.md)).
- **Bounded**: memory held at once stays within a budget (half of physical memory by default), and while the operating
  system reports memory pressure the encoder holds less, down to the least the slide needs.
- **Deterministic on the CPU**: the same source and options give a byte-identical file on the CPU path, at any thread
  count. A GPU's video encoder writes AV1 of its own, so a slide encoded on a GPU is held to the CPU's quality, its
  bytes the GPU's.

## Quick start

```shell
# A DICOM slide's highest-resolution instance to ./output/<name>.av1.iris: AV1 tiles at quality 80, with the
# slide's model and codebook
./IrisSlideEncoder -s slide.dcm -o ./output/

# JPEG tiles at quality 95, full chroma, a layer every 4x, 8 threads, at most 4 GiB held
./IrisSlideEncoder -s slide.dcm -o ./output/ -e jpeg -q 95 --subsampling 444 --layer-step 4 -c 8 --memory-budget 4
```

The encode writes `<name>.<encoding>.log` beside the slide: its settings, its time and its quality, as `key = value`
lines.

**Python:**
```python
from Iris import Encoder
written = Encoder.encode_slide_file('slide.dcm', './output/')   # raises RuntimeError on failure
```

**C++:**
```cpp
#include "IrisSlideEncode.hpp"
IrisSlide::Encoder encoder;
IrisSlide::Result result = IrisSlide::create_encoder({.source = "slide.dcm", .destination = "./output"}, encoder);
if (result.succeeded()) result = IrisSlide::dispatch_encoder(encoder);
IrisSlide::EncoderProgress progress;   // poll encoder_progress until progress.state leaves ACTIVE
```

## Options

- `-s, --source`: the slide, a DICOM whole-slide instance (JPEG, JPEG 2000 or HTJ2K frames)
- `-o, --outdir`: the folder `<source stem>.<encoding>.iris` is written to (default: the source's)
- `-e, --encoding`: the tile encoding, `jpeg` or `av1` (default `av1`)
- `--effort`: how hard the encoder works on each tile, `0` (fastest, the default) to `6` (the slowest, and usually the
  smallest at the same quality); `av1` on the CPU only, through libaom's speed setting
- `-q, --quality`: tile quality, 1-100 (default 80)
- `--subsampling`: chroma subsampling, `444`, `422` or `420` (default `422` for `jpeg`; `av1` tiles are `420` alone)
- `--layer-step`: the scale between written layers, a power of two from 2 (default 2)
- `--tier`: where one-plane AV1 tiles are made: `first`, the fastest the build carries that starts (the default), or
  `parent`, `vulkan` or `cpu` ([below](#builds-and-their-speed)); one the build does not carry, or one that does not
  apply to the encode (a device's tier for JPEG tiles, a Z-stack or a source not stored as frames), is refused by name.
  `EncoderDesc::tier` in C++, `tier=` in Python
- `--write-order`: the tiles' order in the file: `row` (the default), each layer's rows in order, so the same source and
  options give the same bytes every run and a row of tiles is one range of the file; or `completion`, each tile as it is
  made, for an encode the disk's writes limit, whose bytes then vary from run to run though its tiles are the same.
  `EncoderDesc::write_order` in C++, `write_order=` in Python
- `--memory-budget`: GiB held at once at most (default: half of physical memory); under the system's memory pressure
  the encoder holds less
- `-c, --concurrency`: worker threads (default: every core)
- `--model`, `--precision`, `--codebook`, `--lambda`, `--samples`, `--validate`, `--ssim`: the slide's model and
  codebook, and how their quality is scored ([slide_model.md, Options](slide_model.md#options))
- `--i2s KEY=VALUE` and `--i2s-version M.N`: the slide's I2S attributes
  ([below](#clinical-records-and-attributes))

## Builds and their speed

One encoder runs on three kinds of build. Each stage takes the fastest backend its build and machine offer, and every
stage has a CPU backend, so every build encodes every slide.

| Build | Where its stages run |
|---|---|
| **CPU only** (any build, any machine; `--tier cpu`) | AV1 through libaom, JPEG through libjpeg-turbo, decoding through dav1d, the model and the layers through Highway's SIMD kernels, and the HTJ2K frames through Iris-HTJ2K's (configured with `-DIRIS_SLIDE_USE_IRIS_HTJ2K=ON`) or OpenJPEG |
| **GPU accelerated Open Source Encoding** (the open build; `--tier vulkan`) | AV1 tiles and HTJ2K frames on the one Vulkan device the encoder opens, where the driver offers Vulkan video's AV1 encode (`VK_KHR_video_encode_av1`); the rest on the CPU. Configure with `-DIRIS_SLIDE_USE_IRIS_HTJ2K=ON` (`IRIS_SLIDE_VULKAN_VIDEO` is on by default) |
| **Iris-Core Engine Enhanced (proprietary)** (`--tier parent`) | Iris Slide's encoder built by Iris-Core, Aptix's private rendering engine |

By default an encode takes the fastest of these its build carries that starts on the machine (`--tier first`), and its
log names the one it took (`tier = parent`, `vulkan` or `cpu`); where a faster one was passed over, `tier_fallback`
says why. `--tier` asks for one.

![Seconds per GB of HTJ2K source on each build, over 15 slides](figures/encode_speed.svg)

¹ Every build: AV1 through libaom, decoding through dav1d, the model, the layers and the HTJ2K frames through Highway's
SIMD kernels.<br>
² Iris Slide's open build on its own Vulkan device: AV1 tiles through Vulkan video (`VK_KHR_video_encode_av1`) and the
HTJ2K frames on the GPU, the rest on the CPU.<br>
³ Iris Slide's encoder built by Iris-Core, Aptix's private rendering engine.

Each bar is a build's whole run over 15 H&E slides, its total time divided by their 32.1 GB of lossless HTJ2K source;
its error bar runs from the build's fastest slide to its slowest. Measured 2026-12-14 on one machine: Windows 11, an
AMD Ryzen 7 5800X (8 cores, 16 threads) and an NVIDIA GeForce RTX 5070, idle, the [example slides](../README.md#example-slides)'
sources each encoded once on each build, one encode at a time, with the encoder's defaults (AV1 at quality 80 with the
slide's model and codebook). [figures/encode_speed.py](figures/encode_speed.py) draws the figure from each slide's time
and size in [figures/encode_speed.json](figures/encode_speed.json).

| Build | Seconds per GB | Fastest to slowest slide | CPU-seconds per GB | The 15 slides |
|---|---|---|---|---|
| CPU only | 34.2 | 30.2 to 41.3 | 472 | 18.3 minutes |
| GPU accelerated Open Source Encoding | 24.1 | 20.9 to 30.8 | 290 | 12.9 minutes |
| Iris-Core Engine Enhanced (proprietary) | 5.4 | 4.3 to 7.9 | 14 | 2.9 minutes |

The GPU's AV1 slides are 2.5 to 8.4 % smaller than libaom's on these slides (5.3 % in all), and decode 0.16 to 0.33 dB lower before
the slide's model; the CPU path's tiles are byte for byte the same in every build. A Mac has no AV1 hardware encoder,
so it encodes on the CPU.

## What a slide carries from its source

From the DICOM source only the pixel spacing, the magnification, the ICC profile and, for a Z-stack, the spacing
between focal planes (DistanceBetweenFocalPlanes, written as MICRONS_PLANE) are carried: the spacing, magnification and
plane spacing into the Iris File Extension's [METADATA](https://iris.aptix.bio/ife/#ife-metadata) block and the profile
into its [ICC_PROFILE](https://iris.aptix.bio/ife/#ife-icc-profile) block. Nothing that identifies a patient is copied
from the source.

## Clinical records and attributes

**I2S attributes** describe the scan alone: a caller passes them with `--i2s KEY=VALUE` (repeated) and
`--i2s-version`, or in `EncoderDesc::attributes`, and they become the slide's only
[ATTRIBUTES](https://iris.aptix.bio/ife/#ife-attributes), as `METADATA_I2S`:

```cpp
IrisSlide::EncoderDesc desc {.source = "slide.dcm", .destination = "./output"};
desc.attributes.type    = IrisSlide::METADATA_I2S;
desc.attributes.version = i2s_version;   // the I2S version, major << 8 | minor: I2S 0.1 is 1
for (const auto& [key, value] : i2s_pairs)
    desc.attributes[key] = std::u8string(value.begin(), value.end());
```

**A patient's record** lives only in the slide's clinical stream, the one block that may identify a patient, so
removing it de-identifies the slide. `IrisSlideClinical` appends one to a slide already written, in place, byte for
byte, as HL7 v2, FHIR JSON or FastFHIR:

```shell
./IrisSlideClinical -s ./output/slide.av1.iris -c record.json -e fhir-json
```

The [example slides](../README.md#example-slides) each carry a FHIR R4 record this way.

## How the encoder sits on the Iris File Extension

The [Iris File Extension](https://github.com/Aptix-Bio/Iris-File-Extension) owns the file; Iris Slide owns the pixels.
The encoder reads sources, compresses tiles on its own threads and hands each stream to an `Iris::File::Builder`,
which claims space in a sparse, never-remapped arena and writes every block. A slide reads through an
`Iris::File::Parser`, which maps the file and hands back bounds-checked streams for the codec to decode. The codec maps
no file and computes no offset itself.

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

The Builder writes each block where the head is when it is asked, so the encoder chooses the layout: blocks that never
change first, those an edit replaces last — tiles, tile table, metadata, ICC profile, associated images, attributes. A
slide is written to a scratch file in the system temp directory and moved into place once it is complete, so a failed
encode leaves nothing at the destination.
