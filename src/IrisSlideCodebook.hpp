// Copyright (c) 2026 Aptix Bio
//
/**
 * @file IrisSlideCodebook.hpp
 * @brief The slide's VQ codebook, fitted by the encoder to what the slide's model leaves, and each
 * cell's choice of entry (CodebookFit_32.9, IndicesInline_32.10).
 *
 * RTM Encode_23
 *
 * ARCHITECTURE D34 and D37 (decided 2026-12-02): an entropy-constrained codebook (Chou, Lookabaugh and Gray 1989) of 48-value corrections in 8-bit
 * units, one a 4 x 4 cell, added by a viewer to the model's corrected cell before it clamps. Entry 0
 * is fixed at zero, a cell left as the model made it. Lloyd iterations on the training tiles'
 * residual (the source less the model's corrected cell) move each other entry to the mean of the
 * cells it serves and recount the entries' bits, each cell taking the entry least in squared error
 * plus lambda times the entry's bits. The final counts become the slide's rANS table, and a cell of
 * the main encode takes the entry least in squared error plus lambda times its bits under that table,
 * so the rate the choice pays is the rate the stream codes. As the model's training on the CPU
 * (D40), the fit is the same bits on every platform: double arithmetic in a fixed order, compiled without contraction, with
 * Iris-Slide's own random numbers and logarithm.
 *
 * The Iris Slide Encoder is licensed under the MIT software license.
 */
#ifndef IrisSlideCodebook_hpp
#define IrisSlideCodebook_hpp
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "IrisSlideCell.hpp"   // Model::OUTPUTS, the contract's cell

namespace IrisSlide::Codebook {

constexpr std::uint32_t VALUES     = Model::OUTPUTS;   ///< a cell's values: 16 pixels' RGB, pixels in row order
constexpr std::uint32_t ITERATIONS = 30;   ///< Lloyd iterations
constexpr std::uint64_t SEED       = 0;    ///< the k-means++ seed an encode fits from

/// A fitted codebook: `entries` entries of VALUES corrections in 8-bit units as stored (fp16, entry
/// 0 all zero), the rANS table it is coded with, and each entry's bits under that table.
struct Fitted {
    std::uint32_t              entries = 0;
    std::vector<std::uint16_t> values;        ///< entries x VALUES fp16 bits, the CODEBOOK block's values at MULTIPLIER 1
    std::vector<double>        applied;       ///< the values as a viewer reads them: `values` decoded
    std::uint8_t               precision = 0; ///< the table's probability bits
    std::vector<std::uint16_t> frequencies;   ///< the table's row 0, summing to 2^precision
    std::vector<double>        bits;          ///< log2(2^precision / frequency) for each entry
};

/// Fits @p entries entries at @p lambda to @p residuals (cells x VALUES, 8-bit units, cells in any
/// fixed order), from @p seed, on @p threads threads, which the codebook does not depend on; each value's
/// squared error weighted by @p weights (one a value, 0 to 1) where given (TissueWeighted_47.7), so the entries
/// are the weighted means of their cells. Throws std::invalid_argument for fewer than 2 entries or more
/// than 65,536, no cells, a residual count not a multiple of VALUES, weights of another count, or a lambda
/// not finite and at least 0.
Fitted fit (std::span<const float> residuals, std::uint32_t entries, double lambda, std::uint64_t seed = SEED,
            std::uint32_t threads = 1, std::span<const float> weights = {});

/// Each cell's entry in @p codebook for @p residuals (cells x VALUES, 8-bit units): the least squared
/// error to the entry's stored value, each value's weighted by @p weights where given, plus @p lambda times
/// its bits, ties to the lower entry, into @p indices (one a cell). Returns how many cells take an entry
/// other than 0: none, and the tile stores no stream.
std::size_t choose (const Fitted& codebook, std::span<const float> residuals, double lambda, std::span<std::uint16_t> indices,
                    std::span<const float> weights = {}) noexcept;

/// log2 of @p value (above 0) in plain double arithmetic, so the same on every platform; error below
/// 1e-12.
double log2_of (double value) noexcept;

} // namespace IrisSlide::Codebook
#endif /* IrisSlideCodebook_hpp */
