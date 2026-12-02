/**
 * @file IrisSlideCipherConstants.hpp
 * @brief Stand-ins for the Iris File Extension's cipher constants (its 1.1 draft's model_contracts,
 * codebook_roles, codebook_dtypes and cipher_streams), with the names, underlying types and values
 * its generator emits, in its namespace, so code written against them reads as it will against the
 * generated ones. This file is deleted when Iris-Slide builds against the Iris File Extension that
 * generates them; nothing else changes then.
 */
#ifndef IrisSlideCipherConstants_hpp
#define IrisSlideCipherConstants_hpp
#include <cstdint>

namespace Iris::File::constants {
// RTM Api_08
/// The contract a cipher's ONNX model follows: the tensors a viewer passes in and reads out.
enum class ModelContracts : std::uint16_t {
    MODEL_CONTRACT_UNDEFINED = 0,          ///< names no contract: no model
    MODEL_CONTRACT_RGB_CORRECTIONS = 1,    ///< decoded RGB in 0..1, in 4 x 4 cells, in; a correction for each value out, the sum clamped to 0..1
};
/// How a viewer applies the codebook entry a cell takes.
enum class CodebookRoles : std::uint8_t {
    CODEBOOK_ROLE_UNDEFINED = 0,           ///< names no role: no codebook
    CODEBOOK_ROLE_ADDED_AFTER_MODEL = 1,   ///< added to the model's corrections for the cell before the clamp
};
/// How each value of a codebook is stored.
enum class CodebookDtypes : std::uint8_t {
    CODEBOOK_DTYPE_UNDEFINED = 0,          ///< names no type: no codebook
    CODEBOOK_INT8 = 1,                     ///< a signed 8-bit integer, times SCALE
    CODEBOOK_FP16 = 2,                     ///< an IEEE 754 binary16, used as stored
};
/// The format of a tile's cipher stream.
enum class CipherStreams : std::uint16_t {
    CIPHER_STREAM_UNDEFINED = 0,           ///< names no format: the tiles carry no streams
    CIPHER_STREAM_VQ_INDICES = 1,          ///< the codebook entry each 4 x 4 cell takes, cells row by row
};
} // namespace Iris::File::constants

#endif /* IrisSlideCipherConstants_hpp */
