/**
 * @file IrisSlideCodebook.cpp
 * @brief The slide's VQ codebook, fitted by the encoder (CodebookFit_32.9, IndicesInline_32.10).
 *
 * RTM Encode_23
 *
 * Compiled without fused multiply-add (CMakeLists.txt), as the network's training is: every sum keeps
 * its order, so the fit is the same bits everywhere. A cell's choice depends on that cell alone, so
 * the cells are shared among threads in fixed chunks without changing a result.
 *
 * The Iris Slide Encoder is licensed under the MIT software license.
 */
#include "IrisSlideCodebook.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>
#include <thread>

#include "IrisSlideNetwork.hpp"
#include "IrisSlideRans.hpp"

namespace IrisSlide::Codebook {
namespace {

constexpr std::uint32_t CHUNKS = 64;   ///< the cells' fixed shares among threads

constexpr std::uint64_t mix (std::uint64_t key) noexcept
{
    key += 0x9E3779B97F4A7C15ULL;
    key = (key ^ (key >> 30U)) * 0xBF58476D1CE4E5B9ULL;
    key = (key ^ (key >> 27U)) * 0x94D049BB133111EBULL;
    return key ^ (key >> 31U);
}

/// The squared distance between a cell's residual @p r and an entry's code @p c (VALUES each),
/// summed in value order, so every caller gets the same bits.
double squared_distance (const float* r, const double* c) noexcept
{
    double error = 0.0;
    for (std::uint32_t v = 0; v < VALUES; ++v) {
        const double d = static_cast<double>(r[v]) - c[v];
        error += d * d;
    }
    return error;
}

/// The least-cost entry for one cell's residual @p r under @p code and @p bits.
std::uint16_t least_cost (const float* r, std::span<const double> code, std::span<const double> bits, double lambda) noexcept
{
    double best = std::numeric_limits<double>::infinity();
    std::uint16_t pick = 0;
    for (std::size_t e = 0; e < bits.size(); ++e) {
        const double cost = squared_distance(r, &code[e * VALUES]) + lambda * bits[e];
        if (cost < best) { best = cost; pick = static_cast<std::uint16_t>(e); }
    }
    return pick;
}

/// Each cell's least-cost entry under @p code (entries x VALUES, 8-bit units) and @p bits, over the
/// cells in CHUNKS fixed shares, each by whichever thread claims it. The helpers are joined before
/// it returns: the fit is the encoder's, before the main encode, where nothing else waits on it.
void assign (std::span<const float> residuals, std::span<const double> code, std::span<const double> bits, double lambda,
             std::span<std::uint16_t> indices)
{
    const std::size_t cells = residuals.size() / VALUES;
    std::atomic<std::uint32_t> next {0};
    const auto work = [&next, cells, residuals, code, bits, lambda, indices] {
        for (std::uint32_t chunk = next.fetch_add(1); chunk < CHUNKS; chunk = next.fetch_add(1)) {
            const std::size_t first = cells * chunk / CHUNKS, last = cells * (chunk + 1) / CHUNKS;
            for (std::size_t cell = first; cell < last; ++cell) indices[cell] = least_cost(&residuals[cell * VALUES], code, bits, lambda);
        }
    };
    const std::uint32_t threads = std::clamp<std::uint32_t>(std::thread::hardware_concurrency(), 1, CHUNKS);
    std::vector<std::jthread> helpers;
    for (std::uint32_t t = 1; t < threads; ++t) helpers.emplace_back(work);
    work();
}

/// The cell the codebook serves worst under @p indices, the first of them.
std::size_t worst_cell (std::span<const float> residuals, std::span<const double> code, std::span<const std::uint16_t> indices) noexcept
{
    double worst = -1.0;
    std::size_t at = 0;
    for (std::size_t cell = 0; cell < indices.size(); ++cell) {
        const double error = squared_distance(&residuals[cell * VALUES], &code[std::size_t{indices[cell]} * VALUES]);
        if (error > worst) { worst = error; at = cell; }
    }
    return at;
}

/// The bits a count costs while the codebook trains: -log2 of its share, each count one more, so an
/// entry no cell takes yet still costs a finite amount.
std::vector<double> bits_of (std::span<const std::uint64_t> counts, std::uint64_t cells)
{
    std::vector<double> bits(counts.size());
    const double total = static_cast<double>(cells) + static_cast<double>(counts.size());
    for (std::size_t e = 0; e < counts.size(); ++e) bits[e] = -log2_of((static_cast<double>(counts[e]) + 1.0) / total);
    return bits;
}

} // namespace

double log2_of (double value) noexcept
{
    // value = m 2^e with m in [1, 2), exactly (frexp only moves the exponent); then ln m as
    // 2 atanh((m - 1) / (m + 1)), whose argument is below 1/3, summed to its 41st power.
    int exponent = 0;
    const double m = std::frexp(value, &exponent) * 2.0;
    --exponent;
    const double t = (m - 1.0) / (m + 1.0), t2 = t * t;
    double power = t, sum = 0.0;
    for (int n = 1; n <= 41; n += 2) {
        sum = sum + power / static_cast<double>(n);
        power = power * t2;
    }
    constexpr double LN2 = 0.69314718055994530942;
    return static_cast<double>(exponent) + 2.0 * sum / LN2;
}

namespace {
/// Moves each entry of @p code after entry 0 to the mean of the cells @p indices give it, summed in
/// cell order, and counts them into @p counts; an entry no cell takes is seeded again from the cell
/// the codebook serves worst, the first of them.
void update_entries (std::span<const float> residuals, std::span<const std::uint16_t> indices, std::vector<double>& code,
                     std::vector<std::uint64_t>& counts)
{
    std::vector<double> sums(code.size(), 0.0);
    std::fill(counts.begin(), counts.end(), 0);
    for (std::size_t cell = 0; cell < indices.size(); ++cell) {
        const std::uint16_t e = indices[cell];
        ++counts[e];
        for (std::uint32_t v = 0; v < VALUES; ++v) sums[std::size_t{e} * VALUES + v] += residuals[cell * VALUES + v];
    }
    for (std::size_t e = 1; e < counts.size(); ++e) {
        if (counts[e] == 0) {
            const std::size_t worst = worst_cell(residuals, code, indices);
            for (std::uint32_t v = 0; v < VALUES; ++v) code[e * VALUES + v] = residuals[worst * VALUES + v];
            continue;
        }
        for (std::uint32_t v = 0; v < VALUES; ++v) code[e * VALUES + v] = sums[e * VALUES + v] / static_cast<double>(counts[e]);
    }
}
} // namespace

Fitted fit (std::span<const float> residuals, std::uint32_t entries, double lambda, std::uint64_t seed)
{
    if (entries < RANS_SYMBOLS_MIN || entries > (std::uint32_t{1} << RANS_PRECISION_MAX))
        throw std::invalid_argument("a codebook of " + std::to_string(entries) + " entries; 2 to 65,536");
    if (residuals.empty() || residuals.size() % VALUES != 0)
        throw std::invalid_argument("residuals of " + std::to_string(residuals.size()) + " values, not a positive multiple of " + std::to_string(VALUES));
    if (!std::isfinite(lambda) || lambda < 0.0) throw std::invalid_argument("a lambda of " + std::to_string(lambda) + "; finite and at least 0");
    const std::size_t cells = residuals.size() / VALUES;

    // The first codes, k-means++ (Arthur and Vassilvitskii 2007): entry 0 zero, then each next a cell
    // drawn in proportion to its squared distance from the nearest code so far, so a faint correction
    // a few cells share is seeded as surely as a loud one. The distances are kept and lowered as each
    // code is added, in cell order.
    std::vector<double> code(std::size_t{entries} * VALUES, 0.0);
    std::vector<double> nearest(cells), cumulative(cells);
    for (std::size_t cell = 0; cell < cells; ++cell) {
        double energy = 0.0;
        for (std::uint32_t v = 0; v < VALUES; ++v) energy += static_cast<double>(residuals[cell * VALUES + v]) * residuals[cell * VALUES + v];
        nearest[cell] = energy;   // from entry 0
    }
    for (std::uint32_t e = 1; e < entries; ++e) {
        double total = 0.0;
        for (std::size_t cell = 0; cell < cells; ++cell) cumulative[cell] = total = total + nearest[cell];
        const double draw = static_cast<double>(mix(mix(seed) ^ e) >> 11U) * (1.0 / 9007199254740992.0) * total;
        const auto at = static_cast<std::size_t>(std::upper_bound(cumulative.begin(), cumulative.end(), draw) - cumulative.begin());
        const std::size_t chosen = std::min(at, cells - 1);
        for (std::uint32_t v = 0; v < VALUES; ++v) code[std::size_t{e} * VALUES + v] = residuals[chosen * VALUES + v];
        for (std::size_t cell = 0; cell < cells; ++cell)
            nearest[cell] = std::min(nearest[cell], squared_distance(&residuals[cell * VALUES], &code[std::size_t{e} * VALUES]));
    }

    std::vector<std::uint16_t> indices(cells, 0);
    std::vector<double> bits(entries, log2_of(static_cast<double>(entries)));
    std::vector<std::uint64_t> counts(entries, 0);
    for (std::uint32_t iteration = 0; iteration < ITERATIONS; ++iteration) {
        assign(residuals, code, bits, lambda, indices);
        update_entries(residuals, indices, code, counts);
        bits = bits_of(counts, cells);
    }

    // As stored: fp16 values, and the final assignment's counts as the rANS table.
    Fitted fitted {.entries = entries};
    fitted.values.resize(code.size());
    for (std::size_t at = 0; at < code.size(); ++at)
        fitted.values[at] = at < VALUES ? std::uint16_t {0} : Network::to_half(static_cast<float>(code[at]));
    fitted.applied.resize(code.size());
    for (std::size_t at = 0; at < code.size(); ++at) fitted.applied[at] = Network::from_half(fitted.values[at]);
    assign(residuals, fitted.applied, bits, lambda, indices);
    std::fill(counts.begin(), counts.end(), 0);
    for (const std::uint16_t e : indices) ++counts[e];
    fitted.precision = rans_precision_for(entries);
    fitted.frequencies = rans_frequencies_from_counts(counts, fitted.precision);
    fitted.bits.resize(entries);
    for (std::uint32_t e = 0; e < entries; ++e)
        fitted.bits[e] = static_cast<double>(fitted.precision) - log2_of(static_cast<double>(fitted.frequencies[e]));
    return fitted;
}

std::size_t choose (const Fitted& codebook, std::span<const float> residuals, double lambda, std::span<std::uint16_t> indices) noexcept
{
    const std::size_t cells = residuals.size() / VALUES;
    std::size_t corrected = 0;
    for (std::size_t cell = 0; cell < cells; ++cell) {
        const float* r = &residuals[cell * VALUES];
        double best = std::numeric_limits<double>::infinity();
        std::uint16_t pick = 0;
        for (std::uint32_t e = 0; e < codebook.entries; ++e) {
            double error = 0.0;
            for (std::uint32_t v = 0; v < VALUES; ++v) {
                const double d = static_cast<double>(r[v]) - codebook.applied[std::size_t{e} * VALUES + v];
                error += d * d;
            }
            const double cost = error + lambda * codebook.bits[e];
            if (cost < best) { best = cost; pick = static_cast<std::uint16_t>(e); }
        }
        indices[cell] = pick;
        if (pick != 0) ++corrected;
    }
    return corrected;
}

} // namespace IrisSlide::Codebook
