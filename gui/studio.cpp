#include "studio.hpp"

#include "basic_pitch.hpp"
#include "error.hpp"
#include "loudness.hpp"
#include "palette.hpp"
#include "path_util.hpp"
#include "stem_separator.hpp"
#include "videoexporter.hpp"

#include <QAudioSink>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMediaDevices>
#include <QPointer>
#include <QQmlEngine>
#include <QSaveFile>
#include <QSettings>
#include <QtConcurrent>

#include <algorithm>
#include <array>
#include <cmath>
#include <map>

namespace audioroll::gui {

namespace {

QString describe(const std::exception& error) {
    if (const auto* known = dynamic_cast<const Error*>(&error)) return QString::fromUtf8(known->what());
    return QString::fromUtf8(error.what());
}

std::filesystem::path pathOf(const QString& path) { return fromUtf8(path.toStdString()); }

QString folderCount(std::size_t count) {
    return count == 1 ? Studio::tr("1 folder") : Studio::tr("%1 folders").arg(count);
}

QString midiOverrideKey(const std::filesystem::path& midi) {
    const auto hash = QCryptographicHash::hash(QString::fromStdString(toUtf8(midi)).toUtf8(), QCryptographicHash::Sha1);
    return QStringLiteral("StreamStage/analysisOverMidi/") + QString::fromLatin1(hash.toHex());
}

// Each file keeps its own sung range, so moving between songs (or restarting) does not lose it.
QString vocalTrimKey(const std::filesystem::path& file) {
    if (file.empty()) return {};
    const auto hash = QCryptographicHash::hash(QString::fromStdString(toUtf8(file)).toUtf8(), QCryptographicHash::Sha1);
    return QStringLiteral("StreamStage/vocalTrim/") + QString::fromLatin1(hash.toHex());
}

QString vocalVoiceKey(const std::filesystem::path& file) {
    const auto key = vocalTrimKey(file);
    return key.isEmpty() ? key : QStringLiteral("StreamStage/vocalVoice/") + key.section('/', -1);
}

QByteArray readAll(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

}

struct Studio::AudioTrace {
    struct Sample {
        qint64 timestamp;
        QAudio::State state;
        QAudio::Error error;
        qsizetype freeBytes;
        qsizetype bufferBytes;
        qint64 processedUs;
        std::uint64_t sourceFrame;
        bool transition;
    };

    void record(const QAudioSink& sink, const PcmDevice& device, QAudio::State state, bool transition) {
        samples[next] = {QDateTime::currentMSecsSinceEpoch(), state, sink.error(), sink.bytesFree(),
                         sink.bufferSize(), sink.processedUSecs(), device.position(), transition};
        next = (next + 1) % samples.size();
        count = std::min(count + 1, samples.size());
    }

    void dump() const {
        const auto first = (next + samples.size() - count) % samples.size();
        for (std::size_t i = 0; i < count; ++i) {
            const auto& sample = samples[(first + i) % samples.size()];
            qInfo().noquote() << QDateTime::fromMSecsSinceEpoch(sample.timestamp).toString(Qt::ISODateWithMs)
                              << (sample.transition ? "AudioRoll audio state" : "AudioRoll audio sample")
                              << "state" << sample.state << "error" << sample.error
                              << "freeBytes" << sample.freeBytes << "bufferBytes" << sample.bufferBytes
                              << "processedUs" << sample.processedUs << "sourceFrame" << sample.sourceFrame;
        }
    }

    std::array<Sample, 4096> samples;
    std::size_t next = 0;
    std::size_t count = 0;
};

Studio::Studio(QObject* parent) : QObject(parent), filter_() {
    {
        const QSettings settings;
        const int before = settings.value("StreamStage/detailedAnalysis", true).toBool() ? 1 : 0;
        analysisMode_ = StreamAnalysis(std::clamp(settings.value("StreamStage/analysis", before).toInt(), 0, 3));
        if (analysisMode_ == StreamAnalysis::BasicPitch && !basicPitchAvailable()) analysisMode_ = StreamAnalysis::Detailed;
    }
    newTracker_ = QSettings().value("StreamStage/newTracker", false).toBool();
    vocalMode_ = QSettings().value("StreamStage/vocalMode", false).toBool();
    separateVocals_ = QSettings().value("StreamStage/separateVocals", false).toBool() && stemSeparationAvailable();
    vocalVoice_ = std::clamp(QSettings().value("StreamStage/vocalVoice", 1).toInt(), 0, 2);
    autoVolume_ = QSettings().value("Playback/autoVolume", true).toBool();
    {
        const QSettings settings;
        spatialEnabled_ = spatialSupported() && settings.value("SpatialAudio/enabled", false).toBool();
        spatialSettings_.preset = SpatialPreset(std::clamp(settings.value("SpatialAudio/preset", 0).toInt(), 0, 2));
        spatialSettings_.room = SpatialRoom(std::clamp(settings.value("SpatialAudio/room", 1).toInt(), 0, 3));
        spatialSettings_.spread = std::clamp(settings.value("SpatialAudio/spread", 1.0).toDouble(), 0.2, 2.0);
        spatialSettings_.headTracking =
            spatialHeadTrackingSupported() && settings.value("SpatialAudio/headTracking", false).toBool();
    }
    filter_.setSourceModel(&sourceModel_);
    primeTimer_.setSingleShot(true);
    primeTimer_.setInterval(80);
    connect(&primeTimer_, &QTimer::timeout, this, &Studio::primeSink);
    ticker_.setInterval(16);
    ticker_.setTimerType(Qt::PreciseTimer);
    clock_.start();
    connect(&ticker_, &QTimer::timeout, this, &Studio::tick);
    if (qEnvironmentVariableIntValue("AUDIOROLL_AUDIO_TRACE") == 1) audioTrace_ = std::make_unique<AudioTrace>();

    const auto videoSourceChanged = [this] {
        if (exportingVideo()) video_->abort(tr("a different file was selected while it rendered"));
        emit videoChanged();
    };
    connect(this, &Studio::currentChanged, this, videoSourceChanged);
    connect(this, &Studio::spectrogramChanged, this, [this, videoSourceChanged] {
        if (!usingMidi()) videoSourceChanged();
    });
    rollReload_.setSingleShot(true);
    rollReload_.setInterval(250);
    connect(&rollReload_, &QTimer::timeout, this, &Studio::reloadRollHints);
    connect(&rollWatcher_, &QFileSystemWatcher::fileChanged, this, [this] { rollReload_.start(); });
    connect(&rollWatcher_, &QFileSystemWatcher::directoryChanged, this, [this] { rollReload_.start(); });
}

Studio::~Studio() {
    for (auto& made : analyses_) {
        if (made.cancel) made.cancel->store(true);
    }
    if (cancelRetrack_) cancelRetrack_->store(true);
    teardownAudio();
    if (audioTrace_) audioTrace_->dump();
}

QString Studio::libraryName() const { return library_ ? QString::fromStdString(library_->name()) : QString(); }

QStringList Studio::scenes() const {
    QStringList names;
    if (library_) {
        for (const auto& scene : library_->scenes) names.push_back(QString::fromStdString(scene.name));
    }
    return names;
}

QString Studio::currentKind() const {
    if (!current_) return {};
    return current_->kind == MediaKind::Midi ? QStringLiteral("midi") : QStringLiteral("audio");
}

double Studio::duration() const {
    return current_ && current_->rate ? double(current_->pcm.size() / 2) / current_->rate : 0.0;
}

double Studio::loopStart() const { return hasLoop() ? double(current_->loop->start) / current_->rate : 0.0; }
double Studio::loopEnd() const { return hasLoop() ? double(current_->loop->end) / current_->rate : 0.0; }

QStringList Studio::channelPairs() const {
    QStringList labels;
    if (!current_) return labels;
    for (const auto& selection : current_->channelChoices) {
        const auto left = selection.front() + 1;
        labels.push_back(selection.size() > 1 ? tr("%1 & %2").arg(left).arg(selection.back() + 1)
                                             : tr("%1 (mono)").arg(left));
    }
    return labels;
}

QStringList Studio::audioTracks() const {
    QStringList labels;
    if (!current_ || !current_->decoded) return labels;
    for (const auto& track : current_->decoded->tracks) {
        labels.push_back(QString::fromStdString(track.label));
    }
    return labels;
}

QVariantList Studio::peaks() const {
    QVariantList list;
    if (current_) {
        list.reserve(static_cast<int>(current_->peaks.size()));
        for (const auto peak : current_->peaks) list.push_back(peak);
    }
    return list;
}

int Studio::timebase() const { return plan() ? int(plan()->timebase) : 48; }
int Studio::noteCount() const { return plan() ? int(plan()->notes.size()) : 0; }

QVariantList Studio::tracks() const {
    QVariantList list;
    if (!plan()) return list;
    std::map<unsigned, int> counts;
    for (const auto& note : plan()->notes) ++counts[note.track];
    for (const auto& [track, count] : counts) {
        list.push_back(QVariantMap{{"track", int(track)}, {"notes", count}, {"name", tr("Track %1").arg(track + 1)}});
    }
    return list;
}

QVariantList Studio::tempos() const {
    QVariantList list;
    if (!plan()) return list;
    for (const auto& change : plan()->tempos) {
        list.push_back(QVariantMap{{"tick", qulonglong(change.tick)}, {"bpm", int(change.bpm)}});
    }
    return list;
}

QString Studio::midiName() const {
    if (!hasMidi()) return {};
    return QFileInfo(QString::fromStdString(toUtf8(current_->midiFile))).fileName();
}

void Studio::report(const QString& message, bool error) {
    status_ = message;
    statusIsError_ = error;
    emit statusChanged();
}

void Studio::setBusy(int delta, const QString& text) {
    busyJobs_ += delta;
    if (!text.isEmpty()) busyText_ = text;
    emit busyChanged();
}

void Studio::clearCurrent() {
    vocalStart_ = vocalEnd_ = -1;
    trimSource_.reset();
    trimmed_.reset();
    emit vocalTrimChanged();
    teardownAudio();
    dropSpectrogram();
    current_.reset();
    if (!spatialSources_.empty()) {
        spatialSources_.clear();
        emit spatialSourcesChanged();
    }
    watchRollHints();
    currentName_.clear();
    currentSet_.clear();
    notices_.clear();
    emit noticesChanged();
    emit currentChanged();
    emit positionChanged();
}

void Studio::openPath(const QUrl& url) {
    const auto path = url.isLocalFile() ? url.toLocalFile() : url.toString();
    if (path.isEmpty()) return;
    const auto token = ++openToken_;
    if (!QFileInfo(path).isDir()) {
        try {
            install(std::make_shared<const MediaLibrary>(openLibrary(pathOf(path))));
        } catch (const std::exception& error) {
            report(tr("Could not open %1: %2").arg(QFileInfo(path).fileName(), describe(error)), true);
        }
        return;
    }
    struct Outcome {
        std::shared_ptr<const MediaLibrary> library;
        QString error;
    };
    const auto name = QFileInfo(path).fileName();
    setBusy(+1, tr("Scanning %1…").arg(name));
    auto* watcher = new QFutureWatcher<Outcome>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, token, name] {
        const auto outcome = watcher->result();
        watcher->deleteLater();
        setBusy(-1);
        if (token != openToken_) return;
        if (outcome.library) install(outcome.library);
        else report(tr("Could not open %1: %2").arg(name, outcome.error), true);
    });
    watcher->setFuture(QtConcurrent::run([folder = pathOf(path)]() -> Outcome {
        try {
            return {std::make_shared<const MediaLibrary>(openLibrary(folder)), {}};
        } catch (const std::exception& error) {
            return {nullptr, describe(error)};
        }
    }));
}

void Studio::attachMidi(const QUrl& url) {
    if (!current_ || current_->kind != MediaKind::Audio) {
        report(tr("Open an audio file first to pair a MIDI file with it"), true);
        return;
    }
    const auto path = url.isLocalFile() ? url.toLocalFile() : url.toString();
    if (path.isEmpty()) return;
    const auto midiPath = pathOf(path);
    std::vector<std::string> problems;
    auto plan = loadMidiPlan(midiPath, current_->rate, static_cast<std::uint32_t>(current_->pcm.size() / 2),
                             current_->loop, current_->rollHints.midiOffset, problems);
    for (const auto& old : rollProblems_) notices_.removeAll(old);
    rollProblems_.clear();
    for (const auto& problem : problems) rollProblems_.push_back(QString::fromStdString(problem));
    notices_.append(rollProblems_);
    emit noticesChanged();

    if (!plan) {
        report(problems.empty() ? tr("Could not read %1").arg(QFileInfo(path).fileName())
                                : QString::fromStdString(problems.front()),
               true);
        return;
    }
    current_->midiFile = midiPath;
    current_->midiPlan = std::move(plan);
    midiOverridden_ = false;
    QSettings().remove(midiOverrideKey(current_->midiFile));
    watchRollHints();
    report(tr("Paired MIDI %1: %2 notes").arg(QFileInfo(path).fileName()).arg(current_->midiPlan->notes.size()));
    emit rollSourceChanged();
    emit currentChanged();
}

void Studio::install(std::shared_ptr<const MediaLibrary> library) {
    clearCurrent();
    ++loadToken_;
    pending_ = -1;
    library_ = std::move(library);
    scene_ = 0;
    sourceModel_.reset(library_.get());
    filter_.setText({});
    filter_.setKind({});
    filter_.setScene(-1);
    libraryNotes_.clear();
    for (const auto& note : library_->notes) libraryNotes_.push_back(QString::fromStdString(note));
    emit libraryChanged();

    auto summary = tr("Opened %1: %2 audio, %3 MIDI").arg(libraryName()).arg(audioCount()).arg(midiCount());
    if (library_->folder) summary += tr(" in %1").arg(folderCount(library_->scenes.size()));
    report(summary);

    // Automatically load a single opened file (or the first file if only one exists).
    if (!library_->folder && !library_->scenes.empty() && !library_->scenes.front().entries.empty()) {
        selectSound(library_->scenes.front().entries.front().id);
    }
}

QString Studio::libraryInfo() const {
    if (!library_ || !library_->folder) return {};
    return folderCount(library_->scenes.size());
}

void Studio::selectSound(int id) {
    if (!library_ || scene_ < 0 || std::size_t(scene_) >= library_->scenes.size()) return;
    const auto& entries = library_->scenes[std::size_t(scene_)].entries;
    if (id < 0 || std::size_t(id) >= entries.size()) return;
    const auto& entry = entries[std::size_t(id)];
    pending_ = id;
    clearCurrent();
    currentName_ = QString::fromStdString(entry.name);
    currentSet_ = QString::fromStdString(entry.group);
    loadAsync(entry, 0, false, false);
    emit currentChanged();
}

void Studio::selectEntry(int scene, int id) {
    if (!library_ || scene < 0 || std::size_t(scene) >= library_->scenes.size()) return;
    scene_ = scene;
    selectSound(id);
}

void Studio::selectChannelPair(int pair) {
    if (busy() || !current_ || current_->kind != MediaKind::Audio || pair < 0 ||
        static_cast<std::size_t>(pair) >= current_->channelChoices.size() || pair == channelPair()) {
        return;
    }
    const auto& entries = library_->scenes[std::size_t(scene_)].entries;
    if (current_->id < 0 || std::size_t(current_->id) >= entries.size()) return;
    loadAsync(entries[std::size_t(current_->id)], unsigned(pair), true, false, current_->decoded,
              unsigned(audioTrack()));
}

void Studio::selectAudioTrack(int track) {
    if (busy() || !current_ || current_->kind != MediaKind::Audio || !current_->decoded || track < 0 ||
        static_cast<std::size_t>(track) >= current_->decoded->tracks.size() || track == audioTrack()) {
        return;
    }
    const auto& entries = library_->scenes[std::size_t(scene_)].entries;
    if (current_->id < 0 || std::size_t(current_->id) >= entries.size()) return;
    loadAsync(entries[std::size_t(current_->id)], 0, true, true, nullptr, unsigned(track));
}

void Studio::cancelRetrack() {
    ++retrackToken_;
    if (cancelRetrack_) cancelRetrack_->store(true);
    cancelRetrack_.reset();
    retracking_ = false;
}

void Studio::dropSpectrogram() {
    ++analysisToken_;
    for (auto& made : analyses_) {
        if (made.cancel) made.cancel->store(true);
        made = {};
    }
    cancelRetrack();
    setSeparationProgress(-1);
    if (!spectrogram_ && !analysing_) return;
    spectrogram_.reset();
    analysing_ = false;
    emit spectrogramChanged();
}

bool Studio::basicPitchAvailable() const { return basic_pitch::available(); }

void Studio::setAnalysisMode(int mode) {
    if (mode < 0 || mode > 3 || mode == analysisMode()) return;
    if (mode == int(StreamAnalysis::BasicPitch) && !basicPitchAvailable()) return;
    analysisMode_ = StreamAnalysis(mode);
    QSettings().setValue("StreamStage/analysis", mode);
    emit analysisModeChanged();
    emit rollSourceChanged();
    showAnalysis();
}

void Studio::setNewTracker(bool on) {
    if (on == newTracker_) return;
    newTracker_ = on;
    QSettings().setValue("StreamStage/newTracker", on);
    emit newTrackerChanged();
    if (spectrogram_ && !analysing_) retrackAsync();
}

bool Studio::stemSeparationAvailable() const { return stems::available(); }

void Studio::setSeparateVocals(bool on) {
    if (on && !stemSeparationAvailable()) on = false;
    if (on == separateVocals_) return;
    separateVocals_ = on;
    QSettings().setValue("StreamStage/separateVocals", on);
    emit separateVocalsChanged();
    // Another stem means another listening: the notes found so far were heard from a different signal.
    analyzeAsync();
}

void Studio::setSeparationProgress(double progress) {
    if (progress == separationProgress_) return;
    separationProgress_ = progress;
    emit separationProgressChanged();
}

void Studio::setVocalMode(bool on) {
    if (on == vocalMode_) return;
    vocalMode_ = on;
    QSettings().setValue("StreamStage/vocalMode", on);
    emit vocalModeChanged();
    refreshShown();
}

void Studio::setVocalVoice(int voice) {
    voice = std::clamp(voice, 0, 2);
    if (voice == vocalVoice_) return;
    vocalVoice_ = voice;
    // The choice is this file's, and also what a file with none of its own starts with.
    QSettings settings;
    settings.setValue("StreamStage/vocalVoice", voice);
    if (current_) {
        const auto key = vocalVoiceKey(current_->filePath);
        if (!key.isEmpty()) settings.setValue(key, voice);
    }
    emit vocalModeChanged();
    refreshShown();
}

void Studio::setVocalStart(double seconds) {
    const auto value = seconds < 0 ? -1.0 : seconds;
    if (value == vocalStart_) return;
    vocalStart_ = value;
    saveVocalTrim();
    emit vocalTrimChanged();
    refreshShown();
}

void Studio::setVocalEnd(double seconds) {
    const auto value = seconds < 0 ? -1.0 : seconds;
    if (value == vocalEnd_) return;
    vocalEnd_ = value;
    saveVocalTrim();
    emit vocalTrimChanged();
    refreshShown();
}

void Studio::clearVocalTrim() {
    if (vocalStart_ < 0 && vocalEnd_ < 0) return;
    vocalStart_ = vocalEnd_ = -1;
    saveVocalTrim();
    emit vocalTrimChanged();
    refreshShown();
}

void Studio::saveVocalTrim() const {
    if (!current_) return;
    const auto key = vocalTrimKey(current_->filePath);
    if (key.isEmpty()) return;
    if (vocalStart_ < 0 && vocalEnd_ < 0) QSettings().remove(key);
    else QSettings().setValue(key, QList<QVariant>{vocalStart_, vocalEnd_});
}

void Studio::restoreVocalTrim() {
    vocalStart_ = vocalEnd_ = -1;
    // A file keeps the voice picked for it; others use the last one chosen anywhere.
    const auto voiceKey = current_ ? vocalVoiceKey(current_->filePath) : QString();
    const auto fallback = std::clamp(QSettings().value("StreamStage/vocalVoice", 1).toInt(), 0, 2);
    const auto voice = voiceKey.isEmpty() ? fallback : std::clamp(QSettings().value(voiceKey, fallback).toInt(), 0, 2);
    if (voice != vocalVoice_) {
        vocalVoice_ = voice;
        emit vocalModeChanged();
    }
    const auto key = current_ ? vocalTrimKey(current_->filePath) : QString();
    if (!key.isEmpty()) {
        const auto saved = QSettings().value(key).toList();
        if (saved.size() == 2) {
            vocalStart_ = saved[0].toDouble();
            vocalEnd_ = saved[1].toDouble();
        }
    }
    trimSource_.reset();
    trimmed_.reset();
    emit vocalTrimChanged();
}

// All the vocal grids come from one listening, so changing which is shown is only a matter of picking again.
void Studio::refreshShown() {
    const auto base = analysis(analysisMode_).grid;
    const auto shown = displayed(base);
    if (!base || analysing_ || shown == spectrogram_) return;
    spectrogram_ = shown;
    emit spectrogramChanged();
}

std::shared_ptr<const Spectrogram> Studio::displayed(const std::shared_ptr<const Spectrogram>& grid) const {
    if (!vocalMode_ || !grid || !grid->vocal) return grid;
    const auto& voice = grid->vocalFor(vocalVoice_);
    if (vocalStart_ < 0 && vocalEnd_ < 0) return voice;
    auto* self = const_cast<Studio*>(this);
    if (self->trimSource_ == voice && self->trimmedStart_ == vocalStart_ && self->trimmedEnd_ == vocalEnd_)
        return self->trimmed_;

    // Rows outside the singing are cleared; ribbons are cut to it too. The copy keeps the keys and range of the original.
    auto copy = std::make_shared<Spectrogram>(*voice);
    copy->vocal = copy->vocalLow = copy->vocalHigh = nullptr;
    const auto rowOf = [&](double seconds) { return std::size_t(std::max(0.0, seconds) / copy->hop); };
    const auto from = vocalStart_ < 0 ? std::size_t(0) : std::min(copy->rows, rowOf(vocalStart_));
    const auto to = vocalEnd_ < 0 ? copy->rows : std::min(copy->rows, rowOf(vocalEnd_));
    const auto clear = [&](std::size_t a, std::size_t b) {
        if (a >= b) return;
        std::fill(copy->level.begin() + std::ptrdiff_t(a * spectrumKeys), copy->level.begin() + std::ptrdiff_t(b * spectrumKeys), 0);
    };
    clear(0, from);
    clear(std::max(to, from), copy->rows);
    // Ribbons are cut to the sung rows rather than dropped, so one crossing a marker keeps its sung part.
    const auto keepTo = std::max(to, from);
    std::vector<PitchContour> cut;
    for (auto& c : copy->contours) {
        const auto begin = std::size_t(c.startRow), end = begin + c.pitch.size();
        const auto lo = std::max(begin, from), hi = std::min(end, keepTo);
        if (lo >= hi) continue;
        if (lo != begin || hi != end) {
            PitchContour part;
            part.startRow = std::uint32_t(lo);
            part.pitch.assign(c.pitch.begin() + std::ptrdiff_t(lo - begin), c.pitch.begin() + std::ptrdiff_t(hi - begin));
            if (!c.strength.empty())
                part.strength.assign(c.strength.begin() + std::ptrdiff_t(lo - begin), c.strength.begin() + std::ptrdiff_t(hi - begin));
            cut.push_back(std::move(part));
        } else {
            cut.push_back(std::move(c));
        }
    }
    copy->contours = std::move(cut);
    self->trimSource_ = voice;
    self->trimmed_ = copy;
    self->trimmedStart_ = vocalStart_;
    self->trimmedEnd_ = vocalEnd_;
    return copy;
}

void Studio::analyzeAsync() {
    dropSpectrogram();
    showAnalysis();
}

void Studio::showAnalysis() {
    cancelRetrack();
    if (!current_ || current_->kind == MediaKind::Midi || current_->pcm.empty()) return;
    const auto& made = analysis(analysisMode_);
    spectrogram_ = displayed(made.grid);
    analysing_ = !made.grid;
    if (analysing_ && !made.cancel) startAnalysis(analysisMode_);
    emit spectrogramChanged();
    if (!spectrogram_) return;
    if (made.generation != hintsGeneration_ || made.newTracker != newTracker_) retrackAsync();
    analyzePartner();
}

void Studio::startAnalysis(StreamAnalysis mode) {
    const auto token = analysisToken_;
    const auto cancel = std::make_shared<std::atomic<bool>>(false);
    analysis(mode).cancel = cancel;
    const auto generation = hintsGeneration_;
    const auto newTracker = newTracker_;
    auto* watcher = new QFutureWatcher<std::shared_ptr<const Spectrogram>>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, token, mode, generation, newTracker] {
        watcher->deleteLater();
        if (token != analysisToken_) return;
        std::shared_ptr<const Spectrogram> result;
        try {
            result = watcher->result();
        } catch (...) {
        }
        analysisFinished(mode, result, generation, newTracker);
    });
    const bool separate = mode == StreamAnalysis::BasicPitch && separateVocals_ && stemSeparationAvailable();
    QPointer<Studio> self(this);
    watcher->setFuture(QtConcurrent::run([sound = current_, cancel, mode, hints = current_->rollHints,
                                          tracker = tracker(), separate, self, token] {
        // With "Separate vocals" Basic Pitch listens to the isolated voice, which is made once per sound.
        std::shared_ptr<const std::vector<std::int16_t>> vocals;
        if (separate) {
            {
                std::lock_guard<std::mutex> lock(sound->stem->mutex);
                vocals = sound->stem->vocals;
            }
            if (!vocals) {
                const auto progress = [self, token](double fraction) {
                    if (!self) return;
                    QMetaObject::invokeMethod(self.data(), [self, token, fraction] {
                        if (self && token == self->analysisToken_) self->setSeparationProgress(fraction);
                    }, Qt::QueuedConnection);
                };
                auto stem = stems::separateVocals(sound->pcm, sound->rate, cancel.get(), progress);
                if (stem.empty()) {
                    if (!cancel->load() && self)
                        QMetaObject::invokeMethod(self.data(), [self] {
                            if (self) self->report(tr("Could not separate the vocals from this track"), true);
                        }, Qt::QueuedConnection);
                    return std::make_shared<const Spectrogram>();
                }
                vocals = std::make_shared<const std::vector<std::int16_t>>(std::move(stem));
                std::lock_guard<std::mutex> lock(sound->stem->mutex);
                sound->stem->vocals = vocals;
            }
        }
        const auto& heard = vocals ? *vocals : sound->pcm;
        return std::make_shared<const Spectrogram>(
            analyzeSpectrogram(heard, sound->rate, cancel.get(), mode, sound->loop, &hints, tracker));
    }));
}

void Studio::analysisFinished(StreamAnalysis mode, std::shared_ptr<const Spectrogram> result, std::uint64_t generation,
                              bool newTracker) {
    auto& made = analysis(mode);
    made.cancel.reset();
    if (mode == StreamAnalysis::BasicPitch) setSeparationProgress(-1);
    if (result && !result->empty()) {
        made.grid = std::move(result);
        made.generation = generation;
        made.newTracker = newTracker;
    }
    if (mode != analysisMode_ || !analysing_) return;
    analysing_ = false;
    spectrogram_ = displayed(made.grid);
    emit spectrogramChanged();
    if (!spectrogram_) return;
    if (made.generation != hintsGeneration_ || made.newTracker != newTracker_) retrackAsync();
    analyzePartner();
}

void Studio::analyzePartner() {
    if (analysisMode_ != StreamAnalysis::Detailed && analysisMode_ != StreamAnalysis::Aer) return;
    const auto other = analysisMode_ == StreamAnalysis::Detailed ? StreamAnalysis::Aer : StreamAnalysis::Detailed;
    const auto& made = analysis(other);
    if (!made.grid && !made.cancel) startAnalysis(other);
}

void Studio::setRollSource(int source) {
    if (source < 0 || source > midiSource || source == rollSource() || (source == midiSource && !hasMidi())) return;
    if (hasMidi()) {
        midiOverridden_ = source != midiSource;
        QSettings settings;
        if (midiOverridden_) settings.setValue(midiOverrideKey(current_->midiFile), true);
        else settings.remove(midiOverrideKey(current_->midiFile));
    }
    if (source != midiSource) setAnalysisMode(source);
    emit rollSourceChanged();
    emit currentChanged();
}

void Studio::watchRollHints() {
    if (!rollWatcher_.files().isEmpty()) rollWatcher_.removePaths(rollWatcher_.files());
    if (!rollWatcher_.directories().isEmpty()) rollWatcher_.removePaths(rollWatcher_.directories());
    rollReload_.stop();
    rollText_.clear();
    midiBytes_.clear();
    rollProblems_.clear();
    midiOverridden_ = false;
    if (!current_ || current_->rollHintsFile.empty()) {
        emit rollSourceChanged();
        return;
    }
    const auto roll = QString::fromStdString(toUtf8(current_->rollHintsFile));
    const auto midi = QString::fromStdString(toUtf8(current_->midiFile));
    rollText_ = readAll(roll);
    midiBytes_ = readAll(midi);
    midiOverridden_ = QSettings().value(midiOverrideKey(current_->midiFile), false).toBool();
    for (const auto& name : {QFileInfo(roll).fileName(), QFileInfo(midi).fileName()}) {
        for (const auto& notice : notices_) {
            if (notice.contains(name) && !rollProblems_.contains(notice)) rollProblems_.push_back(notice);
        }
    }
    for (const auto& file : {roll, midi}) {
        if (QFileInfo::exists(file)) rollWatcher_.addPath(file);
    }
    QStringList folders{QFileInfo(roll).absolutePath()};
    if (!folders.contains(QFileInfo(midi).absolutePath())) folders.push_back(QFileInfo(midi).absolutePath());
    rollWatcher_.addPaths(folders);
    emit rollSourceChanged();
}

void Studio::reloadRollHints() {
    if (!current_ || current_->rollHintsFile.empty()) return;
    if (!std::filesystem::exists(current_->midiFile)) {
        auto other = current_->midiFile;
        other.replace_extension(current_->midiFile.extension() == ".mid" ? ".midi" : ".mid");
        if (std::filesystem::exists(other)) current_->midiFile = other;
    }
    const auto roll = QString::fromStdString(toUtf8(current_->rollHintsFile));
    const auto midi = QString::fromStdString(toUtf8(current_->midiFile));
    for (const auto& file : {roll, midi}) {
        if (QFileInfo::exists(file) && !rollWatcher_.files().contains(file)) rollWatcher_.addPath(file);
    }
    const auto text = readAll(roll), bytes = readAll(midi);
    const bool rollChanged = text != rollText_, midiChanged = bytes != midiBytes_;
    if (!rollChanged && !midiChanged) return;
    rollText_ = text;
    midiBytes_ = bytes;
    std::vector<std::string> problems;
    const auto offset = current_->rollHints.midiOffset;
    current_->rollHints = loadRollHints(current_->rollHintsFile, current_->rollHintsSound, problems);
    const bool hadMidi = hasMidi();
    const bool replan = midiChanged || current_->rollHints.midiOffset != offset;
    if (replan) {
        current_->midiPlan = loadMidiPlan(current_->midiFile, current_->rate, std::uint32_t(current_->pcm.size() / 2),
                                          current_->loop, current_->rollHints.midiOffset, problems);
        if (!hadMidi && hasMidi())
            midiOverridden_ = QSettings().value(midiOverrideKey(current_->midiFile), false).toBool();
    } else if (hasMidi()) {
        loadMidiPlan(current_->midiFile, current_->rate, std::uint32_t(current_->pcm.size() / 2), current_->loop,
                     current_->rollHints.midiOffset, problems);
    }
    for (const auto& old : rollProblems_) notices_.removeAll(old);
    rollProblems_.clear();
    for (const auto& problem : problems) rollProblems_.push_back(QString::fromStdString(problem));
    notices_.append(rollProblems_);
    emit noticesChanged();
    if (!problems.empty()) {
        report(tr("%1 problem(s) in the roll's sidecars; see the notices").arg(problems.size()), true);
    } else if (replan) {
        report(hasMidi() ? tr("Notes from %1: %2").arg(QFileInfo(midi).fileName()).arg(current_->midiPlan->notes.size())
                         : tr("No MIDI beside the audio; the roll is listened for"));
    } else {
        report(tr("Roll hints from %1: %2 rule(s)").arg(QFileInfo(roll).fileName()).arg(current_->rollHints.rules.size()));
    }
    if (rollChanged) {
        ++hintsGeneration_;
        if (spectrogram_ && !analysing_) retrackAsync();
    }
    if (replan) {
        emit rollSourceChanged();
        emit currentChanged();
    }
}

void Studio::retrackAsync() {
    if (!spectrogram_ || !current_ || spectrogram_->fitted.empty()) return;
    const auto token = ++retrackToken_;
    if (cancelRetrack_) cancelRetrack_->store(true);
    cancelRetrack_ = std::make_shared<std::atomic<bool>>(false);
    retracking_ = true;
    emit videoChanged();
    auto* watcher = new QFutureWatcher<std::shared_ptr<const Spectrogram>>(this);
    const auto mode = analysisMode_;
    const auto generation = hintsGeneration_;
    const auto newTracker = newTracker_;
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, token, mode, generation, newTracker] {
        watcher->deleteLater();
        if (token != retrackToken_) return;
        retracking_ = false;
        std::shared_ptr<const Spectrogram> result;
        try {
            result = watcher->result();
        } catch (...) {
        }
        if (result && !result->empty()) {
            spectrogram_ = result;
            analysis(mode).grid = result;
            analysis(mode).generation = generation;
            analysis(mode).newTracker = newTracker;
            emit spectrogramChanged();
        } else {
            emit videoChanged();
        }
    });
    watcher->setFuture(QtConcurrent::run([base = spectrogram_, hints = current_->rollHints, cancel = cancelRetrack_,
                                          tracker = tracker()] {
        return std::make_shared<const Spectrogram>(retrackSpectrogram(*base, hints, cancel.get(), tracker));
    }));
}

void Studio::loadAsync(const MediaEntry& entry, unsigned pair, bool switchingStream, bool switchingTrack,
                       std::shared_ptr<const DecodedAudio> cachedDecoded, unsigned audioTrack) {
    const auto token = ++loadToken_;
    const QString label = switchingTrack ? tr("Extracting audio track…")
                          : switchingStream ? tr("Switching channels…")
                          : (isVideoExtension(entry.path) ? tr("Extracting audio from %1…").arg(currentName_)
                                                           : tr("Loading %1…").arg(currentName_));
    setBusy(+1, label);
    auto* watcher = new QFutureWatcher<LoadOutcome>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, token, switchingStream, switchingTrack] {
        const auto outcome = watcher->result();
        watcher->deleteLater();
        setBusy(-1);
        finishLoad(outcome, token, switchingStream, switchingTrack);
    });
    watcher->setFuture(QtConcurrent::run([entry, pair, cachedDecoded, audioTrack]() -> LoadOutcome {
        try {
            return {std::make_shared<LoadedSound>(loadSound(entry, pair, cachedDecoded, audioTrack)), {}};
        } catch (const std::exception& error) {
            return {nullptr, describe(error)};
        }
    }));
}

void Studio::finishLoad(const LoadOutcome& outcome, std::uint64_t token, bool switchingStream, bool switchingTrack) {
    if (token != loadToken_) return;
    if (switchingStream) {
        if (outcome.sound) {
            const auto seconds = position();
            const auto resume = playing_;
            current_ = outcome.sound;
            spatialSources_ = buildSpatialSources(*current_, spatialSettings_.preset, spatialOriginalMix());
            emit spatialSourcesChanged();
            analyzeAsync();
            watchRollHints();
            startAudio();
            seek(seconds);
            if (resume) play();
            if (!resume || playing_) {
                if (switchingTrack && !audioTracks().isEmpty()) {
                    report(tr("Listening to %1").arg(audioTracks().at(audioTrack())));
                } else {
                    report(tr("Listening to channels %1").arg(channelPairs().at(channelPair())));
                }
            }
        } else {
            report(switchingTrack ? tr("Could not extract audio track: %1").arg(outcome.error)
                                  : tr("Could not switch channels: %1").arg(outcome.error),
                   true);
        }
        emit currentChanged();
        return;
    }
    if (!outcome.sound) {
        report(tr("Could not load %1: %2").arg(currentName_, outcome.error), true);
        notices_ = QStringList{outcome.error};
        emit noticesChanged();
        emit currentChanged();
        return;
    }
    current_ = outcome.sound;
    restoreVocalTrim();
    spatialOriginalMix_ = true; // Every newly opened stream starts as its original mix.
    spatialSources_ = buildSpatialSources(*current_, spatialSettings_.preset, spatialOriginalMix());
    emit spatialSourcesChanged();
    emit spatialChanged();
    analyzeAsync();
    setRepeat(hasLoop());
    const auto notice = [this](const std::string& line) {
        const auto text = QString::fromStdString(line);
        if (!notices_.contains(text)) notices_.push_back(text);
    };
    for (const auto& line : current_->diagnostics) notice(line);
    if (current_->plan) {
        for (const auto& line : current_->plan->diagnostics) notice(line);
    }
    watchRollHints();
    emit noticesChanged();
    startAudio();
    if (current_->pcm.empty()) report(tr("%1 is empty").arg(currentName_));
    else report(tr("%1 ready — %2 Hz, %3 s").arg(currentName_).arg(rate()).arg(duration(), 0, 'f', 1));
    emit currentChanged();
    emit positionChanged();
}

void Studio::startAudio() {
    teardownAudio();
    if (!current_ || current_->pcm.empty()) return;
    if (usingSpatial()) {
        if (spatialSources_.empty()) spatialSources_ = buildSpatialSources(*current_, spatialSettings_.preset, spatialOriginalMix());
        auto engine = std::make_unique<SpatialAudioEngine>();
        engine->setRepeat(repeat_);
        engine->setGain(playbackGain());
        engine->setVolume(volume_);
        QString error;
        if (engine->prepare(current_, spatialSources_, spatialSettings(), error)) {
            spatial_ = std::move(engine);
            return;
        }
        report(tr("Spatial audio failed (%1); using stereo playback").arg(error), true);
    }
    const auto output = QMediaDevices::defaultAudioOutput();
    if (output.isNull()) return;
    device_ = std::make_unique<PcmDevice>(
        std::shared_ptr<const std::vector<std::int16_t>>(current_, &current_->pcm), current_->loop);
    device_->setRepeat(repeat_);
    device_->setGain(playbackGain());
    QAudioFormat format;
    format.setSampleRate(int(current_->rate));
    format.setChannelCount(2);
    format.setSampleFormat(QAudioFormat::Int16);
    sink_ = std::make_unique<QAudioSink>(output, format);
    sink_->setBufferSize(int(current_->rate) / 8 * 4);
    sink_->setVolume(float(volume_));
    connect(sink_.get(), &QAudioSink::stateChanged, this, [this](QAudio::State state) {
        if (audioTrace_ && sink_ && device_) audioTrace_->record(*sink_, *device_, state, true);
        if (playing_ && state == QAudio::StoppedState && sink_ && sink_->error() != QAudio::NoError) playbackFailed();
    });
}

bool Studio::startSink() {
    sink_->start(device_.get());
    if (sink_->state() == QAudio::StoppedState || sink_->error() != QAudio::NoError) {
        playbackFailed();
        return false;
    }
    return true;
}

void Studio::primeSink() {
    primeTimer_.stop();
    if (sink_ && sink_->state() != QAudio::StoppedState) return;
    if (!sink_ || !device_ || playing_) return;
    sink_->start(device_.get());
    if (sink_->state() == QAudio::StoppedState || sink_->error() != QAudio::NoError) return;
    sink_->suspend();
    // Nothing queued has been heard, so everything served so far is still waiting in the sink.
    suspendedBuffered_ = device_->served();
}

void Studio::playbackFailed() {
    ticker_.stop();
    if (spatial_) {
        spatial_->stop();
    }
    if (sink_) sink_->reset();
    if (device_) device_->seek(0);
    resetClock();
    report(tr("Audio playback failed"), true);
    if (playing_) {
        playing_ = false;
        emit playingChanged();
    }
    emit positionChanged();
}

void Studio::teardownAudio() {
    primeTimer_.stop();
    ticker_.stop();
    if (spatial_) {
        spatial_->stop();
        spatial_.reset();
    }
    if (sink_) sink_->reset();
    sink_.reset();
    device_.reset();
    if (playing_) {
        playing_ = false;
        emit playingChanged();
    }
}

double Studio::audiblePosition() const {
    if (!current_ || !current_->rate) return 0;
    if (spatial_) return spatial_->audibleFrame() / current_->rate;
    if (!device_) return 0;
    return device_->audibleFrame(sinkBuffered()) / current_->rate;
}

std::uint64_t Studio::sinkBuffered() const {
    if (!sink_) return 0;
    switch (sink_->state()) {
    case QAudio::ActiveState:
    case QAudio::IdleState:
        return std::uint64_t(std::max<qsizetype>(0, sink_->bufferSize() - sink_->bytesFree()) / 4);
    // Still holds what it was about to play, but bytesFree() reads zero now: use the count taken on suspending.
    case QAudio::SuspendedState: return suspendedBuffered_;
    default: return 0;
    }
}

bool Studio::audioAdvancing() const {
    if (!playing_) return false;
    position();
    return advancing_;
}

double Studio::position() const {
    const auto heard = audiblePosition();
    if (!playing_) return heard;
    const auto now = double(clock_.nsecsElapsed()) * 1e-9;
    // The output counts as running once the heard position moves, and as stalled when it stops moving for a while.
    if (!advancing_) {
        if (lastHeard_ >= 0 && heard != lastHeard_) {
            advancing_ = true;
            lastHeardAt_ = now;
        }
    } else if (heard != lastHeard_) {
        lastHeardAt_ = now;
    } else if (now - lastHeardAt_ > 0.15) {
        advancing_ = false;
    }
    lastHeard_ = heard;
    if (!clockValid_ || heard == clockStart_) {
        if (!clockValid_) clockStart_ = heard;
        clockValid_ = true;
        clockPosition_ = heard;
        clockAt_ = now;
        return heard;
    }
    const auto elapsed = now - clockAt_;
    auto predicted = clockPosition_ + elapsed;
    const auto error = heard - predicted;
    if (std::abs(error) > 0.15) predicted = heard;
    else predicted += error * (1 - std::exp(-elapsed / 1.5));
    clockPosition_ = predicted;
    clockAt_ = now;
    return std::clamp(predicted, 0.0, duration());
}

void Studio::play() {
    primeTimer_.stop();
    if (spatial_) {
        if (playing_) return;
        if (spatial_->audibleFrame() >= double(spatial_->frames())) spatial_->seek(0);
        if (!spatial_->start()) {
            playbackFailed();
            return;
        }
        playing_ = true;
        resetClock();
        ticker_.start();
        emit playingChanged();
        return;
    }
    if (!device_ || !sink_) {
        if (current_) report(tr("No audio output device is available"), true);
        return;
    }
    if (playing_) return;
    // Frames handed to the sink are not frames heard: only discard the kept buffer once the audible position is the end.
    if (sink_->state() == QAudio::SuspendedState && device_->audibleFrame(sinkBuffered()) >= double(device_->frames())) {
        sink_->reset();
        device_->seek(0);
    }
    if (sink_->state() == QAudio::SuspendedState) {
        // Picks up right where pause left off, with the buffer it kept: no refill, no jump.
        sink_->resume();
        if (sink_->error() != QAudio::NoError) {
            playbackFailed();
            return;
        }
    } else {
        if (device_->position() >= device_->frames()) device_->seek(0);
        if (!startSink()) return;
    }
    playing_ = true;
    resetClock();
    ticker_.start();
    emit playingChanged();
}

void Studio::pause() {
    if (!playing_) return;
    // Pausing holds the output where it is, buffered audio and all, so play resumes at once from the exact
    // sample that was last heard. Flushing and seeking here made every resume refill from scratch.
    if (spatial_) {
        spatial_->pause();
        playing_ = false;
        resetClock();
        ticker_.stop();
        emit playingChanged();
        emit positionChanged();
        return;
    }
    suspendedBuffered_ = sinkBuffered();
    sink_->suspend();
    playing_ = false;
    resetClock();
    ticker_.stop();
    emit playingChanged();
    emit positionChanged();
}

void Studio::stop() {
    pause();
    if (spatial_) spatial_->seek(0);
    else if (device_) {
        if (sink_) sink_->reset();
        device_->seek(0);
        primeTimer_.start();
    }
    emit positionChanged();
}

void Studio::togglePlay() { playing() ? pause() : play(); }

void Studio::seek(double seconds) {
    if (!current_ || (!device_ && !spatial_)) return;
    const auto frame = std::uint64_t(std::clamp(seconds, 0.0, duration()) * current_->rate);
    const bool resume = playing_;
    if (spatial_) {
        if (resume) {
            spatial_->pause();
            playing_ = false;
        }
        spatial_->seek(frame);
        resetClock();
        if (resume) {
            if (spatial_->start()) playing_ = true;
            else emit playingChanged();
        }
        emit positionChanged();
        return;
    }
    // A paused sink is suspended with audio from the old spot still queued: drop it too.
    sink_->reset();
    if (resume) playing_ = false;
    device_->seek(frame);
    resetClock();
    if (resume) {
        if (startSink()) playing_ = true;
        else emit playingChanged();
    } else {
        primeTimer_.start();
    }
    emit positionChanged();
}

void Studio::setRepeat(bool repeat) {
    if (repeat == repeat_) return;
    repeat_ = repeat;
    if (spatial_) spatial_->setRepeat(repeat);
    if (device_) device_->setRepeat(repeat);
    emit repeatChanged();
}

double Studio::playbackGain() const {
    if (!current_) return 1.0;
    return playbackLevel(autoVolume_ ? std::pow(10.0, current_->autoGainDb / 20) : 1.0, current_->clipGain);
}

void Studio::setAutoVolume(bool enabled) {
    if (enabled == autoVolume_) return;
    autoVolume_ = enabled;
    QSettings().setValue("Playback/autoVolume", enabled);
    const auto gain = playbackGain();
    if (spatial_) spatial_->setGain(gain);
    if (device_) device_->setGain(gain);
    emit autoVolumeChanged();
}

void Studio::setVolume(double volume) {
    volume = std::clamp(volume, 0.0, 1.0);
    if (volume == volume_) return;
    volume_ = volume;
    if (spatial_) spatial_->setVolume(volume);
    if (sink_) sink_->setVolume(float(volume));
    emit volumeChanged();
}

void Studio::tick() {
    if (audioTrace_ && playing_ && sink_ && device_)
        audioTrace_->record(*sink_, *device_, sink_->state(), false);
    if (playing_ && spatial_ && spatial_->atEnd()) {
        spatial_->stop();
        playing_ = false;
        ticker_.stop();
        emit playingChanged();
    }
    if (playing_ && device_ && sink_ && sink_->state() == QAudio::IdleState && device_->atEnd()) {
        sink_->stop();
        device_->seek(0);
        playing_ = false;
        ticker_.stop();
        emit playingChanged();
    }
    emit positionChanged();
}

QVariantList Studio::spatialSources() const {
    QVariantList list;
    list.reserve(static_cast<int>(spatialSources_.size()));
    for (int i = 0; i < static_cast<int>(spatialSources_.size()); ++i) {
        const auto& src = spatialSources_[static_cast<std::size_t>(i)];
        list.push_back(QVariantMap{
            {"index", i},
            {"id", int(src.id)},
            {"name", src.name},
            {"color", src.color},
            {"percussion", src.percussion},
            {"lfe", src.lfe},
            {"muted", src.muted},
            {"azimuth", src.position.azimuthDeg},
            {"elevation", src.position.elevationDeg},
            {"distance", src.position.distance},
        });
    }
    return list;
}

void Studio::setSpatialEnabled(bool enabled) {
    if (!spatialSupported()) enabled = false;
    if (enabled == spatialEnabled_) return;
    spatialEnabled_ = enabled;
    QSettings().setValue("SpatialAudio/enabled", enabled);
    emit spatialChanged();
    if (current_) {
        const auto seconds = position();
        const auto resume = playing_;
        startAudio();
        seek(seconds);
        if (resume) play();
    }
}

void Studio::pushSpatialPositions() {
    if (spatial_) {
        for (int i = 0; i < static_cast<int>(spatialSources_.size()); ++i) {
            spatial_->updateSourcePosition(i, spatialSources_[static_cast<std::size_t>(i)].position);
        }
    }
    emit spatialSourcesChanged();
}

// Leaves the original mix for a user-chosen look: Room and Spread then apply as set. Positions stay put.
void Studio::leaveOriginalMix() { spatialOriginalMix_ = false; }

bool Studio::spatialOriginalMixEdited() const {
    if (!spatialOriginalMix()) return false;
    return std::any_of(spatialSources_.begin(), spatialSources_.end(), [](const SpatialSource& s) {
        if (s.lfe) return false;
        const auto& a = s.position;
        const auto& b = s.layoutPosition;
        return std::abs(a.azimuthDeg - b.azimuthDeg) > 0.5 || std::abs(a.elevationDeg - b.elevationDeg) > 0.5 ||
               std::abs(a.distance - b.distance) > 0.01;
    });
}

void Studio::restoreOriginalMix() {
    if (!spatialOriginalMixAvailable()) return;
    const bool wasOriginal = spatialOriginalMix();
    spatialOriginalMix_ = true;
    // Always reapply the stream layout, even when already in Original mix, so moved speakers snap back.
    if (!spatialSources_.empty()) {
        applyOriginalLayout(spatialSources_);
        pushSpatialPositions();
    }
    if (!wasOriginal) {
        if (spatial_) spatial_->updateSettings(spatialSettings());
        emit spatialChanged();
    }
}

void Studio::setSpatialOriginalMix(bool enabled) {
    if (!spatialOriginalMixAvailable()) return;
    if (enabled) {
        restoreOriginalMix();
        return;
    }
    if (!spatialOriginalMix()) return;
    {
        leaveOriginalMix();
        if (current_ && !spatialSources_.empty()) {
            applySpatialPreset(spatialSources_, current_->kind, spatialSettings_.preset);
            pushSpatialPositions();
        }
    }
    if (spatial_) spatial_->updateSettings(spatialSettings());
    emit spatialChanged();
}

void Studio::setSpatialPreset(int preset) {
    preset = std::clamp(preset, 0, 2);
    const auto next = SpatialPreset(preset);
    if (next == spatialSettings_.preset && !spatialOriginalMix()) return;
    spatialSettings_.preset = next;
    QSettings().setValue("SpatialAudio/preset", preset);
    const bool wasOriginal = spatialOriginalMix();
    leaveOriginalMix();
    if (current_ && !spatialSources_.empty()) {
        applySpatialPreset(spatialSources_, current_->kind, next);
        pushSpatialPositions();
    }
    if (wasOriginal && spatial_) spatial_->updateSettings(spatialSettings());
    emit spatialChanged();
}

void Studio::setSpatialRoom(int room) {
    room = std::clamp(room, 0, 3);
    const auto next = SpatialRoom(room);
    if (next == spatialSettings().room) return;
    leaveOriginalMix();
    spatialSettings_.room = next;
    QSettings().setValue("SpatialAudio/room", room);
    if (spatial_) spatial_->updateSettings(spatialSettings());
    emit spatialChanged();
}

void Studio::setSpatialSpread(double spread) {
    spread = std::clamp(spread, 0.2, 2.0);
    if (std::abs(spread - spatialSettings().spread) < 1e-6) return;
    leaveOriginalMix();
    spatialSettings_.spread = spread;
    QSettings().setValue("SpatialAudio/spread", spread);
    if (spatial_) spatial_->updateSettings(spatialSettings());
    emit spatialChanged();
}

void Studio::setSpatialHeadTracking(bool enabled) {
    if (!spatialHeadTrackingSupported()) enabled = false;
    if (enabled == spatialSettings_.headTracking) return;
    spatialSettings_.headTracking = enabled;
    QSettings().setValue("SpatialAudio/headTracking", enabled);
    if (spatial_) spatial_->updateSettings(spatialSettings());
    emit spatialChanged();
}

void Studio::setSpatialSourcePosition(int index, double azimuth, double elevation, double distance) {
    if (index < 0 || static_cast<std::size_t>(index) >= spatialSources_.size()) return;
    auto& pos = spatialSources_[static_cast<std::size_t>(index)].position;
    pos.azimuthDeg = std::clamp(azimuth, -180.0, 180.0);
    pos.elevationDeg = std::clamp(elevation, -45.0, 60.0);
    pos.distance = std::clamp(distance, 0.5, 4.5);
    if (spatial_) spatial_->updateSourcePosition(index, pos);
    emit spatialSourcesChanged();
}

void Studio::setSpatialSourceMuted(int index, bool muted) {
    if (index < 0 || static_cast<std::size_t>(index) >= spatialSources_.size()) return;
    spatialSources_[static_cast<std::size_t>(index)].muted = muted;
    if (spatial_) spatial_->updateSourceMuted(index, muted);
    emit spatialSourcesChanged();
}

void Studio::resetSpatialPositions() {
    if (!current_ || spatialSources_.empty()) return;
    if (spatialOriginalMix()) applyOriginalLayout(spatialSources_);
    else applySpatialPreset(spatialSources_, current_->kind, spatialSettings_.preset);
    if (spatial_) {
        for (int i = 0; i < static_cast<int>(spatialSources_.size()); ++i) {
            spatialSources_[static_cast<std::size_t>(i)].muted = false;
            spatial_->updateSourcePosition(i, spatialSources_[static_cast<std::size_t>(i)].position);
            spatial_->updateSourceMuted(i, false);
        }
    }
    emit spatialSourcesChanged();
}

QColor Studio::trackColor(int track) const { return gui::trackColor(unsigned(track)); }

QString Studio::suggestedFolder() const {
    const auto folder = !exportFolder_.isEmpty() ? exportFolder_
                        : current_ ? QString::fromStdString(toUtf8(current_->filePath.parent_path()))
                        : library_ ? QString::fromStdString(toUtf8(library_->folder ? library_->path
                                                                                    : library_->path.parent_path()))
                                   : QString();
    return folder.isEmpty() ? QString() : QUrl::fromLocalFile(folder).toString();
}

QString Studio::suggestedName(const QString& extension) const {
    if (currentName_.isEmpty()) return {};
    const auto folder = QUrl(suggestedFolder());
    auto stem = currentName_;
    for (auto& ch : stem) {
        if (ch.unicode() < 32 || QStringLiteral("/\\:*?\"<>|").contains(ch)) ch = '_';
    }
    const auto name = stem + "." + extension;
    return folder.isLocalFile() ? QUrl::fromLocalFile(QDir(folder.toLocalFile()).filePath(name)).toString() : name;
}

void Studio::runExport(const QString& label, const QUrl& target, std::function<ExportResult()> job) {
    if (!current_) return;
    const auto path = target.isLocalFile() ? target.toLocalFile() : target.toString();
    if (path.isEmpty()) return;
    exportFolder_ = QFileInfo(path).absolutePath();
    setBusy(+1, tr("%1…").arg(label));
    auto* watcher = new QFutureWatcher<ExportOutcome>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, label, path] {
        const auto outcome = watcher->result();
        watcher->deleteLater();
        setBusy(-1);
        if (!outcome.error.isEmpty()) {
            report(tr("%1 failed: %2").arg(label, outcome.error), true);
            return;
        }
        QSaveFile file(path);
        const auto& bytes = outcome.result.bytes;
        if (!file.open(QIODevice::WriteOnly) ||
            file.write(reinterpret_cast<const char*>(bytes.data()), qint64(bytes.size())) != qint64(bytes.size()) ||
            !file.commit()) {
            report(tr("Could not write %1: %2").arg(QFileInfo(path).fileName(), file.errorString()), true);
            return;
        }
        for (const auto& note : outcome.result.notes) notices_.push_back(QString::fromStdString(note));
        emit noticesChanged();
        report(tr("Wrote %1 — %2").arg(QFileInfo(path).fileName(), QString::fromStdString(outcome.result.summary)));
    });
    watcher->setFuture(QtConcurrent::run([job = std::move(job)]() -> ExportOutcome {
        try {
            return {job(), {}};
        } catch (const std::exception& error) {
            return {{}, describe(error)};
        }
    }));
}

void Studio::renderWav(const QUrl& target) {
    if (!current_) return;
    const auto sound = current_;
    if (usingSpatial() && !spatialSources_.empty()) {
        const auto sources = spatialSources_;
        const auto settings = spatialSettings();
        runExport(tr("Rendering spatial WAV"), target,
                  [sound, sources, settings] { return exportSpatialWav(*sound, sources, settings); });
        return;
    }
    runExport(tr("Rendering WAV"), target, [sound] { return exportWav(*sound); });
}

bool Studio::canExportVideo() const {
    if (!current_ || current_->pcm.empty()) return false;
    return current_->kind == MediaKind::Midi || usingMidi() ? plan() != nullptr
                                                             : spectrogram_ && !analysing_ && !retracking_;
}

bool Studio::exportingVideo() const { return video_ && video_->running(); }

bool Studio::hasVideoEncoder() const { return !VideoExporter::findFfmpeg().isEmpty(); }

bool Studio::hasHardwareVideoEncoder() const {
    const auto ffmpeg = VideoExporter::findFfmpeg();
    return !ffmpeg.isEmpty() && VideoExporter::hasHardwareEncoder(ffmpeg, VideoCodec::H264);
}

bool Studio::isVideoCodecSupported(const QString& videoCodec, const QString& container) const {
    VideoCodec v{};
    VideoContainer c{};
    return VideoExporter::parseVideoCodec(videoCodec, v) && VideoExporter::parseContainer(container, c) &&
           VideoExporter::isVideoCodecSupportedInContainer(v, c);
}

bool Studio::isAudioCodecSupported(const QString& audioCodec, const QString& container) const {
    AudioCodec a{};
    VideoContainer c{};
    return VideoExporter::parseAudioCodec(audioCodec, a) && VideoExporter::parseContainer(container, c) &&
           VideoExporter::isAudioCodecSupportedInContainer(a, c);
}

void Studio::exportVideo(const QUrl& target, int width, int height, int fps, const QString& container,
                         const QString& videoCodec, const QString& audioCodec, const QString& hardwareAccel) {
    const auto path = target.isLocalFile() ? target.toLocalFile() : target.toString();
    if (path.isEmpty() || exportingVideo()) return;
    if (!canExportVideo()) {
        report(tr("Video export needs a MIDI file or an audio file whose analysis has finished"), true);
        return;
    }
    auto* engine = qmlEngine(this);
    if (!engine) {
        report(tr("Video export failed: the window is not ready"), true);
        return;
    }
    VideoSettings settings;
    settings.size = QSize(width, height);
    settings.fps = std::max(1, fps);
    if (!VideoExporter::parseContainer(container, settings.container) ||
        !VideoExporter::parseVideoCodec(videoCodec, settings.videoCodec) ||
        !VideoExporter::parseAudioCodec(audioCodec, settings.audioCodec) ||
        !VideoExporter::parseHardwareAccel(hardwareAccel, settings.hardwareAccel)) {
        report(tr("Video export failed: invalid export codec or container selection"), true);
        return;
    }

    if (!video_) {
        video_ = new VideoExporter(*engine, this);
        connect(video_, &VideoExporter::progressed, this, [this](double fraction) {
            const auto percent = int(fraction * 100);
            const auto text = tr("Rendering video… %1%").arg(percent);
            if (text != busyText_) setBusy(0, text);
        });
        connect(video_, &VideoExporter::finished, this, [this](bool ok, const QString& message) {
            setBusy(-1);
            videoWritten_ = ok;
            emit videoChanged();
            const auto name = QFileInfo(video_->path()).fileName();
            if (ok) report(tr("Wrote %1 — %2").arg(name, message));
            else if (message.isEmpty()) report(tr("Video export cancelled"));
            else report(tr("Video export failed: %1").arg(message), true);
        });
    }
    pause();
    exportFolder_ = QFileInfo(path).absolutePath();
    videoWritten_ = false;
    QString error;
    if (!video_->start(*this, path, settings, error)) {
        report(tr("Video export failed: %1").arg(error), true);
        return;
    }
    setBusy(+1, tr("Rendering video…"));
    emit videoChanged();
}

void Studio::cancelVideo() {
    if (exportingVideo()) video_->cancel();
}

}
