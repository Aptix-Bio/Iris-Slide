// Copyright (c) 2026 Aptix Bio
//
/**
 * @file IrisSlideModelGraph.cpp
 * @brief The slide's model written as ONNX, its fp16 graph and its quantized one, as ONNX's own ModelProto
 * (OnnxThroughOnnx_45.20).
 *
 * RTM Encode_19, Encode_20
 *
 * The classes are protoc's, generated from onnx.proto by ONNX's library (vcpkg `onnx`), so Iris-Slide writes no field
 * number or wire format of its own; each graph is checked by ONNX's checker and serialized at IR 10, the same bytes on
 * every run. ONNX's library is used here alone: ONNX Runtime reads, checks and runs every model (OrtReads_45.25), whose
 * own writer orders a model's initializers differently run to run (measured 2026-12-11) and stamps its own IR version.
 *
 * The Iris Slide Encoder is licensed under the MIT software license.
 */
#include "IrisSlideModel.hpp"

#include <array>
#include <bit>
#include <cmath>
#include <initializer_list>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include <onnx/checker.h>
#include <onnx/onnx_pb.h>

#include "IFE_Bytes.hpp"

namespace IrisSlide::Model {
namespace {
// The model's graph built as ONNX's ModelProto. ONNX Runtime's graph builder, OrtGraph in src/IrisSlideOnnx.cpp, makes
// the log's SSIM graph; the two stay apart, each in the one translation unit its library is confined to (RTM Build_10).
namespace ProtoGraph {

constexpr std::int64_t IR_VERSION = 10;   ///< ONNX IR 10
constexpr std::int64_t OPSET      = 21;   ///< the default domain's opset 21

/// One axis of a tensor's type: a fixed size, or a name for a size the graph does not fix (`N`, `H`, `W`).
struct Axis {
    std::int64_t     size = 0;
    std::string_view name {};
};

/// @p values as an initializer's raw data stores them: each value's bytes little-endian, an integer as it is and a
/// float by its bits.
template <typename Value>
    requires (std::is_arithmetic_v<Value> && (sizeof(Value) == sizeof(std::uint32_t) || sizeof(Value) == sizeof(std::uint64_t)))
std::vector<std::uint8_t> little_endian (std::span<const Value> values)
{
    using Word = std::conditional_t<sizeof(Value) == sizeof(std::uint32_t), std::uint32_t, std::uint64_t>;
    constexpr std::uint32_t BYTE_BITS = 8;
    std::vector<std::uint8_t> bytes;
    bytes.reserve(values.size() * sizeof(Word));
    for (const Value value : values) {
        const auto word = std::bit_cast<Word>(value);
        for (std::size_t b = 0; b < sizeof(Word); ++b) bytes.push_back(static_cast<std::uint8_t>(word >> (BYTE_BITS * b)));
    }
    return bytes;
}

/// A node of @p op from @p inputs to @p outputs, appended to @p graph.
inline onnx::NodeProto& node (onnx::GraphProto& graph, std::string_view op, std::initializer_list<std::string_view> inputs,
                              std::initializer_list<std::string_view> outputs)
{
    onnx::NodeProto& made = *graph.add_node();
    for (const std::string_view input : inputs) made.add_input(std::string(input));
    for (const std::string_view output : outputs) made.add_output(std::string(output));
    made.set_op_type(std::string(op));
    return made;
}

/// The integer attribute @p name of @p node.
inline void attribute (onnx::NodeProto& node, std::string_view name, std::int64_t value)
{
    onnx::AttributeProto& made = *node.add_attribute();
    made.set_name(std::string(name));
    made.set_i(value);
    made.set_type(onnx::AttributeProto::INT);
}

/// The integers attribute @p name of @p node.
inline void attribute (onnx::NodeProto& node, std::string_view name, std::initializer_list<std::int64_t> values)
{
    onnx::AttributeProto& made = *node.add_attribute();
    made.set_name(std::string(name));
    for (const std::int64_t value : values) made.add_ints(value);
    made.set_type(onnx::AttributeProto::INTS);
}

/// An initializer of @p graph: @p bytes as stored, little-endian, of ONNX type @p type and shape @p dims.
inline void initializer (onnx::GraphProto& graph, std::string_view name, std::span<const std::int64_t> dims, onnx::TensorProto::DataType type,
                         std::span<const std::uint8_t> bytes)
{
    onnx::TensorProto& made = *graph.add_initializer();
    for (const std::int64_t dim : dims) made.add_dims(dim);
    made.set_data_type(type);
    made.set_name(std::string(name));
    made.set_raw_data(bytes.data(), bytes.size());
}

/// @p value named @p name, a tensor of @p type with @p axes.
inline void tensor (onnx::ValueInfoProto& value, std::string_view name, onnx::TensorProto::DataType type, std::initializer_list<Axis> axes)
{
    value.set_name(std::string(name));
    onnx::TypeProto::Tensor& made = *value.mutable_type()->mutable_tensor_type();
    made.set_elem_type(type);
    for (const Axis& axis : axes) {
        onnx::TensorShapeProto::Dimension& dim = *made.mutable_shape()->add_dim();
        if (axis.name.empty()) dim.set_dim_value(axis.size);
        else dim.set_dim_param(std::string(axis.name));
    }
}

/// @p graph as a model of IR_VERSION and OPSET, produced by Iris-Slide, checked by ONNX's checker and serialized; throws
/// std::runtime_error naming what the checker refused.
inline std::vector<std::uint8_t> serialized (onnx::GraphProto graph)
{
    onnx::ModelProto model;
    model.set_ir_version(IR_VERSION);
    model.set_producer_name("Iris-Slide");
    *model.mutable_graph() = std::move(graph);
    onnx::OperatorSetIdProto& opset = *model.add_opset_import();
    opset.set_domain("");
    opset.set_version(OPSET);
    try {
        onnx::checker::check_model(model);
    } catch (const std::exception& refused) {
        throw std::runtime_error(std::string("ONNX's checker refused the graph \"") + model.graph().name() + "\": " + refused.what());
    }
    std::vector<std::uint8_t> bytes(model.ByteSizeLong());
    if (!model.SerializeToArray(bytes.data(), static_cast<int>(bytes.size())))
        throw std::runtime_error("the graph \"" + model.graph().name() + "\" did not serialize");
    return bytes;
}

} // namespace ProtoGraph

/// The contract's tensor, binary16 [N, 48, H, W]: the batch and the tile's edge in cells named, so one model serves any
/// batch and any tile length; the channels fixed.
void contract_tensor (onnx::ValueInfoProto& value, std::string_view name)
{
    ProtoGraph::tensor(value, name, onnx::TensorProto::FLOAT16, {{.name = BATCH_AXIS}, {.size = OUTPUTS}, {.name = CELLS_DOWN_AXIS}, {.name = CELLS_ACROSS_AXIS}});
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
    onnx::NodeProto& node = ProtoGraph::node(graph, "Conv", {input, weight, bias}, {output});
    ProtoGraph::attribute(node, "kernel_shape", {kernel, kernel});
    ProtoGraph::attribute(node, "pads", {pad, pad, pad, pad});
}

/// A QLinearConv node reading @p input, its scale and zero point named `<input>.scale` and `<input>.zero`, through
/// @p layer's weights and bias to @p output, in ONNX's input order: x, x_scale, x_zero_point, w, w_scale,
/// w_zero_point, y_scale, y_zero_point, B.
void qlinear_conv (onnx::GraphProto& graph, const std::string& input, const std::string& layer, const std::string& output, std::int64_t kernel,
                   std::int64_t pad)
{
    onnx::NodeProto& node = ProtoGraph::node(graph, "QLinearConv",
                                            {input, input + ".scale", input + ".zero", layer + ".weight", layer + ".weight.scale",
                                             layer + ".weight.zero", output + ".scale", output + ".zero", layer + ".bias"},
                                            {output});
    ProtoGraph::attribute(node, "kernel_shape", {kernel, kernel});
    ProtoGraph::attribute(node, "pads", {pad, pad, pad, pad});
}

} // namespace

std::vector<std::uint8_t> onnx_model (const ConvGraph& graph)
{
    // The second convolution is pointwise: a 1 x 1 kernel, no padding.
    constexpr std::int64_t POINTWISE_SIDE = 1, POINTWISE_PAD = 0;
    onnx::GraphProto body;
    conv(body, "tiles", "first.weight", "first.bias", "hidden", CONV_SIDE, (CONV_SIDE - 1) / 2);
    ProtoGraph::node(body, "Relu", {"hidden"}, {"rectified"});
    conv(body, "rectified", "second.weight", "second.bias", "corrections", POINTWISE_SIDE, POINTWISE_PAD);
    body.set_name("slide_network");
    const std::array<std::int64_t, 4> first_dims {HIDDEN, OUTPUTS, CONV_SIDE, CONV_SIDE};
    const std::array<std::int64_t, 1> first_bias_dims {HIDDEN};
    const std::array<std::int64_t, 4> second_dims {OUTPUTS, HIDDEN, POINTWISE_SIDE, POINTWISE_SIDE};
    const std::array<std::int64_t, 1> second_bias_dims {OUTPUTS};
    ProtoGraph::initializer(body, "first.weight", first_dims, onnx::TensorProto::FLOAT16, halves_of(graph.first));
    ProtoGraph::initializer(body, "first.bias", first_bias_dims, onnx::TensorProto::FLOAT16, halves_of(graph.first_bias));
    ProtoGraph::initializer(body, "second.weight", second_dims, onnx::TensorProto::FLOAT16, halves_of(graph.second));
    ProtoGraph::initializer(body, "second.bias", second_bias_dims, onnx::TensorProto::FLOAT16, halves_of(graph.second_bias));
    contract_tensor(*body.add_input(), "tiles");
    contract_tensor(*body.add_output(), "corrections");
    return ProtoGraph::serialized(std::move(body));
}

std::vector<std::uint8_t> onnx_model (const QuantizedGraph& graph)
{
    constexpr std::int64_t POINTWISE_SIDE = 1, POINTWISE_PAD = 0;
    onnx::GraphProto body;
    // The contract's binary16 tiles to their uint8 values at 1/255, which QLinearConv reads.
    ProtoGraph::node(body, "QuantizeLinear", {"tiles", "tiles.scale", "tiles.zero"}, {"levels"});
    qlinear_conv(body, "levels", "first", "hidden", CONV_SIDE, (CONV_SIDE - 1) / 2);
    qlinear_conv(body, "hidden", "second", "quantized", POINTWISE_SIDE, POINTWISE_PAD);
    ProtoGraph::node(body, "DequantizeLinear", {"quantized", "corrections.scale", "quantized.zero"}, {"corrections"});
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
                             std::span<const std::uint8_t> bytes) { ProtoGraph::initializer(body, name, dims, type, bytes); };
    constexpr auto FLOAT = onnx::TensorProto::FLOAT, UINT8 = onnx::TensorProto::UINT8, INT32 = onnx::TensorProto::INT32;
    add("tiles.scale", scalar, onnx::TensorProto::FLOAT16, halves_of(input_scale));   // binary16, as QuantizeLinear takes the tiles' type
    add("tiles.zero", scalar, UINT8, one_zero);
    add("levels.scale", scalar, FLOAT, ProtoGraph::little_endian<float>(input_scale));
    add("levels.zero", scalar, UINT8, one_zero);
    add("first.weight", first_dims, UINT8, first_stored);
    add("first.weight.scale", hidden_dims, FLOAT, ProtoGraph::little_endian<float>(first_scales));
    add("first.weight.zero", hidden_dims, UINT8, std::span(weight_zero.data(), HIDDEN));
    add("hidden.scale", scalar, FLOAT, ProtoGraph::little_endian<float>(hidden_scale));
    add("hidden.zero", scalar, UINT8, one_zero);
    add("first.bias", hidden_dims, INT32, ProtoGraph::little_endian<std::int32_t>(graph.first_bias));
    add("second.weight", second_dims, UINT8, second_stored);
    add("second.weight.scale", output_dims, FLOAT, ProtoGraph::little_endian<float>(second_scales));
    add("second.weight.zero", output_dims, UINT8, weight_zero);
    add("quantized.scale", scalar, FLOAT, ProtoGraph::little_endian<float>(output_scale));
    add("quantized.zero", scalar, UINT8, output_zero);
    add("corrections.scale", scalar, onnx::TensorProto::FLOAT16, halves_of(dequantization));   // binary16, so the output is binary16 as the contract's tensors are
    add("second.bias", output_dims, INT32, ProtoGraph::little_endian<std::int32_t>(graph.second_bias));
    contract_tensor(*body.add_input(), "tiles");
    contract_tensor(*body.add_output(), "corrections");
    return ProtoGraph::serialized(std::move(body));
}

} // namespace IrisSlide::Model
