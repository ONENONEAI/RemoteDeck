#pragma once

#include <QObject>
#include <QTimer>
#include <QUdpSocket>
#include <QVariantList>
#include <QHash>

namespace remotedeck::qt {

struct DiscoveredHost {
    QString ip;
    int port = 48900;
    QString hostname;
    QString os_label;
    int display_count = 1;
    bool supports_h265 = true;
    qint64 last_seen_ms = 0;
};

// Zero-config LAN UDP broadcast scanner (port 48901) discovering running RemoteHost instances.
class LanDiscoveryScanner : public QObject {
    Q_OBJECT

public:
    explicit LanDiscoveryScanner(QObject* parent = nullptr);

    void Start();
    void SendProbe();
    QVariantList ToVariantList() const;

signals:
    void devicesUpdated();

private:
    void OnReadyRead();
    void PruneStale();

    QUdpSocket socket_;
    QTimer probe_timer_;
    QHash<QString, DiscoveredHost> hosts_;
};

} // namespace remotedeck::qt
