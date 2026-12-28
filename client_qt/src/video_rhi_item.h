#pragma once

#include "mf_hw_decoder.h"
#include "remotedeck/core/spsc_ring_buffer.h"

#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QPointF>
#include <QQuickRhiItem>
#include <QString>
#include <cstdint>

namespace remotedeck::qt {

// Zero-blocking Qt 6 RHI NV12 GPU video viewport backed by a Lock-Free SPSC RingBuffer.
// Also captures hardware keyboard ScanCodes and IME text commits directly.
class VideoRhiItem : public QQuickRhiItem {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(int videoWidth READ videoWidth NOTIFY videoSizeChanged)
    Q_PROPERTY(int videoHeight READ videoHeight NOTIFY videoSizeChanged)

public:
    explicit VideoRhiItem(QQuickItem* parent = nullptr);

    QQuickRhiItemRenderer* createRenderer() override;

    // Called from hardware decoder worker thread (zero Qt queue bottleneck)
    void SubmitFrame(DecodedNv12Frame&& frame);

    int videoWidth() const { return video_width_; }
    int videoHeight() const { return video_height_; }

    // Maps local QQuickItem mouse coordinates into normalized [0..1] remote desktop coordinates,
    // compensating for top/bottom or left/right letterbox bars.
    Q_INVOKABLE QPointF mapItemToVideoNormalized(double itemX, double itemY) const;

    SpscRingBuffer<DecodedNv12Frame, 4>& FrameQueue() { return frame_queue_; }

signals:
    void videoSizeChanged();
    void keyHidEvent(int hidUsage, bool pressed);
    void textInputEvent(const QString& text);

protected:
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;
    void inputMethodEvent(QInputMethodEvent* event) override;
    QVariant inputMethodQuery(Qt::InputMethodQuery query) const override;

private:
    static int NativeScanCodeToHidUsage(quint32 scan_code, int qt_key);

    SpscRingBuffer<DecodedNv12Frame, 4> frame_queue_;
    int video_width_ = 1920;
    int video_height_ = 1080;
};

} // namespace remotedeck::qt
