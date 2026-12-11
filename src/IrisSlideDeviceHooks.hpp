/**
 * @file IrisSlideDeviceHooks.hpp
 * @brief The slide's model run on the contract's tensors, by ONNX Runtime or a parent build's GPU device, and the
 * device hook a parent build defines (DeviceHooks_45.4, DeviceInference_45.27).
 *
 * RTM Encode_29
 *
 * ARCHITECTURE D42, amended 2026-12-11: a build of Iris-Slide that sets IRIS_SLIDE_DEVICE_HOOKS (CMake's option of the
 * same name) runs the slide's model on the parent build's own GPU device, through the hook a parent build defines here,
 * in place of ONNX Runtime; the open build leaves the option off, compiles no call to it, and carries no GPU code.
 *
 * Both run the model on the contract's tensors alone (TensorInference): a batch of tiles is the contract's input,
 * [B, 48, cells, cells] binary16, each value / 255, packed by Iris-Slide's Iris::SIMD kernels, and its corrections the
 * same shape, unpacked by them (decided 2026-12-11 by the maintainer: one shared path, in batches). The device's hook
 * names the batch its dispatch runs fastest at, and the encoder hands it the finest tiles that many a call; its
 * corrections are held to D40's tolerance of the CPU's (MODEL_AGREEMENT). The reference model trains on the CPU (D40)
 * in every build until the device's trainer joins the same tensors.
 *
 * The Iris Slide Encoder is licensed under the MIT software license.
 */
#ifndef IrisSlideDeviceHooks_hpp
#define IrisSlideDeviceHooks_hpp
#include <cstdint>
#include <functional>
#include <span>
#include "IrisSlideEncoderCipher.hpp"

namespace IrisSlide {
/// One run of the slide's model on the contract's tensors: `tiles` tiles `tile_length` a side, `input` the contract's
/// input [tiles, 48, cells, cells] binary16 bits (each value / 255, Model::to_contract's layout) and `corrections` as
/// many binary16 values for the run to write, the contract's output. The spans stay valid until the run's completion
/// is called; the struct itself only during the call.
struct TensorBatch {
    std::uint32_t                  tiles = 0;
    std::uint32_t                  tile_length = 0;
    std::span<const std::uint16_t> input;
    std::span<std::uint16_t>       corrections;
};

/// A run of the slide's model on a TensorBatch: it calls @p done once, from any thread, before it returns or after, as
/// a ModelInference does; one that throws has not called it. Called on the encoder's workers, several at once.
using TensorInference = std::function<void(const TensorBatch& batch, InferenceDone done)>;

/// Whether this build runs the slide's model through the device hook.
constexpr bool is_device_hooks_built () noexcept
{
#if IRIS_SLIDE_DEVICE_HOOKS
    return true;
#else
    return false;
#endif
}
} // namespace IrisSlide

#if IRIS_SLIDE_DEVICE_HOOKS
namespace IrisSlide::device_hooks {
/// A model on the parent build's device: its run and the tiles a call it runs fastest at, 1 to INFERENCE_BATCH_MAX.
struct DeviceModel {
    TensorInference run = nullptr;
    std::uint32_t   batch_tiles = 1;
};

/// The slide's model @p onnx, any trainer's, a MODEL_CONTRACT_RGB_CORRECTIONS graph read only during the call, made on
/// the parent build's device for tiles @p tile_length a side; throws std::exception naming what the device refuses (a
/// graph its kernels cannot run). Defined by the parent build; any thread.
DeviceModel model_inference (std::span<const std::uint8_t> onnx, std::uint32_t tile_length);
} // namespace IrisSlide::device_hooks
#endif

#endif /* IrisSlideDeviceHooks_hpp */
