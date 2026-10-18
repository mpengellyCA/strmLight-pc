#include "discovery.h"
#include "certpin.h"
#include "json.h"

#include <QElapsedTimer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkInterface>
#include <QUdpSocket>
#include <QtDebug>

namespace StrmQt {

QString DiscoveredHost::toString() const
{
    return QStringLiteral("%1 (%2, remote %3, Sunshine %4)").arg(name, address).arg(remotePort).arg(sunshinePort);
}

namespace Discovery {

namespace {

QString oneLine(const QString& text)
{
    QString out;
    out.reserve(text.size());
    for (QChar c : text) {
        out += (c.category() == QChar::Other_Control) ? QLatin1Char(' ') : c;
    }
    out = out.simplified();
    if (out.size() > 64) {
        out = out.left(64).trimmed();
    }
    return out;
}

}

DiscoveredHost parseReply(const QByteArray& data, const QString& address)
{
    if (address.isEmpty()) {
        return {};
    }
    QJsonObject fields;
    if (!Json::parseObject(data, &fields) || fields.value(QLatin1String("service")).toString() != QLatin1String("strmqt")) {
        return {};
    }
    int version = Json::integer(fields.value(QLatin1String("version")), 1);
    if (version < 1) {
        return {};
    }
    DiscoveredHost host;
    host.address = address;
    host.name = oneLine(fields.value(QLatin1String("name")).toString());
    if (host.name.isEmpty()) {
        host.name = address;
    }
    host.remotePort = Json::port(fields.value(QLatin1String("remotePort")), kDefaultRemotePort);
    host.sunshinePort = Json::port(fields.value(QLatin1String("sunshinePort")), 0);
    host.timePort = Json::port(fields.value(QLatin1String("timePort")), 0);
    host.fingerprint = CertPin::normalize(fields.value(QLatin1String("fingerprint")).toString());
    return host;
}

void merge(QList<DiscoveredHost>& hosts, const DiscoveredHost& host)
{
    if (host.isNull()) {
        return;
    }
    for (DiscoveredHost& known : hosts) {
        if (known.address == host.address) {
            known = host;
            return;
        }
    }
    hosts.append(host);
}

QList<QHostAddress> broadcastTargets()
{
    QList<QHostAddress> targets{QHostAddress(QHostAddress::Broadcast)};
    const auto interfaces = QNetworkInterface::allInterfaces();
    for (const QNetworkInterface& nif : interfaces) {
        QNetworkInterface::InterfaceFlags flags = nif.flags();
        if (!(flags & QNetworkInterface::IsUp) || (flags & QNetworkInterface::IsLoopBack)) {
            continue;
        }
        const auto entries = nif.addressEntries();
        for (const QNetworkAddressEntry& entry : entries) {
            QHostAddress broadcast = entry.broadcast();
            if (entry.ip().protocol() == QAbstractSocket::IPv4Protocol && !broadcast.isNull()
                    && !targets.contains(broadcast)) {
                targets.append(broadcast);
            }
        }
    }
    return targets;
}

QList<DiscoveredHost> scan(const QList<QHostAddress>& targets, quint16 port, int sends, int intervalMs,
                           int collectMs, bool* ok)
{
    QList<DiscoveredHost> hosts;
    QUdpSocket socket;
    if (!socket.bind(QHostAddress::AnyIPv4, 0)) {
        qWarning() << "StrmQt discovery: cannot open a socket:" << socket.errorString();
        if (ok) {
            *ok = false;
        }
        return hosts;
    }
    if (ok) {
        *ok = true;
    }

    const QByteArray probe(kProbe);
    QElapsedTimer clock;
    clock.start();
    int sent = 0;
    qint64 nextSend = 0;
    while (true) {
        qint64 now = clock.elapsed();
        if (sent < sends && now >= nextSend) {
            for (const QHostAddress& target : targets) {
                // One unreachable interface does not stop the others.
                if (socket.writeDatagram(probe, target, port) < 0) {
                    qWarning() << "StrmQt discovery to" << target.toString() << ":" << socket.errorString();
                }
            }
            sent++;
            nextSend += intervalMs;
            now = clock.elapsed();
        }
        if (now >= collectMs) {
            break;
        }
        qint64 until = sent < sends ? qMin<qint64>(nextSend, collectMs) : collectMs;
        qint64 wait = until - now;
        if (wait <= 0) {
            continue;
        }
        if (!socket.hasPendingDatagrams() && !socket.waitForReadyRead(int(wait))) {
            continue;
        }
        while (socket.hasPendingDatagrams()) {
            QByteArray data(int(qMin<qint64>(socket.pendingDatagramSize(), 4096)), Qt::Uninitialized);
            QHostAddress from;
            qint64 read = socket.readDatagram(data.data(), data.size(), &from);
            if (read < 0) {
                break;
            }
            data.truncate(int(read));
            bool isV4 = false;
            quint32 v4 = from.toIPv4Address(&isV4);
            if (isV4) {
                merge(hosts, parseReply(data, QHostAddress(v4).toString()));
            }
        }
    }
    return hosts;
}

QList<DiscoveredHost> scan(bool* ok)
{
    QList<DiscoveredHost> hosts = scan(broadcastTargets(), kPort, kSends, kSendIntervalMs, kCollectMs, ok);
    QStringList names;
    for (const DiscoveredHost& host : hosts) {
        names << host.toString();
    }
    qInfo() << "StrmQt discovery found" << names;
    return hosts;
}

}
}
