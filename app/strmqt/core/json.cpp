#include "json.h"

#include <QJsonDocument>

#include <cmath>
#include <limits>

namespace StrmQt {
namespace Json {

bool parseObject(const QByteArray& data, QJsonObject* object)
{
    QJsonParseError error;
    QJsonDocument doc = QJsonDocument::fromJson(data.trimmed(), &error);
    if (error.error != QJsonParseError::NoError || !doc.isObject()) {
        return false;
    }
    *object = doc.object();
    return true;
}

std::optional<int> integer(const QJsonValue& value)
{
    if (value.isDouble()) {
        double d = value.toDouble();
        if (std::isfinite(d) && d == std::rint(d) && std::fabs(d) <= std::numeric_limits<int>::max()) {
            return int(d);
        }
        return std::nullopt;
    }
    if (value.isString()) {
        bool ok = false;
        int n = value.toString().trimmed().toInt(&ok);
        if (ok) {
            return n;
        }
    }
    return std::nullopt;
}

int integer(const QJsonValue& value, int fallback)
{
    return integer(value).value_or(fallback);
}

int port(const QJsonValue& value, int fallback)
{
    std::optional<int> n = integer(value);
    return n && *n >= 1 && *n <= 65535 ? *n : fallback;
}

QString word(const QJsonValue& value)
{
    if (value.isString()) {
        return value.toString().trimmed().toLower();
    }
    std::optional<int> n = integer(value);
    return n ? QString::number(*n) : QString();
}

QByteArray quote(const QString& text)
{
    QByteArray out = "\"";
    const QByteArray utf8 = text.toUtf8();
    for (char c : utf8) {
        unsigned char u = static_cast<unsigned char>(c);
        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        }
        else if (u < 0x20) {
            out += QByteArray("\\u00") + QByteArray::number(u, 16).rightJustified(2, '0');
        }
        else {
            out += c;
        }
    }
    out += '"';
    return out;
}

}
}
