#pragma once

#include "jobs.hpp"
#include "pcmdevice.hpp"
#include "soundmodel.hpp"
#include "spatialaudio.hpp"
#include "spectrogram.hpp"

#include <QColor>
#include <QElapsedTimer>
#include <QFileSystemWatcher>
#include <QFutureWatcher>
#include <QTimer>
#include <QUrl>
#include <QtQml/qqmlregistration.h>

#include <array>
#include <atomic>
#include <functional>
#include <memory>

class QAudioSink;

namespace audioroll::gui {

class VideoExporter;

// The application model: owns the open library of audio/MIDI files, the selected item, playback, and export actions.
class Studio : public QObject {
    Q_OBJECT
    QML_ELEMENT

    Q_PROPERTY(bool loaded READ loaded NOTIFY libraryChanged)
    Q_PROPERTY(QString libraryName READ libraryName NOTIFY libraryChanged)
    Q_PROPERTY(int audioCount READ audioCount NOTIFY libraryChanged)
    Q_PROPERTY(int midiCount READ midiCount NOTIFY libraryChanged)
    Q_PROPERTY(SoundFilterModel* sounds READ sounds CONSTANT)
    Q_PROPERTY(QStringList scenes READ scenes NOTIFY libraryChanged)
    Q_PROPERTY(QString libraryInfo READ libraryInfo NOTIFY libraryChanged)
    Q_PROPERTY(QStringList libraryNotes READ libraryNotes NOTIFY libraryChanged)

    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    Q_PROPERTY(QString busyText READ busyText NOTIFY busyChanged)
    Q_PROPERTY(QString status READ status NOTIFY statusChanged)
    Q_PROPERTY(bool statusIsError READ statusIsError NOTIFY statusChanged)
    Q_PROPERTY(QStringList notices READ notices NOTIFY noticesChanged)

    Q_PROPERTY(int currentScene READ currentScene NOTIFY currentChanged)
    Q_PROPERTY(int currentId READ currentId NOTIFY currentChanged)
    Q_PROPERTY(QString currentName READ currentName NOTIFY currentChanged)
    Q_PROPERTY(QString currentKind READ currentKind NOTIFY currentChanged)
    Q_PROPERTY(QString currentSet READ currentSet NOTIFY currentChanged)
    Q_PROPERTY(bool ready READ ready NOTIFY currentChanged)
    Q_PROPERTY(int rate READ rate NOTIFY currentChanged)
    Q_PROPERTY(double duration READ duration NOTIFY currentChanged)
    Q_PROPERTY(bool hasLoop READ hasLoop NOTIFY currentChanged)
    Q_PROPERTY(double loopStart READ loopStart NOTIFY currentChanged)
    Q_PROPERTY(double loopEnd READ loopEnd NOTIFY currentChanged)
    Q_PROPERTY(int sourceChannels READ sourceChannels NOTIFY currentChanged)
    Q_PROPERTY(QStringList channelPairs READ channelPairs NOTIFY currentChanged)
    Q_PROPERTY(int channelPair READ channelPair NOTIFY currentChanged)
    Q_PROPERTY(QStringList audioTracks READ audioTracks NOTIFY currentChanged)
    Q_PROPERTY(int audioTrack READ audioTrack NOTIFY currentChanged)
    Q_PROPERTY(QVariantList peaks READ peaks NOTIFY currentChanged)

    Q_PROPERTY(bool analysing READ analysing NOTIFY spectrogramChanged)
    // Which analysis listens to an audio track: 0 fast, 1 detailed notes, 2 acoustic events. Saved.
    Q_PROPERTY(bool basicPitchAvailable READ basicPitchAvailable CONSTANT)
    Q_PROPERTY(int analysisMode READ analysisMode WRITE setAnalysisMode NOTIFY analysisModeChanged)
    // Prototype: detailed notes tracked by the hidden Markov tracker instead of the rules. Saved; re-tracks in place.
    Q_PROPERTY(bool newTracker READ newTracker WRITE setNewTracker NOTIFY newTrackerChanged)
    // Basic Pitch only, and only in builds made with AUDIOROLL_STEM_SEPARATION: listen to the track's isolated vocal stem
    // instead of the whole mix. Saved. separationProgress is 0..1 while that stem is being made, otherwise -1.
    Q_PROPERTY(bool stemSeparationAvailable READ stemSeparationAvailable CONSTANT)
    Q_PROPERTY(bool separateVocals READ separateVocals WRITE setSeparateVocals NOTIFY separateVocalsChanged)
    Q_PROPERTY(double separationProgress READ separationProgress NOTIFY separationProgressChanged)
    Q_PROPERTY(bool vocalMode READ vocalMode WRITE setVocalMode NOTIFY vocalModeChanged)
    // Vocal mode only. Which singer the melody line is traced for: 0 low, 1 typical, 2 high. Saved for each file.
    Q_PROPERTY(int vocalVoice READ vocalVoice WRITE setVocalVoice NOTIFY vocalModeChanged)
    // Vocal mode only: where the singing is, in seconds (-1 for the start / end of the track). The roll shows no
    // melody line outside it, which silences instrumental intros, solos and outros. Kept per file.
    Q_PROPERTY(double vocalStart READ vocalStart NOTIFY vocalTrimChanged)
    Q_PROPERTY(double vocalEnd READ vocalEnd NOTIFY vocalTrimChanged)
    // Where an audio file's roll comes from: an analysisMode, or 4 for its MIDI sidecar.
    Q_PROPERTY(int rollSource READ rollSource WRITE setRollSource NOTIFY rollSourceChanged)
    Q_PROPERTY(bool hasMidi READ hasMidi NOTIFY rollSourceChanged)
    Q_PROPERTY(bool usingMidi READ usingMidi NOTIFY rollSourceChanged)
    Q_PROPERTY(QString midiName READ midiName NOTIFY rollSourceChanged)

    Q_PROPERTY(int timebase READ timebase NOTIFY currentChanged)
    Q_PROPERTY(int noteCount READ noteCount NOTIFY currentChanged)
    Q_PROPERTY(QVariantList tracks READ tracks NOTIFY currentChanged)
    Q_PROPERTY(QVariantList tempos READ tempos NOTIFY currentChanged)

    Q_PROPERTY(bool playing READ playing NOTIFY playingChanged)
    Q_PROPERTY(bool repeat READ repeat WRITE setRepeat NOTIFY repeatChanged)
    Q_PROPERTY(double volume READ volume WRITE setVolume NOTIFY volumeChanged)
    Q_PROPERTY(bool autoVolume READ autoVolume WRITE setAutoVolume NOTIFY autoVolumeChanged)
    Q_PROPERTY(double autoGainDb READ autoGainDb NOTIFY currentChanged)
    Q_PROPERTY(double position READ position NOTIFY positionChanged)

    Q_PROPERTY(bool canExportVideo READ canExportVideo NOTIFY videoChanged)
    Q_PROPERTY(bool exportingVideo READ exportingVideo NOTIFY videoChanged)
    Q_PROPERTY(bool videoWritten READ videoWritten NOTIFY videoChanged)
    Q_PROPERTY(bool hasVideoEncoder READ hasVideoEncoder NOTIFY videoChanged)
    Q_PROPERTY(bool hasHardwareVideoEncoder READ hasHardwareVideoEncoder NOTIFY videoChanged)
    Q_PROPERTY(bool canPlay READ canPlay NOTIFY currentChanged)
    Q_PROPERTY(bool canRenderWav READ canRenderWav NOTIFY currentChanged)

    Q_PROPERTY(bool spatialSupported READ spatialSupported CONSTANT)
    Q_PROPERTY(bool spatialEnabled READ spatialEnabled WRITE setSpatialEnabled NOTIFY spatialChanged)
    Q_PROPERTY(int spatialPreset READ spatialPreset WRITE setSpatialPreset NOTIFY spatialChanged)
    Q_PROPERTY(int spatialRoom READ spatialRoom WRITE setSpatialRoom NOTIFY spatialChanged)
    Q_PROPERTY(double spatialSpread READ spatialSpread WRITE setSpatialSpread NOTIFY spatialChanged)
    Q_PROPERTY(bool spatialOriginalMix READ spatialOriginalMix WRITE setSpatialOriginalMix NOTIFY spatialChanged)
    Q_PROPERTY(bool spatialOriginalMixAvailable READ spatialOriginalMixAvailable NOTIFY spatialChanged)
    // True while in Original mix but with speakers moved away from the stream layout.
    Q_PROPERTY(bool spatialOriginalMixEdited READ spatialOriginalMixEdited NOTIFY spatialSourcesChanged)
    Q_PROPERTY(bool spatialHeadTracking READ spatialHeadTracking WRITE setSpatialHeadTracking NOTIFY spatialChanged)
    Q_PROPERTY(bool spatialHeadTrackingSupported READ spatialHeadTrackingSupported CONSTANT)
    Q_PROPERTY(QVariantList spatialSources READ spatialSources NOTIFY spatialSourcesChanged)

public:
    explicit Studio(QObject* parent = nullptr);
    ~Studio() override;

    bool loaded() const { return library_ != nullptr; }
    QString libraryName() const;
    int audioCount() const { return sourceModel_.count(QStringLiteral("audio")); }
    int midiCount() const { return sourceModel_.count(QStringLiteral("midi")); }
    SoundFilterModel* sounds() { return &filter_; }
    QStringList scenes() const;
    QString libraryInfo() const;
    QStringList libraryNotes() const { return libraryNotes_; }

    bool busy() const { return busyJobs_ > 0; }
    QString busyText() const { return busyText_; }
    QString status() const { return status_; }
    bool statusIsError() const { return statusIsError_; }
    QStringList notices() const { return notices_; }

    int currentScene() const { return current_ ? scene_ : -1; }
    int currentId() const { return current_ ? current_->id : -1; }
    QString currentName() const { return currentName_; }
    QString currentKind() const;
    QString currentSet() const { return currentSet_; }
    bool ready() const { return current_ != nullptr; }
    int rate() const { return current_ ? int(current_->rate) : 0; }
    double duration() const;
    bool hasLoop() const { return current_ && current_->loop; }
    double loopStart() const;
    double loopEnd() const;
    int sourceChannels() const { return current_ ? int(current_->sourceChannels) : 0; }
    QStringList channelPairs() const;
    int channelPair() const { return current_ ? int(current_->channelPair) : 0; }
    QStringList audioTracks() const;
    int audioTrack() const { return current_ && current_->decoded ? int(current_->decoded->trackIndex) : 0; }
    QVariantList peaks() const;

    bool analysing() const { return analysing_; }
    bool basicPitchAvailable() const;
    int analysisMode() const { return int(analysisMode_); }
    void setAnalysisMode(int mode);
    bool newTracker() const { return newTracker_; }
    bool stemSeparationAvailable() const;
    bool separateVocals() const { return separateVocals_; }
    void setSeparateVocals(bool on);
    double separationProgress() const { return separationProgress_; }
    bool vocalMode() const { return vocalMode_; }
    void setVocalMode(bool on);
    int vocalVoice() const { return vocalVoice_; }
    void setVocalVoice(int voice);
    double vocalStart() const { return vocalStart_; }
    double vocalEnd() const { return vocalEnd_; }
    Q_INVOKABLE void setVocalStart(double seconds); // Negative clears.
    Q_INVOKABLE void setVocalEnd(double seconds);
    Q_INVOKABLE void clearVocalTrim();
    std::shared_ptr<const Spectrogram> displayed(const std::shared_ptr<const Spectrogram>& grid) const;
    void setNewTracker(bool on);
    std::shared_ptr<const Spectrogram> spectrogram() const { return spectrogram_; }

    int timebase() const;
    int noteCount() const;
    QVariantList tracks() const;
    QVariantList tempos() const;

    const SequencePlan* plan() const {
        if (!current_) return nullptr;
        if (current_->plan) return &*current_->plan;
        return usingMidi() ? &*current_->midiPlan : nullptr;
    }
    bool hasMidi() const { return current_ && current_->midiPlan.has_value(); }
    bool usingMidi() const { return hasMidi() && !midiOverridden_; }
    QString midiName() const;
    static constexpr int midiSource = 4;
    int rollSource() const { return usingMidi() ? midiSource : analysisMode(); }
    void setRollSource(int source);

    bool playing() const { return playing_; }
    bool repeat() const { return repeat_; }
    double volume() const { return volume_; }
    void setRepeat(bool repeat);
    void setVolume(double volume);
    bool autoVolume() const { return autoVolume_; }
    void setAutoVolume(bool enabled);
    double autoGainDb() const { return current_ ? current_->autoGainDb : 0.0; }

    double position() const;
    // True once the output is really delivering sound after a play or seek. Until then the picture must wait for it,
    // not run ahead on the wall clock and be pulled back.
    bool audioAdvancing() const;
    double audiblePosition() const;
    bool canPlay() const { return current_ != nullptr && !current_->pcm.empty(); }
    bool canRenderWav() const { return canPlay(); }

    bool canExportVideo() const;
    bool exportingVideo() const;
    bool videoWritten() const { return videoWritten_; }
    bool hasVideoEncoder() const;
    bool hasHardwareVideoEncoder() const;

    std::shared_ptr<const LoadedSound> sound() const { return current_; }

    bool spatialSupported() const { return SpatialAudioEngine::isSupported(); }
    bool spatialEnabled() const { return spatialEnabled_; }
    bool usingSpatial() const { return spatialSupported() && spatialEnabled_; }
    void setSpatialEnabled(bool enabled);
    int spatialPreset() const { return int(spatialSettings_.preset); }
    void setSpatialPreset(int preset);
    int spatialRoom() const { return int(spatialSettings().room); }
    void setSpatialRoom(int room);
    double spatialSpread() const { return spatialSettings().spread; }
    void setSpatialSpread(double spread);
    // Original mix (the default for audio streams): every channel at the speaker its stream's channel layout
    // declares, with no added room or widening. Changing Layout, Room or Spread leaves it.
    bool spatialOriginalMixAvailable() const { return current_ && current_->kind != MediaKind::Midi; }
    bool spatialOriginalMix() const { return spatialOriginalMix_ && spatialOriginalMixAvailable(); }
    void setSpatialOriginalMix(bool enabled);
    bool spatialOriginalMixEdited() const;
    // Enters Original mix and puts every speaker back where the stream declares it.
    Q_INVOKABLE void restoreOriginalMix();
    bool spatialHeadTracking() const { return spatialSettings_.headTracking; }
    void setSpatialHeadTracking(bool enabled);
    bool spatialHeadTrackingSupported() const { return SpatialAudioEngine::isHeadTrackingSupported(); }
    QVariantList spatialSources() const;
    // Settings the engine and exports use (the original mix overrides Room and Spread).
    SpatialSettings spatialSettings() const {
        return spatialOriginalMix() ? originalMixSettings(spatialSettings_) : spatialSettings_;
    }
    const std::vector<SpatialSource>& spatialSourceList() const { return spatialSources_; }

    Q_INVOKABLE void setSpatialSourcePosition(int index, double azimuth, double elevation, double distance);
    Q_INVOKABLE void setSpatialSourceMuted(int index, bool muted);
    Q_INVOKABLE void resetSpatialPositions();

    // Open an audio file, a MIDI file, or a folder of them.
    Q_INVOKABLE void openPath(const QUrl& url);
    // Attach an external MIDI file as a synced roll overlay for the currently loaded audio file.
    Q_INVOKABLE void attachMidi(const QUrl& url);
    Q_INVOKABLE void selectSound(int id);
    Q_INVOKABLE void selectEntry(int scene, int id);
    Q_INVOKABLE void selectChannelPair(int pair);
    Q_INVOKABLE void selectAudioTrack(int track);

    Q_INVOKABLE void togglePlay();
    Q_INVOKABLE void play();
    Q_INVOKABLE void pause();
    Q_INVOKABLE void stop();
    Q_INVOKABLE void seek(double seconds);

    Q_INVOKABLE void renderWav(const QUrl& target);
    Q_INVOKABLE void exportVideo(const QUrl& target, int width, int height, int fps,
                                 const QString& container = QStringLiteral("mp4"),
                                 const QString& videoCodec = QStringLiteral("h264"),
                                 const QString& audioCodec = QStringLiteral("aac"),
                                 const QString& hardwareAccel = QStringLiteral("auto"));
    Q_INVOKABLE void cancelVideo();

    Q_INVOKABLE bool isVideoCodecSupported(const QString& videoCodec, const QString& container) const;
    Q_INVOKABLE bool isAudioCodecSupported(const QString& audioCodec, const QString& container) const;
    Q_INVOKABLE QColor trackColor(int track) const;
    Q_INVOKABLE QString suggestedFolder() const;
    Q_INVOKABLE QString suggestedName(const QString& extension) const;

signals:
    void libraryChanged();
    void busyChanged();
    void statusChanged();
    void noticesChanged();
    void currentChanged();
    void playingChanged();
    void repeatChanged();
    void volumeChanged();
    void autoVolumeChanged();
    void positionChanged();
    void spectrogramChanged();
    void analysisModeChanged();
    void newTrackerChanged();
    void vocalModeChanged();
    void separateVocalsChanged();
    void separationProgressChanged();
    void vocalTrimChanged();
    void rollSourceChanged();
    void videoChanged();
    void spatialChanged();
    void spatialSourcesChanged();

private:
    struct LoadOutcome {
        std::shared_ptr<LoadedSound> sound;
        QString error;
    };
    struct ExportOutcome {
        ExportResult result;
        QString error;
    };

    void install(std::shared_ptr<const MediaLibrary> library);
    void report(const QString& message, bool error = false);
    void setBusy(int delta, const QString& text = {});
    void clearCurrent();
    void loadAsync(const MediaEntry& entry, unsigned pair, bool switchingStream, bool switchingTrack,
                   std::shared_ptr<const DecodedAudio> cachedDecoded = nullptr, unsigned audioTrack = 0);
    void finishLoad(const LoadOutcome& outcome, std::uint64_t token, bool switchingStream, bool switchingTrack);
    void runExport(const QString& label, const QUrl& target, std::function<ExportResult()> job);

    void analyzeAsync();
    void showAnalysis();
    void startAnalysis(StreamAnalysis mode);
    void analysisFinished(StreamAnalysis mode, std::shared_ptr<const Spectrogram> result, std::uint64_t generation,
                          bool newTracker);
    void analyzePartner();
    void cancelRetrack();
    void dropSpectrogram();

    void watchRollHints();
    void reloadRollHints();
    void retrackAsync();

    void startAudio();
    void teardownAudio();
    bool startSink();
    // Starts the output on a paused seek and suspends it at once, so it is filled and play only has to resume.
    void primeSink();
    void playbackFailed();
    void tick();
    double playbackGain() const;
    void resetClock() {
        clockValid_ = false;
        advancing_ = false;
        lastHeard_ = -1;
    }
    // Frames the stereo sink holds that have not been heard yet.
    std::uint64_t sinkBuffered() const;

    std::shared_ptr<const MediaLibrary> library_;
    int scene_ = 0;
    std::uint64_t openToken_ = 0;
    QStringList libraryNotes_;
    SoundModel sourceModel_;
    SoundFilterModel filter_;

    int busyJobs_ = 0;
    QString busyText_, status_;
    bool statusIsError_ = false;
    QStringList notices_;

    std::shared_ptr<LoadedSound> current_;
    std::shared_ptr<const Spectrogram> spectrogram_;
    struct Analysis {
        std::shared_ptr<const Spectrogram> grid;
        std::shared_ptr<std::atomic<bool>> cancel;
        std::uint64_t generation = 0;
        bool newTracker = false;
    };
    std::array<Analysis, 4> analyses_;
    Analysis& analysis(StreamAnalysis mode) { return analyses_[std::size_t(mode)]; }
    std::uint64_t analysisToken_ = 0;
    bool analysing_ = false;
    bool retracking_ = false;
    QFileSystemWatcher rollWatcher_;
    QTimer rollReload_;
    QByteArray rollText_, midiBytes_;
    QStringList rollProblems_;
    bool midiOverridden_ = false;
    std::uint64_t hintsGeneration_ = 0, retrackToken_ = 0;
    std::shared_ptr<std::atomic<bool>> cancelRetrack_;
    StreamAnalysis analysisMode_ = StreamAnalysis::Detailed;
    bool newTracker_ = false;
    bool separateVocals_ = false;
    double separationProgress_ = -1;
    void setSeparationProgress(double progress);
    bool vocalMode_ = false; // Basic Pitch traces one sung melody line.
    int vocalVoice_ = 1;
    double vocalStart_ = -1, vocalEnd_ = -1;
    // The trimmed copy last shown, so toggling or scrubbing does not copy the grid again.
    std::shared_ptr<const Spectrogram> trimSource_, trimmed_;
    double trimmedStart_ = -1, trimmedEnd_ = -1;
    void refreshShown();
    void saveVocalTrim() const;
    void restoreVocalTrim();
    NoteTracker tracker() const { return newTracker_ ? NoteTracker::Hmm : NoteTracker::Rules; }
    QString currentName_, currentSet_, exportFolder_;
    int pending_ = -1;
    std::uint64_t loadToken_ = 0;
    VideoExporter* video_ = nullptr;
    bool videoWritten_ = false;

    bool playing_ = false, repeat_ = false;
    double volume_ = 0.8;
    bool autoVolume_ = true;
    std::unique_ptr<PcmDevice> device_;
    std::unique_ptr<QAudioSink> sink_;
    bool spatialEnabled_ = false;
    SpatialSettings spatialSettings_;
    bool spatialOriginalMix_ = true;
    void pushSpatialPositions();
    void leaveOriginalMix();
    std::vector<SpatialSource> spatialSources_;
    std::unique_ptr<SpatialAudioEngine> spatial_;
    struct AudioTrace;
    std::unique_ptr<AudioTrace> audioTrace_;
    QTimer ticker_;
    // Fires once scrubbing settles, to prime the paused sink without restarting it for every mouse move.
    QTimer primeTimer_;
    QElapsedTimer clock_;
    mutable double clockPosition_ = 0, clockAt_ = 0, clockStart_ = -1;
    mutable bool clockValid_ = false, advancing_ = false;
    mutable double lastHeard_ = -1, lastHeardAt_ = 0;
    // Frames still queued in the sink when it was suspended: Qt reports no free space while suspended.
    std::uint64_t suspendedBuffered_ = 0;
};

}
