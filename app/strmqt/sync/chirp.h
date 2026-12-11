#pragma once

// StrmQt fork: the host's calibration chirp (synced audio stage 5): an
// exponential sweep from f0 to f1 over ms, with raised-cosine fades of
// fadeMs, at db dBFS. One formula, the host's (ChirpSignal.cpp), pinned by
// strmqt-protocol vectors/calibration/chirps.json; all of it in double.
// A port of Android's com.limelight.strmqt.Chirp (58811a9d). Pure.

#include <QJsonValue>

#include <optional>

namespace StrmQt {

// One chirp's signal, as the host's control packet names it in "sigs".
struct ChirpSpec
{
    double f0 = 1500, f1 = 15000;
    int ms = 200, fadeMs = 5;
    double db = -12;

    // Tolerant: nullopt unless an object with 20 <= f0 < f1 <= 24000,
    // 20 <= ms <= 2000, 0 <= fadeMs <= ms / 2, -60 <= db <= 0, ms and fadeMs
    // whole. A missing key keeps the host's default (the audible chirp's), as
    // the host reads it; a present one that is not a number refuses; unknown
    // keys are ignored.
    static std::optional<ChirpSpec> fromJson(const QJsonValue&);
};

// The formula at tSec seconds after the chirp's start; 0 outside [0, T). With
// T = ms/1000, L = ln(f1/f0) and F = fadeMs/1000:
// phi = 2 pi f0 T / L (e^(t L / T) - 1), the window rises over the first F and
// falls over the last F as half a cosine, and x = 10^(db/20) w sin(phi).
double chirpAt(const ChirpSpec&, double tSec);

} // namespace StrmQt
