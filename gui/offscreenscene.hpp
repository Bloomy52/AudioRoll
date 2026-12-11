#pragma once

#include <QByteArray>
#include <QSize>
#include <QString>
#include <QVariantMap>

#include <memory>

class QQmlEngine;
class QQuickItem;
class QQuickRenderControl;
class QQuickWindow;
class QRhiBuffer;
class QRhiGraphicsPipeline;
class QRhiRenderBuffer;
class QRhiRenderPassDescriptor;
class QRhiSampler;
class QRhiShaderResourceBindings;
class QRhiTexture;
class QRhiTextureRenderTarget;

namespace audioroll::gui {

// A QML scene drawn into a texture with no window on screen, so frames can be rendered at any size and at any pace.
// The scene is sized in pixels at a device pixel ratio of 1, which keeps a frame the same on every display.
// Everything here belongs to the thread that made it, which must be the GUI thread.
class OffscreenScene {
public:
    // How grab() hands a frame back: RGBA bytes, or NV12 (BT.709, limited range) converted on the GPU.
    enum class Pixels { Rgba, Nv12 };

    OffscreenScene(QQmlEngine& engine, QSize size);
    ~OffscreenScene();
    OffscreenScene(const OffscreenScene&) = delete;
    OffscreenScene& operator=(const OffscreenScene&) = delete;

    // Creates the root item of module `uri`'s `type`; false, with error() set, when the graphics backend or the
    // component could not be set up.
    bool load(const QString& uri, const QString& type, const QVariantMap& properties);
    QQuickItem* root() const { return root_; }
    QString error() const { return error_; }

    // Switches grab() to NV12, which is under half the bytes of RGBA and what video encoders take. False, leaving
    // frames in RGBA, when the graphics backend cannot render one-byte pixels or the size is odd.
    bool useNv12();
    Pixels pixels() const { return pixels_; }
    // The bytes in one frame from grab().
    qsizetype frameBytes() const;

    // Renders the scene as it stands now (polish, synchronise, draw) and reads the frame back: rows top first,
    // tightly packed, in pixels(). Empty when it could not be drawn.
    QByteArray grab();

private:
    void dropNv12();

    QQmlEngine& engine_;
    QSize size_;
    QString error_;
    Pixels pixels_ = Pixels::Rgba;
    std::unique_ptr<QQuickRenderControl> control_;
    std::unique_ptr<QQuickWindow> window_;
    std::unique_ptr<QRhiTexture> texture_;
    std::unique_ptr<QRhiRenderBuffer> depth_;
    std::unique_ptr<QRhiTextureRenderTarget> target_;
    std::unique_ptr<QRhiRenderPassDescriptor> pass_;
    // The NV12 pass: the scene's texture drawn through a converting shader into a one-byte target.
    std::unique_ptr<QRhiTexture> nv12_;
    std::unique_ptr<QRhiTextureRenderTarget> nv12Target_;
    std::unique_ptr<QRhiRenderPassDescriptor> nv12Pass_;
    std::unique_ptr<QRhiBuffer> triangle_, uniforms_;
    std::unique_ptr<QRhiSampler> sampler_;
    std::unique_ptr<QRhiShaderResourceBindings> bindings_;
    std::unique_ptr<QRhiGraphicsPipeline> pipeline_;
    bool uploaded_ = false;
    QQuickItem* root_ = nullptr;
};

}
