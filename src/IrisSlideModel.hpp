// Copyright (c) 2026 Aptix Bio
//
/**
 * @file IrisSlideModel.hpp
 * @brief The slide's model, trained by the encoder on the slide's own tiles
 * (NetworkDeterministic_32.2).
 *
 * RTM Encode_19, Encode_20
 *
 * ARCHITECTURE D33 and D35 (decided 2026-12-02): the encoder trains the model a viewer adds to
 * each decoded tile, in C++, to a recipe first trained and measured in PyTorch, whose held-out gain
 * this trainer reproduces (tests/model_test.cpp). The model reads each 4 x 4
 * cell of a decoded RGB tile through 203 inputs (the 8 x 8 patch at offset -2, zero beyond the tile,
 * less the cell's mean, times CELL_FEATURE_SCALE; the mean; 8 zeros), has 32 hidden units with ReLU,
 * and writes 48 corrections, the cell's 16 pixels' RGB in row order, which divided by
 * CELL_FEATURE_SCALE are added to the decoded cell in 0..1. It trains with Adam on a cosine rate
 * from 2e-3 to 1e-5 over 3,000 steps of 8,192 cells drawn from the training tiles, the loss the mean
 * squared error in 8-bit units, then is quantized as it ships (int8 weights by output column with
 * fp16 scales, fp16 biases) and folded into the graph a viewer runs: Conv 3 x 3 over 48-channel
 * cells (48 to 32, padding 1), ReLU, Conv 1 x 1 (32 to 48).
 *
 * The trained weights are bit-identical on every platform and for any thread count, a property of
 * this CPU path (D40; the requirement across machines is the forward pass): this file is compiled
 * without fused multiply-add (CMakeLists.txt), every sum runs in a fixed order, a batch is summed
 * over fixed chunks added in chunk order, the random numbers, normal draws and cosine are this
 * file's own, since a platform library's may differ in its last bits, and fp16 rounding is IFE's
 * float_to_half, integer arithmetic with ties to even (IFE_Bytes.hpp).
 *
 * The Iris Slide Encoder is licensed under the MIT software license.
 */
#ifndef IrisSlideModel_hpp
#define IrisSlideModel_hpp
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

#include "IrisSlideCell.hpp"       // CELL_SIDE, CHANNELS, OUTPUTS and a tile's cells, which the reader shares
#include "IrisSlideFidelity.hpp"   // Fidelity::PEAK, an 8-bit value's range
#include "IFE_Bytes.hpp"   // Iris::File::float_to_half and half_to_float: binary16, ties to even, plain integer arithmetic
#include "IrisAsync.hpp"

namespace IrisSlide::Model {

constexpr float         EIGHT_BIT          = static_cast<float>(Fidelity::PEAK);   ///< an 8-bit value's range, as a correction scales
constexpr std::uint32_t PATCH_SIDE         = 8;                         ///< the patch a cell reads, from 2 pixels before it
constexpr std::uint32_t PATCH_MARGIN       = (PATCH_SIDE - CELL_SIDE) / 2;   ///< 2 pixels of the patch on each side of its cell
constexpr std::uint32_t CONV_SIDE          = 3;                         ///< the folded first convolution's kernel, 3 x 3 cells
constexpr std::uint32_t PATCH_INPUTS       = PATCH_SIDE * PATCH_SIDE * CHANNELS;   ///< 192
constexpr std::uint32_t POSITION_INPUTS    = 8;                         ///< zero in the portable form
constexpr std::uint32_t INPUTS             = PATCH_INPUTS + CHANNELS + POSITION_INPUTS;   ///< 203: the patch, the cell's mean and its position
constexpr std::uint32_t HIDDEN             = 32;
// RTM Encode_33
/// The most a pixel's tissue weight is, an opaque black pixel's: one byte's range.
constexpr std::uint32_t TISSUE_WEIGHT_MAX = 255U;
/// A pixel's tissue weight (TissueWeighted_47.7, decided 2026-12-13): its opacity as the viewer draws the slide, white
/// made transparent (alpha = 1 - min(r, g, b)), here in integer steps, TISSUE_WEIGHT_MAX - min(r, g, b): 0 for white
/// glass, TISSUE_WEIGHT_MAX for black. The trainer weighs each pixel's error by it (times TISSUE_WEIGHT_SCALE), and the
/// encode's log scores PSNR weighted by it. A parent build's device computes the same.
constexpr std::uint32_t tissue_weight (std::uint8_t r, std::uint8_t g, std::uint8_t b) noexcept
{
    return TISSUE_WEIGHT_MAX - std::min({r, g, b});
}
constexpr float TISSUE_WEIGHT_SCALE = 1.0F / static_cast<float>(TISSUE_WEIGHT_MAX);
constexpr float         CELL_FEATURE_SCALE = 4.0F;                      ///< the patch inputs' scale, and the outputs' divisor
/// The chunks a batch's gradient is summed over, each in sample order, then added in chunk order:
/// fixed, so the thread count never changes a sum.
constexpr std::uint32_t BATCH_CHUNKS       = 64;

/// The model's parameters: `first[i * HIDDEN + j]` from input i to hidden unit j, `second[j *
/// OUTPUTS + k]` from hidden unit j to output k.
struct Weights {
    std::array<float, INPUTS * HIDDEN>  first {};
    std::array<float, HIDDEN>           first_bias {};
    std::array<float, HIDDEN * OUTPUTS> second {};
    std::array<float, OUTPUTS>          second_bias {};
};

/// A tile the model is trained or scored on: its decoded RGB8, as a viewer decodes it, and the
/// source's, each tile_bytes(tile length) in row order.
struct TrainingTile {
    std::span<const std::uint8_t> decoded;
    std::span<const std::uint8_t> source;
};

/// The trainer's recipe, at 32 hidden units: Adam on a cosine schedule, each step's batch every cell of `tiles` whole
/// training tiles (TileBatched_45.17, decided 2026-12-11, in place of 8,192 cells drawn at random).
struct Recipe {
    std::uint32_t steps    = 3000;
    std::uint32_t tiles    = 2;        ///< a step's batch: every cell of this many training tiles, [tiles, 48, cells, cells]
    float         rate     = 2e-3F;    ///< the cosine schedule's peak
    float         floor    = 1e-5F;    ///< added to the schedule at every step
    float         beta1    = 0.9F;
    float         beta2    = 0.999F;
    float         epsilon  = 1e-8F;
    std::uint64_t seed     = 0;
};

struct TrainDesc {
    std::span<const TrainingTile> train;      ///< the tiles trained on; at least one
    std::span<const TrainingTile> held_out;   ///< the tiles scored on; may be none
    std::uint32_t                 tile_length = 256;   ///< every tile's edge in pixels, a multiple of CELL_SIDE
    Recipe                        recipe {};
    std::uint32_t                 threads = 1;   ///< workers; the weights do not depend on it
};

/// The trained model, quantized as it ships, and its score on the held-out tiles: PSNR against
/// the source in dB, decoded and corrected (0 with none held out).
struct TrainResult {
    Weights weights {};
    double  decoded_psnr = 0.0;
    double  model_psnr = 0.0;
};

/// The 203 inputs of each of a tile's cells, `features[cell * INPUTS + i]`, cells row-major. @p decoded
/// is tile_bytes(@p tile_length) of RGB8; @p features holds cells_of(@p tile_length) * INPUTS. Throws
/// std::invalid_argument for a tile length that is not a positive multiple of CELL_SIDE or spans of
/// other sizes.
void cell_features (std::span<const std::uint8_t> decoded, std::uint32_t tile_length, std::span<float> features);

/// Trains to @p desc.recipe and quantizes. Throws std::invalid_argument for no training tiles, a tile
/// length that is not a positive multiple of CELL_SIDE, a tile of other than its bytes, a batch of 0 or
/// a recipe whose rates or betas are not finite and positive.
TrainResult train (const TrainDesc& desc);

// MARK: - The recipe's pieces: each step's samples, its rate and the score, so any trainer of the
// reference model can train to one recipe on the same samples

/// Refuses @p desc as train() does, naming the value.
void check_train (const TrainDesc& desc);
/// The weights training starts from: Kaiming normal for the hidden layer, zero for the output layer.
Weights initial_weights (std::uint64_t seed) noexcept;
/// The training tile in slot @p slot of step @p step's batch (TileBatched_45.17): a seeded draw, so the batches are the
/// same on every machine and for any thread count.
std::size_t tile_of (const TrainDesc& desc, std::uint32_t step, std::uint32_t slot) noexcept;
/// dL/dy for each correction y of a cell per unit of its error (decoded + y / CELL_FEATURE_SCALE -
/// source, in 0..1): the loss is the batch's mean of 255^2 times each cell's mean squared error.
float loss_scale (const TrainDesc& desc) noexcept;
/// Adam's running powers of beta1 and beta2, from 1 before the first step.
struct AdamPowers {
    double beta1 = 1.0;
    double beta2 = 1.0;
};
/// One Adam step's scalars at the recipe's cosine rate: a parameter moves by step_size * m / (sqrt(v)
/// / root_correction2 + epsilon). Advances @p powers.
struct AdamStep {
    float step_size        = 0.F;
    float root_correction2 = 0.F;
};
AdamStep adam_step (const Recipe& recipe, std::uint32_t step, AdamPowers& powers) noexcept;
/// @p weights, quantized as they ship, scored on @p desc's held-out tiles.
TrainResult scored (const TrainDesc& desc, const Weights& weights);

// RTM Encode_19, Encode_29 (DeviceTrainer_45.28)
/// What every step of the recipe reads, made once from a TrainDesc, the same for the CPU trainer and a device's: the
/// training tiles as tensors (to_tensor), decoded and source, [T, 48, cells, cells] float32 one tile after another;
/// each step's tiles, recipe.tiles a step (tile_of), so step s's batch is [recipe.tiles, 48, cells, cells]; each step's
/// Adam scalars (adam_step); the loss's scale (loss_scale); and the weights the first step starts from.
struct TrainingPlan {
    std::vector<float>         decoded, source;
    std::vector<std::uint32_t> step_tiles;
    std::vector<AdamStep>      adam;
    float                      loss_scale = 0.F;
    Weights                    start {};
};
/// @p desc's plan, from initial_weights(recipe.seed); refuses @p desc as train() does.
TrainingPlan training_plan (const TrainDesc& desc);
/// @p desc's steps alone, as training_plan's but with no tensors: what a device that takes the tiles as RGB8 needs.
TrainingPlan training_schedule (const TrainDesc& desc);
/// Trained @p weights quantized as they ship and scored on @p desc's held-out tiles: how every trainer of the reference
/// model ends, the CPU's and a device's.
TrainResult finished (const TrainDesc& desc, Weights weights);

/// @p weights quantized in place as they ship: each output column's weights to the int8 levels of
/// an fp16 scale (the column's largest magnitude / 127), each bias to fp16.
void quantize (Weights& weights) noexcept;

/// The tile @p decoded, of edge @p tile_length, corrected by @p weights: each value decoded / 255 plus
/// its correction, clamped to 0..1, times 255, into @p corrected (tile_bytes floats in row order). As
/// the viewer adds it, before its slot format.
void correct_tile (const Weights& weights, std::span<const std::uint8_t> decoded, std::uint32_t tile_length, std::span<float> corrected);

/// The viewer's graph of a model: Conv 3 x 3 (48 to HIDDEN, padding 1), ReLU, Conv 1 x 1 (HIDDEN to
/// 48), over a tile of any length as 48-channel cells, channel (r * 4 + c) * 3 + ch of a cell's pixel (r, c), values
/// decoded / 255; its output is each value's correction in 0..1.
struct ConvGraph {
    std::array<float, HIDDEN * OUTPUTS * 9>  first {};        ///< [HIDDEN][48][3][3]
    std::array<float, HIDDEN>                first_bias {};
    std::array<float, OUTPUTS * HIDDEN>      second {};       ///< [48][HIDDEN][1][1]
    std::array<float, OUTPUTS>               second_bias {};
};

/// @p weights folded into the graph: the patch, its mean and the scale into the 3 x 3 convolution's
/// weights, the divisor into the 1 x 1's. Exact up to rounding.
ConvGraph fold (const Weights& weights) noexcept;

/// The graph as an ONNX model (IR 10, opset 21, ONNX's own ModelProto; OnnxThroughOnnx_45.20): input `tiles` and output `corrections`, each
/// [N, 48, H, W] fp16, H and W the tile's edge in cells, so one model serves any tile length; its
/// weights fp16; the model contract RGB_CORRECTIONS.
std::vector<std::uint8_t> onnx_model (const ConvGraph& graph);

// MARK: - Integer inference (D41)
// RTM Encode_20

/// The folded graph quantized to D41's integer profile, inside MODEL_CONTRACT_RGB_CORRECTIONS's
/// binary16 tensors: QuantizeLinear of the tiles to their uint8 values at scale 1/255, QLinearConv,
/// ReLU as the uint8 hidden layer's clamp, QLinearConv to the output's levels -128 to 127 (uint8 at
/// OUTPUT_ZERO_POINT), DequantizeLinear to the binary16 corrections. Every zero point but the output's is 0, and every scale a power of two times the one before it, named
/// here by its exponent: a weight's scale is 2^exponent, the hidden layer's 1/255 x 2^hidden_exponent
/// and the output's 1/255 x 2^output_exponent, so each layer requantizes its int32 sum by a rounding
/// shift, hidden_shift() and output_shift(), and every sum stays below SUM_BOUND.
struct QuantizedGraph {
    std::array<std::int8_t, HIDDEN * OUTPUTS * CONV_SIDE * CONV_SIDE> first {};   ///< [HIDDEN][48][3][3]
    std::array<std::int32_t, HIDDEN>  first_bias {};       ///< at scale 1/255 x 2^first_exponent
    std::array<std::int32_t, HIDDEN>  first_exponent {};   ///< each hidden unit's weight scale, 2^exponent
    std::int32_t                      hidden_exponent = 0;
    std::array<std::int8_t, OUTPUTS * HIDDEN> second {};   ///< [48][HIDDEN][1][1]
    std::array<std::int32_t, OUTPUTS> second_bias {};      ///< at the hidden scale x 2^second_exponent
    std::array<std::int32_t, OUTPUTS> second_exponent {};
    std::int32_t                      output_exponent = 0;
};

/// The output layer's zero point: its levels -128 to 127 are stored as uint8 at 128, since ONNX
/// Runtime's CPU QLinearConv pairs a uint8 input, the hidden layer, with a uint8 output alone (ONNX
/// Runtime 1.32.0 refused uint8 in and int8 out, 2026-12-06). The values are int8's either way.
constexpr std::uint8_t OUTPUT_ZERO_POINT = 128;

/// The hidden layer's uint8 levels, 0 to HIDDEN_LEVEL_MAX: its clamp at 0 is the ReLU.
constexpr std::int32_t HIDDEN_LEVEL_MAX = 255;
/// The int8 levels a weight takes, -WEIGHT_LEVEL to WEIGHT_LEVEL, symmetric so zero is a level.
constexpr std::int32_t WEIGHT_LEVEL = 127;
/// The weights' zero point in the ONNX graph: each level is stored as uint8 at 128 (decided
/// 2026-12-06). With int8 weights, ONNX Runtime's uint8 x int8 kernel on an x86 CPU with AVX2 and no
/// VNNI multiplies with VPMADDUBSW, which sums two products into a saturating int16, so two inputs at
/// 255 times weights near 127 saturate it (a Ryzen 7 5800X read the quantized graph 14 levels off,
/// 2026-12-06); its uint8 x uint8 kernel widens to int16 before it multiplies and does not saturate.
/// Weights on 7 bits avoid it too, as ONNX Runtime's reduce_range does, and cost the model 0.59 dB on
/// the decode goldens' source and its gain over the decode on the tests' tissue. The values are the
/// same either way, so the integer inference is unchanged.
constexpr std::uint8_t WEIGHT_ZERO_POINT = 128;
/// The output's levels, OUTPUT_LEVEL_MIN to OUTPUT_LEVEL_MAX, int8's range.
constexpr std::int32_t OUTPUT_LEVEL_MIN = -128;
constexpr std::int32_t OUTPUT_LEVEL_MAX = 127;
/// The largest requantization shift D41 allows, 2^0 to 2^-31.
constexpr std::int32_t MAX_SHIFT = 31;

/// The int32 sums D41 allows: below 2^24, so a runtime that converts a sum to float32 loses nothing.
constexpr std::int64_t SUM_BOUND = std::int64_t{1} << 24;
/// The input's scale, 1/255 in float32: a uint8 value u stands for u / 255.
constexpr float INPUT_SCALE = 1.0F / EIGHT_BIT;

/// The output's dequantization scale as the graph stores it, binary16, so `corrections` is
/// binary16 as MODEL_CONTRACT_RGB_CORRECTIONS has it: 1/255 x 2^output_exponent, rounded.
inline float dequantization_scale (const QuantizedGraph& g) noexcept
{
    return Iris::File::half_to_float(Iris::File::float_to_half(std::ldexp(INPUT_SCALE, g.output_exponent)));
}

/// Hidden unit @p j's requantization: x_scale x w_scale / y_scale = 2^-hidden_shift.
constexpr std::int32_t hidden_shift (const QuantizedGraph& g, std::uint32_t j) noexcept { return g.hidden_exponent - g.first_exponent[j]; }
/// Output @p k's requantization: x_scale x w_scale / y_scale = 2^-output_shift.
constexpr std::int32_t output_shift (const QuantizedGraph& g, std::uint32_t k) noexcept
{
    return g.output_exponent - g.hidden_exponent - g.second_exponent[k];
}

/// @p graph quantized to D41's profile, its hidden and output scales the smallest powers of two that
/// hold the largest hidden value and correction @p graph gives on @p calibration (each tile_bytes(@p
/// tile_length) of decoded RGB8), each weight's the smallest that holds its output's largest weight
/// on int8's levels -127 to 127, the calibration's tiles shared by @p threads workers, the same scales for any count.
/// Throws std::invalid_argument naming the output whose sum could reach SUM_BOUND, or for no calibration tile.
QuantizedGraph quantize (const ConvGraph& graph, std::span<const std::span<const std::uint8_t>> calibration, std::uint32_t tile_length,
                         std::uint32_t threads = 1);

/// @p graph as an ONNX model (IR 10, opset 21) under MODEL_CONTRACT_RGB_CORRECTIONS as IFE 1.1 states
/// it: input `tiles` [N, 48, H, W] binary16, QuantizeLinear at 1/255 to uint8, QLinearConv,
/// QLinearConv, DequantizeLinear to output `corrections` [N, 48, H, W] binary16.
std::vector<std::uint8_t> onnx_model (const QuantizedGraph& graph);

/// SplitMix64 of @p key: a counter-based generator, the model's initialization and the codebook's
/// seeding drawing from it, so both are plain integer arithmetic and the same on every platform.
constexpr std::uint64_t mix (std::uint64_t key) noexcept
{
    key += 0x9E3779B97F4A7C15ULL;   // SplitMix64's increment and multipliers (Steele, Lea and Flood 2014)
    key = (key ^ (key >> 30U)) * 0xBF58476D1CE4E5B9ULL;
    key = (key ^ (key >> 27U)) * 0x94D049BB133111EBULL;
    return key ^ (key >> 31U);
}

/// A double uniform in [0, 1) from the top bits of @p bits, as many as a double's significand holds.
constexpr double uniform_of (std::uint64_t bits) noexcept
{
    constexpr int SIGNIFICAND = std::numeric_limits<double>::digits;   // 53
    constexpr int UNUSED = std::numeric_limits<std::uint64_t>::digits - SIGNIFICAND;
    return static_cast<double>(bits >> UNUSED) / static_cast<double>(std::uint64_t{1} << SIGNIFICAND);
}

/// Waits on every fence in @p fences, whatever the outcome of each; the first outcome other than
/// COMPLETE, in their order, or COMPLETE when every task ran.
inline Iris::Async::Fence::Outcome first_unfinished (std::span<const Iris::Async::Fence> fences) noexcept
{
    Iris::Async::Fence::Outcome first = Iris::Async::Fence::Outcome::COMPLETE;
    for (const Iris::Async::Fence& fence : fences) {
        const Iris::Async::Fence::Outcome outcome = fence.wait();
        if (first == Iris::Async::Fence::Outcome::COMPLETE) first = outcome;
    }
    return first;
}

/// A fit's workers: the calling thread and a pool of helpers, started once for a training run or a
/// codebook fit and reused by each of its passes, whose workers claim chunks of one job between them.
/// The pool is Iris-Headers' Iris::Async::Pool, the fit's own: the fit itself runs as a task of the
/// encoder's pool, and a task may not wait on the pool that runs it, while each pass waits for its
/// chunks.
class Workers {
public:
    /// @p threads in all, the calling thread among them; at least one.
    explicit Workers (std::uint32_t threads) :
    _helpers (std::max(threads, 1U) - 1),
    _pool    (_helpers == 0 ? nullptr : std::make_unique<Iris::Async::Pool>(_helpers))
    {}

    /// Runs @p work on the calling thread and on every helper, and returns once each has finished.
    /// Throws std::runtime_error naming the outcome for a helper's share the pool did not run, after
    /// every share has finished.
    template <class Work>
        requires std::is_nothrow_invocable_v<const Work&>
    void run (const Work& work) const
    {
        // Each share issued refers to `work`, which lives in the caller's frame, so `joined` waits on
        // every one before run returns or unwinds, an issue that throws included.
        Joined joined;
        joined.fences.reserve(_helpers);
        for (std::uint32_t helper = 0; helper < _helpers; ++helper)
            joined.fences.push_back(_pool->issue_task_with_fence([&work]() noexcept { work(); }));
        work();
        const Iris::Async::Fence::Outcome outcome = first_unfinished(joined.fences);
        if (outcome != Iris::Async::Fence::Outcome::COMPLETE)
            throw std::runtime_error("a fit helper's share ended with outcome " + std::to_string(static_cast<int>(outcome)) +
                                     "; it was not run");
    }

private:
    /// The fences of the shares one run issued, each waited on when it ends (RAII join).
    struct Joined {
        std::vector<Iris::Async::Fence> fences;

        Joined () = default;
        Joined (const Joined&) = delete;
        Joined& operator= (const Joined&) = delete;
        ~Joined () { (void)first_unfinished(fences); }
    };

    std::uint32_t                      _helpers;
    std::unique_ptr<Iris::Async::Pool> _pool;   // none for one thread
};

} // namespace IrisSlide::Model
#endif /* IrisSlideModel_hpp */
