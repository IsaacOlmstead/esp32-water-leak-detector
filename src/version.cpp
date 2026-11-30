#include "version.h"

#include <array>
#include <charconv>
#include <stdexcept>
#include <system_error>

namespace {
std::array<unsigned long long, 3> parseVersion(const std::string& input) {
    std::string value = input;
    if (!value.empty() && value.front() == 'v') {
        value.erase(value.begin());
    }

    std::array<unsigned long long, 3> parts{};
    std::size_t start = 0;
    for (std::size_t index = 0; index < parts.size(); ++index) {
        const std::size_t end =
            index == parts.size() - 1 ? value.size() : value.find('.', start);
        if (end == std::string::npos || end == start) {
            throw std::invalid_argument("version must use MAJOR.MINOR.PATCH");
        }
        const char* beginDigits = value.data() + start;
        const char* endDigits = value.data() + end;
        const auto parsed =
            std::from_chars(beginDigits, endDigits, parts[index]);
        if (parsed.ec != std::errc{} || parsed.ptr != endDigits) {
            throw std::invalid_argument("version must use numeric components");
        }
        start = end + 1;
    }
    if (start != value.size() + 1) {
        throw std::invalid_argument("version must use MAJOR.MINOR.PATCH");
    }
    return parts;
}
}  // namespace

bool isNewerVersion(const std::string& candidate, const std::string& current) {
    return parseVersion(candidate) > parseVersion(current);
}
