#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>

#include <optional>

namespace StrmQt {

// Tolerant reading of StrmQt's small JSON answers: unknown fields are
// ignored, and a field that is missing or makes no sense reads as the
// fallback, never as an error.
namespace Json {

// The object `data` holds; false when it is not one JSON object.
bool parseObject(const QByteArray& data, QJsonObject* object);

// A whole number, written as a number or as a string of digits.
std::optional<int> integer(const QJsonValue& value);
int integer(const QJsonValue& value, int fallback);

// A port, 1 to 65535.
int port(const QJsonValue& value, int fallback);

// A string, trimmed and lowercase; a whole number as its digits.
QString word(const QJsonValue& value);

// A string for a JSON document, escaped.
QByteArray quote(const QString& text);

}

}
