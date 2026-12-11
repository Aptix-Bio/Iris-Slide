// What the tests read of ONNX models, through ONNX Runtime alone (OrtReads_45.25): a model loaded into a session with
// every optimisation off and its nodes recorded, so a test reads its operators, inputs and outputs as ONNX Runtime does
// instead of parsing or searching its bytes; and the stub models the tests hand the encoder, written by Iris-Slide's
// builder, so no test writes ONNX by hand.
#ifndef IrisSlideTestOnnxSupport_hpp
#define IrisSlideTestOnnxSupport_hpp
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <onnxruntime_cxx_api.h>
#include <onnxruntime_session_options_config_keys.h>

#include "IrisSlideModel.hpp"
#include "IrisSlideOnnxGraph.hpp"

namespace encoder_test {
/// One of a model's tensors as ONNX Runtime reads it: its name, element type and axes, a named axis by its name.
struct LoadedTensor {
    std::string                     name;
    ONNXTensorElementDataType       type = ONNX_TENSOR_ELEMENT_DATA_TYPE_UNDEFINED;
    std::vector<std::int64_t>       sizes;    ///< -1 for a named axis
    std::vector<std::string>        names;    ///< empty for a fixed axis
};
/// A model as ONNX Runtime loaded it: its operators in the order ONNX Runtime assigned them, its inputs and outputs.
struct LoadedModel {
    std::vector<std::string>   ops;
    std::vector<LoadedTensor>  inputs, outputs;
};

/// @p bytes loaded by ONNX Runtime's CPU provider with every optimisation off, so its nodes are the model's own; a test
/// fails here when ONNX Runtime refuses them.
inline LoadedModel loaded_model(std::span<const std::uint8_t> bytes)
{
    Ort::SessionOptions options;
    options.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_DISABLE_ALL);
    options.AddConfigEntry(kOrtSessionOptionsRecordEpGraphAssignmentInfo, "1");
    const Ort::Session session(IrisSlide::OnnxGraph::environment(), bytes.data(), bytes.size(), options);
    LoadedModel model;
    for (const auto& assigned : session.GetEpGraphAssignmentInfo())
        for (const auto& node : assigned.GetNodes()) model.ops.push_back(node.GetOperatorType());
    Ort::AllocatorWithDefaultOptions allocator;
    const auto tensor = [&allocator](std::string name, const Ort::TypeInfo& info) {
        const auto shape = info.GetTensorTypeAndShapeInfo();
        LoadedTensor made {.name = std::move(name), .type = shape.GetElementType(), .sizes = shape.GetShape()};
        std::vector<const char*> symbolic(made.sizes.size(), nullptr);
        shape.GetSymbolicDimensions(symbolic.data(), symbolic.size());
        for (const char* dim : symbolic) made.names.emplace_back(dim ? dim : "");
        return made;
    };
    for (std::size_t at = 0; at < session.GetInputCount(); ++at)
        model.inputs.push_back(tensor(session.GetInputNameAllocated(at, allocator).get(), session.GetInputTypeInfo(at)));
    for (std::size_t at = 0; at < session.GetOutputCount(); ++at)
        model.outputs.push_back(tensor(session.GetOutputNameAllocated(at, allocator).get(), session.GetOutputTypeInfo(at)));
    return model;
}

/// A stub model the tests hand the encoder as a trainer's: the reference model's graph at its starting weights, written
/// by Iris-Slide's builder through ONNX Runtime, made once.
inline const std::vector<std::uint8_t>& stub_onnx()
{
    static const std::vector<std::uint8_t> made = IrisSlide::Model::onnx_model(IrisSlide::Model::fold(IrisSlide::Model::initial_weights(0)));
    return made;
}
} // namespace encoder_test
#endif /* IrisSlideTestOnnxSupport_hpp */
