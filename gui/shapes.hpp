#pragma once

// The shapes both rolls are drawn from: rounded rectangles with a soft glow, batched into one geometry node and
// drawn by shape.frag, plus the piano keyboard's layout and look.

#include <QColor>
#include <QHash>
#include <QRectF>
#include <QSGGeometry>
#include <QSGGeometryNode>
#include <QSGMaterial>
#include <QSGMaterialShader>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

namespace audioroll::gui {

inline constexpr double blackKeyShare = 0.62;
inline const QColor background("#0b0919"), backgroundLow("#120f2a"), blackLane(0, 0, 0, 60), octaveLine(124, 92, 255, 46),
    fifthLine(124, 92, 255, 16), beatLine(157, 151, 214, 12), barLine(157, 151, 214, 34), gold("#ffd166"),
    accent("#ff4fa3"), whiteTop("#f7f5ff"), whiteBottom("#d3cdef"), blackTop("#2e2956"), blackBottom("#0c0a1a"),
    keyboardBase("#05040f");

inline bool blackKey(int key) {
    switch (key % 12) {
    case 1: case 3: case 6: case 8: case 10: return true;
    default: return false;
    }
}

inline int whiteIndex(int key) {
    static const int below[] = {0, 0, 1, 1, 2, 3, 3, 4, 4, 5, 5, 6};
    return key / 12 * 7 + below[key % 12];
}

inline const char* noteName(int key) {
    static const char* const names[] = {"C", "C♯", "D", "D♯", "E", "F", "F♯", "G", "G♯", "A", "A♯", "B"};
    return names[key % 12];
}

inline QColor withAlpha(QColor color, double alpha) {
    color.setAlphaF(float(std::clamp(alpha, 0.0, 1.0)));
    return color;
}

// `from` moved `t` (0..1) of the way to `to`, alpha included.
inline QColor mixed(const QColor& from, const QColor& to, double t) {
    t = std::clamp(t, 0.0, 1.0);
    const auto lerp = [t](float a, float b) { return a + (b - a) * float(t); };
    return QColor::fromRgbF(lerp(from.redF(), to.redF()), lerp(from.greenF(), to.greenF()),
                            lerp(from.blueF(), to.blueF()), lerp(from.alphaF(), to.alphaF()));
}

// What shape.frag draws: a rounded rectangle with an optional soft glow around it and a light rim inside it.
struct Look {
    double radius = 0, glow = 0, rim = 0, glowStrength = 0;
};

struct ShapeVertex {
    float x, y;
    float localX, localY, halfWidth, halfHeight;
    unsigned char r, g, b, a;
    float radius, glow, rim, glowStrength;
};

inline const QSGGeometry::AttributeSet& shapeAttributes() {
    static const QSGGeometry::Attribute attributes[] = {
        QSGGeometry::Attribute::createWithAttributeType(0, 2, QSGGeometry::FloatType, QSGGeometry::PositionAttribute),
        QSGGeometry::Attribute::createWithAttributeType(1, 4, QSGGeometry::FloatType, QSGGeometry::TexCoordAttribute),
        QSGGeometry::Attribute::createWithAttributeType(2, 4, QSGGeometry::UnsignedByteType,
                                                        QSGGeometry::ColorAttribute),
        QSGGeometry::Attribute::createWithAttributeType(3, 4, QSGGeometry::FloatType, QSGGeometry::UnknownAttribute)};
    static const QSGGeometry::AttributeSet set = {4, sizeof(ShapeVertex), attributes};
    return set;
}

class ShapeShader : public QSGMaterialShader {
public:
    ShapeShader() {
        setShaderFileName(VertexStage, QStringLiteral(":/audioroll/shaders/shape.vert.qsb"));
        setShaderFileName(FragmentStage, QStringLiteral(":/audioroll/shaders/shape.frag.qsb"));
    }

    bool updateUniformData(RenderState& state, QSGMaterial*, QSGMaterial*) override {
        auto* buffer = state.uniformData();
        bool changed = false;
        if (state.isMatrixDirty()) {
            const auto matrix = state.combinedMatrix();
            std::memcpy(buffer->data(), matrix.constData(), 64);
            changed = true;
        }
        if (state.isOpacityDirty()) {
            const auto opacity = state.opacity();
            std::memcpy(buffer->data() + 64, &opacity, 4);
            changed = true;
        }
        return changed;
    }
};

class ShapeMaterial : public QSGMaterial {
public:
    ShapeMaterial() { setFlag(Blending); }
    QSGMaterialType* type() const override {
        static QSGMaterialType kind;
        return &kind;
    }
    QSGMaterialShader* createShader(QSGRendererInterface::RenderMode) const override { return new ShapeShader; }
    int compare(const QSGMaterial*) const override { return 0; }
};

// Shapes with vertex colours, drawn as one indexed triangle list.
class Batch {
public:
    void rect(const QRectF& r, const QColor& c, const Look& look = {}) { rect(r, c, c, look); }
    // The colour runs from `top` to `bottom`; a fade to transparent uses a zero-alpha colour.
    void rect(const QRectF& r, const QColor& top, const QColor& bottom, const Look& look = {}) {
        if (r.width() <= 0 || r.height() <= 0) return;
        // Room for the glow and the antialiased edge.
        const auto margin = look.glow + 1.5;
        const auto outer = r.adjusted(-margin, -margin, margin, margin);
        const auto centre = r.center();
        const auto base = static_cast<std::uint32_t>(vertices_.size());
        for (const auto& [x, y] : {std::pair{outer.left(), outer.top()}, {outer.right(), outer.top()},
                                   {outer.left(), outer.bottom()}, {outer.right(), outer.bottom()}}) {
            const auto c = y < centre.y() ? top : bottom;
            const auto a = c.alphaF();
            vertices_.push_back({float(x), float(y), float(x - centre.x()), float(y - centre.y()),
                                 float(r.width() / 2), float(r.height() / 2), channel(c.redF() * a),
                                 channel(c.greenF() * a), channel(c.blueF() * a), channel(a), float(look.radius),
                                 float(look.glow), float(look.rim), float(look.glowStrength)});
        }
        for (const auto i : {0u, 1u, 2u, 1u, 3u, 2u}) indices_.push_back(base + i);
    }

    void fill(QSGGeometryNode* node) const {
        auto* geometry = new QSGGeometry(shapeAttributes(), int(vertices_.size()), int(indices_.size()),
                                         QSGGeometry::UnsignedIntType);
        geometry->setDrawingMode(QSGGeometry::DrawTriangles);
        // An empty batch has no data() to copy from (a rest has no sounding notes), but its geometry still replaces the last.
        if (!vertices_.empty()) {
            std::memcpy(geometry->vertexData(), vertices_.data(), vertices_.size() * sizeof(ShapeVertex));
            std::copy(indices_.begin(), indices_.end(), geometry->indexDataAsUInt());
        }
        node->setGeometry(geometry);
        node->markDirty(QSGNode::DirtyGeometry);
    }

private:
    static unsigned char channel(double value) { return static_cast<unsigned char>(value * 255 + 0.5); }
    std::vector<ShapeVertex> vertices_;
    std::vector<std::uint32_t> indices_;
};

inline QSGGeometryNode* batchNode() {
    auto* node = new QSGGeometryNode;
    node->setFlag(QSGNode::OwnsGeometry);
    node->setFlag(QSGNode::OwnsMaterial);
    node->setMaterial(new ShapeMaterial);
    node->setGeometry(new QSGGeometry(shapeAttributes(), 0));
    return node;
}


// Where each key sits across `width` pixels: white keys share it equally and black keys straddle their borders.
struct KeyLayout {
    int first = 36, last = 95; // Inclusive; whole octaves.
    double width = 0;

    int whiteKeys() const { return whiteIndex(last) - whiteIndex(first) + 1; }
    double whiteWidth() const { return width / std::max(1, whiteKeys()); }
    QRectF rect(int key, double top, double bottom) const {
        const auto white = whiteWidth();
        if (!blackKey(key)) return QRectF((whiteIndex(key) - whiteIndex(first)) * white, top, white, bottom - top);
        const auto narrow = white * blackKeyShare;
        const auto centre = (whiteIndex(key - 1) - whiteIndex(first) + 1) * white;
        return QRectF(centre - narrow / 2, top, narrow, bottom - top);
    }
};

// A key being pressed: its colour, how hard (0..1; 1 is the instant it lands), and how visible what presses it is
// (0..1; a bar fading out at the rail presses its key in a paler colour, so a faint tail does not read as a solid hit).
struct KeyLight {
    QColor color;
    double strength = 0;
    double opacity = 1;
};

// How much of a light's colour a pressed key takes. Never none: anything pressing a key must visibly light it.
inline double keyTint(const KeyLight& light) { return 0.3 + 0.7 * std::clamp(light.opacity, 0.0, 1.0); }

// The keyboard under the hit line, with the lit keys pressed in their colours and a bloom where each lands.
inline void drawKeyboard(Batch& keys, const KeyLayout& layout, double top, double height, const QHash<int, KeyLight>& lit) {
    const auto bottom = top + height;
    keys.rect(QRectF(0, top, layout.width, height), keyboardBase);
    for (int key = layout.first; key <= layout.last; ++key) {
        if (blackKey(key)) continue;
        const auto rect = layout.rect(key, top - 1.5, bottom - 1.5).adjusted(0.75, 0, -0.75, 0);
        const auto it = lit.constFind(key);
        if (it == lit.cend()) {
            keys.rect(rect, whiteTop, whiteBottom, Look{4, 0, 0.2, 0});
        } else {
            // A pressed key sits a little lower and takes the colour of what is playing it.
            const auto tint = keyTint(*it);
            keys.rect(rect.adjusted(0, 0, 0, -2), mixed(whiteTop, it->color.darker(115), tint),
                      mixed(whiteBottom, it->color.lighter(int(135 + 35 * it->strength)), tint), Look{4, 0, 0.35, 0});
        }
    }
    // The shadow the rail throws onto the keys.
    keys.rect(QRectF(0, top, layout.width, 14), QColor(0, 0, 0, 120), QColor(0, 0, 0, 0));
    const auto blackFloor = top + height * blackKeyShare;
    for (int key = layout.first; key <= layout.last; ++key) {
        if (!blackKey(key)) continue;
        const auto rect = layout.rect(key, top - 1.5, blackFloor);
        const auto it = lit.constFind(key);
        if (it == lit.cend()) {
            keys.rect(rect, blackTop, blackBottom, Look{3, 0, 0.18, 0});
        } else {
            const auto tint = keyTint(*it);
            keys.rect(rect.adjusted(0, 0, 0, -2), mixed(blackTop, it->color.darker(160), tint),
                      mixed(blackBottom, it->color.lighter(int(105 + 30 * it->strength)), tint), Look{3, 0, 0.3, 0});
        }
    }
    // The rail the notes land on, and a bloom wherever one is landing.
    keys.rect(QRectF(0, top - 1.5, layout.width, 3), accent, Look{1.5, 10, 0, 0.4});
    for (auto it = lit.cbegin(); it != lit.cend(); ++it) {
        const auto rect = layout.rect(it.key(), top - 2, top + 2).adjusted(1, 0, -1, 0);
        const auto tint = keyTint(*it);
        keys.rect(rect, withAlpha(it->color.lighter(150), tint),
                  Look{2, 16 + 10 * it->strength, 0.6, (0.35 + 0.5 * it->strength) * tint});
    }
}

}
