// Copyright (c) 2026 Aptix Bio
//
// What the tests read of ONNX models through ONNX Runtime (onnx_test_support.hpp): the one test translation unit that
// includes ONNX Runtime's headers (OneUnitAbi_45.33).
#include "onnx_test_support.hpp"

#include <onnxruntime_cxx_api.h>
#include <onnxruntime_session_options_config_keys.h>

namespace encoder_test {
namespace {
/// The tests' ONNX Runtime environment. ONNX Runtime keeps one environment a process, so this is the library's own.
Ort::Env& environment()
{
    static Ort::Env made(ORT_LOGGING_LEVEL_WARNING, "iris-slide-tests");
    return made;
}
} // namespace

LoadedModel loaded_model(std::span<const std::uint8_t> bytes)
{
    Ort::SessionOptions options;
    options.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_DISABLE_ALL);
    options.AddConfigEntry(kOrtSessionOptionsRecordEpGraphAssignmentInfo, "1");
    const Ort::Session session(environment(), bytes.data(), bytes.size(), options);
    LoadedModel model;
    for (const auto& assigned : session.GetEpGraphAssignmentInfo())
        for (const auto& node : assigned.GetNodes()) model.ops.push_back(node.GetOperatorType());
    Ort::AllocatorWithDefaultOptions allocator;
    const auto tensor = [&allocator](std::string name, const Ort::TypeInfo& info) {
        const auto shape = info.GetTensorTypeAndShapeInfo();
        LoadedTensor made {.name = std::move(name), .is_float16 = shape.GetElementType() == ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT16,
                           .sizes = shape.GetShape()};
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
} // namespace encoder_test
