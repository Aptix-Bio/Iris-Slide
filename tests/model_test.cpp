// Copyright (c) 2026 Aptix Bio
//
// RTM Encode_19, Encode_20
// NetworkDeterministic_32.2 and NetworkBlob_32.3: the slide's model trained by the encoder, in C++, to
// the research's recipe; its weights the same bits for any thread count and on every platform; folded
// into the viewer's Conv graph and written as ONNX. Tiles are made in the test: a smooth field with
// texture as the source, and the source darkened and shifted as the decoded tile, a degradation a
// cell's patch and mean are enough to undo.
#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include "IrisSlideModel.hpp"
#if IRIS_SLIDE_ONNX_RUNTIME
#include "IrisSlideOnnx.hpp"
#include "IrisSlideModelValidation.hpp"
#endif
#include "encoder_test_support.hpp"
#include "onnx_test_support.hpp"

namespace N = IrisSlide::Model;

using encoder_test::fnv1a;

namespace {

/// The encoder's default tile length, and its cells and bytes.
constexpr std::uint32_t TILE_SIDE = 256;

/// A source tile: a smooth field plus texture, different for each @p seed.
std::vector<std::uint8_t> source_tile(std::uint32_t seed, std::uint32_t length = TILE_SIDE)
{
    std::vector<std::uint8_t> tile(N::tile_bytes(length));
    for (std::uint32_t y = 0; y < length; ++y)
        for (std::uint32_t x = 0; x < length; ++x)
            for (std::uint32_t ch = 0; ch < 3; ++ch) {
                const std::uint32_t smooth = (x * (ch + 1) + y * (3 - ch) + seed * 37) % 160;
                const std::uint32_t texture = ((x * 7 + y * 13 + ch * 5 + seed) % 11) * 6;
                tile[(std::size_t{y} * length + x) * 3 + ch] = static_cast<std::uint8_t>(40 + smooth + texture);
            }
    return tile;
}

/// @p source degraded as a lossy decode might: darkened, shifted, the shift varying with the channel.
std::vector<std::uint8_t> decoded_tile(const std::vector<std::uint8_t>& source)
{
    std::vector<std::uint8_t> tile(source.size());
    for (std::size_t at = 0; at < source.size(); ++at)
        tile[at] = static_cast<std::uint8_t>(std::lround(0.85 * source[at] + 12.0 + 4.0 * static_cast<double>(at % 3)));
    return tile;
}

struct Tiles {
    std::vector<std::vector<std::uint8_t>> sources, decoded;
    std::vector<N::TrainingTile> train, held_out;
    explicit Tiles(std::uint32_t train_tiles, std::uint32_t held_tiles, std::uint32_t length = TILE_SIDE)
    {
        for (std::uint32_t at = 0; at < train_tiles + held_tiles; ++at) {
            sources.push_back(source_tile(at, length));
            decoded.push_back(decoded_tile(sources.back()));
        }
        for (std::uint32_t at = 0; at < train_tiles + held_tiles; ++at)
            (at < train_tiles ? train : held_out).push_back({.decoded = decoded[at], .source = sources[at]});
    }
};

/// A short recipe for the tests: the research's rates and betas, fewer and smaller steps.
N::Recipe short_recipe() { return {.steps = 200, .tiles = 1, .seed = 7}; }

std::uint64_t hash_of(const N::Weights& w)
{
    return fnv1a(std::span(reinterpret_cast<const std::uint8_t*>(&w), sizeof(w)));
}

/// The model's 48 raw outputs for each cell of @p decoded, as the model computes them, independently
/// of Iris-Slide's forward pass: from cell_features and the weights, in double.
std::vector<double> model_outputs(const N::Weights& w, std::span<const std::uint8_t> decoded, std::uint32_t length)
{
    const std::uint32_t cells = N::cells_of(length);
    std::vector<float> features(std::size_t{cells} * N::INPUTS);
    N::cell_features(decoded, length, features);
    std::vector<double> out(std::size_t{cells} * N::OUTPUTS);
    for (std::uint32_t cell = 0; cell < cells; ++cell) {
        std::array<double, N::HIDDEN> hidden {};
        for (std::uint32_t j = 0; j < N::HIDDEN; ++j) {
            double sum = w.first_bias[j];
            for (std::uint32_t i = 0; i < N::INPUTS; ++i) sum += double{features[std::size_t{cell} * N::INPUTS + i]} * w.first[std::size_t{i} * N::HIDDEN + j];
            hidden[j] = std::max(sum, 0.0);
        }
        for (std::uint32_t k = 0; k < N::OUTPUTS; ++k) {
            double sum = w.second_bias[k];
            for (std::uint32_t j = 0; j < N::HIDDEN; ++j) sum += hidden[j] * w.second[std::size_t{j} * N::OUTPUTS + k];
            out[std::size_t{cell} * N::OUTPUTS + k] = sum;
        }
    }
    return out;
}

/// A cell's channels: each of its pixel rows holds CELL_SIDE pixels of CHANNELS values.
constexpr std::uint32_t CELL_ROW_CHANNELS = N::CELL_SIDE * N::CHANNELS;
/// The first convolution's offset from its center cell to its window's first, a cell before it.
constexpr std::int64_t CONV_REACH = N::CONV_SIDE / 2;

/// Channel @p channel of the cell at (@p row, @p column) of @p decoded, as the graph reads it: the
/// cell's pixel for that channel / 255, and 0 beyond the tile's @p across cells.
double cell_input(std::span<const std::uint8_t> decoded, std::uint32_t length, std::int64_t across, std::uint32_t channel,
                  std::int64_t row, std::int64_t column)
{
    if (row < 0 || column < 0 || row >= across || column >= across) return 0.0;
    const std::uint32_t r = channel / CELL_ROW_CHANNELS, c = (channel / N::CHANNELS) % N::CELL_SIDE, ch = channel % N::CHANNELS;
    const std::size_t y = static_cast<std::size_t>(row) * N::CELL_SIDE + r, x = static_cast<std::size_t>(column) * N::CELL_SIDE + c;
    return decoded[(y * length + x) * N::CHANNELS + ch] / double{N::EIGHT_BIT};
}

/// Hidden unit @p j's first convolution at the cell (@p row, @p column): its bias, then every channel's
/// CONV_SIDE x CONV_SIDE window, summed in that order.
double first_layer_sum(const N::ConvGraph& g, std::span<const std::uint8_t> decoded, std::uint32_t length, std::int64_t across,
                       std::uint32_t j, std::int64_t row, std::int64_t column)
{
    constexpr std::int64_t SIDE = N::CONV_SIDE;
    double sum = g.first_bias[j];
    for (std::uint32_t channel = 0; channel < N::OUTPUTS; ++channel)
        for (std::int64_t a = 0; a < SIDE; ++a)
            for (std::int64_t b = 0; b < SIDE; ++b)
                sum += double{g.first[((std::size_t{j} * N::OUTPUTS + channel) * N::CONV_SIDE + static_cast<std::size_t>(a)) * N::CONV_SIDE +
                                      static_cast<std::size_t>(b)]} *
                       cell_input(decoded, length, across, channel, row + a - CONV_REACH, column + b - CONV_REACH);
    return sum;
}

/// The graph's output for each cell of @p decoded: Conv 3 x 3 with zero padding, ReLU, Conv 1 x 1, over
/// the tile as 48-channel cells of decoded / 255, in double.
std::vector<double> graph_outputs(const N::ConvGraph& g, std::span<const std::uint8_t> decoded, std::uint32_t length)
{
    const std::int64_t across = N::cells_across(length);
    const std::uint32_t cells = N::cells_of(length);
    std::vector<double> out(std::size_t{cells} * N::OUTPUTS);
    for (std::uint32_t cell = 0; cell < cells; ++cell) {
        const std::int64_t row = cell / across, column = cell % across;
        std::array<double, N::HIDDEN> hidden {};
        for (std::uint32_t j = 0; j < N::HIDDEN; ++j)
            hidden[j] = std::max(first_layer_sum(g, decoded, length, across, j, row, column), 0.0);
        for (std::uint32_t k = 0; k < N::OUTPUTS; ++k) {
            double sum = g.second_bias[k];
            for (std::uint32_t j = 0; j < N::HIDDEN; ++j) sum += hidden[j] * g.second[std::size_t{k} * N::HIDDEN + j];
            out[std::size_t{cell} * N::OUTPUTS + k] = sum;
        }
    }
    return out;
}

/// Channel @p ch of the pixel at (@p y, @p x) of @p tile / 255, and 0 beyond the tile.
double tile_pixel(std::span<const std::uint8_t> tile, std::int64_t y, std::int64_t x, std::uint32_t ch)
{
    if (y < 0 || x < 0 || y >= TILE_SIDE || x >= TILE_SIDE) return 0.0;
    return tile[(static_cast<std::size_t>(y) * TILE_SIDE + static_cast<std::size_t>(x)) * N::CHANNELS + ch] / double{N::EIGHT_BIT};
}

/// The features @p f of the cell at (@p row, @p column) of @p tile hold, for channel @p ch, the cell's
/// mean, and its PATCH_SIDE x PATCH_SIDE patch less that mean, times CELL_FEATURE_SCALE.
void check_cell_channel(const float* f, std::span<const std::uint8_t> tile, std::int64_t row, std::int64_t column, std::uint32_t ch)
{
    constexpr std::int64_t CELL = N::CELL_SIDE, PATCH = N::PATCH_SIDE, MARGIN = N::PATCH_MARGIN;
    double mean = 0.0;
    for (std::int64_t r = 0; r < CELL; ++r)
        for (std::int64_t c = 0; c < CELL; ++c) mean += tile_pixel(tile, row * CELL + r, column * CELL + c, ch);
    mean /= double{N::CELL_PIXELS};
    CHECK_THAT(f[N::PATCH_INPUTS + ch], Catch::Matchers::WithinAbs(mean, 1e-6));
    for (std::int64_t R = 0; R < PATCH; ++R)
        for (std::int64_t C = 0; C < PATCH; ++C) {
            const double expected = (tile_pixel(tile, row * CELL - MARGIN + R, column * CELL - MARGIN + C, ch) - mean) *
                                    double{N::CELL_FEATURE_SCALE};
            CHECK_THAT(f[(R * PATCH + C) * N::CHANNELS + ch], Catch::Matchers::WithinAbs(expected, 1e-5));
        }
}

} // namespace

TEST_CASE("A cell's 203 inputs are its 8 x 8 patch less its mean, times 4, zero beyond the tile; then the mean; then 8 zeros", "[Encode_19]")
{
    const auto tile = source_tile(3);
    std::vector<float> features(std::size_t{N::cells_of(TILE_SIDE)} * N::INPUTS);
    N::cell_features(tile, TILE_SIDE, features);
    for (const std::uint32_t cell : {0U, 65U, 2080U, N::cells_of(TILE_SIDE) - 1}) {
        const std::int64_t row = cell / N::cells_across(TILE_SIDE), column = cell % N::cells_across(TILE_SIDE);
        const float* f = &features[std::size_t{cell} * N::INPUTS];
        for (std::uint32_t ch = 0; ch < N::CHANNELS; ++ch) check_cell_channel(f, tile, row, column, ch);
        for (std::uint32_t at = 0; at < N::POSITION_INPUTS; ++at) CHECK(f[N::PATCH_INPUTS + N::CHANNELS + at] == 0.0F);
    }
}

TEST_CASE("The model the encoder trains corrects held-out tiles toward their source", "[Encode_19]")
{
    const Tiles tiles(3, 1);
    const N::TrainResult result = N::train({.train = tiles.train, .held_out = tiles.held_out, .recipe = short_recipe(), .threads = 4});
    INFO("held out: decoded " << result.decoded_psnr << " dB, model " << result.model_psnr << " dB");
    CHECK(result.model_psnr > result.decoded_psnr + 3.0);
}

TEST_CASE("The trained weights are the same bits for any thread count, and on every platform", "[Encode_19]")
{
    // Pinned from the first macOS arm64 run (Apple clang 21, 2026-12-02; again 2026-12-11, when a step became every
    // cell of whole tiles, TileBatched_45.17); again 2026-12-13 from Windows x64 (clang-cl 23), when each pixel's error
    // became weighted by its opacity (TissueWeighted_47.7), for macOS and Linux to reproduce; every other cell has to
    // reproduce it, which only fixed-order arithmetic without fused multiply-add does.
    const Tiles tiles(2, 0);
    const N::TrainResult one = N::train({.train = tiles.train, .recipe = {.steps = 40, .tiles = 1, .seed = 11}, .threads = 1});
    const N::TrainResult many = N::train({.train = tiles.train, .recipe = {.steps = 40, .tiles = 1, .seed = 11}, .threads = 7});
    CHECK(std::memcmp(&one.weights, &many.weights, sizeof(N::Weights)) == 0);
    INFO("FNV-1a of the weights: 0x" << std::hex << hash_of(one.weights));
    CHECK(hash_of(one.weights) == 0x93BC5FE94821C04FULL);
}

namespace {
/// Per-cell outputs, `outputs[cell * OUTPUTS + k]`, as a tile's values in row order, each divided by @p divisor:
/// the layout corrections take.
std::vector<float> in_value_order(const std::vector<double>& outputs, std::uint32_t length, double divisor)
{
    const std::uint32_t across = N::cells_across(length);
    std::vector<float> values(N::tile_bytes(length));
    for (std::size_t at = 0; at < values.size(); ++at) {
        const std::size_t pixel = at / N::CHANNELS, x = pixel % length, y = pixel / length;
        const std::size_t cell = (y / N::CELL_SIDE) * across + x / N::CELL_SIDE;
        const std::size_t k = ((y % N::CELL_SIDE) * N::CELL_SIDE + x % N::CELL_SIDE) * N::CHANNELS + at % N::CHANNELS;
        values[at] = static_cast<float>(outputs[cell * N::OUTPUTS + k] / divisor);
    }
    return values;
}
} // namespace

TEST_CASE("The trained model is quantized as it ships: each weight column on the int8 levels of an fp16 scale, each bias fp16", "[Encode_20]")
{
    const Tiles tiles(2, 0);
    const N::TrainResult result = N::train({.train = tiles.train, .recipe = {.steps = 40, .tiles = 1}, .threads = 4});
    const auto check_columns = [](std::span<const float> w, std::uint32_t rows, std::uint32_t cols) {
        for (std::uint32_t col = 0; col < cols; ++col) {
            float largest = 0.0F;
            for (std::uint32_t row = 0; row < rows; ++row) largest = std::max(largest, std::abs(w[std::size_t{row} * cols + col]));
            if (largest == 0.0F) continue;
            const float scale = Iris::File::half_to_float(Iris::File::float_to_half(largest / 127.0F));
            for (std::uint32_t row = 0; row < rows; ++row) {
                const float level = w[std::size_t{row} * cols + col] / scale;
                CHECK(std::abs(level) <= 127.0F + 1e-3F);
                CHECK_THAT(level, Catch::Matchers::WithinAbs(std::nearbyint(level), 1e-3));
            }
        }
    };
    check_columns(result.weights.first, N::INPUTS, N::HIDDEN);
    check_columns(result.weights.second, N::HIDDEN, N::OUTPUTS);
    for (const float b : result.weights.first_bias) CHECK(Iris::File::half_to_float(Iris::File::float_to_half(b)) == b);
    for (const float b : result.weights.second_bias) CHECK(Iris::File::half_to_float(Iris::File::float_to_half(b)) == b);
}

TEST_CASE("The folded graph computes the model's corrections on every cell of a tile, at any tile length", "[Encode_20]")
{
    // IFE 1.1's TILE_LENGTH is any multiple of 4: the model reads a cell and its patch, zero beyond
    // the tile's edge, whatever the edge, and one graph serves every length.
    const std::uint32_t length = GENERATE(TILE_SIDE, 128U, 36U);
    const Tiles tiles(2, 1, length);
    const N::TrainResult result = N::train({.train = tiles.train, .held_out = tiles.held_out, .tile_length = length, .recipe = short_recipe(), .threads = 4});
    INFO("tile length " << length << ": held out decoded " << result.decoded_psnr << " dB, model " << result.model_psnr << " dB");
    CHECK(result.model_psnr > result.decoded_psnr + 1.0);   // two 36-pixel tiles train on 162 cells alone
    const N::ConvGraph graph = N::fold(result.weights);
    const auto& tile = tiles.decoded.back();
    const std::vector<double> model = model_outputs(result.weights, tile, length);
    const std::vector<double> folded = graph_outputs(graph, tile, length);
    double worst = 0.0;
    for (std::size_t at = 0; at < model.size(); ++at) worst = std::max(worst, std::abs(model[at] / N::CELL_FEATURE_SCALE - folded[at]));
    INFO("largest difference, in 0..1: " << worst);
    CHECK(worst < 1e-5);
}

TEST_CASE("A tile length that 4 x 4 cells do not divide is refused, naming it", "[Encode_19]")
{
    const Tiles tiles(1, 0, 128);
    CHECK_THROWS_WITH(N::train({.train = tiles.train, .tile_length = 130, .recipe = short_recipe()}), Catch::Matchers::ContainsSubstring("130 pixels"));
    std::vector<float> features(16);
    CHECK_THROWS_WITH(N::cell_features(tiles.decoded.front(), 0, features), Catch::Matchers::ContainsSubstring("0 pixels"));
}

TEST_CASE("A fit's join waits on every share and answers the first that did not complete", "[Encode_19]")
{
    // Fences from a pool terminated before their tasks ran are settled DISCARDED, the outcome a fit's
    // helper share has when its pool did not run it; Workers::run throws naming it.
    using Outcome = Iris::Async::Fence::Outcome;
    Iris::Async::Pool pool(1);
    const Iris::Async::Fence done = pool.issue_task_with_fence([]() noexcept {});
    pool.wait_until_complete();
    pool.terminate();
    const Iris::Async::Fence discarded = pool.issue_task_with_fence([]() noexcept {});
    const std::vector<Iris::Async::Fence> all_done {done, done};
    const std::vector<Iris::Async::Fence> one_discarded {done, discarded, done};
    CHECK(N::first_unfinished(all_done) == Outcome::COMPLETE);
    CHECK(N::first_unfinished(one_discarded) == Outcome::DISCARDED);
    CHECK(N::first_unfinished({}) == Outcome::COMPLETE);
}

TEST_CASE("fp16 rounding is to nearest, ties to even, and the same on every platform", "[Encode_20]")
{
    // The quantized weights round through IFE's float_to_half, so the pinned weights' hash holds on
    // every platform only while it rounds as below: Iris-Slide pins the rounding it depends on.
    using Iris::File::float_to_half;
    using Iris::File::half_to_float;
    CHECK(float_to_half(1.0F) == 0x3C00);
    CHECK(float_to_half(-2.0F) == 0xC000);
    CHECK(float_to_half(65504.0F) == 0x7BFF);
    CHECK(float_to_half(65520.0F) == 0x7C00);        // past the largest: infinity
    CHECK(float_to_half(0.1F) == 0x2E66);
    CHECK(float_to_half(2049.0F) == 0x6800);         // a tie to the even 2048
    CHECK(float_to_half(2051.0F) == 0x6802);         // a tie to the even 2052
    CHECK(float_to_half(5.9604645e-8F) == 0x0001);   // the smallest subnormal
    CHECK(float_to_half(0.0F) == 0x0000);
    for (std::uint32_t bits = 0; bits < 0x7C00; ++bits)
        CHECK(float_to_half(half_to_float(static_cast<std::uint16_t>(bits))) == bits);
}

TEST_CASE("The model is written as ONNX: IR 10, Conv, Relu, Conv, fp16 tiles in and corrections out, as ONNX Runtime loads it", "[Encode_20]")
{
    const Tiles tiles(2, 0);
    const N::TrainResult result = N::train({.train = tiles.train, .recipe = {.steps = 20, .tiles = 1}, .threads = 2});
    const std::vector<std::uint8_t> model = N::onnx_model(N::fold(result.weights));
    // IR 10 (OnnxThroughOnnx_45.20): ir_version is the ModelProto's field 1, a varint, which ONNX's library writes first.
    REQUIRE(model.size() > 1);
    CHECK(model[0] == 0x08);
    CHECK(model[1] == 10);
    // As ONNX Runtime loads it (OrtReads_45.25): its operators, and the contract's tensors, binary16 [N, 48, H, W].
    const encoder_test::LoadedModel loaded = encoder_test::loaded_model(model);
    CHECK(loaded.ops == std::vector<std::string> {"Conv", "Relu", "Conv"});
    REQUIRE(loaded.inputs.size() == 1);
    REQUIRE(loaded.outputs.size() == 1);
    for (const encoder_test::LoadedTensor& tensor : {loaded.inputs.front(), loaded.outputs.front()}) {
        CHECK(tensor.is_float16);
        CHECK(tensor.sizes == std::vector<std::int64_t> {-1, N::OUTPUTS, -1, -1});
        CHECK(tensor.names == std::vector<std::string> {"N", "", "H", "W"});
    }
    CHECK(loaded.inputs.front().name == "tiles");
    CHECK(loaded.outputs.front().name == "corrections");
    // The four initializers' fp16 values and little more.
    const std::size_t values = std::size_t{N::HIDDEN} * N::OUTPUTS * 9 + N::HIDDEN + std::size_t{N::OUTPUTS} * N::HIDDEN + N::OUTPUTS;
    CHECK(model.size() > values * 2);
    CHECK(model.size() < values * 2 + 1024);
    if (const char* out = std::getenv("IRIS_SLIDE_MODEL_ONNX_OUT")) {   // NOLINT(concurrency-mt-unsafe): read before any thread
        std::ofstream(out, std::ios::binary).write(reinterpret_cast<const char*>(model.data()), static_cast<std::streamsize>(model.size()));
    }
}

// RTM Encode_20
// D41: the folded graph quantized to the integer profile, its integer forward pass and its ONNX.
namespace {

/// A trained model's folded graph quantized on its training tiles, as the encoder quantizes it.
struct Quantized {
    N::TrainResult trained;
    N::QuantizedGraph graph;
};

Quantized quantized_on(const Tiles& tiles, std::uint32_t length = TILE_SIDE)
{
    Quantized made {.trained = N::train({.train = tiles.train, .held_out = tiles.held_out, .tile_length = length, .recipe = short_recipe(), .threads = 4})};
    std::vector<std::span<const std::uint8_t>> calibration;
    for (const N::TrainingTile& tile : tiles.train) calibration.push_back(tile.decoded);
    made.graph = N::quantize(N::fold(made.trained.weights), calibration, length);
    return made;
}

/// ONNX's QLinearConv output for an int32 @p sum: sum x x_scale x w_scale / y_scale, rounded to the
/// nearest, ties to even (the default rounding mode, which std::nearbyint uses), saturated to
/// [@p low, @p high]; computed in real arithmetic from the scales, apart from the encoder's shifts.
double requantized(double sum, double x_scale, double w_scale, double y_scale, double low, double high)
{
    return std::clamp(std::nearbyint(sum * x_scale * w_scale / y_scale), low, high);
}

/// Hidden unit @p j's int32 sum at cell (@p row, @p column) of the quantized graph: its bias and
/// every tap of the 3 x 3 kernel over the cells' uint8 values, zero beyond the tile.
double quantized_first_sum(const N::QuantizedGraph& g, std::span<const std::uint8_t> decoded, std::uint32_t length, std::int64_t across,
                           std::uint32_t j, std::int64_t row, std::int64_t column)
{
    double sum = g.first_bias[j];
    for (std::uint32_t channel = 0; channel < N::OUTPUTS; ++channel)
        for (std::int64_t a = 0; a < N::CONV_SIDE; ++a)
            for (std::int64_t b = 0; b < N::CONV_SIDE; ++b)
                sum += g.first[((std::size_t{j} * N::OUTPUTS + channel) * N::CONV_SIDE + static_cast<std::size_t>(a)) * N::CONV_SIDE + static_cast<std::size_t>(b)] *
                       std::nearbyint(N::EIGHT_BIT * cell_input(decoded, length, across, channel, row + a - CONV_REACH, column + b - CONV_REACH));
    return sum;
}

/// The quantized graph's corrections on @p decoded, as ONNX defines QuantizeLinear of the binary16
/// tiles (each recovered as its uint8 value), QLinearConv over the 3 x 3 graph (every tap, the ones
/// outside the patch included) and DequantizeLinear to binary16, cells row-major, a cell's 48 outputs
/// together.
std::vector<double> quantized_graph_outputs(const N::QuantizedGraph& g, std::span<const std::uint8_t> decoded, std::uint32_t length)
{
    const double x_scale = N::INPUT_SCALE, hidden_scale = std::ldexp(x_scale, g.hidden_exponent), output_scale = std::ldexp(x_scale, g.output_exponent);
    const std::int64_t across = N::cells_across(length);
    std::vector<double> out(std::size_t{N::cells_of(length)} * N::OUTPUTS);
    for (std::int64_t cell = 0; cell < across * across; ++cell) {
        const std::int64_t row = cell / across, column = cell % across;
        std::array<double, N::HIDDEN> hidden {};
        for (std::uint32_t j = 0; j < N::HIDDEN; ++j) {
            const double sum = quantized_first_sum(g, decoded, length, across, j, row, column);
            hidden[j] = requantized(sum, x_scale, std::ldexp(1.0, g.first_exponent[j]), hidden_scale, 0.0, N::HIDDEN_LEVEL_MAX);
        }
        for (std::uint32_t k = 0; k < N::OUTPUTS; ++k) {
            double sum = g.second_bias[k];
            for (std::uint32_t j = 0; j < N::HIDDEN; ++j) sum += g.second[std::size_t{k} * N::HIDDEN + j] * hidden[j];
            // DequantizeLinear at the graph's binary16 scale, its output binary16 (IFE's contract).
            const double level = requantized(sum, hidden_scale, std::ldexp(1.0, g.second_exponent[k]), output_scale, N::OUTPUT_LEVEL_MIN, N::OUTPUT_LEVEL_MAX);
            out[static_cast<std::size_t>(cell) * N::OUTPUTS + k] =
                Iris::File::half_to_float(Iris::File::float_to_half(static_cast<float>(level * double{N::dequantization_scale(g)})));
        }
    }
    return out;
}

/// @p decoded corrected by @p corrections, 0..255, as a viewer adds them before it clamps.
std::vector<float> corrected_by(std::span<const std::uint8_t> decoded, std::span<const float> corrections)
{
    std::vector<float> corrected(decoded.size());
    for (std::size_t at = 0; at < decoded.size(); ++at)
        corrected[at] = std::clamp(static_cast<float>(decoded[at]) + N::EIGHT_BIT * corrections[at], 0.0F, N::EIGHT_BIT);
    return corrected;
}

/// The PSNR of @p corrected against @p source, each value rounded as a viewer rounds it.
double psnr_of(std::span<const float> corrected, std::span<const std::uint8_t> source)
{
    double squared = 0.0;
    for (std::size_t at = 0; at < source.size(); ++at) {
        const double d = std::nearbyint(double{corrected[at]}) - static_cast<double>(source[at]);
        squared += d * d;
    }
    return 10.0 * std::log10(255.0 * 255.0 * static_cast<double>(source.size()) / squared);
}

} // namespace

TEST_CASE("The quantized graph keeps D41's profile: int8 weights, every shift 0 to 31, every sum below 2^24, nothing outside the patch",
          "[Encode_20]")
{
    const Tiles tiles(2, 1);
    const N::QuantizedGraph g = quantized_on(tiles).graph;
    for (std::uint32_t j = 0; j < N::HIDDEN; ++j) {
        INFO("hidden unit " << j);
        CHECK(N::hidden_shift(g, j) >= 0);
        CHECK(N::hidden_shift(g, j) <= N::MAX_SHIFT);
        std::int64_t bound = std::abs(std::int64_t{g.first_bias[j]});
        for (std::size_t at = 0; at < std::size_t{N::OUTPUTS} * N::CONV_SIDE * N::CONV_SIDE; ++at) {
            const std::int8_t w = g.first[std::size_t{j} * N::OUTPUTS * N::CONV_SIDE * N::CONV_SIDE + at];
            CHECK(w >= -N::WEIGHT_LEVEL);
            bound += std::abs(std::int64_t{w}) * N::HIDDEN_LEVEL_MAX;
        }
        CHECK(bound < N::SUM_BOUND);
    }
    for (std::uint32_t k = 0; k < N::OUTPUTS; ++k) {
        CHECK(N::output_shift(g, k) >= 0);
        CHECK(N::output_shift(g, k) <= N::MAX_SHIFT);
    }
    // The folded graph's 3 x 3 kernel reads only each cell's 8 x 8 patch: its other taps stay zero.
    const N::ConvGraph folded = N::fold(quantized_on(tiles).trained.weights);
    for (std::size_t at = 0; at < folded.first.size(); ++at)
        if (folded.first[at] == 0.0F) CHECK(g.first[at] == 0);
}

#if IRIS_SLIDE_ONNX_RUNTIME
TEST_CASE("ONNX Runtime's run of the quantized graph is ONNX's QLinearConv, QLinearConv and DequantizeLinear, value for value",
          "[Encode_20][Encode_29]")
{
    // The encoder's CPU inference is ONNX Runtime's run of the slide's own graph (OrtInference_45.14), and
    // it fits the codebook and picks each cell's entry against these corrections, so the slide's indices are
    // the same bits on every machine only if ONNX Runtime's integer run is exact (D40, D41). The reference
    // is ONNX's arithmetic over the 3 x 3 graph, written in this test apart from ONNX Runtime.
    const std::uint32_t length = GENERATE(TILE_SIDE, 36U);
    const Tiles tiles(2, 1, length);
    const N::QuantizedGraph g = quantized_on(tiles, length).graph;
    const auto& tile = tiles.decoded.back();
    std::vector<float> corrections(tile.size());
    const std::vector<std::uint8_t> onnx = N::onnx_model(g);
    const IrisSlide::OnnxModel session(onnx, length, IrisSlide::OnnxDevice::CPU);
    session.run(tile, corrections);
    // A batch that is not whole tiles is refused naming the sizes, nothing run.
    std::vector<float> short_corrections(tile.size() - 1);
    CHECK_THROWS_WITH(session.run(std::span(tile).first(tile.size() - 1), short_corrections),
                      Catch::Matchers::ContainsSubstring("whole tiles of " + std::to_string(tile.size()) + " bytes each"));
    const std::vector<double> expected = quantized_graph_outputs(g, tile, length);
    const std::uint32_t across = N::cells_across(length);
    std::size_t differing = 0;
    for (std::size_t at = 0; at < corrections.size(); ++at) {
        const std::size_t pixel = at / N::CHANNELS, x = pixel % length, y = pixel / length;
        const std::size_t cell = (y / N::CELL_SIDE) * across + x / N::CELL_SIDE;
        const std::size_t k = ((y % N::CELL_SIDE) * N::CELL_SIDE + x % N::CELL_SIDE) * N::CHANNELS + at % N::CHANNELS;
        if (double{corrections[at]} != static_cast<double>(static_cast<float>(expected[cell * N::OUTPUTS + k]))) ++differing;
    }
    INFO("tile length " << length);
    CHECK(differing == 0);
}
#endif

#if IRIS_SLIDE_ONNX_RUNTIME
TEST_CASE("ONNX Runtime's run of the fp16 graph agrees with the model's arithmetic within the bar validation keeps", "[Encode_20][Encode_24]")
{
    // The fp16 model's inference is ONNX Runtime's run of its folded graph in binary16, which rounds where the
    // model's arithmetic (model_outputs, in double) does not: held to ONNX_RUNTIME_AGREEMENT (D39, D46's
    // amendment: two levels on Linux arm64, whose ONNX Runtime computes fp16 natively), and printed.
    const Tiles tiles(2, 1);
    const N::Weights weights = N::train({.train = tiles.train, .held_out = tiles.held_out, .tile_length = TILE_SIDE,
                                         .recipe = short_recipe(), .threads = 4}).weights;
    const auto& tile = tiles.decoded.back();
    const std::vector<float> expected = in_value_order(model_outputs(weights, tile, TILE_SIDE), TILE_SIDE, N::CELL_FEATURE_SCALE);
    const std::vector<std::uint8_t> onnx = N::onnx_model(N::fold(weights));
    const IrisSlide::OnnxModel session(onnx, TILE_SIDE, IrisSlide::OnnxDevice::CPU);
    std::vector<float> ran(tile.size());
    session.run(tile, ran);
    float largest = 0.F;
    for (std::size_t at = 0; at < ran.size(); ++at) largest = std::max(largest, std::abs(ran[at] - expected[at]));
    std::printf("ONNX Runtime's fp16 run against the model's arithmetic: largest difference %.6f (%.3f 8-bit levels)\n", double(largest),
                double(largest) * 255.0);
    CHECK(largest < IrisSlide::ONNX_RUNTIME_AGREEMENT);
}
#endif

TEST_CASE("The quantized model corrects held-out tiles about as well as the fp16 model it was made from", "[Encode_20]")
{
    const Tiles tiles(3, 1);
    const Quantized q = quantized_on(tiles);
    const N::TrainingTile& held = tiles.held_out.front();
    // The fp16 model's corrections and the quantized graph's, each from the test's own transcription of the
    // model's arithmetic (model_outputs, quantized_graph_outputs), in the tile's value order.
    const std::vector<float> fp16 = in_value_order(model_outputs(q.trained.weights, held.decoded, TILE_SIDE), TILE_SIDE, N::CELL_FEATURE_SCALE);
    const std::vector<float> integer = in_value_order(quantized_graph_outputs(q.graph, held.decoded, TILE_SIDE), TILE_SIDE, 1.0);
    const double decoded = psnr_of(corrected_by(held.decoded, std::vector<float>(held.decoded.size())), held.source);
    const double fp16_psnr = psnr_of(corrected_by(held.decoded, fp16), held.source);
    const double integer_psnr = psnr_of(corrected_by(held.decoded, integer), held.source);
    INFO("held out: decoded " << decoded << " dB, fp16 model " << fp16_psnr << " dB, quantized " << integer_psnr << " dB");
    CHECK(fp16_psnr > decoded + 3.0);
    CHECK(integer_psnr > fp16_psnr - 0.25);
}

TEST_CASE("The quantized model is written as ONNX inside the contract's binary16 tensors: QuantizeLinear, QLinearConv, QLinearConv, "
          "DequantizeLinear",
          "[Encode_20]")
{
    const Tiles tiles(2, 0);
    const std::vector<std::uint8_t> model = N::onnx_model(quantized_on(tiles).graph);
    // IR 10 (OnnxThroughOnnx_45.20): ir_version is the ModelProto's field 1, a varint, which ONNX's library writes first.
    REQUIRE(model.size() > 1);
    CHECK(model[0] == 0x08);
    CHECK(model[1] == 10);
    // As ONNX Runtime loads it (OrtReads_45.25): no Relu, since the hidden layer's uint8 clamp is its ReLU.
    const encoder_test::LoadedModel loaded = encoder_test::loaded_model(model);
    CHECK(loaded.ops == std::vector<std::string> {"QuantizeLinear", "QLinearConv", "QLinearConv", "DequantizeLinear"});
    REQUIRE(loaded.inputs.size() == 1);
    REQUIRE(loaded.outputs.size() == 1);
    CHECK(loaded.inputs.front().name == "tiles");
    CHECK(loaded.outputs.front().name == "corrections");
    CHECK(loaded.inputs.front().is_float16);
    CHECK(loaded.outputs.front().is_float16);
    // The int8 weights, each output's int32 bias and float32 scale, and the graph's nodes, names and
    // scalar initializers around them, which take under GRAPH_FRAMING bytes.
    constexpr std::size_t WEIGHT_TAPS = std::size_t{N::CONV_SIDE} * N::CONV_SIDE, OUTPUT_WORDS = 2 * sizeof(std::int32_t), GRAPH_FRAMING = 1536;
    const std::size_t values = std::size_t{N::HIDDEN} * N::OUTPUTS * WEIGHT_TAPS + std::size_t{N::OUTPUTS} * N::HIDDEN + (N::HIDDEN + N::OUTPUTS) * OUTPUT_WORDS;
    CHECK(model.size() > values);
    CHECK(model.size() < values + GRAPH_FRAMING);
}

// Opt-in (hidden): the C++ trainer on a real slide's training window against a reference PyTorch
// run: IRIS_SLIDE_MODEL_DECODED is the window's decoded RGB (64 tiles in row order, as a viewer
// draws them before its slot format), IRIS_SLIDE_MODEL_SOURCE its lossless .npy; the
// held-out tiles are every fourth, as the reference run, kept privately, holds them out. Writes the ONNX to
// IRIS_SLIDE_MODEL_ONNX_OUT when set.
TEST_CASE("The C++ trainer on a real slide's training window, against the research's", "[.][Encode_19][model_real]")
{
    const char* decoded_path = std::getenv("IRIS_SLIDE_MODEL_DECODED");   // NOLINT(concurrency-mt-unsafe)
    const char* source_path = std::getenv("IRIS_SLIDE_MODEL_SOURCE");     // NOLINT(concurrency-mt-unsafe)
    REQUIRE(decoded_path != nullptr);
    REQUIRE(source_path != nullptr);
    const auto read = [](const char* path) {
        std::ifstream file(path, std::ios::binary);
        return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    };
    const std::vector<std::uint8_t> decoded = read(decoded_path);
    std::vector<std::uint8_t> source = read(source_path);
    // A .npy's header: magic, version, a little-endian u16 length, the header text.
    REQUIRE(source.size() > 10);
    const std::size_t header = 10 + (std::size_t{source[8]} | (std::size_t{source[9]} << 8U));
    source.erase(source.begin(), source.begin() + static_cast<std::ptrdiff_t>(header));
    REQUIRE(decoded.size() == source.size());
    const std::size_t bytes = N::tile_bytes(TILE_SIDE);
    const std::size_t count = decoded.size() / bytes;
    std::vector<N::TrainingTile> train, held;
    for (std::size_t t = 0; t < count; ++t) {
        const N::TrainingTile tile {.decoded = std::span(decoded).subspan(t * bytes, bytes), .source = std::span(source).subspan(t * bytes, bytes)};
        (t % 4 == 0 ? held : train).push_back(tile);
    }
    const unsigned threads = std::max(1U, std::thread::hardware_concurrency() / 2);
    const auto started = std::chrono::steady_clock::now();
    const N::TrainResult result = N::train({.train = train, .held_out = held, .threads = threads});
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    std::printf("C++ trainer: held-out decoded %.3f dB, model %.3f dB (%zu train, %zu held out, %u threads, %.1f s)\n",
                result.decoded_psnr, result.model_psnr, train.size(), held.size(), threads, seconds);
    if (const char* out = std::getenv("IRIS_SLIDE_MODEL_ONNX_OUT")) {   // NOLINT(concurrency-mt-unsafe)
        const auto model = N::onnx_model(N::fold(result.weights));
        std::ofstream(out, std::ios::binary).write(reinterpret_cast<const char*>(model.data()), static_cast<std::streamsize>(model.size()));
    }
    CHECK(result.model_psnr > result.decoded_psnr);
}

#if IRIS_SLIDE_ONNX_RUNTIME
TEST_CASE("Timing: one 256 tile's inference through ONNX Runtime, and a batch of 8, on one thread", "[.][Encode_28][benchmark]")
{
    // EncodeRateBaseline_45.1: hidden from the default run; prints milliseconds a tile, the best of REPEATS
    // runs, of the encoder's inference (ONNX Runtime's CPU run of the slide's graph), uint8 and fp16.
    constexpr int REPEATS = 20;
    const Tiles tiles(2, 0);
    const Quantized q = quantized_on(tiles);
    for (const bool quantized : {true, false}) {
        const std::vector<std::uint8_t> onnx = quantized ? N::onnx_model(q.graph) : N::onnx_model(N::fold(q.trained.weights));
        const IrisSlide::OnnxModel session(onnx, TILE_SIDE, IrisSlide::OnnxDevice::CPU);
        for (const std::uint32_t count : {1U, 8U}) {
            std::vector<std::uint8_t> batch;
            for (std::uint32_t at = 0; at < count; ++at) batch.insert(batch.end(), tiles.decoded[at % 2].begin(), tiles.decoded[at % 2].end());
            std::vector<float> corrections(batch.size());
            double best = 1e30;
            for (int at = 0; at < REPEATS; ++at) {
                const auto start = std::chrono::steady_clock::now();
                session.run(batch, corrections);
                best = std::min(best, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
            }
            std::printf("ONNX Runtime, %s model: %u tiles of 256, %.3f ms a tile (best of %d)\n", quantized ? "uint8" : "fp16", count,
                        best / count, REPEATS);
        }
    }
    SUCCEED();
}
#endif
