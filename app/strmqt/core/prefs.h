#pragma once

#include "discovery.h"

#include <QSettings>
#include <QString>

#include <memory>

namespace StrmQt {

// The fork's settings and what pairing stores, in StrmLight's own QSettings
// file (beside Moonlight's settings, under "strmqt/"). The file holds the
// Web Remote token, so it is kept readable by its owner only (as
// Moonlight's own client key in the same file is a secret too).
// A port of StrmQtPrefs.java in StrmLight for Android.
class Prefs
{
public:
    static constexpr int kMaxSoundOffsetMs = 500;
    static constexpr int kMinSoundOffsetMs = -50;
    static constexpr const char* kDefaultAppName = "StrmQt";

    // The application's settings, or `settings` (tests); not owned.
    explicit Prefs(QSettings* settings = nullptr);
    ~Prefs();

    bool connectOnLaunch() const;
    void setConnectOnLaunch(bool on);

    // Start StrmLight with the desktop session (an XDG autostart entry).
    bool startWithSession() const;
    void setStartWithSession(bool on);

    // How much earlier this screen plays its sound when playing together,
    // in ms, set by ear: the delay after the audio device that the system
    // does not see (a receiver or soundbar), or, negative, how much less
    // there is than reported.
    int soundOffsetMs() const;
    void setSoundOffsetMs(int ms);
    // The output route the last stream played to (hdmi, bt, speaker, other):
    // the one Settings edits on the host with no stream running.
    QString lastRoute() const;
    void setLastRoute(const QString& route);

    // The Sunshine host the app connects to by itself; empty until one is chosen.
    QString computerUuid() const;
    QString computerName() const;
    void setComputer(const QString& uuid, const QString& name);

    QString appName() const;

    QString remoteHost() const;
    int remotePort() const;
    // The base port of the StrmQt host's Sunshine.
    int sunshinePort() const;
    QString hostName() const;
    // Where the StrmQt host is. A token stays: it is sent only over the
    // certificate it was paired over.
    void setHost(const QString& host, const QString& name, int remotePort, int sunshinePort);

    // The stored host as discovery would describe it; a null host when none is stored.
    DiscoveredHost storedHost() const;

    // The token pairing gave; empty when there is none.
    QString token() const;
    QString certFingerprint() const;
    bool remotePaired() const;
    // StrmQt's address is known, but this device is not paired: it was removed in StrmQt.
    bool remoteNeedsPairing() const;
    // `token` is empty when StrmQt asks for no pairing.
    void setRemotePairing(const QString& host, int port, const QString& token, const QString& certFingerprint);

    // The certificate StrmQt vouches for as its Sunshine's; empty when none is stored.
    QString sunshineFingerprint() const;
    void setSunshineFingerprint(const QString& fingerprint);

    // Forgets the token, so the device pairs again. The address and certificate stay.
    void forgetToken();

    // Forgets everything pairing stored (another StrmQt is being paired).
    void forgetPairing();

    // Whether StrmQt sets the stream's picture and sound: its last answer to
    // GET /api/strmlight/host carried them.
    bool streamFromStrmQt() const;
    void setStreamFromStrmQt(bool fromStrmQt);

    // The UDP port of the StrmQt host's clock; 0 when it gave none.
    int timePort() const;
    void setTimePort(int port);

    QSettings& settings() { return *m_Settings; }

private:
    void secure();

    std::unique_ptr<QSettings> m_Owned;
    QSettings* m_Settings;
};

}
