#include "NumericParsingUtilities.hpp"
#include "StringUtilities.hpp"

#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>

namespace skygate::ephemeris {
namespace {

// Trims ASCII whitespace and accepts only text that fully consumes as `Value`.
template <typename Value>
[[nodiscard]] std::optional<Value> parseStrictValue(const std::string_view text) noexcept
{
    const std::string_view trimmed = StringUtilities::trimAsciiWhitespace(text);
    if (trimmed.empty()) {
        return std::nullopt;
    }

    Value value{};
    const char* begin = trimmed.data();
    const char* end = begin + trimmed.size();
    const std::from_chars_result result = std::from_chars(begin, end, value);
    if (result.ec != std::errc{} || result.ptr != end) {
        return std::nullopt;
    }

    return value;
}

// Floating-point std::from_chars is deleted in libc++ on Xcode 16 toolchains,
// so doubles go through strtod instead. The guards keep the grammar identical
// to from_chars: no leading '+', no hex floats, and full consumption. strtod
// obeys the C locale, and the app never calls setlocale, so the decimal
// separator is always '.'.
[[nodiscard]] std::optional<double> parseStrictDouble(const std::string_view text) noexcept
{
    const std::string_view trimmed = StringUtilities::trimAsciiWhitespace(text);
    if (trimmed.empty() || trimmed.front() == '+') {
        return std::nullopt;
    }
    if (trimmed.find_first_of("xXpP") != std::string_view::npos) {
        return std::nullopt;
    }

    char stackBuffer[128];
    const char* cString = trimmed.data();
    std::string heapBuffer;
    if (trimmed.size() + 1 > sizeof(stackBuffer)) {
        heapBuffer.assign(trimmed);
        cString = heapBuffer.c_str();
    } else {
        std::memcpy(stackBuffer, trimmed.data(), trimmed.size());
        stackBuffer[trimmed.size()] = '\0';
        cString = stackBuffer;
    }

    char* end = nullptr;
    const double value = std::strtod(cString, &end);
    if (end != cString + trimmed.size()) {
        return std::nullopt;
    }

    return value;
}

}  // namespace

std::optional<double> NumericParsingUtilities::parseFiniteDouble(const std::string_view text) noexcept
{
    const std::optional<double> value = parseStrictDouble(text);
    if (!value.has_value() || !std::isfinite(*value)) {
        return std::nullopt;
    }

    return value;
}

std::optional<int> NumericParsingUtilities::parseInt(const std::string_view text) noexcept
{
    return parseStrictValue<int>(text);
}

std::optional<std::uint64_t> NumericParsingUtilities::parseUint64(const std::string_view text) noexcept
{
    return parseStrictValue<std::uint64_t>(text);
}

}  // namespace skygate::ephemeris
