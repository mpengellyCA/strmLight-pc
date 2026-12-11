#include "prefs.h"
#include "certpin.h"

#include <QFile>

namespace StrmQt {

namespace {
const QString kConnectOnLaunch = QStringLiteral("strmqt/connectOnLaunch");
const QString kStartWithSession = QStringLiteral("strmqt/startWithSession");
const QString kSoundOffset = QStringLiteral("strmqt/soundOffsetMs");
const QString kLastRoute = QStringLiteral("strmqt/lastRoute");
const QString kHost = QStringLiteral("strmqt/host");
const QString kPort = QStringLiteral("strmqt/port");
const QString kSunshinePort = QStringLiteral("strmqt/sunshinePort");
const QString kHostName = QStringLiteral("strmqt/hostName");
const QString kToken = QStringLiteral("strmqt/token");
// StrmQt asked for no pairing when this device was set up, so there is no token.
const QString kOpen = QStringLiteral("strmqt/open");
const QString kCert = QStringLiteral("strmqt/certSha256");
const QString kSunshineCert = QStringLiteral("strmqt/sunshineCertSha256");
const QString kComputerUuid = QStringLiteral("strmqt/computerUuid");
const QString kComputerName = QStringLiteral("strmqt/computerName");
const QString kAppName = QStringLiteral("strmqt/appName");
const QString kStreamFromStrmQt = QStringLiteral("strmqt/streamFromStrmQt");
const QString kTimePort = QStringLiteral("strmqt/timePort");
}

Prefs::Prefs(QSettings* settings)
    : m_Owned(settings ? nullptr : new QSettings()),
      m_Settings(settings ? settings : m_Owned.get())
{
}

Prefs::~Prefs() = default;

void Prefs::secure()
{
    m_Settings->sync();
    QString file = m_Settings->fileName();
    if (!file.isEmpty() && QFile::exists(file)) {
        QFile::setPermissions(file, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    }
}

bool Prefs::connectOnLaunch() const { return m_Settings->value(kConnectOnLaunch, true).toBool(); }
void Prefs::setConnectOnLaunch(bool on) { m_Settings->setValue(kConnectOnLaunch, on); }

bool Prefs::startWithSession() const { return m_Settings->value(kStartWithSession, false).toBool(); }
void Prefs::setStartWithSession(bool on) { m_Settings->setValue(kStartWithSession, on); }

int Prefs::soundOffsetMs() const
{
    bool ok = false;
    int offset = m_Settings->value(kSoundOffset, 0).toInt(&ok);
    return ok ? qBound(kMinSoundOffsetMs, offset, kMaxSoundOffsetMs) : 0;
}

void Prefs::setSoundOffsetMs(int ms)
{
    m_Settings->setValue(kSoundOffset, qBound(kMinSoundOffsetMs, ms, kMaxSoundOffsetMs));
}

QString Prefs::lastRoute() const
{
    const QString route = m_Settings->value(kLastRoute).toString();
    return route == "hdmi" || route == "bt" || route == "speaker" ? route : QStringLiteral("other");
}

void Prefs::setLastRoute(const QString& route) { m_Settings->setValue(kLastRoute, route); }

QString Prefs::computerUuid() const { return m_Settings->value(kComputerUuid).toString(); }
QString Prefs::computerName() const { return m_Settings->value(kComputerName).toString(); }

void Prefs::setComputer(const QString& uuid, const QString& name)
{
    m_Settings->setValue(kComputerUuid, uuid);
    m_Settings->setValue(kComputerName, name);
}

QString Prefs::appName() const { return m_Settings->value(kAppName, QString::fromLatin1(kDefaultAppName)).toString(); }

QString Prefs::remoteHost() const { return m_Settings->value(kHost).toString(); }
int Prefs::remotePort() const { return m_Settings->value(kPort, Discovery::kDefaultRemotePort).toInt(); }
int Prefs::sunshinePort() const { return m_Settings->value(kSunshinePort, Discovery::kDefaultSunshinePort).toInt(); }
QString Prefs::hostName() const { return m_Settings->value(kHostName).toString(); }

void Prefs::setHost(const QString& host, const QString& name, int remotePort, int sunshinePort)
{
    m_Settings->setValue(kHost, host);
    m_Settings->setValue(kHostName, name);
    m_Settings->setValue(kPort, remotePort);
    m_Settings->setValue(kSunshinePort, sunshinePort);
}

DiscoveredHost Prefs::storedHost() const
{
    DiscoveredHost host;
    host.address = remoteHost();
    if (host.address.isEmpty()) {
        return {};
    }
    host.name = hostName().isEmpty() ? host.address : hostName();
    host.remotePort = remotePort();
    host.sunshinePort = sunshinePort();
    host.fingerprint = certFingerprint();
    host.timePort = timePort();
    return host;
}

QString Prefs::token() const { return m_Settings->value(kToken).toString(); }
QString Prefs::certFingerprint() const { return m_Settings->value(kCert).toString(); }

bool Prefs::remotePaired() const
{
    return !remoteHost().isEmpty() && !certFingerprint().isEmpty()
            && (!token().isEmpty() || m_Settings->value(kOpen, false).toBool());
}

bool Prefs::remoteNeedsPairing() const
{
    return !remoteHost().isEmpty() && !remotePaired();
}

void Prefs::setRemotePairing(const QString& host, int port, const QString& token, const QString& certFingerprint)
{
    m_Settings->setValue(kHost, host);
    m_Settings->setValue(kPort, port);
    m_Settings->setValue(kCert, CertPin::normalize(certFingerprint));
    m_Settings->setValue(kOpen, token.isEmpty());
    if (!token.isEmpty()) {
        m_Settings->setValue(kToken, token);
    }
    else {
        m_Settings->remove(kToken);
    }
    secure();
}

QString Prefs::sunshineFingerprint() const { return m_Settings->value(kSunshineCert).toString(); }

void Prefs::setSunshineFingerprint(const QString& fingerprint)
{
    QString normalized = CertPin::normalize(fingerprint);
    if (!normalized.isEmpty()) {
        m_Settings->setValue(kSunshineCert, normalized);
    }
    else {
        m_Settings->remove(kSunshineCert);
    }
}

void Prefs::forgetToken()
{
    m_Settings->remove(kToken);
    m_Settings->remove(kOpen);
    secure();
}

void Prefs::forgetPairing()
{
    for (const QString& key : {kHost, kPort, kSunshinePort, kHostName, kToken, kOpen, kCert, kSunshineCert,
                               kComputerUuid, kComputerName, kStreamFromStrmQt, kTimePort}) {
        m_Settings->remove(key);
    }
    secure();
}

bool Prefs::streamFromStrmQt() const { return m_Settings->value(kStreamFromStrmQt, false).toBool(); }
void Prefs::setStreamFromStrmQt(bool fromStrmQt) { m_Settings->setValue(kStreamFromStrmQt, fromStrmQt); }

int Prefs::timePort() const { return m_Settings->value(kTimePort, 0).toInt(); }
void Prefs::setTimePort(int port) { m_Settings->setValue(kTimePort, port); }

}
