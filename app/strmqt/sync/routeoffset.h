#pragma once

#include <QString>
#include <QtGlobal>

#include <functional>

namespace StrmQt {

// The sound offset for where this player's sound goes (its output route), as
// kept on the host per route (PlayTogether::offsetMsFor), read live so a
// change made on the host is the next one used. The route is asked at most
// once a second: a change switches to that route's offset, which the audio
// writer takes in by nudges when it is small and by a jump when it is not.
class RouteOffset
{
public:
    static constexpr qint64 kRecheckNs = 1'000'000'000LL;

    // offsetMsFor gives a route's offset: the host's (PlayTogether), or the
    // one set on this player when there is no Play together.
    explicit RouteOffset(std::function<int(const QString& route)> offsetMsFor);

    // A route name the host keeps offsets by (hdmi, bt, speaker, other), from
    // an audio server's description of the output: its bus ("bluetooth",
    // "pci", "usb"), its form factor ("internal", "speaker", "tv",
    // "headphone"…) and its node name, which names an HDMI or DisplayPort
    // output ("…hdmi-stereo"). Empty strings when nothing is known: other.
    static QString routeOf(const QString& bus, const QString& formFactor, const QString& nodeName);

    // The route now, asking `routed` at most once a second.
    QString routeAt(qint64 nowNs, const std::function<QString()>& routed);
    // The offset (ns) for route, live.
    qint64 offsetNs(const QString& route) const;

private:
    std::function<int(const QString&)> m_OffsetMsFor;
    QString m_Route = QStringLiteral("other");
    qint64 m_CheckedAt = 0;
    bool m_Checked = false;
};

}
