#pragma once

#include "shapes.hpp"
#include "studio.hpp"

#include <QElapsedTimer>
#include <QQuickItem>

namespace audioroll::gui {

// What the piano roll and the stream roll share: a keyboard at the bottom, a hit line above it and a fall of time
// toward it. This owns the clock (frames are paced by the window, so motion follows the display's refresh instead of
// a timer), the zoom and the scrubbing; the subclasses own what falls. Dragging scrubs through time (with a fling)
// and scrolling zooms the fall. Setting fixedTime takes the clock away from the studio, which is how the video
// exporter steps a roll through a song one frame at a time.
class FallingView : public QQuickItem {
    Q_OBJECT
    QML_ANONYMOUS

    Q_PROPERTY(Studio* studio READ studio WRITE setStudio NOTIFY studioChanged)
    Q_PROPERTY(double fallSeconds READ fallSeconds WRITE setFallSeconds NOTIFY fallChanged)
    Q_PROPERTY(double fixedTime READ fixedTime WRITE setFixedTime NOTIFY fixedTimeChanged)
    Q_PROPERTY(int firstKey READ firstKey NOTIFY layoutChanged)
    Q_PROPERTY(int lastKey READ lastKey NOTIFY layoutChanged)
    Q_PROPERTY(double whiteKeyWidth READ whiteWidth NOTIFY layoutChanged)
    Q_PROPERTY(double keyboardTop READ hitY NOTIFY layoutChanged)

public:
    explicit FallingView(QQuickItem* parent = nullptr);

    Studio* studio() const { return studio_; }
    void setStudio(Studio* studio);
    double fallSeconds() const { return targetFall_; }
    void setFallSeconds(double seconds);
    // Seconds to show instead of the studio's position; negative follows the studio. A fixed time is shown exactly
    // as given, with no easing, so a frame depends on nothing but the time it was asked for.
    double fixedTime() const { return fixedTime_; }
    void setFixedTime(double seconds);
    int firstKey() const { return firstKey_; }
    int lastKey() const { return lastKey_; }
    double whiteWidth() const { return layout().whiteWidth(); }
    double keyboardHeight() const { return std::clamp(height() * 0.16, 64.0, 120.0); }
    double hitY() const { return height() - keyboardHeight(); }
    // Left edge of a key, for labels drawn over the keyboard.
    Q_INVOKABLE double keyX(int key) const { return keyRect(key, 0, 0).left(); }

signals:
    void studioChanged();
    void fallChanged();
    void fixedTimeChanged();
    void layoutChanged();

protected:
    // The sound (or what is known about it) changed: rebuild whatever falls.
    virtual void soundChanged() = 0;
    // Whether there is anything to scrub through.
    virtual bool scrubbable() const = 0;
    // Called once the studio is set, to listen to more of it.
    virtual void studioSet() {}
    virtual double pacePlayback(double target, double paced, double blend) const;

    void geometryChange(const QRectF& next, const QRectF& previous) override;
    void itemChange(ItemChange change, const ItemChangeData& data) override;
    void updatePolish() override;
    void wheelEvent(QWheelEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseUngrabEvent() override;

    KeyLayout layout() const { return {firstKey_, lastKey_, width()}; }
    QRectF keyRect(int key, double top, double bottom) const { return layout().rect(key, top, bottom); }
    int keyAt(double x, double y) const;
    void setKeyRange(int first, int last);
    double pixelsPerSecond() const { return hitY() / fall_; }
    double nowSeconds() const { return fixedTime_ >= 0 ? fixedTime_ : studio_ ? studio_->position() : 0; }
    void seekSeconds(double seconds);
    // Asks for the next frame if anything is still moving.
    void advance();

    Studio* studio_ = nullptr;
    int firstKey_ = 36, lastKey_ = 95;
    bool dirtyStatic_ = true, dirtyMoving_ = true;

    // What the frame shows, eased toward the studio while paused; seconds of fall, eased toward the target.
    double view_ = 0, drawnView_ = -1;
    double fall_ = 1.0, targetFall_ = 1.0;
    bool dragging_ = false;
    double fling_ = 0; // Seconds of song per second.
    double fixedTime_ = -1;

private:
    QElapsedTimer frameClock_;
    double lastFrame_ = 0;
    QMetaObject::Connection frameConnection_;
    bool polishing_ = false;
    bool resumeAfterDrag_ = false;
    QPointF lastPoint_;
    double lastMoveAt_ = 0;
};

}
