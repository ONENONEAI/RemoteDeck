#include "remote_controller_vm.h"

#include <QHostAddress>
#include <QMetaObject>
#include <QNetworkInterface>
#include <QVariantMap>
#include <algorithm>
#include <chrono>

namespace remotedeck::qt {

namespace {

uint64_t NowMicros() {
    using namespace std::chrono;
    return static_cast<uint64_t>(duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count());
}

} // namespace

RemoteControllerVM::RemoteControllerVM(QObject* parent) : QObject(parent) {
    engine_ = ::ExchangeControllerInterface();

    if (engine_) {
        engine_->SetEncodedVideoCallback([this](std::span<const uint8_t> nalu, VideoCodec codec, bool is_idr, uint64_t ts_us) {
            onEncodedVideo(nalu, codec, is_idr, ts_us);
        });
        engine_->SetDisplayListCallback([this](const std::vector<DisplayInfo>& list, uint32_t active_id) {
            onRemoteDisplays(list, active_id);
        });
    }

    connect(&lan_scanner_, &LanDiscoveryScanner::devicesUpdated, this, [this] {
        device_list_ = lan_scanner_.ToVariantList();
        emit deviceListChanged();
    });
    device_list_ = lan_scanner_.ToVariantList();
    lan_scanner_.Start();

    // Seed default display item until host replies with real physical display topology
    QVariantMap d1;
    d1["id"] = 1;
    d1["label"] = QStringLiteral("屏幕 1");
    remote_displays_.append(d1);

    stats_timer_.setInterval(1000);
    connect(&stats_timer_, &QTimer::timeout, this, &RemoteControllerVM::refreshStats);
}

RemoteControllerVM::~RemoteControllerVM() {
    disconnectSession();
}

void RemoteControllerVM::attachVideoSurface(QObject* surfaceObj) {
    video_surface_ = qobject_cast<VideoRhiItem*>(surfaceObj);
}

bool RemoteControllerVM::isLocalMachineIp(const QString& ip) const {
    const QHostAddress target(ip.trimmed());
    if (target.isNull() || target.isLoopback()) {
        return true;
    }
    for (const QHostAddress& local : QNetworkInterface::allAddresses()) {
        if (local.isEqual(target, QHostAddress::ConvertV4MappedToIPv4)) {
            return true;
        }
    }
    return false;
}

void RemoteControllerVM::refreshLanDevices() {
    lan_scanner_.SendProbe();
}

void RemoteControllerVM::setRelativeMouse(bool enabled) {
    if (relative_mouse_ == enabled) return;
    relative_mouse_ = enabled;
    emit inputModeChanged(enabled);
}

void RemoteControllerVM::connectLan(const QString& hostIp, int port) {
    if (!engine_) return;
    const QString endpoint = QStringLiteral("%1:%2").arg(hostIp.trimmed()).arg(port);
    if (engine_->Connect(endpoint.toStdString())) {
        connected_ = true;
        status_text_ = QStringLiteral("已连接 %1").arg(endpoint);
        stats_timer_.start();
        emit connectionChanged();
    } else {
        status_text_ = QStringLiteral("连接失败: %1").arg(endpoint);
        emit connectionChanged();
    }
}

void RemoteControllerVM::disconnectSession() {
    stats_timer_.stop();
    if (engine_ && connected_) {
        engine_->Disconnect();
    }
    {
        std::lock_guard lk(decoder_mu_);
        hw_decoder_.Shutdown();
        decoder_ready_ = false;
    }
    connected_ = false;
    setRelativeMouse(false);
    status_text_ = QStringLiteral("未连接");
    emit connectionChanged();
}

void RemoteControllerVM::switchDisplay(int displayId) {
    active_display_id_ = displayId;
    if (engine_ && connected_) {
        engine_->RequestDisplaySwitch(static_cast<uint32_t>(displayId));
    }
    emit displayChanged();
}

void RemoteControllerVM::applyPreset(const QString& codecName, int fps, int bitrateKbps) {
    target_fps_ = fps;
    target_bitrate_kbps_ = bitrateKbps;
    if (engine_ && connected_) {
        StreamConfig cfg{};
        if (codecName.compare(QStringLiteral("H265"), Qt::CaseInsensitive) == 0) cfg.codec = VideoCodec::H265;
        else if (codecName.compare(QStringLiteral("AV1"), Qt::CaseInsensitive) == 0) cfg.codec = VideoCodec::AV1;
        else cfg.codec = VideoCodec::H264;
        cfg.fps = static_cast<uint32_t>(fps);
        cfg.target_bitrate_kbps = static_cast<uint32_t>(bitrateKbps);
        engine_->RequestStreamConfig(cfg);
    }
    emit streamConfigChanged();
}

void RemoteControllerVM::sendMouseAbs(double normX, double normY) {
    if (!engine_ || !connected_ || relative_mouse_) return;
    InputEvent ev{};
    ev.type = InputEvent::Type::MouseAbs;
    ev.x = static_cast<int32_t>(std::clamp(normX, 0.0, 1.0) * 65535.0);
    ev.y = static_cast<int32_t>(std::clamp(normY, 0.0, 1.0) * 65535.0);
    ev.timestamp_us = NowMicros();
    engine_->SendInput(ev);
}

void RemoteControllerVM::sendMouseRel(int dx, int dy) {
    if (!engine_ || !connected_ || !relative_mouse_) return;
    sendMouseRelDirect(dx, dy);
}

void RemoteControllerVM::sendMouseRelDirect(int dx, int dy) {
    if (!engine_ || !connected_) return;
    InputEvent ev{};
    ev.type = InputEvent::Type::MouseRel;
    ev.x = dx;
    ev.y = dy;
    ev.timestamp_us = NowMicros();
    engine_->SendInput(ev);
}

void RemoteControllerVM::sendMouseButton(int buttonCode, bool pressed) {
    if (!engine_ || !connected_) return;
    InputEvent ev{};
    ev.type = InputEvent::Type::MouseBtn;
    ev.code = static_cast<uint32_t>(buttonCode);
    ev.pressed = pressed;
    ev.timestamp_us = NowMicros();
    engine_->SendInput(ev);
}

void RemoteControllerVM::sendMouseClick(int buttonCode) {
    sendMouseButton(buttonCode, true);
    sendMouseButton(buttonCode, false);
}

void RemoteControllerVM::sendMouseDoubleClick(int buttonCode) {
    sendMouseClick(buttonCode);
    sendMouseClick(buttonCode);
}

void RemoteControllerVM::sendMouseWheel(int deltaX, int deltaY) {
    if (!engine_ || !connected_) return;
    InputEvent ev{};
    ev.type = InputEvent::Type::MouseWheel;
    ev.x = deltaX;
    ev.y = deltaY;
    ev.timestamp_us = NowMicros();
    engine_->SendInput(ev);
}

void RemoteControllerVM::sendKeyHid(int hidUsage, bool pressed) {
    if (!engine_ || !connected_ || hidUsage <= 0) return;
    InputEvent ev{};
    ev.type = InputEvent::Type::KeyHid;
    ev.code = static_cast<uint32_t>(hidUsage);
    ev.pressed = pressed;
    ev.timestamp_us = NowMicros();
    engine_->SendInput(ev);
}

void RemoteControllerVM::sendKeyTap(int hidUsage) {
    sendKeyHid(hidUsage, true);
    sendKeyHid(hidUsage, false);
}

void RemoteControllerVM::sendKeyCombo(const QVariantList& hidList) {
    if (!engine_ || !connected_ || hidList.isEmpty()) return;
    for (const QVariant& v : hidList) {
        sendKeyHid(v.toInt(), true);
    }
    for (int i = hidList.size() - 1; i >= 0; --i) {
        sendKeyHid(hidList[i].toInt(), false);
    }
}

void RemoteControllerVM::sendText(const QString& text) {
    if (!engine_ || !connected_ || text.isEmpty()) return;
    for (const QChar ch : text) {
        InputEvent ev{};
        ev.type = InputEvent::Type::TextUnicode;
        ev.code = static_cast<uint32_t>(ch.unicode());
        ev.pressed = true;
        ev.timestamp_us = NowMicros();
        engine_->SendInput(ev);
    }
}

void RemoteControllerVM::triggerCtrlAltDel() {
    if (!engine_ || !connected_) return;
    engine_->TriggerCtrlAltDel();
}

void RemoteControllerVM::setPrivacyScreen(bool enabled, bool blockLocalInput) {
    if (!engine_ || !connected_) return;
    engine_->SetPrivacyScreen(enabled, blockLocalInput);
}

void RemoteControllerVM::sendPowerAction(int action) {
    if (!engine_ || !connected_) return;
    engine_->SendPowerAction(static_cast<uint8_t>(action));
}

void RemoteControllerVM::onEncodedVideo(std::span<const uint8_t> nalu, VideoCodec codec, bool is_keyframe, uint64_t ts_us) {
    std::lock_guard lk(decoder_mu_);
    if (!decoder_ready_ || hw_decoder_.ActiveCodec() != codec) {
        decoder_ready_ = hw_decoder_.Initialize(codec, [this](DecodedNv12Frame&& decoded) {
            if (video_surface_) {
                video_surface_->SubmitFrame(std::move(decoded));
            }
        });
    }
    if (decoder_ready_) {
        hw_decoder_.Decode(nalu, is_keyframe, ts_us);
    }
}

void RemoteControllerVM::onRemoteDisplays(const std::vector<DisplayInfo>& displays, uint32_t active_id) {
    QVariantList next;
    for (const auto& d : displays) {
        QVariantMap m;
        m["id"] = static_cast<int>(d.id);
        m["label"] = QStringLiteral("屏幕 %1 (%2x%3)").arg(d.id).arg(d.width).arg(d.height);
        m["isPrimary"] = d.is_primary;
        m["hdr"] = d.hdr_capable;
        next.append(m);
    }
    QMetaObject::invokeMethod(this, [this, next, active_id] {
        if (!next.isEmpty()) {
            remote_displays_ = next;
        }
        active_display_id_ = static_cast<int>(active_id);
        emit displayChanged();
    }, Qt::QueuedConnection);
}

void RemoteControllerVM::refreshStats() {
    if (!engine_ || !connected_) return;
    engine_->SendPing();
    const DelayStats s = engine_->GetRealtimeStats();
    osd_summary_ = QStringLiteral("%1 | RTT %2 ms | %3 FPS")
                       .arg(QString::fromStdString(s.route_type).toUpper())
                       .arg(QString::number(s.network_rtt_ms, 'f', 1))
                       .arg(target_fps_);
    bottleneck_hint_ = QString::fromStdString(s.bottleneck_hint);
    emit statsUpdated();
}

} // namespace remotedeck::qt
