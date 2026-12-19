#pragma once

#include "fallingview.hpp"

#include <memory>

class QSGTransformNode;

namespace audioroll::gui {

// The roll for streams, which have no notes: what the audio sounds like at each pitch (see spectrogram.hpp), falling
// toward a keyboard the way notes do. The whole stream is analysed up front, so what is coming is on screen before it
// lands. Each key lights as loudness reaches it.
//
// The spectrogram is cut into tiles of rows, drawn as textures one pixel wide per key and stretched across each key's
// lane; only the tiles near the playhead exist at a time, and a frame moves one transform.
class SpectrumRoll : public FallingView {
    Q_OBJECT
    QML_ELEMENT

    Q_PROPERTY(int colorMode READ colorMode WRITE setColorMode NOTIFY colorModeChanged)
    Q_PROPERTY(bool showPercussion READ showPercussion WRITE setShowPercussion NOTIFY showPercussionChanged)
    Q_PROPERTY(bool showContours READ showContours WRITE setShowContours NOTIFY showContoursChanged)

public:
    // What the colour says: which note it is, or where in the stereo field it sits.
    enum ColorMode { ByPitch, ByStereo };
    Q_ENUM(ColorMode)

    explicit SpectrumRoll(QQuickItem* parent = nullptr);

    int colorMode() const { return mode_; }
    void setColorMode(int mode);
    bool showPercussion() const { return showPercussion_; }
    void setShowPercussion(bool show);
    bool showContours() const { return showContours_; }
    void setShowContours(bool show);

signals:
    void colorModeChanged();
    void showPercussionChanged();
    void showContoursChanged();

protected:
    QSGNode* updatePaintNode(QSGNode* old, UpdatePaintNodeData*) override;
    void soundChanged() override;
    void gridChanged();
    bool scrubbable() const override { return studio_ && studio_->ready(); }
    void studioSet() override;
    double pacePlayback(double target, double paced, double blend) const override;

private:
    struct Scene;
    struct TileNode;

    double repeatEnd() const;
    void buildStatic(Scene& scene) const;
    void buildMoving(Scene& scene) const;
    void buildKeys(Scene& scene) const;
    void syncTiles(Scene& scene);
    void syncContours(Scene& scene, bool wraps, double loopStart, double loopEnd, double lastRow, double to);
    void fillTile(TileNode& tile) const;
    QImage paintTile(int index) const;

    std::shared_ptr<const Spectrogram> grid_;
    QString rangeSound_; // Scene, ID and name of the sound whose analysis chose the key range; empty for none.
    int mode_ = ByPitch;
    bool dirtyTiles_ = true;
    bool crossfade_ = false; // The tiles about to be rebuilt dissolve from the ones on screen.
    bool dirtyContours_ = true;
    bool showPercussion_ = true;
    bool showContours_ = true;
    double contourFrom_ = 0;
    double contourTo_ = -1;
    bool contourWraps_ = false;
};

}
