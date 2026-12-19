#include "spectrumroll.hpp"

#include <QElapsedTimer>
#include <QImage>
#include <QMatrix4x4>
#include <QQuickWindow>
#include <QSGGeometryNode>
#include <QSGOpacityNode>
#include <QSGTextureMaterial>
#include <QSGTransformNode>
#include <QSGVertexColorMaterial>

#include <array>
#include <cmath>
#include <map>
#include <vector>

namespace audioroll::gui {

namespace {

// Rows per tile. A tile holds one more row than it spans, so the picture is smooth across the seam to the next.
constexpr int tileRows = 1024;
// How long the roll takes to dissolve from one analysis of the same sound to another (standard to vocal and back).
constexpr double crossfadeSeconds = 0.22;
struct Rgb {
    float r, g, b;
};

Rgb mix(Rgb a, Rgb b, float t) { return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t}; }

// Each note name has a colour of its own, so a C looks like a C in every octave.
Rgb pitchColor(int key) {
    const auto color = QColor::fromHslF(float((330 + key % 12 * 30) % 360) / 360, 0.85f, 0.62f);
    return {color.redF(), color.greenF(), color.blueF()};
}

// Left is cool and right is warm, with the middle of the stereo field a pale violet.
Rgb stereoColor(std::uint8_t balance) {
    constexpr Rgb left{0.31f, 0.89f, 1.0f}, centre{0.82f, 0.72f, 1.0f}, right{1.0f, 0.31f, 0.64f};
    const auto at = balance / 255.0f;
    return at < 0.5f ? mix(left, centre, at * 2) : mix(centre, right, (at - 0.5f) * 2);
}

Rgb colorOf(int mode, int key, std::uint8_t balance) {
    return mode == SpectrumRoll::ByStereo ? stereoColor(balance) : pitchColor(key);
}

// A cell's colour over transparent, premultiplied. Below the floor is nothing at all, not a faint haze; above it a cell
// is solid, brightening with loudness and glowing toward white at the top, so what sounds reads as clean bars.
QRgb shade(Rgb base, std::uint8_t level) {
    const auto v = level / 255.0f;
    const auto edge = std::clamp((v - (shownFloor - shownEdge)) / (2 * shownEdge), 0.0f, 1.0f);
    if (edge <= 0) return 0;
    const auto alpha = edge * edge * (3 - 2 * edge);
    const auto loud = std::clamp((v - shownFloor) / (1 - shownFloor), 0.0f, 1.0f);
    const auto t = std::clamp((loud - 0.7f) / 0.3f, 0.0f, 1.0f);
    const auto glow = t * t * (3 - 2 * t) * 0.45f;
    const auto channel = [&](float value) {
        return int(std::lround(std::min(1.0f, value * (0.55f + 0.45f * loud) + (1 - value) * glow) * alpha * 255));
    };
    return qRgba(channel(base.r), channel(base.g), channel(base.b), int(std::lround(alpha * 255)));
}


QRgb percussionShade(Rgb base, std::uint8_t level) {
    const auto alpha = std::clamp((level / 255.0f - 0.12f) / 0.75f, 0.0f, 1.0f);
    const auto glow = alpha * 0.25f;
    const auto channel = [&](float value) { return int((value + (1 - value) * glow) * alpha * 255); };
    return qRgba(channel(base.r), channel(base.g), channel(base.b), int(alpha * 255));
}

// Whether the roll draws a drum hit at all: anywhere on the keyboard when it is strong (strong hits are what widen it,
// see gridChanged), otherwise only inside the octaves that hold the music. A drum's key lights by the same rule, so no
// key lights for a hit that has no bar.
bool drumDrawn(const Spectrogram& grid, std::size_t row, int band) {
    const auto key = grid.percussionKeyAt(row, band);
    if (key < spectrumFirstKey || key > spectrumLastKey) return false;
    return grid.percussionAt(row, band) >= percussionRangeLevel || (key >= grid.firstKey && key <= grid.lastKey);
}

// After the repeat point the loop is drawn again, one pass after another, for as far as the roll looks ahead. Extremely
// short repeats are grouped, each drawn `scale` times longer, to bound the geometry to well under 65536 vertices per
// tile. The tiles and the guides behind them lay the passes out alike.
constexpr int maxPreviewPasses = 128;

double previewScale(double ahead, double period) {
    return std::max(1.0, std::ceil(ahead / (period * maxPreviewPasses)));
}

// Lighten the existing note instead of overwriting it when a drum slot and a real bass note coincide.
QRgb mergeLight(QRgb note, QRgb drum) {
    return qRgba(std::max(qRed(note), qRed(drum)), std::max(qGreen(note), qGreen(drum)),
                 std::max(qBlue(note), qBlue(drum)), std::max(qAlpha(note), qAlpha(drum)));
}

}

struct SpectrumRoll::TileNode : QSGGeometryNode {
    struct Slice {
        double first, last, offset, scale;
        bool operator==(const Slice& other) const {
            return first == other.first && last == other.last && offset == other.offset && scale == other.scale;
        }
    };
    int index = 0;
    std::vector<Slice> slices;
    std::unique_ptr<QSGTexture> texture;
    QSGTextureMaterial material;
    TileNode() {
        setFlag(QSGNode::OwnsGeometry);
        setMaterial(&material);
        material.setFiltering(QSGTexture::Linear);
    }
};

struct SpectrumRoll::Scene : QSGNode {
    QSGGeometryNode* lanes = batchNode();
    QSGTransformNode* gridMove = new QSGTransformNode;
    QSGGeometryNode* grid = batchNode();
    QSGTransformNode* tileMove = new QSGTransformNode;
    // The tiles the roll shows sit under `current`; while it dissolves into another analysis, the tiles of the one it
    // is leaving sit under `outgoing`, beneath them.
    QSGOpacityNode* outgoing = new QSGOpacityNode;
    QSGOpacityNode* current = new QSGOpacityNode;
    QSGGeometryNode* contourNode = new QSGGeometryNode;
    QSGGeometryNode* fade = batchNode();
    QSGGeometryNode* keys = batchNode();
    std::map<int, TileNode*> tiles, leaving;
    QElapsedTimer fadeClock;
    bool fading = false;
    bool repeated = false; // Whether the guides were laid out with the loop's next passes after its end.
    Scene() {
        contourNode->setFlag(QSGNode::OwnsGeometry);
        contourNode->setFlag(QSGNode::OwnsMaterial);
        auto* mat = new QSGVertexColorMaterial;
        mat->setFlag(QSGMaterial::Blending);
        contourNode->setMaterial(mat);
        contourNode->setGeometry(new QSGGeometry(QSGGeometry::defaultAttributes_ColoredPoint2D(), 0, 0,
                                                 QSGGeometry::UnsignedIntType));

        appendChildNode(lanes);
        appendChildNode(gridMove);
        gridMove->appendChildNode(grid);
        appendChildNode(tileMove);
        tileMove->appendChildNode(outgoing);
        tileMove->appendChildNode(current);
        current->appendChildNode(contourNode);
        appendChildNode(fade);
        appendChildNode(keys);
    }
};

SpectrumRoll::SpectrumRoll(QQuickItem* parent) : FallingView(parent) {}

void SpectrumRoll::setColorMode(int mode) {
    if (mode == mode_ || (mode != ByPitch && mode != ByStereo)) return;
    mode_ = mode;
    dirtyTiles_ = dirtyContours_ = true;
    update();
    emit colorModeChanged();
}

void SpectrumRoll::setShowPercussion(bool show) {
    if (show == showPercussion_) return;
    showPercussion_ = show;
    gridChanged();
    emit showPercussionChanged();
}

void SpectrumRoll::setShowContours(bool show) {
    if (show == showContours_) return;
    showContours_ = show;
    dirtyTiles_ = dirtyContours_ = true;
    update();
    emit showContoursChanged();
}

void SpectrumRoll::studioSet() {
    if (!studio_) return;
    connect(studio_, &Studio::spectrogramChanged, this, [this] { gridChanged(); });
    connect(studio_, &Studio::repeatChanged, this, [this] { update(); });
}

double SpectrumRoll::repeatEnd() const {
    if (!studio_ || fixedTime_ >= 0 || !studio_->repeat()) return 0;
    return studio_->hasLoop() ? studio_->loopEnd() : studio_->duration();
}

double SpectrumRoll::pacePlayback(double target, double paced, double blend) const {
    const auto end = repeatEnd();
    const auto start = studio_->loopStart();
    if (end <= start) return FallingView::pacePlayback(target, paced, blend);

    // The general playback clock can smooth over a short wrap. Follow the audible position's loop phase.
    target = studio_->audiblePosition();
    if (target < start || target >= end)
        return FallingView::pacePlayback(target, paced, blend);
    if (view_ < start || view_ >= end)
        return paced >= end ? target : FallingView::pacePlayback(target, paced, blend);
    const auto period = end - start;
    const auto error = std::remainder(target - paced, period);
    if (std::abs(error) > 0.1) return target;
    const auto offset = std::fmod(paced + error * blend - start, period);
    return start + (offset < 0 ? offset + period : offset);
}

// The analysis arriving (or going) leaves the roll's motion alone: a scrub in progress carries on.
void SpectrumRoll::gridChanged() {
    const auto previous = grid_;
    // A video export draws the grid it started with: choosing another voice or trim meanwhile leaves it alone.
    if (!(fixedTime_ >= 0 && grid_)) grid_ = studio_ ? studio_->spectrogram() : nullptr;
    // The standard and vocal grids of one listening trade places without moving the keys; those dissolve into each other.
    crossfade_ = previous && grid_ && !previous->empty() && !grid_->empty() &&
                 previous->sameListening(*grid_);
    const auto sound = studio_ && studio_->currentId() >= 0
        ? QStringLiteral("%1/%2/%3").arg(studio_->currentScene()).arg(studio_->currentId()).arg(studio_->currentName())
        : QString();
    // The same sound being listened to again (another channel pair, or the other analysis mode) keeps the keyboard
    // its last analysis chose, rather than shrinking to three octaves and growing back when the new one is done.
    if (!grid_ && !sound.isEmpty() && sound == rangeSound_) {
        dirtyStatic_ = dirtyMoving_ = dirtyTiles_ = dirtyContours_ = true;
        update();
        return;
    }
    // Without an analysis (yet) there is a plain three-octave keyboard to look at.
    int first = grid_ ? grid_->firstKey : 36, last = grid_ ? grid_->lastKey : 71;
    rangeSound_ = grid_ ? sound : QString();
    if (showPercussion_ && grid_ && !grid_->empty()) {
        for (int band = 0; band < percussionBands; ++band) {
            for (std::size_t row = 0; row < grid_->rows; ++row) {
                if (grid_->percussionAt(row, band) < percussionRangeLevel) continue;
                const auto key = grid_->percussionKeyAt(row, band);
                first = std::min(first, key / 12 * 12);
                last = std::max(last, key / 12 * 12 + 11);
            }
        }
    }
    setKeyRange(first, last);
    dirtyStatic_ = dirtyMoving_ = dirtyTiles_ = dirtyContours_ = true;
    update();
    emit layoutChanged();
}

void SpectrumRoll::soundChanged() {
    gridChanged();
    view_ = nowSeconds();
    fling_ = 0;
}

void SpectrumRoll::buildStatic(Scene& scene) const {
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

    // The future comes out of the dark at the top instead of being cut off.
    Batch fade;
    fade.rect(QRectF(0, 0, width(), std::min(56.0, floor / 4)), background, withAlpha(background, 0));
    fade.fill(scene.fade);
}

void SpectrumRoll::buildMoving(Scene& scene) const {
    Batch batch;
    const auto pps = pixelsPerSecond();
    const auto length = studio_ ? studio_->duration() : 0.0;
    const bool looped = studio_ && studio_->hasLoop() && studio_->loopEnd() > studio_->loopStart();
    const auto loopStart = studio_ ? studio_->loopStart() : 0.0, loopEnd = looped ? studio_->loopEnd() : 0.0;
    // A line a second (every fifth stronger) gives the eye something to follow, since the sound has no beat of its own.
    const bool dense = pps < 14;
    // The stream's seconds `first` to `last`, drawn where `at` puts them; a later pass of the loop has no start marker.
    const auto append = [&](double first, double last, const auto& at, bool continuation) {
        for (int second = int(std::ceil(first)); second <= last; ++second) {
            const bool strong = second % 5 == 0;
            if (!strong && dense) continue;
            batch.rect(QRectF(0, -at(second) * pps - 0.5, width(), 1), strong ? barLine : beatLine);
        }
        if (looped) {
            batch.rect(QRectF(0, -at(loopEnd) * pps, width(), (at(loopEnd) - at(loopStart)) * pps), withAlpha(gold, 0.035));
            if (!continuation)
                batch.rect(QRectF(0, -at(loopStart) * pps - 1, width(), 2), withAlpha(gold, 0.85), Look{0, 6, 0, 0.35});
            batch.rect(QRectF(0, -at(loopEnd) * pps - 1, width(), 2), withAlpha(gold, 0.85), Look{0, 6, 0, 0.35});
        }
    };
    const auto end = repeatEnd();
    // With repeat on, past the repeat point comes the loop again, as syncTiles draws it, and its guides with it.
    append(0, scene.repeated ? end : length + 1, [](double seconds) { return seconds; }, false);
    if (scene.repeated) {
        const auto period = end - loopStart;
        const auto ahead = fall_ * 1.05 + 0.3;
        const auto scale = previewScale(ahead, period);
        for (int pass = 0; pass < maxPreviewPasses; ++pass) {
            const auto start = end + pass * period * scale;
            if (start >= end + ahead) break;
            append(loopStart, end, [&](double seconds) { return start + (seconds - loopStart) * scale; }, true);
        }
    }
    batch.fill(scene.grid);
}

// Loudness under the playhead, between the two rows it falls between.
void SpectrumRoll::buildKeys(Scene& scene) const {
    QHash<int, KeyLight> lit;
    if (grid_ && !grid_->empty()) {
        const auto at = std::clamp(view_ / grid_->hop, 0.0, double(grid_->rows - 1));
        const auto row = std::size_t(at), next = std::min(row + 1, grid_->rows - 1);
        const auto blend = at - double(row);
        for (int key = firstKey_; key <= lastKey_; ++key) {
            const auto levelOf = [&](int at) {
                if (at < spectrumFirstKey || at > spectrumLastKey) return 0.0;
                return (grid_->levelAt(row, at) * (1 - blend) + grid_->levelAt(next, at) * blend) / 255.0;
            };
            // Every bar that is drawn lights its key, so nothing lands on the rail without answering. Keys standing
            // out from their neighbours light fully; the ones beside a louder (or equal) neighbour only dimly, so the
            // blooms do not run together into a smear along the rail.
            // Drawn means what the tiles paint at the rail: the painted level (onset highlight included) of the two
            // rows either side, whose opacities the texture blends between. Any opacity at all lights the key, and the
            // key takes the bar's colour as strongly as the bar shows (see keyTint).
            if (key < spectrumFirstKey || key > spectrumLastKey) continue;
            const auto cell = key - spectrumFirstKey;
            const auto drawn = qAlpha(shade({}, shownLevel(*grid_, row, cell))) * (1 - blend) +
                               qAlpha(shade({}, shownLevel(*grid_, next, cell))) * blend;
            if (drawn <= 0) continue;
            const auto level = levelOf(key);
            const auto peak = level > levelOf(key - 1) && level >= levelOf(key + 1);
            const auto strength = std::clamp(0.35 + (level - shownFloor) / (1 - shownFloor), 0.0, 1.0) * (peak ? 1.0 : 0.45);
            const auto base = colorOf(mode_, key, grid_->balanceAt(blend < 0.5 ? row : next, key));
            lit.insert(key, {QColor::fromRgbF(base.r, base.g, base.b), strength, drawn / 255.0});
        }
        if (showPercussion_) {
            // As for pitched keys, a drum's key lights whenever its bar has any opacity at the rail.
            const auto lightDrum = [&](int key, double level, double drawn) {
                if (key < firstKey_ || key > lastKey_ || drawn <= 0) return;
                const auto strength = std::clamp((level / 255.0 - 0.12) / 0.88, 0.0, 1.0);
                const auto opacity = std::min(1.0, drawn / 255.0);
                // A key both a note and a drum press takes the stronger one's colour, as visible as the more visible.
                const auto current = lit.find(key);
                if (current != lit.end() && current->strength >= strength) {
                    current->opacity = std::max(current->opacity, opacity);
                    return;
                }
                const auto base = colorOf(mode_, key, 128);
                const auto shown = current != lit.end() ? std::max(current->opacity, opacity) : opacity;
                lit.insert(key, {QColor::fromRgbF(base.r, base.g, base.b), strength, shown});
            };
            for (int band = 0; band < percussionBands; ++band) {
                const auto key = grid_->percussionKeyAt(row, band), nextKey = grid_->percussionKeyAt(next, band);
                const auto level = drumDrawn(*grid_, row, band) ? grid_->percussionAt(row, band) : std::uint8_t(0);
                const auto nextLevel = drumDrawn(*grid_, next, band) ? grid_->percussionAt(next, band) : std::uint8_t(0);
                const auto drawn = qAlpha(percussionShade({}, level)) * (1 - blend);
                const auto nextDrawn = qAlpha(percussionShade({}, nextLevel)) * blend;
                if (key == nextKey)
                    lightDrum(key, level * (1 - blend) + nextLevel * blend, drawn + nextDrawn);
                else {
                    lightDrum(key, level * (1 - blend), drawn);
                    lightDrum(nextKey, nextLevel * blend, nextDrawn);
                }
            }
        }
    }
    Batch keys;
    drawKeyboard(keys, layout(), hitY(), keyboardHeight(), lit);
    keys.fill(scene.keys);
}

QImage SpectrumRoll::paintTile(int index) const {
    QImage image(spectrumKeys, tileRows + 1, QImage::Format_ARGB32_Premultiplied);
    // Past the end of the stream there is nothing, not the last row repeated.
    image.fill(Qt::transparent);
    std::array<Rgb, spectrumKeys> pitch;
    for (int key = 0; key < spectrumKeys; ++key) pitch[std::size_t(key)] = pitchColor(spectrumFirstKey + key);
    const bool softenForContours = showContours_ && !grid_->contours.empty();
    for (int y = 0; y <= tileRows; ++y) {
        const auto row = std::size_t(index) * tileRows + std::size_t(y);
        if (row >= grid_->rows) break;
        const auto* balance = &grid_->balance[row * spectrumKeys];
        auto* out = reinterpret_cast<QRgb*>(image.scanLine(y));
        for (int key = 0; key < spectrumKeys; ++key) {
            auto pixel = shade(mode_ == ByStereo ? stereoColor(balance[key]) : pitch[std::size_t(key)],
                               shownLevel(*grid_, row, key));
            if (softenForContours && pixel != 0) {
                pixel = qRgba(int(std::lround(qRed(pixel) * 0.62f)),
                              int(std::lround(qGreen(pixel) * 0.62f)),
                              int(std::lround(qBlue(pixel) * 0.62f)),
                              int(std::lround(qAlpha(pixel) * 0.62f)));
            }
            out[key] = pixel;
        }
        if (showPercussion_) {
            for (int band = 0; band < percussionBands; ++band) {
                if (!drumDrawn(*grid_, row, band)) continue;
                const auto key = grid_->percussionKeyAt(row, band);
                const auto level = grid_->percussionAt(row, band);
                const auto cell = key - spectrumFirstKey;
                const auto drum = percussionShade(colorOf(mode_, key, 128), level);
                out[cell] = mergeLight(out[cell], drum);
            }
        }
    }
    return image;
}

// One quad per key, in time space (y is minus seconds), its texture coordinates pinned to the middle of the key's
// column of texels so a key is one flat colour across and smooth down. Black keys sit over the white ones, so the
// white quads give up the part under them.
void SpectrumRoll::fillTile(TileNode& tile) const {
    const auto keys = lastKey_ - firstKey_ + 1;
    const auto quads = keys * int(tile.slices.size());
    auto* geometry = new QSGGeometry(QSGGeometry::defaultAttributes_TexturedPoint2D(), quads * 4, quads * 6);
    geometry->setDrawingMode(QSGGeometry::DrawTriangles);
    auto* vertex = geometry->vertexDataAsTexturedPoint2D();
    auto* index = geometry->indexDataAsUShort();
    const auto tileStart = double(tile.index) * tileRows * grid_->hop;
    const auto texel = [&](double seconds) { return float(((seconds - tileStart) / grid_->hop + 0.5) / (tileRows + 1)); };
    const auto trim = whiteWidth() * blackKeyShare / 2;
    int quad = 0;
    for (const auto& slice : tile.slices) {
        const auto top = float(-(slice.offset + slice.last * slice.scale));
        const auto bottom = float(-(slice.offset + slice.first * slice.scale));
        const auto v0 = texel(slice.first), v1 = texel(slice.last);
        for (int key = firstKey_; key <= lastKey_; ++key, ++quad) {
            auto rect = keyRect(key, 0, 1);
            if (!blackKey(key)) {
                if (key > firstKey_ && blackKey(key - 1)) rect.setLeft(rect.left() + trim);
                if (key < lastKey_ && blackKey(key + 1)) rect.setRight(rect.right() - trim);
            }
            // A hairline of lane between neighbours, so two keys sounding together stay two bars.
            rect.adjust(0.75, 0, -0.75, 0);
            const auto u = (key - spectrumFirstKey + 0.5f) / spectrumKeys;
            vertex[quad * 4 + 0].set(float(rect.left()), top, u, v1);
            vertex[quad * 4 + 1].set(float(rect.right()), top, u, v1);
            vertex[quad * 4 + 2].set(float(rect.left()), bottom, u, v0);
            vertex[quad * 4 + 3].set(float(rect.right()), bottom, u, v0);
            for (const auto i : {0, 1, 2, 1, 3, 2}) *index++ = quint16(quad * 4 + i);
        }
    }
    tile.setGeometry(geometry);
    tile.markDirty(QSGNode::DirtyGeometry);
}

void SpectrumRoll::syncTiles(Scene& scene) {
    const auto drop = [&](std::map<int, TileNode*>::iterator it) {
        scene.current->removeChildNode(it->second);
        delete it->second;
        return scene.tiles.erase(it);
    };
    const auto dropLeaving = [&] {
        for (auto& [index, tile] : scene.leaving) {
            scene.outgoing->removeChildNode(tile);
            delete tile;
        }
        scene.leaving.clear();
    };
    if (dirtyTiles_) {
        dropLeaving();
        if (crossfade_ && !scene.tiles.empty()) {
            // The picture on screen stays up, fading out under the new analysis fading in.
            for (auto& [index, tile] : scene.tiles) {
                scene.current->removeChildNode(tile);
                scene.outgoing->appendChildNode(tile);
            }
            scene.leaving = std::move(scene.tiles);
            scene.tiles.clear();
            scene.fading = true;
            scene.fadeClock.start();
        } else {
            while (!scene.tiles.empty()) drop(scene.tiles.begin());
            scene.fading = false;
            scene.current->setOpacity(1);
        }
        crossfade_ = false;
        dirtyTiles_ = false;
    }
    if (scene.fading) {
        const auto t = std::clamp(double(scene.fadeClock.nsecsElapsed()) * 1e-9 / crossfadeSeconds, 0.0, 1.0);
        const auto eased = t * t * (3 - 2 * t);
        scene.current->setOpacity(eased);
        scene.outgoing->setOpacity(1 - eased);
        if (t >= 1) {
            dropLeaving();
            scene.fading = false;
            scene.current->setOpacity(1);
        } else {
            update();
        }
    }
    if (!grid_ || grid_->empty()) {
        syncContours(scene, false, 0, 0, 0, 0); // an empty grid takes its ribbons away too
        return;
    }
    const auto span = tileRows * grid_->hop;
    const auto count = int((grid_->rows + tileRows - 1) / tileRows);
    const auto lastRow = double(grid_->rows - 1) * grid_->hop;
    const auto from = std::max(0.0, view_ - 0.3);
    const auto to = view_ + fall_ * 1.05 + 0.3;
    std::map<int, std::vector<TileNode::Slice>> visible;
    const auto add = [&](double first, double last, double offset, double scale) {
        const auto begin = std::max(first, (from - offset) / scale);
        const auto end = std::min({last, (to - offset) / scale, lastRow});
        if (begin >= end) return;
        const auto tileAt = [&](double seconds) { return std::clamp(int(seconds / span), 0, count - 1); };
        for (int index = tileAt(begin); index <= tileAt(end); ++index) {
            const auto sliceFirst = std::max(first, index * span);
            const auto sliceLast = std::min({last, (index + 1) * span, lastRow});
            if (sliceFirst < sliceLast) visible[index].push_back({sliceFirst, sliceLast, offset, scale});
        }
    };

    const auto loopStart = studio_ ? studio_->loopStart() : 0.0;
    const auto loopEnd = repeatEnd();
    const auto period = loopEnd - loopStart;
    const bool wraps = period > 0 && view_ <= loopEnd && to > loopEnd;
    add(0, wraps ? loopEnd : lastRow, 0, 1);
    if (wraps) {
        const auto scale = previewScale(fall_ * 1.05 + 0.3, period);
        for (int pass = 0; pass < maxPreviewPasses; ++pass) {
            const auto start = loopEnd + pass * period * scale;
            if (start >= to) break;
            add(loopStart, loopEnd, start - loopStart * scale, scale);
        }
    }

    for (auto it = scene.tiles.begin(); it != scene.tiles.end();) {
        if (!visible.count(it->first)) it = drop(it);
        else ++it;
    }
    for (auto& [index, slices] : visible) {
        auto*& tile = scene.tiles[index];
        if (!tile) {
            tile = new TileNode;
            tile->index = index;
            tile->texture.reset(window()->createTextureFromImage(paintTile(index)));
            tile->texture->setFiltering(QSGTexture::Linear);
            tile->material.setTexture(tile->texture.get());
            scene.current->appendChildNode(tile);
        }
        if (tile->slices != slices) {
            tile->slices = std::move(slices);
            fillTile(*tile);
        }
    }
    syncContours(scene, wraps, loopStart, loopEnd, lastRow, to);
}

void SpectrumRoll::syncContours(Scene& scene, bool wraps, double loopStart, double loopEnd, double lastRow, double to) {
    // Keep contourNode drawn after every tile inside scene.current.
    if (scene.current->lastChild() != scene.contourNode) {
        scene.current->removeChildNode(scene.contourNode);
        scene.current->appendChildNode(scene.contourNode);
    }

    auto clear = [&] {
        scene.contourNode->setGeometry(new QSGGeometry(QSGGeometry::defaultAttributes_ColoredPoint2D(), 0, 0,
                                                       QSGGeometry::UnsignedIntType));
        scene.contourNode->markDirty(QSGNode::DirtyGeometry);
        contourFrom_ = 0;
        contourTo_ = -1;
    };

    if (!showContours_ || !grid_ || grid_->empty() || grid_->contours.empty()) {
        if (dirtyContours_ || contourTo_ >= contourFrom_) clear();
        dirtyContours_ = false;
        return;
    }

    const double needFrom = std::max(0.0, view_ - 0.3);
    const double needTo = to;
    const bool outOfCache = needFrom < contourFrom_ || needTo > contourTo_ || wraps != contourWraps_;
    if (!dirtyContours_ && !outOfCache) return;

    dirtyContours_ = false;
    contourWraps_ = wraps;
    const double cacheFrom = std::max(0.0, view_ - 1.5);
    const double cacheTo = view_ + fall_ * 1.05 + 1.8;
    contourFrom_ = wraps ? needFrom : cacheFrom;
    contourTo_ = wraps ? needTo : cacheTo;

    struct Slice {
        double first, last, offset, scale;
    };
    std::vector<Slice> slices;
    const auto addSlice = [&](double first, double last, double offset, double scale) {
        const double begin = std::max(first, (contourFrom_ - offset) / scale);
        const double end = std::min({last, (contourTo_ - offset) / scale, lastRow});
        if (begin < end) slices.push_back({begin, end, offset, scale});
    };
    const double period = loopEnd - loopStart;
    addSlice(0, wraps ? loopEnd : lastRow, 0, 1);
    if (wraps && period > 0) {
        const double scale = previewScale(fall_ * 1.05 + 0.3, period);
        for (int pass = 0; pass < maxPreviewPasses; ++pass) {
            const double start = loopEnd + pass * period * scale;
            if (start >= contourTo_) break;
            addSlice(loopStart, loopEnd, start - loopStart * scale, scale);
        }
    }

    const auto keyCenterX = [&](float fractionalMidi) {
        const int lo = int(std::floor(fractionalMidi));
        const int hi = lo + 1;
        const double t = double(fractionalMidi - float(lo));
        const double cLo = keyRect(lo, 0, 1).center().x();
        const double cHi = keyRect(hi, 0, 1).center().x();
        return float(cLo * (1.0 - t) + cHi * t);
    };

    const float haloHalfW = float(std::clamp(whiteWidth() * 0.44, 4.5, 11.5));
    const float coreHalfW = float(std::clamp(whiteWidth() * 0.14, 1.8, 3.8));
    const float hop = float(grid_->hop);

    std::vector<QSGGeometry::ColoredPoint2D> verts;
    std::vector<quint32> indices;

    auto emitRibbon = [&](const PitchContour& c, std::size_t i0, std::size_t i1,
                          const Slice& slice, bool halo) {
        const std::size_t count = i1 - i0;
        if (count < 2) return;
        const float halfW = halo ? haloHalfW : coreHalfW;
        const auto baseVert = quint32(verts.size());
        const auto total = c.pitch.size();
        for (std::size_t i = i0; i < i1; ++i) {
            const std::size_t row = std::size_t(c.startRow) + i;
            const double sec = double(row) * hop;
            const float y = float(-(slice.offset + sec * slice.scale));
            const float p = c.pitch[i];
            const float x = keyCenterX(p);
            const int roundedKey = std::clamp(int(std::lround(p)), spectrumFirstKey, spectrumLastKey);
            const float dev = std::min(1.0f, std::abs(p - std::round(p)) * 2.5f);
            const float prevP = i > 0 ? c.pitch[i - 1] : p;
            const float nextP = i + 1 < total ? c.pitch[i + 1] : p;
            const float slope = std::min(1.0f, std::abs(nextP - prevP) * 6.0f);
            const float expr = std::max(dev, slope);

            const float taperIn = std::min(1.0f, float(i + 1) / 3.0f);
            const float taperOut = std::min(1.0f, float(total - i) / 3.0f);
            const float taper = std::min(taperIn, taperOut);
            const float strength = std::clamp(c.strength[i], 0.0f, 1.0f);

            const Rgb base = colorOf(mode_, roundedKey, grid_->balanceAt(std::min(row, grid_->rows - 1), roundedKey));
            const float alpha = std::clamp((halo ? (0.20f + 0.24f * expr) : (0.58f + 0.36f * expr)) *
                                           (0.45f + 0.55f * strength) * taper,
                                           0.0f, 1.0f);
            const float glowMix = halo ? 0.15f : (0.48f + 0.30f * expr);
            const float rr = (base.r + (1.0f - base.r) * glowMix) * alpha;
            const float gg = (base.g + (1.0f - base.g) * glowMix) * alpha;
            const float bb = (base.b + (1.0f - base.b) * glowMix) * alpha;

            const auto toByte = [](float v) { return static_cast<unsigned char>(std::clamp(std::lround(v * 255.0f), 0L, 255L)); };
            QSGGeometry::ColoredPoint2D left, mid, right;
            left.set(x - halfW, y, 0, 0, 0, 0);
            mid.set(x, y, toByte(rr), toByte(gg), toByte(bb), toByte(alpha));
            right.set(x + halfW, y, 0, 0, 0, 0);
            verts.push_back(left);
            verts.push_back(mid);
            verts.push_back(right);
        }
        for (std::size_t s = 0; s + 1 < count; ++s) {
            const quint32 a = baseVert + quint32(s * 3);
            const quint32 b = baseVert + quint32((s + 1) * 3);
            indices.push_back(a + 0); indices.push_back(a + 1); indices.push_back(b + 0);
            indices.push_back(a + 1); indices.push_back(b + 1); indices.push_back(b + 0);
            indices.push_back(a + 1); indices.push_back(a + 2); indices.push_back(b + 1);
            indices.push_back(a + 2); indices.push_back(b + 2); indices.push_back(b + 1);
        }
    };

    for (const auto& slice : slices) {
        const std::size_t sliceFirstRow = std::size_t(std::max(0.0, std::floor(slice.first / hop)));
        const std::size_t sliceLastRow = std::min(grid_->rows, std::size_t(std::ceil(slice.last / hop)) + 1);
        for (const bool halo : {true, false}) {
            for (const auto& c : grid_->contours) {
                const std::size_t cStart = c.startRow;
                const std::size_t cEnd = cStart + c.pitch.size();
                if (cEnd <= sliceFirstRow || cStart >= sliceLastRow) continue;
                const float midPitch = c.pitch[c.pitch.size() / 2];
                if (midPitch < float(firstKey_ - 2) || midPitch > float(lastKey_ + 2)) continue;
                const std::size_t i0 = cStart < sliceFirstRow ? sliceFirstRow - cStart : 0;
                const std::size_t i1 = std::min(c.pitch.size(), sliceLastRow - cStart);
                emitRibbon(c, i0, i1, slice, halo);
            }
        }
    }

    auto* geometry = new QSGGeometry(QSGGeometry::defaultAttributes_ColoredPoint2D(),
                                     int(verts.size()), int(indices.size()), QSGGeometry::UnsignedIntType);
    geometry->setDrawingMode(QSGGeometry::DrawTriangles);
    if (!verts.empty()) {
        std::memcpy(geometry->vertexData(), verts.data(), verts.size() * sizeof(QSGGeometry::ColoredPoint2D));
        std::memcpy(geometry->indexData(), indices.data(), indices.size() * sizeof(quint32));
    }
    scene.contourNode->setGeometry(geometry);
    scene.contourNode->markDirty(QSGNode::DirtyGeometry);
}

QSGNode* SpectrumRoll::updatePaintNode(QSGNode* old, UpdatePaintNodeData*) {
    auto* scene = static_cast<Scene*>(old);
    if (!scene) {
        scene = new Scene;
        dirtyStatic_ = dirtyMoving_ = dirtyTiles_ = true;
    }
    if (width() <= 0 || height() <= 0) return scene;
    if (dirtyStatic_) {
        buildStatic(*scene);
        if (grid_) {
            for (auto& [index, tile] : scene->tiles) fillTile(*tile);
            for (auto& [index, tile] : scene->leaving) fillTile(*tile);
        }
        dirtyStatic_ = false;
        dirtyContours_ = true;
    }
    // The loop's next passes are laid out after its end while the roll is before it with repeat on.
    const auto end = repeatEnd();
    const bool repeated = end > (studio_ ? studio_->loopStart() : 0.0) && view_ <= end;
    if (dirtyMoving_ || repeated != scene->repeated) {
        scene->repeated = repeated;
        buildMoving(*scene);
        dirtyMoving_ = false;
    }
    syncTiles(*scene);
    const auto pps = pixelsPerSecond();
    const auto y = float(hitY() + view_ * pps);
    QMatrix4x4 slide;
    slide.translate(0, y);
    scene->gridMove->setMatrix(slide);
    // The tiles are laid out in seconds; scaling stretches them to the zoom without rebuilding anything.
    slide.scale(1, float(pps));
    scene->tileMove->setMatrix(slide);
    buildKeys(*scene);
    drawnView_ = view_;
    return scene;
}

}
