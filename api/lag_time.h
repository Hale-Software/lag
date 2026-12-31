// Reading numbers and times typed by people. Shared by the options and plugins.
#pragma once

#include <cmath>
#include <exception>
#include <optional>
#include <string>

inline std::optional<double> parseNumber(const std::string& text) {
    try {
        size_t used = 0;
        double v = std::stod(text, &used);
        if (used == text.size() && std::isfinite(v) && v >= 0) return v;
    }
    catch (const std::exception&) {
    }
    return std::nullopt;
}

// "90", "1:30" or "1:02:03", in seconds
inline std::optional<double> parseTime(const std::string& text) {
    double total = 0;
    size_t start = 0;
    while (true) {
        size_t colon = text.find(':', start);
        auto part = parseNumber(text.substr(start, colon == std::string::npos ? colon : colon - start));
        if (!part) return std::nullopt;
        total = total * 60 + *part;
        if (colon == std::string::npos) return total;
        start = colon + 1;
    }
}
