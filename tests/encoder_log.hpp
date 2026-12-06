// Copyright (c) 2026 Aptix Bio
// RTM Encode_25
//
// The encoder's log as the tests read it: its `key = value` lines through an Iris::Memory mapping, for
// the tests that check an encode's scores (encoder_cipher_test.cpp, decode_goldens_test.cpp). Kept
// apart from encoder_test_support.hpp, which the public-headers test includes and which therefore
// names only Iris-Slide's public headers.
#ifndef IrisSlideTests_encoder_log_hpp
#define IrisSlideTests_encoder_log_hpp
#include <algorithm>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "IrisMemory.hpp"

namespace encoder_test {

/// An encode log's `key = value` lines, in order.
using LogLines = std::vector<std::pair<std::string, std::string>>;
/// The `key = value` lines of the encoder's log at @p path, mapped through Iris::create_memory; a
/// line without " = " fails the test naming it.
inline LogLines read_log(const std::filesystem::path& path)
{
    INFO(path.string());
    Iris::Memory memory;
    REQUIRE(Iris::create_memory({.capacity = std::filesystem::file_size(path), .filepath = path, .read_only = true}, memory).succeeded());
    const std::string_view text(reinterpret_cast<const char*>(memory.base()), std::filesystem::file_size(path));
    constexpr std::string_view SEPARATOR = " = ";
    LogLines lines;
    for (std::size_t at = 0; at < text.size();) {
        const std::size_t end = std::min(text.find('\n', at), text.size());
        const std::string_view line = text.substr(at, end - at);
        at = end + 1;
        if (line.empty()) continue;
        const std::size_t equals = line.find(SEPARATOR);
        INFO(line);
        REQUIRE(equals != std::string_view::npos);
        lines.emplace_back(line.substr(0, equals), line.substr(equals + SEPARATOR.size()));
    }
    return lines;
}
/// The value of @p key in @p lines; a key the log lacks fails the test naming it.
inline std::string value_of(const LogLines& lines, std::string_view key)
{
    const auto line = std::ranges::find(lines, key, &LogLines::value_type::first);
    INFO(key);
    REQUIRE(line != lines.end());
    return line->second;
}

} // namespace encoder_test
#endif
