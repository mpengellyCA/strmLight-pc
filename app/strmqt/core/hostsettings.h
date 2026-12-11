#pragma once

#include "playtogether.h"

#include <QLocale>
#include <QString>
#include <QStringList>
#include <QTimeZone>

#include <functional>
#include <memory>
#include <mutex>
#include <optional>

namespace StrmQt {

class PinnedHttp;

// This player's play-together settings on the StrmQt host, for Settings:
// whether it counts, its sound offset per output route and when that was
// calibrated, and the format of the host's own sound. While a stream runs it
// goes through the stream's PlayTogether; otherwise it asks and tells the
// host itself, with the pairing's pinned certificate and token. Every call
// blocks on the network: not for the GUI thread. Offline (nothing paired, or
// the host does not answer) is online() false; a StrmQt from before the
// settings endpoint (404) is offline too, and olderHost(): this player's own
// offset is the one used. A port of Android's HostSettings (58811a9d),
// without passthrough, and of the logic of its HostSettingsRows.
class HostSettings
{
public:
    // What the PC chooses from: the host's own families. Dolby needs an
    // output that passes it through, which the PC does not offer.
    static const QStringList kFormats;

    // What the app learns after a HostSettings is made, set on its thread and
    // read on the settings thread: the route the last stream played to, and
    // the stream running now (held weakly: its end frees it).
    class Live
    {
    public:
        void setRoute(const QString& route);
        void setTogether(const std::shared_ptr<PlayTogether>& together);
        QString route() const;
        std::shared_ptr<PlayTogether> together() const;

    private:
        mutable std::mutex m_Lock;
        QString m_Route = QStringLiteral("other");
        std::weak_ptr<PlayTogether> m_Together;
    };
    // One that reads `live` each time it is asked.
    static std::unique_ptr<HostSettings> forLive(QString host, int port, QString fingerprint, QString token,
                                                 std::shared_ptr<Live> live);

    // host empty: nothing paired. route: the output a stream would use with
    // none running. together: the running stream's PlayTogether, or null.
    HostSettings(QString host, int port, QString fingerprint, QString token, std::function<QString()> route,
                 std::function<std::shared_ptr<PlayTogether>()> together);
    ~HostSettings();

    HostSettings(const HostSettings&) = delete;
    HostSettings& operator=(const HostSettings&) = delete;

    // Fetches the settings (a running stream's are already known); false when offline.
    bool load();
    bool online() const;
    // The host answered, but does not know this player's settings: older.
    bool olderHost() const;
    bool synced() const;
    // The offset kept for a route, 0 when none.
    int offsetMs(const QString& route) const;
    // When a route's offset was calibrated (ISO 8601), empty when never.
    QString calibratedAt(const QString& route) const;
    // The route Settings edits: the stream's, else the output now.
    QString route() const;
    bool setSynced(bool on);
    bool setOffset(const QString& route, int ms);
    // auto, flac, opus or pcm (or a Dolby one chosen on another player).
    QString format() const;
    // The families the host offers now; unset for an older host.
    std::optional<QStringList> formats() const;
    static bool isFormat(const QString& format);
    // Sets the format on the host; a stream running asks for its sound
    // again at once (StrmQtAudio::formatChanged), so the change is heard now.
    bool setFormat(const QString& format);
    // The running stream's sound (StrmQtAudio::status()), empty with none.
    static QString streamStatus();

    // HostSettingsRows' logic.
    // The formats offered: the host's four, and one already chosen beyond them.
    static QStringList formatChoices(const QString& chosen);
    // "calibrated <date>" in the locale's medium date, in zone; empty for a
    // stamp that is not a full ISO 8601 date and time.
    static QString calibratedText(const QString& iso, const QLocale& locale, const QTimeZone& zone);

private:
    bool take(int status, bool unknown, const QByteArray& body);
    PinnedHttp* http();

    const QString m_Host;
    const int m_Port;
    const QString m_Fingerprint;
    const QString m_Token;
    const std::function<QString()> m_Route;
    const std::function<std::shared_ptr<PlayTogether>()> m_Together;
    std::unique_ptr<PinnedHttp> m_Http;

    mutable std::mutex m_Lock;
    std::optional<PlayTogether::Settings> m_Settings;
    bool m_OlderHost = false;
    QString m_Format = QStringLiteral("auto");
    std::optional<QStringList> m_Formats;
};

}
