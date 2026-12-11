/**
 * @file IrisSlideOnnx.cpp
 * @brief A slide's model run through ONNX Runtime (IrisSlideOnnx.hpp).
 *
 * RTM Api_04, Api_08, Encode_24
 *
 * The Iris Slide Encoder is licensed under the MIT software license.
 */
#include "IrisSlideOnnx.hpp"

#include <array>
#include <filesystem>
#include <cmath>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include <onnxruntime_cxx_api.h>
#include <onnxruntime_session_options_config_keys.h>

#include "IFE_Bytes.hpp"
#include "IrisSlideCell.hpp"

namespace IrisSlide {
namespace {
using Model::CELL_SIDE;
using Model::CHANNELS;
constexpr std::int64_t CONTRACT_CHANNELS = Model::OUTPUTS;   ///< a 4 x 4 cell's RGB: MODEL_CONTRACT_RGB_CORRECTIONS
constexpr auto         EIGHT_BIT_MAX = static_cast<float>(Fidelity::PEAK);   ///< an 8-bit value's range, the contract's input divides by it

[[noreturn]] void refuse (const std::string& why)
{
    throw std::runtime_error("the slide's model does not run in ONNX Runtime: " + why);
}

Ort::Env& environment ()
{
    static Ort::Env made(ORT_LOGGING_LEVEL_WARNING, "iris-slide");
    return made;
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

/// Where value @p at of an RGB8 tile @p length a side (pixel at / 3 in row order, channel at % 3)
/// lies in the contract's [1, 48, cells, cells] layout: channel (r * 4 + c) * 3 + ch of the cell
/// holding pixel (r, c), then the cell's row and column.
std::size_t contract_index (std::size_t at, std::uint32_t length) noexcept
{
    const std::size_t cells = length / CELL_SIDE, pixel = at / CHANNELS, x = pixel % length, y = pixel / length;
    const std::size_t channel = ((y % CELL_SIDE) * CELL_SIDE + x % CELL_SIDE) * CHANNELS + at % CHANNELS;
    return (channel * cells + y / CELL_SIDE) * cells + x / CELL_SIDE;
}
} // namespace

struct OnnxModel::Session {
    std::uint32_t                length;
    std::int64_t                 cells;
    std::optional<Ort::Session>  session;
    std::string                  input, output;
};

OnnxModel::OnnxModel (std::span<const std::uint8_t> onnx, std::uint32_t tile_length, OnnxDevice device)
    : _session(std::make_unique<Session>(Session {.length = tile_length, .cells = static_cast<std::int64_t>(Model::cells_across(tile_length))}))
{
    if (onnx.empty()) refuse("it has no bytes");
    if (tile_length == 0 || tile_length % CELL_SIDE != 0) refuse("a tile length of " + std::to_string(tile_length) + ", which 4 x 4 cells do not divide");
    try {
        Ort::SessionOptions options;
        // ONNX Runtime picks the device, preferring a GPU where this build of it has a provider for
        // one, its CPU otherwise; validation holds a model to its CPU provider, the reference.
        if (device == OnnxDevice::CHOSEN_BY_RUNTIME) options.SetEpSelectionPolicy(OrtExecutionProviderDevicePolicy_PREFER_GPU);
        else options.SetIntraOpNumThreads(1);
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

// RTM Encode_29: a batch of whole tiles in one run, [N, 48, cells, cells], as the contract names N.
void OnnxModel::run (std::span<const std::uint8_t> decoded, std::span<float> corrections) const
{
    const std::uint32_t length = _session->length;
    const std::int64_t cells = _session->cells;
    const std::size_t bytes = Model::tile_bytes(length);
    if (decoded.empty() || decoded.size() % bytes != 0 || corrections.size() != decoded.size())
        refuse("tiles of " + std::to_string(decoded.size()) + " bytes into " + std::to_string(corrections.size()) +
               " corrections; whole tiles of " + std::to_string(bytes) + " bytes each, and as many corrections");
    const auto tiles = static_cast<std::int64_t>(decoded.size() / bytes);
    // The contract's input: [N, 48, cells, cells] fp16, each value / 255, the tiles one after another.
    std::vector<Ort::Float16_t> input(decoded.size());
    for (std::size_t at = 0; at < decoded.size(); ++at)
        input[at / bytes * bytes + contract_index(at % bytes, length)] =
            Ort::Float16_t::FromBits(Iris::File::float_to_half(static_cast<float>(decoded[at]) / EIGHT_BIT_MAX));
    const Ort::MemoryInfo memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
    const std::array<std::int64_t, 4> shape {tiles, CONTRACT_CHANNELS, cells, cells};
    const char* inputs[] = {_session->input.c_str()};
    const char* outputs[] = {_session->output.c_str()};
    Ort::Value tensor = Ort::Value::CreateTensor<Ort::Float16_t>(memory, input.data(), input.size(), shape.data(), shape.size());
    std::vector<Ort::Value> ran;
    try {
        ran = _session->session->Run(Ort::RunOptions {nullptr}, inputs, &tensor, 1, outputs, 1);
    } catch (const Ort::Exception& e) {
        refuse(std::string("it does not run on ") + std::to_string(tiles) + " tiles of " + std::to_string(length) + " pixels: " + e.what());
    }
    if (ran.front().GetTensorTypeAndShapeInfo().GetShape() != std::vector<std::int64_t>(shape.begin(), shape.end()))
        refuse("its corrections for " + std::to_string(tiles) + " tiles of " + std::to_string(cells) + " x " + std::to_string(cells) +
               " cells are not [" + std::to_string(tiles) + ", 48, " + std::to_string(cells) + ", " + std::to_string(cells) + "]");
    const Ort::Float16_t* values = ran.front().GetTensorData<Ort::Float16_t>();
    for (std::size_t at = 0; at < decoded.size(); ++at) {
        corrections[at] = Iris::File::half_to_float(values[at / bytes * bytes + contract_index(at % bytes, length)].val);
        if (!std::isfinite(corrections[at])) refuse("a correction it gives is not finite");
    }
}
} // namespace IrisSlide
