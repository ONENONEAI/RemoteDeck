#include "lan_discovery.h"
#include "remotedeck/protocol/wire_types.h"

#include <QDateTime>
#include <QHostAddress>
#include <QVariantMap>
#include <cstring>

namespace remotedeck::qt {

LanDiscoveryScanner::LanDiscoveryScanner(QObject* parent) : QObject(parent) {
    connect(&socket_, &QUdpSocket::readyRead, this, &LanDiscoveryScanner::OnReadyRead);
    probe_timer_.setInterval(3000);
    connect(&probe_timer_, &QTimer::timeout, this, [this] {
        PruneStale();
        SendProbe();
    });
}

void LanDiscoveryScanner::Start() {
    if (socket_.state() != QAbstractSocket::BoundState) {
        socket_.bind(QHostAddress::AnyIPv4, 0, QUdpSocket::ShareAddress);
    }
    SendProbe();
    probe_timer_.start();
}

void LanDiscoveryScanner::SendProbe() {
    protocol::WireLanBeaconPacket req{};
    req.magic = protocol::kWireMagic;
    req.kind = static_cast<uint8_t>(protocol::DiscoveryKind::ProbeRequest);
    const QByteArray payload(reinterpret_cast<const char*>(&req), sizeof(req));

    // Probe both LAN broadcast and local loopback for single-machine M1 testing
    socket_.writeDatagram(payload, QHostAddress::Broadcast, protocol::kLanDiscoveryPort);
    socket_.writeDatagram(payload, QHostAddress::LocalHost, protocol::kLanDiscoveryPort);
}

void LanDiscoveryScanner::OnReadyRead() {
    bool changed = false;
    while (socket_.hasPendingDatagrams()) {
        QByteArray buf;
        buf.resize(static_cast<qsizetype>(socket_.pendingDatagramSize()));
        QHostAddress sender;
        quint16 sender_port = 0;
        socket_.readDatagram(buf.data(), buf.size(), &sender, &sender_port);

        if (buf.size() < static_cast<qsizetype>(sizeof(protocol::WireLanBeaconPacket))) continue;

        protocol::WireLanBeaconPacket pkt{};
        std::memcpy(&pkt, buf.constData(), sizeof(pkt));
        if (pkt.magic != protocol::kWireMagic ||
            pkt.kind != static_cast<uint8_t>(protocol::DiscoveryKind::HostAnnounce)) {
            continue;
        }

        const QString ip = QHostAddress(sender.toIPv4Address()).toString();
        const QString key = QStringLiteral("%1:%2").arg(ip).arg(pkt.stream_port);

        DiscoveredHost h;
        h.ip = ip;
        h.port = pkt.stream_port;
        h.hostname = QString::fromUtf8(pkt.hostname, static_cast<qsizetype>(strnlen(pkt.hostname, sizeof(pkt.hostname))));
        h.os_label = QString::fromUtf8(pkt.os_label, static_cast<qsizetype>(strnlen(pkt.os_label, sizeof(pkt.os_label))));
        h.display_count = pkt.display_count;
        h.supports_h265 = (pkt.supports_h265 != 0);
        h.last_seen_ms = QDateTime::currentMSecsSinceEpoch();

        hosts_.insert(key, h);
        changed = true;
    }
    if (changed) {
        emit devicesUpdated();
    }
}

void LanDiscoveryScanner::PruneStale() {
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    bool removed = false;
    for (auto it = hosts_.begin(); it != hosts_.end();) {
        if (now - it->last_seen_ms > 12000) {
            it = hosts_.erase(it);
            removed = true;
        } else {
            ++it;
        }
    }
    if (removed) {
        emit devicesUpdated();
    }
}

QVariantList LanDiscoveryScanner::ToVariantList() const {
    QVariantList out;
    for (const auto& h : hosts_) {
        QVariantMap m;
        m["alias"] = h.hostname.isEmpty() ? h.ip : h.hostname;
        m["hostIp"] = h.ip;
        m["port"] = h.port;
        m["deviceId"] = QStringLiteral("%1:%2").arg(h.ip).arg(h.port);
        m["os"] = QStringLiteral("%1 · %2屏").arg(h.os_label).arg(h.display_count);
        m["online"] = true;
        out.append(m);
    }
    if (out.isEmpty()) {
        // Fallback loopback entry when no remote host has responded yet
        QVariantMap local;
        local["alias"] = QStringLiteral("本机测试主机 (等待 RemoteHost 启动)");
        local["hostIp"] = QStringLiteral("127.0.0.1");
        local["port"] = static_cast<int>(protocol::kDefaultStreamPort);
        local["deviceId"] = QStringLiteral("127.0.0.1:48900");
        local["os"] = QStringLiteral("Windows 11 · 局域网直连");
        local["online"] = true;
        out.append(local);
    }
    return out;
}

} // namespace remotedeck::qt
