/**
 * @file IrisSlideOnnxGraph.hpp
 * @brief The encoder's ONNX graphs built as ONNX's own ModelProto (OnnxThroughOnnx_45.20): the slide's model graphs
 * (IrisSlideModel.cpp) and the log's SSIM graph (IrisSlideFidelity.cpp).
 *
 * RTM Encode_19, Encode_25
 *
 * The classes are protoc's, generated from onnx.proto by ONNX's library (vcpkg `onnx`, decided 2026-12-11 in place of a
 * protobuf writer of Iris-Slide's own), so no field number or wire format is written here; each graph is checked by
 * ONNX's checker before it is serialized. These helpers name the few shapes every graph repeats: a node, an integer
 * attribute, a raw initializer and a tensor's type. Encoder-only: a reader of slides links no protobuf.
 *
 * The Iris Slide Encoder is licensed under the MIT software license.
 */
#ifndef IrisSlideOnnxGraph_hpp
#define IrisSlideOnnxGraph_hpp
#include <bit>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include <onnx/checker.h>
#include <onnx/onnx_pb.h>

namespace IrisSlide::OnnxGraph {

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

} // namespace IrisSlide::OnnxGraph
#endif /* IrisSlideOnnxGraph_hpp */
