// Calibration chirps: Chirp and ChirpSchedule, ported from Android ChirpTest
// and ChirpScheduleTest (58811a9d) against the shared calibration/chirps.json,
// plus the run that grows spot by spot as StrmQt cea3716 sends it.
#include "chirp.h"
#include "chirpschedule.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTest>

#include <cmath>
#include <limits>

using namespace StrmQt;

namespace {

const QString kAudible = R"({"f0":1500,"f1":15000,"ms":200,"fadeMs":5,"db":-12})";
const QString kQuiet = R"({"f0":17000,"f1":20000,"ms":300,"fadeMs":5,"db":-12})";
constexpr int64_t B = 5'000'000'000'000LL; // a block's capture time, in host ns
constexpr int64_t MS = 1'000'000LL;

struct Case
{
    QString name;
    ChirpSpec spec;
    int rate = 0;
    int64_t blockStartMinusAtNs = 0;
    std::vector<int> frames;
    std::vector<double> values;
};

std::vector<Case> cases()
{
    QFile file(":/vectors/calibration/chirps.json");
    if (!file.open(QIODevice::ReadOnly)) {
        qFatal("no chirps.json");
    }
    std::vector<Case> out;
    for (const QJsonValue& v : QJsonDocument::fromJson(file.readAll()).object().value("cases").toArray()) {
        const QJsonObject c = v.toObject();
        Case k;
        k.name = c.value("name").toString();
        const auto spec = ChirpSpec::fromJson(c.value("spec"));
        if (!spec) {
            qFatal("%s: no spec", qPrintable(k.name));
        }
        k.spec = *spec;
        k.rate = c.value("rate").toInt();
        k.blockStartMinusAtNs = int64_t(c.value("blockStartMinusAtNs").toDouble());
        for (const QJsonValue& check : c.value("checks").toArray()) {
            k.frames.push_back(check.toArray().at(0).toInt());
            k.values.push_back(check.toArray().at(1).toDouble());
        }
        if (k.frames.size() < 100) {
            qFatal("%s: too few checks", qPrintable(k.name));
        }
        out.push_back(k);
    }
    if (out.size() < 5) {
        qFatal("chirps.json: too few cases");
    }
    return out;
}

Case named(const QString& name)
{
    for (const Case& c : cases()) {
        if (c.name == name) {
            return c;
        }
    }
    qFatal("no case %s", qPrintable(name));
}

std::optional<ChirpSpec> spec(const QJsonObject& o)
{
    return ChirpSpec::fromJson(QJsonValue(o));
}

// The control packet's "chirps", parsed as the receiver parses the packet.
QJsonObject chirps(const QString& json)
{
    QJsonParseError error;
    const QJsonDocument d = QJsonDocument::fromJson(QString("{\"chirps\":%1}").arg(json).toUtf8(), &error);
    if (error.error != QJsonParseError::NoError) {
        qFatal("bad test JSON %s", qPrintable(json));
    }
    return d.object().value("chirps").toObject();
}

QString run(int id, const QString& sigs, std::initializer_list<int64_t> atAndSig)
{
    QString at;
    const auto* p = atAndSig.begin();
    for (size_t i = 0; i < atAndSig.size(); i += 2) {
        at += QString("%1[\"%2\",%3]").arg(i == 0 ? "" : ",").arg(p[i]).arg(p[i + 1]);
    }
    return QString("{\"run\":%1,\"sigs\":[%2],\"at\":[%3]}").arg(id).arg(sigs, at);
}

int firstNonZeroFrame(const std::vector<int32_t>& pcm, int channels, int channel)
{
    for (size_t j = 0; j * size_t(channels) < pcm.size(); j++) {
        if (pcm[j * size_t(channels) + size_t(channel)] != 0) {
            return int(j);
        }
    }
    return -1;
}

int mix(ChirpSchedule& s, int64_t at, std::vector<int32_t>& pcm, int frames, int rate, int channels)
{
    return s.mix(at, pcm.data(), int(pcm.size()), frames, rate, channels);
}

bool allZero(const std::vector<int32_t>& pcm)
{
    return std::all_of(pcm.begin(), pcm.end(), [](int32_t v) { return v == 0; });
}

} // namespace

class ChirpTest : public QObject
{
    Q_OBJECT

private slots:
    // --- Chirp ---

    void matchesTheHostVectors()
    {
        int checked = 0;
        for (const Case& c : cases()) {
            for (size_t i = 0; i < c.frames.size(); i++) {
                const double t = double(c.blockStartMinusAtNs) / 1e9 + double(c.frames[i]) / c.rate;
                const double got = chirpAt(c.spec, t);
                QVERIFY2(std::abs(got - c.values[i]) <= 1e-9,
                         qPrintable(QString("%1 frame %2: %3 vs %4").arg(c.name).arg(c.frames[i]).arg(got).arg(c.values[i])));
                checked++;
            }
        }
        QVERIFY(checked >= 1000);
    }

    void isSilentOutsideItsLength()
    {
        const ChirpSpec s = named("audible-48000").spec;
        QCOMPARE(chirpAt(s, -1e-6), 0.0);
        QCOMPARE(chirpAt(s, 0.2), 0.0);
        QCOMPARE(chirpAt(s, 5.0), 0.0);
        QCOMPARE(chirpAt(s, std::numeric_limits<double>::quiet_NaN()), 0.0);
        QVERIFY(std::abs(chirpAt(s, 0.1)) <= std::pow(10, -12 / 20.0));
    }

    void aSpecOutsideTheWireRangeIsRefused()
    {
        const auto s = spec({{"f0", 17000}, {"f1", 20000}, {"ms", 300}, {"fadeMs", 5}, {"db", -12}});
        QVERIFY(s);
        QCOMPARE(s->f0, 17000.0);
        QCOMPARE(s->f1, 20000.0);
        QCOMPARE(s->ms, 300);
        QCOMPARE(s->fadeMs, 5);
        QCOMPARE(s->db, -12.0);
        // The edges are in.
        QVERIFY(spec({{"f0", 20}, {"f1", 24000}, {"ms", 20}, {"fadeMs", 10}, {"db", -60}}));
        QVERIFY(spec({{"ms", 2000}, {"fadeMs", 0}, {"db", 0}}));
        // A missing key keeps the host's default (the audible chirp's), as the host reads it.
        const auto d = spec({});
        QVERIFY(d);
        QCOMPARE(d->f0, 1500.0);
        QCOMPARE(d->f1, 15000.0);
        QCOMPARE(d->ms, 200);
        QCOMPARE(d->fadeMs, 5);
        QCOMPARE(d->db, -12.0);
        QVERIFY(!ChirpSpec::fromJson(QJsonValue()));
        QVERIFY(!ChirpSpec::fromJson(QJsonValue(7)));
        QVERIFY(!spec({{"f0", 19}}));
        QVERIFY(!spec({{"f1", 24001}}));
        QVERIFY(!spec({{"f0", 15000}, {"f1", 15000}}));
        QVERIFY(!spec({{"ms", 19}}));
        QVERIFY(!spec({{"ms", 2001}}));
        QVERIFY(!spec({{"ms", 200.5}}));
        QVERIFY(!spec({{"fadeMs", 2.5}}));
        QVERIFY(!spec({{"fadeMs", -1}}));
        QVERIFY(!spec({{"ms", 100}, {"fadeMs", 51}}));
        QVERIFY(!spec({{"db", 0.5}}));
        QVERIFY(!spec({{"db", -60.5}}));
        QVERIFY(!spec({{"f0", "1500"}}));
        QVERIFY(!spec({{"db", QJsonValue()}}));
        QVERIFY(spec({{"shape", "exp"}}));
    }

    // --- ChirpSchedule ---

    void aChirpLandsAtItsCaptureTime()
    {
        const Case c = named("audible-48000-block-starts-3.7ms-before-at");
        QCOMPARE(c.rate, 48000);
        QCOMPARE(c.blockStartMinusAtNs, int64_t(-3'700'000));
        ChirpSchedule s;
        s.control(chirps(run(7, kAudible, {B - c.blockStartMinusAtNs, 0})), B);
        QCOMPARE(s.pending(), 1);
        const int frames = 9800;
        std::vector<int32_t> pcm(frames * 2);
        const int touched = mix(s, B, pcm, frames, 48000, 2);
        // ceil(3.7 ms * 48 kHz) = ceil(177.6)
        QCOMPARE(firstNonZeroFrame(pcm, 2, 0), 178);
        QCOMPARE(firstNonZeroFrame(pcm, 2, 1), 178);
        int nonZero = 0;
        for (int j = 0; j < frames; j++) {
            QCOMPARE(pcm[size_t(2 * j)], pcm[size_t(2 * j + 1)]);
            nonZero += pcm[size_t(2 * j)] != 0;
        }
        QCOMPARE(touched, nonZero);
        for (size_t i = 0; i < c.frames.size(); i++) {
            const int64_t want = int64_t(std::floor(c.values[i] * 2147483648.0 + 0.5));
            const size_t j = size_t(c.frames[i]);
            QVERIFY(std::llabs(pcm[2 * j] - want) <= 1);
            QVERIFY(std::llabs(pcm[2 * j + 1] - want) <= 1);
        }
    }

    void aChirpAcrossTwoBlocksIsContinuous()
    {
        // At 48 kHz, 4800 frames is exactly 100 ms, so the second block's capture time is exact.
        const QJsonObject packet = chirps(run(1, kAudible, {B + 2 * MS, 0}));
        ChirpSchedule one;
        one.control(packet, B);
        std::vector<int32_t> whole(12000 * 2);
        const int touchedWhole = mix(one, B, whole, 12000, 48000, 2);
        ChirpSchedule two;
        two.control(packet, B);
        std::vector<int32_t> first(4800 * 2), second(7200 * 2);
        const int touched = mix(two, B, first, 4800, 48000, 2) + mix(two, B + 100 * MS, second, 7200, 48000, 2);
        std::vector<int32_t> joined = first;
        joined.insert(joined.end(), second.begin(), second.end());
        QVERIFY(joined == whole);
        QCOMPARE(touched, touchedWhole);
        QVERIFY(touched > 9000);
    }

    void lfeIsLeftAlone()
    {
        ChirpSchedule s;
        s.control(chirps(run(1, kAudible, {B, 0})), B);
        const int frames = 9700;
        std::vector<int32_t> pcm(frames * 3, 12345);
        mix(s, B, pcm, frames, 48000, 3);
        int changed0 = 0, changed1 = 0;
        for (size_t j = 0; j < size_t(frames); j++) {
            QCOMPARE(pcm[3 * j + 2], 12345);
            changed0 += pcm[3 * j] != 12345;
            changed1 += pcm[3 * j + 1] != 12345;
        }
        QVERIFY(changed0 > 9000);
        QCOMPARE(changed1, changed0);
    }

    void saturates()
    {
        ChirpSchedule s;
        // Two chirps overlapping by 100 ms, so a frame takes two adds.
        s.control(chirps(run(1, kAudible, {B, 0, B + 100 * MS, 0})), B);
        const int frames = 15000;
        std::vector<int32_t> pcm(frames * 2);
        for (size_t j = 0; j < size_t(frames); j++) {
            pcm[2 * j] = INT32_MAX - 1000;
            pcm[2 * j + 1] = INT32_MIN + 1000;
        }
        mix(s, B, pcm, frames, 48000, 2);
        bool top = false, bottom = false;
        for (size_t j = 0; j < size_t(frames); j++) {
            QVERIFY(pcm[2 * j] > 0);
            QVERIFY(pcm[2 * j + 1] < 0);
            top |= pcm[2 * j] == INT32_MAX;
            bottom |= pcm[2 * j + 1] == INT32_MIN;
        }
        QVERIFY(top);
        QVERIFY(bottom);
    }

    void garbageAndFarTimesAreIgnored()
    {
        ChirpSchedule s;
        s.control(QJsonObject(), B);
        s.control(chirps("{}"), B);
        s.control(chirps(QString(R"({"run":"7","sigs":[%1],"at":[["%2",0]]})").arg(kAudible).arg(B)), B);
        s.control(chirps(QString(R"({"run":7.5,"sigs":[%1],"at":[["%2",0]]})").arg(kAudible).arg(B)), B);
        s.control(chirps(QString(R"({"run":7,"sigs":%1,"at":[["%2",0]]})").arg(kAudible).arg(B)), B);
        s.control(chirps(QString(R"({"run":7,"sigs":[%1],"at":{}})").arg(kAudible)), B);
        s.control(chirps(run(7, R"({"f0":15000,"f1":1500})", {B, 0})), B);
        s.control(chirps(run(7, "7", {B, 0})), B);
        s.control(chirps(run(7, kAudible, {B, 1})), B);
        s.control(chirps(run(7, kAudible, {B, -1})), B);
        s.control(chirps(QString(R"({"run":7,"sigs":[%1],"at":[["%2",0.5],[%2,0],["%2x",0],["",0],["%2"],"x",null,)"
                                 R"(["99999999999999999999",0],[" %2",0]]})")
                             .arg(kAudible)
                             .arg(B)),
                  B);
        s.control(chirps(run(7, kAudible, {B - 2000 * MS - 1, 0, B + 30'000 * MS + 1, 0})), B);
        QCOMPARE(s.pending(), 0);
        std::vector<int32_t> pcm(48000 * 2);
        QCOMPARE(mix(s, B - 2000 * MS, pcm, 48000, 48000, 2), 0);
        QCOMPARE(mix(s, B + 29'500 * MS, pcm, 48000, 48000, 2), 0);
        QVERIFY(allZero(pcm));
        // The edges are in, a good entry beside garbage is kept, and what a later host may add is ignored.
        ChirpSchedule t;
        t.control(chirps(QString(R"({"run":7,"sigs":[%1,{"f0":-1}],"at":[["%2",0],["%3",0],["%4",1],"x",)"
                                 R"(["%5",0,"later"]],"extra":1})")
                             .arg(kAudible)
                             .arg(B - 2000 * MS)
                             .arg(B + 30'000 * MS)
                             .arg(B + 5000 * MS)
                             .arg(B + 9000 * MS)),
                  B);
        QCOMPARE(t.pending(), 3);
    }

    void anUnknownHostClockHoldsEveryTime()
    {
        // Until the host's clock is known there is no window to go by, so every entry is held,
        // and mix prunes it by capture time.
        ChirpSchedule s;
        s.control(chirps(run(7, kAudible, {-5 * MS, 0, B, 0, B + 60'000 * MS, 0})), ChirpSchedule::kUnknownNs);
        QCOMPARE(s.pending(), 3);
        std::vector<int32_t> pcm(480 * 2);
        mix(s, B + 1000 * MS, pcm, 480, 48000, 2);
        QCOMPARE(s.pending(), 1);
    }

    // PC only: capture times at the ends of the 64-bit range, held while the host's clock is
    // unknown, must not overflow (undefined in C++) when a block is mixed near them.
    void captureTimesAtTheEdgesOfTheRangeAreSafe()
    {
        ChirpSchedule s;
        s.control(chirps(run(7, kAudible, {INT64_MAX, 0, INT64_MIN + 1, 0, INT64_MAX - 100 * MS, 0})),
                  ChirpSchedule::kUnknownNs);
        std::vector<int32_t> pcm(480 * 2);
        QCOMPARE(mix(s, INT64_MAX - 1000 * MS, pcm, 480, 48000, 2), 0);
        QCOMPARE(mix(s, B, pcm, 480, 48000, 2), 0);
        QVERIFY(allZero(pcm));
    }

    void aNewRunReplacesAndCancelDrops()
    {
        ChirpSchedule s;
        const QString both = kAudible + "," + kQuiet;
        s.control(chirps(run(7, both, {B, 0, B + 1500 * MS, 1})), B);
        QCOMPARE(s.pending(), 2);
        // The same run again (the host repeats its window every 250 ms): merged by (run, at).
        s.control(chirps(run(7, both, {B + 1500 * MS, 1, B + 3000 * MS, 0})), B + 250 * MS);
        QCOMPARE(s.pending(), 3);
        // Any other run id replaces, a lower one too: the host's ids restart with the host.
        s.control(chirps(run(2, kAudible, {B + 6000 * MS, 0})), B + 500 * MS);
        QCOMPARE(s.pending(), 1);
        std::vector<int32_t> pcm(4000 * 2);
        QCOMPARE(mix(s, B, pcm, 4000, 48000, 2), 0);
        // A cancel names its run: another run's cancel changes nothing.
        s.control(chirps(R"({"run":7,"cancel":true})"), B + 750 * MS);
        QCOMPARE(s.pending(), 1);
        s.control(chirps(R"({"run":2,"cancel":false})"), B + 750 * MS);
        QCOMPARE(s.pending(), 1);
        s.control(chirps(R"({"run":2,"cancel":true})"), B + 1000 * MS);
        QCOMPARE(s.pending(), 0);
        std::vector<int32_t> later(48000 * 2);
        QCOMPARE(mix(s, B + 5900 * MS, later, 48000, 48000, 2), 0);
        // After a cancel, a run is taken again.
        s.control(chirps(run(3, kAudible, {B + 8000 * MS, 0})), B + 1250 * MS);
        QCOMPARE(s.pending(), 1);
    }

    void endedChirpsArePruned()
    {
        ChirpSchedule s;
        const QJsonObject packet = chirps(run(1, kAudible + "," + kQuiet, {B, 0, B + 1500 * MS, 1}));
        s.control(packet, B);
        QCOMPARE(s.pending(), 2);
        std::vector<int32_t> pcm(4800 * 2);
        QVERIFY(mix(s, B, pcm, 4800, 48000, 2) > 0); // [0, 100 ms): the first is half done
        QCOMPARE(s.pending(), 2);
        QVERIFY(mix(s, B + 100 * MS, pcm, 4800, 48000, 2) > 0); // [100, 200 ms): it ends
        QCOMPARE(s.pending(), 1);
        // The host still lists it for a second after its capture time: it is not taken again.
        s.control(packet, B + 250 * MS);
        QCOMPARE(s.pending(), 1);
        // A chirp whose blocks never came is pruned by the first block after it.
        QCOMPARE(mix(s, B + 2000 * MS, pcm, 4800, 48000, 2), 0);
        QCOMPARE(s.pending(), 0);
    }

    void aBandAboveNyquistIsSkipped()
    {
        ChirpSchedule s;
        s.control(chirps(run(1, kQuiet, {B, 0})), B);
        const int frames = 32000; // a second at 32 kHz, past the quiet chirp's 300 ms
        std::vector<int32_t> pcm(frames * 2);
        QCOMPARE(mix(s, B, pcm, frames, 32000, 2), 0);
        QVERIFY(allZero(pcm));
        QCOMPARE(s.pending(), 0);
        // At 48 kHz the same chirp plays.
        s.control(chirps(run(2, kQuiet, {B + 2000 * MS, 0})), B + 1000 * MS);
        std::vector<int32_t> pcm48(48000 * 2);
        QVERIFY(mix(s, B + 2000 * MS, pcm48, 48000, 48000, 2) > 14000);
    }

    // StrmQt cea3716 times one spot at a time, as the phone presses "I'm here", and resends every
    // chirp so far under the same run every 250 ms; its window [now - 1 s, now + 12 s] also drops
    // the chirps already past. Each chirp is heard once, and one a later list leaves out stays.
    void aRunThatGrowsSpotBySpotPlaysEachChirpOnce()
    {
        ChirpSchedule s;
        // Spot 1 pressed at B - 1.5 s: four chirps 1.5 s apart, the first 1.5 s + 0.75 s later.
        std::vector<int64_t> spot1, spot2;
        for (int i = 0; i < 4; i++) {
            spot1.push_back(B + 750 * MS + i * 1500 * MS);
            spot2.push_back(B + 12'000 * MS + i * 1500 * MS);
        }
        auto packet = [&](const std::vector<int64_t>& times, int64_t now) {
            QString at;
            for (int64_t t : times) {
                if (t >= now - 1000 * MS && t <= now + 12'000 * MS) {
                    at += QString("%1[\"%2\",0]").arg(at.isEmpty() ? "" : ",").arg(t);
                }
            }
            return chirps(QString(R"({"run":9,"sigs":[%1],"at":[%2]})").arg(kAudible, at));
        };
        int64_t now = B;
        std::vector<int64_t> all = spot1;
        all.insert(all.end(), spot2.begin(), spot2.end());
        const ChirpSpec audible = *ChirpSpec::fromJson(QJsonDocument::fromJson(kAudible.toUtf8()).object());
        std::vector<int> checked(all.size(), 0);
        std::vector<int32_t> block(480 * 2);
        for (int step = 0; step < 2400; step++, now += 10 * MS) { // 24 s of 10 ms blocks
            if (step % 25 == 0) {
                // The host's control: spot 2 is pressed at B + 10.5 s, so its chirps join the list then.
                std::vector<int64_t> listed = spot1;
                if (now >= B + 10'500 * MS) {
                    listed.insert(listed.end(), spot2.begin(), spot2.end());
                }
                s.control(packet(listed, now), now);
            }
            std::fill(block.begin(), block.end(), 0);
            mix(s, now, block, 480, 48000, 2);
            for (size_t k = 0; k < all.size(); k++) {
                if (all[k] + 200 * MS <= now || all[k] >= now + 10 * MS) {
                    continue;
                }
                // Inside the chirp, every frame is the chirp itself, once: not missing, not doubled.
                for (int j = 0; j < 480; j += 7) {
                    const double t = double(now - all[k]) / 1e9 + j / 48000.0;
                    const int64_t want = int64_t(std::floor(chirpAt(audible, t) * 2147483648.0 + 0.5));
                    QVERIFY2(std::llabs(block[size_t(2 * j)] - want) <= 1,
                             qPrintable(QString("chirp %1 at %2 ms").arg(k).arg(t * 1000)));
                    checked[k]++;
                }
            }
        }
        int heard = 0;
        for (size_t k = 0; k < all.size(); k++) {
            QVERIFY2(checked[k] > 1000, qPrintable(QString("chirp %1 checked %2 times").arg(k).arg(checked[k])));
            heard++;
        }
        QCOMPARE(heard, 8);
        QCOMPARE(s.pending(), 0);
    }
};

int runChirpTests(int argc, char** argv)
{
    ChirpTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_chirp.moc"
