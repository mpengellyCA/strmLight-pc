#pragma once

#include "testcert.h"

#include <QByteArray>
#include <QMap>
#include <QSet>
#include <QString>
#include <QStringList>

#include <atomic>
#include <functional>
#include <optional>
#include <memory>
#include <mutex>
#include <thread>

// StrmQt's Web Remote as the client sees it, after src/remote/WebRemoteServer.cpp
// in the StrmQt source (and FakeStrmQt.java in StrmLight for Android): a
// self-signed certificate; StrmLight pairing, where a StrmLight asks with the
// code it shows and is told to wait (202) until someone types a code in,
// then gets a token for the right code or 403 for a wrong one (a typed code
// dies after five misses); 429 while locked out; tokens kept until removed;
// POSTs that must be JSON. StrmQt vouches for its Sunshine: the answer to
// the right code names the Sunshine certificate's fingerprint, and so does
// GET /api/strmlight/host for a paired token, with the stream's picture and
// sound. POST /api/strmlight/sync answers the shared delay (v2: a scripted
// answer), and /api/strmlight/settings keeps this device's settings.
//
// HTTP/1.1 with keep-alive and Content-Length framing only, like the real
// server. Each connection is served on a thread of its own with blocking
// sockets, so the tests need no event loop.
class FakeStrmQt
{
public:
    static constexpr int kMaxCodeMisses = 5;
    static const QSet<QString>& knownActions();
    static const QByteArray kStream;

    using Tokens = std::shared_ptr<std::pair<std::mutex, QSet<QString>>>;

    // `tokens` are the paired devices, kept across a restart by passing the
    // old server's set.
    explicit FakeStrmQt(const TestIdentity& identity, quint16 port = 0, Tokens tokens = Tokens());
    ~FakeStrmQt();

    quint16 port() const { return m_Port; }
    Tokens tokens() const { return m_Tokens; }

    // Someone types a StrmLight's code into StrmQt.
    void typeCode(const QString& code);
    QString typedCode();
    // A token for a device paired some other time.
    QString pairDevice();
    void removeAllTokens();

    // Closes the listener and every open connection, as StrmQt going away does.
    void stop();

    std::atomic<bool> requirePin{true};
    // A StrmQt from before StrmLight pairing: GET /api/auth/pin has no "pairing".
    std::atomic<bool> oldStrmQt{false};
    std::atomic<bool> lockedOut{false};
    std::atomic<int> actionDelayMs{0};
    // A StrmQt from before vouching: GET /api/strmlight/host is 404, and the
    // pairing answer has no fingerprint.
    std::atomic<bool> noVouching{false};
    std::atomic<bool> hostRefusesTokens{false};
    // A StrmQt from before playing together: POST /api/strmlight/sync is 404.
    std::atomic<bool> noSync{false};
    std::atomic<int> syncDelayMs{120};
    // The sync answer is a 500 (the host is there but not answering well).
    std::atomic<bool> syncFails{false};
    // A StrmQt from before the settings endpoint: /api/strmlight/settings is 404.
    std::atomic<bool> noSettings{false};
    // POST /api/strmlight/settings is a 500, and changes nothing.
    std::atomic<bool> settingsFails{false};
    // This device's settings on the host, as the settings endpoint keeps them.
    std::atomic<bool> settingsSynced{true};
    std::atomic<bool> settingsMigrated{false};

    std::atomic<int> requests{0};
    std::atomic<int> pairPosts{0};
    std::atomic<int> actionPosts{0};
    std::atomic<int> hostRequests{0};
    std::atomic<int> syncPosts{0};

    void setSunshineFingerprint(const QString& fingerprint);
    void setStream(const QByteArray& stream);
    // What POST /api/strmlight/sync answers; empty answers the delay in
    // syncDelayMs, with two players.
    void setSyncAnswer(const QByteArray& answer);
    // What POST /api/strmlight/audio answers (the subscribe to the host's own
    // sound): `answer` when set, else what the audio host answers; with
    // neither, a 404 (a StrmQt whose sound is off, or that is older).
    void setAudioAnswer(const QByteArray& answer);
    void setAudioHost(std::function<QByteArray()> answerer);
    QStringList audioBodies();

    QStringList actions();
    QStringList pairNames();
    QStringList pairBodies();
    QStringList syncBodies();
    QStringList settingsPosts();
    // This device's format on the host, the families it offers (unset: says
    // none, as an older host), its offsets, and its "calibrated" JSON as sent.
    void setSettingsFormat(const QString& format);
    QString settingsFormat();
    void setSettingsFormats(std::optional<QStringList> formats);
    void setSettingsOffset(const QString& route, int ms);
    void setSettingsCalibrated(const QByteArray& json);

    // StrmQt's TimeService on an ephemeral UDP port of loopback: answers
    // time requests with this machine's clock (nowNs) plus `offsetNs`.
    // Returns the port; 0 when it cannot listen.
    quint16 startTimeService(qint64 offsetNs);
    QByteArray settingsJson();

private:
    struct Request
    {
        QByteArray method;
        QByteArray path;
        QMap<QByteArray, QByteArray> headers;
        QByteArray body;
    };

    void acceptLoop(quint16 wantedPort);
    void serve(qintptr descriptor);
    QPair<int, QByteArray> route(const Request& request);
    QPair<int, QByteArray> authPin(const Request& request);
    QPair<int, QByteArray> host(const Request& request);
    QPair<int, QByteArray> action(const Request& request);
    QPair<int, QByteArray> sync(const Request& request);
    QPair<int, QByteArray> settings(const Request& request);
    QPair<int, QByteArray> audio(const Request& request);
    bool authorized(const Request& request);
    QByteArray vouch();

    TestIdentity m_Identity;
    Tokens m_Tokens;
    std::atomic<bool> m_Stopped{false};
    std::atomic<int> m_Connections{0};
    quint16 m_Port = 0;
    std::thread m_Accept;
    std::thread m_Time;

    std::mutex m_Mutex;
    QString m_TypedCode;
    int m_CodeMisses = 0;
    QString m_SunshineFingerprint;
    QByteArray m_Stream;
    QStringList m_Actions;
    QStringList m_PairNames;
    QStringList m_PairBodies;
    QStringList m_SyncBodies;
    QByteArray m_AudioAnswer;
    std::function<QByteArray()> m_AudioHost;
    QStringList m_AudioBodies;
    QByteArray m_SyncAnswer;
    QStringList m_SettingsPosts;
    QMap<QString, int> m_SettingsOffsets;
    QString m_SettingsFormat = QStringLiteral("auto");
    std::optional<QStringList> m_SettingsFormats;
    QByteArray m_SettingsCalibrated;
};
