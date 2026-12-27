# tools/decode_goldens

The recipe of the decode goldens (development/ARCHITECTURE.md D27): from a lossless whole-slide
image to the eight files `tests/decode_goldens.cmake` pins by size and SHA-256. Each step is one
command of `recipe.py`; the same source, window, libraries and encoder build give the same bytes,
so a set made again can be compared with the pins by a diff.

```mermaid
flowchart LR
    J2K["JPEG 2000 Lossless<br/>whole-slide DICOM"] -->|"convert<br/>(convert.py)"| HT["HTJ2K Lossless RPCL<br/>the same pixels"]
    HT -->|"window<br/>(pick_window.py)"| RANK["candidate windows,<br/>ranked by tissue"]
    HT -->|"sources --origin 36 26<br/>(make_sources.py)"| SRC["src/grid_8x8/grid_8x8.dcm<br/>src/grid_8x8_z5/grid_8x8_z5.dcm"]
    SRC -->|"encode, IrisSlideEncoder<br/>(encode_goldens.py)"| IRIS["iris/*.iris<br/>iris/step4/*.iris"]
    SRC -->|"pins (pins.py)"| PINS["DECODE_GOLDENS entries"]
    IRIS -->|"pins (pins.py)"| PINS
    PINS -->|"diff"| CMAKE["tests/decode_goldens.cmake"]
```

## The set

- **The window.** A 2048 x 2048-pixel window, 8 x 8 of the encoder's 256-pixel tiles, taken from
  the source slide as its 9 x 9 block of 240-pixel frames from frame (36, 26), column and row. The
  frames' HTJ2K bytes are copied unchanged, so nothing is re-encoded. The instance's total pixel
  matrix is 2048 on a side, so its last frame row and column run past it as a real slide's do,
  and the encoder re-cuts the frames to its tiles. Tissue is high-entropy, so a decoder or an
  encoder path that diverges shows. The window was chosen on 2026-11-28 by eye, on the slide's
  layer-3 thumbnail, inside its largest tissue section. The `window` step ranks the 9 x 9-frame
  windows near the slide's center, as a guide to choosing a window in another slide: a frame's
  tissue is the share of its pixels darker than the glass (mean channel below 220), and a window
  ranks by the tissue of its sparsest frame, highest first, then by its frames' mean; by that
  measure the window at (36, 26) has a sparsest frame of 2 % at its top-left corner and ranks
  464th of 4,356 within 33 frames of the center (measured 2026-11-28).
- **The Z-stack.** Five focal planes made from the same window, in Z order -2 to +2, each the
  window moved by its own drift and blurred by its own Gaussian sigma (`make_sources.py`,
  `STACK`: sigmas 2.0, 1.0, 0, 0.6 and 1.4 pixels, drifts (-6, 4), (-3, 2), (0, 0), (2, -3) and
  (5, -5)), in focus at Z 0 alone, the planes one micron apart. No two planes are alike, so a
  reader that reverses or mirrors the Z order fails; a stack blurred alike either side of focus
  has planes -k and +k byte-identical and cannot show the order. The drift, as a real stage's
  drift between focal planes, also gives the AV1 inter frames motion to code. Its frames are
  encoded with the converter's lossless HTJ2K settings, and each is decoded again and must equal
  its pixels.
- **The encodes.** Each source as JPEG and as AV1 (the stack as AV1 alone, which carries a tile's
  focal planes as one stream), at layer steps 2 (four layers, into `iris/`) and 4 (three layers,
  into `iris/step4/`), on the CPU (`--tier cpu`, since a GPU writes other AV1 bytes), with the
  encoder's defaults otherwise: quality 90, JPEG 4:2:2, AV1 4:2:0,
  effort 0, every core (a file does not depend on its worker count, D24). The goldens are the
  encode of one build and CPU path, macOS arm64; other cells' encodes are pinned per cell in
  `tests/decode_goldens_pins.cmake`.

`src/<name>.rgb`, written beside the sources, holds the exact pixels the frames decode to (planes x
64 tiles x 256 x 256 x RGB, in the encoder's tile order); it is a local check and is not hosted.

## Requirements

- Python 3.12 or later for the convert, window and sources steps, which need the pinned libraries
  in [requirements.txt](requirements.txt) (imagecodecs 2026.11.11 and numpy 2.5.5 require 3.12),
  installed into a virtual environment of their own and run with that interpreter isolated from
  the environment's paths (`python -I`):

  ```sh
  python3.12 -m venv <venv>
  <venv>/bin/python -m pip install -r tools/decode_goldens/requirements.txt
  ```

  The encode and pins steps, and the recipe's tests (`tools/tests/test_golden_*.py`), use the
  standard library alone, from Python 3.11. The libraries serve this recipe, run by hand to make or
  check the set; no build or CI job installs them, and the library's own dependencies come through
  vcpkg (development/PIPELINE.md, rules 1 and 12).
- `IrisSlideEncoder`, built from this repository: `cmake --preset ci` and
  `cmake --build --preset ci --target IrisSlideEncoder` (development/PIPELINE.md, "Building
  locally").

| Library | Version | License | Used for |
|---|---|---|---|
| pydicom | 3.0.2 | MIT | reading and writing the DICOM instances |
| imagecodecs | 2026.11.11 | BSD-3-Clause; its wheels bundle each codec under the codec's own license, among them OpenJPEG 2.5.4 and OpenJPH 0.33.0, both BSD-2-Clause | decoding JPEG 2000 and HTJ2K frames (OpenJPEG), encoding HTJ2K (OpenJPH) |
| numpy | 2.5.5 | BSD-3-Clause AND 0BSD AND MIT AND Zlib AND CC0-1.0 | the frames' pixels |
| Pillow | 13.0.0 | MIT-CMU | the stack's Gaussian blur |

Each license is the one its package's metadata declares in the installed wheel, and the bundled
codecs' versions are imagecodecs' `htj2k_version()` and `jpeg2k_version()` (read 2026-11-28).

## The recipe

Run from the repository's root. `<venv>` is the virtual environment holding requirements.txt,
`<work>` any folder outside the repository.

1. **The lossless source.** Download the JPEG 2000 Lossless series named under
   [Provenance](#provenance) from the NCI Imaging Data Commons into a folder of its series UID, for
   example with IDC's `idc-index` 0.13.5 (MIT; `<venv>/bin/python -m pip install idc-index==0.13.5`),
   then check the one file's SHA-256:

   ```sh
   <venv>/bin/idc download 1.3.6.1.4.1.5962.99.1.2183851124.724311964.1685811063924.4.0 --download-dir <work>/J2K --dir-template %SeriesInstanceUID
   shasum -a 256 <work>/J2K/1.3.6.1.4.1.5962.99.1.2183851124.724311964.1685811063924.4.0/*.dcm
   ```

   The instance is `9a98aa37-5728-467e-889e-5f0a0704fb21.dcm`, 1,206,364,138 bytes, SHA-256
   `c7f53a30342f97ef862f03eef1a18d4e1618ada79332c4eb1e28d8af2a379bf7`. The `idc download` line
   follows idc-index's documentation (read 2026-11-28) and was not run for the measurements below,
   which started from a copy downloaded 2026-11-25; the hash checks the file however it is fetched.
2. **Convert it to HTJ2K Lossless RPCL**, frame by frame, each frame checked to decode to the
   source's samples:

   ```sh
   <venv>/bin/python -I tools/decode_goldens/recipe.py convert -s <work>/J2K/<series UID> -o <work>/HTJ2K
   ```

   The output keeps the source's path under `-o`: `<work>/HTJ2K/<series UID>/<file>.dcm`. On
   macOS arm64 (18 cores) it took 4 minutes, with 5.8 GB of memory at its peak; its SHA-256 is
   `6c52952efa7d0f18812067e79c0372c1a5ba7979b416baa060325713ea995251` (1,328,279,484 bytes), the
   slide the hosted goldens were cut from.
3. **Rank candidate windows** (needed only to choose a window in another slide):

   ```sh
   <venv>/bin/python -I tools/decode_goldens/recipe.py window <work>/HTJ2K/<series UID>/<file>.dcm --radius 12
   ```

4. **Cut the two sources** into the set's folder:

   ```sh
   <venv>/bin/python -I tools/decode_goldens/recipe.py sources --slide <work>/HTJ2K/<series UID>/<file>.dcm --origin 36 26 -o <work>/set
   ```

5. **Encode the six goldens** with the built encoder (on Windows, `IrisSlideEncoder.exe`):

   ```sh
   python3 tools/decode_goldens/recipe.py encode --encoder build/ci/IrisSlideEncoder <work>/set
   ```

6. **Print the pins** and compare them with the repository's:

   ```sh
   python3 tools/decode_goldens/recipe.py pins <work>/set > <work>/pins.txt
   grep -E '^ +"(src|iris)/' tests/decode_goldens.cmake | diff - <work>/pins.txt
   ```

   No output from `diff` means the set made again is the hosted set, byte for byte. A
   regenerated set's lines replace the entries of `DECODE_GOLDENS` in the same commit as the
   hosted files change (D27). The decoded-pixel and per-cell encode pins in
   `tests/decode_goldens_pins.cmake` come from the tests themselves: a value with no pin fails
   naming the row to pin (`ctest --preset ci -R golden`).

Uploading a regenerated set to the fixture host (`examples.iris.aptix.bio/decode-goldens/`) is
done privately and is not part of this repository.

Measured 2026-11-28 on macOS arm64 (M5 Pro, the pinned libraries on Python 3.14.6): the
converter's output equals the slide the goldens were cut from, the sources step's two sources
equal their pins, and both `.rgb` files equal those made with the goldens, the sources step run
again after the recipe's failures were given their names. Measured 2026-11-29 on the same machine
(Python 3.14.6, `IrisSlideEncoder` built at this repository's a96e40c by the two commands above):
the encode and pins steps over those two sources made the six encodes equal to their pins, so
`diff` printed nothing for all eight files. Whether OpenJPH writes the stack's frames byte for
byte the same on other platforms is *(not measured)*.

## Provenance

The source is from the NCI Imaging Data Commons (IDC), collection RMS-Mutation-Prediction: H&E
whole-slide images of rhabdomyosarcoma from Children's Oncology Group trials, converted to DICOM.
Series `1.3.6.1.4.1.5962.99.1.2183851124.724311964.1685811063924.4.0`, one instance, JPEG 2000
Lossless (1.2.840.10008.1.2.4.90), 240-pixel frames, YBR_RCT, 8 bits.

License: CC BY 4.0, as IDC's Zenodo records for the collection state
([10.5281/zenodo.8225132](https://doi.org/10.5281/zenodo.8225132) and
[10.5281/zenodo.22837347](https://doi.org/10.5281/zenodo.22837347), read 2026-11-28); the image
files' own license field *(to confirm)*.

The records ask that a use cite:

- the dataset record above;
- D. Milewski et al., Clinical Cancer Research 29(2):364-378 (2023),
  [doi:10.1158/1078-0432.CCR-22-1663](https://doi.org/10.1158/1078-0432.CCR-22-1663);
- A. Fedorov et al., "NCI Imaging Data Commons", Cancer Research 81(16):4188-4193 (2021),
  [doi:10.1158/0008-5472.CAN-21-0950](https://doi.org/10.1158/0008-5472.CAN-21-0950).
