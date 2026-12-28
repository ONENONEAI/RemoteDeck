#include "video_rhi_item.h"

#include <QFile>
#include <QMetaObject>
#include <rhi/qrhi.h>
#include <rhi/qshader.h>

#include <algorithm>
#include <array>
#include <memory>

namespace remotedeck::qt {

namespace {

QShader LoadShader(const QString& qrc_path) {
    QFile f(qrc_path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return QShader::fromSerialized(f.readAll());
}

struct QuadVertex {
    float x, y;
    float u, v;
};

struct RenderUbo {
    float scale_x = 1.0f;
    float scale_y = 1.0f;
    float pad0 = 0.0f;
    float pad1 = 0.0f;
};

// Fullscreen triangle-strip quad with standard top-left UV origin
constexpr std::array<QuadVertex, 4> kQuadVertices = {{
    {-1.0f,  1.0f, 0.0f, 0.0f},
    {-1.0f, -1.0f, 0.0f, 1.0f},
    { 1.0f,  1.0f, 1.0f, 0.0f},
    { 1.0f, -1.0f, 1.0f, 1.0f},
}};

class VideoRhiRenderer final : public QQuickRhiItemRenderer {
public:
    explicit VideoRhiRenderer(VideoRhiItem* owner) : owner_(owner) {}

    void initialize(QRhiCommandBuffer* cb) override {
        if (rhi_ == rhi() && pipeline_) return;
        rhi_ = rhi();
        if (!rhi_) return;

        vbuf_.reset(rhi_->newBuffer(QRhiBuffer::Immutable, QRhiBuffer::VertexBuffer, sizeof(kQuadVertices)));
        vbuf_->create();

        ubuf_.reset(rhi_->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer, sizeof(RenderUbo)));
        ubuf_->create();

        sampler_.reset(rhi_->newSampler(
            QRhiSampler::Linear, QRhiSampler::Linear, QRhiSampler::None,
            QRhiSampler::ClampToEdge, QRhiSampler::ClampToEdge));
        sampler_->create();

        EnsureTextures(16, 16);

        const QShader vs = LoadShader(QStringLiteral(":/qt/qml/RemoteDeck/UI/shaders/video.vert.qsb"));
        const QShader fs = LoadShader(QStringLiteral(":/qt/qml/RemoteDeck/UI/shaders/video.frag.qsb"));
        if (!vs.isValid() || !fs.isValid()) return;

        RebuildBindings();

        pipeline_.reset(rhi_->newGraphicsPipeline());
        pipeline_->setTopology(QRhiGraphicsPipeline::TriangleStrip);
        pipeline_->setShaderStages({
            {QRhiShaderStage::Vertex, vs},
            {QRhiShaderStage::Fragment, fs},
        });

        QRhiVertexInputLayout input_layout;
        input_layout.setBindings({{sizeof(QuadVertex)}});
        input_layout.setAttributes({
            {0, 0, QRhiVertexInputAttribute::Float2, 0},
            {0, 1, QRhiVertexInputAttribute::Float2, 2 * sizeof(float)},
        });
        pipeline_->setVertexInputLayout(input_layout);
        pipeline_->setShaderResourceBindings(srb_.get());
        pipeline_->setRenderPassDescriptor(renderTarget()->renderPassDescriptor());
        pipeline_->create();

        QRhiResourceUpdateBatch* u = rhi_->nextResourceUpdateBatch();
        u->uploadStaticBuffer(vbuf_.get(), kQuadVertices.data());
        cb->resourceUpdate(u);
    }

    void synchronize(QQuickRhiItem* item) override {
        auto* view = static_cast<VideoRhiItem*>(item);
        if (!view) return;
        DecodedNv12Frame newest;
        if (view->FrameQueue().PopLatest(newest)) {
            pending_frame_ = std::move(newest);
            has_new_frame_ = true;
            has_valid_video_ = true;
        }
    }

    void render(QRhiCommandBuffer* cb) override {
        if (!rhi_) return;

        QRhiResourceUpdateBatch* u = rhi_->nextResourceUpdateBatch();

        if (has_new_frame_ && pending_frame_.width >= 2 && pending_frame_.height >= 2) {
            const bool resized = EnsureTextures(pending_frame_.width, pending_frame_.height);
            if (resized) {
                RebuildBindings();
            }
            if (tex_y_ && tex_uv_ && !pending_frame_.y_plane.isEmpty() && !pending_frame_.uv_plane.isEmpty()) {
                QRhiTextureSubresourceUploadDescription sub_y(pending_frame_.y_plane.constData(),
                                                              pending_frame_.y_plane.size());
                QRhiTextureSubresourceUploadDescription sub_uv(pending_frame_.uv_plane.constData(),
                                                               pending_frame_.uv_plane.size());
                u->uploadTexture(tex_y_.get(), QRhiTextureUploadDescription({0, 0, sub_y}));
                u->uploadTexture(tex_uv_.get(), QRhiTextureUploadDescription({0, 0, sub_uv}));
            }
            has_new_frame_ = false;
        }

        // Compute aspect-ratio-preserving letterbox scale
        const QSize out_sz = renderTarget()->pixelSize();
        RenderUbo ubo{};
        if (out_sz.width() > 0 && out_sz.height() > 0 && tex_w_ > 0 && tex_h_ > 0) {
            const float win_ar = static_cast<float>(out_sz.width()) / static_cast<float>(out_sz.height());
            const float vid_ar = static_cast<float>(tex_w_) / static_cast<float>(tex_h_);
            if (win_ar > vid_ar) {
                ubo.scale_x = vid_ar / win_ar;
                ubo.scale_y = 1.0f;
            } else {
                ubo.scale_x = 1.0f;
                ubo.scale_y = win_ar / vid_ar;
            }
            if (rhi_->isYUpInNDC()) {
                ubo.scale_y = -ubo.scale_y;
            }
        }
        u->updateDynamicBuffer(ubuf_.get(), 0, sizeof(ubo), &ubo);

        const QColor clear_color(12, 16, 23, 255);
        cb->beginPass(renderTarget(), clear_color, {1.0f, 0}, u);

        if (pipeline_ && srb_ && has_valid_video_) {
            cb->setGraphicsPipeline(pipeline_.get());
            cb->setViewport({0, 0, static_cast<float>(out_sz.width()), static_cast<float>(out_sz.height())});
            cb->setShaderResources(srb_.get());
            const QRhiCommandBuffer::VertexInput vinput(vbuf_.get(), 0);
            cb->setVertexInput(0, 1, &vinput);
            cb->draw(4);
        }

        cb->endPass();
    }

private:
    bool EnsureTextures(uint32_t w, uint32_t h) {
        if (tex_y_ && tex_uv_ && tex_w_ == w && tex_h_ == h) return false;
        tex_w_ = w;
        tex_h_ = h;
        tex_y_.reset(rhi_->newTexture(QRhiTexture::R8, QSize(static_cast<int>(w), static_cast<int>(h)), 1));
        tex_y_->create();
        tex_uv_.reset(rhi_->newTexture(QRhiTexture::RG8, QSize(static_cast<int>(w / 2), static_cast<int>(h / 2)), 1));
        tex_uv_->create();
        return true;
    }

    void RebuildBindings() {
        if (!rhi_ || !ubuf_ || !tex_y_ || !tex_uv_ || !sampler_) return;
        srb_.reset(rhi_->newShaderResourceBindings());
        srb_->setBindings({
            QRhiShaderResourceBinding::uniformBuffer(0, QRhiShaderResourceBinding::VertexStage, ubuf_.get()),
            QRhiShaderResourceBinding::sampledTexture(1, QRhiShaderResourceBinding::FragmentStage, tex_y_.get(), sampler_.get()),
            QRhiShaderResourceBinding::sampledTexture(2, QRhiShaderResourceBinding::FragmentStage, tex_uv_.get(), sampler_.get()),
        });
        srb_->create();
    }

    VideoRhiItem* owner_ = nullptr;
    QRhi* rhi_ = nullptr;
    std::unique_ptr<QRhiBuffer> vbuf_;
    std::unique_ptr<QRhiBuffer> ubuf_;
    std::unique_ptr<QRhiSampler> sampler_;
    std::unique_ptr<QRhiTexture> tex_y_;
    std::unique_ptr<QRhiTexture> tex_uv_;
    std::unique_ptr<QRhiShaderResourceBindings> srb_;
    std::unique_ptr<QRhiGraphicsPipeline> pipeline_;
    uint32_t tex_w_ = 0;
    uint32_t tex_h_ = 0;
    DecodedNv12Frame pending_frame_;
    bool has_new_frame_ = false;
    bool has_valid_video_ = false;
};

} // namespace

VideoRhiItem::VideoRhiItem(QQuickItem* parent) : QQuickRhiItem(parent) {
    setFlag(ItemHasContents, true);
    setFlag(ItemAcceptsInputMethod, true);
    setAcceptedMouseButtons(Qt::AllButtons);
    setAcceptHoverEvents(true);
    setActiveFocusOnTab(true);
    setFocus(true);
}

QQuickRhiItemRenderer* VideoRhiItem::createRenderer() {
    return new VideoRhiRenderer(this);
}

QPointF VideoRhiItem::mapItemToVideoNormalized(double itemX, double itemY) const {
    const double iw = width();
    const double ih = height();
    if (iw <= 1.0 || ih <= 1.0) {
        return {0.5, 0.5};
    }
    if (video_width_ <= 0 || video_height_ <= 0) {
        return {std::clamp(itemX / iw, 0.0, 1.0), std::clamp(itemY / ih, 0.0, 1.0)};
    }

    const double win_ar = iw / ih;
    const double vid_ar = static_cast<double>(video_width_) / static_cast<double>(video_height_);

    double draw_w = iw;
    double draw_h = ih;
    double off_x = 0.0;
    double off_y = 0.0;

    if (win_ar > vid_ar) {
        draw_w = ih * vid_ar;
        off_x = (iw - draw_w) * 0.5;
    } else {
        draw_h = iw / vid_ar;
        off_y = (ih - draw_h) * 0.5;
    }

    const double nx = std::clamp((itemX - off_x) / std::max(1.0, draw_w), 0.0, 1.0);
    const double ny = std::clamp((itemY - off_y) / std::max(1.0, draw_h), 0.0, 1.0);
    return {nx, ny};
}

void VideoRhiItem::SubmitFrame(DecodedNv12Frame&& frame) {
    const int w = static_cast<int>(frame.width);
    const int h = static_cast<int>(frame.height);
    frame_queue_.TryPush(std::move(frame));

    if (w != video_width_ || h != video_height_) {
        video_width_ = w;
        video_height_ = h;
        QMetaObject::invokeMethod(this, &VideoRhiItem::videoSizeChanged, Qt::QueuedConnection);
    }
    QMetaObject::invokeMethod(this, &QQuickItem::update, Qt::QueuedConnection);
}

int VideoRhiItem::NativeScanCodeToHidUsage(quint32 sc, int qt_key) {
    // Handle Windows extended scan codes (0xE0xx) and standard PS/2 Set-1 scan codes -> USB HID Usage ID
    switch (sc) {
        case 0x1E: return 0x04; // A
        case 0x30: return 0x05; // B
        case 0x2E: return 0x06; // C
        case 0x20: return 0x07; // D
        case 0x12: return 0x08; // E
        case 0x21: return 0x09; // F
        case 0x22: return 0x0A; // G
        case 0x23: return 0x0B; // H
        case 0x17: return 0x0C; // I
        case 0x24: return 0x0D; // J
        case 0x25: return 0x0E; // K
        case 0x26: return 0x0F; // L
        case 0x32: return 0x10; // M
        case 0x31: return 0x11; // N
        case 0x18: return 0x12; // O
        case 0x19: return 0x13; // P
        case 0x10: return 0x14; // Q
        case 0x13: return 0x15; // R
        case 0x1F: return 0x16; // S
        case 0x14: return 0x17; // T
        case 0x16: return 0x18; // U
        case 0x2F: return 0x19; // V
        case 0x11: return 0x1A; // W
        case 0x2D: return 0x1B; // X
        case 0x15: return 0x1C; // Y
        case 0x2C: return 0x1D; // Z
        case 0x02: return 0x1E; // 1
        case 0x03: return 0x1F; // 2
        case 0x04: return 0x20; // 3
        case 0x05: return 0x21; // 4
        case 0x06: return 0x22; // 5
        case 0x07: return 0x23; // 6
        case 0x08: return 0x24; // 7
        case 0x09: return 0x25; // 8
        case 0x0A: return 0x26; // 9
        case 0x0B: return 0x27; // 0
        case 0x1C: return 0x28; // Enter
        case 0x01: return 0x29; // Esc
        case 0x0E: return 0x2A; // Backspace
        case 0x0F: return 0x2B; // Tab
        case 0x39: return 0x2C; // Space
        case 0x0C: return 0x2D; // -
        case 0x0D: return 0x2E; // =
        case 0x1A: return 0x2F; // [
        case 0x1B: return 0x30; // ]
        case 0x2B: return 0x31; // backslash
        case 0x27: return 0x33; // ;
        case 0x28: return 0x34; // '
        case 0x29: return 0x35; // `
        case 0x33: return 0x36; // ,
        case 0x34: return 0x37; // .
        case 0x35: return 0x38; // /
        case 0x3A: return 0x39; // CapsLock
        case 0x1D: return 0xE0; // Left Ctrl
        case 0x2A: return 0xE1; // Left Shift
        case 0x38: return 0xE2; // Left Alt
        case 0x36: return 0xE5; // Right Shift
        case 0x11D: case 0xE01D: return 0xE4; // Right Ctrl
        case 0x138: case 0xE038: return 0xE6; // Right Alt
        case 0x15B: case 0xE05B: return 0xE3; // Left Win
        case 0x15C: case 0xE05C: return 0xE7; // Right Win
        default: break;
    }
    if (qt_key >= Qt::Key_F1 && qt_key <= Qt::Key_F12) return 0x3A + (qt_key - Qt::Key_F1);
    switch (qt_key) {
        case Qt::Key_Right:     return 0x4F;
        case Qt::Key_Left:      return 0x50;
        case Qt::Key_Down:      return 0x51;
        case Qt::Key_Up:        return 0x52;
        case Qt::Key_Insert:    return 0x49;
        case Qt::Key_Home:      return 0x4A;
        case Qt::Key_PageUp:    return 0x4B;
        case Qt::Key_Delete:    return 0x4C;
        case Qt::Key_End:       return 0x4D;
        case Qt::Key_PageDown:  return 0x4E;
        case Qt::Key_Print:     return 0x46;
        case Qt::Key_ScrollLock:return 0x47;
        case Qt::Key_Pause:     return 0x48;
        case Qt::Key_CapsLock:  return 0x39;
        case Qt::Key_NumLock:   return 0x53;
        case Qt::Key_Meta:      return 0xE3;
        case Qt::Key_Return:
        case Qt::Key_Enter:     return 0x28;
        case Qt::Key_Escape:    return 0x29;
        case Qt::Key_Backspace: return 0x2A;
        case Qt::Key_Tab:       return 0x2B;
        case Qt::Key_Space:     return 0x2C;
        default: return 0;
    }
}

void VideoRhiItem::keyPressEvent(QKeyEvent* event) {
    if (!event) return;
    const int hid = NativeScanCodeToHidUsage(event->nativeScanCode(), event->key());
    if (hid > 0) {
        emit keyHidEvent(hid, true);
        event->accept();
    } else if (!event->text().isEmpty()) {
        emit textInputEvent(event->text());
        event->accept();
    }
}

void VideoRhiItem::keyReleaseEvent(QKeyEvent* event) {
    if (!event || event->isAutoRepeat()) return;
    const int hid = NativeScanCodeToHidUsage(event->nativeScanCode(), event->key());
    if (hid > 0) {
        emit keyHidEvent(hid, false);
        event->accept();
    }
}

void VideoRhiItem::inputMethodEvent(QInputMethodEvent* event) {
    if (!event) return;
    const QString committed = event->commitString();
    if (!committed.isEmpty()) {
        emit textInputEvent(committed);
    }
    event->accept();
}

QVariant VideoRhiItem::inputMethodQuery(Qt::InputMethodQuery query) const {
    if (query == Qt::ImEnabled) {
        return true;
    }
    return QQuickRhiItem::inputMethodQuery(query);
}

} // namespace remotedeck::qt
