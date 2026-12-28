#pragma once

#include "lan_discovery.h"
#include "mf_hw_decoder.h"
#include "remotedeck/core/interfaces.h"
#include "remotedeck/core/streamer_exports.h"
#include "video_rhi_item.h"

#include <QObject>
#include <QPointer>
#include <QString>
#include <QTimer>
#include <QVariantList>
#include <mutex>

namespace remotedeck::qt {

class RemoteControllerVM : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool connected READ connected NOTIFY connectionChanged)
    Q_PROPERTY(bool relativeMouse READ relativeMouse WRITE setRelativeMouse NOTIFY inputModeChanged)
    Q_PROPERTY(int targetFps READ targetFps NOTIFY streamConfigChanged)
    Q_PROPERTY(int targetBitrateKbps READ targetBitrateKbps NOTIFY streamConfigChanged)
    Q_PROPERTY(int activeDisplayId READ activeDisplayId NOTIFY displayChanged)
    Q_PROPERTY(QString statusText READ statusText NOTIFY connectionChanged)
    Q_PROPERTY(QString osdSummary READ osdSummary NOTIFY statsUpdated)
    Q_PROPERTY(QString bottleneckHint READ bottleneckHint NOTIFY statsUpdated)
    Q_PROPERTY(QVariantList deviceList READ deviceList NOTIFY deviceListChanged)
    Q_PROPERTY(QVariantList remoteDisplays READ remoteDisplays NOTIFY displayChanged)

public:
    explicit RemoteControllerVM(QObject* parent = nullptr);
    ~RemoteControllerVM() override;

    bool connected() const { return connected_; }
    bool relativeMouse() const { return relative_mouse_; }
    void setRelativeMouse(bool enabled);

    int targetFps() const { return target_fps_; }
    int targetBitrateKbps() const { return target_bitrate_kbps_; }
    int activeDisplayId() const { return active_display_id_; }
    QString statusText() const { return status_text_; }
    QString osdSummary() const { return osd_summary_; }
    QString bottleneckHint() const { return bottleneck_hint_; }
    QVariantList deviceList() const { return device_list_; }
    QVariantList remoteDisplays() const { return remote_displays_; }

    Q_INVOKABLE void attachVideoSurface(QObject* surfaceObj);
    Q_INVOKABLE bool isLocalMachineIp(const QString& ip) const;
    Q_INVOKABLE void refreshLanDevices();
    Q_INVOKABLE void connectLan(const QString& hostIp, int port);
    Q_INVOKABLE void disconnectSession();
    Q_INVOKABLE void switchDisplay(int displayId);
    Q_INVOKABLE void applyPreset(const QString& codecName, int fps, int bitrateKbps);
    Q_INVOKABLE void sendMouseAbs(double normX, double normY);
    Q_INVOKABLE void sendMouseRel(int dx, int dy);
    Q_INVOKABLE void sendMouseRelDirect(int dx, int dy);
    Q_INVOKABLE void sendMouseButton(int buttonCode, bool pressed);
    Q_INVOKABLE void sendMouseClick(int buttonCode);
    Q_INVOKABLE void sendMouseDoubleClick(int buttonCode);
    Q_INVOKABLE void sendMouseWheel(int deltaX, int deltaY);
    Q_INVOKABLE void sendKeyHid(int hidUsage, bool pressed);
    Q_INVOKABLE void sendKeyTap(int hidUsage);
    Q_INVOKABLE void sendKeyCombo(const QVariantList& hidList);
    Q_INVOKABLE void sendText(const QString& text);
    Q_INVOKABLE void triggerCtrlAltDel();
    Q_INVOKABLE void setPrivacyScreen(bool enabled, bool blockLocalInput = false);
    Q_INVOKABLE void sendPowerAction(int action); // 0=Lock, 1=Reboot, 2=Shutdown

signals:
    void connectionChanged();
    void inputModeChanged(bool relativeEnabled);
    void streamConfigChanged();
    void displayChanged();
    void statsUpdated();
    void deviceListChanged();

private:
    void refreshStats();
    void onEncodedVideo(std::span<const uint8_t> nalu, VideoCodec codec, bool is_keyframe, uint64_t ts_us);
    void onRemoteDisplays(const std::vector<DisplayInfo>& displays, uint32_t active_id);

    IControllerEngine* engine_ = nullptr;
    QPointer<VideoRhiItem> video_surface_;
    LanDiscoveryScanner lan_scanner_;
    MfHardwareDecoder hw_decoder_;
    std::mutex decoder_mu_;
    bool decoder_ready_ = false;

    bool connected_ = false;
    bool relative_mouse_ = false;
    int target_fps_ = 60;
    int target_bitrate_kbps_ = 12000;
    int active_display_id_ = 1;
    QString status_text_ = QStringLiteral("未连接");
    QString osd_summary_ = QStringLiteral("LAN | -- ms | 60 FPS");
    QString bottleneck_hint_ = QStringLiteral("none");
    QVariantList device_list_;
    QVariantList remote_displays_;
    QTimer stats_timer_;
};

} // namespace remotedeck::qt
