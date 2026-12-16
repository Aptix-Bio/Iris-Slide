# Reading Slides

How to open an Iris slide, local or on a host, and read its tiles, metadata and clinical record from Python, C++ and
JavaScript. How a remote read works, and the network function a C++ caller brings, are [remote_slides.md](remote_slides.md);
writing slides is [encoding.md](encoding.md).

- [Install](#install)
- [Python](#python): [a slide on a host](#a-slide-on-a-host), [a slide on disk](#a-slide-on-disk), [what a slide holds](#what-a-slide-holds), [the stored streams](#the-stored-streams)
- [C++](#c)
- [JavaScript](#javascript)

A slide on disk is mapped into memory and read through the Iris File Extension's `Parser`; a slide on a host is read
by byte range through the same blocks. Every call below goes through the one `Slide` either open gives:

```mermaid
flowchart LR
    F[(".iris file")] -->|"mapped read-only"| P["IFE Parser"]
    H[("a host serving byte ranges")] -->|"the structure in two requests,<br/>each tile when first read"| R["IFE's block readers<br/>(remote_slides.md)"]
    subgraph CALLS["what a reader calls"]
        I["get_info / get_slide_info<br/>layers, tiles, scale, metadata"]
        T["read_tile<br/>decoded (JPEG, AVIF or AV1), then corrected<br/>by the slide's model and codebook where it has them"]
        G["get_tile<br/>the stored stream, still encoded"]
        C["get_clinical_stream<br/>the clinical record as stored"]
    end
    P --> S["Slide<br/>open_slide"]
    R --> S2["Slide<br/>open_remote_slide"]
    S --> CALLS
    S2 --> CALLS
```

## Install

```shell
pip install iris-slide pillow            # or: conda install -c conda-forge iris-slide pillow
```

The examples below read [RMS2485](https://examples.iris.aptix.bio/rms-dataset/2485.iris), one of the README's
[hosted RMS slides](../README.md#slides-to-test-with); any of them, or a slide of your own, reads the same way.

## Python

### A slide on a host

`Slide.open_remote_slide` takes an HTTP or HTTPS URL that serves byte ranges, as an object store's does. Nothing is
downloaded up front: the slide's structure arrives in two range requests, and each tile the first time it is read.

```python
from Iris import Slide
from PIL import Image

slide = Slide.open_remote_slide('https://examples.iris.aptix.bio/rms-dataset/2485.iris')
result, info = slide.get_info()
layers = info.extent.layers              # layer 0 is the lowest resolution; the last is full resolution
print(f'{info.extent.width} x {info.extent.height} pixels in {len(layers)} layers')
for index, layer in enumerate(layers):
    print(f'  layer {index}: {layer.x_tiles} x {layer.y_tiles} tiles, {layer.scale:.0f}x')

# Layer 0 is the whole slide in one tile.
thumbnail, read = slide.read_tile(0, 0)  # RGBA, [length, length, 4]; read says what was read
Image.fromarray(thumbnail).show()

# A full-resolution tile on tissue: the last layer, 63 tiles across and 37 down (tiles count row by row).
finest = len(layers) - 1
pixels, read = slide.read_tile(finest, 37 * layers[finest].x_tiles + 63)
Image.fromarray(pixels).show()
```

A whole layer is its tiles in their grid. Layer 2 of this slide is 4 x 4 tiles:

```python
layer = layers[2]
view = Image.new('RGBA', (read.length * layer.x_tiles, read.length * layer.y_tiles), 'white')
for y in range(layer.y_tiles):
    for x in range(layer.x_tiles):
        pixels, _ = slide.read_tile(2, y * layer.x_tiles + x)
        if pixels.size:                   # a tile the encoder left empty reads as no pixels
            view.paste(Image.fromarray(pixels), (read.length * x, read.length * y))
view.show()
```

Each `read_tile` above waits for its tile. Given a callback, it returns at once and the callback follows on a thread
pool, so many tiles are fetched together:

```python
slide.read_tile(finest, 37 * layers[finest].x_tiles + 64,
                callback=lambda future: print(future.result()[1]))   # future.result(): the pixels and the read
```

A tile is returned corrected by the slide's model and codebook where the slide carries them (`read.correction` says
which); `slide.read_tile(layer, tile, correction=Slide.TileCorrection.DECODED)` returns it as decoded.

### A slide on disk

```python
result = Slide.validate_slide_path('slide.iris')   # optional: walks every block against the format's rules
if result.failed():
    raise RuntimeError(result.message)
slide = Slide.open_slide('slide.iris')               # then read it as above
```

### What a slide holds

```python
result, info = slide.get_info()
print(info.encoding)                               # the tiles' encoding, AV1 or JPEG
for key in info.metadata.attributes:               # the slide's attributes, as its encoder wrote them
    print(key, info.metadata.attributes[key])
for label in info.metadata.associated_images:      # a label image, a thumbnail, ...
    Image.fromarray(slide.read_associated_image(label)).show()

clinical = slide.get_clinical_stream()             # the patient and the request, as the file stores them
print(clinical.encoding, len(clinical.stream), 'bytes')
```

### The stored streams

`get_tile` hands back a tile as the file stores it, still encoded, for a caller that decodes it on its own device or
forwards it:

```python
stream, got = slide.get_tile(layer=finest, tile=0)   # bytes, and its encoding, focal planes and scale
```

## C++

`open_slide` maps a file; `read_tile` decodes a tile into a buffer it makes or one the caller passes, and
`get_tile_read_info` says how many bytes that is first. Every call returns an `Iris::Result` whose message names the
offending value. A slide on a host is opened with `open_remote_slide` and the caller's network function
([remote_slides.md](remote_slides.md)).

```cpp
#include <Iris/IrisSlideCore.hpp>
#include <Iris/IrisSlideTiles.hpp>

IrisSlide::Slide slide = IrisSlide::open_slide({.filePath = "slide.iris"});   // null when the file is refused
IrisSlide::SlideInfo info;
Iris::Result result = IrisSlide::get_slide_info(slide, info);

// Every tile of the full-resolution layer, the last.
const auto finest = static_cast<std::uint32_t>(info.extent.layers.size() - 1);
const auto& layer = info.extent.layers[finest];
for (std::uint32_t tile = 0; tile < layer.xTiles * layer.yTiles; ++tile) {
    Iris::Buffer pixels;               // empty: the call makes the buffer
    IrisSlide::TileReadInfo read;      // what it wrote: the tile length, the focal plane, the layer's scale, ...
    result = IrisSlide::read_tile({.slide = slide, .layer = finest, .tile = tile}, pixels, read);
    if (result.failed()) break;        // result.message names the tile and why
}

// A tile as the file stores it, still encoded, with nothing copied: read_* decodes, get_* does not.
IrisSlide::TileGetInfo got;
result = IrisSlide::get_tile({.slide = slide, .layer = finest, .tile = 0}, got);
```

## JavaScript

The npm module, loaded from jsDelivr, opens a hosted slide by URL and fetches each tile by a range request; a tile
comes back still encoded, as an image source a page can show.

The whole slide, layer 0's one tile, in an `<img>`:

```html
<img id="tileImage" width="128" height="128" alt="Loading..." style="border: 1px solid black;"/>
<!-- ... Somewhere Earlier -->
<script type="module">
    import createModule from 'https://cdn.jsdelivr.net/npm/iris-slide@latest/iris-slide.js';
    
    (async () => {
      try {
          const irisSlide = await createModule();
          const url = "https://examples.iris.aptix.bio/rms-dataset/2485.iris";
          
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
