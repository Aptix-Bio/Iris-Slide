/**
 * @file IrisSlideOnnxGraph.cpp
 * @brief An ONNX graph built and loaded through ONNX Runtime alone (IrisSlideOnnxGraph.hpp).
 *
 * RTM Encode_25
 *
 * The Iris Slide Encoder is licensed under the MIT software license.
 */
#include "IrisSlideOnnxGraph.hpp"

#include <cstring>
#include <stdexcept>

namespace IrisSlide::OnnxGraph {
namespace {
/// A tensor's type info of @p type and @p axes, each named axis symbolic.
Ort::TypeInfo tensor_type (ONNXTensorElementDataType type, std::initializer_list<Axis> axes)
{
    std::vector<std::int64_t> shape;
    std::vector<std::string> names;
    for (const Axis& axis : axes) {
        shape.push_back(axis.name.empty() ? axis.size : -1);
        names.emplace_back(axis.name);
    }
    const Ort::TensorTypeAndShapeInfo info(type, shape, &names);
    return Ort::TypeInfo::CreateTensorInfo(info.GetConst());
}
} // namespace

Ort::Env& environment ()
{
    static Ort::Env made(ORT_LOGGING_LEVEL_WARNING, "iris-slide");
    return made;
}

void Builder::input (std::string_view name, ONNXTensorElementDataType type, std::initializer_list<Axis> axes)
{
    _inputs.emplace_back(std::string(name), tensor_type(type, axes).GetConst());
}

void Builder::output (std::string_view name, ONNXTensorElementDataType type, std::initializer_list<Axis> axes)
{
    _outputs.emplace_back(std::string(name), tensor_type(type, axes).GetConst());
}

void Builder::node (std::string_view op, std::initializer_list<std::string_view> inputs, std::initializer_list<std::string_view> outputs,
                    std::initializer_list<Attribute> attributes)
{
    std::vector<Ort::OpAttr> made;
    for (const Attribute& attribute : attributes) {
        const std::string name(attribute.name);
        if (attribute.list)
            made.emplace_back(name.c_str(), attribute.values.data(), static_cast<int>(attribute.values.size()), OrtOpAttrType::ORT_OP_ATTR_INTS);
        else
            made.emplace_back(name.c_str(), attribute.values.data(), 1, OrtOpAttrType::ORT_OP_ATTR_INT);
    }
    // Each node named by its place in the graph, since ONNX Runtime asks for a name.
    Ort::Node node(std::string(op), "", "node_" + std::to_string(_nodes++), std::vector<std::string>(inputs.begin(), inputs.end()),
                   std::vector<std::string>(outputs.begin(), outputs.end()), made);
    _graph.AddNode(node);
}

void Builder::initializer (std::string_view name, std::span<const std::int64_t> dims, ONNXTensorElementDataType type,
                           std::span<const std::uint8_t> bytes)
{
    Ort::AllocatorWithDefaultOptions allocator;
    Ort::Value tensor = Ort::Value::CreateTensor(allocator, dims.data(), dims.size(), type);
    const std::size_t size = tensor.GetTensorSizeInBytes();
    if (size != bytes.size())
        throw std::invalid_argument("the initializer \"" + std::string(name) + "\" of " + std::to_string(bytes.size()) + " bytes for a tensor of " +
                                    std::to_string(size));
    std::memcpy(tensor.GetTensorMutableRawData(), bytes.data(), size);   // the host is little-endian, as the bytes are
    _graph.AddInitializer(std::string(name), tensor, false);
}

Ort::Model Builder::model ()
{
    _graph.SetInputs(_inputs);
    _graph.SetOutputs(_outputs);
    Ort::Model made({{"", OPSET}});
    made.AddGraph(_graph);
    return made;
}

Ort::Session Builder::session (const Ort::SessionOptions& options)
{
    try {
        Ort::Model made = model();
        return Ort::Session(environment(), made, options);
    } catch (const Ort::Exception& e) {
        throw std::runtime_error(std::string("ONNX Runtime did not load the graph: ") + e.what());
    }
}

} // namespace IrisSlide::OnnxGraph
