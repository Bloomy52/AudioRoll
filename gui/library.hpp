#pragma once

#include "path_util.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace audioroll::gui {

enum class MediaKind { Audio, Midi };

struct MediaEntry {
    int id = 0;
    MediaKind kind = MediaKind::Audio;
    std::string name;
    std::string group;
    std::filesystem::path path;
};

struct MediaScene {
    std::string name;
    std::filesystem::path root;
    std::vector<MediaEntry> entries;
};

// What the window browses: a folder of audio/MIDI files (grouped into scenes by subfolder),
// or a single audio or MIDI file.
struct MediaLibrary {
    std::filesystem::path path;
    bool folder = false;
    std::vector<MediaScene> scenes;
    std::vector<std::string> notes;

    std::string name() const { return toUtf8(path.filename()); }
};

bool isMidiExtension(const std::filesystem::path& path);
bool isVideoExtension(const std::filesystem::path& path);
bool isAudioExtension(const std::filesystem::path& path);

// Opens a folder of audio/MIDI files or a single audio/MIDI file.
// Throws audioroll::Error when the path cannot be opened or contains no supported files.
MediaLibrary openLibrary(const std::filesystem::path& path);

}
