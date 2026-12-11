/**
 * @file IrisSlideOnnxGraph.hpp
 * @brief An ONNX graph built and loaded through ONNX Runtime alone (OrtReads_45.25): the log's SSIM graph, made a session
 * straight from ONNX Runtime's Model Editor API, never serialized; and the one ONNX Runtime environment every session
 * shares.
 *
 * RTM Encode_25
 *
 * The slide's model is written by ONNX's library (IrisSlideModelGraph.cpp), whose bytes are the same every run, since
 * ONNX Runtime's own writer orders a model's initializers differently run to run (measured 2026-12-11). Compiled only into
 * a build with ONNX Runtime (IRIS_SLIDE_ONNX_RUNTIME).
 *
 * The Iris Slide Encoder is licensed under the MIT software license.
 */
#ifndef IrisSlideOnnxGraph_hpp
#define IrisSlideOnnxGraph_hpp
#include <cstdint>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <onnxruntime_cxx_api.h>

namespace IrisSlide::OnnxGraph {

constexpr int OPSET = 21;   ///< the default domain's opset the graphs use

/// One axis of a tensor's type: a fixed size, or a name for a size the graph does not fix (`N`, `H`, `W`).
struct Axis {
    std::int64_t     size = 0;
    std::string_view name {};
};

/// A node's attribute: one integer, or a list of them.
struct Attribute {
    std::string_view          name;
    std::vector<std::int64_t> values;
    bool                      list = true;   ///< INTS; false for a single INT, values' one entry
};

/// The environment every Iris-Slide session and graph shares.
Ort::Env& environment ();

/// A graph being built: its tensors, nodes and initializers, then serialized or made a session.
class Builder {
public:
    /// A tensor input of @p type and @p axes.
    void input (std::string_view name, ONNXTensorElementDataType type, std::initializer_list<Axis> axes);
    /// A tensor output of @p type and @p axes.
    void output (std::string_view name, ONNXTensorElementDataType type, std::initializer_list<Axis> axes);
    /// A node of @p op in the default domain, from @p inputs to @p outputs.
    void node (std::string_view op, std::initializer_list<std::string_view> inputs, std::initializer_list<std::string_view> outputs,
               std::initializer_list<Attribute> attributes = {});
    /// An initializer of @p type and shape @p dims holding @p bytes as stored, little-endian.
    void initializer (std::string_view name, std::span<const std::int64_t> dims, ONNXTensorElementDataType type,
                      std::span<const std::uint8_t> bytes);
    /// An initializer of @p values' ONNX type (float, std::int32_t, std::uint8_t, std::int64_t or Ort::Float16_t) and
    /// shape @p dims.
    template <class Value>
    void initializer (std::string_view name, std::span<const std::int64_t> dims, std::span<const Value> values)
    {
        initializer(name, dims, Ort::TypeToTensorType<Value>::type,
                    std::span(reinterpret_cast<const std::uint8_t*>(values.data()), values.size_bytes()));
    }
    /// The graph as a session with @p options; throws std::runtime_error naming what ONNX Runtime refused.
    Ort::Session session (const Ort::SessionOptions& options);

private:
    Ort::Model model ();
    Ort::Graph                  _graph;
    std::vector<Ort::ValueInfo> _inputs, _outputs;
    std::size_t                 _nodes = 0;
};

} // namespace IrisSlide::OnnxGraph
#endif /* IrisSlideOnnxGraph_hpp */
