#pragma once

#include "remotedeck/core/webrtc_transport.h"

#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QObject>
#include <QString>
#include <QTimer>
#include <QVariantList>
#include <QWebSocket>
#include <vector>

namespace remotedeck::qt {

// Full REST + WebSocket signaling client targeting server/signaling/main.go.
// Handles account login, device registration, cloud device list, dynamic HMAC TURN
// credential fetching, SDP/ICE exchange, heartbeat, and Wake-on-LAN dispatch.
class SignalingClient : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool online READ isOnline NOTIFY connectionStateChanged)
    Q_PROPERTY(QString deviceId READ deviceId NOTIFY deviceRegistered)

public:
    explicit SignalingClient(QObject* parent = nullptr);

    void SetServerBaseUrl(const QString& https_base_url); // e.g. "https://rtc.example.com"

    bool isOnline() const { return ws_online_; }
    QString deviceId() const { return device_id_; }
    QString accessToken() const { return access_token_; }

    // REST API calls
    Q_INVOKABLE void login(const QString& account, const QString& password);
    Q_INVOKABLE void registerDevice(const QString& alias, const QString& osVersion,
                                    const QString& macAddr, const QString& lanSubnet);
    Q_INVOKABLE void fetchCloudDevices();
    Q_INVOKABLE void fetchIceServers();
    Q_INVOKABLE void requestWakeOnLan(const QString& targetDeviceId);

    // WebSocket signaling
    Q_INVOKABLE void connectWebSocket();
    Q_INVOKABLE void disconnectWebSocket();
    void SendEnvelope(const QString& type, const QString& toDevice,
                      const QString& sessionId, const QJsonObject& payload);

signals:
    void loginSucceeded(const QString& userId);
    void loginFailed(const QString& error);
    void deviceRegistered(const QString& deviceId);
    void cloudDevicesReceived(const QVariantList& devices);
    void iceServersReceived(const std::vector<remotedeck::IceServerConfig>& servers);
    void connectionStateChanged();

    // Incoming WebSocket signaling events
    void sessionInviteReceived(const QString& sessionId, const QString& fromDevice, const QJsonObject& payload);
    void sessionAcceptReceived(const QString& sessionId, const QString& fromDevice, const QJsonObject& payload);
    void sessionRejectReceived(const QString& sessionId, const QString& code, const QString& message);
    void remoteSdpReceived(const QString& sessionId, const QString& sdpType, const QString& sdp);
    void remoteIceCandidateReceived(const QString& sessionId, const QString& candidate, const QString& mid, int mlineIdx);
    void wolDispatchReceived(const QString& targetMac, const QString& lanSubnet);

private:
    void OnWsConnected();
    void OnWsDisconnected();
    void OnWsTextMessage(const QString& message);
    void SendOnlinePresence();

    QNetworkAccessManager http_;
    QWebSocket ws_;
    QTimer heartbeat_timer_;
    QString base_url_ = QStringLiteral("https://rtc.example.com");
    QString access_token_;
    QString device_id_;
    QString device_secret_;
    bool ws_online_ = false;
    uint64_t next_seq_ = 1;
};

} // namespace remotedeck::qt
