#include "library.hpp"
#include "path_util.hpp"
#include "soundmodel.hpp"
#include "tempomap.hpp"

#include <QCoreApplication>
#include <QTemporaryDir>

#include <cmath>
#include <fstream>
#include <iostream>

namespace {

namespace fs = std::filesystem;

bool check(bool condition, const char* what) {
    if (!condition) std::cerr << "failed: " << what << '\n';
    return condition;
}

bool near(double a, double b) { return std::abs(a - b) < 1e-6; }

void touch(const fs::path& path) {
    fs::create_directories(path.parent_path());
    std::ofstream(path) << "stub";
}

}

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    bool ok = true;

    audioroll::gui::SoundModel model;
    audioroll::gui::SoundFilterModel filter;
    filter.setSourceModel(&model);
    ok &= check(filter.count() == 0, "empty model");
    ok &= check(filter.rowOfSound(0, 0) == -1, "no rows");

    QTemporaryDir tempDir;
    ok &= check(tempDir.isValid(), "temporary directory");
    const fs::path root = audioroll::fromUtf8(tempDir.path().toStdString());
    touch(root / "Intro" / "Title.wav");
    touch(root / "Intro" / "Title.wav.mid"); // Sidecar: should not duplicate as a standalone MIDI entry.
    touch(root / "Stage" / "Theme.flac");
    touch(root / "Stage" / "Theme.mid");

    const auto library = audioroll::gui::openLibrary(root);
    ok &= check(library.folder && library.scenes.size() == 2, "folder scans into two subfolder scenes");
    model.reset(&library);
    ok &= check(filter.count() == 3, "sidecar *.wav.mid is excluded from library list while standalone MIDI stays");
    ok &= check(model.count("audio") == 2 && model.count("midi") == 1, "counts audio and MIDI entries");
    ok &= check(filter.rowOfSound(1, 0) >= 0 && filter.rowOfSound(2, 0) == -1, "rows found by scene and ID");

    filter.setScene(1);
    ok &= check(filter.count() == 2, "scene filter");
    filter.setScene(-1);
    filter.setKind("midi");
    ok &= check(filter.count() == 1, "kind filter");
    filter.setKind("");
    filter.setText("intro");
    ok &= check(filter.count() == 1, "search matches folder scene names");

    audioroll::SequencePlan plan;
    plan.timebase = 48;
    plan.tempos = {{0, 120}, {96, 60}};
    const audioroll::gui::TempoMap map(plan);
    ok &= check(near(map.seconds(48), 0.5), "quarter note at 120 BPM");
    ok &= check(near(map.seconds(96), 1.0), "tempo change tick");
    ok &= check(near(map.seconds(144), 2.0), "quarter note at 60 BPM");
    ok &= check(near(map.ticks(2.0), 144), "seconds to ticks");
    ok &= check(near(map.ticks(map.seconds(77)), 77), "round trip");

    const audioroll::gui::TempoMap defaults{audioroll::SequencePlan{}};
    ok &= check(near(defaults.seconds(48), 0.5), "default tempo is 120 BPM");

    std::cout << (ok ? "gui-models ok\n" : "gui-models FAILED\n");
    return ok ? 0 : 1;
}
