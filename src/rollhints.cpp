#include "rollhints.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <optional>

namespace audioroll {

namespace {

std::string_view trim(std::string_view text) {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) text.remove_prefix(1);
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) text.remove_suffix(1);
    return text;
}

std::optional<int> wholeNumber(std::string_view text) {
    int value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc() || end != text.data() + text.size()) return std::nullopt;
    return value;
}

std::optional<double> decimal(std::string_view text) {
    // Digits with at most one point; from_chars for double is not everywhere yet, so by hand.
    if (text.empty()) return std::nullopt;
    double value = 0, scale = 0;
    for (const auto c : text) {
        if (c == '.') {
            if (scale != 0) return std::nullopt;
            scale = 1;
        } else if (c >= '0' && c <= '9') {
            if (scale != 0) {
                scale /= 10;
                value += (c - '0') * scale;
            } else {
                value = value * 10 + (c - '0');
            }
        } else {
            return std::nullopt;
        }
    }
    return text == "." ? std::nullopt : std::optional(value);
}

// Seconds, or m:ss(.ff).
std::optional<double> parseTime(std::string_view text) {
    const auto colon = text.find(':');
    if (colon == std::string_view::npos) return decimal(text);
    const auto minutes = wholeNumber(text.substr(0, colon));
    const auto seconds = decimal(text.substr(colon + 1));
    if (!minutes || *minutes < 0 || !seconds || *seconds >= 60) return std::nullopt;
    return *minutes * 60 + *seconds;
}

std::optional<RollHintKind> parseKind(std::string_view word) {
    if (word == "quiet") return RollHintKind::Quiet;
    if (word == "real") return RollHintKind::Real;
    if (word == "sustain") return RollHintKind::Sustain;
    if (word == "ghost") return RollHintKind::Ghost;
    return std::nullopt;
}

}

int parseRollKey(std::string_view text) {
    if (const auto number = wholeNumber(text)) return *number >= 0 && *number <= 127 ? *number : -1;
    if (text.empty()) return -1;
    constexpr int steps[] = {9, 11, 0, 2, 4, 5, 7}; // A B C D E F G
    const auto letter = std::toupper(static_cast<unsigned char>(text.front()));
    if (letter < 'A' || letter > 'G') return -1;
    int pitch = steps[letter - 'A'];
    text.remove_prefix(1);
    if (!text.empty() && (text.front() == '#' || text.front() == 'b')) {
        pitch += text.front() == '#' ? 1 : -1;
        text.remove_prefix(1);
    }
    const auto octave = wholeNumber(text);
    if (!octave) return -1;
    const auto key = (*octave + 1) * 12 + pitch;
    return key >= 0 && key <= 127 ? key : -1;
}

RollHints parseRollHints(std::string_view text, std::string_view sound, std::string_view file,
                         std::vector<std::string>& problems) {
    RollHints hints;
    bool applies = true; // Before any section: every sound.
    int number = 0;
    while (!text.empty()) {
        ++number;
        const auto newline = text.find('\n');
        auto line = text.substr(0, newline);
        text = newline == std::string_view::npos ? std::string_view() : text.substr(newline + 1);
        for (auto hash = line.find('#'); hash != std::string_view::npos; hash = line.find('#', hash + 1)) {
            if (hash == 0 || std::isspace(static_cast<unsigned char>(line[hash - 1]))) {
                line = line.substr(0, hash);
                break;
            }
        }
        line = trim(line);
        if (line.empty()) continue;
        const auto problem = [&](const std::string& what) {
            problems.push_back(std::string(file) + " line " + std::to_string(number) + ": " + what);
        };
        if (line.front() == '[') {
            if (line.back() != ']') {
                problem("a section is written [NAME]");
                applies = false;
                continue;
            }
            applies = trim(line.substr(1, line.size() - 2)) == sound;
            continue;
        }
        std::vector<std::string_view> words;
        for (std::size_t at = 0; at < line.size();) {
            while (at < line.size() && std::isspace(static_cast<unsigned char>(line[at]))) ++at;
            const auto start = at;
            while (at < line.size() && !std::isspace(static_cast<unsigned char>(line[at]))) ++at;
            if (at > start) words.push_back(line.substr(start, at - start));
        }
        if (words.front() == "midi") {
            auto amount = words.size() == 3 && words[1] == "offset" ? words[2] : std::string_view();
            const bool negative = !amount.empty() && amount.front() == '-';
            if (!amount.empty() && (amount.front() == '-' || amount.front() == '+')) amount.remove_prefix(1);
            const auto seconds = amount.empty() ? std::nullopt : parseTime(amount);
            if (!seconds) {
                problem("a MIDI offset is written \"midi offset SECONDS\", e.g. midi offset -0.25");
                continue;
            }
            if (applies) hints.midiOffset = negative ? -*seconds : *seconds;
            continue;
        }
        const auto kind = parseKind(words.front());
        if (!kind) {
            problem("unknown hint \"" + std::string(words.front()) + "\" (use quiet, real, sustain or ghost)");
            continue;
        }
        RollHint hint;
        hint.kind = *kind;
        hint.line = number;
        bool timed = false, readable = true;
        for (std::size_t i = 1; i < words.size() && readable; ++i) {
            const auto word = words[i];
            if (const auto span = word.find(".."); span != std::string_view::npos) {
                const auto low = parseRollKey(word.substr(0, span)), high = parseRollKey(word.substr(span + 2));
                if (low < 0 || high < low) {
                    problem("\"" + std::string(word) + "\" is not a span of keys (LOW..HIGH, e.g. C3..B3)");
                    readable = false;
                    break;
                }
                for (int key = low; key <= high; ++key) hint.keys.push_back(key);
            } else if (const auto dash = word.find('-'); dash != std::string_view::npos) {
                const auto from = parseTime(word.substr(0, dash)), to = parseTime(word.substr(dash + 1));
                if (timed || !from || !to || *to <= *from) {
                    problem(timed ? "a hint takes one time span"
                                  : "\"" + std::string(word) + "\" is not a time span (FROM-TO, e.g. 1:13.0-1:15)");
                    readable = false;
                    break;
                }
                hint.from = *from;
                hint.to = *to;
                timed = true;
            } else if (const auto key = parseRollKey(word); key >= 0) {
                hint.keys.push_back(key);
            } else {
                problem("\"" + std::string(word) + "\" is neither a key (G3, F#4, 67) nor a time span (1:13-1:15)");
                readable = false;
            }
        }
        if (!readable || !applies) continue;
        std::sort(hint.keys.begin(), hint.keys.end());
        hint.keys.erase(std::unique(hint.keys.begin(), hint.keys.end()), hint.keys.end());
        hints.rules.push_back(std::move(hint));
    }
    return hints;
}

}
