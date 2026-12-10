#include "computerstore.h"
#include "core/certpin.h"

#include "backend/nvhttp.h"

#include <QSettings>
#include <QtDebug>

namespace ComputerStore {

namespace {
const QString kGroup = QStringLiteral("strmqt/computer");
std::mutex g_Mutex;
}

std::shared_ptr<NvComputer> load()
{
    std::lock_guard<std::mutex> lock(g_Mutex);
    QSettings settings;
    settings.beginGroup(kGroup);
    if (settings.value(QStringLiteral("uuid")).toString().isEmpty()) {
        return nullptr;
    }
    return std::make_shared<NvComputer>(settings);
}

void save(const NvComputer& computer)
{
    std::lock_guard<std::mutex> lock(g_Mutex);
    QSettings settings;
    settings.remove(kGroup);
    settings.beginGroup(kGroup);
    computer.serialize(settings, false);
    settings.endGroup();
    settings.sync();
}

void forget()
{
    std::lock_guard<std::mutex> lock(g_Mutex);
    QSettings settings;
    settings.remove(kGroup);
}

QString pinnedFingerprint(const NvComputer& computer)
{
    QReadLocker lock(&computer.lock);
    return StrmQt::CertPin::fingerprint(computer.serverCert);
}

Poll pollAt(const NvComputer& computer, const QString& host, int port)
{
    QString uuid;
    QSslCertificate cert;
    {
        QReadLocker lock(&computer.lock);
        uuid = computer.uuid;
        cert = computer.serverCert;
    }

    Poll result;
    try {
        NvHTTP http(NvAddress(host, quint16(port)), 0, cert, true);
        QString serverInfo = http.getServerInfo(NvHTTP::NVLL_ERROR, true);
        auto polled = std::make_shared<NvComputer>(http, serverInfo);
        polled->manualAddress = NvAddress(host, quint16(port));
        result.polled = polled;
        if (polled->uuid != uuid) {
            result.kind = Poll::OtherHost;
            result.detail = polled->name;
        }
        else {
            result.kind = polled->pairState == NvComputer::PS_PAIRED ? Poll::Paired : Poll::NotPaired;
        }
    }
    catch (const GfeHttpResponseException& e) {
        result.kind = Poll::Offline;
        result.detail = e.toQString();
    }
    catch (const QtNetworkReplyException& e) {
        result.kind = Poll::Offline;
        result.detail = e.toQString();
    }
    catch (const std::exception& e) {
        result.kind = Poll::Offline;
        result.detail = QString::fromUtf8(e.what());
    }
    return result;
}

Poll poll(const NvComputer& computer)
{
    NvAddress address;
    {
        QReadLocker lock(&computer.lock);
        address = computer.manualAddress;
    }
    if (address.isNull()) {
        Poll none;
        none.detail = QStringLiteral("No address stored");
        return none;
    }
    return pollAt(computer, address.address(), address.port());
}

}
