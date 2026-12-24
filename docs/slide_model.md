# The Slide's Model and Codebook

An Iris slide can carry two small additions in its CIPHER block: a neural network (the slide's **model**) and a **codebook** of corrections. A viewer uses them to bring each decoded tile back toward the scanner's lossless original, so a slide can be stored at a lower quality, and so much smaller, and still show as much detail as a larger one. On the test slide, AV1 at quality 80 with its model is about a third the size of JPEG at quality 90, and its tiles come closer to the lossless original than JPEG quality 90's. This document covers how Iris Slide's encoder makes the cipher and how it is stored.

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
| The codebook | 16 correction patterns for a 4 × 4 cell, 48 values each (`CIPHER_CODEBOOK`, fp16, role `CODEBOOK_ROLE_ADDED_AFTER_MODEL`) | adds the pattern a cell's index names to the model's correction for that cell |
| Each tile's indices | one index per 4 × 4 cell, naming its pattern, compressed with rANS in 4 lanes (`CIPHER_ENTROPY_TABLES`, `CIPHER_STREAM_OFFSETS`, the tile's stream) | decodes the tile's indices and looks each cell's pattern up |

### What the model and the codebook each correct

Compression discards detail. Some of the loss leaves a trace in the decoded tile: blocking along the edges of the codec's blocks, ringing beside sharp edges, colors pulled toward their neighbors. The **model** is trained on the slide's own tiles to recognize these traces and undo them. It needs nothing stored for each tile: it looks at the decoded tile and predicts a correction for every value.

Other detail leaves no trace, typically the finest, high-frequency texture. Nothing in the decoded tile says what was there, so no model can infer it. The encoder still has the original, so it measures what the model missed and stores it through the **codebook**, a vector-quantization (VQ) codebook: a short list of correction patterns, each covering one 4 × 4 cell (16 pixels × 3 channels, 48 values). For every cell the encoder picks the pattern that best matches what the model missed, weighing each pattern's fit against the bits its number costs to store, and stores only that number, the cell's index. Most cells take entry 0, which adds nothing, so a tile's indices compress to a fraction of a bit per cell.

A viewer then computes, for every value of a tile:

```
shown = clamp(decoded / 255 + correction + entry / 255, 0, 1)
```

- `decoded` is the value the JPEG or AV1 decoder gives, 0 to 255.
- `correction` is the model's output for that value, on the same 0-to-1 scale as `decoded / 255`; it may be negative.
- `entry` is the matching value of the pattern the cell's index names, in 8-bit units (0 where the tile stores no indices).

A GPU viewer next encodes the shown tile into its GPU's block format (ASTC 4 × 4 or BC7), a step of its own that costs some quality. That step belongs to the viewer, so the quality figures below are measured before it unless they say otherwise.

**All of it is optional.** The tiles are ordinary JPEG or AV1 streams, so any reader draws a slide as decoded without its cipher. The quality the cipher promises holds only with the model and codebook applied.

### Integer inference

The reference model is written in fp16, `precision` `MODEL_FP16`, by default, or quantized, `MODEL_UINT8` (`--precision uint8`, Python `precision='uint8'`), when asked for; the quantized model gives the same slide on every machine, and the fp16 model scored higher (measured 2026-12-14 on RMS2485 at AV1 quality 80: 39.60 dB against 39.25). The encoder's inference is ONNX Runtime's run of the slide's own graph on its CPU provider, the arithmetic a reader's ONNX Runtime applies, so the quantized model's corrections, and the slide, are the same bits on every machine, and the fp16 model's within one 8-bit level of them. Where a parent build defines the encoder's device hook, the model runs on that build's GPU device instead, handed the encoder's batches as they are, 8-bit RGB tiles in and their corrections out (`DeviceModel::correct`), in batches the device names; Iris-Slide declares the hook and carries no GPU code of the model's; its corrections are held to `MODEL_AGREEMENT`, and the encode's log names what ran the model on its `inference` line. The quantized model is a standard ONNX graph inside the contract's binary16 tensors: a `QuantizeLinear` takes each value to its uint8 at scale 1/255, two `QLinearConv` layers with weights on int8's levels, stored as uint8 at zero point 128, compute the model, and a `DequantizeLinear` returns the binary16 corrections. The output layer's levels, -128 to 127, are stored as uint8 at zero point 128, since ONNX Runtime's CPU `QLinearConv` pairs a uint8 input with a uint8 output alone. It follows a profile that makes its arithmetic exact: every weight scale is a power of two, so each layer requantizes by a rounding shift, and every int32 sum stays below 2^24, so a runtime that converts it to float32 loses nothing. The encoder fits the codebook against ONNX Runtime's run of that graph, which is ONNX's integer arithmetic exactly, and any runtime that draws the slide is accepted within one 8-bit level of it (`MODEL_AGREEMENT`), since conversions to and from floating point differ slightly between GPUs. The weights are stored as uint8 because an x86 CPU with AVX2 and no VNNI multiplies uint8 by int8 with an instruction that saturates the sum of two products at int16, which full 8-bit weights reach; ONNX Runtime's uint8 x uint8 kernel widens before it multiplies and gives the same result on every CPU. Each output's weights take the smallest power-of-two scale that holds them, and the hidden and output scales are set from the largest values the model gives on the training tiles. A model of your own brings its own precision, so `precision` is read for the reference model alone. A cipher with the reference model needs ONNX Runtime (`IRIS_SLIDE_ONNX_RUNTIME`), which runs its inference, and is refused by name in a build without it, unless the build defines the device hook, through which a parent build trains and infers the model on its own GPU device.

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

**C++.** `create_encoder(desc, encoder)` writes the reference model's cipher. To change the cipher's settings, pass an `EncoderCipher` to the overload in `IrisSlideEncoderCipher.hpp`:

```cpp
#include <chrono>
#include <string>
#include <thread>
#include "IrisSlideEncode.hpp"
#include "IrisSlideEncoderCipher.hpp"

IrisSlide::Result encode_with_cipher()
{
    // What to encode: slide.dcm as AV1 tiles at quality 80, written into ./output.
    IrisSlide::EncoderDesc desc;
    desc.source      = "slide.dcm";
    desc.destination = "./output";
    desc.encoding    = IrisSlide::TILE_ENCODING_AV1;
    desc.quality     = 80;
    desc.subsampling = IrisSlide::SUBSAMPLE_420;   // AV1 tiles are always 4:2:0

    // The cipher: the reference model (the default), a cheaper codebook and more training tiles.
    IrisSlide::EncoderCipher cipher;
    cipher.codebook_lambda = 60.F;
    cipher.samples         = 96;

    // Make the encoder and start it. The encode runs on the encoder's own threads.
    IrisSlide::Encoder encoder;
    IrisSlide::Result result = IrisSlide::create_encoder(desc, cipher, encoder);
    if (result.failed()) return result;   // the message names the setting it refused
    result = IrisSlide::dispatch_encoder(encoder);
    if (result.failed()) return result;

    // Check on it once a second until it ends: DONE, FAILED (progress.error says why) or INTERRUPTED.
    IrisSlide::EncoderProgress progress;
    do {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        result = IrisSlide::encoder_progress(encoder, progress);
    } while (result.succeeded() && progress.state == IrisSlide::EncoderState::ACTIVE);
    if (result.failed()) return result;
    if (progress.state != IrisSlide::EncoderState::DONE) {
        const std::string why = progress.error.empty() ? "the encode was interrupted" : progress.error;
        return IrisSlide::Result::failure(Iris::Domain::IRIS_SLIDE, IrisSlide::SlideError::ENCODER_FAILED, why);
    }
    return result;   // the slide is progress.file
}
```

**Python:**

```python
from Iris import Encoder

# AV1 at quality 80, with the reference model and codebook (the default)
Encoder.encode_slide_file('slide.dcm', './output/', encoding='av1', quality=80)

# Without a cipher
Encoder.encode_slide_file('slide.dcm', './output/', model='none')

# A cheaper codebook and more training tiles
Encoder.encode_slide_file('slide.dcm', './output/', encoding='av1', quality=80, codebook_lambda=60, samples=96)
```

## How an encode builds the cipher

One encode writes the finished slide, cipher included. A tile's indices need the trained model, so the encoder fits first and indexes inline:

```mermaid
flowchart TD
    A["1 · Candidates: a grid of up to 24 × 24 finest-layer tiles,<br/>each read from the source and scored for tissue"] --> B["2 · Samples: the best-scoring tiles with tissue (576 by default),<br/>compressed with the slide's settings and decoded as a viewer decodes them"]
    B --> C["3 · Trainer: the reference model, or yours,<br/>handed the samples and a completion"]
    C -- "completion: Result, model" --> V{"validate?"}
    V -- "yes" --> R["4 · ONNX Runtime runs the model<br/>(build option IRIS_SLIDE_ONNX_RUNTIME)"]
    V -- "no" --> D
    R --> D["5 · Codebook: fitted to the model's residual on the training samples"]
    D --> E["6 · Main encode: every tile compressed as before; each finest-layer tile<br/>also decoded, corrected, its cells' entries chosen and rANS-coded"]
    E --> F["7 · Seal: the CIPHER run laid down, the slide's structure written and sealed,<br/>the file renamed into place"]
```

1. **Candidates.** The finest layer is divided into a grid of at most 24 × 24 evenly spaced tiles. Each is read from the source on its own task and scored: the mean luminance step between neighboring pixels over the pixels that are not glass (glass: luminance at least 220 and its channels within 20 of each other), divided by the tile's pixel count. A tile of glass scores 0.
2. **Samples.** The highest-scoring tiles with tissue are kept, up to `samples` (576, every tile of the grid). Each is compressed exactly as the main encode will compress it (a tile's encode depends on that tile alone, so these are the bytes the slide will hold) and decoded by Iris Slide's own decoder, which gives a viewer's RGB bit for bit. Every sample is trained on and none is held out, each pixel's error weighed by its tissue weight, its opacity as a viewer draws it (decided 2026-12-13: the model is fitted to its own slide on purpose). The model's uint8 scales and the codebook are fitted to the first 64. **A slide with no tissue at all is written without a cipher.**
3. **Trainer.** The samples go to the trainer with a completion handler. The reference model trains in about 10 s on 8 threads; a trainer of your own may take as long as it needs, on any thread. No encoder thread waits, and the encode resumes from the completion.
4. **Validation** (when asked for): see [Validation in ONNX Runtime](#validation-in-onnx-runtime).
5. **Codebook.** Fitted to what the model leaves on the training samples (see [The codebook](#the-codebook)). Skipped when `codebook_entries` is 0, when the slide is a Z-stack, or when the model came without its inference.
6. **Main encode.** Every layer is compressed as before. Each finest-layer tile is then decoded again, corrected by the model, and given its cells' entries, which are coded on the spot. Only the coded streams are kept, so the indexing costs little memory.
7. **Seal.** The cipher is laid down after the tiles, then the slide's structure, its tile table pointing at the cipher, is written and the hidden `.partial` file sealed once and renamed into place, so no reader finds the slide without it, and a fresh slide records no modification (FILE_REVISION 0).

On the test slide (12,862 finest-layer tiles, AV1 at quality 80, 8 threads) the whole encode takes 80 s, of which about 14 s is the fit stages (choosing, preparing and training on the samples), and the cipher adds 1.04 MB to the 49.25 MB slide. Two encodes of the same DICOM give the same file, byte for byte.

## The model contract

`MODEL_CONTRACT_RGB_CORRECTIONS` is what any slide model, the reference one or yours, must meet. Its tensors are binary16 for every model: a quantized model of the integer profile above takes the tiles to their uint8 values with a `QuantizeLinear` inside its graph and returns its corrections through a `DequantizeLinear` to binary16, so it meets the same contract.

| | Input | Output |
|---|---|---|
| Name | `tiles` | `corrections` |
| Element type | fp16 | fp16 |
| Shape | `[N, 48, H, W]` | `[N, 48, H, W]` |
| Meaning | `N` tiles, each as `H × W` cells of 4 × 4 pixels (`H = W = tile length / 4`); channel `(r × 4 + c) × 3 + ch` of a cell is the value of its pixel `(r, c)`, channel `ch` (R, G, B), divided by 255 | for each input value, the amount in 0..1 a viewer adds to it before it clamps |

- **Name `H` and `W` symbolically**, as the reference model does, so one model serves any tile length; IFE 1.1 allows any `TILE_LENGTH` that is a multiple of 4.
- The viewer clamps after adding, so the model need not.
- A cell may read its neighbors (the reference model reads a 3 × 3 neighborhood of cells). Beyond the tile's edge it sees zeros, since a viewer corrects each tile on its own.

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
| Optimizer | Adam (β 0.9, 0.999; ε 1e-8), learning rate on a cosine from 2e-3 to 1e-5, plus 1e-5 throughout |
| Steps | 3,000, each over every cell of 2 whole training tiles drawn by a seeded counter (8,192 cells for 256-pixel tiles): the tiles laid out as the model's own `[N, 48, cells, cells]` tensor, the layout ONNX Runtime runs it on, so training and inference share one definition (`Model::to_tensor`; decided 2026-12-11) |
| Initialization | the hidden layer Kaiming-normal from its fan-in, the output layer zero: it starts as no correction |
| As it ships | int8 weights by output column, each column's scale fp16 (its largest magnitude / 127); fp16 biases |
| Export | folded into the graph above (the patch, its mean and the × 4 into the 3 × 3 kernel, the ÷ 4 into the 1 × 1), written as ONNX IR 10, opset 21, fp16, as ONNX's own `ModelProto` (its library's classes, generated from `onnx.proto`), the same bytes every run; ONNX Runtime reads, checks and runs it |

**What reproduces across machines.** The slide carries the model's weights, so the forward pass must come out the same on every machine: one slide's model and codebook give a viewer the same corrected pixels everywhere. Training need not reproduce, and the CPU trainer (`src/IrisSlideModel.*`) does, so two encodes of one DICOM on macOS, Windows or Linux, at any thread count, give one file. It is Iris Slide's own C++, written without a machine-learning library to control the order of every operation: it is compiled without fused multiply-add, every sum keeps its order, a batch's gradient is summed over 64 fixed chunks added in chunk order, and its random numbers (SplitMix64 by counter), normal draws (Irwin–Hall), cosine (a Taylor series) are its own, since platform libraries round differently from one platform to the next, and its fp16 rounding is the Iris File Extension's `float_to_half`, integer arithmetic with ties to even. A test pins the trained weights' hash, which every CI platform has to reproduce.

**Measured** on the test slide at AV1 quality 80, through Iris Core's engine reading the slide's own cipher. The test slide is RMS2485 from the RMS-Mutation-Prediction collection of NCI's Imaging Data Commons (rhabdomyosarcoma, H&E; CC BY 4.0; Milewski D et al., *Clin. Cancer Res.* 2023, doi:10.1158/1078-0432.CCR-22-1663; Fedorov A et al., *Cancer Res.* 2021, doi:10.1158/0008-5472.CAN-21-0950), a 27,887 × 30,165-pixel whole-slide image converted from its lossless JPEG 2000 DICOM and stored losslessly as HTJ2K. Each window is a fixed 16 × 16 square of tiles (256 tiles) of dense tissue in its finest layer: window 1 is rows 23 to 38, columns 43 to 58, and window 2 is rows 19 to 34, columns 61 to 76. Every figure is the PSNR in dB of the tiles against that lossless source. The first row is what Iris Slide hands a viewer; the other two add the ASTC 4 × 4 block encode a GPU viewer makes after it:

| | window 1 | window 2 |
|---|---|---|
| With the model and codebook, before the block encode | **37.185 dB** | **37.189 dB** |
| As decoded, after ASTC 4 × 4 | 35.163 dB | 35.033 dB |
| With the model and codebook, after ASTC 4 × 4 | 35.763 dB | 35.572 dB |

**Why a model: smaller slides at JPEG q90's quality.** The chart places each stored quality of the test slide (NCI Imaging Data Commons RMS2485, described above) by two measures:

- **Across:** its stored size in MB, smaller slides to the left.
- **Up:** its PSNR against the bar, in dB. The bar, the dashed line at 0, is the original slide as stored (JPEG q90, 157.9 MB) and decoded.

Open marks are the tiles as decoded; filled marks add the slide's model without its codebook, and each is labeled with its quality and size. Every point is the PSNR of the tiles' pixels against the lossless source over the two windows, before a viewer's block encode. Decoded, nothing smaller than JPEG q90 reaches the bar. With its model, every quality shown clears it: AV1 q80 by 1.2 dB at 49.3 MB, about 70 % smaller than JPEG q90's 157.9 MB, and AV1 q70 by 0.2 dB at 34.4 MB, about 78 % smaller. The chart is drawn from [quality_against_size.json](figures/quality_against_size.json) by [quality_against_size.py](figures/quality_against_size.py) and follows the reader's light or dark theme.

![PSNR against JPEG q90 as decoded, before a viewer's block encode, by stored size of the test slide, JPEG and AV1, decoded and with the model](figures/quality_against_size.svg)

## The codebook

The codebook is a vector-quantization (VQ) codebook for what the model cannot infer from the decoded tile, typically fine, high-frequency texture (see [What the model and the codebook each correct](#what-the-model-and-the-codebook-each-correct)). It holds `codebook_entries` (16 by default) correction patterns, each covering one 4 × 4 cell with 48 values in 8-bit units, stored as fp16 at multiplier 1. **Entry 0 is all zeros**: a cell that takes it is left as the model corrected it.

**How the encoder fits the patterns.** On the training tiles, the encoder takes what the model missed in each cell: the source less the model's corrected cell (clamped to 0..255), the cell's *residual*. It then groups cells with similar residuals. Entry 0 stays fixed at zero. The other entries start from k-means++ seeds (each next seed a cell drawn in proportion to its squared distance from the seeds so far), and 30 Lloyd iterations move each entry to the mean of the cells that choose it. The fit gives the same bits on every platform.

**How each cell chooses its entry.** A cell takes the entry with the lowest cost, where the cost is the entry's squared error against the cell's residual plus λ times the bits its index costs to store. λ (`codebook_lambda`, 10 by default) sets the trade between quality and size: a higher λ leaves more cells at entry 0, which costs almost nothing to store, and a lower λ buys more correction with more bits. The default was 30 until 2026-12-13, when the codebook's errors came to be weighed by tissue weight: a pale tissue pixel weighs about 0.2 to 0.4, so the weighted errors are smaller, and at 30 the codebook was almost unused; 10 is the knee of a sweep of tissue-weighted PSNR against size on two of the example slides. While fitting, an index's bits are recounted from the cells' choices at each iteration; in the main encode they come from the slide's final table, so the rate a choice pays is the rate its stream codes.

**How the indices are stored.** The final choices' counts become the slide's rANS table (ENTROPY_TABLES row 0, 12-bit precision for a codebook of up to 256 entries), and each finest-layer tile's indices are coded against it as the tile is compressed. A tile whose cells all take entry 0 stores no stream and reads as entry 0 throughout. A codebook of 0 entries writes the model alone.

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
    T-->>E: returns Result::success() (the encoder waits on nothing)
    W->>W: train with any library
    W->>E: trained(Result::success(), model)
    E->>E: validate (if asked), fit the codebook, main encode
    E->>W: model.correct(batch, on_inferred): batch_tiles tiles a call, from its workers, many at once
    W-->>E: returns Result::success() (the encoder waits on nothing)
    W->>E: on_inferred(Result::success()) once the batch's corrections are written
    E->>E: score each tile and pick its cells' entries, then lay down the cipher block, write the structure, seal the file
```

### The types (`IrisSlideEncoderCipher.hpp`)

| Type | What it is |
|---|---|
| `ModelSample` | `decoded`: a sample tile as a viewer decodes it; `source`: as the source holds it. Each RGB8 in row order, `tile_length` a side |
| `ModelTrainingInfo` | `tile_length` (a multiple of 4), `train` (a span of samples, every one to train on), `concurrency` (the encode's threads, which you may use) |
| `InferenceBatch` | `tile_length`, `tiles`, `decoded` (that many whole tiles, RGB8 in row order, one after another) and `corrections` (as many floats, for you to write): for each value of `decoded`, the correction in 0..1, in the same order |
| `InferenceDone` | `void(Result result)`: the inference's completion, called once after the batch's corrections are written |
| `ModelInference` | `Result(const InferenceBatch& batch, InferenceDone on_inferred)`: what your graph computes, in your own code, on any device; it may return before it completes, and returns a failed `Result` when it refuses the batch |
| `TrainedModel` | `onnx`: the serialized ModelProto the slide carries; `correct`: its `ModelInference`, optional; `batch_tiles`: the tiles `correct` takes a call, 1 to `INFERENCE_BATCH_MAX` (256), 1 by default |
| `ModelTrained` | `void(Result result, TrainedModel model)`: the completion |
| `ModelTrainer` | `Result(const ModelTrainingInfo& info, ModelTrained trained)`: your trainer, which returns a failed `Result` when it refuses to train |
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
        +operator()(ModelTrainingInfo info, ModelTrained trained) Result
    }
    class ModelTrainingInfo {
        +uint32_t tile_length
        +span~ModelSample~ train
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
        +uint32_t batch_tiles
    }
    class ModelInference {
        <<std::function>>
        +operator()(InferenceBatch batch, InferenceDone on_inferred) Result
    }
    class InferenceBatch {
        +uint32_t tile_length
        +uint32_t tiles
        +span~uint8_t~ decoded
        +span~float~ corrections
    }
    class InferenceDone {
        <<std::function>>
        +operator()(Result result) void
    }
    EncoderCipher *-- ModelTrainer : trainer
    ModelTrainer ..> ModelTrainingInfo : is handed
    ModelTrainer ..> ModelTrained : completes through
    ModelTrainingInfo *-- ModelSample : train
    ModelTrained ..> TrainedModel : hands back
    TrainedModel *-- ModelInference : correct
    ModelInference ..> InferenceBatch : is handed
    ModelInference ..> InferenceDone : completes through
```

### The rules

| Rule | Why |
|---|---|
| Call `trained` **exactly once**, with the `Result` first | a second call does nothing, and never calling it leaves the encode waiting until it is interrupted |
| You may call `trained` **from any thread, at any time** | the encoder resumes on its own threads |
| `info` lasts **for the call**; the bytes its spans view last **until `trained` is called** | a trainer that returns first copies `info` (it is spans and two integers, cheap to copy) |
| `correct` is called **on the encoder's workers, several at once**, with `batch_tiles` tiles a call (the last batch of the samples and of the finest layer fewer) | it must be safe to call concurrently; a device runs a batch as one [N, 48, H, W] dispatch |
| Call `on_inferred` **exactly once**, from any thread, before `correct` returns or after; the batch's spans last **until `on_inferred` is called** | the encoder goes on from `on_inferred`, so no worker waits on a device |
| The trainer and `correct` **let no exception out**: each returns a `Result`, and one that **refuses** returns it failed, naming why, and then **never calls** its completion | each is an API boundary, so a failure crosses it as a value; the encoder ends the encode on that `Result` alone |
| A **failed** `Result` from `trained` or `on_inferred`, or a refusal returned, fails the encode with its message | no slide is left at the destination |
| A model **without `correct`** is embedded alone | the codebook needs the model's output on every finest-layer tile |
| A completion after the encode was **interrupted** or the encoder **dropped** reaches nothing | it is safe to call late |
| The encoder **lets go of the trainer** as it calls it, or when the encode ends if it never does, and of **`correct`** once every batch it was handed has completed and every call has returned | what either captures, the `Encoder` included, is freed then, and an encoder whose last handle goes on one of its own threads is destroyed on a thread of its own |

### An example: a trainer of your own

The example has three parts: your training code, the trainer the encoder calls, and the encode that uses it. `MyModel`, `train_my_model`, `to_onnx` and `run_my_model` stand for your own code, in any library.

```cpp
#include <exception>
#include <memory>
#include <thread>
#include "IrisSlideEncode.hpp"
#include "IrisSlideEncoderCipher.hpp"

// 1. Your training code (libtorch, ONNX Runtime training, ...): train on the samples, write the
//    trained model as ONNX, and run it on a batch of decoded tiles, calling `on_inferred` when it is
//    written, or returning a failed Result, with no call, for a batch it refuses.
MyModel                   train_my_model (const IrisSlide::ModelTrainingInfo& info);
std::vector<std::uint8_t> to_onnx        (const MyModel& model);
IrisSlide::Result         run_my_model   (const MyModel& model, const IrisSlide::InferenceBatch& batch,
                                          IrisSlide::InferenceDone on_inferred) noexcept;

// 2. The trainer. The encoder calls it with the samples and a completion, `trained`. It starts a
//    thread and returns at once, so no encoder thread waits while the model trains.
IrisSlide::Result my_trainer (const IrisSlide::ModelTrainingInfo& info, IrisSlide::ModelTrained trained) noexcept
{
    // `info` is copied into the thread: the struct lasts only for this call.
    try {
        std::thread([info, trained] {
            try {
                auto model = std::make_shared<const MyModel>(train_my_model(info));

                IrisSlide::TrainedModel trained_model;
                trained_model.onnx = to_onnx(*model);   // the model the slide carries
                // The model's inference, which the encoder uses to fit the codebook and pick each cell's
                // entry. It is called on the encoder's threads, several at once, so run_my_model must be safe
                // to call concurrently; it may return first and call `on_inferred` from its own thread.
                trained_model.correct = [model](const IrisSlide::InferenceBatch& batch, IrisSlide::InferenceDone on_inferred) noexcept {
                    return run_my_model(*model, batch, std::move(on_inferred));
                };
                trained_model.batch_tiles = 32;   // the batch your device runs fastest at; 1 suits a CPU
                trained(IrisSlide::Result::success(), std::move(trained_model));   // call it exactly once
            } catch (const std::exception& error) {
                // A failure fails the encode with this message.
                trained(IrisSlide::Result::failure(Iris::Domain::IRIS_SLIDE, IrisSlide::SlideError::ENCODER_FAILED, error.what()), {});
            }
        }).detach();
    } catch (const std::exception& error) {
        // No thread started: refused, so `trained` is never called.
        return IrisSlide::Result::failure(Iris::Domain::IRIS_SLIDE, IrisSlide::SlideError::ENCODER_FAILED, error.what());
    }
    return IrisSlide::Result::success();
}

// 3. The encode: the caller's model in place of the reference model. `desc` is made as in the
//    quick start, and the encoder is started and followed as there.
IrisSlide::Result create_encoder_with_my_model (const IrisSlide::EncoderDesc& desc, IrisSlide::Encoder& encoder)
{
    IrisSlide::EncoderCipher cipher;
    cipher.model    = IrisSlide::EncoderModel::MODEL_CALLER;
    cipher.trainer  = my_trainer;
    cipher.validate = true;   // check the model in ONNX Runtime before it is embedded (an IRIS_SLIDE_ONNX_RUNTIME build)
    return IrisSlide::create_encoder(desc, cipher, encoder);
}
```

**ONNX from C++.** libtorch's C++ API has no ONNX exporter (`torch.onnx.export` is Python's). A C++ trainer either builds the graph with ONNX's own C++ library (Iris Slide's `onnx_model` in `src/IrisSlideModelGraph.cpp` fills ONNX's generated `ModelProto`), trains with ONNX Runtime's training API, which works on ONNX directly, or trains in Python and hands the encoder the exported bytes.

## Validation in ONNX Runtime

A model that loads in your trainer may still fail in a viewer. With `EncoderCipher::validate` (`--validate on`), the encoder runs the trained model through **ONNX Runtime 1.32.0**, a widely deployed runtime pinned so the check is the same on every build, **before** it fits the codebook to it or embeds it:

1. The model must **load**.
2. It must have **one input `tiles` and one output `corrections`**, each **fp16, rank 4, 48 channels**, its other dimensions named or equal to the slide's cells across.
3. It is **run on up to 4 of the samples the codebook is fitted to** as `[1, 48, H, W]`; every correction must be **finite** and of the input's shape.
4. When the model has its inference (`correct`), ORT's corrections must agree with it **within one 8-bit level** (1/255): the graph runs in fp16 and `correct` in your own arithmetic, so they differ by fp16's rounding.

Any failure fails the encode, naming the check: for example *"the slide's model does not run in ONNX Runtime: its input is named "input"; the contract names it "tiles""*.

Validation runs in any build with ONNX Runtime, **`IRIS_SLIDE_ONNX_RUNTIME`**, on by default where Iris Slide is the project built, which adds vcpkg's `onnxruntime` feature: ONNX Runtime's prebuilt library from Microsoft's NuGet package, pinned by SHA-512 (`ports/onnxruntime`). Validation runs the model on ONNX Runtime's CPU provider, the reference, and asking for `validate` in a build without ONNX Runtime is refused by name. The reference model's inference is ONNX Runtime's own CPU run, so validation finds no difference for it; on the test slide ONNX Runtime's run of the fp16 graph agrees with the model's own arithmetic to within 0.000087 (0.02 of an 8-bit level), and the quantized graph's run with ONNX's integer arithmetic exactly. Validation leaves the written slide byte for byte the same.

## Options

| `EncoderCipher` | Command line | Python | Default | |
|---|---|---|---|---|
| `model` | `--model reference\|none` | `model='reference'\|'none'` | `MODEL_REFERENCE` | `MODEL_CALLER` (with `trainer`) is C++'s |
| `precision` | `--precision uint8\|fp16` | `precision='uint8'\|'fp16'` | `MODEL_FP16` | the reference model's arithmetic; `MODEL_UINT8` quantized ([integer inference](#integer-inference)) |
| `codebook_entries` | `--codebook N` | `codebook_entries=N` | 16 | 0 writes the model alone; 2 to 65,536 |
| `codebook_lambda` | `--lambda X` | `codebook_lambda=X` | 10 | finite, at least 0 |
| `samples` | `--samples N` | `samples=N` | 576 | tissue tiles trained on, every one (none held out) |
| `trainer` | | | none | required with `MODEL_CALLER`, refused otherwise; C++ only for now (see below) |
| `validate` | `--validate on\|off` | `validate=True` | off | needs `IRIS_SLIDE_ONNX_RUNTIME=ON` |
| `log_ssim` | `--ssim on\|off` | `ssim=True` | off | the finest layer's SSIM in the log (`decoded_ssim`, `network_ssim`, `codebook_ssim`, `final_ssim`), scored by an SSIM graph in ONNX Runtime; PSNR is always scored; needs `IRIS_SLIDE_ONNX_RUNTIME=ON` (decided 2026-12-11: SSIM cost an encode more than its inference) |

**A trainer from Python** is later work: the encoder calls a model's inference on its worker threads, several at once, for every finest-layer tile, and a Python callable would hold the interpreter lock on each call and serialize the workers. A Python caller trains elsewhere and adds the model to the written slide with `append_cipher` (below).

## Adding a cipher to a slide already written

`append_cipher` (`IrisSlideCipherAppend.hpp`) is the encoder's last step, open to any caller. It appends a model, and optionally a codebook and each tile's indices, to a slide that has no cipher, in place and without a re-encode, so a model trained elsewhere joins a slide this way. The slide must be IFE 1.1 or later. Iris Slide makes no copy, so a caller who wants the slide unchanged copies it first.

The example appends a model and a 16-entry codebook to the finest layer of `copy.iris`, with indices for one of its tiles.

```cpp
#include "IrisSlideCipherAppend.hpp"

namespace constants = Iris::File::constants;   // the Iris File Extension's named values

// onnx: the model's bytes. codebook_bytes: 16 x 48 fp16 values, entry 0 all zeros.
// tile5_indices: tile 5's indices. tiles_in_layer and finest_layer: the slide's.
IrisSlide::Result append_my_cipher (const std::vector<std::uint8_t>& onnx, const std::vector<std::uint8_t>& codebook_bytes,
                                    std::span<const std::uint16_t> tile5_indices, std::uint32_t tiles_in_layer,
                                    std::uint32_t finest_layer)
{
    // The model: the ONNX bytes, under the contract they meet.
    IrisSlide::Cipher::OnnxModel model;
    model.contract   = constants::ModelContracts::MODEL_CONTRACT_RGB_CORRECTIONS;
    model.serialized = Iris::Wrap_weak_buffer_fom_data(onnx.data(), onnx.size());

    // The codebook: 16 patterns of 48 fp16 values, added after the model.
    IrisSlide::Cipher::Codebook codebook;
    codebook.role       = constants::CodebookRoles::CODEBOOK_ROLE_ADDED_AFTER_MODEL;
    codebook.entries    = 16;
    codebook.values     = 48;
    codebook.dtype      = constants::CodebookDtypes::CODEBOOK_FP16;
    codebook.multiplier = 1.F;
    codebook.stored     = Iris::Wrap_weak_buffer_fom_data(codebook_bytes.data(), codebook_bytes.size());

    // The indices: one span per tile of the layer, each holding one index per 4 x 4 cell, row by
    // row, (tile length / 4)^2 of them. A tile left empty stores no stream and reads as entry 0.
    std::vector<std::span<const std::uint16_t>> tile_indices(tiles_in_layer);
    tile_indices[5] = tile5_indices;

    IrisSlide::CipherAppendDesc desc;
    desc.slide        = "copy.iris";                           // changed in place: copy the slide first to keep it
    desc.layers       = {.start = finest_layer, .number = 1};   // the layers the cipher serves
    desc.model        = model;
    desc.codebook     = codebook;
    desc.tile_indices = tile_indices;

    IrisSlide::CipherAppendInfo appended;   // where the cipher was written
    return IrisSlide::append_cipher(desc, appended);
}
```

Each tile's indices are coded by Iris Slide's rANS coder in `lanes` lanes (4 by default) against one table counted over every index. A refusal names the field and leaves the slide as it was, and a slide the Iris File Extension cannot read is refused with its own error. In Python:

```python
import numpy
from Iris import Slide

# One index array per tile of the layer (64 here); an empty array stores no stream for that tile.
tile_indices = [numpy.zeros(0, numpy.uint16)] * 64
tile_indices[5] = tile5_indices   # tile 5: a uint16 array of (tile length / 4)^2 indices, row by row

info = Slide.append_cipher(
    'copy.iris',                    # changed in place: copy the slide first to keep it
    layer_start=3, layer_count=1,   # the layers the cipher serves (layer 0 is the lowest resolution)
    model=onnx_bytes,
    model_contract=Slide.ModelContract.MODEL_CONTRACT_RGB_CORRECTIONS,
    codebook=codebook_bytes,        # 16 patterns x 48 fp16 values, entry 0 all zeros
    codebook_role=Slide.CodebookRole.CODEBOOK_ROLE_ADDED_AFTER_MODEL,
    codebook_entries=16,
    codebook_values=48,
    codebook_dtype=Slide.CodebookDtype.CODEBOOK_FP16,
    codebook_multiplier=1.0,
    tile_indices=tile_indices)
```

The C++ call also takes tiles already coded (`tile_lanes`, `frequencies`, `precision`), the form the encoder hands it. The Python binding takes indices alone, since Python has no rANS coder of Iris Slide's.

## Reading a slide's cipher

**`read_tile` applies the cipher for you.** Where a slide carries a cipher for a layer, `read_tile` returns each tile corrected by its model and each cell's codebook entry, as a viewer adds them, and `TileReadInfo::correction` says `TileCorrection::CIPHER`. Ask for `TileReadDesc::correction = TileCorrection::DECODED` (Python `correction=Slide.TileCorrection.DECODED`) for the tile as its codec decodes it. The model runs in ONNX Runtime, loaded once when the slide opens; ONNX Runtime chooses the device, preferring a GPU where its build has a provider for one and its CPU otherwise. A build without ONNX Runtime (`IRIS_SLIDE_ONNX_RUNTIME=OFF`) returns every tile as decoded and says so, as does a slide whose model ONNX Runtime refuses; `get_cipher`'s `model_refusal` says why. Builds and wheels carry ONNX Runtime's library beside Iris-Slide's, with its license and third-party notices.

```cpp
Iris::Buffer pixels;
IrisSlide::TileReadInfo info;
IrisSlide::read_tile({.slide = slide, .layer = finest, .tile = 5}, pixels, info);   // corrected where the slide has a cipher
bool corrected = info.correction == IrisSlide::TileCorrection::CIPHER;
```

The pieces are also there to read on their own, in `IrisSlideTiles.hpp`:

- `get_cipher({.slide, .layer}, info)` hands back the entry serving a layer: the layers it serves, the model (contract and serialized bytes), the codebook (role, entries, values a cell, type, multiplier, stored values) and the tile streams' format. A slide or layer without one is a success with every field empty.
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
