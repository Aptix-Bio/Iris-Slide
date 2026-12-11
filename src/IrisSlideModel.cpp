/**
 * @file IrisSlideModel.cpp
 * @brief The slide's model, trained by the encoder on the slide's own tiles
 * (NetworkDeterministic_32.2).
 *
 * RTM Encode_19, Encode_20, Encode_29
 *
 * Compiled without fused multiply-add (CMakeLists.txt): every product is rounded before it is added,
 * on every compiler and CPU, so the weights are the same bits everywhere. Loops that sum keep their
 * order; the compiler may vectorise across the units summed into, never within one sum.
 *
 * The Iris Slide Encoder is licensed under the MIT software license.
 */
#include "IrisSlideModel.hpp"
#include "IrisSlideFidelity.hpp"
#include "IrisSlideSIMDDense.hpp"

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

/// Each 8-bit value / EIGHT_BIT, the one division features_of takes of a byte, made once: the table's
/// entries are the quotients themselves, so the inputs are the same bits (InferenceBatched_45.2).
/// The values an 8-bit channel takes.
constexpr std::size_t BYTE_VALUES = std::size_t {std::numeric_limits<std::uint8_t>::max()} + 1;

const std::array<float, BYTE_VALUES>& unit_values () noexcept
{
    static const std::array<float, BYTE_VALUES> values = [] {
        std::array<float, BYTE_VALUES> quotients {};
        for (std::uint32_t value = 0; value < quotients.size(); ++value) quotients[value] = static_cast<float>(value) / EIGHT_BIT;
        return quotients;
    }();
    return values;
}

/// The 203 inputs of cell @p cell of @p decoded, of edge @p length, into @p out.
void features_of (std::span<const std::uint8_t> decoded, std::uint32_t length, std::uint32_t cell, float* out) noexcept
{
    const std::array<float, BYTE_VALUES>& unit = unit_values();
    const std::uint32_t across = cells_across(length);
    const std::uint32_t row = cell / across, column = cell % across;
    std::array<float, CHANNELS> mean {};
    for (std::uint32_t ch = 0; ch < CHANNELS; ++ch) {
        float sum = 0.0F;
        for (std::uint32_t r = 0; r < CELL_SIDE; ++r)
            for (std::uint32_t c = 0; c < CELL_SIDE; ++c)
                sum += unit[decoded[(std::size_t{row * CELL_SIDE + r} * length + column * CELL_SIDE + c) * CHANNELS + ch]];
        mean[ch] = sum / static_cast<float>(CELL_PIXELS);
    }
    for (std::uint32_t R = 0; R < PATCH_SIDE; ++R) {
        const std::int64_t y = std::int64_t{row} * CELL_SIDE - PATCH_MARGIN + R;
        for (std::uint32_t C = 0; C < PATCH_SIDE; ++C) {
            const std::int64_t x = std::int64_t{column} * CELL_SIDE - PATCH_MARGIN + C;
            const bool inside = y >= 0 && y < length && x >= 0 && x < length;
            for (std::uint32_t ch = 0; ch < CHANNELS; ++ch) {
                const float value = inside ? unit[decoded[(static_cast<std::size_t>(y) * length + static_cast<std::size_t>(x)) * CHANNELS + ch]] : 0.0F;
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

/// A row of cells' outputs, `outputs[column * OUTPUTS + k]`, written into the tile's corrections: each
/// cell's 16 pixels' RGB in row order, divided by CELL_FEATURE_SCALE.
void scatter_row (std::span<const float> outputs, std::uint32_t row, std::uint32_t length, std::span<float> corrections) noexcept
{
    for (std::uint32_t column = 0; column < cells_across(length); ++column)
        for (std::uint32_t k = 0; k < OUTPUTS; ++k) {
            const std::uint32_t pixel = k / CHANNELS, ch = k % CHANNELS;
            const std::uint32_t y = row * CELL_SIDE + pixel / CELL_SIDE, x = column * CELL_SIDE + pixel % CELL_SIDE;
            corrections[(std::size_t{y} * length + x) * CHANNELS + ch] = outputs[std::size_t{column} * OUTPUTS + k] / CELL_FEATURE_SCALE;
        }
}

void check_length (std::uint32_t length)
{
    if (length == 0 || length % CELL_SIDE != 0)
        throw std::invalid_argument("a tile length of " + std::to_string(length) + " pixels, which 4 x 4 cells do not divide");
}

/// A tile's bytes, once @p decoded is checked to hold whole tiles of @p tile_length and @p corrections as many
/// values: the batch rule both inference passes take. Throws std::invalid_argument naming the sizes.
std::size_t checked_batch (std::span<const std::uint8_t> decoded, std::uint32_t tile_length, std::span<const float> corrections)
{
    check_length(tile_length);
    const std::size_t bytes = tile_bytes(tile_length);
    if (decoded.empty() || decoded.size() % bytes != 0 || corrections.size() != decoded.size())
        throw std::invalid_argument("tiles of " + std::to_string(decoded.size()) + " bytes into " + std::to_string(corrections.size()) +
                                    " corrections; whole tiles of " + std::to_string(bytes) + " bytes each for a tile of " +
                                    std::to_string(tile_length) + " pixels, and as many corrections");
    return bytes;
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

constexpr std::uint64_t ONNX_FLOAT   = 1;    // TensorProto.DataType FLOAT, and the integer profile's
constexpr std::uint64_t ONNX_UINT8   = 2;    // UINT8 and INT32 (D41)
constexpr std::uint64_t ONNX_INT32   = 6;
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

/// An initializer of ONNX type @p type holding @p bytes as stored, little-endian.
Proto raw_initializer (std::string_view name, std::span<const std::int64_t> dims, std::uint64_t type, std::span<const std::uint8_t> bytes)
{
    Proto tensor;
    for (const std::int64_t dim : dims) tensor.varint(onnx_field::tensor::DIMS, static_cast<std::uint64_t>(dim));
    tensor.varint(onnx_field::tensor::DATA_TYPE, type).text(onnx_field::tensor::NAME, name);
    tensor.bytes(onnx_field::tensor::RAW_DATA, bytes);
    return tensor;
}

/// @p values as 32-bit little-endian words: int32 as they are, float32 by their bits.
template <typename Value>
    requires (sizeof(Value) == sizeof(std::uint32_t))
std::vector<std::uint8_t> words_of (std::span<const Value> values)
{
    constexpr std::uint32_t BYTE_BITS = 8;
    std::vector<std::uint8_t> bytes;
    for (const Value value : values) {
        const auto word = std::bit_cast<std::uint32_t>(value);
        for (std::uint32_t b = 0; b < sizeof(word); ++b) bytes.push_back(static_cast<std::uint8_t>(word >> (BYTE_BITS * b)));
    }
    return bytes;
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

/// A QLinearConv node reading @p input, its scale and zero point named `<input>.scale` and
/// `<input>.zero`, through @p layer's weights and bias to @p output, in ONNX's input order: x,
/// x_scale, x_zero_point, w, w_scale, w_zero_point, y_scale, y_zero_point, B.
Proto qlinear_conv (const std::string& input, const std::string& layer, const std::string& output, std::int64_t kernel, std::int64_t pad)
{
    Proto node;
    for (const std::string& name : {input, input + ".scale", input + ".zero", layer + ".weight", layer + ".weight.scale",
                                    layer + ".weight.zero", output + ".scale", output + ".zero", layer + ".bias"})
        node.text(onnx_field::node::INPUT, name);
    node.text(onnx_field::node::OUTPUT, output).text(onnx_field::node::OP_TYPE, "QLinearConv");
    const std::array<std::int64_t, 2> kernels {kernel, kernel};
    const std::array<std::int64_t, 4> pads {pad, pad, pad, pad};
    node.message(onnx_field::node::ATTRIBUTE, ints_attribute("kernel_shape", kernels));
    node.message(onnx_field::node::ATTRIBUTE, ints_attribute("pads", pads));
    return node;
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

/// @p sum x 2^-@p shift rounded to the nearest integer, ties to even, as ONNX's QuantizeLinear rounds
/// (https://onnx.ai/onnx/operators/onnx__QuantizeLinear.html, read 2026-12-06).
constexpr std::int64_t round_shift (std::int64_t sum, std::int32_t shift) noexcept
{
    if (shift <= 0) return sum * (std::int64_t{1} << -shift);
    const std::int64_t whole = sum >> shift;   // floor, for either sign
    const std::int64_t rest = sum - (whole << shift);
    const std::int64_t half = std::int64_t{1} << (shift - 1);
    return rest > half || (rest == half && (whole & 1) != 0) ? whole + 1 : whole;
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
    for (std::uint32_t cell = 0; cell < cells; ++cell) features_of(decoded, tile_length, cell, &features[std::size_t{cell} * INPUTS]);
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

// RTM Encode_29 (InferenceBatched_45.2): a batch of tiles, each row of cells through Iris::SIMD's
// dense layer twice, which gives forward's bits on every target (IrisSlideSIMDDense.hpp).
void tile_corrections (const Weights& weights, std::span<const std::uint8_t> decoded, std::uint32_t tile_length, std::span<float> corrections)
{
    const std::size_t bytes = checked_batch(decoded, tile_length, corrections);
    const std::uint32_t across = cells_across(tile_length);
    const Iris::SIMD::DenseLayer hidden_layer {.weights = weights.first, .bias = weights.first_bias, .inputs = INPUTS, .units = HIDDEN, .relu = true};
    const Iris::SIMD::DenseLayer output_layer {.weights = weights.second, .bias = weights.second_bias, .inputs = HIDDEN, .units = OUTPUTS};
    std::vector<float> inputs(std::size_t{across} * INPUTS), hidden(std::size_t{across} * HIDDEN), outputs(std::size_t{across} * OUTPUTS);
    for (std::size_t tile_at = 0; tile_at < decoded.size(); tile_at += bytes) {
        const auto tile = decoded.subspan(tile_at, bytes);
        const auto corrected = corrections.subspan(tile_at, bytes);
        for (std::uint32_t row = 0; row < across; ++row) {
            for (std::uint32_t column = 0; column < across; ++column)
                features_of(tile, tile_length, row * across + column, &inputs[std::size_t{column} * INPUTS]);
            const Iris::Result hidden_result = Iris::SIMD::dense_forward(hidden_layer, inputs, hidden);
            const Iris::Result output_result = hidden_result.failed() ? hidden_result : Iris::SIMD::dense_forward(output_layer, hidden, outputs);
            if (output_result.failed()) throw std::logic_error("the model's dense layers refused their own sizes: " + output_result.message);
            scatter_row(outputs, row, tile_length, corrected);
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

namespace {
/// One tile of @p graph's corrections (tile_corrections).
void graph_tile_corrections (const QuantizedGraph& graph, std::span<const std::uint8_t> decoded, std::uint32_t tile_length, std::span<float> corrections)
{
    // Pre: one tile of tile_length, checked by tile_corrections.
    // The first layer's weights by patch value, as the cells read them.
    std::array<std::array<std::int32_t, PATCH_INPUTS>, HIDDEN> patch_weights {};
    for (std::uint32_t j = 0; j < HIDDEN; ++j)
        for (std::uint32_t k = 0; k < PATCH_INPUTS; ++k) patch_weights[j][k] = graph.first[first_at(j, k)];
    const float output_scale = dequantization_scale(graph);
    const std::uint32_t across = cells_across(tile_length);
    Patch levels {};
    std::array<std::int64_t, HIDDEN> hidden {};
    for (std::uint32_t cell = 0; cell < cells_of(tile_length); ++cell) {
        const std::uint32_t row = cell / across, column = cell % across;
        patch_levels(decoded, tile_length, row, column, levels);
        for (std::uint32_t j = 0; j < HIDDEN; ++j) {
            std::int64_t sum = graph.first_bias[j];
            for (std::uint32_t k = 0; k < PATCH_INPUTS; ++k) sum += std::int64_t{patch_weights[j][k]} * levels[k];
            hidden[j] = std::clamp<std::int64_t>(round_shift(sum, hidden_shift(graph, j)), 0, HIDDEN_LEVEL_MAX);
        }
        for (std::uint32_t k = 0; k < OUTPUTS; ++k) {
            std::int64_t sum = graph.second_bias[k];
            for (std::uint32_t j = 0; j < HIDDEN; ++j) sum += std::int64_t{graph.second[std::size_t{k} * HIDDEN + j]} * hidden[j];
            const std::int64_t level = std::clamp<std::int64_t>(round_shift(sum, output_shift(graph, k)), OUTPUT_LEVEL_MIN, OUTPUT_LEVEL_MAX);
            // Output k is pixel (r, c)'s channel ch of the cell: k = (r * 4 + c) * 3 + ch.
            const std::uint32_t pixel = k / CHANNELS, r = pixel / CELL_SIDE, c = pixel % CELL_SIDE, ch = k % CHANNELS;
            // The product is exact in float32 (8 bits times binary16's 11); the graph's output rounds it to binary16.
            corrections[(std::size_t{row * CELL_SIDE + r} * tile_length + column * CELL_SIDE + c) * CHANNELS + ch] =
                Iris::File::half_to_float(Iris::File::float_to_half(static_cast<float>(level) * output_scale));
        }
    }
}
} // namespace

// RTM Encode_29: a batch of tiles, each through the integer pass in turn, checked as the float pass checks one.
void tile_corrections (const QuantizedGraph& graph, std::span<const std::uint8_t> decoded, std::uint32_t tile_length, std::span<float> corrections)
{
    const std::size_t bytes = checked_batch(decoded, tile_length, corrections);
    for (std::size_t tile_at = 0; tile_at < decoded.size(); tile_at += bytes)
        graph_tile_corrections(graph, decoded.subspan(tile_at, bytes), tile_length, corrections.subspan(tile_at, bytes));
}

std::vector<std::uint8_t> onnx_model (const QuantizedGraph& graph)
{
    constexpr std::int64_t POINTWISE_SIDE = 1, POINTWISE_PAD = 0;
    Proto body;
    // The contract's binary16 tiles to their uint8 values at 1/255, which QLinearConv reads.
    Proto quantize;
    for (const std::string_view name : {"tiles", "tiles.scale", "tiles.zero"}) quantize.text(onnx_field::node::INPUT, name);
    quantize.text(onnx_field::node::OUTPUT, "levels").text(onnx_field::node::OP_TYPE, "QuantizeLinear");
    body.message(onnx_field::graph::NODE, quantize);
    body.message(onnx_field::graph::NODE, qlinear_conv("levels", "first", "hidden", CONV_SIDE, (CONV_SIDE - 1) / 2));
    body.message(onnx_field::graph::NODE, qlinear_conv("hidden", "second", "quantized", POINTWISE_SIDE, POINTWISE_PAD));
    Proto dequantize;
    for (const std::string_view name : {"quantized", "corrections.scale", "quantized.zero"}) dequantize.text(onnx_field::node::INPUT, name);
    dequantize.text(onnx_field::node::OUTPUT, "corrections").text(onnx_field::node::OP_TYPE, "DequantizeLinear");
    body.message(onnx_field::graph::NODE, dequantize);
    body.text(onnx_field::graph::NAME, "slide_model_quantized");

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
    for (const Proto& tensor : {initializer("tiles.scale", scalar, input_scale),   // binary16, as QuantizeLinear takes the tiles' type
                                raw_initializer("tiles.zero", scalar, ONNX_UINT8, one_zero),
                                raw_initializer("levels.scale", scalar, ONNX_FLOAT, words_of<float>(input_scale)),
                                raw_initializer("levels.zero", scalar, ONNX_UINT8, one_zero),
                                raw_initializer("first.weight", first_dims, ONNX_UINT8, first_stored),
                                raw_initializer("first.weight.scale", hidden_dims, ONNX_FLOAT, words_of<float>(first_scales)),
                                raw_initializer("first.weight.zero", hidden_dims, ONNX_UINT8, std::span(weight_zero.data(), HIDDEN)),
                                raw_initializer("hidden.scale", scalar, ONNX_FLOAT, words_of<float>(hidden_scale)),
                                raw_initializer("hidden.zero", scalar, ONNX_UINT8, one_zero),
                                raw_initializer("first.bias", hidden_dims, ONNX_INT32, words_of<std::int32_t>(graph.first_bias)),
                                raw_initializer("second.weight", second_dims, ONNX_UINT8, second_stored),
                                raw_initializer("second.weight.scale", output_dims, ONNX_FLOAT, words_of<float>(second_scales)),
                                raw_initializer("second.weight.zero", output_dims, ONNX_UINT8, weight_zero),
                                raw_initializer("quantized.scale", scalar, ONNX_FLOAT, words_of<float>(output_scale)),
                                raw_initializer("quantized.zero", scalar, ONNX_UINT8, output_zero),
                                initializer("corrections.scale", scalar, dequantization),   // binary16, so the output is binary16 as the contract's tensors are
                                raw_initializer("second.bias", output_dims, ONNX_INT32, words_of<std::int32_t>(graph.second_bias))})
        body.message(onnx_field::graph::INITIALIZER, tensor);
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
