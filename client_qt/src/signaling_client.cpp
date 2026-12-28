#include "signaling_client.h"
#include "remotedeck/core/feature_flags.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QUrl>
#include <QUrlQuery>
#include <QVariantMap>

namespace remotedeck::qt {

SignalingClient::SignalingClient(QObject* parent) : QObject(parent) {
    connect(&ws_, &QWebSocket::connected, this, &SignalingClient::OnWsConnected);
    connect(&ws_, &QWebSocket::disconnected, this, &SignalingClient::OnWsDisconnected);
    connect(&ws_, &QWebSocket::textMessageReceived, this, &SignalingClient::OnWsTextMessage);

    heartbeat_timer_.setInterval(25000);
    connect(&heartbeat_timer_, &QTimer::timeout, this, [this] {
        if (ws_online_) {
            SendEnvelope(QStringLiteral("ping"), {}, {}, {});
        }
    });
}

void SignalingClient::SetServerBaseUrl(const QString& https_base_url) {
    base_url_ = https_base_url.trimmed();
    while (base_url_.endsWith('/')) base_url_.chop(1);
}

void SignalingClient::login(const QString& account, const QString& password) {
    QNetworkRequest req(QUrl(base_url_ + QStringLiteral("/api/v1/auth/login")));
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));

    QJsonObject body;
    body["account"] = account;
    body["password"] = password;

    auto* reply = http_.post(req, QJsonDocument(body).toJson(QJsonDocument::Compact));
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        reply->deleteLater();
        const auto doc = QJsonDocument::fromJson(reply->readAll());
        const auto obj = doc.object();
        if (reply->error() != QNetworkReply::NoError) {
            emit loginFailed(obj.value("error").toString(reply->errorString()));
            return;
        }
        access_token_ = obj.value("access_token").toString();
        emit loginSucceeded(obj.value("user_id").toString());
    });
}

void SignalingClient::registerDevice(const QString& alias, const QString& osVersion,
                                     const QString& macAddr, const QString& lanSubnet) {
    QNetworkRequest req(QUrl(base_url_ + QStringLiteral("/api/v1/devices/register")));
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    if (!access_token_.isEmpty()) {
        req.setRawHeader("Authorization", ("Bearer " + access_token_).toUtf8());
    }

    QJsonObject body;
    body["alias"] = alias;
    body["os_version"] = osVersion;
    body["mac_addr"] = macAddr;
    body["lan_subnet"] = lanSubnet;

    auto* reply = http_.post(req, QJsonDocument(body).toJson(QJsonDocument::Compact));
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError) return;
        const auto obj = QJsonDocument::fromJson(reply->readAll()).object();
        device_id_ = obj.value("device_id").toString();
        device_secret_ = obj.value("device_secret").toString();
        emit deviceRegistered(device_id_);
    });
}

void SignalingClient::fetchCloudDevices() {
    if (access_token_.isEmpty()) return;
    QNetworkRequest req(QUrl(base_url_ + QStringLiteral("/api/v1/devices")));
    req.setRawHeader("Authorization", ("Bearer " + access_token_).toUtf8());

    auto* reply = http_.get(req);
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError) return;
        const auto arr = QJsonDocument::fromJson(reply->readAll()).object().value("devices").toArray();
        QVariantList out;
        for (const auto& v : arr) {
            const auto o = v.toObject();
            QVariantMap m;
            m["deviceId"] = o.value("device_id").toString();
            m["alias"] = o.value("alias").toString();
            m["os"] = o.value("os_version").toString();
            m["online"] = o.value("online").toBool();
            out.append(m);
        }
        emit cloudDevicesReceived(out);
    });
}

void SignalingClient::fetchIceServers() {
    QNetworkRequest req(QUrl(base_url_ + QStringLiteral("/api/v1/ice-servers")));
    // SECURITY FIX #12: Pass credentials strictly via HTTP headers (never in URL query string)
    if (!access_token_.isEmpty()) {
        req.setRawHeader("Authorization", ("Bearer " + access_token_).toUtf8());
    } else if (!device_id_.isEmpty() && !device_secret_.isEmpty()) {
        req.setRawHeader("X-Device-ID", device_id_.toUtf8());
        req.setRawHeader("X-Device-Secret", device_secret_.toUtf8());
    }

    auto* reply = http_.get(req);
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError) return;
        const auto arr = QJsonDocument::fromJson(reply->readAll()).object().value("ice_servers").toArray();
        std::vector<remotedeck::IceServerConfig> servers;
        for (const auto& v : arr) {
            const auto o = v.toObject();
            remotedeck::IceServerConfig cfg;
            for (const auto& u : o.value("urls").toArray()) {
                cfg.urls.push_back(u.toString().toStdString());
            }
            cfg.username = o.value("username").toString().toStdString();
            cfg.credential = o.value("credential").toString().toStdString();
            servers.push_back(std::move(cfg));
        }
        emit iceServersReceived(servers);
    });
}

void SignalingClient::requestWakeOnLan(const QString& targetDeviceId) {
    if (access_token_.isEmpty() || targetDeviceId.isEmpty()) return;
    QNetworkRequest req(QUrl(base_url_ + QStringLiteral("/api/v1/devices/%1/wol").arg(targetDeviceId)));
    req.setRawHeader("Authorization", ("Bearer " + access_token_).toUtf8());
    auto* reply = http_.post(req, QByteArray("{}"));
    connect(reply, &QNetworkReply::finished, reply, &QNetworkReply::deleteLater);
}

void SignalingClient::connectWebSocket() {
    if (device_id_.isEmpty()) return;
    QString ws_base = base_url_;
    if (ws_base.startsWith("https://")) ws_base.replace(0, 8, "wss://");
    else if (ws_base.startsWith("http://")) ws_base.replace(0, 7, "ws://");

    // SECURITY FIX #12: Send device_id, secret, and Bearer JWT in WebSocket upgrade headers instead of URL query
    QNetworkRequest req(QUrl(ws_base + QStringLiteral("/ws/v1")));
    req.setRawHeader("X-Device-ID", device_id_.toUtf8());
    if (!device_secret_.isEmpty()) {
        req.setRawHeader("X-Device-Secret", device_secret_.toUtf8());
    }
    if (!access_token_.isEmpty()) {
        req.setRawHeader("Authorization", ("Bearer " + access_token_).toUtf8());
    }
    ws_.open(req);
}

void SignalingClient::disconnectWebSocket() {
    heartbeat_timer_.stop();
    ws_.close();
}

void SignalingClient::SendEnvelope(const QString& type, const QString& toDevice,
                                   const QString& sessionId, const QJsonObject& payload) {
    if (!ws_online_) return;
    QJsonObject env;
    env["type"] = type;
    env["seq"] = static_cast<qint64>(next_seq_++);
    if (!sessionId.isEmpty()) env["session_id"] = sessionId;
    if (!toDevice.isEmpty()) env["to_device"] = toDevice;
    env["ts"] = QDateTime::currentMSecsSinceEpoch();
    if (!payload.isEmpty()) env["payload"] = payload;
    ws_.sendTextMessage(QString::fromUtf8(QJsonDocument(env).toJson(QJsonDocument::Compact)));
}

void SignalingClient::OnWsConnected() {
    ws_online_ = true;
    heartbeat_timer_.start();
    SendOnlinePresence();
    emit connectionStateChanged();
}

void SignalingClient::OnWsDisconnected() {
    ws_online_ = false;
    heartbeat_timer_.stop();
    emit connectionStateChanged();
}

void SignalingClient::SendOnlinePresence() {
    QJsonObject feats;
    for (const auto& [k, v] : FeatureFlags::LocalCapabilities()) {
        feats[QString::fromStdString(k)] = v;
    }
    QJsonObject payload;
    payload["role"] = QStringLiteral("controller");
    payload["features"] = feats;
    SendEnvelope(QStringLiteral("device.online"), {}, {}, payload);
}

void SignalingClient::OnWsTextMessage(const QString& message) {
    const auto env = QJsonDocument::fromJson(message.toUtf8()).object();
    const QString type = env.value("type").toString();
    const QString sid = env.value("session_id").toString();
    const QString from = env.value("from_device").toString();
    const QJsonObject payload = env.value("payload").toObject();

    if (type == "session.invite") {
        emit sessionInviteReceived(sid, from, payload);
    } else if (type == "session.accept") {
        emit sessionAcceptReceived(sid, from, payload);
    } else if (type == "session.reject") {
        emit sessionRejectReceived(sid, payload.value("code").toString(), payload.value("message").toString());
    } else if (type == "webrtc.offer") {
        emit remoteSdpReceived(sid, QStringLiteral("offer"), payload.value("sdp").toString());
    } else if (type == "webrtc.answer") {
        emit remoteSdpReceived(sid, QStringLiteral("answer"), payload.value("sdp").toString());
    } else if (type == "webrtc.ice_candidate") {
        emit remoteIceCandidateReceived(sid, payload.value("candidate").toString(),
                                        payload.value("sdp_mid").toString(),
                                        payload.value("sdp_mline_index").toInt());
    } else if (type == "device.wol_dispatch") {
        emit wolDispatchReceived(payload.value("target_mac").toString(), payload.value("lan_subnet").toString());
    }
}

} // namespace remotedeck::qt
