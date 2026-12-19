// Copyright (c) 2026 Aptix Bio
//
/**
 * @file IrisSlideOnnx.cpp
 * @brief A slide's model run through ONNX Runtime (IrisSlideOnnx.hpp).
 *
 * RTM Api_04, Api_08, Encode_24, Encode_25
 *
 * Every use of ONNX Runtime in the library is in this one translation unit (OneUnitAbi_45.33, the family's rule of a
 * minimal external and ABI surface): its C++ API, the sessions, the SSIM graph built through its Model Editor API, and
 * the one environment they share. The slide's model is written by ONNX's library in IrisSlideModelGraph.cpp, the one
 * translation unit that touches ONNX's and protobuf's types, since ONNX Runtime's own writer orders a model's
 * initializers differently run to run (measured 2026-12-11).
 *
 * The Iris Slide Encoder is licensed under the MIT software license.
 */
#include "IrisSlideOnnx.hpp"

#include <array>
#include <cstring>
#include <type_traits>
#include <initializer_list>
#include <span>
#include <filesystem>
#include <cmath>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <dlfcn.h>
#endif
#include <onnxruntime_cxx_api.h>
#include <onnxruntime_session_options_config_keys.h>

#include "IrisSlideCell.hpp"
#include "IrisSlideFidelity.hpp"

namespace IrisSlide {
namespace {
using Model::CELL_SIDE;
using Model::CHANNELS;
constexpr std::int64_t CONTRACT_CHANNELS = Model::OUTPUTS;   ///< a 4 x 4 cell's RGB: MODEL_CONTRACT_RGB_CORRECTIONS

[[noreturn]] void refuse (const std::string& why)
{
    throw std::runtime_error("the slide's model does not run in ONNX Runtime: " + why);
}

// MARK: - An ONNX graph built and loaded through ONNX Runtime alone (OrtReads_45.25)
// The log's SSIM graph, made a session straight from ONNX Runtime's Model Editor API and never serialized, and the
// one environment every session and graph shares. A second graph builder, ProtoGraph in src/IrisSlideModelGraph.cpp,
// writes the slide's model through ONNX's own library. The two stay apart, each in the one translation unit its library
// is confined to (RTM Build_10, OneUnitAbi_45.33): their node and tensor helpers take their own library's types
// (ONNXTensorElementDataType here, onnx::TensorProto there), so a layer shared by both would reach both libraries, and
// ONNX Runtime cannot write the model in ONNX's place, since its writer orders initializers differently run to run.
namespace OrtGraph {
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
        requires std::is_arithmetic_v<Value>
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

// RTM Encode_44: the folder of ONNX Runtime's own library, where its execution-provider plugins lie, as its providers did
// before they became plugins (each loaded from that folder by its full path); empty where the library is not found.
std::filesystem::path runtime_folder ()
{
#if defined(_WIN32)
    const HMODULE runtime = GetModuleHandleW(L"onnxruntime.dll");
    if (runtime == nullptr) return {};
    std::wstring path(MAX_PATH, L'\0');
    DWORD written = GetModuleFileNameW(runtime, path.data(), DWORD(path.size()));
    while (written == path.size()) {   // the path filled the buffer: it may be cut short, so it is read again into twice the room
        path.resize(path.size() * 2);
        written = GetModuleFileNameW(runtime, path.data(), DWORD(path.size()));
    }
    if (written == 0) return {};
    path.resize(written);
    return std::filesystem::path(path).parent_path();
#else
    Dl_info found {};
    if (dladdr(reinterpret_cast<const void*>(&OrtGetApiBase), &found) == 0 || found.dli_fname == nullptr) return {};
    return std::filesystem::path(found.dli_fname).parent_path();
#endif
}

// A plugin library's name: ONNX Runtime's provider prefix and the platform's library suffix; `_shared` is ONNX Runtime's
// own bridge for its in-tree providers, which no plugin is.
#if defined(_WIN32)
constexpr std::string_view PLUGIN_PREFIX = "onnxruntime_providers_", PLUGIN_SUFFIX = ".dll";
#elif defined(__APPLE__)
constexpr std::string_view PLUGIN_PREFIX = "libonnxruntime_providers_", PLUGIN_SUFFIX = ".dylib";
#else
constexpr std::string_view PLUGIN_PREFIX = "libonnxruntime_providers_", PLUGIN_SUFFIX = ".so";
#endif
constexpr std::string_view NOT_A_PLUGIN = "shared";

/// The environment and the provider its sessions prefer, made once: every plugin beside ONNX Runtime's library registered
/// by its full path, then the first GPU device one offers taken, else the CPU with the reason.
struct Runtime {
    Ort::Env                            env {ORT_LOGGING_LEVEL_WARNING, "iris-slide"};
    std::optional<Ort::ConstEpDevice>   gpu;
    OnnxProvider                        provider;

    Runtime ()
    {
        std::vector<std::string> refused;
        const std::filesystem::path folder = runtime_folder();
        std::error_code listed;
        for (const auto& entry : std::filesystem::directory_iterator(folder, listed)) {
            const std::string file = entry.path().filename().string();
            const bool is_plugin = file.starts_with(PLUGIN_PREFIX) && file.ends_with(PLUGIN_SUFFIX) &&
                                   file.substr(PLUGIN_PREFIX.size(), file.size() - PLUGIN_PREFIX.size() - PLUGIN_SUFFIX.size()) != NOT_A_PLUGIN;
            if (!is_plugin) continue;
            try {
                env.RegisterExecutionProviderLibrary(entry.path().stem().string().c_str(), entry.path().native());
            } catch (const Ort::Exception& error) {
                refused.push_back(file + ": " + error.what());
            }
        }
        for (const std::string& refusal : refused) provider.refused += (provider.refused.empty() ? "" : "; ") + refusal;
        for (const Ort::ConstEpDevice& device : env.GetEpDevices())
            if (device.Device().Type() == OrtHardwareDeviceType_GPU) {
                gpu = device;
                provider.name = device.EpName();
                return;
            }
        provider.name = CPU_PROVIDER;
        provider.passed_over = refused.empty() ? "no ONNX Runtime plugin beside " + folder.string() + " offers a GPU" : provider.refused;
    }
};

Runtime& runtime ()
{
    static Runtime made;
    return made;
}

Ort::Env& environment ()
{
    return runtime().env;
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
} // namespace OrtGraph

Ort::Env& environment ()
{
    return OrtGraph::environment();   // one environment for every session and graph
}

/// The contract's check of one of the model's tensors: its name, fp16, rank 4, 48 channels, and its
/// spatial dimensions named (-1) or the tile's cells.
void check_tensor (const std::string& role, const std::string& expected, const std::string& name, const Ort::TypeInfo& type,
                   std::int64_t cells)
{
    if (name != expected) refuse("its " + role + " is named \"" + name + "\"; the contract names it \"" + expected + "\"");
    if (type.GetONNXType() != ONNX_TYPE_TENSOR) refuse("its " + role + " \"" + name + "\" is not a tensor");
    const auto info = type.GetTensorTypeAndShapeInfo();
    if (info.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT16)
        refuse("its " + role + " \"" + name + "\" is of element type " + std::to_string(int(info.GetElementType())) + "; the contract's is fp16");
    const std::vector<std::int64_t> shape = info.GetShape();
    if (shape.size() != 4) refuse("its " + role + " \"" + name + "\" has rank " + std::to_string(shape.size()) + "; the contract's is 4");
    if (shape[1] != CONTRACT_CHANNELS) refuse("its " + role + " \"" + name + "\" has " + std::to_string(shape[1]) + " channels; the contract's are 48");
    for (const std::size_t axis : {std::size_t{2}, std::size_t{3}})
        if (shape[axis] != -1 && shape[axis] != cells)
            refuse("its " + role + " \"" + name + "\" is " + std::to_string(shape[axis]) + " cells across; a tile of this slide is " + std::to_string(cells));
}

} // namespace

struct OnnxModel::Session {
    std::uint32_t                length;
    std::int64_t                 cells;
    std::optional<Ort::Session>  session;
    std::string                  input, output;
    std::string                  provider;   // RTM Encode_44: the provider it runs on
};

OnnxModel::OnnxModel (std::span<const std::uint8_t> onnx, std::uint32_t tile_length, OnnxDevice device)
    : _session(std::make_unique<Session>(Session {.length = tile_length, .cells = static_cast<std::int64_t>(Model::cells_across(tile_length))}))
{
    if (onnx.empty()) refuse("it has no bytes");
    if (tile_length == 0 || tile_length % CELL_SIDE != 0) refuse("a tile length of " + std::to_string(tile_length) + ", which 4 x 4 cells do not divide");
    try {
        Ort::SessionOptions options;
        // RTM Encode_44: a GPU plugin's device where one lies beside ONNX Runtime, its CPU otherwise, at one thread a run,
        // since the encoder's workers and read_tile's readers run their runs side by side; validation holds a model to the
        // CPU provider, the reference.
        OrtGraph::Runtime& made = OrtGraph::runtime();
        const bool is_gpu = device == OnnxDevice::CHOSEN_BY_RUNTIME && made.gpu.has_value();
        if (is_gpu) options.AppendExecutionProvider_V2(made.env, {*made.gpu}, Ort::KeyValuePairs {});
        else options.SetIntraOpNumThreads(1);
        _session->provider = is_gpu ? made.provider.name : std::string(CPU_PROVIDER);
        // The tile's edge in cells pinned on the axes the contract names, so a provider that compiles the graph (TensorRT
        // RTX) builds it for this tile's shape alone, the batch left free; a model naming other axes is unchanged.
        for (const std::string_view axis : {Model::CELLS_DOWN_AXIS, Model::CELLS_ACROSS_AXIS})
            options.AddFreeDimensionOverrideByName(std::string(axis).c_str(), _session->cells);
        // A slide's model is untrusted input. Its weights are stored inside it under the contract, so
        // external data is resolved in a folder Iris-Slide never creates: a model naming a file there
        // fails to load, and is refused, instead of reading a file of the reader's machine. ONNX
        // Runtime itself refuses an absolute path or ".." in a model loaded from memory
        // (github.com/microsoft/onnxruntime/pull/27430).
        options.AddConfigEntry(kOrtSessionOptionsModelExternalInitializersFileFolderPath,
                               (std::filesystem::temp_directory_path() / "iris-slide-no-external-data").string().c_str());
        _session->session.emplace(environment(), onnx.data(), onnx.size(), options);
    } catch (const Ort::Exception& e) {
        refuse(std::string("it does not load: ") + e.what());
    }
    Ort::Session& session = *_session->session;
    Ort::AllocatorWithDefaultOptions allocator;
    if (session.GetInputCount() != 1 || session.GetOutputCount() != 1)
        refuse("it has " + std::to_string(session.GetInputCount()) + " inputs and " + std::to_string(session.GetOutputCount()) +
               " outputs; the contract's are one each");
    _session->input = session.GetInputNameAllocated(0, allocator).get();
    _session->output = session.GetOutputNameAllocated(0, allocator).get();
    check_tensor("input", "tiles", _session->input, session.GetInputTypeInfo(0), _session->cells);
    check_tensor("output", "corrections", _session->output, session.GetOutputTypeInfo(0), _session->cells);
}

OnnxModel::~OnnxModel () = default;

const std::string& OnnxModel::provider () const noexcept
{
    return _session->provider;
}

OnnxProvider preferred_onnx_provider ()
{
    return OrtGraph::runtime().provider;
}

// RTM Encode_29: a batch of whole tiles in one run, [N, 48, cells, cells], as the contract names N.
void OnnxModel::run (std::span<const std::uint8_t> decoded, std::span<float> corrections) const
{
    const std::size_t bytes = Model::tile_bytes(_session->length);
    if (decoded.empty() || decoded.size() % bytes != 0 || corrections.size() != decoded.size())
        refuse("tiles of " + std::to_string(decoded.size()) + " bytes into " + std::to_string(corrections.size()) +
               " corrections; whole tiles of " + std::to_string(bytes) + " bytes each, and as many corrections");
    // The contract's tensors, packed and unpacked by Iris::SIMD's kernels, as a device's inference takes them (DeviceInference_45.27).
    std::vector<std::uint16_t> input(decoded.size()), output(decoded.size());
    Model::to_contract(decoded, _session->length, input);
    run_tensor(static_cast<std::uint32_t>(decoded.size() / bytes), input, output);
    const bool is_finite = Model::from_contract(output, _session->length, corrections);
    if (!is_finite) refuse("a correction it gives is not finite");
}

void OnnxModel::run_tensor (std::uint32_t tiles, std::span<const std::uint16_t> input, std::span<std::uint16_t> corrections) const
{
    const std::int64_t cells = _session->cells;
    const std::size_t values = std::size_t{tiles} * Model::tile_bytes(_session->length);
    if (tiles == 0 || input.size() != values || corrections.size() != values)
        refuse("a run of " + std::to_string(tiles) + " tiles over " + std::to_string(input.size()) + " values into " +
               std::to_string(corrections.size()) + "; [" + std::to_string(tiles) + ", 48, " + std::to_string(cells) + ", " +
               std::to_string(cells) + "] each, " + std::to_string(values) + " values");
    // The output is written by ONNX Runtime straight into @p corrections, a tensor of the contract's shape over it, so a
    // run of another shape fails the run.
    static_assert(sizeof(Ort::Float16_t) == sizeof(std::uint16_t), "ONNX Runtime's binary16 is its 16 bits");
    const Ort::MemoryInfo memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
    const std::array<std::int64_t, 4> shape {std::int64_t{tiles}, CONTRACT_CHANNELS, cells, cells};
    const std::array inputs {_session->input.c_str()};
    const std::array outputs {_session->output.c_str()};
    // ONNX Runtime takes a mutable pointer to an input it only reads.
    auto* in = const_cast<Ort::Float16_t*>(reinterpret_cast<const Ort::Float16_t*>(input.data()));
    Ort::Value in_tensor = Ort::Value::CreateTensor<Ort::Float16_t>(memory, in, input.size(), shape.data(), shape.size());
    Ort::Value out_tensor = Ort::Value::CreateTensor<Ort::Float16_t>(memory, reinterpret_cast<Ort::Float16_t*>(corrections.data()),
                                                                     corrections.size(), shape.data(), shape.size());
    try {
        _session->session->Run(Ort::RunOptions {nullptr}, inputs.data(), &in_tensor, inputs.size(), outputs.data(), &out_tensor, outputs.size());
    } catch (const Ort::Exception& e) {
        refuse(std::string("it does not run on ") + std::to_string(tiles) + " tiles of " + std::to_string(_session->length) + " pixels: " + e.what());
    }
}
// MARK: - SSIM through ONNX Runtime (ScoreOnce_45.5)

namespace {
constexpr std::int64_t SSIM_CHANNELS = CHANNELS;
/// SSIM's five moments of each RGB channel, stacked as the graph's channels: x, y, x^2, y^2 and xy.
constexpr std::int64_t SSIM_MOMENTS = 5;
constexpr std::int64_t SSIM_STACK = SSIM_MOMENTS * SSIM_CHANNELS;

// RTM Encode_25 (ScoreOnce_45.5): SSIM's graph, built and loaded through ONNX Runtime alone (OrtReads_45.25): the window's weights filter each moment along a row, then down a column, a depthwise
// Conv each, over the windows wholly inside the tile.
Ort::Session ssim_session (std::uint32_t length)
{
    const std::array<double, Fidelity::SSIM_WINDOW> weights = Fidelity::ssim_window();
    std::vector<float> across(SSIM_STACK * Fidelity::SSIM_WINDOW);
    for (std::int64_t channel = 0; channel < SSIM_STACK; ++channel)
        for (std::uint32_t tap = 0; tap < Fidelity::SSIM_WINDOW; ++tap)
            across[static_cast<std::size_t>(channel) * Fidelity::SSIM_WINDOW + tap] = static_cast<float>(weights[tap]);
    constexpr double c1 = (Fidelity::SSIM_K1 * Fidelity::PEAK) * (Fidelity::SSIM_K1 * Fidelity::PEAK);
    constexpr double c2 = (Fidelity::SSIM_K2 * Fidelity::PEAK) * (Fidelity::SSIM_K2 * Fidelity::PEAK);
    if (length < Fidelity::SSIM_WINDOW)
        throw std::runtime_error("an SSIM graph for tiles " + std::to_string(length) + " pixels a side, smaller than its window of " +
                                 std::to_string(Fidelity::SSIM_WINDOW));
    OrtGraph::Builder body;
    body.node("Mul", {"x", "x"}, {"xx"});
    body.node("Mul", {"y", "y"}, {"yy"});
    body.node("Mul", {"x", "y"}, {"xy"});
    body.node("Concat", {"x", "y", "xx", "yy", "xy"}, {"stack"}, {{.name = "axis", .values = {1}, .list = false}});
    for (const auto& [input, kernel, output] : {std::tuple {"stack", "along_row", "filtered_rows"}, std::tuple {"filtered_rows", "down_column", "moments"}}) {
        body.node("Conv", {input, kernel}, {output}, {{.name = "group", .values = {SSIM_STACK}, .list = false}});
    }
    body.node("Split", {"moments", "split"}, {"mx0", "my0", "sxx", "syy", "sxy"}, {{.name = "axis", .values = {1}, .list = false}});
    body.node("Mul", {"mx0", "mx0"}, {"mx0_mx0"});
    body.node("Mul", {"my0", "my0"}, {"my0_my0"});
    body.node("Mul", {"mx0", "my0"}, {"mx0_my0"});
    body.node("Sub", {"sxx", "mx0_mx0"}, {"vx"});
    body.node("Sub", {"syy", "my0_my0"}, {"vy"});
    body.node("Sub", {"sxy", "mx0_my0"}, {"cov"});
    body.node("Add", {"mx0", "shift"}, {"mx"});
    body.node("Add", {"my0", "shift"}, {"my"});
    body.node("Mul", {"mx", "my"}, {"mx_my"});
    body.node("Mul", {"mx", "mx"}, {"mx_mx"});
    body.node("Mul", {"my", "my"}, {"my_my"});
    body.node("Mul", {"mx_my", "two"}, {"luminance0"});
    body.node("Add", {"luminance0", "c1"}, {"luminance"});
    body.node("Mul", {"cov", "two"}, {"structure0"});
    body.node("Add", {"structure0", "c2"}, {"structure"});
    body.node("Mul", {"luminance", "structure"}, {"numerator"});
    body.node("Add", {"mx_mx", "my_my"}, {"means0"});
    body.node("Add", {"means0", "c1"}, {"means"});
    body.node("Add", {"vx", "vy"}, {"variances0"});
    body.node("Add", {"variances0", "c2"}, {"variances"});
    body.node("Mul", {"means", "variances"}, {"denominator"});
    body.node("Div", {"numerator", "denominator"}, {"ssim"});
    body.node("ReduceSum", {"ssim", "last_axis"}, {"rows"}, {{.name = "keepdims", .values = {0}, .list = false}});
    const std::array<std::int64_t, 4> row_kernel {SSIM_STACK, 1, 1, Fidelity::SSIM_WINDOW}, column_kernel {SSIM_STACK, 1, Fidelity::SSIM_WINDOW, 1};
    const std::array<std::int64_t, 1> moments {SSIM_MOMENTS}, one {1};
    const std::array<std::int64_t, SSIM_MOMENTS> parts {SSIM_CHANNELS, SSIM_CHANNELS, SSIM_CHANNELS, SSIM_CHANNELS, SSIM_CHANNELS};
    const std::array<std::int64_t, 1> last {3};
    const std::array<float, 1> shift {Fidelity::SSIM_SHIFT}, two {2.0F}, first {static_cast<float>(c1)}, second {static_cast<float>(c2)};
    const std::span<const std::int64_t> scalar;
    body.initializer<float>("along_row", row_kernel, across);
    body.initializer<float>("down_column", column_kernel, across);
    body.initializer<std::int64_t>("split", moments, parts);
    body.initializer<std::int64_t>("last_axis", one, last);
    body.initializer<float>("shift", scalar, shift);
    body.initializer<float>("two", scalar, two);
    body.initializer<float>("c1", scalar, first);
    body.initializer<float>("c2", scalar, second);
    const std::int64_t windows = std::int64_t{length} - Fidelity::SSIM_WINDOW + 1;
    constexpr auto FLOAT = ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT;
    body.input("x", FLOAT, {{.name = "N"}, {.size = SSIM_CHANNELS}, {.size = length}, {.size = length}});
    body.input("y", FLOAT, {{.name = "N"}, {.size = SSIM_CHANNELS}, {.size = length}, {.size = length}});
    body.output("rows", FLOAT, {{.name = "N"}, {.size = SSIM_CHANNELS}, {.size = windows}});
    Ort::SessionOptions options;
    options.SetIntraOpNumThreads(1);   // the encoder's workers run it at once, each its own run
    return body.session(options);
}

} // namespace

struct OnnxSsim::Session {
    std::uint32_t                length;
    std::optional<Ort::Session>  session;
};

OnnxSsim::OnnxSsim (std::uint32_t tile_length) : _session(std::make_unique<Session>(Session {.length = tile_length}))
{
    if (tile_length < Fidelity::SSIM_WINDOW)
        throw std::runtime_error("SSIM of tiles " + std::to_string(tile_length) + " pixels a side, smaller than its window of " +
                                 std::to_string(Fidelity::SSIM_WINDOW));
    _session->session.emplace(ssim_session(tile_length));
}

OnnxSsim::~OnnxSsim () = default;

std::uint64_t OnnxSsim::windows () const noexcept
{
    const std::uint64_t across = _session->length - Fidelity::SSIM_WINDOW + 1;
    return across * across * CHANNELS;
}

// RTM Encode_25: the tiles' SSIM in one run; each sum is its rows' sums added in double, in row order.
void OnnxSsim::sums (std::span<const std::uint8_t> images, std::span<const std::uint8_t> sources, std::span<double> sums) const
{
    const std::uint32_t length = _session->length;
    const std::size_t bytes = Model::tile_bytes(length), plane = std::size_t{length} * length;
    if (images.empty() || images.size() % bytes != 0 || sources.size() != images.size() || sums.size() != images.size() / bytes)
        throw std::runtime_error("SSIM of " + std::to_string(images.size()) + " image bytes against " + std::to_string(sources.size()) +
                                 " source bytes into " + std::to_string(sums.size()) + " sums; whole tiles of " + std::to_string(bytes) +
                                 " bytes each, as many sources and one sum a tile");
    const auto tiles = static_cast<std::int64_t>(sums.size());
    // RGB8 in row order to [N, 3, length, length], each value less SSIM_SHIFT.
    std::vector<float> x(images.size()), y(images.size());
    for (std::size_t at = 0; at < images.size(); ++at) {
        const std::size_t tile = at / bytes, pixel = at % bytes / CHANNELS, channel = at % CHANNELS;
        const std::size_t into = tile * bytes + channel * plane + pixel;
        x[into] = static_cast<float>(images[at]) - Fidelity::SSIM_SHIFT;
        y[into] = static_cast<float>(sources[at]) - Fidelity::SSIM_SHIFT;
    }
    const Ort::MemoryInfo memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
    const std::array<std::int64_t, 4> shape {tiles, CHANNELS, length, length};
    std::array<Ort::Value, 2> tensors {Ort::Value::CreateTensor<float>(memory, x.data(), x.size(), shape.data(), shape.size()),
                                       Ort::Value::CreateTensor<float>(memory, y.data(), y.size(), shape.data(), shape.size())};
    const std::array inputs {"x", "y"};
    const std::array outputs {"rows"};
    std::vector<Ort::Value> ran;
    try {
        ran = _session->session->Run(Ort::RunOptions {nullptr}, inputs.data(), tensors.data(), tensors.size(), outputs.data(), outputs.size());
    } catch (const Ort::Exception& e) {
        throw std::runtime_error("the SSIM graph did not run on " + std::to_string(tiles) + " tiles of " + std::to_string(length) + " pixels: " + e.what());
    }
    const std::size_t rows = (length - Fidelity::SSIM_WINDOW + 1) * std::size_t{CHANNELS};
    const float* values = ran.front().GetTensorData<float>();
    for (std::size_t tile = 0; tile < sums.size(); ++tile) {
        double sum = 0.0;
        for (std::size_t row = 0; row < rows; ++row) sum += values[tile * rows + row];
        sums[tile] = sum;
    }
}
} // namespace IrisSlide
