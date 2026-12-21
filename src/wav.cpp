#include "wav.hpp"

#include "level.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <istream>
#include <limits>
#include <ostream>

namespace audioroll {

std::vector<std::uint8_t> encodePcmWav(unsigned rate, unsigned channels, const std::vector<std::int16_t>& pcm,
                                       const std::optional<SampleLoop>& loop) {
    if (rate == 0 || channels == 0 || channels > 2 || pcm.size() % channels != 0) {
        throw Error("invalid_audio", 0, "PCM block needs a nonzero rate and a whole number of 1-2 channel frames");
    }
    if (loop && (loop->start >= loop->end || loop->end > pcm.size() / channels)) {
        throw Error("invalid_loop", 0, "loop must be a non-empty range inside the PCM data");
    }
    const auto dataSize = std::uint64_t(pcm.size()) * 2;
    const std::uint32_t loopSize = loop ? 60 : 0;
    const auto riffSize = 4 + (8 + 16) + (loop ? 8 + loopSize : 0) + 8 + dataSize;
    if (riffSize > std::numeric_limits<std::uint32_t>::max()) {
        throw Error("wav_size", 0, "audio exceeds RIFF WAV limits");
    }
    std::vector<std::uint8_t> out;
    out.reserve(static_cast<std::size_t>(riffSize + 8));
    const auto put16 = [&](std::uint16_t value) {
        out.push_back(static_cast<std::uint8_t>(value));
        out.push_back(static_cast<std::uint8_t>(value >> 8));
    };
    const auto put32 = [&](std::uint32_t value) {
        put16(static_cast<std::uint16_t>(value));
        put16(static_cast<std::uint16_t>(value >> 16));
    };
    const auto tag = [&](const char* text) { out.insert(out.end(), text, text + 4); };
    tag("RIFF");
    put32(static_cast<std::uint32_t>(riffSize));
    tag("WAVE");
    tag("fmt ");
    put32(16);
    put16(1);
    put16(static_cast<std::uint16_t>(channels));
    put32(rate);
    put32(rate * channels * 2);
    put16(static_cast<std::uint16_t>(channels * 2));
    put16(16);
    if (loop) {
        tag("smpl");
        put32(loopSize);
        for (auto value : {0u, 0u, 1000000000u / rate, 60u, 0u, 0u, 0u, 1u, 0u, 0u, 0u,
                           loop->start, loop->end - 1, 0u, 0u}) {
            put32(value);
        }
    }
    tag("data");
    put32(static_cast<std::uint32_t>(dataSize));
    for (auto sample : pcm) put16(static_cast<std::uint16_t>(sample));
    return out;
}

namespace {

constexpr std::size_t pcmBlockBytes = 64 * 1024;

unsigned readLe16(const std::uint8_t* bytes) {
    return unsigned(bytes[0]) | unsigned(bytes[1]) << 8;
}

std::uint32_t readLe32(const std::uint8_t* bytes) {
    return std::uint32_t(readLe16(bytes)) | std::uint32_t(readLe16(bytes + 2)) << 16;
}

template <typename Read>
PcmWav decodeWav(std::size_t length, Read read) {
    if (length < 12) throw Error("invalid_wav", 0, "expected a RIFF WAVE file");
    const auto* header = read(0, 12);
    if (std::memcmp(header, "RIFF", 4) || std::memcmp(header + 8, "WAVE", 4)) {
        throw Error("invalid_wav", 0, "expected a RIFF WAVE file");
    }
    PcmWav result;
    bool hasData = false;
    for (std::size_t at = 12; length - at >= 8;) {
        const auto* chunk = read(at, 8);
        const auto size = readLe32(chunk + 4);
        const auto body = at + 8;
        if (size > length - body) throw Error("invalid_wav", at, "WAV chunk runs past the end of the file");
        if (!std::memcmp(chunk, "fmt ", 4) && size >= 16) {
            const auto* format = read(body, 16);
            if (readLe16(format) != 1 || readLe16(format + 14) != 16) {
                throw Error("invalid_wav", body, "WAV is not 16-bit PCM");
            }
            result.channels = readLe16(format + 2);
            result.rate = readLe32(format + 4);
        } else if (!std::memcmp(chunk, "smpl", 4) && size >= 60) {
            const auto* smpl = read(body, 60);
            const auto loops = readLe32(smpl + 28);
            if (loops >= 1) {
                const auto start = readLe32(smpl + 36 + 8);
                const auto endInclusive = readLe32(smpl + 36 + 12);
                if (endInclusive >= start) result.loop = SampleLoop{start, endInclusive + 1};
            }
        } else if (!std::memcmp(chunk, "data", 4)) {
            if (!result.channels || !result.rate) throw Error("invalid_wav", at, "WAV data comes before its format");
            result.pcm.resize(size / 2 / result.channels * result.channels);
            for (std::size_t i = 0; i < result.pcm.size();) {
                const auto count = std::min(result.pcm.size() - i, pcmBlockBytes / 2);
                const auto* samples = read(body + 2 * i, 2 * count);
                for (std::size_t j = 0; j < count; ++j) {
                    result.pcm[i + j] = static_cast<std::int16_t>(readLe16(samples + 2 * j));
                }
                i += count;
            }
            hasData = true;
        }
        at = body + size;
        if ((size & 1) && at < length) ++at;
    }
    if (!hasData) throw Error("invalid_wav", 0, "WAV has no data chunk");
    if (result.loop) {
        result.loop = fitLoop(result.loop->start, std::uint64_t(result.loop->end),
                              static_cast<std::uint32_t>(result.pcm.size() / result.channels));
    }
    return result;
}

}

PcmWav decodePcmWav(const std::vector<std::uint8_t>& bytes) {
    return decodeWav(bytes.size(), [&](std::size_t at, std::size_t) { return bytes.data() + at; });
}

PcmWav decodePcmWav(std::istream& input, std::size_t maxBytes) {
    input.seekg(0, std::ios::end);
    const std::streamoff length = input.tellg();
    if (length < 0 || static_cast<std::uintmax_t>(length) > maxBytes) {
        throw Error("input_size", 0, "could not determine WAV size or WAV exceeds the input limit");
    }
    std::size_t position = static_cast<std::size_t>(length);
    std::array<std::uint8_t, pcmBlockBytes> buffer;
    return decodeWav(position, [&](std::size_t at, std::size_t count) {
        if (at != position) input.seekg(static_cast<std::streamoff>(at));
        if (!input.read(reinterpret_cast<char*>(buffer.data()), static_cast<std::streamsize>(count))) {
            throw Error("read_failed", at, "could not read complete WAV input");
        }
        position = at + count;
        return buffer.data();
    });
}

std::optional<SampleLoop> readWavLoop(const std::filesystem::path& path, std::uint32_t totalFrames) {
    std::ifstream input(path, std::ios::binary);
    if (!input) return std::nullopt;
    input.seekg(0, std::ios::end);
    const auto fileSize = input.tellg();
    if (fileSize < 12) return std::nullopt;
    input.seekg(0, std::ios::beg);
    std::array<std::uint8_t, 60> header{};
    if (!input.read(reinterpret_cast<char*>(header.data()), 12)) return std::nullopt;
    if (std::memcmp(header.data(), "RIFF", 4) || std::memcmp(header.data() + 8, "WAVE", 4)) return std::nullopt;
    const auto length = static_cast<std::size_t>(fileSize);
    for (std::size_t at = 12; length - at >= 8;) {
        input.seekg(static_cast<std::streamoff>(at));
        if (!input.read(reinterpret_cast<char*>(header.data()), 8)) return std::nullopt;
        const auto size = readLe32(header.data() + 4);
        const auto body = at + 8;
        if (size > length - body) return std::nullopt;
        if (!std::memcmp(header.data(), "smpl", 4) && size >= 60) {
            if (!input.read(reinterpret_cast<char*>(header.data()), 60)) return std::nullopt;
            const auto loops = readLe32(header.data() + 28);
            if (loops >= 1) {
                const auto start = readLe32(header.data() + 36 + 8);
                const auto endInclusive = readLe32(header.data() + 36 + 12);
                if (endInclusive >= start) return fitLoop(start, std::uint64_t(endInclusive) + 1, totalFrames);
            }
            return std::nullopt;
        }
        at = body + size;
        if ((size & 1) && at < length) ++at;
    }
    return std::nullopt;
}

namespace {

unsigned readBe16(const std::uint8_t* bytes) {
    return unsigned(bytes[0]) << 8 | unsigned(bytes[1]);
}

std::uint32_t readBe32(const std::uint8_t* bytes) {
    return std::uint32_t(readBe16(bytes)) << 16 | std::uint32_t(readBe16(bytes + 2));
}

}

std::optional<SampleLoop> readAiffLoop(const std::filesystem::path& path, std::uint32_t totalFrames) {
    std::ifstream input(path, std::ios::binary);
    if (!input) return std::nullopt;
    input.seekg(0, std::ios::end);
    const auto fileSize = input.tellg();
    if (fileSize < 12) return std::nullopt;
    input.seekg(0, std::ios::beg);
    std::array<std::uint8_t, 12> form{};
    if (!input.read(reinterpret_cast<char*>(form.data()), 12)) return std::nullopt;
    if (std::memcmp(form.data(), "FORM", 4) ||
        (std::memcmp(form.data() + 8, "AIFF", 4) && std::memcmp(form.data() + 8, "AIFC", 4))) {
        return std::nullopt;
    }
    const auto length = static_cast<std::size_t>(fileSize);
    constexpr std::size_t maxMarkBytes = 1 << 20;
    std::vector<std::uint8_t> marks;
    std::array<std::uint8_t, 20> inst{};
    bool hasInst = false;
    for (std::size_t at = 12; length - at >= 8;) {
        std::array<std::uint8_t, 8> header{};
        input.seekg(static_cast<std::streamoff>(at));
        if (!input.read(reinterpret_cast<char*>(header.data()), 8)) return std::nullopt;
        const auto size = readBe32(header.data() + 4);
        const auto body = at + 8;
        if (size > length - body) break;
        if (!std::memcmp(header.data(), "MARK", 4) && size >= 2 && size <= maxMarkBytes) {
            marks.resize(size);
            if (!input.read(reinterpret_cast<char*>(marks.data()), size)) return std::nullopt;
        } else if (!std::memcmp(header.data(), "INST", 4) && size >= inst.size()) {
            if (!input.read(reinterpret_cast<char*>(inst.data()), inst.size())) return std::nullopt;
            hasInst = true;
        }
        at = body + size;
        if ((size & 1) && at < length) ++at;
    }
    if (!hasInst || marks.empty()) return std::nullopt;

    // Marker id -> position. A position is the gap before that frame, so an end marker is an exclusive end.
    const auto markerPosition = [&](unsigned id) -> std::optional<std::uint32_t> {
        const auto count = readBe16(marks.data());
        std::size_t at = 2;
        for (unsigned i = 0; i < count && at + 7 <= marks.size(); ++i) {
            const auto markerId = readBe16(marks.data() + at);
            const auto position = readBe32(marks.data() + at + 2);
            const std::size_t nameBytes = 1 + marks[at + 6]; // Pascal string, padded to an even length.
            if (markerId == id) return position;
            at += 6 + nameBytes + (nameBytes & 1); // May pass the end of a truncated chunk; the loop test stops there.
        }
        return std::nullopt;
    };
    // INST: 8 bytes of note and gain settings, then the sustain loop and the release loop, each
    // {playMode, beginMarker, endMarker}. Play mode 0 is no loop; 1 forward and 2 forward-backward both repeat.
    for (const std::size_t loopAt : {std::size_t(8), std::size_t(14)}) {
        if (readBe16(inst.data() + loopAt) == 0) continue;
        const auto begin = markerPosition(readBe16(inst.data() + loopAt + 2));
        const auto end = markerPosition(readBe16(inst.data() + loopAt + 4));
        if (begin && end && *begin < *end) return fitLoop(*begin, *end, totalFrames);
    }
    return std::nullopt;
}

}
