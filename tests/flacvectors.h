#pragma once

// The shared FLAC vectors (strmqt-protocol vectors/audio/flac-*.json), read
// for FlacFramesTest and AudioDecoderTest.

#include <QByteArray>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>

#include <cstdint>
#include <vector>

namespace {

struct Block
{
    QString where;
    int bits = 0, channels = 0, rate = 0;
    QByteArray frame;
    std::vector<int32_t> pcm; // interleaved, at the frame's own depth
    int frames() const { return int(pcm.size()) / channels; }
};

inline const char* const kHostVectors[] = {"flac-16-44100-2.json", "flac-16-48000-2.json", "flac-24-48000-3.json",
                              "flac-24-96000-2.json"};

inline std::vector<int32_t> samples(const QByteArray& pcm, int bits)
{
    const int width = (bits + 7) / 8;
    std::vector<int32_t> s(size_t(pcm.size() / width));
    for (size_t i = 0; i < s.size(); i++) {
        uint32_t v = 0;
        for (int b = width - 1; b >= 0; b--) {
            v = (v << 8) | uint8_t(pcm[int(i) * width + b]);
        }
        const int shift = 32 - 8 * width;
        s[i] = int32_t(v << shift) >> shift;
    }
    return s;
}

// The blocks of a vector file. Bits, channels and rate come from each block
// when it has them (flac-extra.json), else from the top of the file.
inline std::vector<Block> blocks(const QString& name)
{
    QFile file(":/vectors/audio/" + name);
    if (!file.open(QIODevice::ReadOnly)) {
        qFatal("no vector %s", qPrintable(name));
    }
    const QJsonObject top = QJsonDocument::fromJson(file.readAll()).object();
    std::vector<Block> out;
    for (const QJsonValue& v : top.value("blocks").toArray()) {
        const QJsonObject o = v.toObject();
        const QJsonObject& from = o.contains("bits") ? o : top;
        Block b;
        b.where = QString("%1 block %2").arg(name).arg(out.size());
        b.bits = from.value("bits").toInt();
        b.channels = from.value("channels").toInt();
        b.rate = from.value("rate").toInt();
        b.frame = QByteArray::fromHex(o.value("frameHex").toString().toLatin1());
        b.pcm = samples(QByteArray::fromHex(o.value("pcmHex").toString().toLatin1()), b.bits);
        if (b.pcm.size() % size_t(b.channels) != 0) {
            qFatal("%s: pcm is not whole frames", qPrintable(b.where));
        }
        out.push_back(b);
    }
    if (out.empty()) {
        qFatal("%s has no blocks", qPrintable(name));
    }
    return out;
}


} // namespace
