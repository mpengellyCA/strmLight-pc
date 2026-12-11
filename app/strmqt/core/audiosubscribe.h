#pragma once

// StrmQt fork: subscribing to the StrmQt host's own sound (POST
// /api/strmlight/audio, then UDP 8340). What this player can play (Can), the
// request, the answer (a session on the audio stream), whether the answer is
// what was asked for, and the re-asks when the sink cannot play it. A port of
// Android's AudioSubscribe, StrmQtAudio.request/Can and the non-passthrough
// part of OutputCaps (58811a9d); see strmqt-protocol spec/audio-stream.md.
//
// The answer holds the session key: never log it.

#include "audiopacket.h"
#include "strmqtclient.h"

#include <QJsonObject>
#include <QString>

#include <optional>
#include <set>

namespace StrmQt::audio {

// What this player takes from the host: sent as the request's "can".
struct Can
{
    std::set<QString> formats;
    std::set<int> rates;
    int maxChannels = 2;
    // Whether this player mixes the host's calibration chirps (ChirpSchedule).
    bool chirp = true;

    // The PC's: every format AudioDecoder decodes, at the sink's 48 kHz, in stereo, with chirps.
    static Can pc();
    // The same, with at most two channels (the original unchanged).
    Can stereoOnly() const;
    // Formats and rates sorted, then channels, then "chirp":1 when it mixes them.
    QJsonObject toJson() const;
    bool operator==(const Can& o) const
    {
        return formats == o.formats && rates == o.rates && maxChannels == o.maxChannels && chirp == o.chirp;
    }
};

// The request body: {"can":{…},"format":"auto"}. "auto" lets the host's own
// setting for this player decide (sending a family could loop on a 5.1 host).
QByteArray request(const Can& can, const QString& format = QStringLiteral("auto"));

// A session on the host's audio stream, as the subscribe answer gives it.
struct Answer
{
    quint32 session = 0;
    SessionKey key;
    Format format = Format::Pcm16;
    QString formatName;
    int rate = 0;
    int channels = 0;
    int blockFrames = 0;
    quint16 port = 0;
    // The host clock's id; unset when the answer gave none or it was unreadable (not checked).
    std::optional<quint64> clockId;
};

// The answer, tolerantly: nullopt when a field it needs is missing or bad.
// Numbers must be JSON numbers, whole and in range. A compressed or
// passed-through format (6, 7, 8) is parsed only so far as to refuse it with
// asked().
std::optional<Answer> parse(const QJsonObject& answer);
// Whether the session is one this player asked for: PCM, FLAC or Opus at a
// rate it lists, in 10 ms blocks, so the writer's buffers fit.
bool asked(const Answer& answer, const std::optional<Can>& can);
// "FLAC", "Opus", or "PCM": what the status says the sound is.
QString family(const QString& formatName);

// A subscribe's outcome: a session, or why there is none, for the status.
struct Subscribed
{
    std::optional<Answer> answer;
    QString why;
};
Subscribed outcome(const StrmQtClient::SyncAnswer& reply, const Can& can);

// After a sink failed to open with `channels` for the session asked with
// `subscribed`: what to ask for instead (a 2.1 sink that failed asks for
// stereo, once), or nullopt to give up the host's sound.
std::optional<Can> afterFailedSink(const std::optional<Can>& subscribed, int channels);
// Whether the output route changed what this player takes (a route change
// asks again only if it differs and the session no longer fits).
bool differs(const std::optional<Can>& subscribed, const std::optional<Can>& routed);
bool fits(const std::optional<Can>& can, const QString& formatName, int rate, int channels);

}
