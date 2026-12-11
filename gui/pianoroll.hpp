#pragma once

#include "fallingview.hpp"
#include "tempomap.hpp"

#include <optional>

class QSGGeometryNode;
class QSGTransformNode;

namespace audioroll::gui {

// Falling-note view of the current sequence: notes drop toward a keyboard at the bottom, glow while they sound
// and light their key as they land.
//
// Everything is scene-graph geometry drawn by one rounded-shape shader. Notes and grid lines are built once in
// "time space" and a frame only moves one transform; the few sounding notes and the keyboard are rebuilt per
// frame.
class PianoRoll : public FallingView {
    Q_OBJECT
    QML_ELEMENT

    Q_PROPERTY(quint32 hiddenTracks READ hiddenTracks WRITE setHiddenTracks NOTIFY hiddenTracksChanged)
    Q_PROPERTY(QString hoverText READ hoverText NOTIFY hoverChanged)

public:
    explicit PianoRoll(QQuickItem* parent = nullptr);

    quint32 hiddenTracks() const { return hidden_; }
    void setHiddenTracks(quint32 mask);
    QString hoverText() const { return hover_; }

signals:
    void hiddenTracksChanged();
    void hoverChanged();

protected:
    QSGNode* updatePaintNode(QSGNode* old, UpdatePaintNodeData*) override;
    void soundChanged() override { rebuild(); }
    void studioSet() override;
    double pacePlayback(double target, double paced, double blend) const override;
    bool scrubbable() const override { return tempo_.has_value(); }
    void hoverMoveEvent(QHoverEvent* event) override;
    void hoverLeaveEvent(QHoverEvent*) override;

private:
    struct NoteView {
        double start, end; // Seconds.
        int key;
        unsigned track;
        int velocity;
    };
    struct Scene;

    bool shown(const NoteView& note) const { return !((hidden_ >> (note.track & 31)) & 1); }
    bool repeatPreview() const;
    double loopTime(double seconds) const;
    int previewPasses() const;
    void rebuild();
    void notesAt(const QPointF& point);
    std::vector<std::size_t> soundingNotes(double now) const;

    void buildStatic(Scene& scene) const;
    void buildMoving(Scene& scene) const;
    void buildLive(Scene& scene) const;

    std::optional<TempoMap> tempo_;
    std::vector<NoteView> notes_; // By start time.
    std::vector<std::size_t> loopTails_; // Notes already held at the loop start.
    double longest_ = 0;
    // What repeating plays again: the recorded loop, or without one the whole sound.
    double loopStart_ = 0, loopEnd_ = 0;
    bool looped_ = false; // Whether that is a recorded loop, which the roll marks.
    std::vector<std::pair<double, bool>> beats_; // Seconds and whether it is a bar line.
    quint32 hidden_ = 0;
    QString hover_;
};

}
