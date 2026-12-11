#include "library.hpp"

#include "error.hpp"

#include <algorithm>
#include <cctype>
#include <map>
#include <set>

namespace audioroll::gui {
namespace fs = std::filesystem;

namespace {

std::string lowerExtension(const fs::path& path) {
    auto ext = toUtf8(path.extension());
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext;
}

const std::set<std::string>& videoExtensions() {
    static const std::set<std::string> exts{
        ".mp4", ".m4v", ".mov", ".mkv", ".webm", ".avi", ".ts", ".mts", ".m2ts",
        ".mpg", ".mpeg", ".wmv", ".flv", ".ogv", ".3gp", ".3g2",
    };
    return exts;
}

const std::set<std::string>& audioExtensions() {
    static const std::set<std::string> exts{
        ".wav",  ".wave", ".mp3",  ".flac", ".ogg", ".oga", ".opus", ".m4a",  ".aac",
        ".aiff", ".aif",  ".aifc", ".wma",  ".wv",  ".mka", ".caf",  ".ac3",  ".dts",
        ".mp2",  ".mpc",  ".ape",  ".tta",  ".dsf", ".dff", ".spx",  ".au",   ".snd",
    };
    return exts;
}

bool isHiddenName(const fs::path& path) {
    const auto name = toUtf8(path.filename());
    return !name.empty() && name.front() == '.';
}

bool isPairedMidiSidecar(const fs::path& midiPath, const std::set<fs::path>& audioPaths) {
    // `song.wav.mid` or `song.wav.midi` belongs to `song.wav` as its sidecar.
    const auto stem = midiPath.stem();
    if (!stem.has_extension()) return false;
    const auto candidate = midiPath.parent_path() / stem;
    return audioPaths.count(candidate) > 0;
}

}

bool isMidiExtension(const fs::path& path) {
    const auto ext = lowerExtension(path);
    return ext == ".mid" || ext == ".midi";
}

bool isVideoExtension(const fs::path& path) {
    return videoExtensions().count(lowerExtension(path)) > 0;
}

bool isAudioExtension(const fs::path& path) {
    const auto ext = lowerExtension(path);
    return audioExtensions().count(ext) > 0 || videoExtensions().count(ext) > 0;
}

MediaLibrary openLibrary(const fs::path& path) {
    std::error_code ec;
    if (!fs::exists(path, ec)) {
        throw Error("open_failed", 0, "file or folder does not exist");
    }

    MediaLibrary library;
    library.path = path;

    if (!fs::is_directory(path, ec)) {
        if (!fs::is_regular_file(path, ec)) {
            throw Error("open_failed", 0, "unsupported path");
        }
        MediaScene scene;
        scene.name = toUtf8(path.parent_path().filename());
        if (scene.name.empty()) scene.name = "Files";
        scene.root = path.parent_path();
        MediaEntry entry;
        entry.id = 0;
        entry.kind = isMidiExtension(path) ? MediaKind::Midi : MediaKind::Audio;
        entry.name = toUtf8(path.stem());
        if (entry.name.empty()) entry.name = toUtf8(path.filename());
        entry.group = toUtf8(path.extension());
        if (!entry.group.empty() && entry.group.front() == '.') entry.group.erase(entry.group.begin());
        std::transform(entry.group.begin(), entry.group.end(), entry.group.begin(),
                       [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
        entry.path = path;
        scene.entries.push_back(std::move(entry));
        library.scenes.push_back(std::move(scene));
        return library;
    }

    library.folder = true;
    std::vector<fs::path> audioFiles;
    std::vector<fs::path> midiFiles;
    std::set<fs::path> audioSet;

    fs::recursive_directory_iterator it(path, fs::directory_options::skip_permission_denied, ec);
    fs::recursive_directory_iterator end;
    for (; it != end; it.increment(ec)) {
        if (ec) {
            ec.clear();
            continue;
        }
        const auto& current = it->path();
        if (isHiddenName(current)) {
            if (it->is_directory(ec)) it.disable_recursion_pending();
            continue;
        }
        if (!it->is_regular_file(ec)) continue;
        if (isMidiExtension(current)) {
            midiFiles.push_back(current);
        } else if (isAudioExtension(current)) {
            audioFiles.push_back(current);
            audioSet.insert(current);
        }
    }

    struct RawItem {
        MediaKind kind;
        fs::path path;
    };
    std::map<fs::path, std::vector<RawItem>> byFolder;
    for (const auto& file : audioFiles) {
        byFolder[file.parent_path()].push_back({MediaKind::Audio, file});
    }
    for (const auto& file : midiFiles) {
        if (!isPairedMidiSidecar(file, audioSet)) {
            byFolder[file.parent_path()].push_back({MediaKind::Midi, file});
        }
    }

    if (byFolder.empty()) {
        throw Error("empty_folder", 0, "no supported audio or MIDI files were found in this folder");
    }

    const auto rootName = toUtf8(path.filename());
    for (auto& [folder, items] : byFolder) {
        std::sort(items.begin(), items.end(), [](const RawItem& a, const RawItem& b) {
            return toUtf8(a.path.filename()) < toUtf8(b.path.filename());
        });
        MediaScene scene;
        auto rel = fs::relative(folder, path, ec);
        if (ec || rel.empty() || rel == ".") {
            scene.name = rootName.empty() ? std::string("Root") : rootName;
        } else {
            scene.name = toGenericUtf8(rel);
        }
        scene.root = folder;
        for (int idx = 0; idx < static_cast<int>(items.size()); ++idx) {
            const auto& item = items[static_cast<std::size_t>(idx)];
            MediaEntry entry;
            entry.id = idx;
            entry.kind = item.kind;
            entry.name = toUtf8(item.path.stem());
            if (entry.name.empty()) entry.name = toUtf8(item.path.filename());
            auto ext = toUtf8(item.path.extension());
            if (!ext.empty() && ext.front() == '.') ext.erase(ext.begin());
            std::transform(ext.begin(), ext.end(), ext.begin(),
                           [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
            entry.group = ext;
            entry.path = item.path;
            scene.entries.push_back(std::move(entry));
        }
        library.scenes.push_back(std::move(scene));
    }

    return library;
}

}
