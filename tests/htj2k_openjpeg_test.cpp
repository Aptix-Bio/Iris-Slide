// Copyright (c) 2026 Aptix Bio
//
// RTM Decode_15
// AgainstOpenJpeg_46.1. Decided 2026-12-11: Iris-Slide decodes HTJ2K on the CPU through vectorized
// Iris::SIMD kernels, which keep every decode on Highway's targets, and checks them against OpenJPEG, a second implementation
// of ITU-T T.800, since it links OpenJPEG; the kernels' own tests against T.800's equations stay
// beside them in Iris-HTJ2K, whose package this test takes them from. OpenJPEG exports no wavelet, so the comparison goes through what it
// does export: it encodes an RGB image losslessly (reversible 5/3 and color transform) with L
// levels at an origin of each parity, and decodes it at every reduced resolution r = 0..L, which is
// the LL band of level r through the inverse color transform and level shift. The kernels make
// the same from the same pixels: the forward color transform and wavelet, then the inverse
// wavelet of level r's LL region over L - r levels, and the inverse color transform. Equal at r = L
// checks the forward wavelet against OpenJPEG's encoder; below it, the inverse against its decoder.
// The images are seeded noise made here, so no slide file is read.
//
// Found while writing it (2026-12-11): OpenJPEG 2.5.4 sizes a reduced image's components as
// ceil((x1 - x0) / 2^r) (src/lib/openjp2/image.c:145, opj_image_comp_header_update), while T.800 B.5,
// and OpenJPEG's own placement of the samples (j2k.c:10452), give a resolution of ceil(x1 / 2^r) -
// ceil(x0 / 2^r). At an odd origin the image it returns is a column or row wider than the
// resolution it decodes: 19 x 15 for 37 x 29 at (3, 5) reduced once, where T.800 gives 18 x 14. The
// kernels follow T.800; the test compares the region T.800 sizes, which OpenJPEG fills from its
// first sample, and checks that OpenJPEG's image is no smaller.
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <random>
#include <span>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include <openjpeg.h>

#include <IrisHtj2k.hpp>

namespace {
constexpr std::uint32_t RGB = Iris::SIMD::channels_of(Iris::SIMD::PixelLayout::RGB);
/// The first image's noise seed; each later case takes the next, so every case's image differs.
constexpr std::uint32_t NOISE_SEED = 20261211;
using Bytes = std::vector<std::uint8_t>;
using Samples = std::vector<std::int32_t>;

struct Case { std::uint32_t width, height, x0, y0, levels; };
// Shapes a frame takes, with odd sizes, both origin parities on each axis and an origin whose
// lower resolutions change parity (3 -> 2 -> 1 -> 1), at as many levels as OpenJPEG accepts.
constexpr Case CASES[] = {
    {64, 64, 0, 0, 5},   {64, 64, 1, 0, 5},   {64, 64, 0, 1, 5},  {64, 64, 1, 1, 5},
    {37, 29, 3, 5, 4},   {257, 31, 0, 7, 4},  {240, 240, 1, 1, 5}, {255, 129, 6, 3, 5},
};

std::int64_t ceil_shift (std::int64_t value, std::uint32_t by) { return (value + (std::int64_t{1} << by) - 1) >> by; }

Bytes noise (std::size_t bytes, std::uint32_t seed)
{
    std::mt19937 draw(seed);
    Bytes values(bytes);
    for (auto& value : values) value = static_cast<std::uint8_t>(draw());
    return values;
}

struct WriteTarget { Bytes bytes; };
OPJ_SIZE_T write_bytes (void* buffer, OPJ_SIZE_T count, void* user)
{
    auto& target = *static_cast<WriteTarget*>(user);
    const auto* bytes = static_cast<const std::uint8_t*>(buffer);
    target.bytes.insert(target.bytes.end(), bytes, bytes + count);
    return count;
}
OPJ_OFF_T skip_written (OPJ_OFF_T count, void* user)
{
    auto& target = *static_cast<WriteTarget*>(user);
    target.bytes.resize(target.bytes.size() + static_cast<std::size_t>(count));
    return count;
}
OPJ_BOOL seek_written (OPJ_OFF_T offset, void* user)
{
    auto& target = *static_cast<WriteTarget*>(user);
    if (static_cast<std::size_t>(offset) > target.bytes.size()) target.bytes.resize(static_cast<std::size_t>(offset));
    return OPJ_TRUE;
}

struct ReadSource { std::span<const std::uint8_t> bytes; std::size_t at = 0; };
OPJ_SIZE_T read_bytes (void* buffer, OPJ_SIZE_T count, void* user)
{
    auto& source = *static_cast<ReadSource*>(user);
    if (source.at >= source.bytes.size()) return static_cast<OPJ_SIZE_T>(-1);   // the end, as opj_stream_read_fn signals it
    const std::size_t taken = std::min<std::size_t>(count, source.bytes.size() - source.at);
    std::memcpy(buffer, source.bytes.data() + source.at, taken);
    source.at += taken;
    return taken;
}
OPJ_OFF_T skip_read (OPJ_OFF_T count, void* user)
{
    auto& source = *static_cast<ReadSource*>(user);
    source.at += static_cast<std::size_t>(count);
    return count;
}
OPJ_BOOL seek_read (OPJ_OFF_T offset, void* user)
{
    static_cast<ReadSource*>(user)->at = static_cast<std::size_t>(offset);
    return OPJ_TRUE;
}

using Image = std::unique_ptr<opj_image_t, decltype(&opj_image_destroy)>;
using Codec = std::unique_ptr<opj_codec_t, decltype(&opj_destroy_codec)>;
using Stream = std::unique_ptr<opj_stream_t, decltype(&opj_stream_destroy)>;

/// OpenJPEG's lossless J2K codestream of @p rgb, the image placed at (x0, y0) on the grid.
Bytes encode_lossless (const Bytes& rgb, const Case& c)
{
    std::array<opj_image_cmptparm_t, RGB> parameters {};
    for (auto& component : parameters) {
        component.dx = component.dy = 1;
        component.w = c.width;
        component.h = c.height;
        component.x0 = c.x0;
        component.y0 = c.y0;
        component.prec = 8;
        component.sgnd = 0;
    }
    Image image(opj_image_create(RGB, parameters.data(), OPJ_CLRSPC_SRGB), &opj_image_destroy);
    REQUIRE(image);
    image->x0 = c.x0;
    image->y0 = c.y0;
    image->x1 = c.x0 + c.width;
    image->y1 = c.y0 + c.height;
    for (std::size_t i = 0; i < std::size_t{c.width} * c.height; ++i)
        for (std::uint32_t ch = 0; ch < RGB; ++ch) image->comps[ch].data[i] = rgb[i * RGB + ch];
    opj_cparameters_t settings;
    opj_set_default_encoder_parameters(&settings);
    settings.irreversible = 0;
    settings.tcp_mct = 1;
    settings.numresolution = static_cast<int>(c.levels) + 1;
    settings.image_offset_x0 = static_cast<int>(c.x0);
    settings.image_offset_y0 = static_cast<int>(c.y0);
    Codec codec(opj_create_compress(OPJ_CODEC_J2K), &opj_destroy_codec);
    REQUIRE(opj_setup_encoder(codec.get(), &settings, image.get()));
    WriteTarget target;
    Stream stream(opj_stream_create(OPJ_J2K_STREAM_CHUNK_SIZE, OPJ_FALSE), &opj_stream_destroy);
    opj_stream_set_user_data(stream.get(), &target, nullptr);
    opj_stream_set_write_function(stream.get(), write_bytes);
    opj_stream_set_skip_function(stream.get(), skip_written);
    opj_stream_set_seek_function(stream.get(), seek_written);
    REQUIRE(opj_start_compress(codec.get(), image.get(), stream.get()));
    REQUIRE(opj_encode(codec.get(), stream.get()));
    REQUIRE(opj_end_compress(codec.get(), stream.get()));
    return target.bytes;
}

/// A decode as interleaved RGB8 of `width` x `height` pixels, its rows `stride` pixels apart.
struct Decoded { Bytes rgb; std::uint32_t width, height, stride; };
/// OpenJPEG's decode of @p codestream with its `reduce` highest resolutions discarded
/// (opj_dparameters_t::cp_reduce), at the size OpenJPEG gives its image.
Decoded decode_reduced (const Bytes& codestream, std::uint32_t reduce)
{
    opj_dparameters_t settings;
    opj_set_default_decoder_parameters(&settings);
    settings.cp_reduce = reduce;
    Codec codec(opj_create_decompress(OPJ_CODEC_J2K), &opj_destroy_codec);
    REQUIRE(opj_setup_decoder(codec.get(), &settings));
    ReadSource source {.bytes = codestream};
    Stream stream(opj_stream_create(OPJ_J2K_STREAM_CHUNK_SIZE, OPJ_TRUE), &opj_stream_destroy);
    opj_stream_set_user_data(stream.get(), &source, nullptr);
    opj_stream_set_user_data_length(stream.get(), codestream.size());
    opj_stream_set_read_function(stream.get(), read_bytes);
    opj_stream_set_skip_function(stream.get(), skip_read);
    opj_stream_set_seek_function(stream.get(), seek_read);
    opj_image_t* header = nullptr;
    REQUIRE(opj_read_header(stream.get(), codec.get(), &header));
    Image image(header, &opj_image_destroy);
    REQUIRE(opj_decode(codec.get(), stream.get(), image.get()));
    REQUIRE(opj_end_decompress(codec.get(), stream.get()));
    Decoded decoded {.width = image->comps[0].w, .height = image->comps[0].h, .stride = image->comps[0].w};
    decoded.rgb.resize(std::size_t{decoded.width} * decoded.height * RGB);
    for (std::size_t i = 0; i < std::size_t{decoded.width} * decoded.height; ++i)
        for (std::uint32_t ch = 0; ch < RGB; ++ch) decoded.rgb[i * RGB + ch] = static_cast<std::uint8_t>(image->comps[ch].data[i]);
    return decoded;
}

/// The kernels' version of decode_reduced: @p rgb through the forward color transform and wavelet
/// of L levels, then level `reduce`'s LL region back through L - reduce inverse levels and the
/// inverse color transform.
Decoded kernels_reduced (const Bytes& rgb, const Case& c, std::uint32_t reduce)
{
    const std::size_t pixels = std::size_t{c.width} * c.height;
    std::array<Samples, RGB> planes {Samples(pixels), Samples(pixels), Samples(pixels)};
    REQUIRE(Iris::SIMD::forward_reversible_color(rgb, Iris::SIMD::PixelLayout::RGB, planes[0], planes[1], planes[2]).succeeded());
    for (Samples& plane : planes)
        REQUIRE(Iris::SIMD::forward_reversible_53({plane, c.width, c.height, c.x0, c.y0}, c.levels).succeeded());
    // Level `reduce`'s LL band: the top-left region spanning [ceil(x0 / 2^r), ceil((x0 + w) / 2^r)).
    const std::int64_t ax = ceil_shift(c.x0, reduce), ay = ceil_shift(c.y0, reduce);
    const auto width = static_cast<std::uint32_t>(ceil_shift(c.x0 + c.width, reduce) - ax);
    const auto height = static_cast<std::uint32_t>(ceil_shift(c.y0 + c.height, reduce) - ay);
    std::array<Samples, RGB> bands {};
    for (std::uint32_t ch = 0; ch < RGB; ++ch) {
        bands[ch].resize(std::size_t{width} * height);
        for (std::uint32_t y = 0; y < height; ++y)
            std::memcpy(&bands[ch][std::size_t{y} * width], &planes[ch][std::size_t{y} * c.width], width * sizeof(std::int32_t));
        REQUIRE(Iris::SIMD::inverse_reversible_53({bands[ch], width, height, static_cast<std::uint32_t>(ax), static_cast<std::uint32_t>(ay)},
                                                  c.levels - reduce).succeeded());
    }
    Decoded decoded {.rgb = Bytes(std::size_t{width} * height * RGB), .width = width, .height = height, .stride = width};
    REQUIRE(Iris::SIMD::inverse_reversible_color(bands[0], bands[1], bands[2], decoded.rgb, Iris::SIMD::PixelLayout::RGB).succeeded());
    return decoded;
}
} // namespace

TEST_CASE("Iris::SIMD's reversible transforms give OpenJPEG's decode at every resolution and origin parity", "[Decode_15]")
{
    std::uint32_t seed = NOISE_SEED;
    for (const Case& c : CASES) {
        const Bytes rgb = noise(std::size_t{c.width} * c.height * RGB, seed++);
        const Bytes codestream = encode_lossless(rgb, c);
        for (std::uint32_t reduce = 0; reduce <= c.levels; ++reduce) {
            INFO(c.width << " x " << c.height << " at (" << c.x0 << ", " << c.y0 << "), " << c.levels << " levels, reduced by " << reduce);
            const Decoded theirs = decode_reduced(codestream, reduce);
            const Decoded ours = kernels_reduced(rgb, c, reduce);
            // T.800 B.5's resolution, computed here apart from the kernels.
            REQUIRE(ours.width == ceil_shift(c.x0 + c.width, reduce) - ceil_shift(c.x0, reduce));
            REQUIRE(ours.height == ceil_shift(c.y0 + c.height, reduce) - ceil_shift(c.y0, reduce));
            REQUIRE(theirs.width >= ours.width);
            REQUIRE(theirs.height >= ours.height);
            std::size_t differing = 0;
            for (std::uint32_t y = 0; y < ours.height; ++y)
                differing += std::memcmp(&ours.rgb[std::size_t{y} * ours.stride * RGB], &theirs.rgb[std::size_t{y} * theirs.stride * RGB],
                                         std::size_t{ours.width} * RGB) != 0;
            CHECK(differing == 0);   // rows of the resolution that differ from OpenJPEG's
        }
        INFO("the full resolution is the source itself, as a lossless decode must be");
        CHECK(kernels_reduced(rgb, c, 0).rgb == rgb);
    }
}
