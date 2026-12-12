/**
 * @file IrisSlideDeviceHooks.hpp
 * @brief The slide's model run on the contract's tensors, by ONNX Runtime or a parent build's GPU device, and the
 * device hooks a parent build defines (DeviceHooks_45.4, DeviceInference_45.27, DeviceTrainer_45.28).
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
 * corrections are held to D40's tolerance of the CPU's (MODEL_AGREEMENT).
 *
 * The reference model trains there too, from the CPU trainer's own plan (Model::TrainingPlan): the training tiles as the
 * same [T, 48, cells, cells] tensors, each step's tiles and Adam scalars, the loss's scale and the starting weights,
 * made by the code the CPU trainer steps on, so only the arithmetic moves to the device; the weights it hands back are
 * quantized, scored, folded and written by the CPU trainer's own code. They are held to D40's tolerance, the CPU's
 * keeping its bits.
 *
 * The Iris Slide Encoder is licensed under the MIT software license.
 */
#ifndef IrisSlideDeviceHooks_hpp
#define IrisSlideDeviceHooks_hpp
#include <cstdint>
#include <functional>
#include <span>
#include "IrisSlideEncoderCipher.hpp"
#include "IrisSlideModel.hpp"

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

/// A device trainer's completion: call it once, from any thread, before the trainer returns or after, with the Result
/// first and the trained weights, not yet quantized.
using WeightsTrained = std::function<void(Result result, const Model::Weights& weights)>;

/// Trains the reference model on the parent build's device to @p recipe from @p plan, for tiles @p tile_length a side:
/// from plan.start, each step s over every cell of the tiles plan.step_tiles names, [recipe.tiles, 48, cells, cells],
/// the CPU trainer's forward pass, its loss scaled by plan.loss_scale and Adam at plan.adam[s]; then calls @p done. The
/// plan lasts until @p done is called. Defined by the parent build; any thread.
void train_model (const Model::Recipe& recipe, std::uint32_t tile_length, const Model::TrainingPlan& plan, WeightsTrained done);
} // namespace IrisSlide::device_hooks
#endif

#endif /* IrisSlideDeviceHooks_hpp */
