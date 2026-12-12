// lyrics_utils.cpp - LRC / Enhanced-LRC parsing and formatting helpers

#include "audio_io/audio_metadata.h"

#include <algorithm>
#include <cstdio>
#include <sstream>

namespace audio_io {

std::vector<SyncedLyricLine> parseLrcLyrics(const std::string& lrcText) {
    std::vector<SyncedLyricLine> result;
    std::istringstream stream(lrcText);
    std::string line;

    while (std::getline(stream, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        size_t pos = 0;
        std::vector<int64_t> timestamps;

        while (pos < line.size() && line[pos] == '[') {
            const size_t close = line.find(']', pos);
            if (close == std::string::npos) break;
            const std::string tag = line.substr(pos + 1, close - pos - 1);

            int minutes = 0;
            int seconds = 0;
            int frac = 0;
            int fracDigits = 0;
            size_t colon = tag.find(':');
            if (colon == std::string::npos) break;

            bool valid = true;
            for (size_t i = 0; i < colon; ++i) {
                if (tag[i] < '0' || tag[i] > '9') { valid = false; break; }
                minutes = minutes * 10 + (tag[i] - '0');
            }
            if (!valid || colon == 0) break;

            size_t dot = tag.find('.', colon + 1);
            const size_t secEnd = (dot == std::string::npos) ? tag.size() : dot;
            if (secEnd <= colon + 1) break;
            for (size_t i = colon + 1; i < secEnd; ++i) {
                if (tag[i] < '0' || tag[i] > '9') { valid = false; break; }
                seconds = seconds * 10 + (tag[i] - '0');
            }
            if (!valid || seconds >= 60) break;

            if (dot != std::string::npos) {
                for (size_t i = dot + 1; i < tag.size() && fracDigits < 3; ++i) {
                    if (tag[i] < '0' || tag[i] > '9') { valid = false; break; }
                    frac = frac * 10 + (tag[i] - '0');
                    ++fracDigits;
                }
                if (!valid) break;
            }
            int ms = frac;
            if (fracDigits == 1) ms *= 100;
            else if (fracDigits == 2) ms *= 10;

            timestamps.push_back(
                static_cast<int64_t>(minutes) * 60000 +
                static_cast<int64_t>(seconds) * 1000 + ms);
            pos = close + 1;
        }

        if (!timestamps.empty()) {
            std::string text = line.substr(pos);
            while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) {
                text.erase(text.begin());
            }
            for (int64_t ts : timestamps) {
                result.push_back(SyncedLyricLine{ts, text});
            }
        }
    }

    std::stable_sort(result.begin(), result.end(),
        [](const SyncedLyricLine& a, const SyncedLyricLine& b) {
            return a.timestampMs < b.timestampMs;
        });
    return result;
}

std::string formatLrcLyrics(const std::vector<SyncedLyricLine>& lines) {
    std::string out;
    for (const auto& entry : lines) {
        const int64_t clamped = entry.timestampMs < 0 ? 0 : entry.timestampMs;
        const int64_t mins = clamped / 60000;
        const int64_t secs = (clamped % 60000) / 1000;
        const int64_t centis = (clamped % 1000) / 10;
        char prefix[32];
        std::snprintf(prefix, sizeof(prefix), "[%02lld:%02lld.%02lld]",
                      static_cast<long long>(mins),
                      static_cast<long long>(secs),
                      static_cast<long long>(centis));
        out += prefix;
        out += entry.text;
        out += '\n';
    }
    return out;
}

} // namespace audio_io
