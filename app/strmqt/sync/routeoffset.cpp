#include "routeoffset.h"

namespace StrmQt {

RouteOffset::RouteOffset(std::function<int(const QString&)> offsetMsFor)
    : m_OffsetMsFor(std::move(offsetMsFor))
{
}

QString RouteOffset::routeOf(const QString& bus, const QString& formFactor, const QString& nodeName)
{
    if (bus.compare(QLatin1String("bluetooth"), Qt::CaseInsensitive) == 0) {
        return QStringLiteral("bt");
    }
    QString node = nodeName.toLower();
    if (node.contains(QLatin1String("hdmi")) || node.contains(QLatin1String("displayport"))
            || formFactor.compare(QLatin1String("tv"), Qt::CaseInsensitive) == 0) {
        return QStringLiteral("hdmi");
    }
    if (formFactor.compare(QLatin1String("internal"), Qt::CaseInsensitive) == 0
            || formFactor.compare(QLatin1String("speaker"), Qt::CaseInsensitive) == 0) {
        return QStringLiteral("speaker");
    }
    return QStringLiteral("other");
}

QString RouteOffset::routeAt(qint64 nowNs, const std::function<QString()>& routed)
{
    if (!m_Checked || nowNs - m_CheckedAt >= kRecheckNs) {
        m_Checked = true;
        m_CheckedAt = nowNs;
        m_Route = routed();
    }
    return m_Route;
}

qint64 RouteOffset::offsetNs(const QString& route) const
{
    return qint64(m_OffsetMsFor ? m_OffsetMsFor(route) : 0) * 1'000'000LL;
}

}
