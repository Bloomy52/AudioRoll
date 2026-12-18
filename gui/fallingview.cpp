#include "fallingview.hpp"

#include <QCursor>
#include <QQuickWindow>
#include <QScopedValueRollback>
#include <QScreen>

#include <cmath>

namespace audioroll::gui {

FallingView::FallingView(QQuickItem* parent) : QQuickItem(parent) {
    setFlag(ItemHasContents);
    setClip(true);
    setAcceptedMouseButtons(Qt::LeftButton);
    frameClock_.start();
}

void FallingView::setStudio(Studio* studio) {
    if (studio == studio_) return;
    if (studio_) studio_->disconnect(this);
    studio_ = studio;
    if (studio_) {
        connect(studio_, &Studio::currentChanged, this, [this] {
            // A drag only resumes the sound it paused.
            resumeAfterDrag_ = false;
            soundChanged();
        });
        connect(studio_, &Studio::positionChanged, this, [this] { advance(); });
        connect(studio_, &Studio::playingChanged, this, [this] { advance(); });
    }
    studioSet();
    soundChanged();
    emit studioChanged();
}

void FallingView::setFallSeconds(double seconds) {
    const auto next = std::clamp(seconds, 0.25, 4.0);
    if (next == targetFall_) return;
    targetFall_ = next;
    // Nobody is watching a clocked view glide to its new zoom.
    if (fixedTime_ >= 0) {
        fall_ = next;
        dirtyMoving_ = true;
    }
    emit fallChanged();
    advance();
}

void FallingView::setFixedTime(double seconds) {
    const auto next = seconds < 0 ? -1.0 : seconds;
    if (next == fixedTime_) return;
    fixedTime_ = next;
    if (fixedTime_ >= 0) {
        fling_ = 0;
        // What falls is laid out in time and moved by one transform, so a new time rebuilds nothing; only
        // snapping to a zoom that was still gliding does.
        if (fall_ != targetFall_) {
            fall_ = targetFall_;
            dirtyMoving_ = true;
        }
    }
    polish();
    update();
    emit fixedTimeChanged();
}

void FallingView::setKeyRange(int first, int last) {
    firstKey_ = first;
    lastKey_ = last;
}

void FallingView::geometryChange(const QRectF& next, const QRectF& previous) {
    QQuickItem::geometryChange(next, previous);
    dirtyStatic_ = dirtyMoving_ = true;
    update();
    emit layoutChanged();
}

void FallingView::itemChange(ItemChange change, const ItemChangeData& data) {
    QQuickItem::itemChange(change, data);
    if (change != ItemSceneChange) return;
    disconnect(frameConnection_);
    // Each presented frame asks for the next one while anything moves, so motion is paced by vsync.
    if (data.window) {
        frameConnection_ = connect(data.window, &QQuickWindow::frameSwapped, this, [this] { advance(); },
                                   Qt::QueuedConnection);
    }
}

void FallingView::advance() {
    const bool following = dragging_ || fling_ != 0 || (studio_ && studio_->playing());
    if (following || fall_ != targetFall_ || view_ != nowSeconds() || view_ != drawnView_) {
        // A fling seeks from inside updatePolish; asking for another polish there would loop within the frame.
        if (!polishing_) polish();
        update();
    }
}

void FallingView::updatePolish() {
    // Sampled here, once per frame just before it is synchronised, so each frame moves by exactly its own time.
    const QScopedValueRollback guard(polishing_, true);
    const auto clock = double(frameClock_.nsecsElapsed()) * 1e-9;
    const auto step = std::clamp(clock - lastFrame_, 0.0, 0.05);
    lastFrame_ = clock;

    if (fixedTime_ >= 0) {
        view_ = fixedTime_;
        return;
    }
    if (fall_ != targetFall_) {
        fall_ += (targetFall_ - fall_) * (1 - std::exp(-step * 16));
        if (std::abs(targetFall_ - fall_) < 1e-4) fall_ = targetFall_;
        dirtyMoving_ = true;
    }
    if (fling_ != 0 && !dragging_) {
        seekSeconds(view_ + fling_ * step);
        fling_ *= std::exp(-step * 4.5);
        if (std::abs(fling_) < 0.05 || nowSeconds() <= 0) fling_ = 0;
    }

    const auto target = nowSeconds();
    if (studio_ && studio_->playing() && !dragging_ && fling_ == 0 && !studio_->audioAdvancing()) {
        // Play was pressed (or the output stalled) but no sound is coming out yet: hold the picture on what is
        // heard, so it neither runs ahead of the audio nor gets pulled back when the audio finally starts.
        view_ = target;
    } else if (studio_ && studio_->playing() && !dragging_ && fling_ == 0) {
        // Frames reach the screen on a fixed beat, but this runs a little early or late each time. Moving by
        // whole refreshes and leaning on the studio's clock keeps every frame's step the same.
        const auto refresh = window() && window()->screen() ? 1 / std::max(30.0, window()->screen()->refreshRate()) : 1 / 60.0;
        const auto frames = std::max(1.0, std::round(step / refresh));
        const auto paced = view_ + frames * refresh;
        view_ = pacePlayback(target, paced, 1 - std::exp(-step / 0.3));
    } else if (dragging_ || fling_ != 0 || std::abs(target - view_) < 1e-4) {
        view_ = target;
    } else {
        // Jumps from the transport glide while paused.
        view_ += (target - view_) * (1 - std::exp(-step * 18));
    }
}

double FallingView::pacePlayback(double target, double paced, double blend) const {
    return std::abs(target - paced) > 0.1 ? target : paced + (target - paced) * blend;
}

int FallingView::keyAt(double x, double y) const {
    // Black keys sit over the white ones, so test them first.
    const auto blackBottom = hitY() + keyboardHeight() * blackKeyShare;
    for (int pass = 0; pass < 2; ++pass) {
        for (int key = firstKey_; key <= lastKey_; ++key) {
            if (blackKey(key) != (pass == 0) || (pass == 0 && y > blackBottom)) continue;
            const auto rect = keyRect(key, 0, height());
            if (rect.left() <= x && x < rect.right()) return key;
        }
    }
    return -1;
}

void FallingView::seekSeconds(double seconds) {
    if (studio_ && scrubbable()) studio_->seek(std::max(0.0, seconds));
}

void FallingView::wheelEvent(QWheelEvent* event) {
    // Scrolling up zooms in (less time on screen), the way DS Studio does it. Trackpads scroll in pixels.
    const auto notches = event->pixelDelta().isNull() ? event->angleDelta().y() / 120.0 : event->pixelDelta().y() / 40.0;
    setFallSeconds(targetFall_ * std::pow(0.88, notches));
    event->accept();
}

void FallingView::mousePressEvent(QMouseEvent* event) {
    lastPoint_ = event->position();
    lastMoveAt_ = double(frameClock_.nsecsElapsed()) * 1e-9;
    fling_ = 0;
    dragging_ = event->position().y() < hitY() && scrubbable();
    if (dragging_) {
        setCursor(Qt::ClosedHandCursor);
        // Scrub on a paused sink: restarting it for every mouse move stutters both the audio and the picture.
        resumeAfterDrag_ = studio_ && studio_->playing();
        if (resumeAfterDrag_) studio_->pause();
        view_ = nowSeconds();
    }
    event->accept();
}

void FallingView::mouseMoveEvent(QMouseEvent* event) {
    if (dragging_) {
        // Pull the notes down to play forward, like dragging a scroll of paper.
        const auto seconds = (event->position().y() - lastPoint_.y()) / pixelsPerSecond();
        const auto clock = double(frameClock_.nsecsElapsed()) * 1e-9;
        const auto elapsed = std::max(clock - lastMoveAt_, 1e-3);
        fling_ = fling_ * 0.6 + 0.4 * seconds / elapsed;
        lastMoveAt_ = clock;
        seekSeconds(view_ + seconds);
        view_ = nowSeconds();
        lastPoint_ = event->position();
        advance();
    }
    event->accept();
}

void FallingView::mouseReleaseEvent(QMouseEvent* event) {
    if (dragging_) {
        dragging_ = false;
        setCursor(Qt::ArrowCursor);
        const auto idle = double(frameClock_.nsecsElapsed()) * 1e-9 - lastMoveAt_;
        // A flick keeps gliding; holding still before letting go, or resuming playback, does not.
        if (resumeAfterDrag_ || idle > 0.08 || std::abs(fling_) < 0.3) fling_ = 0;
        if (resumeAfterDrag_ && studio_) studio_->play();
        resumeAfterDrag_ = false;
        advance();
    }
    event->accept();
}

// The grab is lost without a release when the window loses focus mid-drag: end the gesture without a fling.
void FallingView::mouseUngrabEvent() {
    if (!dragging_) return;
    dragging_ = false;
    fling_ = 0;
    setCursor(Qt::ArrowCursor);
    if (resumeAfterDrag_ && studio_) studio_->play();
    resumeAfterDrag_ = false;
    advance();
}

}
