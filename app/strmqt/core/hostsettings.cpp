#include "hostsettings.h"

#include "json.h"
#include "pinnedhttp.h"
#include "strmqtaudio.h"
#include "strmqtclient.h"

#include <QDateTime>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>

namespace StrmQt {

const QStringList HostSettings::kFormats = {"auto", "flac", "opus", "pcm"};

HostSettings::HostSettings(QString host, int port, QString fingerprint, QString token, std::function<QString()> route,
                           std::function<std::shared_ptr<PlayTogether>()> together)
    : m_Host(std::move(host)), m_Port(port), m_Fingerprint(std::move(fingerprint)), m_Token(std::move(token)),
      m_Route(std::move(route)), m_Together(std::move(together))
{
}

HostSettings::~HostSettings() = default;

void HostSettings::Live::setRoute(const QString& route)
{
    std::lock_guard<std::mutex> lock(m_Lock);
    m_Route = route.isEmpty() ? QStringLiteral("other") : route;
}

void HostSettings::Live::setTogether(const std::shared_ptr<PlayTogether>& together)
{
    std::lock_guard<std::mutex> lock(m_Lock);
    m_Together = together;
}

QString HostSettings::Live::route() const
{
    std::lock_guard<std::mutex> lock(m_Lock);
    return m_Route;
}

std::shared_ptr<PlayTogether> HostSettings::Live::together() const
{
    std::lock_guard<std::mutex> lock(m_Lock);
    return m_Together.lock();
}

std::unique_ptr<HostSettings> HostSettings::forLive(QString host, int port, QString fingerprint, QString token,
                                                     std::shared_ptr<Live> live)
{
    return std::make_unique<HostSettings>(
            std::move(host), port, std::move(fingerprint), std::move(token), [live]() { return live->route(); },
            [live]() { return live->together(); });
}

PinnedHttp* HostSettings::http()
{
    if (m_Host.isEmpty() || m_Fingerprint.isEmpty() || m_Token.isEmpty()) {
        return nullptr;
    }
    if (!m_Http) {
        m_Http = std::make_unique<PinnedHttp>(m_Host, quint16(m_Port), m_Fingerprint);
    }
    return m_Http.get();
}

bool HostSettings::load()
{
    std::shared_ptr<PlayTogether> together = m_Together ? m_Together() : nullptr;
    if (together && together->hasSettings()) {
        // The stream does not carry the format, nor the calibration dates:
        // the last known, until the host says.
        PlayTogether::Settings s;
        s.synced = together->synced();
        for (const char* r : {"hdmi", "bt", "speaker", "other"}) {
            s.offsets[r] = together->offsetMsFor(r);
        }
        s.migrated = true;
        {
            std::lock_guard<std::mutex> lock(m_Lock);
            s.format = m_Format;
            s.calibratedAt = m_Settings && !m_Settings->calibratedAt.isEmpty() ? m_Settings->calibratedAt
                                                                                : together->calibratedAt();
            m_Settings = s;
            m_OlderHost = false;
        }
        if (PinnedHttp* h = http()) {
            StrmQtClient::SyncAnswer reply = StrmQtClient::getSettings(*h, m_Token);
            if (reply.ok) {
                const PlayTogether::Settings got =
                        PlayTogether::Settings::fromJson(QJsonDocument::fromJson(reply.body.trimmed()).object());
                std::lock_guard<std::mutex> lock(m_Lock);
                m_Format = got.format;
                m_Formats = got.formats;
                s.format = got.format;
                s.formats = got.formats;
                s.calibratedAt = got.calibratedAt;
                m_Settings = s;
            }
        }
        return true;
    }
    PinnedHttp* h = http();
    if (!h) {
        std::lock_guard<std::mutex> lock(m_Lock);
        m_Settings.reset();
        m_OlderHost = false;
        return false;
    }
    const StrmQtClient::SyncAnswer reply = StrmQtClient::getSettings(*h, m_Token);
    return take(reply.status, reply.unknown, reply.ok ? reply.body : QByteArray());
}

bool HostSettings::take(int status, bool unknown, const QByteArray& body)
{
    Q_UNUSED(status);
    std::lock_guard<std::mutex> lock(m_Lock);
    m_OlderHost = unknown;
    QJsonParseError error{};
    const QJsonDocument doc = QJsonDocument::fromJson(body.trimmed(), &error);
    if (body.isEmpty() || !doc.isObject()) {
        m_Settings.reset();
        return false;
    }
    m_Settings = PlayTogether::Settings::fromJson(doc.object());
    m_Format = m_Settings->format;
    m_Formats = m_Settings->formats;
    return true;
}

bool HostSettings::online() const
{
    std::lock_guard<std::mutex> lock(m_Lock);
    return m_Settings.has_value();
}

bool HostSettings::olderHost() const
{
    std::lock_guard<std::mutex> lock(m_Lock);
    return m_OlderHost;
}

bool HostSettings::synced() const
{
    std::lock_guard<std::mutex> lock(m_Lock);
    return !m_Settings || m_Settings->synced;
}

int HostSettings::offsetMs(const QString& route) const
{
    std::lock_guard<std::mutex> lock(m_Lock);
    return m_Settings ? m_Settings->offsets.value(route, 0) : 0;
}

QString HostSettings::calibratedAt(const QString& route) const
{
    std::lock_guard<std::mutex> lock(m_Lock);
    return m_Settings ? m_Settings->calibratedAt.value(route) : QString();
}

QString HostSettings::route() const
{
    std::shared_ptr<PlayTogether> together = m_Together ? m_Together() : nullptr;
    if (together) {
        return together->route();
    }
    return m_Route ? m_Route() : QStringLiteral("other");
}

bool HostSettings::setSynced(bool on)
{
    std::shared_ptr<PlayTogether> together = m_Together ? m_Together() : nullptr;
    if (together && together->hasSettings()) {
        together->setSyncedByUser(on);
        return load();
    }
    PinnedHttp* h = http();
    if (!h) {
        return false;
    }
    const StrmQtClient::SyncAnswer reply =
            StrmQtClient::postSettings(*h, m_Token, QByteArray("{\"synced\":") + (on ? "true" : "false") + "}");
    return take(reply.status, reply.unknown, reply.ok ? reply.body : QByteArray());
}

bool HostSettings::setOffset(const QString& route, int ms)
{
    std::shared_ptr<PlayTogether> together = m_Together ? m_Together() : nullptr;
    if (together && together->hasSettings()) {
        together->setOffsetByUser(route, ms);
        return load();
    }
    PinnedHttp* h = http();
    if (!h) {
        return false;
    }
    const StrmQtClient::SyncAnswer reply = StrmQtClient::postSettings(
            *h, m_Token, "{\"route\":" + Json::quote(route) + ",\"offsetMs\":" + QByteArray::number(ms) + "}");
    return take(reply.status, reply.unknown, reply.ok ? reply.body : QByteArray());
}

QString HostSettings::format() const
{
    std::lock_guard<std::mutex> lock(m_Lock);
    return m_Format;
}

std::optional<QStringList> HostSettings::formats() const
{
    std::lock_guard<std::mutex> lock(m_Lock);
    return m_Formats;
}

bool HostSettings::isFormat(const QString& f)
{
    return kFormats.contains(f) || f == "ac3" || f == "eac3";
}

bool HostSettings::setFormat(const QString& f)
{
    PinnedHttp* h = http();
    if (!h || !isFormat(f)) {
        return false;
    }
    const StrmQtClient::SyncAnswer reply =
            StrmQtClient::postSettings(*h, m_Token, "{\"format\":\"" + f.toUtf8() + "\"}");
    const bool ok = take(reply.status, reply.unknown, reply.ok ? reply.body : QByteArray());
    if (ok) {
        audio::StrmQtAudio::withCurrent([](audio::StrmQtAudio& running) { running.formatChanged(); });
    }
    return ok;
}

QString HostSettings::streamStatus()
{
    QString status;
    audio::StrmQtAudio::withCurrent([&status](audio::StrmQtAudio& running) { status = running.status(); });
    return status;
}

QStringList HostSettings::formatChoices(const QString& chosen)
{
    QStringList out = kFormats;
    if (isFormat(chosen) && !out.contains(chosen)) {
        out.append(chosen);
    }
    return out;
}

QString HostSettings::calibratedText(const QString& iso, const QLocale& locale, const QTimeZone& zone)
{
    static const QRegularExpression stamp(
            QStringLiteral("^(\\d{4})-(\\d{2})-(\\d{2})T(\\d{2}):(\\d{2}):(\\d{2})(?:\\.\\d+)?(Z|[+-]\\d{2}:?\\d{2})?$"));
    const QRegularExpressionMatch m = stamp.match(iso);
    if (!m.hasMatch()) {
        return QString();
    }
    const QDate date(m.captured(1).toInt(), m.captured(2).toInt(), m.captured(3).toInt());
    const QTime time(m.captured(4).toInt(), m.captured(5).toInt(), m.captured(6).toInt());
    if (!date.isValid() || !time.isValid()) {
        return QString();
    }
    QDateTime at(date, time, QTimeZone::UTC);
    const QString offset = m.captured(7);
    if (!offset.isEmpty() && offset != "Z") {
        QString digits = offset.mid(1);
        digits.remove(':');
        const int hh = digits.left(2).toInt();
        const int mm = digits.mid(2, 2).toInt();
        if (hh > 23 || mm > 59) {
            return QString();
        }
        const qint64 seconds = (hh * 60LL + mm) * 60;
        at = at.addSecs(offset.startsWith('+') ? -seconds : seconds);
    }
    // The locale's long date without its weekday and with the month short:
    // "19 Nov 2026", "Nov 19, 2026".
    QString pattern = locale.dateFormat(QLocale::LongFormat);
    pattern.remove(QRegularExpression(QStringLiteral("d{4}[,.]?\\s*")));
    pattern.replace(QStringLiteral("MMMM"), QStringLiteral("MMM"));
    return QStringLiteral("calibrated ") + locale.toString(at.toTimeZone(zone).date(), pattern.trimmed());
}

}
