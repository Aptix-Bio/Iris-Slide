/**
 * @file IrisSlideEncoderFit.cpp
 * @brief What the encoder does for a slide's cipher (NetworkTraining_32).
 *
 * RTM Encode_21, Encode_22, Encode_23
 *
 * The Iris Slide Encoder is licensed under the MIT software license.
 */
#include "IrisSlidePriv.hpp"
#include "IrisSlideEncoderFit.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>

#include "IrisSlideFidelity.hpp"
#include "IrisSlideNetwork.hpp"

namespace IrisSlide {
namespace {
using Network::CELL_SIDE;
using Network::EIGHT_BIT;
constexpr std::uint32_t GLASS_LUMINANCE = 220;   ///< a pixel this bright and this grey is bare glass, which a tissue score skips
constexpr std::uint32_t GLASS_SPREAD    = 20;

/// The residual of each cell of a tile, cells row-major, a cell's 48 values its pixels in row order,
/// RGB together: the source less the decoded value corrected by @p corrections, clamped to 0..255.
void cell_residuals (std::span<const std::uint8_t> decoded, std::span<const std::uint8_t> source, std::span<const float> corrections,
                     std::uint32_t length, float* out) noexcept
{
    const std::size_t across = Network::cells_across(length);
    for (std::size_t at = 0; at < std::size_t{length} * length * Network::CHANNELS; ++at) {
        const std::size_t pixel = at / Network::CHANNELS, x = pixel % length, y = pixel / length;
        const std::size_t cell = (y / CELL_SIDE) * across + x / CELL_SIDE, value = ((y % CELL_SIDE) * CELL_SIDE + x % CELL_SIDE) * Network::CHANNELS + at % Network::CHANNELS;
        const float corrected = std::clamp(static_cast<float>(decoded[at]) + EIGHT_BIT * corrections[at], 0.0F, EIGHT_BIT);
        out[cell * Codebook::VALUES + value] = static_cast<float>(source[at]) - corrected;
    }
}

} // namespace

NetworkModel model_of (const Network::Weights& weights)
{
    NetworkModel model;
    const auto model_bytes = Network::onnx_model(Network::fold(weights));
    model.onnx.assign(model_bytes.begin(), model_bytes.end());
    model.correct = [weights](std::span<const std::uint8_t> decoded, std::uint32_t length, std::span<float> corrections) -> Result {
        try {
            Network::tile_corrections(weights, decoded, length, corrections);
            return Result::success();
        } catch (const std::exception& e) {
            return codec_failure(SlideError::ENCODER_FAILED, e.what());
        }
    };
    return model;
}

std::vector<float> corrections_of (const NetworkModel& model, std::span<const std::uint8_t> decoded, std::uint32_t tile_length)
{
    std::vector<float> corrections(decoded.size());
    const Result inferred = model.correct(decoded, tile_length, corrections);
    if (inferred.failed()) throw std::runtime_error("the slide's network inference failed: " + inferred.message);
    return corrections;
}

std::vector<std::uint8_t> drawn_tile (std::span<const std::uint8_t> decoded, std::span<const float> corrections,
                                      const Codebook::Fitted* codebook, std::span<const std::uint16_t> indices,
                                      std::uint32_t tile_length)
{
    const std::size_t across = Network::cells_across(tile_length), bytes = Network::tile_bytes(tile_length);
    if (decoded.size() != bytes || corrections.size() != bytes || (codebook && indices.size() != Network::cells_of(tile_length)))
        throw std::invalid_argument("a drawn tile of length " + std::to_string(tile_length) + " from " + std::to_string(decoded.size()) +
                                    " values, " + std::to_string(corrections.size()) + " corrections and " +
                                    std::to_string(indices.size()) + " indices");
    std::vector<std::uint8_t> drawn(bytes);
    for (std::size_t at = 0; at < bytes; ++at) {
        const std::size_t pixel = at / Network::CHANNELS, x = pixel % tile_length, y = pixel / tile_length;
        double value = static_cast<double>(decoded[at]) + Fidelity::PEAK * static_cast<double>(corrections[at]);
        if (codebook) {
            const std::size_t cell = (y / CELL_SIDE) * across + x / CELL_SIDE, place = ((y % CELL_SIDE) * CELL_SIDE + x % CELL_SIDE) * Network::CHANNELS + at % Network::CHANNELS;
            value += codebook->applied[std::size_t{indices[cell]} * Codebook::VALUES + place];
        }
        drawn[at] = static_cast<std::uint8_t>(std::lround(std::clamp(value, 0.0, Fidelity::PEAK)));
    }
    return drawn;
}

void check_cipher (const EncoderCipher& cipher)
{
    if (static_cast<std::uint8_t>(cipher.network) > static_cast<std::uint8_t>(EncoderNetwork::NETWORK_CALLER))
        throw std::runtime_error("network " + std::to_string(static_cast<int>(cipher.network)) + " is not one EncoderNetwork names");
    switch (cipher.network) {
        case EncoderNetwork::NETWORK_NONE:
        case EncoderNetwork::NETWORK_REFERENCE:
            if (cipher.trainer) throw std::runtime_error("a trainer was given with a network other than NETWORK_CALLER; it would not be called");
            break;
        case EncoderNetwork::NETWORK_CALLER:
            if (!cipher.trainer) throw std::runtime_error("NETWORK_CALLER was asked for with no trainer");
            break;
    }
    if (cipher.network == EncoderNetwork::NETWORK_NONE) return;
    if (cipher.codebook_entries == 1 || cipher.codebook_entries > RANS_SYMBOLS_MAX)
        throw std::runtime_error("a codebook of " + std::to_string(cipher.codebook_entries) + " entries; 0 for none, or " +
                                 std::to_string(RANS_SYMBOLS_MIN) + " to " + std::to_string(RANS_SYMBOLS_MAX));
    if (!std::isfinite(cipher.codebook_lambda) || cipher.codebook_lambda < 0.F)
        throw std::runtime_error("a codebook lambda of " + std::to_string(cipher.codebook_lambda) + "; finite and at least 0");
    if (cipher.samples == 0) throw std::runtime_error("0 samples to train the slide's network on");
    if (cipher.validate && !is_validation_built())
        throw std::runtime_error("validate was asked for in a build without ONNX Runtime; configure with IRIS_SLIDE_VALIDATION=ON");
}

bool is_validation_built () noexcept
{
#if IRIS_SLIDE_VALIDATION
    return true;
#else
    return false;
#endif
}

double tissue_score (std::span<const std::uint8_t> rgba, std::uint32_t length) noexcept
{
    const auto luminance = [rgba](std::size_t pixel) {
        const std::uint8_t* p = &rgba[pixel * RGBA_BYTES];
        // ITU-R BT.601's luma weights, in thousandths, so the sum stays in integers
        constexpr std::uint32_t RED = 299U, GREEN = 587U, BLUE = 114U, THOUSANDTHS = 1000U;
        return (RED * p[0] + GREEN * p[1] + BLUE * p[2]) / THOUSANDTHS;
    };
    const auto is_glass = [rgba, luminance](std::size_t pixel) {
        const std::uint8_t* p = &rgba[pixel * RGBA_BYTES];
        const std::uint8_t high = std::max({p[0], p[1], p[2]}), low = std::min({p[0], p[1], p[2]});
        return luminance(pixel) >= GLASS_LUMINANCE && static_cast<std::uint32_t>(high - low) < GLASS_SPREAD;
    };
    std::uint64_t steps = 0;
    for (std::uint32_t y = 0; y + 1 < length; ++y)
        for (std::uint32_t x = 0; x + 1 < length; ++x) {
            const std::size_t at = std::size_t{y} * length + x;
            if (is_glass(at)) continue;
            const auto here = static_cast<std::int64_t>(luminance(at));
            steps += static_cast<std::uint64_t>(std::abs(here - static_cast<std::int64_t>(luminance(at + 1))) +
                                                std::abs(here - static_cast<std::int64_t>(luminance(at + length))));
        }
    return static_cast<double>(steps) / (static_cast<double>(length) * length);
}

std::vector<std::uint8_t> rgb_of (std::span<const std::uint8_t> rgba)
{
    std::vector<std::uint8_t> rgb(rgba.size() / RGBA_BYTES * Network::CHANNELS);
    for (std::size_t pixel = 0; pixel < rgba.size() / RGBA_BYTES; ++pixel)
        for (std::size_t ch = 0; ch < Network::CHANNELS; ++ch) rgb[pixel * Network::CHANNELS + ch] = rgba[pixel * RGBA_BYTES + ch];
    return rgb;
}

NetworkTrainer reference_trainer ()
{
    return [](const NetworkTrainingInfo& info, NetworkTrained trained) {
        NetworkModel model;
        try {
            const auto to_tiles = [](std::span<const NetworkSample> samples) {
                std::vector<Network::TrainingTile> tiles;
                for (const NetworkSample& s : samples) tiles.push_back({.decoded = s.decoded, .source = s.source});
                return tiles;
            };
            const auto train = to_tiles(info.train), held = to_tiles(info.held_out);
            const Network::TrainResult result = Network::train({.train = train, .held_out = held, .tile_length = info.tile_length,
                                                                .threads = std::max(1U, info.concurrency)});
            model = model_of(result.weights);
        } catch (const std::exception& e) {
            trained(codec_failure(SlideError::ENCODER_FAILED, std::string("the reference network did not train: ") + e.what()), {});
            return;
        }
        trained(Result::success(), std::move(model));
    };
}


CipherCodebook fit_cipher_codebook (const NetworkModel& model, std::span<const NetworkSample> train, std::uint32_t tile_length,
                                    std::uint32_t entries, double lambda, std::uint32_t threads)
{
    const std::size_t cells = Network::cells_of(tile_length);
    std::vector<float> residuals(train.size() * cells * Codebook::VALUES);
    for (std::size_t t = 0; t < train.size(); ++t) {
        const auto corrections = corrections_of(model, train[t].decoded, tile_length);
        cell_residuals(train[t].decoded, train[t].source, corrections, tile_length, &residuals[t * cells * Codebook::VALUES]);
    }
    Codebook::Fitted fitted = Codebook::fit(residuals, entries, lambda, Codebook::SEED, threads);
    RansTable table(fitted.precision, fitted.frequencies);
    return {.fitted = std::move(fitted), .table = std::move(table)};
}

CodedTile code_tile (const CipherCodebook& codebook, std::span<const float> corrections, std::span<const std::uint8_t> decoded,
                     std::span<const std::uint8_t> source, std::uint32_t tile_length, double lambda, std::uint8_t lanes)
{
    const std::size_t cells = Network::cells_of(tile_length);
    std::vector<float> residuals(cells * Codebook::VALUES);
    cell_residuals(decoded, source, corrections, tile_length, residuals.data());
    CodedTile coded;
    coded.indices.resize(cells);
    if (Codebook::choose(codebook.fitted, residuals, lambda, coded.indices) == 0) return coded;   // every cell entry 0: no stream
    std::vector<std::uint8_t> scratch(rans_scratch_bytes(cells, lanes));   // the worst case, a refill a cell
    coded.lanes.resize(lanes);
    encode_rans_lanes(codebook.table, coded.indices, scratch, coded.lanes);
    // The lanes copied into a buffer of their own size, the scratch released with this call.
    std::size_t total = 0;
    for (const auto lane : coded.lanes) total += lane.size();
    coded.bytes.resize(total);
    std::size_t at = 0;
    for (auto& lane : coded.lanes) {
        std::ranges::copy(lane, coded.bytes.begin() + static_cast<std::ptrdiff_t>(at));
        lane = std::span<const std::uint8_t>(coded.bytes.data() + at, lane.size());
        at += lane.size();
    }
    return coded;
}

} // namespace IrisSlide
