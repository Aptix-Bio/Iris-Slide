/**
 * @file IrisSlideDeviceHooks.hpp
 * @brief The encoder's device hook, declared here and defined by a parent build for its GPU device
 * (DeviceHooks_45.4).
 *
 * RTM Encode_29
 *
 * ARCHITECTURE D42, amended 2026-12-11: a build of Iris-Slide that sets IRIS_SLIDE_DEVICE_HOOKS (CMake's
 * option of the same name) trains and infers the reference model through the trainer a parent build defines
 * here, on its own GPU device, in place of the CPU trainer and ONNX Runtime; the open build leaves the option
 * off, compiles no call to it, and carries no GPU code. The trainer hands back the slide's graph and its
 * device's inference with the batch its dispatch runs fastest at (TrainedModel::batch_tiles), so the encoder
 * hands that device the finest tiles a batch at a time and goes on from each batch's completion. Its
 * inference is held to D40's tolerance of the CPU's corrections (MODEL_AGREEMENT).
 *
 * The Iris Slide Encoder is licensed under the MIT software license.
 */
#ifndef IrisSlideDeviceHooks_hpp
#define IrisSlideDeviceHooks_hpp
#include "IrisSlideEncoderCipher.hpp"

#if IRIS_SLIDE_DEVICE_HOOKS
namespace IrisSlide::device_hooks {
/// The reference model's trainer on the parent build's device, for @p precision: it trains to the reference
/// recipe (src/IrisSlideModel.hpp) and completes with the model the slide carries, as a ModelTrainer does.
/// Defined by the parent build; any thread.
ModelTrainer reference_trainer (ModelPrecision precision);
} // namespace IrisSlide::device_hooks
#endif

namespace IrisSlide {
/// Whether this build trains and infers the reference model through the device hook.
constexpr bool is_device_hooks_built () noexcept
{
#if IRIS_SLIDE_DEVICE_HOOKS
    return true;
#else
    return false;
#endif
}
} // namespace IrisSlide

#endif /* IrisSlideDeviceHooks_hpp */
