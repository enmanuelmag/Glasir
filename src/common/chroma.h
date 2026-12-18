// SPDX-License-Identifier: MIT
#pragma once
#include <array>
#include <string_view>
#include <type_traits>

namespace glasir {
// Order shared with the native conversion shader.
enum class Chroma { Linear, Hybrid };

template <typename Char>
constexpr std::basic_string_view<Char> chroma_name(Chroma mode) {
    constexpr std::array names{"linear", "hybrid"};
    constexpr std::array wide{L"linear", L"hybrid"};
    const auto index = static_cast<unsigned>(mode);
    if constexpr (std::is_same_v<Char, char>) return names[index];
    else return wide[index];
}

template <typename Char>
constexpr bool parse_chroma(std::basic_string_view<Char> value, Chroma &mode) {
    for (auto c : {Chroma::Linear, Chroma::Hybrid}) {
        if (value == chroma_name<Char>(c)) {
            mode = c;
            return true;
        }
    }
    return false;
}
}  // namespace glasir
