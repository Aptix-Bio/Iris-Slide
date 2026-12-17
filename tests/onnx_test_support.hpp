// Copyright (c) 2026 Aptix Bio
//
// What the tests read of ONNX models, through ONNX Runtime alone (OrtReads_45.25): a model loaded into a session with
// every optimization off and its nodes recorded, so a test reads its operators, inputs and outputs as ONNX Runtime does
// instead of parsing or searching its bytes; and the stub models the tests hand the encoder, written by Iris-Slide's
// builder, so no test writes ONNX by hand. Plain types alone: ONNX Runtime's are used in onnx_test_support.cpp, the one
// test translation unit that includes its headers (OneUnitAbi_45.33).
#ifndef IrisSlideTestOnnxSupport_hpp
#define IrisSlideTestOnnxSupport_hpp
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "IrisSlideModel.hpp"

namespace encoder_test {
/// One of a model's tensors as ONNX Runtime reads it: its name, whether its elements are binary16, and its axes, a named
/// axis by its name.
struct LoadedTensor {
    std::string                     name;
    bool                            is_float16 = false;
    std::vector<std::int64_t>       sizes;    ///< -1 for a named axis
    std::vector<std::string>        names;    ///< empty for a fixed axis
};
/// A model as ONNX Runtime loaded it: its operators in the order ONNX Runtime assigned them, its inputs and outputs.
struct LoadedModel {
    std::vector<std::string>   ops;
    std::vector<LoadedTensor>  inputs, outputs;
};

/// @p bytes loaded by ONNX Runtime's CPU provider with every optimization off, so its nodes are the model's own; a test
/// fails here when ONNX Runtime refuses them.
LoadedModel loaded_model(std::span<const std::uint8_t> bytes);

/// A stub model the tests hand the encoder as a trainer's: the reference model's graph at its starting weights, written
/// by Iris-Slide's builder through ONNX Runtime, made once.
inline const std::vector<std::uint8_t>& stub_onnx()
{
    static const std::vector<std::uint8_t> made = IrisSlide::Model::onnx_model(IrisSlide::Model::fold(IrisSlide::Model::initial_weights(0)));
    return made;
}
} // namespace encoder_test
#endif /* IrisSlideTestOnnxSupport_hpp */
