/**
 * @file IrisSlideModel.cpp
 * @brief The slide's model, trained by the encoder on the slide's own tiles
 * (NetworkDeterministic_32.2).
 *
 * RTM Encode_19, Encode_20
 *
 * Compiled without fused multiply-add (CMakeLists.txt): every product is rounded before it is added,
 * on every compiler and CPU, so the weights are the same bits everywhere. Loops that sum keep their
 * order; the compiler may vectorise across the units summed into, never within one sum.
 *
 * The Iris Slide Encoder is licensed under the MIT software license.
 */
#include "IrisSlideModel.hpp"
#include "IrisSlideFidelity.hpp"
#include "IrisSlideOnnxGraph.hpp"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

namespace IrisSlide::Model {
namespace {


// MARK: - Arithmetic of Iris-Slide's own, the same on every platform

/// Value @p counter of stream @p stream from @p seed.
constexpr std::uint64_t random_of (std::uint64_t seed, std::uint64_t stream, std::uint64_t counter) noexcept
{
    return mix(mix(seed ^ mix(stream)) ^ counter);
}
/// A standard normal draw by Irwin-Hall: IRWIN_HALL_TERMS uniforms summed, less their mean, whose
/// variance is then 1. Close enough for an initialisation, and plain arithmetic, so the same everywhere.
double normal_of (std::uint64_t seed, std::uint64_t stream, std::uint64_t counter) noexcept
{
    constexpr std::uint64_t IRWIN_HALL_TERMS = 12;   // twelve uniforms of variance 1/12 each
    double sum = 0.0;
    for (std::uint64_t at = 0; at < IRWIN_HALL_TERMS; ++at)
        sum += uniform_of(random_of(seed, stream, counter * IRWIN_HALL_TERMS + at));
    return sum - static_cast<double>(IRWIN_HALL_TERMS) / 2.0;
}
/// cos(pi * t) for t in [0, 1], as 1 - 2 sin^2(pi t / 2) with sin's Taylor series to x^17 (error
/// below 1e-12 on [0, pi / 2]): plain double arithmetic, so the same everywhere.
double cos_pi (double t) noexcept
{
    constexpr double PI = 3.14159265358979323846;
    constexpr int SINE_TERMS = 8;   // the terms after x, to x^(2 x 8 + 1)
    const double x = PI * t / 2.0;
    const double x2 = x * x;
    double term = x, sine = x;
    for (int n = 1; n <= SINE_TERMS; ++n) {
        term = -term * x2 / static_cast<double>((2 * n) * (2 * n + 1));
        sine = sine + term;
    }
    return 1.0 - 2.0 * sine * sine;
}

// MARK: - The model's arithmetic

/// The 203 inputs of cell @p cell of a tile, from its [48, cells, cells] tensor @p tensor (to_tensor): the 8 x 8
/// patch from 2 pixels before the cell, zero beyond the tile, less the cell's mean and scaled, then the cell's mean
/// and its position. Read from the tensor the model runs on, so training and inference take one layout
/// (TileBatched_45.17); each value is the byte / 255, as it was read from the tile's bytes before.
void features_of (std::span<const float> tensor, std::uint32_t cells, std::uint32_t cell, float* out) noexcept
{
    const std::uint32_t length = cells * CELL_SIDE, row = cell / cells, column = cell % cells;
    const auto value = [&tensor, cells](std::size_t y, std::size_t x, std::uint32_t ch) {
        const std::size_t channel = ((y % CELL_SIDE) * CELL_SIDE + x % CELL_SIDE) * CHANNELS + ch;
        return tensor[(channel * cells + y / CELL_SIDE) * cells + x / CELL_SIDE];
    };
    std::array<float, CHANNELS> mean {};
    for (std::uint32_t ch = 0; ch < CHANNELS; ++ch) {
        float sum = 0.0F;
        for (std::uint32_t r = 0; r < CELL_SIDE; ++r)
            for (std::uint32_t c = 0; c < CELL_SIDE; ++c) sum += value(std::size_t{row} * CELL_SIDE + r, std::size_t{column} * CELL_SIDE + c, ch);
        mean[ch] = sum / static_cast<float>(CELL_PIXELS);
    }
    for (std::uint32_t R = 0; R < PATCH_SIDE; ++R) {
        const std::int64_t y = std::int64_t{row} * CELL_SIDE - PATCH_MARGIN + R;
        for (std::uint32_t C = 0; C < PATCH_SIDE; ++C) {
            const std::int64_t x = std::int64_t{column} * CELL_SIDE - PATCH_MARGIN + C;
            const bool inside = y >= 0 && y < length && x >= 0 && x < length;
            for (std::uint32_t ch = 0; ch < CHANNELS; ++ch) {
                const float v = inside ? value(static_cast<std::size_t>(y), static_cast<std::size_t>(x), ch) : 0.0F;
                out[(R * PATCH_SIDE + C) * CHANNELS + ch] = (v - mean[ch]) * CELL_FEATURE_SCALE;
            }
        }
    }
    for (std::uint32_t ch = 0; ch < CHANNELS; ++ch) out[PATCH_INPUTS + ch] = mean[ch];
    for (std::uint32_t at = 0; at < POSITION_INPUTS; ++at) out[PATCH_INPUTS + CHANNELS + at] = 0.0F;
}
/// Cell @p cell's 48 values of a tile's tensor @p tensor, in the model's output order: channel k of the cell.
void cell_values (std::span<const float> tensor, std::uint32_t cells, std::uint32_t cell, float* out) noexcept
{
    const std::size_t plane = std::size_t{cells} * cells;
    for (std::uint32_t k = 0; k < OUTPUTS; ++k) out[k] = tensor[k * plane + cell];
}
/// @p tile as its tensor, a new vector of tile_bytes(length) floats.
std::vector<float> tensor_of (std::span<const std::uint8_t> tile, std::uint32_t length)
{
    std::vector<float> tensor(tile_bytes(length));
    to_tensor(tile, length, tensor);
    return tensor;
}
/// The hidden units (after ReLU) and the outputs of @p input.
void forward (const Weights& w, const float* input, float* hidden, float* output) noexcept
{
    for (std::uint32_t j = 0; j < HIDDEN; ++j) hidden[j] = w.first_bias[j];
    for (std::uint32_t i = 0; i < INPUTS; ++i) {
        const float x = input[i];
        const float* row = &w.first[std::size_t{i} * HIDDEN];
        for (std::uint32_t j = 0; j < HIDDEN; ++j) hidden[j] += x * row[j];
    }
    for (std::uint32_t j = 0; j < HIDDEN; ++j) hidden[j] = std::max(hidden[j], 0.0F);
    for (std::uint32_t k = 0; k < OUTPUTS; ++k) output[k] = w.second_bias[k];
    for (std::uint32_t j = 0; j < HIDDEN; ++j) {
        const float h = hidden[j];
        const float* row = &w.second[std::size_t{j} * OUTPUTS];
        for (std::uint32_t k = 0; k < OUTPUTS; ++k) output[k] += h * row[k];
    }
}

/// Each array of @p a beside the same array of @p b.
template <std::invocable<std::span<float>, std::span<const float>> Each>
void each_pair (Weights& a, const Weights& b, Each&& each)
{
    each(std::span<float>(a.first), std::span<const float>(b.first));
    each(std::span<float>(a.first_bias), std::span<const float>(b.first_bias));
    each(std::span<float>(a.second), std::span<const float>(b.second));
    each(std::span<float>(a.second_bias), std::span<const float>(b.second_bias));
}

void check_length (std::uint32_t length)
{
    if (length == 0 || length % CELL_SIDE != 0)
        throw std::invalid_argument("a tile length of " + std::to_string(length) + " pixels, which 4 x 4 cells do not divide");
}

} // namespace

void check_train (const TrainDesc& desc)
{
    if (desc.train.empty()) throw std::invalid_argument("the model has no tiles to train on");
    check_length(desc.tile_length);
    const std::size_t bytes = tile_bytes(desc.tile_length);
    const auto check_tile = [bytes](const TrainingTile& tile, std::string_view set) {
        if (tile.decoded.size() != bytes || tile.source.size() != bytes)
            throw std::invalid_argument(std::string("a ") + std::string(set) + " tile of " + std::to_string(tile.decoded.size()) + " decoded and " +
                                        std::to_string(tile.source.size()) + " source bytes; " + std::to_string(bytes) + " each");
    };
    for (const auto& tile : desc.train) check_tile(tile, "training");
    for (const auto& tile : desc.held_out) check_tile(tile, "held-out");
    const Recipe& r = desc.recipe;
    if (r.tiles == 0) throw std::invalid_argument("a batch of 0 tiles");
    const auto positive = [](float v) { return std::isfinite(v) && v > 0.0F; };
    if (!positive(r.rate) || !std::isfinite(r.floor) || r.floor < 0.0F || !positive(r.beta1) || r.beta1 >= 1.0F || !positive(r.beta2) ||
        r.beta2 >= 1.0F || !positive(r.epsilon))
        throw std::invalid_argument("a recipe whose rates, betas or epsilon are not finite and in range");
}

Weights initial_weights (std::uint64_t seed) noexcept
{
    // Kaiming normal for the hidden layer, from its fan-in; the output layer starts at zero, so the
    // model starts as no correction at all.
    Weights w {};
    const float spread = std::sqrt(2.0F / static_cast<float>(INPUTS));
    for (std::size_t at = 0; at < w.first.size(); ++at) w.first[at] = static_cast<float>(normal_of(seed, 0, at)) * spread;
    return w;
}

std::size_t tile_of (const TrainDesc& desc, std::uint32_t step, std::uint32_t slot) noexcept
{
    return static_cast<std::size_t>(random_of(desc.recipe.seed, 1, std::uint64_t{step} * desc.recipe.tiles + slot) % desc.train.size());
}

float loss_scale (const TrainDesc& desc) noexcept
{
    // dL/dy for a correction y: the loss is the batch's mean over its cells of 255^2 times the mean
    // of the 48 squared differences, and y reaches the output divided by CELL_FEATURE_SCALE.
    const auto cells = static_cast<float>(std::uint64_t{desc.recipe.tiles} * cells_of(desc.tile_length));
    return 2.0F * EIGHT_BIT * EIGHT_BIT / (static_cast<float>(OUTPUTS) * cells * CELL_FEATURE_SCALE);
}

AdamStep adam_step (const Recipe& recipe, std::uint32_t step, AdamPowers& powers) noexcept
{
    const double t = static_cast<double>(step) / static_cast<double>(recipe.steps);
    const auto rate = static_cast<float>(static_cast<double>(recipe.rate) * 0.5 * (1.0 + cos_pi(t)) + static_cast<double>(recipe.floor));
    powers.beta1 *= static_cast<double>(recipe.beta1);
    powers.beta2 *= static_cast<double>(recipe.beta2);
    const auto correction1 = static_cast<float>(1.0 - powers.beta1);
    return {.step_size = rate / correction1, .root_correction2 = std::sqrt(static_cast<float>(1.0 - powers.beta2))};
}

namespace {
/// The training tiles as tensors, decoded and source, each tile's tile_bytes(length) floats one after another: made
/// once, so a step's batch of N tiles is N tensors already made, [N, 48, cells, cells].
struct TrainingTensors {
    std::vector<float> decoded, source;
};

/// One chunk's gradient: the cells [first, last) of step @p step's batch, every cell of its tiles in tile and cell
/// order, summed in order.
void chunk_gradient (const TrainDesc& desc, const TrainingTensors& tensors, const Weights& w, std::uint32_t step, std::uint32_t first,
                     std::uint32_t last, Weights& gradient) noexcept
{
    const std::uint32_t length = desc.tile_length, tile_cells = cells_of(length), cells = cells_across(length);
    const std::size_t bytes = tile_bytes(length);
    const float scale = loss_scale(desc);
    std::array<float, INPUTS> input {};
    std::array<float, HIDDEN> hidden {};
    std::array<float, OUTPUTS> output {}, decoded {}, source {}, d_output {};
    std::array<float, HIDDEN> d_hidden {};
    gradient = Weights {};
    for (std::uint32_t sample = first; sample < last; ++sample) {
        const std::size_t tile = tile_of(desc, step, sample / tile_cells);
        const std::uint32_t cell = sample % tile_cells;
        const auto decoded_tensor = std::span<const float>(tensors.decoded).subspan(tile * bytes, bytes);
        features_of(decoded_tensor, cells, cell, input.data());
        cell_values(decoded_tensor, cells, cell, decoded.data());
        cell_values(std::span<const float>(tensors.source).subspan(tile * bytes, bytes), cells, cell, source.data());
        forward(w, input.data(), hidden.data(), output.data());
        for (std::uint32_t k = 0; k < OUTPUTS; ++k) d_output[k] = scale * (decoded[k] + output[k] / CELL_FEATURE_SCALE - source[k]);
        for (std::uint32_t k = 0; k < OUTPUTS; ++k) gradient.second_bias[k] += d_output[k];
        for (std::uint32_t j = 0; j < HIDDEN; ++j) {
            float* row = &gradient.second[std::size_t{j} * OUTPUTS];
            for (std::uint32_t k = 0; k < OUTPUTS; ++k) row[k] += hidden[j] * d_output[k];
        }
        d_hidden.fill(0.0F);
        for (std::uint32_t k = 0; k < OUTPUTS; ++k) {
            const float g = d_output[k];
            for (std::uint32_t j = 0; j < HIDDEN; ++j) d_hidden[j] += w.second[std::size_t{j} * OUTPUTS + k] * g;
        }
        for (std::uint32_t j = 0; j < HIDDEN; ++j) {
            if (hidden[j] <= 0.0F) d_hidden[j] = 0.0F;
            gradient.first_bias[j] += d_hidden[j];
        }
        for (std::uint32_t i = 0; i < INPUTS; ++i) {
            const float x = input[i];
            float* row = &gradient.first[std::size_t{i} * HIDDEN];
            for (std::uint32_t j = 0; j < HIDDEN; ++j) row[j] += x * d_hidden[j];
        }
    }
}

/// The error terms of @p corrected (8-bit units, rounded as a viewer rounds) against @p source,
/// summed in order, for the encode's one PSNR routine, Fidelity::psnr.
Fidelity::Score error_of (std::span<const float> corrected, std::span<const std::uint8_t> source) noexcept
{
    Fidelity::Score score {.values = source.size()};
    for (std::size_t at = 0; at < source.size(); ++at) {
        const double d = std::nearbyint(static_cast<double>(corrected[at])) - static_cast<double>(source[at]);
        score.squared_error += d * d;
    }
    return score;
}

// The model's graphs, written as ONNX's own ModelProto (IrisSlideOnnxGraph.hpp, OnnxThroughOnnx_45.20).

/// The contract's tensor, binary16 [N, 48, H, W]: the batch and the tile's edge in cells named, so one model serves any
/// batch and any tile length; the channels fixed.
void contract_tensor (onnx::ValueInfoProto& value, std::string_view name)
{
    OnnxGraph::tensor(value, name, onnx::TensorProto::FLOAT16, {{.name = "N"}, {.size = OUTPUTS}, {.name = "H"}, {.name = "W"}});
}

/// @p values as binary16, little-endian, as IFE stores it, for a binary16 initializer.
std::vector<std::uint8_t> halves_of (std::span<const float> values)
{
    std::vector<std::uint8_t> halves(values.size() * sizeof(std::uint16_t));
    for (std::size_t at = 0; at < values.size(); ++at) Iris::File::store_f16(&halves[at * sizeof(std::uint16_t)], values[at]);
    return halves;
}

/// A Conv node from @p input through @p weight and @p bias to @p output, a square kernel and padding.
void conv (onnx::GraphProto& graph, std::string_view input, std::string_view weight, std::string_view bias, std::string_view output,
           std::int64_t kernel, std::int64_t pad)
{
    onnx::NodeProto& node = OnnxGraph::node(graph, "Conv", {input, weight, bias}, {output});
    OnnxGraph::attribute(node, "kernel_shape", {kernel, kernel});
    OnnxGraph::attribute(node, "pads", {pad, pad, pad, pad});
}

/// A QLinearConv node reading @p input, its scale and zero point named `<input>.scale` and `<input>.zero`, through
/// @p layer's weights and bias to @p output, in ONNX's input order: x, x_scale, x_zero_point, w, w_scale,
/// w_zero_point, y_scale, y_zero_point, B.
void qlinear_conv (onnx::GraphProto& graph, const std::string& input, const std::string& layer, const std::string& output, std::int64_t kernel,
                   std::int64_t pad)
{
    onnx::NodeProto& node = OnnxGraph::node(graph, "QLinearConv",
                                            {input, input + ".scale", input + ".zero", layer + ".weight", layer + ".weight.scale",
                                             layer + ".weight.zero", output + ".scale", output + ".zero", layer + ".bias"},
                                            {output});
    OnnxGraph::attribute(node, "kernel_shape", {kernel, kernel});
    OnnxGraph::attribute(node, "pads", {pad, pad, pad, pad});
}

// MARK: - Integer inference's arithmetic (D41)

/// A patch's values, as the integer forward pass gathers them: (R * PATCH_SIDE + C) * CHANNELS + ch.
using Patch = std::array<std::int32_t, PATCH_INPUTS>;

/// The uint8 values of the 8 x 8 patch of cell (@p row, @p column) of @p decoded, of edge @p length,
/// zero beyond the tile, as the folded graph's 3 x 3 kernel reads them.
void patch_levels (std::span<const std::uint8_t> decoded, std::uint32_t length, std::uint32_t row, std::uint32_t column, Patch& levels) noexcept
{
    for (std::uint32_t R = 0; R < PATCH_SIDE; ++R) {
        for (std::uint32_t C = 0; C < PATCH_SIDE; ++C) {
            const auto y = static_cast<std::int64_t>(row * CELL_SIDE + R) - PATCH_MARGIN;
            const auto x = static_cast<std::int64_t>(column * CELL_SIDE + C) - PATCH_MARGIN;
            const bool inside = y >= 0 && x >= 0 && y < length && x < length;
            for (std::uint32_t ch = 0; ch < CHANNELS; ++ch)
                levels[(R * PATCH_SIDE + C) * CHANNELS + ch] =
                    inside ? decoded[(static_cast<std::size_t>(y) * length + static_cast<std::size_t>(x)) * CHANNELS + ch] : 0;
        }
    }
}

/// Where patch value @p k of hidden unit @p j lies in the folded graph's first weights, [HIDDEN][48][3][3]:
/// patch pixel (R, C) lies in kernel cell (a, b) at the cell's pixel (r, c), as place_patch() put it.
constexpr std::size_t first_at (std::uint32_t j, std::uint32_t k) noexcept
{
    const std::uint32_t pixel = k / CHANNELS, ch = k % CHANNELS;
    const std::uint32_t R = pixel / PATCH_SIDE + PATCH_MARGIN, C = pixel % PATCH_SIDE + PATCH_MARGIN;
    const std::uint32_t channel = ((R % CELL_SIDE) * CELL_SIDE + C % CELL_SIDE) * CHANNELS + ch;
    return ((std::size_t{j} * OUTPUTS + channel) * CONV_SIDE + R / CELL_SIDE) * CONV_SIDE + C / CELL_SIDE;
}

/// The smallest exponent e with 2^e at least @p value, which is positive and finite.
std::int32_t exponent_holding (double value) noexcept
{
    const int e = std::ilogb(value);
    return std::ldexp(1.0, e) < value ? e + 1 : e;
}

/// One cell's largest hidden value and largest correction's magnitude in @p graph, the cell's patch
/// @p levels, folded into @p largest_hidden and @p largest_output.
void cell_ranges (const ConvGraph& graph, const Patch& levels, double& largest_hidden, double& largest_output) noexcept
{
    std::array<double, HIDDEN> hidden {};
    for (std::uint32_t j = 0; j < HIDDEN; ++j) {
        double sum = graph.first_bias[j];
        for (std::uint32_t k = 0; k < PATCH_INPUTS; ++k) sum += double{graph.first[first_at(j, k)]} * levels[k] / EIGHT_BIT;
        hidden[j] = std::max(sum, 0.0);
        largest_hidden = std::max(largest_hidden, hidden[j]);
    }
    for (std::uint32_t k = 0; k < OUTPUTS; ++k) {
        double sum = graph.second_bias[k];
        for (std::uint32_t j = 0; j < HIDDEN; ++j) sum += double{graph.second[std::size_t{k} * HIDDEN + j]} * hidden[j];
        largest_output = std::max(largest_output, std::abs(sum));
    }
}

// RTM Encode_20
/// The largest hidden value and the largest correction's magnitude @p graph gives on @p calibration,
/// in float in a fixed order, for quantize() to scale its layers by.
std::pair<double, double> calibrated_ranges (const ConvGraph& graph, std::span<const std::span<const std::uint8_t>> calibration,
                                             std::uint32_t tile_length)
{
    double largest_hidden = 0.0, largest_output = 0.0;
    Patch levels {};
    const std::uint32_t across = cells_across(tile_length);
    for (const std::span<const std::uint8_t> tile : calibration) {
        for (std::uint32_t cell = 0; cell < cells_of(tile_length); ++cell) {
            patch_levels(tile, tile_length, cell / across, cell % across, levels);
            cell_ranges(graph, levels, largest_hidden, largest_output);
        }
    }
    return {largest_hidden, largest_output};
}

/// Quantizes one layer's weights, each output's row of @p inputs in @p weights, to int8 at the
/// output's exponent, the smallest that holds its largest weight on -127 to 127, kept to
/// [@p lowest, @p highest] so its shift lies in 0 to 31; its biases to int32 at the input's scale
/// @p x_scale times the weight's; refusing an output whose sum could reach SUM_BOUND.
template <std::size_t Count, std::size_t Outputs>
void quantize_layer (std::span<const float> weights, std::span<const float> biases, double x_scale, std::int32_t lowest, std::int32_t highest,
                     std::array<std::int8_t, Count>& levels, std::array<std::int32_t, Outputs>& bias_levels,
                     std::array<std::int32_t, Outputs>& exponents, const char* which)
{
    constexpr auto LEVEL = static_cast<double>(WEIGHT_LEVEL);
    const std::size_t inputs = Count / Outputs;
    for (std::size_t o = 0; o < Outputs; ++o) {
        const std::span<const float> row = weights.subspan(o * inputs, inputs);
        double largest = 0.0;
        for (const float w : row) largest = std::max(largest, std::abs(double{w}));
        const std::int32_t e = largest > 0.0 ? std::clamp(exponent_holding(largest / LEVEL), lowest, highest) : highest;
        exponents[o] = e;
        std::int64_t bound = 0;
        for (std::size_t i = 0; i < inputs; ++i) {
            const double level = std::clamp(std::nearbyint(std::ldexp(double{row[i]}, -e)), -LEVEL, LEVEL);
            levels[o * inputs + i] = static_cast<std::int8_t>(level);
            bound += static_cast<std::int64_t>(std::abs(level)) * HIDDEN_LEVEL_MAX;   // every input at most 255, uint8
        }
        const double bias = std::nearbyint(double{biases[o]} / std::ldexp(x_scale, e));
        bound += static_cast<std::int64_t>(std::abs(bias));
        if (bound >= SUM_BOUND)
            throw std::invalid_argument(std::string("the ") + which + " layer's output " + std::to_string(o) + " could sum to " + std::to_string(bound) +
                                        "; D41 keeps every sum below " + std::to_string(SUM_BOUND));
        bias_levels[o] = static_cast<std::int32_t>(bias);
    }
}

} // namespace

// MARK: - The public calls

void cell_features (std::span<const std::uint8_t> decoded, std::uint32_t tile_length, std::span<float> features)
{
    check_length(tile_length);
    const std::uint32_t cells = cells_of(tile_length);
    if (decoded.size() != tile_bytes(tile_length) || features.size() != std::size_t{cells} * INPUTS)
        throw std::invalid_argument("a tile of " + std::to_string(decoded.size()) + " bytes into " + std::to_string(features.size()) +
                                    " inputs; a tile of " + std::to_string(tile_length) + " pixels is " + std::to_string(tile_bytes(tile_length)) +
                                    " bytes and " + std::to_string(std::size_t{cells} * INPUTS) + " inputs");
    const std::vector<float> tensor = tensor_of(decoded, tile_length);
    for (std::uint32_t cell = 0; cell < cells; ++cell) features_of(tensor, cells_across(tile_length), cell, &features[std::size_t{cell} * INPUTS]);
}

void quantize (Weights& weights) noexcept
{
    const auto columns = [](std::span<float> w, std::uint32_t rows, std::uint32_t cols) {
        // A column's int8 levels run from -127 to 127, symmetric, so zero is a level.
        constexpr float INT8_LEVEL = static_cast<float>(std::numeric_limits<std::int8_t>::max());
        // The floor under a column's largest magnitude, so a column's weights are always divided by a
        // nonzero value: an all-zero column takes a scale that rounds to zero in fp16, and its
        // weights stay zero.
        constexpr float LARGEST_FLOOR = 1e-12F;
        for (std::uint32_t col = 0; col < cols; ++col) {
            float largest = 0.0F;
            for (std::uint32_t row = 0; row < rows; ++row) largest = std::max(largest, std::abs(w[std::size_t{row} * cols + col]));
            const float scale = Iris::File::half_to_float(Iris::File::float_to_half(std::max(largest, LARGEST_FLOOR) / INT8_LEVEL));
            for (std::uint32_t row = 0; row < rows; ++row) {
                float& value = w[std::size_t{row} * cols + col];
                value = scale > 0.0F ? std::clamp(std::nearbyint(value / scale), -INT8_LEVEL, INT8_LEVEL) * scale : 0.0F;
            }
        }
    };
    columns(weights.first, INPUTS, HIDDEN);
    columns(weights.second, HIDDEN, OUTPUTS);
    for (float& b : weights.first_bias) b = Iris::File::half_to_float(Iris::File::float_to_half(b));
    for (float& b : weights.second_bias) b = Iris::File::half_to_float(Iris::File::float_to_half(b));
}

TrainResult train (const TrainDesc& desc)
{
    check_train(desc);
    const Recipe& recipe = desc.recipe;
    Weights w = initial_weights(recipe.seed);

    // RTM Encode_19 (TileBatched_45.17): every training tile as its tensor, once; a step's batch is every cell of
    // recipe.tiles of them, [tiles, 48, cells, cells].
    const std::size_t bytes = tile_bytes(desc.tile_length);
    TrainingTensors tensors {.decoded = std::vector<float>(desc.train.size() * bytes), .source = std::vector<float>(desc.train.size() * bytes)};
    for (std::size_t tile = 0; tile < desc.train.size(); ++tile) {
        to_tensor(desc.train[tile].decoded, desc.tile_length, std::span(tensors.decoded).subspan(tile * bytes, bytes));
        to_tensor(desc.train[tile].source, desc.tile_length, std::span(tensors.source).subspan(tile * bytes, bytes));
    }
    const std::uint64_t batch = std::uint64_t{recipe.tiles} * cells_of(desc.tile_length);
    Weights mean {}, variance {}, total {};
    std::vector<Weights> chunks(BATCH_CHUNKS);
    const Workers workers(std::clamp<std::uint32_t>(desc.threads, 1, BATCH_CHUNKS));
    AdamPowers powers;
    for (std::uint32_t step = 0; step < recipe.steps; ++step) {
        // The chunks' gradients, each by whichever worker claims it; the sums do not depend on which.
        std::atomic<std::uint32_t> next {0};
        const auto work = [&next, batch, &desc, &tensors, &w, &chunks, step]() noexcept {
            for (std::uint32_t chunk = next.fetch_add(1); chunk < BATCH_CHUNKS; chunk = next.fetch_add(1)) {
                const auto first = static_cast<std::uint32_t>(batch * chunk / BATCH_CHUNKS);
                const auto last  = static_cast<std::uint32_t>(batch * (chunk + 1) / BATCH_CHUNKS);
                chunk_gradient(desc, tensors, w, step, first, last, chunks[chunk]);
            }
        };
        workers.run(work);
        total = chunks.front();
        for (std::uint32_t chunk = 1; chunk < BATCH_CHUNKS; ++chunk)
            each_pair(total, chunks[chunk], [](std::span<float> sum, std::span<const float> part) {
                for (std::size_t at = 0; at < sum.size(); ++at) sum[at] += part[at];
            });
        // Adam at the step's cosine rate.
        const auto [step_size, root_correction2] = adam_step(recipe, step, powers);
        const float b1 = recipe.beta1, b2 = recipe.beta2, eps = recipe.epsilon;
        std::array<std::span<float>, 4> params {w.first, w.first_bias, w.second, w.second_bias};
        std::array<std::span<float>, 4> means {mean.first, mean.first_bias, mean.second, mean.second_bias};
        std::array<std::span<float>, 4> variances {variance.first, variance.first_bias, variance.second, variance.second_bias};
        std::array<std::span<const float>, 4> grads {total.first, total.first_bias, total.second, total.second_bias};
        for (std::size_t a = 0; a < params.size(); ++a) {
            for (std::size_t at = 0; at < params[a].size(); ++at) {
                const float g = grads[a][at];
                means[a][at] = b1 * means[a][at] + (1.0F - b1) * g;
                variances[a][at] = b2 * variances[a][at] + (1.0F - b2) * (g * g);
                const float denominator = std::sqrt(variances[a][at]) / root_correction2 + eps;
                params[a][at] = params[a][at] - step_size * (means[a][at] / denominator);
            }
        }
    }
    quantize(w);
    return scored(desc, w);
}

TrainResult scored (const TrainDesc& desc, const Weights& w)
{
    TrainResult result {.weights = w};
    if (!desc.held_out.empty()) {
        const std::size_t bytes = tile_bytes(desc.tile_length);
        std::vector<float> corrected(bytes), plain(bytes);
        Fidelity::Score decoded_error, model_error;
        for (const TrainingTile& tile : desc.held_out) {
            for (std::size_t at = 0; at < bytes; ++at) plain[at] = static_cast<float>(tile.decoded[at]);
            Fidelity::add(decoded_error, error_of(plain, tile.source));
            correct_tile(w, tile.decoded, desc.tile_length, corrected);
            Fidelity::add(model_error, error_of(corrected, tile.source));
        }
        result.decoded_psnr = Fidelity::psnr(decoded_error);
        result.model_psnr = Fidelity::psnr(model_error);
    }
    return result;
}

void correct_tile (const Weights& weights, std::span<const std::uint8_t> decoded, std::uint32_t tile_length, std::span<float> corrected)
{
    check_length(tile_length);
    const std::size_t bytes = tile_bytes(tile_length);
    if (decoded.size() != bytes || corrected.size() != bytes)
        throw std::invalid_argument("a tile to correct of " + std::to_string(decoded.size()) + " bytes into " + std::to_string(corrected.size()) +
                                    " values; " + std::to_string(bytes) + " each for a tile of " + std::to_string(tile_length) + " pixels");
    const std::uint32_t across = cells_across(tile_length), cells = cells_of(tile_length);
    const std::vector<float> tensor = tensor_of(decoded, tile_length);
    std::array<float, INPUTS> input {};
    std::array<float, HIDDEN> hidden {};
    std::array<float, OUTPUTS> output {}, values {};
    for (std::uint32_t cell = 0; cell < cells; ++cell) {
        features_of(tensor, across, cell, input.data());
        cell_values(tensor, across, cell, values.data());
        forward(weights, input.data(), hidden.data(), output.data());
        const std::uint32_t row = cell / across, column = cell % across;
        for (std::uint32_t pixel = 0; pixel < CELL_PIXELS; ++pixel) {
            const std::uint32_t r = pixel / CELL_SIDE, c = pixel % CELL_SIDE;
            for (std::uint32_t ch = 0; ch < CHANNELS; ++ch) {
                const std::uint32_t k = pixel * CHANNELS + ch;
                const float value = std::clamp(values[k] + output[k] / CELL_FEATURE_SCALE, 0.0F, 1.0F) * EIGHT_BIT;
                corrected[(std::size_t{row * CELL_SIDE + r} * tile_length + column * CELL_SIDE + c) * CHANNELS + ch] = value;
            }
        }
    }
}

namespace {
/// One patch channel's weights of hidden unit @p j, as fold() places them: each patch pixel's weight
/// times the scale, and the mean's input less the patch's mean term, spread over the cell's own
/// pixels, since the mean is theirs.
using FoldedPatch = std::array<std::array<float, PATCH_SIDE * PATCH_SIDE>, CHANNELS>;
FoldedPatch folded_patch (const Weights& weights, std::uint32_t j) noexcept
{
    FoldedPatch patch {};
    for (std::uint32_t ch = 0; ch < CHANNELS; ++ch) {
        float sum = 0.0F;
        for (std::uint32_t at = 0; at < PATCH_SIDE * PATCH_SIDE; ++at) {
            const float value = weights.first[std::size_t{at * CHANNELS + ch} * HIDDEN + j];
            patch[ch][at] = CELL_FEATURE_SCALE * value;
            sum += value;
        }
        const float mean = weights.first[std::size_t{PATCH_INPUTS + ch} * HIDDEN + j] - CELL_FEATURE_SCALE * sum;
        for (std::uint32_t pixel = 0; pixel < CELL_PIXELS; ++pixel) {
            const std::uint32_t R = PATCH_MARGIN + pixel / CELL_SIDE, C = PATCH_MARGIN + pixel % CELL_SIDE;
            patch[ch][R * PATCH_SIDE + C] += mean / static_cast<float>(CELL_PIXELS);
        }
    }
    return patch;
}

/// Places @p patch as hidden unit @p j's 3 x 3 kernel over the cells around a cell: patch pixel
/// (R, C) lies in kernel cell (a, b) at the cell's pixel (r, c), its channel ch output channel
/// (r, c, ch).
void place_patch (const FoldedPatch& patch, std::uint32_t j, ConvGraph& graph) noexcept
{
    for (std::uint32_t ch = 0; ch < CHANNELS; ++ch) {
        for (std::uint32_t at = 0; at < PATCH_SIDE * PATCH_SIDE; ++at) {
            const std::uint32_t R = at / PATCH_SIDE + PATCH_MARGIN, C = at % PATCH_SIDE + PATCH_MARGIN;
            const std::uint32_t r = R % CELL_SIDE, c = C % CELL_SIDE, a = R / CELL_SIDE, b = C / CELL_SIDE;
            const std::uint32_t channel = (r * CELL_SIDE + c) * CHANNELS + ch;
            graph.first[((std::size_t{j} * OUTPUTS + channel) * CONV_SIDE + a) * CONV_SIDE + b] = patch[ch][at];
        }
    }
}
} // namespace

ConvGraph fold (const Weights& weights) noexcept
{
    ConvGraph graph {};
    for (std::uint32_t j = 0; j < HIDDEN; ++j) {
        place_patch(folded_patch(weights, j), j, graph);
        graph.first_bias[j] = weights.first_bias[j];
    }
    for (std::uint32_t k = 0; k < OUTPUTS; ++k) {
        for (std::uint32_t j = 0; j < HIDDEN; ++j) graph.second[std::size_t{k} * HIDDEN + j] = weights.second[std::size_t{j} * OUTPUTS + k] / CELL_FEATURE_SCALE;
        graph.second_bias[k] = weights.second_bias[k] / CELL_FEATURE_SCALE;
    }
    return graph;
}

std::vector<std::uint8_t> onnx_model (const ConvGraph& graph)
{
    // The second convolution is pointwise: a 1 x 1 kernel, no padding.
    constexpr std::int64_t POINTWISE_SIDE = 1, POINTWISE_PAD = 0;
    onnx::GraphProto body;
    conv(body, "tiles", "first.weight", "first.bias", "hidden", CONV_SIDE, (CONV_SIDE - 1) / 2);
    OnnxGraph::node(body, "Relu", {"hidden"}, {"rectified"});
    conv(body, "rectified", "second.weight", "second.bias", "corrections", POINTWISE_SIDE, POINTWISE_PAD);
    body.set_name("slide_network");
    const std::array<std::int64_t, 4> first_dims {HIDDEN, OUTPUTS, CONV_SIDE, CONV_SIDE};
    const std::array<std::int64_t, 1> first_bias_dims {HIDDEN};
    const std::array<std::int64_t, 4> second_dims {OUTPUTS, HIDDEN, POINTWISE_SIDE, POINTWISE_SIDE};
    const std::array<std::int64_t, 1> second_bias_dims {OUTPUTS};
    OnnxGraph::initializer(body, "first.weight", first_dims, onnx::TensorProto::FLOAT16, halves_of(graph.first));
    OnnxGraph::initializer(body, "first.bias", first_bias_dims, onnx::TensorProto::FLOAT16, halves_of(graph.first_bias));
    OnnxGraph::initializer(body, "second.weight", second_dims, onnx::TensorProto::FLOAT16, halves_of(graph.second));
    OnnxGraph::initializer(body, "second.bias", second_bias_dims, onnx::TensorProto::FLOAT16, halves_of(graph.second_bias));
    contract_tensor(*body.add_input(), "tiles");
    contract_tensor(*body.add_output(), "corrections");
    return OnnxGraph::serialized(std::move(body));
}

QuantizedGraph quantize (const ConvGraph& graph, std::span<const std::span<const std::uint8_t>> calibration, std::uint32_t tile_length)
{
    check_length(tile_length);
    if (calibration.empty()) throw std::invalid_argument("a graph quantized on no calibration tile; D41's scales are set on at least one");
    for (const std::span<const std::uint8_t> tile : calibration)
        if (tile.size() != tile_bytes(tile_length))
            throw std::invalid_argument("a calibration tile of " + std::to_string(tile.size()) + " bytes; " + std::to_string(tile_bytes(tile_length)) +
                                        " for a tile of " + std::to_string(tile_length) + " pixels");
    // The hidden layer's uint8 levels reach 255 x 1/255 x 2^e = 2^e, and the output's int8 levels
    // 127 x 1/255 x 2^e, each the smallest power of two that holds the calibration's largest.
    constexpr double SMALLEST = 1e-6;
    const auto [largest_hidden, largest_output] = calibrated_ranges(graph, calibration, tile_length);
    QuantizedGraph q {};
    q.hidden_exponent = exponent_holding(std::max(largest_hidden, SMALLEST));
    q.output_exponent = exponent_holding(std::max(largest_output * EIGHT_BIT / OUTPUT_LEVEL_MAX, SMALLEST));
    quantize_layer(graph.first, graph.first_bias, double{INPUT_SCALE}, q.hidden_exponent - MAX_SHIFT, q.hidden_exponent, q.first, q.first_bias,
                   q.first_exponent, "first");
    const std::int32_t second_highest = q.output_exponent - q.hidden_exponent;
    quantize_layer(graph.second, graph.second_bias, std::ldexp(double{INPUT_SCALE}, q.hidden_exponent), second_highest - MAX_SHIFT, second_highest,
                   q.second, q.second_bias, q.second_exponent, "second");
    return q;
}

std::vector<std::uint8_t> onnx_model (const QuantizedGraph& graph)
{
    constexpr std::int64_t POINTWISE_SIDE = 1, POINTWISE_PAD = 0;
    onnx::GraphProto body;
    // The contract's binary16 tiles to their uint8 values at 1/255, which QLinearConv reads.
    OnnxGraph::node(body, "QuantizeLinear", {"tiles", "tiles.scale", "tiles.zero"}, {"levels"});
    qlinear_conv(body, "levels", "first", "hidden", CONV_SIDE, (CONV_SIDE - 1) / 2);
    qlinear_conv(body, "hidden", "second", "quantized", POINTWISE_SIDE, POINTWISE_PAD);
    OnnxGraph::node(body, "DequantizeLinear", {"quantized", "corrections.scale", "quantized.zero"}, {"corrections"});
    body.set_name("slide_model_quantized");

    // Each scale as float32: the input's 1/255, each layer's a power of two times it (D41).
    std::array<float, HIDDEN> first_scales {};
    std::array<float, OUTPUTS> second_scales {};
    for (std::uint32_t j = 0; j < HIDDEN; ++j) first_scales[j] = std::ldexp(1.0F, graph.first_exponent[j]);
    for (std::uint32_t k = 0; k < OUTPUTS; ++k) second_scales[k] = std::ldexp(1.0F, graph.second_exponent[k]);
    const std::array<float, 1> input_scale {INPUT_SCALE};
    const std::array<float, 1> hidden_scale {std::ldexp(INPUT_SCALE, graph.hidden_exponent)};
    const std::array<float, 1> output_scale {std::ldexp(INPUT_SCALE, graph.output_exponent)};
    const std::vector<std::uint8_t> zero(OUTPUTS, 0);   // every zero point, of any length up to 48
    // Each weight's level stored as uint8 at WEIGHT_ZERO_POINT, so ONNX Runtime runs its uint8 x uint8
    // kernel, which does not saturate where its uint8 x int8 kernel does (WEIGHT_ZERO_POINT).
    const auto stored_of = [](std::span<const std::int8_t> levels) {
        std::vector<std::uint8_t> stored(levels.size());
        for (std::size_t at = 0; at < levels.size(); ++at) stored[at] = static_cast<std::uint8_t>(std::int32_t{levels[at]} + WEIGHT_ZERO_POINT);
        return stored;
    };
    const std::vector<std::uint8_t> first_stored = stored_of(graph.first), second_stored = stored_of(graph.second);
    const std::vector<std::uint8_t> weight_zero(OUTPUTS, WEIGHT_ZERO_POINT);   // each output's, of any length up to 48
    const std::array<std::int64_t, 0> scalar {};
    const std::array<std::int64_t, 1> hidden_dims {HIDDEN}, output_dims {OUTPUTS};
    const std::array<std::int64_t, 4> first_dims {HIDDEN, OUTPUTS, CONV_SIDE, CONV_SIDE};
    const std::array<std::int64_t, 4> second_dims {OUTPUTS, HIDDEN, POINTWISE_SIDE, POINTWISE_SIDE};
    const std::span<const std::uint8_t> one_zero(zero.data(), 1);
    // The output's levels -128 to 127 as uint8 at zero point 128: ONNX Runtime's CPU QLinearConv pairs a
    // uint8 input with a uint8 output alone, and the hidden layer is uint8; DequantizeLinear subtracts it back.
    const std::array<std::uint8_t, 1> output_zero {OUTPUT_ZERO_POINT};
    const std::array<float, 1> dequantization {dequantization_scale(graph)};
    const auto add = [&body](std::string_view name, std::span<const std::int64_t> dims, onnx::TensorProto::DataType type,
                             std::span<const std::uint8_t> bytes) { OnnxGraph::initializer(body, name, dims, type, bytes); };
    constexpr auto FLOAT = onnx::TensorProto::FLOAT, UINT8 = onnx::TensorProto::UINT8, INT32 = onnx::TensorProto::INT32;
    add("tiles.scale", scalar, onnx::TensorProto::FLOAT16, halves_of(input_scale));   // binary16, as QuantizeLinear takes the tiles' type
    add("tiles.zero", scalar, UINT8, one_zero);
    add("levels.scale", scalar, FLOAT, OnnxGraph::little_endian<float>(input_scale));
    add("levels.zero", scalar, UINT8, one_zero);
    add("first.weight", first_dims, UINT8, first_stored);
    add("first.weight.scale", hidden_dims, FLOAT, OnnxGraph::little_endian<float>(first_scales));
    add("first.weight.zero", hidden_dims, UINT8, std::span(weight_zero.data(), HIDDEN));
    add("hidden.scale", scalar, FLOAT, OnnxGraph::little_endian<float>(hidden_scale));
    add("hidden.zero", scalar, UINT8, one_zero);
    add("first.bias", hidden_dims, INT32, OnnxGraph::little_endian<std::int32_t>(graph.first_bias));
    add("second.weight", second_dims, UINT8, second_stored);
    add("second.weight.scale", output_dims, FLOAT, OnnxGraph::little_endian<float>(second_scales));
    add("second.weight.zero", output_dims, UINT8, weight_zero);
    add("quantized.scale", scalar, FLOAT, OnnxGraph::little_endian<float>(output_scale));
    add("quantized.zero", scalar, UINT8, output_zero);
    add("corrections.scale", scalar, onnx::TensorProto::FLOAT16, halves_of(dequantization));   // binary16, so the output is binary16 as the contract's tensors are
    add("second.bias", output_dims, INT32, OnnxGraph::little_endian<std::int32_t>(graph.second_bias));
    contract_tensor(*body.add_input(), "tiles");
    contract_tensor(*body.add_output(), "corrections");
    return OnnxGraph::serialized(std::move(body));
}

} // namespace IrisSlide::Model
