#pragma once

// The host's audio stream for tests: a UDP socket on 127.0.0.1 that answers
// subscribes (through FakeStrmQt's /api/strmlight/audio), learns the
// player's address from its hellos, queues the hellos and NACKs of the
// session it answered last, and seals blocks and controls as the host does.
// A port of Android's FakeStrmQt.AudioHost (58811a9d), PCM/FLAC/Opus only.

#include "audiopacket.h"

#include <QByteArray>
#include <QJsonObject>
#include <QList>
#include <QString>

#include <netinet/in.h>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <initializer_list>
#include <mutex>
#include <optional>
#include <random>
#include <thread>

class FakeAudioHost
{
public:
    struct Got
    {
        StrmQt::audio::Header header;
        QJsonObject json;                         // a hello's
        QList<QPair<quint32, quint16>> pairs;      // a NACK's
    };

    // The host's audible calibration chirp, as a control's "chirps" lists its signal.
    static const QByteArray kAudibleChirp;

    FakeAudioHost();
    ~FakeAudioHost();

    quint16 port() const { return m_Port; }

    // What the next sessions are answered with.
    void setFormat(const QString& format, int rate, int channels, int blockFrames);
    void setClockId(const QString& clockId);

    // A new session's answer (the subscribe route calls it).
    QByteArray subscribe();
    quint32 session() const;
    StrmQt::audio::SessionKey key() const;

    // The next hello or NACK of the session answered last, waiting up to timeoutMs.
    std::optional<Got> hello(int timeoutMs = 5000);
    std::optional<Got> nack(int timeoutMs = 5000);

    // 16-bit little-endian PCM of one block: sample f of the block is base + f, every channel alike.
    QByteArray pcm16(int base) const;
    // The sealed fragments of one block: count = ceil(size / 1156), each ceil(size / count) bytes.
    QList<QByteArray> seal(quint32 session, qint64 seq, qint64 captureNs, const QByteArray& payload,
                           StrmQt::audio::Format format, const StrmQt::audio::SessionKey& key, int frames) const;
    QList<QByteArray> block(qint64 seq, qint64 captureNs, int base) const;
    QByteArray control(qint64 seq, const QByteArray& json) const;
    // A control's JSON carrying run `run`'s chirps: the audible chirp at each capture time.
    static QByteArray chirps(qint64 run, std::initializer_list<qint64> captureNs);
    static QByteArray cancelChirps(qint64 run);

    // To the player, at the address its latest hello came from.
    void send(const QByteArray& datagram);
    void send(const QList<QByteArray>& datagrams);
    void sendBlock(qint64 seq, qint64 captureNs, int base);

private:
    void receive();
    std::optional<Got> take(std::deque<Got>& queue, int timeoutMs);

    int m_Fd = -1;
    quint16 m_Port = 0;
    std::atomic<bool> m_Stopped{false};
    std::thread m_Thread;

    mutable std::mutex m_Lock;
    std::condition_variable m_Arrived;
    std::deque<Got> m_Hellos;
    std::deque<Got> m_Nacks;
    std::mt19937 m_Random{7};
    QString m_Format = QStringLiteral("pcm16");
    int m_Rate = 48000;
    int m_Channels = 2;
    int m_BlockFrames = 480;
    QString m_ClockId = QStringLiteral("00000000000000ab");
    quint32 m_Session = 41;
    StrmQt::audio::SessionKey m_Key;
    std::optional<sockaddr_in> m_Peer;
};
