#include "chirp.h"

#include <QJsonObject>

#include <cmath>

namespace StrmQt {

namespace {

// The key's number, or fallback when it is absent; NaN when it is not a number in [lo, hi].
double number(const QJsonObject& m, const char* key, double fallback, double lo, double hi)
{
    if (!m.contains(QLatin1String(key))) {
        return fallback;
    }
    const QJsonValue v = m.value(QLatin1String(key));
    if (!v.isDouble()) {
        return std::nan("");
    }
    const double n = v.toDouble();
    return n >= lo && n <= hi ? n : std::nan("");
}

} // namespace

std::optional<ChirpSpec> ChirpSpec::fromJson(const QJsonValue& value)
{
    if (!value.isObject()) {
        return std::nullopt;
    }
    const QJsonObject m = value.toObject();
    const double f0 = number(m, "f0", 1500, 20, 24000);
    const double f1 = number(m, "f1", 15000, 20, 24000);
    const double ms = number(m, "ms", 200, 20, 2000);
    const double fadeMs = number(m, "fadeMs", 5, 0, 2000);
    const double db = number(m, "db", -12, -60, 0);
    if (std::isnan(f0) || std::isnan(f1) || std::isnan(ms) || std::isnan(fadeMs) || std::isnan(db)
        || ms != std::floor(ms) || fadeMs != std::floor(fadeMs) || f0 >= f1 || fadeMs * 2 > ms) {
        return std::nullopt;
    }
    ChirpSpec s;
    s.f0 = f0;
    s.f1 = f1;
    s.ms = int(ms);
    s.fadeMs = int(fadeMs);
    s.db = db;
    return s;
}

double chirpAt(const ChirpSpec& s, double tSec)
{
    const double T = s.ms / 1000.0;
    if (!(tSec >= 0.0 && tSec < T) || !(s.f0 > 0.0) || !(s.f1 > s.f0)) {
        return 0.0;
    }
    const double L = std::log(s.f1 / s.f0);
    const double F = s.fadeMs / 1000.0;
    const double phi = 2.0 * M_PI * s.f0 * T / L * (std::exp(tSec * L / T) - 1.0);
    double w = 1.0;
    if (tSec < F) {
        w = 0.5 * (1.0 - std::cos(M_PI * tSec / F));
    } else if (tSec > T - F) {
        w = 0.5 * (1.0 - std::cos(M_PI * (T - tSec) / F));
    }
    return std::pow(10.0, s.db / 20.0) * w * std::sin(phi);
}

} // namespace StrmQt
