# The Slide's Model and Codebook

An Iris slide can carry a small neural network and a codebook of corrections in the Cipher block that a viewer adds to each decoded tile. A slide can be stored at a smaller size then draws at its original source quality again relative to lossless images: on the test slides, AV1 at quality 80 is about a third the size of JPEG at quality 90 but is drawn at the same quality or higher relative to the original lossless data from the scanner. This document covers how Iris Slide's encoder makes the Cipher and how they are stored.

The encoder trains a tuned model by default with our preferred settings; however, any ONNX model you train that meets [the contract](#the-model-contract) may replace it ([bring your own model](#bring-your-own-model)).

- [What a slide carries](#what-a-slide-carries)
- [Quick start](#quick-start)
- [How an encode builds the cipher](#how-an-encode-builds-the-cipher)
- [The model contract](#the-model-contract)
- [The reference model](#the-reference-model)
- [The codebook](#the-codebook)
- [Bring your own model](#bring-your-own-model)
- [Validation in ONNX Runtime](#validation-in-onnx-runtime)
- [Options](#options)
- [Reading a slide's cipher](#reading-a-slides-cipher)
- [Limits and notes](#limits-and-notes)

## What a slide carries

Both live in the slide's **CIPHER** block, defined by the [Iris File Extension 1.1](https://github.com/Aptix-Bio/Iris-File-Extension):

| Part | Stored as | What a viewer does with it |
|---|---|---|
| The model | an ONNX model (`CIPHER_ONNX_MODEL`), under the contract `MODEL_CONTRACT_RGB_CORRECTIONS` | runs it on each decoded tile of the layers it serves: one correction for every RGB value |
| The codebook | 16 entries of 48 values (`CIPHER_CODEBOOK`, fp16, role `CODEBOOK_ROLE_ADDED_AFTER_MODEL`) | adds the entry a cell names to that cell's model correction |
| Each tile's indices | one index a 4 × 4 cell, rANS-coded in 4 lanes (`CIPHER_ENTROPY_TABLES`, `CIPHER_STREAM_OFFSETS`, the tile's stream) | decodes the tile's indices and looks each cell's entry up |

A viewer computes, for every value of a tile:

```
shown = clamp(decoded / 255 + correction + entry / 255, 0, 1)
```

where `correction` is the model's output for that value and `entry` is the codebook value the cell's index names (0 for a tile that stores no indices). Then it encodes the tile into its GPU's block format (ASTC 4 × 4 or BC7).

**All of it is optional.** The tiles are ordinary JPEG or AV1 streams, so any reader draws a slide as decoded without its cipher. The quality the cipher promises holds only with the model and codebook applied.

### Integer inference

The slide's model is planned to run as integer inference. It is a standard ONNX graph of `QLinearConv`, `QuantizeLinear` and `DequantizeLinear` under a profile that makes its result exact on every platform: every weight scale is a power of two, so each layer requantises by a rounding shift, and every int32 sum stays below 2^24, so a runtime that converts it to float32 loses nothing. Any other runtime that draws a slide is accepted within one 8-bit level of the integer result (`MODEL_AGREEMENT`).

**This is not yet built.** The graph the encoder writes today is the fp16 graph described under [The reference model](#the-reference-model).

## Quick start

**Command line** (the cipher is written by default):

```shell
# AV1 at quality 80, with the reference model and codebook trained on the slide's own tiles
./IrisSlideEncoder -s slide.dcm -o ./output/ -e av1 -q 80

# Without a cipher
./IrisSlideEncoder -s slide.dcm -o ./output/ --model none

# A cheaper codebook, more training tiles, and the model checked in ONNX Runtime first
./IrisSlideEncoder -s slide.dcm -o ./output/ -e av1 -q 80 --lambda 60 --samples 96 --validate on
```

**C++.** `create_encoder(desc, encoder)` writes the reference model's cipher. The overload in `IrisSlideEncoderCipher.hpp` takes an `EncoderCipher`:

```cpp
#include "IrisSlideCore.hpp"
#include "IrisSlideEncoderCipher.hpp"

IrisSlide::EncoderDesc desc {.source = "slide.dcm", .destination = "./output",
                             .encoding = IrisSlide::TILE_ENCODING_AV1, .quality = 80,
                             .subsampling = IrisSlide::SUBSAMPLE_420};
IrisSlide::EncoderCipher cipher {.codebook_lambda = 60.F, .samples = 96};
IrisSlide::Encoder encoder;
IrisSlide::Result result = IrisSlide::create_encoder(desc, cipher, encoder);
if (result.succeeded()) result = IrisSlide::dispatch_encoder(encoder);
// poll encoder_progress until progress.state leaves ACTIVE
```

**Python:**

```python
from Iris import Encoder
Encoder.encode_slide_file('slide.dcm', './output/', encoding='av1', quality=80)                   # reference model
Encoder.encode_slide_file('slide.dcm', './output/', model='none')                              # no cipher
Encoder.encode_slide_file('slide.dcm', './output/', encoding='av1', codebook_lambda=60, samples=96)
```

## How an encode builds the cipher

One encode writes the finished slide, cipher included. A tile's indices need the trained model, so the encoder fits first and indexes inline:

```mermaid
flowchart TD
    A["1 · Candidates: a grid of up to 16 × 16 finest-layer tiles,<br/>each read from the source and scored for tissue"] --> B["2 · Samples: the best-scoring tiles with tissue (64 by default),<br/>compressed with the slide's settings and decoded as a viewer decodes them"]
    B --> C["3 · Trainer: the reference model, or yours,<br/>handed the samples and a completion"]
    C -- "completion: Result, model" --> V{"validate?"}
    V -- "yes" --> R["4 · ONNX Runtime runs the model<br/>(build option IRIS_SLIDE_VALIDATION)"]
    V -- "no" --> D
    R --> D["5 · Codebook: fitted to the model's residual on the training samples"]
    D --> E["6 · Main encode: every tile compressed as before; each finest-layer tile<br/>also decoded, corrected, its cells' entries chosen and rANS-coded"]
    E --> F["7 · Seal: the CIPHER run laid down, the slide's structure written and sealed,<br/>the file renamed into place"]
```

1. **Candidates.** The finest layer is divided into a grid of at most 16 × 16 evenly spaced tiles. Each is read from the source on its own task and scored: the mean luminance step between neighbouring pixels over the pixels that are not glass (glass: luminance at least 220 and its channels within 20 of each other), divided by the tile's pixel count. A tile of glass scores 0.
2. **Samples.** The highest-scoring tiles with tissue are kept, up to `samples` (64). Each is compressed exactly as the main encode will compress it (a tile's encode depends on that tile alone, so these are the bytes the slide will hold) and decoded by Iris Slide's own decoder, which gives a viewer's RGB bit for bit. Every fourth sample by rank is held out: 48 train, 16 score. **A slide with no tissue at all is written without a cipher.**
3. **Trainer.** The samples go to the trainer with a completion handler. The reference model trains in about 10 s on 8 threads; a trainer of your own may take as long as it needs, on any thread. No encoder thread waits, and the encode resumes from the completion.
4. **Validation** (when asked for): see [Validation in ONNX Runtime](#validation-in-onnx-runtime).
5. **Codebook.** Fitted to what the model leaves on the training samples (see [The codebook](#the-codebook)). Skipped when `codebook_entries` is 0, when the slide is a Z-stack, or when the model came without its inference.
6. **Main encode.** Every layer is compressed as before. Each finest-layer tile is then decoded again, corrected by the model, and given its cells' entries, which are coded on the spot. Only the coded streams are kept, so the indexing costs little memory.
7. **Seal.** The cipher is laid down after the tiles, then the slide's structure, its tile table pointing at the cipher, is written and the hidden `.partial` file sealed once and renamed into place, so no reader finds the slide without it, and a fresh slide records no modification (FILE_REVISION 0).

On the test slide (12,862 finest-layer tiles, AV1 at quality 80, 8 threads) the whole encode takes 80 s, of which about 14 s is the fit stages (choosing, preparing and training on the samples), and the cipher adds 1.04 MB to the 49.25 MB slide. Two encodes of the same DICOM give the same file, byte for byte.

## The model contract

`MODEL_CONTRACT_RGB_CORRECTIONS` is what any slide model, the reference one or yours, must meet. It is fp16 today and gives way to the integer profile above through a revised or new IFE contract constant in the 1.1 draft.

| | Input | Output |
|---|---|---|
| Name | `tiles` | `corrections` |
| Element type | fp16 | fp16 |
| Shape | `[N, 48, H, W]` | `[N, 48, H, W]` |
| Meaning | `N` tiles, each as `H × W` cells of 4 × 4 pixels (`H = W = tile length / 4`); channel `(r × 4 + c) × 3 + ch` of a cell is the value of its pixel `(r, c)`, channel `ch` (R, G, B), divided by 255 | for each input value, the amount in 0..1 a viewer adds to it before it clamps |

- **Name `H` and `W` symbolically**, as the reference model does, so one model serves any tile length; IFE 1.1 allows any `TILE_LENGTH` that is a multiple of 4.
- The viewer clamps after adding, so the model need not.
- A cell may read its neighbours (the reference model reads a 3 × 3 neighbourhood of cells). Beyond the tile's edge it sees zeros, since a viewer corrects each tile on its own.

## The reference model

By default the encoder trains Iris Slide's reference model, a deliberately small one that a GPU runs in a few microseconds a tile:

![The reference model](reference_model.svg)

| Stage | Tensor | Operation |
|---|---|---|
| Decoded tile | 256 × 256 × 3 | the decode, each value / 255 |
| Cells | 64 × 64 × 48 | each 4 × 4 cell's 16 pixels' RGB as 48 channels |
| Hidden | 64 × 64 × 32 | Conv 3 × 3, 48 → 32, padding 1, then ReLU |
| Corrections | 64 × 64 × 48 | Conv 1 × 1, 32 → 48 |
| Corrected tile | 256 × 256 × 3 | the tile + its corrections + its cells' codebook entries, clamped to 0..1 |

**As trained**, it is a small model on each cell, which the graph above computes exactly:

| | |
|---|---|
| Inputs, 203 a cell | the cell's 8 × 8 patch starting 2 pixels above and left of it (zero beyond the tile), less the cell's mean, × 4 (192); the cell's mean (3); 8 zeros |
| Layers | 203 → 32, ReLU, 32 → 48; the outputs ÷ 4 are the corrections |
| Parameters | 8,112 trained (15,440 in the folded graph) |
| Loss | the mean squared error of the corrected cell against the source, in 8-bit units |
| Optimiser | Adam (β 0.9, 0.999; ε 1e-8), learning rate on a cosine from 2e-3 to 1e-5, plus 1e-5 throughout |
| Steps | 3,000 of 8,192 cells, drawn from the training samples |
| Initialisation | the hidden layer Kaiming-normal from its fan-in, the output layer zero: it starts as no correction |
| As it ships | int8 weights by output column, each column's scale fp16 (its largest magnitude / 127); fp16 biases |
| Export | folded into the graph above (the patch, its mean and the × 4 into the 3 × 3 kernel, the ÷ 4 into the 1 × 1), written as ONNX IR 10, opset 21, fp16, by Iris Slide's own writer |

**What reproduces across machines.** The slide carries the model's weights, so the forward pass must come out the same on every machine: one slide's model and codebook give a viewer the same corrected pixels everywhere. Training need not reproduce, and the CPU trainer (`src/IrisSlideModel.*`) does, so two encodes of one DICOM on macOS, Windows or Linux, at any thread count, give one file. It is Iris Slide's own C++, written without a machine-learning library to control the order of every operation: it is compiled without fused multiply-add, every sum keeps its order, a batch's gradient is summed over 64 fixed chunks added in chunk order, and its random numbers (SplitMix64 by counter), normal draws (Irwin–Hall), cosine (a Taylor series) are its own, since platform libraries round differently from one platform to the next, and its fp16 rounding is the Iris File Extension's `float_to_half`, integer arithmetic with ties to even. A test pins the trained weights' hash, which every CI platform has to reproduce.

**Measured** on the test slide at AV1 quality 80, through Iris Core's engine reading the slide's own cipher. The test slide is RMS2485 from the RMS-Mutation-Prediction collection of NCI's Imaging Data Commons (rhabdomyosarcoma, H&E; CC BY 4.0; Milewski D et al., *Clin. Cancer Res.* 2023, doi:10.1158/1078-0432.CCR-22-1663; Fedorov A et al., *Cancer Res.* 2021, doi:10.1158/0008-5472.CAN-21-0950), a 27,887 × 30,165-pixel whole-slide image converted from its lossless JPEG 2000 DICOM and stored losslessly as HTJ2K. Each window is a fixed 16 × 16 square of tiles (256 tiles) of dense tissue in its finest layer: window 1 is rows 23 to 38, columns 43 to 58, and window 2 is rows 19 to 34, columns 61 to 76. Every figure is the PSNR in dB of the drawn tiles against that lossless source:

| | window 1 | window 2 |
|---|---|---|
| As decoded, after ASTC 4 × 4 | 35.163 dB | 35.033 dB |
| With the model and codebook, after ASTC 4 × 4 | **35.763 dB** | **35.572 dB** |
| With the model and codebook, before the block encode | 37.185 dB | 37.189 dB |

**Why a model: smaller slides at JPEG q90's quality.** The chart places each stored quality of the test slide (NCI Imaging Data Commons RMS2485, described above) by its stored size, smaller to the right, and by its PSNR against the bar: the original slide, stored as JPEG q90 (157.9 MB), as drawn, the dashed line at 0. Open marks are the tiles as decoded; filled marks add the slide's model, and each is labelled with its quality and size. Every point is drawn through ASTC 4 × 4 as a viewer draws it and scored against the lossless source over the two windows. Decoded, nothing smaller than JPEG q90 reaches the bar. With its model, AV1 q80 clears it at 49.3 MB against JPEG q90's 157.9 MB, about 70 % smaller, and JPEG q80 clears it at 92.8 MB. SSIM and LPIPS are in [quality_against_size.json](figures/quality_against_size.json); the chart is drawn from it by [quality_against_size.py](figures/quality_against_size.py) and follows the reader's light or dark theme.

![PSNR against JPEG q90 as drawn, by stored size of the test slide, JPEG and AV1, decoded and with the model](figures/quality_against_size.svg)

## The codebook

The codebook holds `codebook_entries` (16) corrections of a 4 × 4 cell, 48 values each in 8-bit units, stored as fp16 at multiplier 1. **Entry 0 is the zero correction**, a cell left as the model made it.

- **Fitting.** The residual of a training cell is the source less the model's corrected cell (clamped to 0..255). Entry 0 is fixed; the others are seeded by k-means++ (each next seed a cell drawn in proportion to its squared distance from the seeds so far) and moved by 30 Lloyd iterations to the mean of the cells they serve. Each cell takes the entry least in squared error plus λ times the entry's bits, recounted from the cells' choices each iteration. The fit gives the same bits on every platform.
- **The table.** The final choices' counts become the slide's rANS table (ENTROPY_TABLES row 0, 12-bit precision up to 256 entries).
- **Choosing.** In the main encode each cell of a finest-layer tile takes the entry least in squared error plus λ times its bits under that table, so the rate a choice pays is the rate the stream codes.
- **Omitted tiles.** A tile whose cells all take entry 0 stores no stream and reads as entry 0 throughout.
- **λ** (`codebook_lambda`, 30) sets the trade: on the test slide λ 30 spends about half a bit a cell and λ 10 about 4 bits a cell for more correction. 0 entries writes the model alone.

## Bring your own model

The format carries any ONNX model that meets [the contract](#the-model-contract), and a viewer runs whatever model the slide carries, so a stronger architecture can replace the reference model on the slides where it pays. To use your own, give the encoder a **trainer**.

Iris's image management system (IMS), offered separately from this library and shipping only with it, trains the slide's model on the GPU and can draw on a larger number of reference tiles, for potentially greater enhancement. It reaches the encoder through the same `ModelTrainer` interface any caller uses.

### The lifecycle

The trainer follows the completion-handler pattern of an Asio asynchronous operation: the encoder calls it as an initiating function, the trainer may return at once, and the encode continues when it calls its completion.

```mermaid
sequenceDiagram
    participant E as Encoder (its worker threads)
    participant T as Your trainer
    participant W as Your training thread
    E->>T: trainer(info, trained)
    T->>W: start training (copy info first)
    T-->>E: returns (the encoder waits on nothing)
    W->>W: train with any library
    W->>E: trained(Result::success(), model)
    E->>E: validate (if asked), fit the codebook, main encode
    E->>W: model.correct(tile, ...) on its workers, many at once
    E->>E: lay down the cipher block, write the structure, seal the file
```

### The types (`IrisSlideEncoderCipher.hpp`)

| Type | What it is |
|---|---|
| `ModelSample` | `decoded`: a sample tile as a viewer decodes it; `source`: as the source holds it. Each RGB8 in row order, `tile_length` a side |
| `ModelTrainingInfo` | `tile_length` (a multiple of 4), `train`, `held_out` (spans of samples), `concurrency` (the encode's threads, which you may use) |
| `ModelInference` | `Result(span<const uint8_t> decoded, uint32_t tile_length, span<float> corrections)`: for each value of `decoded`, the correction in 0..1, in the same order. What your graph computes, in your own code |
| `TrainedModel` | `onnx`: the serialised ModelProto the slide carries; `correct`: its `ModelInference`, optional |
| `ModelTrained` | `void(Result result, TrainedModel model)`: the completion |
| `ModelTrainer` | `void(const ModelTrainingInfo& info, ModelTrained trained)`: your trainer |
| `EncoderCipher` | `model = MODEL_CALLER` and `trainer = <your trainer>` select it |

```mermaid
classDiagram
    class EncoderCipher {
        +EncoderModel model
        +uint32_t codebook_entries
        +float codebook_lambda
        +uint32_t samples
        +ModelTrainer trainer
        +bool validate
    }
    class ModelTrainer {
        <<std::function>>
        +operator()(ModelTrainingInfo info, ModelTrained trained) void
    }
    class ModelTrainingInfo {
        +uint32_t tile_length
        +span~ModelSample~ train
        +span~ModelSample~ held_out
        +uint32_t concurrency
    }
    class ModelSample {
        +span~uint8_t~ decoded
        +span~uint8_t~ source
    }
    class ModelTrained {
        <<std::function>>
        +operator()(Result result, TrainedModel model) void
    }
    class TrainedModel {
        +vector~uint8_t~ onnx
        +ModelInference correct
    }
    class ModelInference {
        <<std::function>>
        +operator()(decoded, tile_length, corrections) Result
    }
    EncoderCipher *-- ModelTrainer : trainer
    ModelTrainer ..> ModelTrainingInfo : is handed
    ModelTrainer ..> ModelTrained : completes through
    ModelTrainingInfo *-- ModelSample : train, held_out
    ModelTrained ..> TrainedModel : hands back
    TrainedModel *-- ModelInference : correct
```

### The rules

| Rule | Why |
|---|---|
| Call `trained` **exactly once**, with the `Result` first | a second call does nothing, and never calling it leaves the encode waiting until it is interrupted |
| You may call `trained` **from any thread, at any time** | the encoder resumes on its own threads |
| `info` lasts **for the call**; the bytes its spans view last **until `trained` is called** | a trainer that returns first copies `info` (it is spans and two integers, cheap to copy) |
| `correct` is called **on the encoder's workers, several at once** | it must be safe to call concurrently |
| A **failed** `Result` from `trained` or `correct` fails the encode with its message | no slide is left at the destination |
| A model **without `correct`** is embedded alone | the codebook needs the model's output on every finest-layer tile |
| A completion after the encode was **interrupted** or the encoder **dropped** reaches nothing | it is safe to call late |
| The encoder **lets go of the trainer** as it calls it, or when the encode ends if it never does, and of **`correct`** once its last task calling it returns | what either captures, the `Encoder` included, is freed then, and an encoder whose last handle goes on one of its own threads is destroyed on a thread of its own |

### A complete example

```cpp
#include <thread>
#include "IrisSlideCore.hpp"
#include "IrisSlideEncoderCipher.hpp"

IrisSlide::EncoderCipher cipher {
    .model = IrisSlide::EncoderModel::MODEL_CALLER,
    .trainer = [](const IrisSlide::ModelTrainingInfo& info, IrisSlide::ModelTrained trained) {
        // Copy info: it lasts for this call, and this trainer returns before training ends.
        std::thread([info, trained] {
            try {
                MyModel net = train_my_model(info.train, info.tile_length);   // libtorch, ORT training, ...
                IrisSlide::TrainedModel model;
                model.onnx = my_model_as_onnx(net);                                // the ModelProto the slide carries
                model.correct = [session = load_in_onnx_runtime(model.onnx)](std::span<const std::uint8_t> decoded,
                                                                            std::uint32_t tile_length,
                                                                            std::span<float> corrections) {
                    return run_on_tile(*session, decoded, tile_length, corrections);   // called concurrently
                };
                trained(Iris::Result::success(), std::move(model));
            } catch (const std::exception& e) {
                trained(Iris::Result::failure(Iris::Domain::IRIS_SLIDE, IrisSlide::SlideError::ENCODER_FAILED, e.what()), {});
            }
        }).detach();
    },
    .validate = true,   // run the model through ONNX Runtime before it is embedded (IRIS_SLIDE_VALIDATION builds)
};
IrisSlide::Encoder encoder;
IrisSlide::Result result = IrisSlide::create_encoder(desc, cipher, encoder);
```

**ONNX from C++.** libtorch's C++ API has no ONNX exporter (`torch.onnx.export` is Python's). A C++ trainer either writes the graph itself (Iris Slide's own writer, `onnx_model` in `src/IrisSlideModel.cpp`, is about 100 lines of protobuf), trains with ONNX Runtime's training API, which works on ONNX directly, or trains in Python and hands the encoder the exported bytes.

## Validation in ONNX Runtime

A model that loads in your trainer may still fail in a viewer. With `EncoderCipher::validate` (`--validate on`), the encoder runs the trained model through **ONNX Runtime 1.32.0**, a widely deployed runtime pinned so the check is the same on every build, **before** it fits the codebook to it or embeds it:

1. The model must **load**.
2. It must have **one input `tiles` and one output `corrections`**, each **fp16, rank 4, 48 channels**, its other dimensions named or equal to the slide's cells across.
3. It is **run on up to 4 held-out samples** as `[1, 48, H, W]`; every correction must be **finite** and of the input's shape.
4. When the model has its inference (`correct`), ORT's corrections must agree with it **within one 8-bit level** (1/255): the graph runs in fp16 and `correct` in your own arithmetic, so they differ by fp16's rounding.

Any failure fails the encode, naming the check: for example *"the slide's model does not run in ONNX Runtime: its input is named "input"; the contract names it "tiles""*.

Validation needs a build configured with **`IRIS_SLIDE_VALIDATION=ON`**, which adds vcpkg's `validation` feature: ONNX Runtime's prebuilt library from Microsoft's NuGet package, pinned by SHA-512 (`ports/onnxruntime`). It is off by default so that a release carries no ONNX Runtime, and asking for `validate` in such a build is refused by name. On the test slide the reference model's graph in ONNX Runtime agrees with its C++ inference to within 0.000087 (0.02 of an 8-bit level), and validation leaves the written slide byte for byte the same.

## Options

| `EncoderCipher` | Command line | Python | Default | |
|---|---|---|---|---|
| `model` | `--model reference\|none` | `model='reference'\|'none'` | `MODEL_REFERENCE` | `MODEL_CALLER` (with `trainer`) is C++'s |
| `codebook_entries` | `--codebook N` | `codebook_entries=N` | 16 | 0 writes the model alone; 2 to 65,536 |
| `codebook_lambda` | `--lambda X` | `codebook_lambda=X` | 30 | finite, at least 0 |
| `samples` | `--samples N` | `samples=N` | 64 | tissue tiles trained on, a quarter held out |
| `trainer` | | | none | required with `MODEL_CALLER`, refused otherwise; C++ only for now (see below) |
| `validate` | `--validate on\|off` | `validate=True` | off | needs `IRIS_SLIDE_VALIDATION=ON` |

**A trainer from Python** is later work: the encoder calls a model's inference on its worker threads, several at once, for every finest-layer tile, and a Python callable would hold the interpreter lock on each call and serialise the workers. A Python caller trains elsewhere and adds the model to the written slide with `append_cipher` (below).

## Adding a cipher to a slide already written

`append_cipher` (`IrisSlideCipherAppend.hpp`) is the encoder's last step, open to any caller. It appends a model, and optionally a codebook and each tile's indices, to a slide that has no cipher, in place and without a re-encode, so a model trained elsewhere joins a slide this way. The slide must be IFE 1.1 or later. Iris Slide makes no copy, so a caller who wants the slide unchanged copies it first.

```cpp
#include "IrisSlideCipherAppend.hpp"

std::vector<std::span<const std::uint16_t>> tiles(tiles_in_layer);   // an empty span omits a tile's stream
tiles[5] = tile5_indices;                                            // (tile length / 4)^2 indices, row-major
IrisSlide::CipherAppendInfo appended;
Iris::Result result = IrisSlide::append_cipher({
    .slide    = "copy.iris",
    .layers   = {.start = finest_layer, .number = 1},
    .model    = {.contract = Iris::File::constants::ModelContracts::MODEL_CONTRACT_RGB_CORRECTIONS,
                 .serialized = Iris::Wrap_weak_buffer_fom_data(onnx.data(), onnx.size())},
    .codebook = {.role = Iris::File::constants::CodebookRoles::CODEBOOK_ROLE_ADDED_AFTER_MODEL,
                 .entries = 16, .values = 48, .dtype = Iris::File::constants::CodebookDtypes::CODEBOOK_FP16,
                 .multiplier = 1.F, .stored = Iris::Wrap_weak_buffer_fom_data(fp16.data(), fp16.size())},
    .tile_indices = tiles}, appended);
```

Each tile's indices are coded by Iris Slide's rANS coder in `lanes` lanes (4 by default) against one table counted over every index. A refusal names the field and leaves the slide as it was, and a slide the Iris File Extension cannot read is refused with its own error. In Python:

```python
from Iris import Slide
info = Slide.append_cipher('copy.iris', layer_start=3, layer_count=1, model=onnx_bytes,
                           model_contract=Slide.ModelContract.MODEL_CONTRACT_RGB_CORRECTIONS,
                           codebook_role=Slide.CodebookRole.CODEBOOK_ROLE_ADDED_AFTER_MODEL, codebook_entries=16,
                           codebook_values=48, codebook_dtype=Slide.CodebookDtype.CODEBOOK_FP16, codebook_multiplier=1.0,
                           codebook=fp16_bytes,
                           tile_indices=[numpy.zeros(0, numpy.uint16)] * 64)
```

The C++ call also takes tiles already coded (`tile_lanes`, `frequencies`, `precision`), the form the encoder hands it. The Python binding takes indices alone, since Python has no rANS coder of Iris Slide's.

## Reading a slide's cipher

`IrisSlideTiles.hpp`:

- `get_cipher({.slide, .layer}, info)` hands back the entry serving a layer: the layers it serves, the model (contract and serialised bytes), the codebook (role, entries, values a cell, type, multiplier, stored values) and the tile streams' format. A slide or layer without one is a success with every field empty.
- `read_tile_indices({.slide, .layer, .tile}, indices, info)` decodes a tile's indices, one a cell, row-major; a tile that stores none writes entry 0 throughout.

Both read the slide's CIPHER block through the Iris File Extension's parser. A tile of length L has (L / `Cipher::CELL_SIDE`) squared cells, `CELL_SIDE` being 4.

In Python, `slide.get_cipher(layer)` gives a `CipherInfo` whose fields carry `append_cipher`'s argument names (`layer_start`, `layer_count`, `model`, `model_contract`, `codebook_role`, `codebook_entries`, `codebook_values`, `codebook_dtype`, `codebook_multiplier`, `codebook`, `tile_streams`), the model and codebook as bytes copied from the slide; `slide.read_tile_indices(layer, tile)` gives the indices as a `[L / 4, L / 4]` uint16 array and a `TileIndicesInfo` (`cells`, and `stored`, false for a tile that stores none).

## Limits and notes

- **Tile length.** The model and the files serve any tile length that is a multiple of 4; the encoder writes 256-pixel tiles.
- **Z-stacks.** The model is trained on a Z-stack's in-focus plane, the middle one, which Iris Slide shows by default, and serves every plane. The encoder's log scores that plane too. The codebook is not fitted, since a tile has one index stream for all its planes.
- **Progress.** `encoder_progress` counts tiles written, so it stays at 0 % while the samples are prepared and the model trains (about 14 s on the test slide).
- **The finest layer.** The cipher serves the finest layer; lower layers draw as decoded.
- **Across platforms.** The CPU trainer's model and codebook are the same bits everywhere; whether a platform's AV1 encoder writes the same tile bytes as another's is checked separately, and a file-level guarantee needs both.
- **Other trainers.** Iris Slide carries one trainer, the CPU's. A trainer on other hardware or in another library is a caller's own `ModelTrainer` (above), and what it writes is held to the same forward-pass rule as any model. Iris's image management system (IMS) is such a trainer: it is offered separately from this library, ships only with it, trains the slide's model on the GPU, and can draw on a larger number of reference tiles for potentially greater enhancement.
