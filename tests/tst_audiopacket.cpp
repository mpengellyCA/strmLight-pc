// The host audio stream's datagrams (UDP 8340), ported from Android
// AudioPacketTest (58811a9d) against the shared vector audio/packets.json.
// Formats 6-8 (AC-3, E-AC-3, passthrough) are out of scope on PC.
#include "audiopacket.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTest>

using namespace StrmQt::audio;

namespace {

const SessionKey K{QByteArray::fromHex("000102030405060708090a0b0c0d0e0f"), 1398034765u};

QJsonObject vectors()
{
    QFile file(":/vectors/audio/packets.json");
    if (!file.open(QIODevice::ReadOnly)) {
        qFatal("no packets.json");
    }
    return QJsonDocument::fromJson(file.readAll()).object();
}

Header headerOf(const QJsonObject& h)
{
    Header out;
    out.kind = Kind(h.value("kind").toInt());
    out.flags = quint16(h.value("flags").toInt());
    out.session = quint32(h.value("sessionId").toDouble());
    out.seq = quint32(h.value("seq").toDouble());
    out.captureNs = qint64(h.value("captureNs").toDouble());
    out.frames = quint16(h.value("frames").toInt());
    out.format = Format(h.value("format").toInt());
    out.fragIndex = quint8(h.value("fragIndex").toInt());
    out.fragCount = quint8(h.value("fragCount").toInt());
    return out;
}

Header audioHeader()
{
    Header h;
    h.session = 7;
    h.seq = 1;
    h.captureNs = 5;
    h.frames = 480;
    h.format = Format::Pcm16;
    return h;
}

// A datagram with a valid tag over any header bytes, built from a sealed one by
// rewriting the header and sealing again with OpenSSL through seal()'s own
// nonce rule: seal() refuses bad headers, so this forges by hand.
QByteArray forge(quint8 version, quint8 kind, quint16 flags, quint8 frag);

} // namespace

class AudioPacketTest : public QObject
{
    Q_OBJECT

private slots:
    void matchesTheVectors()
    {
        const QJsonObject v = vectors();
        const SessionKey key{QByteArray::fromHex(v.value("key").toString().toLatin1()),
                             quint32(v.value("salt").toDouble())};
        QCOMPARE(key.key, K.key);
        QCOMPARE(key.salt, K.salt);
        int checked = 0;
        for (const QJsonValue& c : v.value("cases").toArray()) {
            const QJsonObject o = c.toObject();
            const Header h = headerOf(o.value("header").toObject());
            if (int(h.format) >= 6 && h.kind == Kind::Audio) {
                continue; // AC-3, E-AC-3 and passthrough: Phase 3
            }
            const QByteArray plain = QByteArray::fromHex(o.value("plainHex").toString().toLatin1());
            QList<QByteArray> expected;
            for (const QJsonValue& d : o.value("datagramsHex").toArray()) {
                expected.append(QByteArray::fromHex(d.toString().toLatin1()));
            }
            const QList<QByteArray> sealed =
                h.kind == Kind::Audio ? sealBlock(h, plain, key) : QList<QByteArray>{seal(h, plain, key)};
            QCOMPARE(sealed.size(), expected.size());
            QByteArray joined;
            for (int j = 0; j < expected.size(); j++) {
                QCOMPARE(sealed[j].toHex(), expected[j].toHex());
                const auto opened = open(expected[j], key);
                QVERIFY2(opened, qPrintable(o.value("name").toString()));
                const Header& g = opened->first;
                QCOMPARE(g.kind, h.kind);
                QCOMPARE(g.flags, h.flags);
                QCOMPARE(g.session, h.session);
                QCOMPARE(g.seq, h.seq);
                QCOMPARE(g.captureNs, h.captureNs);
                QCOMPARE(g.frames, h.frames);
                QCOMPARE(g.format, h.format);
                QCOMPARE(int(g.fragIndex), j);
                QCOMPARE(int(g.fragCount), int(expected.size()));
                joined += opened->second;
            }
            QCOMPARE(joined.toHex(), plain.toHex());
            checked++;
        }
        QCOMPARE(checked, 5); // of the vector's 7: the AC-3 and IEC 61937 cases are out of scope
    }

    void aTamperedPacketIsRejected()
    {
        const QByteArray good = seal(audioHeader(), QByteArray("\x01\x02\x03\x04", 4), K);
        QVERIFY(!good.isEmpty());
        QVERIFY(open(good, K));
        for (int at : {0, 4, 6, 12, 27, 28, int(good.size()) - 1}) {
            QByteArray bad = good;
            bad[at] = char(bad[at] ^ 1);
            QVERIFY2(!open(bad, K), qPrintable(QString::number(at)));
        }
        QVERIFY(!open(good.left(good.size() - 1), K));
        QVERIFY(!open(good.left(10), K));
        QVERIFY(!open(QByteArray(1300, 0), K));
        QVERIFY(!open(good, SessionKey{QByteArray(16, 0), K.salt}));
        QVERIFY(!open(good, SessionKey{K.key, K.salt + 1}));
    }

    void flagsAndNonAudioFragmentsAreRefused()
    {
        Header flagged = audioHeader();
        flagged.flags = 1;
        QVERIFY(seal(flagged, QByteArray("x"), K).isEmpty());
        Header hello;
        hello.kind = Kind::Hello;
        hello.fragCount = 2;
        QVERIFY(seal(hello, QByteArray("x"), K).isEmpty());
        QVERIFY(seal(audioHeader(), QByteArray(1157, 'a'), K).isEmpty());
        QVERIFY(!seal(audioHeader(), QByteArray(1156, 'a'), K).isEmpty());
        QCOMPARE(seal(audioHeader(), QByteArray(1156, 'a'), K).size(), kMaxDatagram);
    }

    void openRejectsBadHeadersEvenWithAValidTag()
    {
        QVERIFY(open(forge(1, 1, 0, 0x01), K));
        QVERIFY(open(forge(1, 2, 0, 0x01), K));
        QVERIFY(open(forge(1, 1, 0, 0x23), K));
        QVERIFY(!open(forge(2, 1, 0, 0x01), K));
        QVERIFY(!open(forge(0, 1, 0, 0x01), K));
        QVERIFY(!open(forge(1, 0, 0, 0x01), K));
        QVERIFY(!open(forge(1, 5, 0, 0x01), K));
        QVERIFY(!open(forge(1, 1, 1, 0x01), K));
        QVERIFY(!open(forge(1, 1, 0x8000, 0x01), K));
        QVERIFY(!open(forge(1, 1, 0, 0x00), K));
        QVERIFY(!open(forge(1, 1, 0, 0x32), K));
        QVERIFY(!open(forge(1, 2, 0, 0x02), K));
        QVERIFY(!open(forge(1, 3, 0, 0x12), K));
        QVERIFY(!open(forge(1, 4, 0, 0x11), K));
        QVERIFY(!open(forge(1, 2, 0, 0x00), K));
    }

    void fragmentsReassembleInAnyOrder()
    {
        Reassembler r;
        auto part = [](quint32 seq, int index, int count) {
            Header h;
            h.seq = seq;
            h.fragIndex = quint8(index);
            h.fragCount = quint8(count);
            return h;
        };
        const QByteArray a("\x01\x02", 2), b("\x03", 1), c("\x04\x05\x06", 3);
        QVERIFY(!r.add(part(9, 2, 3), c));
        QCOMPARE(r.missing(9), quint16(0b011));
        QVERIFY(!r.add(part(9, 2, 3), c));
        QVERIFY(!r.add(part(9, 0, 2), a));
        QCOMPARE(r.missing(9), quint16(0b011));
        QVERIFY(!r.add(part(9, 0, 3), a));
        QCOMPARE(r.missing(9), quint16(0b010));
        const auto whole = r.add(part(9, 1, 3), b);
        QVERIFY(whole);
        QCOMPARE(whole->toHex(), QByteArray("010203040506"));
        QCOMPARE(r.missing(9), quint16(0));
        QVERIFY(!r.add(part(9, 1, 3), b));
        QCOMPARE(r.missing(12345), quint16(0));

        Reassembler w;
        QVERIFY(!w.add(part(0xFFFFFFF0u, 0, 2), a));
        QVERIFY(!w.add(part(5, 0, 2), a));
        QVERIFY(!w.add(part(0xFFFFFFFAu, 0, 2), a));
        w.forget(0xFFFFFFF8u);
        QCOMPARE(w.missing(0xFFFFFFF0u), quint16(0));
        QCOMPARE(w.missing(5), quint16(0));
        QCOMPARE(w.missing(0xFFFFFFFAu), quint16(0b10));

        Reassembler bound;
        for (quint32 seq = 100; seq <= 164; seq++) {
            QVERIFY(!bound.add(part(seq, 0, 2), a));
        }
        QCOMPARE(bound.missing(100), quint16(0));
        QCOMPARE(bound.missing(101), quint16(0b10));
        QCOMPARE(bound.missing(164), quint16(0b10));
    }

    void nackRoundTrips()
    {
        const QByteArray two = nackPayload({{0xFFFFFFFEu, 0x8001}, {3, 0x0006}});
        QCOMPARE(two.size(), 12);
        QCOMPARE(two.left(6).toHex(), QByteArray("fffffffe8001"));
        const auto back = parseNack(two);
        QCOMPARE(back.size(), 2);
        QCOMPARE(back[0].first, 0xFFFFFFFEu);
        QCOMPARE(back[0].second, quint16(0x8001));
        QCOMPARE(back[1].first, 3u);
        QCOMPARE(back[1].second, quint16(0x0006));
        QCOMPARE(parseNack(two.left(8)).size(), 1);
        QList<QPair<quint32, quint16>> many;
        for (int i = 0; i < 70; i++) {
            many.append({quint32(i), 1});
        }
        QCOMPARE(nackPayload(many).size(), 384);
        QCOMPARE(parseNack(QByteArray(420, 0)).size(), 64);
    }
};

namespace {

QByteArray forge(quint8 version, quint8 kind, quint16 flags, quint8 frag)
{
    // The header as given, sealed with the nonce seal() would use for it.
    QByteArray header(kHeaderBytes, 0);
    header.replace(0, 4, "STQA");
    header[4] = char(version);
    header[5] = char(kind);
    header[6] = char(flags >> 8);
    header[7] = char(flags & 0xff);
    header[11] = 7;  // session 7
    header[15] = 77; // seq 77
    header[26] = 1;
    header[27] = char(frag);
    return sealRaw(header, QByteArray("\x01\x02\x03", 3), K);
}

} // namespace

int runAudioPacketTests(int argc, char** argv)
{
    AudioPacketTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_audiopacket.moc"
