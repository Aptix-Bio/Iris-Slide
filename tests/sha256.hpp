// Copyright (c) 2026 Aptix Bio
//
// RTM Testing_05
// SHA-256 (FIPS 180-4, sections 4.1.2, 4.2.2, 5.1.1, 5.3.3 and 6.2), for the decode goldens' pixel
// hashes (DecodeGoldens_30): the same digest `shasum -a 256`, Python's hashlib and CMake's
// file(SHA256) give, so a pin can be checked by any of them. No library in vcpkg.json offers one.
// Checked against NIST's examples in tests/decode_goldens_test.cpp.
#ifndef IrisSlideTestSha256_hpp
#define IrisSlideTestSha256_hpp
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

namespace sha256_test {
class Sha256 {
public:
    void update(std::span<const std::uint8_t> bytes)
    {
        for (const std::uint8_t byte : bytes) {
            _block[_filled++] = byte;
            if (_filled == _block.size()) { compress(); _filled = 0; }
        }
        _length += bytes.size();
    }
    /// The digest as 64 lower-case hexadecimal digits; the object is spent afterwards.
    std::string hex()
    {
        const std::uint64_t bits = _length * 8;
        const std::uint8_t one = 0x80, zero = 0x00;
        update({&one, 1});
        while (_filled != 56) update({&zero, 1});
        for (int shift = 56; shift >= 0; shift -= 8) {
            const auto byte = static_cast<std::uint8_t>(bits >> shift);
            update({&byte, 1});
        }
        static constexpr char DIGITS[] = "0123456789abcdef";
        std::string out;
        for (const std::uint32_t word : _state)
            for (int shift = 28; shift >= 0; shift -= 4) out += DIGITS[(word >> shift) & 0xF];
        return out;
    }
private:
    static constexpr std::array<std::uint32_t, 64> K {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
    static constexpr std::uint32_t rotr(std::uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
    void compress()
    {
        std::array<std::uint32_t, 64> w {};
        for (std::size_t t = 0; t < 16; ++t)
            w[t] = std::uint32_t{_block[4 * t]} << 24 | std::uint32_t{_block[4 * t + 1]} << 16 |
                   std::uint32_t{_block[4 * t + 2]} << 8 | std::uint32_t{_block[4 * t + 3]};
        for (std::size_t t = 16; t < 64; ++t) {
            const std::uint32_t s0 = rotr(w[t - 15], 7) ^ rotr(w[t - 15], 18) ^ (w[t - 15] >> 3);
            const std::uint32_t s1 = rotr(w[t - 2], 17) ^ rotr(w[t - 2], 19) ^ (w[t - 2] >> 10);
            w[t] = w[t - 16] + s0 + w[t - 7] + s1;
        }
        auto [a, b, c, d, e, f, g, h] = _state;
        for (std::size_t t = 0; t < 64; ++t) {
            const std::uint32_t t1 = h + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + K[t] + w[t];
            const std::uint32_t t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
            h = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
        }
        const std::array<std::uint32_t, 8> add {a, b, c, d, e, f, g, h};
        for (std::size_t i = 0; i < 8; ++i) _state[i] += add[i];
    }
    std::array<std::uint32_t, 8> _state {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    std::array<std::uint8_t, 64> _block {};
    std::size_t _filled = 0;
    std::uint64_t _length = 0;
};
} // namespace sha256_test
#endif /* IrisSlideTestSha256_hpp */
