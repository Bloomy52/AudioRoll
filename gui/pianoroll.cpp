#include "pianoroll.hpp"

#include "palette.hpp"
#include "shapes.hpp"

#include <QMatrix4x4>
#include <QQuickWindow>
#include <QSGGeometryNode>
#include <QSGTransformNode>

#include <cmath>
#include <limits>

namespace audioroll::gui {

namespace {

// A note is brightest the moment it lands and settles over a fifth of a second.
double attack(double sinceStart) { return std::exp(-std::max(0.0, sinceStart) / 0.18); }

}

struct PianoRoll::Scene : QSGNode {
    QSGGeometryNode* lanes = batchNode();
    QSGTransformNode* moving = new QSGTransformNode;
    QSGGeometryNode* content = batchNode();
    QSGGeometryNode* sounding = batchNode();
    QSGGeometryNode* fade = batchNode();
    QSGGeometryNode* keys = batchNode();
    bool repeated = false;
    Scene() {
        appendChildNode(lanes);
        appendChildNode(moving);
        moving->appendChildNode(content);
        moving->appendChildNode(sounding);
        appendChildNode(fade);
        appendChildNode(keys);
    }
};

PianoRoll::PianoRoll(QQuickItem* parent) : FallingView(parent) { setAcceptHoverEvents(true); }

void PianoRoll::studioSet() {
    if (studio_) connect(studio_, &Studio::repeatChanged, this, [this] { update(); });
}

bool PianoRoll::repeatPreview() const {
    return fixedTime_ < 0 && studio_ && studio_->repeat() && loopEnd_ > loopStart_ && view_ < loopEnd_;
}

double PianoRoll::loopTime(double seconds) const {
    const auto length = loopEnd_ - loopStart_;
    const auto offset = std::fmod(seconds - loopStart_, length);
    return loopStart_ + (offset < 0 ? offset + length : offset);
}

int PianoRoll::previewPasses() const {
    const auto length = loopEnd_ - loopStart_;
    const auto previewEnd = loopStart_ + std::min(length, fall_);
    const auto count = [&](const auto& items, auto startsBefore) {
        const auto first = std::lower_bound(items.begin(), items.end(), loopStart_, startsBefore);
        return std::lower_bound(first, items.end(), previewEnd, startsBefore) - first;
    };
    // Bound extra geometry even if the sequence repeats several times in a display frame.
    constexpr int shapeBudget = 32768;
    const auto cost = 2 + loopTails_.size() + count(beats_, [](const auto& beat, double time) { return beat.first < time; })
                        + count(notes_, [](const auto& note, double time) { return note.start < time; });
    return int(std::min(std::ceil(fall_ / length), double(shapeBudget / cost)));
}

double PianoRoll::pacePlayback(double target, double paced, double blend) const {
    if (!studio_->repeat() || loopEnd_ <= loopStart_)
        return FallingView::pacePlayback(target, paced, blend);

    // The sink's song position jumps at the seam. Compare phases so the camera keeps its forward step.
    target = studio_->audiblePosition();
    if (view_ < loopStart_ || view_ >= loopEnd_ || target < loopStart_ || target >= loopEnd_)
        return FallingView::pacePlayback(target, paced, blend);

    const auto error = std::remainder(target - paced, loopEnd_ - loopStart_);
    return std::abs(error) > 0.1 ? target : loopTime(paced + error * blend);
}

void PianoRoll::setHiddenTracks(quint32 mask) {
    if (mask == hidden_) return;
    hidden_ = mask;
    dirtyMoving_ = true;
    update();
    emit hiddenTracksChanged();
}

void PianoRoll::rebuild() {
    const auto* plan = studio_ ? studio_->plan() : nullptr;
    tempo_.reset();
    notes_.clear();
    loopTails_.clear();
    beats_.clear();
    longest_ = 0;
    loopStart_ = loopEnd_ = 0;
    looped_ = false;
    if (plan) {
        tempo_.emplace(*plan);
        int low = 127, high = 0;
        const auto rate = studio_->rate();
        // MIDI files (both standalone and sidecars) place notes in exact samples/seconds, preserving fractional BPM
        // and SMPTE timing that whole-BPM tempo maps cannot represent.
        const bool sampleTiming = rate > 0 && ((plan->loop && studio_->hasLoop()) || studio_->usingMidi() ||
                                               studio_->currentKind() == QLatin1String("midi"));
        notes_.reserve(plan->notes.size());
        for (const auto& note : plan->notes) {
            low = std::min<int>(low, note.settings.key);
            high = std::max<int>(high, note.settings.key);
            const auto start = sampleTiming ? double(note.start) / rate : tempo_->seconds(note.startTick);
            const auto end = sampleTiming ? double(note.end) / rate : tempo_->seconds(note.endTick);
            notes_.push_back({start, std::max(start, end), int(note.settings.key), note.track, int(std::min(note.settings.velocity, 127u))});
            longest_ = std::max(longest_, end - start);
        }
        std::stable_sort(notes_.begin(), notes_.end(), [](const auto& a, const auto& b) { return a.start < b.start; });
        if (low > high) low = high = 60;
        // Pad to whole octaves (C to B) and show at least three of them.
        firstKey_ = low / 12 * 12;
        lastKey_ = std::min(127, high / 12 * 12 + 11);
        while (lastKey_ - firstKey_ + 1 < 36 && !(firstKey_ == 0 && lastKey_ >= 35)) {
            if (firstKey_ >= 12) firstKey_ -= 12;
            else lastKey_ = std::min(127, lastKey_ + 12);
        }
        if (sampleTiming && !plan->beatFrames.empty()) {
            for (std::size_t i = 0; i < plan->beatFrames.size(); ++i)
                beats_.push_back({double(plan->beatFrames[i]) / rate, i % 4 == 0});
        } else if (!sampleTiming) {
            const auto beat = std::max(1u, plan->timebase);
            for (std::uint64_t i = 0; i * beat <= plan->ticks + beat; ++i)
                beats_.push_back({tempo_->seconds(i * beat), i % 4 == 0});
        }
        looped_ = plan->loop && studio_->hasLoop();
        loopEnd_ = looped_ ? studio_->loopEnd() : studio_->duration();
        if (looped_) {
            loopStart_ = studio_->loopStart();
            for (std::size_t i = 0; i < notes_.size() && notes_[i].start < loopStart_; ++i) {
                if (notes_[i].end > loopStart_) loopTails_.push_back(i);
            }
        }
    }
    // A new sound starts where the studio is, without gliding there.
    view_ = nowSeconds();
    fling_ = 0;
    dirtyStatic_ = dirtyMoving_ = true;
    update();
    emit layoutChanged();
}

void PianoRoll::hoverMoveEvent(QHoverEvent* event) { notesAt(event->position()); }

void PianoRoll::hoverLeaveEvent(QHoverEvent*) {
    if (!hover_.isEmpty()) {
        hover_.clear();
        emit hoverChanged();
    }
}

void PianoRoll::notesAt(const QPointF& point) {
    QString next;
    if (point.y() < hitY()) {
        const auto key = keyAt(point.x(), 0);
        auto when = view_ + (hitY() - point.y()) / pixelsPerSecond();
        const bool repeated = repeatPreview() && when >= loopEnd_;
        if (repeated) {
            const auto previewEnd = loopEnd_ + previewPasses() * (loopEnd_ - loopStart_);
            when = when < previewEnd ? loopTime(when) : -1;
        }
        for (const auto& note : notes_) {
            if (note.start > when) break;
            if (repeated && note.start < loopStart_ && note.end <= loopStart_) continue;
            if (note.key != key || !shown(note)) continue;
            const auto start = repeated ? std::max(note.start, loopStart_) : note.start;
            if (when <= std::max(note.end, start + 6 / pixelsPerSecond())) {
                next = tr("%1%2 · velocity %3 · track %4")
                           .arg(noteName(key)).arg(key / 12 - 1).arg(note.velocity).arg(note.track + 1);
                break;
            }
        }
    }
    if (next != hover_) {
        hover_ = next;
        emit hoverChanged();
    }
}

std::vector<std::size_t> PianoRoll::soundingNotes(double now) const {
    std::vector<std::size_t> sounding;
    auto it = std::lower_bound(notes_.begin(), notes_.end(), now - longest_ - 0.06,
                               [](const NoteView& note, double time) { return note.start < time; });
    for (; it != notes_.end() && it->start <= now; ++it) {
        if (shown(*it) && it->key >= firstKey_ && it->key <= lastKey_ && now < std::max(it->end, it->start + 0.06))
            sounding.push_back(std::size_t(it - notes_.begin()));
    }
    return sounding;
}

void PianoRoll::buildStatic(Scene& scene) const {
    Batch lanes;
    const auto floor = hitY();
    lanes.rect(QRectF(0, 0, width(), floor), background, backgroundLow);
    for (int key = firstKey_; key <= lastKey_; ++key) {
        if (blackKey(key)) {
            lanes.rect(keyRect(key, 0, floor), blackLane);
        } else if (key != firstKey_ && (key % 12 == 0 || key % 12 == 5)) {
            lanes.rect(QRectF(keyRect(key, 0, floor).left() - 0.5, 0, 1, floor), key % 12 ? fifthLine : octaveLine);
        }
    }
    lanes.fill(scene.lanes);

    // Notes come out of the dark at the top instead of being cut off.
    Batch fade;
    fade.rect(QRectF(0, 0, width(), std::min(56.0, floor / 4)), background, withAlpha(background, 0));
    fade.fill(scene.fade);
}

void PianoRoll::buildMoving(Scene& scene) const {
    Batch batch;
    const auto pps = pixelsPerSecond();
    const auto repeated = scene.repeated;
    const auto end = repeated ? loopEnd_ : std::numeric_limits<double>::infinity();
    // Build the original pass and the part of its continuation that can enter the view.
    const auto append = [&](double first, double last, double offset, bool continuation) {
        const bool dense = pps * 0.4 < 24;
        auto beat = std::lower_bound(beats_.begin(), beats_.end(), first,
                                     [](const auto& entry, double time) { return entry.first < time; });
        for (; beat != beats_.end() && beat->first < last; ++beat) {
            const auto [seconds, bar] = *beat;
            if (!bar && dense) continue;
            batch.rect(QRectF(0, -(seconds + offset) * pps - 0.5, width(), 1), bar ? barLine : beatLine);
        }
        if (looped_) {
            batch.rect(QRectF(0, -(loopEnd_ + offset) * pps, width(), (loopEnd_ - loopStart_) * pps),
                       withAlpha(gold, 0.035));
            const auto marker = [&](double seconds) {
                batch.rect(QRectF(0, -(seconds + offset) * pps - 1, width(), 2), withAlpha(gold, 0.85),
                           Look{0, 6, 0, 0.35});
            };
            if (!continuation) marker(loopStart_);
            marker(loopEnd_);
        }
        const auto drawNote = [&](const NoteView& note, double start) {
            if (!shown(note) || note.key < firstKey_ || note.key > lastKey_) return;
            const auto bottom = -(start + offset) * pps;
            // A sliver of space separates repeated notes, including at the loop boundary.
            const auto top = std::max(-(end + offset) * pps, std::min(-(note.end + offset) * pps + 1.5, bottom - 5));
            const auto inset = blackKey(note.key) ? 1.0 : 1.5;
            const auto lane = keyRect(note.key, top, bottom).adjusted(inset, 0, -inset, 0);
            const auto color = withAlpha(trackColor(note.track), 0.72 + 0.28 * note.velocity / 127.0);
            batch.rect(lane, color.darker(135), color, Look{std::min(5.0, lane.width() * 0.35), 0, 0.28, 0});
        };
        if (continuation) {
            for (const auto index : loopTails_) drawNote(notes_[index], loopStart_);
        }
        auto note = std::lower_bound(notes_.begin(), notes_.end(), first,
                                     [](const NoteView& entry, double time) { return entry.start < time; });
        for (; note != notes_.end() && note->start < last; ++note) drawNote(*note, note->start);
    };
    append(0, end, 0, false);
    if (repeated) {
        const auto length = loopEnd_ - loopStart_;
        const auto copies = previewPasses();
        for (int pass = 1; pass <= copies; ++pass) {
            const auto offset = pass * length;
            const auto last = loopStart_ + std::min(length, fall_ - (pass - 1) * length);
            append(loopStart_, last, offset, true);
        }
    }
    batch.fill(scene.content);
}

void PianoRoll::buildLive(Scene& scene) const {
    const auto now = view_;
    const auto sounding = soundingNotes(now);
    QHash<int, std::pair<unsigned, double>> lit; // Key to track and how freshly it was struck.

    // Sounding notes, drawn over their resting copies in time space: lit up and glowing.
    Batch notes;
    const auto pps = pixelsPerSecond();
    for (const auto index : sounding) {
        const auto& note = notes_[index];
        const auto bottom = -note.start * pps;
        auto top = std::min(-note.end * pps + 1.5, bottom - 5);
        if (scene.repeated) top = std::max(-loopEnd_ * pps, top);
        const auto lane = keyRect(note.key, top, bottom).adjusted(blackKey(note.key) ? 1 : 1.5, 0, blackKey(note.key) ? -1 : -1.5, 0);
        const auto fresh = attack(now - note.start);
        const auto color = trackColor(note.track);
        notes.rect(lane, color.lighter(int(118 + 30 * fresh)), color.lighter(int(150 + 40 * fresh)),
                   Look{std::min(5.0, lane.width() * 0.35), 14, 0.55, 0.22 + 0.45 * fresh});
        lit.insert(note.key, {note.track, fresh});
    }
    notes.fill(scene.sounding);

    Batch keys;
    QHash<int, KeyLight> pressed;
    for (auto it = lit.cbegin(); it != lit.cend(); ++it) pressed.insert(it.key(), {trackColor(it->first), it->second});
    drawKeyboard(keys, {firstKey_, lastKey_, width()}, hitY(), keyboardHeight(), pressed);
    keys.fill(scene.keys);
}

QSGNode* PianoRoll::updatePaintNode(QSGNode* old, UpdatePaintNodeData*) {
    auto* scene = static_cast<Scene*>(old);
    if (!scene) {
        scene = new Scene;
        dirtyStatic_ = dirtyMoving_ = true;
    }
    if (width() <= 0 || height() <= 0) return scene;
    if (dirtyStatic_) {
        buildStatic(*scene);
        dirtyStatic_ = false;
    }
    const auto repeated = repeatPreview();
    if (dirtyMoving_ || repeated != scene->repeated) {
        scene->repeated = repeated;
        buildMoving(*scene);
        dirtyMoving_ = false;
    }
    QMatrix4x4 matrix;
    matrix.translate(0, float(hitY() + view_ * pixelsPerSecond()));
    scene->moving->setMatrix(matrix);
    // The sounding notes and the keyboard are a few dozen shapes, cheap enough to redo every frame.
    buildLive(*scene);
    drawnView_ = view_;
    return scene;
}

}
