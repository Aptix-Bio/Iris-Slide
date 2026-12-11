/**
 * @file IrisSlideFidelity.cpp
 * @brief PSNR of a layer's tiles against the source, and SSIM's window (EncoderQualityLog_32.15, ScoreOnce_45.5).
 *
 * RTM Encode_25
 *
 * The Iris Slide Encoder is licensed under the MIT software license.
 */
#include "IrisSlideFidelity.hpp"
#include "IrisSlideGeometry.hpp"   // RGB_BYTES
#include "IrisSlideOnnxGraph.hpp"

#include <array>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>

namespace IrisSlide::Fidelity {
namespace {
constexpr std::int64_t CHANNELS = RGB_BYTES;
/// SSIM's five moments of each RGB channel, stacked as the graph's channels: x, y, x^2, y^2 and xy.
constexpr std::int64_t SSIM_MOMENTS = 5;
constexpr std::int64_t SSIM_STACK = SSIM_MOMENTS * CHANNELS;
} // namespace

std::array<double, SSIM_WINDOW> ssim_window () noexcept
{
    std::array<double, SSIM_WINDOW> weights {};
    double sum = 0.0;
    constexpr double centre = (SSIM_WINDOW - 1) / 2.0;
    for (std::uint32_t at = 0; at < SSIM_WINDOW; ++at) {
        const double offset = at - centre;
        weights[at] = std::exp(-(offset * offset) / (2.0 * SSIM_SIGMA * SSIM_SIGMA));
        sum += weights[at];
    }
    for (double& weight : weights) weight /= sum;
    return weights;
}


/// @p part's terms added to @p total.
void add (Score& total, const Score& part) noexcept;

/// PSNR in dB of @p total's values: infinite with no error, 0 with no values.
double psnr (const Score& total) noexcept;

/// The mean SSIM of @p total's windows; 0 with none.
double ssim (const Score& total) noexcept;

// RTM Encode_25 (ScoreOnce_45.5): the window's weights filter each moment along a row, then down a column, a depthwise
// Conv each, over the windows wholly inside the tile.
std::vector<std::uint8_t> ssim_graph (std::uint32_t length)
{
    const std::array<double, SSIM_WINDOW> weights = ssim_window();
    std::vector<float> across(SSIM_STACK * SSIM_WINDOW);
    for (std::int64_t channel = 0; channel < SSIM_STACK; ++channel)
        for (std::uint32_t tap = 0; tap < SSIM_WINDOW; ++tap)
            across[static_cast<std::size_t>(channel) * SSIM_WINDOW + tap] = static_cast<float>(weights[tap]);
    constexpr double c1 = (SSIM_K1 * PEAK) * (SSIM_K1 * PEAK);
    constexpr double c2 = (SSIM_K2 * PEAK) * (SSIM_K2 * PEAK);
    if (length < SSIM_WINDOW)
        throw std::runtime_error("an SSIM graph for tiles " + std::to_string(length) + " pixels a side, smaller than its window of " +
                                 std::to_string(SSIM_WINDOW));
    onnx::GraphProto body;
    OnnxGraph::node(body, "Mul", {"x", "x"}, {"xx"});
    OnnxGraph::node(body, "Mul", {"y", "y"}, {"yy"});
    OnnxGraph::node(body, "Mul", {"x", "y"}, {"xy"});
    OnnxGraph::attribute(OnnxGraph::node(body, "Concat", {"x", "y", "xx", "yy", "xy"}, {"stack"}), "axis", 1);
    for (const auto& [input, kernel, output] : {std::tuple {"stack", "along_row", "filtered_rows"}, std::tuple {"filtered_rows", "down_column", "moments"}}) {
        OnnxGraph::attribute(OnnxGraph::node(body, "Conv", {input, kernel}, {output}), "group", SSIM_STACK);
    }
    OnnxGraph::attribute(OnnxGraph::node(body, "Split", {"moments", "split"}, {"mx0", "my0", "sxx", "syy", "sxy"}), "axis", 1);
    OnnxGraph::node(body, "Mul", {"mx0", "mx0"}, {"mx0_mx0"});
    OnnxGraph::node(body, "Mul", {"my0", "my0"}, {"my0_my0"});
    OnnxGraph::node(body, "Mul", {"mx0", "my0"}, {"mx0_my0"});
    OnnxGraph::node(body, "Sub", {"sxx", "mx0_mx0"}, {"vx"});
    OnnxGraph::node(body, "Sub", {"syy", "my0_my0"}, {"vy"});
    OnnxGraph::node(body, "Sub", {"sxy", "mx0_my0"}, {"cov"});
    OnnxGraph::node(body, "Add", {"mx0", "shift"}, {"mx"});
    OnnxGraph::node(body, "Add", {"my0", "shift"}, {"my"});
    OnnxGraph::node(body, "Mul", {"mx", "my"}, {"mx_my"});
    OnnxGraph::node(body, "Mul", {"mx", "mx"}, {"mx_mx"});
    OnnxGraph::node(body, "Mul", {"my", "my"}, {"my_my"});
    OnnxGraph::node(body, "Mul", {"mx_my", "two"}, {"luminance0"});
    OnnxGraph::node(body, "Add", {"luminance0", "c1"}, {"luminance"});
    OnnxGraph::node(body, "Mul", {"cov", "two"}, {"structure0"});
    OnnxGraph::node(body, "Add", {"structure0", "c2"}, {"structure"});
    OnnxGraph::node(body, "Mul", {"luminance", "structure"}, {"numerator"});
    OnnxGraph::node(body, "Add", {"mx_mx", "my_my"}, {"means0"});
    OnnxGraph::node(body, "Add", {"means0", "c1"}, {"means"});
    OnnxGraph::node(body, "Add", {"vx", "vy"}, {"variances0"});
    OnnxGraph::node(body, "Add", {"variances0", "c2"}, {"variances"});
    OnnxGraph::node(body, "Mul", {"means", "variances"}, {"denominator"});
    OnnxGraph::node(body, "Div", {"numerator", "denominator"}, {"ssim"});
    OnnxGraph::attribute(OnnxGraph::node(body, "ReduceSum", {"ssim", "last_axis"}, {"rows"}), "keepdims", 0);
    body.set_name("ssim");
    const std::array<std::int64_t, 4> row_kernel {SSIM_STACK, 1, 1, SSIM_WINDOW}, column_kernel {SSIM_STACK, 1, SSIM_WINDOW, 1};
    const std::array<std::int64_t, 1> moments {SSIM_MOMENTS}, one {1};
    const std::array<std::int64_t, SSIM_MOMENTS> parts {CHANNELS, CHANNELS, CHANNELS, CHANNELS, CHANNELS};
    const std::array<std::int64_t, 1> last {3};
    const std::array<float, 1> shift {SSIM_SHIFT}, two {2.0F}, first {static_cast<float>(c1)}, second {static_cast<float>(c2)};
    const std::span<const std::int64_t> scalar;
    OnnxGraph::initializer(body, "along_row", row_kernel, onnx::TensorProto::FLOAT, OnnxGraph::little_endian<float>(across));
    OnnxGraph::initializer(body, "down_column", column_kernel, onnx::TensorProto::FLOAT, OnnxGraph::little_endian<float>(across));
    OnnxGraph::initializer(body, "split", moments, onnx::TensorProto::INT64, OnnxGraph::little_endian<std::int64_t>(parts));
    OnnxGraph::initializer(body, "last_axis", one, onnx::TensorProto::INT64, OnnxGraph::little_endian<std::int64_t>(last));
    OnnxGraph::initializer(body, "shift", scalar, onnx::TensorProto::FLOAT, OnnxGraph::little_endian<float>(shift));
    OnnxGraph::initializer(body, "two", scalar, onnx::TensorProto::FLOAT, OnnxGraph::little_endian<float>(two));
    OnnxGraph::initializer(body, "c1", scalar, onnx::TensorProto::FLOAT, OnnxGraph::little_endian<float>(first));
    OnnxGraph::initializer(body, "c2", scalar, onnx::TensorProto::FLOAT, OnnxGraph::little_endian<float>(second));
    const std::int64_t windows = std::int64_t{length} - SSIM_WINDOW + 1;
    OnnxGraph::tensor(*body.add_input(), "x", onnx::TensorProto::FLOAT, {{.name = "N"}, {.size = CHANNELS}, {.size = length}, {.size = length}});
    OnnxGraph::tensor(*body.add_input(), "y", onnx::TensorProto::FLOAT, {{.name = "N"}, {.size = CHANNELS}, {.size = length}, {.size = length}});
    OnnxGraph::tensor(*body.add_output(), "rows", onnx::TensorProto::FLOAT, {{.name = "N"}, {.size = CHANNELS}, {.size = windows}});
    return OnnxGraph::serialized(std::move(body));
}

Score score (std::span<const std::uint8_t> image, std::span<const std::uint8_t> source, std::uint32_t length)
{
    const std::size_t bytes = std::size_t{length} * length * RGB_BYTES;
    if (image.size() != bytes || source.size() != bytes)
        throw std::invalid_argument("a tile of " + std::to_string(image.size()) + " bytes scored against a source of " +
                                    std::to_string(source.size()) + "; length " + std::to_string(length) + " is " +
                                    std::to_string(bytes) + " bytes of RGB8");
    // Integer squares summed exactly: a tile's sum is below 2^53, so its double is exact too.
    std::uint64_t squared = 0;
    for (std::size_t at = 0; at < bytes; ++at) {
        const int error = int{image[at]} - int{source[at]};
        squared += static_cast<std::uint64_t>(error * error);
    }
    return {.squared_error = static_cast<double>(squared), .values = bytes};
}

void add (Score& total, const Score& part) noexcept
{
    total.squared_error += part.squared_error;
    total.values += part.values;
    total.ssim_sum += part.ssim_sum;
    total.ssim_windows += part.ssim_windows;
}

double psnr (const Score& total) noexcept
{
    if (total.values == 0) return 0.0;
    if (total.squared_error == 0.0) return std::numeric_limits<double>::infinity();
    return 10.0 * std::log10(PEAK * PEAK / (total.squared_error / double(total.values)));
}

double ssim (const Score& total) noexcept
{
    return total.ssim_windows == 0 ? 0.0 : total.ssim_sum / double(total.ssim_windows);
}

} // namespace IrisSlide::Fidelity
