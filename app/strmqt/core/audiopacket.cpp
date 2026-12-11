// StrmQt fork: ported from StrmQt (EmbyQt) src/remote/AudioPacket.cpp at
// cea3716, without the AC-3 and passthrough payloads (Phase 3). The wire
// format is pinned by strmqt-protocol vectors/audio/packets.json.
#include "audiopacket.h"

#include <QtEndian>

#include <openssl/evp.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>

namespace StrmQt::audio {

namespace {

constexpr int kNonceBytes = 12;
constexpr int kKeyBytes = 16;

void put16(char *p, quint16 v) { qToBigEndian(v, reinterpret_cast<uchar *>(p)); }
void put32(char *p, quint32 v) { qToBigEndian(v, reinterpret_cast<uchar *>(p)); }
void put64(char *p, quint64 v) { qToBigEndian(v, reinterpret_cast<uchar *>(p)); }
quint16 get16(const char *p) { return qFromBigEndian<quint16>(reinterpret_cast<const uchar *>(p)); }
quint32 get32(const char *p) { return qFromBigEndian<quint32>(reinterpret_cast<const uchar *>(p)); }
quint64 get64(const char *p) { return qFromBigEndian<quint64>(reinterpret_cast<const uchar *>(p)); }

std::array<uchar, kNonceBytes> nonceFor(quint32 salt, quint8 kind, quint8 fragIndex, quint32 seq)
{
    std::array<uchar, kNonceBytes> n{};
    qToBigEndian(salt, n.data());
    n[4] = kind;
    n[5] = kind == quint8(Kind::Audio) ? fragIndex : quint8(0);
    // n[6], n[7] stay 0
    qToBigEndian(seq, n.data() + 8);
    return n;
}

struct CtxGuard
{
    EVP_CIPHER_CTX *c = EVP_CIPHER_CTX_new();
    ~CtxGuard() { EVP_CIPHER_CTX_free(c); }
};

QByteArray headerBytes(const Header &h)
{
    QByteArray b(kHeaderBytes, 0);
    char *p = b.data();
    std::memcpy(p, "STQA", 4);
    p[4] = 1;
    p[5] = char(h.kind);
    put16(p + 6, 0); // flags are reserved: always 0
    put32(p + 8, h.session);
    put32(p + 12, h.seq);
    put64(p + 16, quint64(h.captureNs));
    put16(p + 24, h.frames);
    p[26] = char(h.format);
    p[27] = char(((h.fragIndex & 0x0f) << 4) | (h.fragCount & 0x0f));
    return b;
}

} // namespace

QByteArray seal(const Header &h, QByteArrayView plain, const SessionKey &k)
{
    if (k.key.size() != kKeyBytes || plain.size() > kMaxDatagram - kHeaderBytes - kTagBytes)
        return {};
    // A non-audio nonce has no fragment byte, so a fragmented non-audio packet would
    // reuse one nonce under different AAD. Refuse it, and any malformed fragment fields.
    if (h.flags != 0 || quint8(h.kind) < 1 || quint8(h.kind) > 4 || h.fragCount < 1 || h.fragCount > kMaxFragments
        || h.fragIndex >= h.fragCount
        || (h.kind != Kind::Audio && (h.fragIndex != 0 || h.fragCount != 1)))
        return {};
    return sealRaw(headerBytes(h), plain, k);
}

QByteArray sealRaw(QByteArrayView head, QByteArrayView plain, const SessionKey &k)
{
    if (head.size() != kHeaderBytes || k.key.size() != kKeyBytes
        || plain.size() > kMaxDatagram - kHeaderBytes - kTagBytes)
        return {};
    const quint8 kind = quint8(head[5]);
    const auto nonce = nonceFor(k.salt, kind, quint8(head[27]) >> 4, get32(head.constData() + 12));

    CtxGuard g;
    if (!g.c)
        return {};
    QByteArray out(kHeaderBytes + int(plain.size()) + kTagBytes, 0);
    std::memcpy(out.data(), head.constData(), kHeaderBytes);
    auto *body = reinterpret_cast<uchar *>(out.data()) + kHeaderBytes;
    int len = 0;
    int total = 0;
    if (EVP_EncryptInit_ex(g.c, EVP_aes_128_gcm(), nullptr, nullptr, nullptr) != 1
        || EVP_CIPHER_CTX_ctrl(g.c, EVP_CTRL_GCM_SET_IVLEN, kNonceBytes, nullptr) != 1
        || EVP_EncryptInit_ex(g.c, nullptr, nullptr, reinterpret_cast<const uchar *>(k.key.constData()),
                              nonce.data()) != 1
        || EVP_EncryptUpdate(g.c, nullptr, &len, reinterpret_cast<const uchar *>(head.constData()), kHeaderBytes) != 1)
        return {};
    if (!plain.isEmpty()) {
        if (EVP_EncryptUpdate(g.c, body, &len, reinterpret_cast<const uchar *>(plain.constData()),
                              int(plain.size())) != 1)
            return {};
        total = len;
    }
    if (EVP_EncryptFinal_ex(g.c, body + total, &len) != 1)
        return {};
    total += len;
    if (total != plain.size()
        || EVP_CIPHER_CTX_ctrl(g.c, EVP_CTRL_GCM_GET_TAG, kTagBytes, body + total) != 1)
        return {};
    return out;
}

std::optional<std::pair<Header, QByteArray>> open(QByteArrayView d, const SessionKey &k)
{
    if (k.key.size() != kKeyBytes || d.size() < kHeaderBytes + kTagBytes || d.size() > kMaxDatagram)
        return std::nullopt;
    const char *p = d.constData();
    if (std::memcmp(p, "STQA", 4) != 0 || quint8(p[4]) != 1)
        return std::nullopt;
    Header h;
    const quint8 kind = quint8(p[5]);
    if (kind < 1 || kind > 4)
        return std::nullopt;
    h.kind = Kind(kind);
    h.flags = get16(p + 6);
    if (h.flags != 0)
        return std::nullopt;
    h.session = get32(p + 8);
    h.seq = get32(p + 12);
    h.captureNs = qint64(get64(p + 16));
    h.frames = get16(p + 24);
    h.format = Format(quint8(p[26]));
    h.fragIndex = quint8(p[27]) >> 4;
    h.fragCount = quint8(p[27]) & 0x0f;
    if (h.fragCount == 0 || h.fragIndex >= h.fragCount)
        return std::nullopt;
    if (h.kind != Kind::Audio && (h.fragIndex != 0 || h.fragCount != 1))
        return std::nullopt;

    const int bodyLen = int(d.size()) - kHeaderBytes - kTagBytes;
    const auto nonce = nonceFor(k.salt, kind, h.fragIndex, h.seq);
    const auto *body = reinterpret_cast<const uchar *>(p) + kHeaderBytes;

    CtxGuard g;
    if (!g.c)
        return std::nullopt;
    QByteArray plain(bodyLen, 0);
    int len = 0;
    int total = 0;
    uchar tag[kTagBytes];
    std::memcpy(tag, body + bodyLen, kTagBytes);
    if (EVP_DecryptInit_ex(g.c, EVP_aes_128_gcm(), nullptr, nullptr, nullptr) != 1
        || EVP_CIPHER_CTX_ctrl(g.c, EVP_CTRL_GCM_SET_IVLEN, kNonceBytes, nullptr) != 1
        || EVP_DecryptInit_ex(g.c, nullptr, nullptr, reinterpret_cast<const uchar *>(k.key.constData()),
                              nonce.data()) != 1
        || EVP_DecryptUpdate(g.c, nullptr, &len, reinterpret_cast<const uchar *>(p), kHeaderBytes) != 1)
        return std::nullopt;
    if (bodyLen > 0) {
        if (EVP_DecryptUpdate(g.c, reinterpret_cast<uchar *>(plain.data()), &len, body, bodyLen) != 1)
            return std::nullopt;
        total = len;
    }
    if (EVP_CIPHER_CTX_ctrl(g.c, EVP_CTRL_GCM_SET_TAG, kTagBytes, tag) != 1
        || EVP_DecryptFinal_ex(g.c, reinterpret_cast<uchar *>(plain.data()) + total, &len) != 1)
        return std::nullopt;
    return std::make_pair(h, plain);
}

QList<QByteArray> sealBlock(Header h, QByteArrayView payload, const SessionKey &k)
{
    constexpr int per = kMaxDatagram - kHeaderBytes - kTagBytes;
    const qsizetype size = payload.size();
    const int n = size == 0 ? 1 : int((size + per - 1) / per);
    if (n > kMaxFragments || (h.kind != Kind::Audio && n != 1))
        return {};
    const qsizetype base = size / n;
    const qsizetype extra = size % n; // the first `extra` fragments carry one byte more
    QList<QByteArray> out;
    qsizetype off = 0;
    for (int i = 0; i < n; ++i) {
        const qsizetype len = base + (i < extra ? 1 : 0);
        h.fragIndex = quint8(i);
        h.fragCount = quint8(n);
        const QByteArray d = seal(h, payload.sliced(off, len), k);
        if (d.isEmpty())
            return {};
        out.append(d);
        off += len;
    }
    return out;
}

std::optional<QByteArray> Reassembler::add(const Header &h, QByteArray part)
{
    if (h.fragCount == 0 || h.fragCount > kMaxFragments || h.fragIndex >= h.fragCount)
        return std::nullopt;
    auto it = m_blocks.find(h.seq);
    if (it == m_blocks.end()) {
        while (m_order.size() >= kMaxInProgress) {
            m_blocks.remove(m_order.takeFirst());
        }
        it = m_blocks.insert(h.seq, Block{});
        it->count = h.fragCount;
        m_order.append(h.seq);
    }
    Block &b = *it;
    if (b.done || b.count != h.fragCount || b.parts.contains(h.fragIndex))
        return std::nullopt;
    b.parts.insert(h.fragIndex, std::move(part));
    if (b.parts.size() < b.count)
        return std::nullopt;
    QByteArray joined;
    for (const QByteArray &p : std::as_const(b.parts))
        joined.append(p);
    b.parts.clear();
    b.done = true; // kept (until forget or eviction) so a replay is not delivered twice
    return joined;
}

quint16 Reassembler::missing(quint32 seq) const
{
    const auto it = m_blocks.constFind(seq);
    if (it == m_blocks.constEnd() || it->done)
        return 0;
    quint16 mask = 0;
    for (quint8 i = 0; i < it->count; ++i)
        if (!it->parts.contains(i))
            mask |= quint16(1u << i);
    return mask;
}

void Reassembler::forget(quint32 belowSeq)
{
    for (auto it = m_order.begin(); it != m_order.end();) {
        if (*it < belowSeq) {
            m_blocks.remove(*it);
            it = m_order.erase(it);
        } else {
            ++it;
        }
    }
}

QByteArray nackPayload(const QList<QPair<quint32, quint16>> &pairs)
{
    QByteArray b;
    const int n = std::min<int>(pairs.size(), kMaxNackPairs);
    b.resize(n * 6);
    for (int i = 0; i < n; ++i) {
        put32(b.data() + i * 6, pairs[i].first);
        put16(b.data() + i * 6 + 4, pairs[i].second);
    }
    return b;
}

QList<QPair<quint32, quint16>> parseNack(QByteArrayView b)
{
    QList<QPair<quint32, quint16>> out;
    const int n = std::min<int>(int(b.size() / 6), kMaxNackPairs);
    for (int i = 0; i < n; ++i)
        out.append({get32(b.constData() + i * 6), get16(b.constData() + i * 6 + 4)});
    return out;
}

} // namespace StrmQt::audio
