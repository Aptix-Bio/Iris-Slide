/**
 * @file IrisSlideModel.cpp
 * @brief The slide's model, trained by the encoder on the slide's own tiles
 * (NetworkRecipeReproduced_32.1).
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

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>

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

/// The 203 inputs of cell @p cell of @p decoded, of edge @p length, into @p out.
void features_of (std::span<const std::uint8_t> decoded, std::uint32_t length, std::uint32_t cell, float* out) noexcept
{
    const std::uint32_t across = cells_across(length);
    const std::uint32_t row = cell / across, column = cell % across;
    std::array<float, CHANNELS> mean {};
    for (std::uint32_t ch = 0; ch < CHANNELS; ++ch) {
        float sum = 0.0F;
        for (std::uint32_t r = 0; r < CELL_SIDE; ++r)
            for (std::uint32_t c = 0; c < CELL_SIDE; ++c)
                sum += static_cast<float>(decoded[(std::size_t{row * CELL_SIDE + r} * length + column * CELL_SIDE + c) * CHANNELS + ch]) / EIGHT_BIT;
        mean[ch] = sum / static_cast<float>(CELL_PIXELS);
    }
    for (std::uint32_t R = 0; R < PATCH_SIDE; ++R) {
        const std::int64_t y = std::int64_t{row} * CELL_SIDE - PATCH_MARGIN + R;
        for (std::uint32_t C = 0; C < PATCH_SIDE; ++C) {
            const std::int64_t x = std::int64_t{column} * CELL_SIDE - PATCH_MARGIN + C;
            const bool inside = y >= 0 && y < length && x >= 0 && x < length;
            for (std::uint32_t ch = 0; ch < CHANNELS; ++ch) {
                const float value = inside ? static_cast<float>(decoded[(static_cast<std::size_t>(y) * length + static_cast<std::size_t>(x)) * CHANNELS + ch]) / EIGHT_BIT : 0.0F;
                out[(R * PATCH_SIDE + C) * CHANNELS + ch] = (value - mean[ch]) * CELL_FEATURE_SCALE;
            }
        }
    }
    for (std::uint32_t ch = 0; ch < CHANNELS; ++ch) out[PATCH_INPUTS + ch] = mean[ch];
    for (std::uint32_t at = 0; at < POSITION_INPUTS; ++at) out[PATCH_INPUTS + CHANNELS + at] = 0.0F;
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

void cell_values (std::span<const std::uint8_t> tile, std::uint32_t length, std::uint32_t cell, float* out) noexcept
{
    const std::uint32_t across = cells_across(length);
    const std::uint32_t row = cell / across, column = cell % across;
    for (std::uint32_t r = 0; r < CELL_SIDE; ++r)
        for (std::uint32_t c = 0; c < CELL_SIDE; ++c)
            for (std::uint32_t ch = 0; ch < CHANNELS; ++ch)
                out[(r * CELL_SIDE + c) * CHANNELS + ch] =
                    static_cast<float>(tile[(std::size_t{row * CELL_SIDE + r} * length + column * CELL_SIDE + c) * CHANNELS + ch]) / EIGHT_BIT;
}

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
    if (r.batch == 0) throw std::invalid_argument("a batch of 0 cells");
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

std::uint64_t sample_of (const TrainDesc& desc, std::uint32_t step, std::uint32_t sample) noexcept
{
    const std::uint64_t cells = std::uint64_t{desc.train.size()} * cells_of(desc.tile_length);
    return random_of(desc.recipe.seed, 1, std::uint64_t{step} * desc.recipe.batch + sample) % cells;
}

float loss_scale (const TrainDesc& desc) noexcept
{
    // dL/dy for a correction y: the loss is the batch's mean over its cells of 255^2 times the mean
    // of the 48 squared differences, and y reaches the output divided by CELL_FEATURE_SCALE.
    return 2.0F * EIGHT_BIT * EIGHT_BIT / (static_cast<float>(OUTPUTS) * static_cast<float>(desc.recipe.batch) * CELL_FEATURE_SCALE);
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
/// One chunk's gradient: the samples [first, last) of step @p step's batch, summed in order.
void chunk_gradient (const TrainDesc& desc, const Weights& w, std::uint32_t step, std::uint32_t first, std::uint32_t last, Weights& gradient) noexcept
{
    const std::uint32_t length = desc.tile_length, tile_cells = cells_of(length);
    const float scale = loss_scale(desc);
    std::array<float, INPUTS> input {};
    std::array<float, HIDDEN> hidden {};
    std::array<float, OUTPUTS> output {}, decoded {}, source {}, d_output {};
    std::array<float, HIDDEN> d_hidden {};
    gradient = Weights {};
    for (std::uint32_t sample = first; sample < last; ++sample) {
        const std::uint64_t pick = sample_of(desc, step, sample);
        const TrainingTile& tile = desc.train[static_cast<std::size_t>(pick / tile_cells)];
        const auto cell = static_cast<std::uint32_t>(pick % tile_cells);
        features_of(tile.decoded, length, cell, input.data());
        cell_values(tile.decoded, length, cell, decoded.data());
        cell_values(tile.source, length, cell, source.data());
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

// MARK: - ONNX's protobuf (https://protobuf.dev/programming-guides/encoding/; field numbers from
// onnx.proto, onnx 1.23), each field written by hand from the schema.

/// Protobuf's wire types and its varint's groups of seven bits, each byte but the last flagged.
constexpr std::uint32_t WIRE_VARINT      = 0;
constexpr std::uint32_t WIRE_LENGTH      = 2;
constexpr std::uint32_t WIRE_TYPE_BITS   = 3;
constexpr std::uint32_t VARINT_BITS      = 7;
constexpr std::uint64_t VARINT_PAYLOAD   = 0x7FU;
constexpr std::uint64_t VARINT_CONTINUES = 0x80U;

/// Each onnx.proto field this writer sets, by its message, named once.
namespace onnx_field {
namespace model     { constexpr std::uint32_t IR_VERSION = 1, PRODUCER_NAME = 2, GRAPH = 7, OPSET_IMPORT = 8; }
namespace opset     { constexpr std::uint32_t OPSET_DOMAIN = 1, OPSET_VERSION = 2; }
namespace graph     { constexpr std::uint32_t NODE = 1, NAME = 2, INITIALIZER = 5, INPUT = 11, OUTPUT = 12; }
namespace node      { constexpr std::uint32_t INPUT = 1, OUTPUT = 2, OP_TYPE = 4, ATTRIBUTE = 5; }
namespace attribute { constexpr std::uint32_t NAME = 1, INTS = 8, TYPE = 20; }
namespace tensor    { constexpr std::uint32_t DIMS = 1, DATA_TYPE = 2, NAME = 8, RAW_DATA = 9; }
namespace value     { constexpr std::uint32_t NAME = 1, TYPE = 2; }                  // ValueInfoProto
namespace type      { constexpr std::uint32_t TENSOR_TYPE = 1; }                     // TypeProto
namespace tensor_type { constexpr std::uint32_t ELEM_TYPE = 1, SHAPE = 2; }          // TypeProto.Tensor
namespace shape     { constexpr std::uint32_t DIM = 1; }                             // TensorShapeProto
namespace dimension { constexpr std::uint32_t DIM_VALUE = 1, DIM_PARAM = 2; }        // TensorShapeProto.Dimension
} // namespace onnx_field

class Proto {
public:
    Proto& varint (std::uint32_t field, std::uint64_t value) { key(field, WIRE_VARINT); put(value); return *this; }
    Proto& bytes (std::uint32_t field, std::span<const std::uint8_t> value)
    {
        key(field, WIRE_LENGTH);
        put(value.size());
        _bytes.insert(_bytes.end(), value.begin(), value.end());
        return *this;
    }
    Proto& text (std::uint32_t field, std::string_view value)
    {
        return bytes(field, std::span(reinterpret_cast<const std::uint8_t*>(value.data()), value.size()));
    }
    Proto& message (std::uint32_t field, const Proto& value) { return bytes(field, value._bytes); }
    [[nodiscard]] const std::vector<std::uint8_t>& data () const noexcept { return _bytes; }

private:
    void key (std::uint32_t field, std::uint32_t wire) { put((std::uint64_t{field} << WIRE_TYPE_BITS) | wire); }
    void put (std::uint64_t value)
    {
        while (value >= VARINT_CONTINUES) {
            _bytes.push_back(static_cast<std::uint8_t>((value & VARINT_PAYLOAD) | VARINT_CONTINUES));
            value >>= VARINT_BITS;
        }
        _bytes.push_back(static_cast<std::uint8_t>(value));
    }
    std::vector<std::uint8_t> _bytes;
};

constexpr std::uint64_t ONNX_FLOAT16 = 10;   // TensorProto.DataType FLOAT16
constexpr std::uint64_t ONNX_INTS    = 7;    // AttributeProto.INTS
constexpr std::uint64_t ONNX_IR      = 10;
constexpr std::uint64_t ONNX_OPSET   = 21;

Proto value_info (std::string_view name)
{
    Proto dims;
    // The batch and the tile's edge in cells are named (dim_param), so one model serves any batch and
    // any tile length; the channels are fixed (dim_value).
    for (const std::string_view named : {"N", "", "H", "W"}) {
        Proto dim;
        if (named.empty()) dim.varint(onnx_field::dimension::DIM_VALUE, OUTPUTS);
        else dim.text(onnx_field::dimension::DIM_PARAM, named);
        dims.message(onnx_field::shape::DIM, dim);
    }
    Proto tensor;
    tensor.varint(onnx_field::tensor_type::ELEM_TYPE, ONNX_FLOAT16).message(onnx_field::tensor_type::SHAPE, dims);
    Proto type;
    type.message(onnx_field::type::TENSOR_TYPE, tensor);
    Proto info;
    info.text(onnx_field::value::NAME, name).message(onnx_field::value::TYPE, type);
    return info;
}

Proto initializer (std::string_view name, std::span<const std::int64_t> dims, std::span<const float> values)
{
    Proto tensor;
    for (const std::int64_t dim : dims) tensor.varint(onnx_field::tensor::DIMS, static_cast<std::uint64_t>(dim));
    tensor.varint(onnx_field::tensor::DATA_TYPE, ONNX_FLOAT16).text(onnx_field::tensor::NAME, name);
    // raw_data is little-endian binary16, as IFE stores it
    std::vector<std::uint8_t> halves(values.size() * sizeof(std::uint16_t));
    for (std::size_t at = 0; at < values.size(); ++at) Iris::File::store_f16(&halves[at * sizeof(std::uint16_t)], values[at]);
    tensor.bytes(onnx_field::tensor::RAW_DATA, halves);
    return tensor;
}

Proto ints_attribute (std::string_view name, std::span<const std::int64_t> values)
{
    Proto attribute;
    attribute.text(onnx_field::attribute::NAME, name);
    for (const std::int64_t value : values) attribute.varint(onnx_field::attribute::INTS, static_cast<std::uint64_t>(value));
    attribute.varint(onnx_field::attribute::TYPE, ONNX_INTS);
    return attribute;
}

Proto conv (std::string_view input, std::string_view weight, std::string_view bias, std::string_view output, std::int64_t kernel, std::int64_t pad)
{
    Proto node;
    node.text(onnx_field::node::INPUT, input).text(onnx_field::node::INPUT, weight).text(onnx_field::node::INPUT, bias);
    node.text(onnx_field::node::OUTPUT, output).text(onnx_field::node::OP_TYPE, "Conv");
    const std::array<std::int64_t, 2> kernels {kernel, kernel};
    const std::array<std::int64_t, 4> pads {pad, pad, pad, pad};
    node.message(onnx_field::node::ATTRIBUTE, ints_attribute("kernel_shape", kernels));
    node.message(onnx_field::node::ATTRIBUTE, ints_attribute("pads", pads));
    return node;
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
    for (std::uint32_t cell = 0; cell < cells; ++cell) features_of(decoded, tile_length, cell, &features[std::size_t{cell} * INPUTS]);
}

void quantise (Weights& weights) noexcept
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

    Weights mean {}, variance {}, total {};
    std::vector<Weights> chunks(BATCH_CHUNKS);
    const Workers workers(std::clamp<std::uint32_t>(desc.threads, 1, BATCH_CHUNKS));
    AdamPowers powers;
    for (std::uint32_t step = 0; step < recipe.steps; ++step) {
        // The chunks' gradients, each by whichever worker claims it; the sums do not depend on which.
        std::atomic<std::uint32_t> next {0};
        const auto work = [&next, &recipe, &desc, &w, &chunks, step]() noexcept {
            for (std::uint32_t chunk = next.fetch_add(1); chunk < BATCH_CHUNKS; chunk = next.fetch_add(1)) {
                const auto first = static_cast<std::uint32_t>(std::uint64_t{recipe.batch} * chunk / BATCH_CHUNKS);
                const auto last  = static_cast<std::uint32_t>(std::uint64_t{recipe.batch} * (chunk + 1) / BATCH_CHUNKS);
                chunk_gradient(desc, w, step, first, last, chunks[chunk]);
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
    quantise(w);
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

void tile_corrections (const Weights& weights, std::span<const std::uint8_t> decoded, std::uint32_t tile_length, std::span<float> corrections)
{
    check_length(tile_length);
    const std::size_t bytes = tile_bytes(tile_length);
    if (decoded.size() != bytes || corrections.size() != bytes)
        throw std::invalid_argument("a tile of " + std::to_string(decoded.size()) + " bytes into " + std::to_string(corrections.size()) +
                                    " corrections; " + std::to_string(bytes) + " each for a tile of " + std::to_string(tile_length) + " pixels");
    const std::uint32_t across = cells_across(tile_length), cells = cells_of(tile_length);
    std::array<float, INPUTS> input {};
    std::array<float, HIDDEN> hidden {};
    std::array<float, OUTPUTS> output {};
    for (std::uint32_t cell = 0; cell < cells; ++cell) {
        features_of(decoded, tile_length, cell, input.data());
        forward(weights, input.data(), hidden.data(), output.data());
        const std::uint32_t row = cell / across, column = cell % across;
        for (std::uint32_t pixel = 0; pixel < CELL_PIXELS; ++pixel) {
            const std::uint32_t r = pixel / CELL_SIDE, c = pixel % CELL_SIDE;
            for (std::uint32_t ch = 0; ch < CHANNELS; ++ch)
                corrections[(std::size_t{row * CELL_SIDE + r} * tile_length + column * CELL_SIDE + c) * CHANNELS + ch] =
                    output[pixel * CHANNELS + ch] / CELL_FEATURE_SCALE;
        }
    }
}

void correct_tile (const Weights& weights, std::span<const std::uint8_t> decoded, std::uint32_t tile_length, std::span<float> corrected)
{
    check_length(tile_length);
    const std::size_t bytes = tile_bytes(tile_length);
    if (decoded.size() != bytes || corrected.size() != bytes)
        throw std::invalid_argument("a tile to correct of " + std::to_string(decoded.size()) + " bytes into " + std::to_string(corrected.size()) +
                                    " values; " + std::to_string(bytes) + " each for a tile of " + std::to_string(tile_length) + " pixels");
    const std::uint32_t across = cells_across(tile_length), cells = cells_of(tile_length);
    std::array<float, INPUTS> input {};
    std::array<float, HIDDEN> hidden {};
    std::array<float, OUTPUTS> output {}, values {};
    for (std::uint32_t cell = 0; cell < cells; ++cell) {
        features_of(decoded, tile_length, cell, input.data());
        cell_values(decoded, tile_length, cell, values.data());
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
    Proto body;
    body.message(onnx_field::graph::NODE, conv("tiles", "first.weight", "first.bias", "hidden", CONV_SIDE, (CONV_SIDE - 1) / 2));
    Proto relu;
    relu.text(onnx_field::node::INPUT, "hidden").text(onnx_field::node::OUTPUT, "rectified").text(onnx_field::node::OP_TYPE, "Relu");
    body.message(onnx_field::graph::NODE, relu);
    body.message(onnx_field::graph::NODE,
                 conv("rectified", "second.weight", "second.bias", "corrections", POINTWISE_SIDE, POINTWISE_PAD));
    body.text(onnx_field::graph::NAME, "slide_network");
    const std::array<std::int64_t, 4> first_dims {HIDDEN, OUTPUTS, CONV_SIDE, CONV_SIDE};
    const std::array<std::int64_t, 1> first_bias_dims {HIDDEN};
    const std::array<std::int64_t, 4> second_dims {OUTPUTS, HIDDEN, POINTWISE_SIDE, POINTWISE_SIDE};
    const std::array<std::int64_t, 1> second_bias_dims {OUTPUTS};
    body.message(onnx_field::graph::INITIALIZER, initializer("first.weight", first_dims, graph.first));
    body.message(onnx_field::graph::INITIALIZER, initializer("first.bias", first_bias_dims, graph.first_bias));
    body.message(onnx_field::graph::INITIALIZER, initializer("second.weight", second_dims, graph.second));
    body.message(onnx_field::graph::INITIALIZER, initializer("second.bias", second_bias_dims, graph.second_bias));
    body.message(onnx_field::graph::INPUT, value_info("tiles"));
    body.message(onnx_field::graph::OUTPUT, value_info("corrections"));
    Proto opset;
    opset.text(onnx_field::opset::OPSET_DOMAIN, "").varint(onnx_field::opset::OPSET_VERSION, ONNX_OPSET);
    Proto model;
    model.varint(onnx_field::model::IR_VERSION, ONNX_IR).text(onnx_field::model::PRODUCER_NAME, "Iris-Slide");
    model.message(onnx_field::model::GRAPH, body).message(onnx_field::model::OPSET_IMPORT, opset);
    return model.data();
}

} // namespace IrisSlide::Model
