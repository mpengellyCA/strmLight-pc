#pragma once

// StrmQt fork: the host's own timestamped audio, as it travels to a TV over
// UDP 8340. Ported from StrmQt (EmbyQt) src/remote/AudioPacket.h at cea3716;
// Android's twin is com.limelight.strmqt.AudioPacket (58811a9d).
//
// Wire format (binding on host and TVs; strmqt-protocol
// vectors/audio/packets.json pins it, spec/audio-stream.md describes it):
// a 28-byte big-endian header, then AES-128-GCM ciphertext and a 16-byte tag
// with the header as AAD. A sender never reuses a (kind, seq) under one key
// and salt. The AC-3, E-AC-3 and passthrough payloads are not ported (Phase 3).

#include <QByteArray>
#include <QByteArrayView>
#include <QHash>
#include <QList>
#include <QMap>
#include <QPair>
#include <QtGlobal>

#include <optional>
#include <utility>

namespace StrmQt::audio {

enum class Kind : quint8 { Audio = 1, Hello = 2, Nack = 3, Control = 4 };
enum class Format : quint8 { Pcm16 = 1, Pcm24 = 2, Flac16 = 3, Flac24 = 4, Opus = 5, Ac3 = 6, Eac3 = 7, Iec61937 = 8 };

struct Header
{
    Kind kind = Kind::Audio;
    quint16 flags = 0; // reserved, always 0: a resend is byte-identical to the original
    quint32 session = 0;
    quint32 seq = 0;
    qint64 captureNs = 0; // host CLOCK_MONOTONIC of the block's first sample; 0 on non-audio
    quint16 frames = 0;
    Format format = Format::Pcm16;
    quint8 fragIndex = 0;
    quint8 fragCount = 1;
};

struct SessionKey
{
    QByteArray key; // 16 bytes
    quint32 salt = 0;
};

constexpr int kHeaderBytes = 28;
constexpr int kTagBytes = 16;
constexpr int kMaxDatagram = 1200;
constexpr int kMaxPlain = kMaxDatagram - kHeaderBytes - kTagBytes; // 1156
constexpr int kMaxFragments = 15;
constexpr int kMaxNackPairs = 64;
constexpr quint16 kAllFragments = 0x7fff; // a NACK mask: none of the block came

// One datagram. Empty on a bad key, non-zero flags, bad fragment fields (a
// non-audio kind must be fragment 0 of 1), a payload over kMaxPlain, or an EVP failure.
QByteArray seal(const Header &, QByteArrayView plain, const SessionKey &);
// For tests: seals any 28 header bytes as they are, with the nonce their kind,
// fragment and seq bytes give. Lets a test forge a header seal() refuses.
QByteArray sealRaw(QByteArrayView header, QByteArrayView plain, const SessionKey &);
// nullopt on anything wrong: magic, version, flags, kind, fragment fields, length, tag.
// Non-audio kinds must carry frag 0x01. Any `format` byte is returned as is: the caller
// must reject formats it does not know.
std::optional<std::pair<Header, QByteArray>> open(QByteArrayView datagram, const SessionKey &);
// The fewest fragments that fit, the first size % n one byte longer; empty if
// more than kMaxFragments are needed.
QList<QByteArray> sealBlock(Header, QByteArrayView payload, const SessionKey &);

class Reassembler
{
public:
    // The joined payload once every fragment of `h.seq` is in; a duplicate, a
    // count that differs from the block's first, or a finished block gives nullopt.
    std::optional<QByteArray> add(const Header &h, QByteArray part);
    // Bitmask of fragment indexes still missing; 0 if unknown or complete.
    quint16 missing(quint32 seq) const;
    // Drops the state of every seq below `belowSeq` (a plain unsigned compare,
    // as the host and Android do).
    void forget(quint32 belowSeq);

    static constexpr int kMaxInProgress = 64;

private:
    struct Block
    {
        quint8 count = 0;
        bool done = false;
        QMap<quint8, QByteArray> parts;
    };
    QHash<quint32, Block> m_blocks;
    QList<quint32> m_order; // insertion order, oldest first
};

// (seq, missing-fragment mask) pairs, 6 bytes each; truncated to kMaxNackPairs.
QByteArray nackPayload(const QList<QPair<quint32, quint16>> &);
// Ignores a trailing partial pair; at most kMaxNackPairs.
QList<QPair<quint32, quint16>> parseNack(QByteArrayView);

} // namespace StrmQt::audio
