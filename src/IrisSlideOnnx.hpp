// Copyright (c) 2026 Aptix Bio
//
/**
 * @file IrisSlideOnnx.hpp
 * @brief A slide's model run through ONNX Runtime: the encoder's validation and read_tile's cipher.
 *
 * RTM Api_04, Api_08, Encode_24
 *
 * A model under MODEL_CONTRACT_RGB_CORRECTIONS (binary16 `tiles` in, binary16 `corrections` out,
 * [N, 48, H, W]) loaded once into an ONNX Runtime session and run one tile at a time. ONNX Runtime
 * chooses the device a read runs on, by its own selection policy over the execution providers this
 * build of it has, the CPU among them (ReadTileCorrected_37.3, amended 2026-12-06): Iris-Slide carries no
 * provider code of its own. Compiled only into a build with ONNX Runtime (IRIS_SLIDE_ONNX_RUNTIME).
 *
 * The Iris Slide Encoder is licensed under the MIT software license.
 */
#ifndef IrisSlideOnnx_hpp
#define IrisSlideOnnx_hpp
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>

namespace IrisSlide {
/// Where a session runs: on the device ONNX Runtime prefers, a GPU where a plugin beside its library offers one, else its
/// CPU at one thread a run (preferred_onnx_provider); or on its CPU provider alone, the reference the encoder's validation
/// holds a model to.
enum class OnnxDevice : std::uint8_t {
    CHOSEN_BY_RUNTIME,
    CPU,
};

// RTM Encode_44 (D49 amended 2026-12-18)
/// ONNX Runtime's name for its CPU provider, where a session runs when no GPU plugin was taken.
constexpr std::string_view CPU_PROVIDER = "CPUExecutionProvider";
/// The provider a CHOSEN_BY_RUNTIME session runs on, and why a GPU was passed over where one was not taken.
struct OnnxProvider {
    std::string name;          ///< ONNX Runtime's name for the provider: a GPU plugin's, or CPU_PROVIDER
    std::string passed_over;   ///< empty where a GPU was taken; else why none was
    std::string refused;       ///< each plugin ONNX Runtime did not register, with its error, a GPU taken or not; empty where none
};
/// The provider ONNX Runtime prefers: the first GPU device offered by the execution-provider plugins found beside ONNX
/// Runtime's own library (each `onnxruntime_providers_*` library there but `_shared`, registered once by its full path,
/// as ONNX Runtime loads its own providers), else its CPU.
OnnxProvider preferred_onnx_provider ();

/// A model's ONNX loaded in ONNX Runtime and checked against MODEL_CONTRACT_RGB_CORRECTIONS for tiles
/// of one length. read_tile runs it from whichever thread reads, with no lock, each call with its own
/// input and output tensors: ONNX Runtime supports concurrent Run calls on one session
/// (github.com/microsoft/onnxruntime/issues/20599; ARCHITECTURE D46).
class OnnxModel {
public:
    /// Loads @p onnx for tiles @p tile_length a side; throws std::runtime_error naming what the model
    /// lacks or ONNX Runtime refused.
    OnnxModel (std::span<const std::uint8_t> onnx, std::uint32_t tile_length, OnnxDevice device);
    ~OnnxModel ();
    OnnxModel (const OnnxModel&) = delete;
    OnnxModel& operator= (const OnnxModel&) = delete;
    /// The model's corrections for each tile of @p decoded, whole tiles one after another (RGB8 in row
    /// order), into @p corrections (RGB in row order, in 0..1), in one run of [N, 48, cells, cells]; throws
    /// std::runtime_error naming tiles of another size, a run that failed or a correction not finite.
    void run (std::span<const std::uint8_t> decoded, std::span<float> corrections) const;
    // RTM Encode_29 (DeviceInference_45.27)
    /// The model on the contract's tensors alone: @p tiles tiles of @p input, [tiles, 48, cells, cells] binary16 bits (each
    /// value / 255, Model::to_contract), into @p corrections, the same shape, as a device's inference runs them
    /// (TensorInference); throws std::runtime_error naming spans of other sizes or a run that failed.
    void run_tensor (std::uint32_t tiles, std::span<const std::uint16_t> input, std::span<std::uint16_t> corrections) const;
    /// RTM Encode_44: the provider the session runs on (OnnxProvider::name).
    const std::string& provider () const noexcept;

private:
    struct Session;
    std::unique_ptr<Session> _session;
};
// RTM Encode_25
/// The SSIM of whole RGB8 tiles against their source, Fidelity's definition (IrisSlideFidelity.hpp), computed by
/// its SSIM graph in ONNX Runtime on its CPU provider, one thread a run, so the encoder's workers run it at once
/// (ScoreOnce_45.5, decided 2026-12-11: the log's SSIM is an option, scored through ONNX Runtime for its speed).
/// The moments are float32, within Fidelity::SSIM_AGREEMENT of the double-precision definition.
class OnnxSsim {
public:
    /// The SSIM graph for tiles @p tile_length a side, built and loaded through ONNX Runtime (OrtReads_45.25); throws
    /// std::runtime_error naming a length below Fidelity::SSIM_WINDOW or what ONNX Runtime refused.
    explicit OnnxSsim (std::uint32_t tile_length);
    ~OnnxSsim ();
    OnnxSsim (const OnnxSsim&) = delete;
    OnnxSsim& operator= (const OnnxSsim&) = delete;
    /// Each tile of @p images (whole tiles one after another, RGB8 in row order) against the tile of @p sources
    /// at the same place, in one run: its SSIM summed over its windows into @p sums, one a tile, each added in
    /// double; throws std::runtime_error naming spans of other sizes or a run that failed.
    void sums (std::span<const std::uint8_t> images, std::span<const std::uint8_t> sources, std::span<double> sums) const;
    /// The windows one tile's sum is over: every window wholly inside the tile, each channel apart.
    [[nodiscard]] std::uint64_t windows () const noexcept;

private:
    struct Session;
    std::unique_ptr<Session> _session;
};
} // namespace IrisSlide
#endif /* IrisSlideOnnx_hpp */
