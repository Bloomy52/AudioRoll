#include "offscreenscene.hpp"

#include <QFile>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickRenderControl>
#include <QQuickRenderTarget>
#include <QQuickWindow>
#include <rhi/qrhi.h>
#include <rhi/qshader.h>

#include <array>
#include <cstring>

namespace audioroll::gui {

OffscreenScene::OffscreenScene(QQmlEngine& engine, QSize size) : engine_(engine), size_(size) {
    control_ = std::make_unique<QQuickRenderControl>();
    window_ = std::make_unique<QQuickWindow>(control_.get());
    window_->setGeometry(0, 0, size.width(), size.height());
    // With no graphics device given, the control makes a QRhi of its own on the platform's default backend.
    if (!control_->initialize()) {
        error_ = QStringLiteral("could not start the graphics backend");
        return;
    }
    auto* rhi = control_->rhi();
    texture_.reset(rhi->newTexture(QRhiTexture::RGBA8, size, 1,
                                   QRhiTexture::RenderTarget | QRhiTexture::UsedAsTransferSource));
    depth_.reset(rhi->newRenderBuffer(QRhiRenderBuffer::DepthStencil, size, 1));
    if (!texture_->create() || !depth_->create()) {
        error_ = QStringLiteral("could not allocate a %1x%2 frame").arg(size.width()).arg(size.height());
        return;
    }
    QRhiTextureRenderTargetDescription description{QRhiColorAttachment(texture_.get())};
    description.setDepthStencilBuffer(depth_.get());
    target_.reset(rhi->newTextureRenderTarget(description));
    pass_.reset(target_->newCompatibleRenderPassDescriptor());
    target_->setRenderPassDescriptor(pass_.get());
    if (!target_->create()) {
        error_ = QStringLiteral("could not create the render target");
        return;
    }
    window_->setRenderTarget(QQuickRenderTarget::fromRhiRenderTarget(target_.get()));
}

OffscreenScene::~OffscreenScene() {
    // The scene goes first, then the window, and only then the graphics resources they drew with.
    delete root_;
    window_.reset();
    dropNv12();
    target_.reset();
    pass_.reset();
    depth_.reset();
    texture_.reset();
    if (control_) control_->invalidate();
}

bool OffscreenScene::load(const QString& uri, const QString& type, const QVariantMap& properties) {
    if (!error_.isEmpty()) return false;
    QQmlComponent component(&engine_, uri, type);
    auto* object = component.createWithInitialProperties(properties);
    root_ = qobject_cast<QQuickItem*>(object);
    if (!root_) {
        error_ = component.errorString();
        if (error_.isEmpty()) error_ = QStringLiteral("%1 is not an item").arg(type);
        delete object;
        return false;
    }
    root_->setSize(size_);
    root_->setParentItem(window_->contentItem());
    return true;
}

namespace {

QShader loadShader(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QShader::fromSerialized(file.readAll()) : QShader();
}

}

bool OffscreenScene::useNv12() {
    if (!error_.isEmpty() || size_.width() % 2 != 0 || size_.height() % 2 != 0) return false;
    if (pixels_ == Pixels::Nv12) return true;
    auto* rhi = control_->rhi();
    if (!rhi->isTextureFormatSupported(QRhiTexture::R8) || !rhi->isFeatureSupported(QRhi::RedOrAlpha8IsRed)) {
        return false;
    }
    const auto vertex = loadShader(QStringLiteral(":/audioroll/shaders/nv12.vert.qsb"));
    const auto fragment = loadShader(QStringLiteral(":/audioroll/shaders/nv12.frag.qsb"));
    if (!vertex.isValid() || !fragment.isValid()) return false;

    // As wide as the frame and half again as tall: the luma plane, then the interleaved chroma under it.
    nv12_.reset(rhi->newTexture(QRhiTexture::R8, QSize(size_.width(), size_.height() * 3 / 2), 1,
                                QRhiTexture::RenderTarget | QRhiTexture::UsedAsTransferSource));
    triangle_.reset(rhi->newBuffer(QRhiBuffer::Immutable, QRhiBuffer::VertexBuffer, 6 * sizeof(float)));
    uniforms_.reset(rhi->newBuffer(QRhiBuffer::Immutable, QRhiBuffer::UniformBuffer, 4 * sizeof(float)));
    sampler_.reset(rhi->newSampler(QRhiSampler::Nearest, QRhiSampler::Nearest, QRhiSampler::None,
                                   QRhiSampler::ClampToEdge, QRhiSampler::ClampToEdge));
    if (!nv12_->create() || !triangle_->create() || !uniforms_->create() || !sampler_->create()) {
        dropNv12();
        return false;
    }
    nv12Target_.reset(rhi->newTextureRenderTarget(QRhiTextureRenderTargetDescription{QRhiColorAttachment(nv12_.get())}));
    nv12Pass_.reset(nv12Target_->newCompatibleRenderPassDescriptor());
    nv12Target_->setRenderPassDescriptor(nv12Pass_.get());
    bindings_.reset(rhi->newShaderResourceBindings());
    bindings_->setBindings({
        QRhiShaderResourceBinding::uniformBuffer(0, QRhiShaderResourceBinding::FragmentStage, uniforms_.get()),
        QRhiShaderResourceBinding::sampledTexture(1, QRhiShaderResourceBinding::FragmentStage, texture_.get(),
                                                  sampler_.get()),
    });
    if (!nv12Target_->create() || !bindings_->create()) {
        dropNv12();
        return false;
    }
    pipeline_.reset(rhi->newGraphicsPipeline());
    pipeline_->setShaderStages({{QRhiShaderStage::Vertex, vertex}, {QRhiShaderStage::Fragment, fragment}});
    QRhiVertexInputLayout layout;
    layout.setBindings({{2 * sizeof(float)}});
    layout.setAttributes({{0, 0, QRhiVertexInputAttribute::Float2, 0}});
    pipeline_->setVertexInputLayout(layout);
    pipeline_->setShaderResourceBindings(bindings_.get());
    pipeline_->setRenderPassDescriptor(nv12Pass_.get());
    if (!pipeline_->create()) {
        dropNv12();
        return false;
    }
    uploaded_ = false;
    pixels_ = Pixels::Nv12;
    return true;
}

void OffscreenScene::dropNv12() {
    pipeline_.reset();
    bindings_.reset();
    nv12Target_.reset();
    nv12Pass_.reset();
    sampler_.reset();
    uniforms_.reset();
    triangle_.reset();
    nv12_.reset();
    pixels_ = Pixels::Rgba;
}

qsizetype OffscreenScene::frameBytes() const {
    const auto pixels = qsizetype(size_.width()) * size_.height();
    return pixels_ == Pixels::Nv12 ? pixels * 3 / 2 : pixels * 4;
}

QByteArray OffscreenScene::grab() {
    if (!root_ || !error_.isEmpty()) return {};
    control_->polishItems();
    control_->beginFrame();
    control_->sync();
    control_->render();
    auto* rhi = control_->rhi();
    auto* commands = control_->commandBuffer();
    QRhiReadbackResult readback;
    if (pixels_ == Pixels::Nv12) {
        auto* uploads = rhi->nextResourceUpdateBatch();
        if (!uploaded_) {
            // A triangle over the whole target, and where the frame's rows start.
            const std::array<float, 6> corners{-1, -1, 3, -1, -1, 3};
            const std::array<float, 4> layout{float(size_.width()), float(size_.height()),
                                              rhi->isYUpInFramebuffer() ? 1.0f : 0.0f, 0.0f};
            uploads->uploadStaticBuffer(triangle_.get(), corners.data());
            uploads->uploadStaticBuffer(uniforms_.get(), layout.data());
            uploaded_ = true;
        }
        commands->beginPass(nv12Target_.get(), Qt::black, {1.0f, 0}, uploads);
        commands->setGraphicsPipeline(pipeline_.get());
        commands->setViewport({0, 0, float(nv12_->pixelSize().width()), float(nv12_->pixelSize().height())});
        commands->setShaderResources();
        const QRhiCommandBuffer::VertexInput input(triangle_.get(), 0);
        commands->setVertexInput(0, 1, &input);
        commands->draw(3);
        auto* reads = rhi->nextResourceUpdateBatch();
        reads->readBackTexture(QRhiReadbackDescription(nv12_.get()), &readback);
        commands->endPass(reads);
    } else {
        auto* reads = rhi->nextResourceUpdateBatch();
        reads->readBackTexture(QRhiReadbackDescription(texture_.get()), &readback);
        commands->resourceUpdate(reads);
    }
    control_->endFrame();
    if (readback.data.isEmpty()) rhi->finish();
    if (readback.data.size() != frameBytes()) return {};
    // NV12 rows come back in order on every backend (see nv12.frag). RGBA from a backend whose framebuffer origin
    // is at the bottom comes back upside down.
    if (pixels_ == Pixels::Nv12 || !rhi->isYUpInFramebuffer()) return readback.data;
    QByteArray flipped(readback.data.size(), Qt::Uninitialized);
    const auto row = qsizetype(size_.width()) * 4;
    for (int y = 0; y < size_.height(); ++y) {
        std::memcpy(flipped.data() + y * row, readback.data.constData() + (size_.height() - 1 - y) * row, row);
    }
    return flipped;
}

}
