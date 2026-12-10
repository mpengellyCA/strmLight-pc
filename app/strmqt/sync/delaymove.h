#pragma once

#include <QJsonObject>
#include <QtGlobal>

#include <optional>

namespace StrmQt {

// One scheduled change of the shared Play together delay D, computed exactly
// as StrmQt's DelayMove does (checked against the same vector file), so every
// player hears the same D for the same sound.
//
// hostNs is the host's capture time of a sound sample. r = ratePct/100 is
// the change in playback speed: s = 1 - r while D rises, 1 + r while it
// falls, 1 otherwise. The slope of D over capture time is k = 1/s - 1.
class DelayMove
{
public:
    DelayMove(int fromMs, int toMs, qint64 atHostNs, double ratePct);

    // A D that does not move.
    static DelayMove hold(int ms);

    int fromMs() const { return m_FromMs; }
    int toMs() const { return m_ToMs; }
    qint64 atHostNs() const { return m_AtHostNs; }
    double ratePct() const { return m_RatePct; }

    // atHostNs + |toMs - fromMs| * 1e6 / |k|, to the nearest ns (atHostNs
    // when from == to).
    qint64 endHostNs() const;
    bool gliding(qint64 hostNs) const;
    double speedAt(qint64 hostNs) const;
    // fromMs before atHostNs, a straight line while gliding, toMs from
    // endHostNs on.
    double delayAtMs(qint64 hostNs) const;

    // Tolerant: nothing when fromMs, toMs or atHostNs is missing or garbage.
    // atHostNs is a decimal int64 string, read without passing through a
    // double; a number is taken only when it is an exact integer below 2^53.
    // A missing, negative or NaN ratePct reads as the cap.
    static std::optional<DelayMove> fromJson(const QJsonObject& json);

    bool operator==(const DelayMove& other) const;
    bool operator!=(const DelayMove& other) const { return !(*this == other); }

private:
    double speedOf() const;
    double slopeOf() const;

    int m_FromMs;
    int m_ToMs;
    qint64 m_AtHostNs;
    double m_RatePct;
};

}
