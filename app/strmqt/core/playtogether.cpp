#include "playtogether.h"
#include "json.h"
#include "pinnedhttp.h"
#include "strmqtclient.h"

#include <QDebug>
#include <QJsonArray>
#include <QJsonValue>

#include <chrono>
#include <algorithm>
#include <cmath>
#include <future>

namespace StrmQt {

namespace {

bool isFormat(const QString& f)
{
    return f == "auto" || f == "flac" || f == "opus" || f == "pcm" || f == "ac3" || f == "eac3";
}

bool isCodec(const QString& c)
{
    return c == "ac3" || c == "eac3" || c == "dts" || c == "dtshd" || c == "truehd";
}

std::optional<QStringList> listOf(const QJsonValue& value, bool (*keep)(const QString&))
{
    if (!value.isArray()) {
        return std::nullopt;
    }
    QStringList out;
    for (const QJsonValue& v : value.toArray()) {
        if (v.isString() && keep(v.toString()) && !out.contains(v.toString())) {
            out.append(v.toString());
        }
    }
    return out;
}

// One decimal, never "-0.0" (the protocol's Numbers rule).
QByteArray oneDecimal(double v)
{
    QByteArray s = QByteArray::number(v, 'f', 1);
    return s == "-0.0" ? QByteArray("0.0") : s;
}

// A non-negative measurement, one decimal; left out when it is not one.
void number(QByteArray& b, const char* key, double v)
{
    if (v >= 0 && std::isfinite(v)) {
        b += QByteArray(",\"") + key + "\":" + oneDecimal(v);
    }
}

// A signed measurement; left out when it is not one (NaN: not measured).
void signedNumber(QByteArray& b, const char* key, double v)
{
    if (std::isfinite(v)) {
        b += QByteArray(",\"") + key + "\":" + oneDecimal(v);
    }
}

// A move from the host is taken only within the host's own limits.
std::optional<DelayMove> moveOf(const QJsonValue& value)
{
    auto move = DelayMove::fromJson(value.toObject());
    // The host's CLOCK_MONOTONIC is never negative.
    if (!move || move->atHostNs() < 0 || move->fromMs() < 0 || move->toMs() < 0 || move->fromMs() > SyncTunables::kMaxDelayMs
        || move->toMs() > SyncTunables::kMaxDelayMs) {
        return std::nullopt;
    }
    return move;
}

}

PlayTogether::Settings PlayTogether::Settings::fromJson(const QJsonObject& m)
{
    Settings s;
    QJsonObject offsets = m.value("offsets").toObject();
    for (auto it = offsets.constBegin(); it != offsets.constEnd(); ++it) {
        if (it.value().isDouble()) {
            s.offsets.insert(it.key(), int(it.value().toDouble()));
        }
    }
    QJsonValue f = m.value("format");
    s.format = f.isString() && isFormat(f.toString()) ? f.toString() : "auto";
    s.formats = listOf(m.value("formats"), isFormat);
    s.passthroughCodecs = listOf(m.value("passthroughCodecs"), isCodec);
    // "calibrated": {route: {"at": ISO, ...}}. A route with no readable "at"
    // string has no date.
    QJsonObject calibrated = m.value("calibrated").toObject();
    for (auto it = calibrated.constBegin(); it != calibrated.constEnd(); ++it) {
        QJsonValue at = it.value().toObject().value("at");
        if (at.isString() && !at.toString().isEmpty()) {
            s.calibratedAt.insert(it.key(), at.toString());
        }
    }
    s.synced = m.value("synced") != QJsonValue(false);
    s.migrated = m.value("migrated") == QJsonValue(true);
    s.passthrough = m.value("passthrough") == QJsonValue(true);
    return s;
}

PlayTogether::PlayTogether(QString host, int port, QString certFingerprint, QString token,
                           std::function<int()> localOffsetMs, std::function<qint64()> clockNs)
    : m_Token(std::move(token)),
      m_LocalOffsetMs(std::move(localOffsetMs)),
      m_ClockNs(std::move(clockNs)),
      m_Executor("StrmQt together"),
      m_Http(std::make_unique<PinnedHttp>(host, quint16(port), certFingerprint))
{
    m_AnsweredAtNs = m_ClockNs();
}

PlayTogether::~PlayTogether()
{
    stop();
}

void PlayTogether::start()
{
    if (!m_Started.exchange(true)) {
        scheduleNext();
    }
}

void PlayTogether::scheduleNext()
{
    bool picture;
    {
        QMutexLocker lock(&m_Lock);
        picture = m_Picture;
    }
    m_Executor.schedule(std::chrono::milliseconds(picture ? kReportMs : kNoPictureReportMs), [this]() {
        if (!m_Stopped && tickHere()) {
            scheduleNext();
        }
    });
}

void PlayTogether::stop()
{
    if (m_Stopped.exchange(true)) {
        return;
    }
    // The connection goes on the thread that used it; once that has run,
    // nothing of this object is touched again.
    auto done = std::make_shared<std::promise<void>>();
    std::future<void> finished = done->get_future();
    bool posted = m_Executor.post([this, done]() {
        m_Http.reset();
        done->set_value();
    });
    m_Executor.shutdown();
    if (posted) {
        finished.wait();
    }
}

bool PlayTogether::onReporter(const std::function<bool()>& work)
{
    if (m_Executor.onThread()) {
        return work();
    }
    auto result = std::make_shared<std::promise<bool>>();
    std::future<bool> answer = result->get_future();
    if (m_Stopped || !m_Executor.post([this, work, result]() { result->set_value(!m_Stopped && work()); })) {
        return false;
    }
    return answer.get();
}

bool PlayTogether::tick()
{
    return onReporter([this]() { return tickHere(); });
}

bool PlayTogether::postNow(const QByteArray& json)
{
    return onReporter([this, json]() { return postHere(json); });
}

void PlayTogether::postLater(const QByteArray& json)
{
    m_Executor.post([this, json]() {
        if (!m_Stopped) {
            postHere(json);
        }
    });
}

bool PlayTogether::tickHere()
{
    StrmQtClient::SyncAnswer reply = StrmQtClient::reportSync(*m_Http, m_Token, reportJson());
    if (reply.unknown) {
        qInfo() << "StrmQt together: this host does not know playing together";
        QMutexLocker lock(&m_Lock);
        m_Prev.reset();
        m_Move = DelayMove::hold(0);
        m_Modes.reset();
        m_Target.reset();
        return false;
    }
    std::optional<Answer> a = reply.ok ? answer(reply.body) : std::nullopt;
    std::optional<Settings> settings;
    {
        QMutexLocker lock(&m_Lock);
        if (a) {
            if (a->move.toMs() != m_Move.toMs()) {
                qInfo().noquote() << "StrmQt together:" << a->tvs << "players," << a->move.toMs()
                                  << "ms behind the host"
                                  << (m_VideoLatencyMs >= 0
                                              ? QString("(video %1 ms)").arg(m_VideoLatencyMs, 0, 'f', 0)
                                              : QString());
            }
            // An answer for a player that is switched off carries delayMs 0
            // and no move: that is hold(0).
            m_Prev = a->prev;
            m_Move = a->move;
            // The host puts the mode in every answer while it runs modes:
            // none means it does not.
            if (a->mode) {
                takeModeLocked(a->mode, a->prevMode);
            }
            else {
                m_Modes.reset();
            }
            m_Tvs = a->tvs;
            m_Synced = a->synced;
            m_Playing = a->playing;
            m_Tunables = a->tunables;
            m_Target = a->target;
            m_AnsweredAtNs = m_ClockNs();
            if (a->settings) {
                m_Settings = a->settings;
                settings = a->settings;
            }
        } else if (m_ClockNs() - m_AnsweredAtNs > kKeepMs * 1'000'000LL) {
            m_Prev.reset();
            m_Move = DelayMove::hold(0);
            m_Modes.reset();
            m_Target.reset();
        }
    }
    if (settings) {
        migrateOnce(*settings);
    }
    return true;
}

bool PlayTogether::postHere(const QByteArray& json)
{
    StrmQtClient::SyncAnswer reply = StrmQtClient::postSettings(*m_Http, m_Token, json);
    QJsonObject object;
    if (!reply.ok || !Json::parseObject(reply.body.trimmed(), &object)) {
        return false;
    }
    Settings s = Settings::fromJson(object);
    QMutexLocker lock(&m_Lock);
    m_Settings = s;
    m_Synced = s.synced;
    return true;
}

void PlayTogether::migrateOnce(const Settings& s)
{
    int local = m_LocalOffsetMs();
    QString route;
    {
        QMutexLocker lock(&m_Lock);
        // Wait for the scheduler's first report: only it knows the real route.
        if (s.migrated || m_MigrationSent || local == 0 || !m_Report || m_Report->route.isEmpty()) {
            return;
        }
        route = currentRoute();
    }
    // Only a success counts as sent; a failed POST is tried again on a later tick.
    bool sent = postHere("{\"route\":" + Json::quote(route) + ",\"migrateOffsetMs\":" + QByteArray::number(local) + "}");
    QMutexLocker lock(&m_Lock);
    m_MigrationSent = sent;
}

std::optional<PlayTogether::Answer> PlayTogether::answer(const QByteArray& body)
{
    QJsonObject a;
    if (body.isEmpty() || !Json::parseObject(body.trimmed(), &a)) {
        return std::nullopt;
    }
    QJsonValue delay = a.value("delayMs");
    if (!delay.isDouble() || !(delay.toDouble() >= 0) || delay.toDouble() > SyncTunables::kMaxDelayMs) {
        return std::nullopt;
    }
    Answer answer;
    if (a.value("move").isObject()) {
        // A move that cannot be read, or is beyond the host's limits, is not
        // taken: the move held stays, where a hold would jump D.
        auto move = moveOf(a.value("move"));
        if (!move) {
            return std::nullopt;
        }
        answer.move = *move;
    } else {
        answer.move = DelayMove::hold(int(std::llround(delay.toDouble())));
    }
    if (a.value("prev").isObject()) {
        answer.prev = moveOf(a.value("prev"));
    }
    if (a.value("mode").isObject()) {
        answer.mode = ModeSwitch::fromJson(a.value("mode").toObject());
    }
    if (a.value("prevMode").isObject()) {
        answer.prevMode = ModeSwitch::fromJson(a.value("prevMode").toObject());
    }
    QJsonValue tvs = a.value("tvs");
    answer.tvs = tvs.isDouble() ? int(tvs.toDouble()) : 0;
    answer.synced = a.value("synced") != QJsonValue(false);
    answer.playing = a.value("playing") == QJsonValue(true);
    answer.tunables = SyncTunables::fromJson(a.value("tunables").toObject());
    if (a.value("settings").isObject()) {
        answer.settings = Settings::fromJson(a.value("settings").toObject());
    }
    answer.target = PictureTarget::fromJson(a.value("target"));
    return answer;
}

QByteArray PlayTogether::reportJson() const
{
    QMutexLocker lock(&m_Lock);
    const Report* r = m_Report ? &*m_Report : nullptr;
    QByteArray b = QByteArray("{\"v\":4,\"picture\":") + (m_Picture ? "true" : "false");
    double p50 = r ? r->p50Ms : m_LatencyMs;
    double p95 = r ? r->p95Ms : m_LatencyMs;
    number(b, "p50Ms", p50);
    number(b, "p95Ms", p95);
    // What a StrmQt from before v2 (0.9.x) reads; a newer one ignores it.
    number(b, "latencyMs", p95);
    if (r) {
        number(b, "jitterMs", r->jitterMs);
        signedNumber(b, "errorMs", r->errorMs);
        number(b, "asSoonMs", r->asSoonMs);
        b += ",\"late\":" + QByteArray::number(r->late) + ",\"underruns\":" + QByteArray::number(r->underruns);
    }
    b += ",\"route\":" + Json::quote(currentRoute());
    b += QByteArray(",\"held\":") + ((r ? r->held : m_Held) ? "true" : "false");
    // This player plays the host's instant/synced modes (rc6): the host runs
    // them only while every player in the group says so.
    b += ",\"modes\":1";
    if (!m_AvMode.isEmpty()) {
        Av av;
        av.mode = m_AvMode;
        av.soundMs = m_AvSoundMs;
        av.pictureMs = m_AvPictureMs;
        av.pictureTargetMs = m_AvPictureTargetMs;
        av.easeMs = m_AvEaseMs;
        av.offsetMs = m_AvOffsetMs;
        b += ",\"av\":" + avJson(av);
    }
    return b + "}";
}

QByteArray PlayTogether::avJson(const Av& av)
{
    QByteArray b = "{\"mode\":" + Json::quote(av.mode);
    number(b, "soundMs", av.soundMs);
    number(b, "pictureMs", av.pictureMs);
    number(b, "pictureTargetMs", av.pictureTargetMs);
    if (std::isfinite(av.easeMs)) {
        QByteArray ease = QByteArray::number(av.easeMs, 'f', 1);
        // An ease that rounds to nothing is left out, never written as -0.0.
        if (ease != "0.0" && ease != "-0.0") {
            b += ",\"easeMs\":" + ease;
        }
    }
    b += ",\"offsetMs\":" + QByteArray::number(av.offsetMs);
    return b + "}";
}

QString PlayTogether::soundMode(bool atD, bool down, bool easing, const QString& lastAtDMode, qint64 offDNs)
{
    if (atD) {
        return down ? "down" : easing ? "easing" : "atD";
    }
    return !lastAtDMode.isEmpty() && offDNs < kAvAsSoonAfterNs ? lastAtDMode : QString("asSoon");
}

void PlayTogether::setAudioAv(const QString& mode, double soundMs, double easeMs, int offsetMs)
{
    QMutexLocker lock(&m_Lock);
    m_AvMode = mode;
    m_AvSoundMs = soundMs;
    m_AvEaseMs = easeMs;
    m_AvOffsetMs = offsetMs;
}

void PlayTogether::setPictureAv(double pictureMs, double pictureTargetMs)
{
    QMutexLocker lock(&m_Lock);
    m_AvPictureMs = pictureMs;
    m_AvPictureTargetMs = pictureTargetMs;
}

std::optional<PictureTarget> PlayTogether::target() const
{
    if (m_Stopped) {
        return std::nullopt;
    }
    QMutexLocker lock(&m_Lock);
    return m_Target;
}

qint64 PlayTogether::lipSyncNs() const
{
    QMutexLocker lock(&m_Lock);
    return m_Playing ? m_LipSyncNs.load() : 0;
}

qint64 PlayTogether::ownSoundNs() const
{
    return m_LipSyncNs.load();
}

void PlayTogether::setLipSyncNs(qint64 ns)
{
    m_LipSyncNs = std::max<qint64>(0, ns);
}

QString PlayTogether::currentRoute() const
{
    return m_Report && !m_Report->route.isEmpty() ? m_Report->route : QString("other");
}

void PlayTogether::setLatencyMs(double latency)
{
    QMutexLocker lock(&m_Lock);
    m_LatencyMs = latency;
}

void PlayTogether::setVideoLatencyMs(double latency)
{
    QMutexLocker lock(&m_Lock);
    m_VideoLatencyMs = latency;
}

void PlayTogether::setReport(const Report& report)
{
    QMutexLocker lock(&m_Lock);
    m_Report = report;
}

bool PlayTogether::synced() const
{
    QMutexLocker lock(&m_Lock);
    return m_Synced;
}

int PlayTogether::offsetMsFor(const QString& route) const
{
    {
        QMutexLocker lock(&m_Lock);
        if (m_Settings) {
            return m_Settings->offsets.value(route.isEmpty() ? QString("other") : route, 0);
        }
    }
    return m_LocalOffsetMs();
}

QMap<QString, QString> PlayTogether::calibratedAt() const
{
    QMutexLocker lock(&m_Lock);
    return m_Settings ? m_Settings->calibratedAt : QMap<QString, QString>();
}

bool PlayTogether::hasSettings() const
{
    QMutexLocker lock(&m_Lock);
    return m_Settings.has_value();
}

QString PlayTogether::route() const
{
    QMutexLocker lock(&m_Lock);
    return currentRoute();
}

void PlayTogether::setSyncedByUser(bool on)
{
    {
        QMutexLocker lock(&m_Lock);
        Settings s = m_Settings.value_or(Settings());
        s.synced = on;
        m_Settings = s;
        m_Synced = on;
    }
    postLater(QByteArray("{\"synced\":") + (on ? "true" : "false") + "}");
}

void PlayTogether::setOffsetByUser(const QString& route, int ms)
{
    {
        QMutexLocker lock(&m_Lock);
        Settings s = m_Settings.value_or(Settings());
        s.offsets.insert(route, ms);
        m_Settings = s;
    }
    postLater("{\"route\":" + Json::quote(route) + ",\"offsetMs\":" + QByteArray::number(ms) + "}");
}

void PlayTogether::setErrorNs(qint64 error)
{
    QMutexLocker lock(&m_Lock);
    m_ErrorNs = error;
}

void PlayTogether::setPicture()
{
    QMutexLocker lock(&m_Lock);
    m_Picture = true;
}

bool PlayTogether::answered() const
{
    QMutexLocker lock(&m_Lock);
    return m_Tvs > 0;
}

void PlayTogether::setHeld(bool hold)
{
    QMutexLocker lock(&m_Lock);
    m_Held = hold;
}

bool PlayTogether::holding() const
{
    QMutexLocker lock(&m_Lock);
    return m_Held;
}

DelayMove PlayTogether::move() const
{
    QMutexLocker lock(&m_Lock);
    return m_Move;
}

std::optional<DelayMove> PlayTogether::prevMove() const
{
    QMutexLocker lock(&m_Lock);
    return m_Prev;
}

int PlayTogether::delayMs() const
{
    return move().toMs();
}

SyncTunables PlayTogether::tunables() const
{
    QMutexLocker lock(&m_Lock);
    return m_Tunables;
}

bool PlayTogether::setMoveFromStream(const std::optional<DelayMove>& next, const std::optional<DelayMove>& before)
{
    QMutexLocker lock(&m_Lock);
    if (!next || next->atHostNs() < m_Move.atHostNs() || *next == m_Move) {
        return false;
    }
    m_Prev = before;
    m_Move = *next;
    return true;
}

std::optional<ModeSwitch::Pair> PlayTogether::modes() const
{
    QMutexLocker lock(&m_Lock);
    return m_Modes;
}

bool PlayTogether::takeModeLocked(const std::optional<ModeSwitch>& next, const std::optional<ModeSwitch>& before)
{
    if (!next || (m_Modes && (next->atHostNs < m_Modes->mode.atHostNs || *next == m_Modes->mode))) {
        return false;
    }
    m_Modes = ModeSwitch::Pair{before, *next};
    return true;
}

bool PlayTogether::setModeFromStream(const std::optional<ModeSwitch>& next, const std::optional<ModeSwitch>& before)
{
    QMutexLocker lock(&m_Lock);
    return takeModeLocked(next, before);
}

std::optional<ModeSwitch::Pair> PlayTogether::pictureModes() const
{
    return m_ModesApply.load() ? modes() : std::nullopt;
}

void PlayTogether::clearModes()
{
    QMutexLocker lock(&m_Lock);
    m_Modes.reset();
}

std::shared_ptr<const GlidePlan> PlayTogether::plan() const
{
    QMutexLocker lock(&m_Lock);
    return m_Plan;
}

void PlayTogether::setPlan(std::shared_ptr<const GlidePlan> plan)
{
    QMutexLocker lock(&m_Lock);
    m_Plan = std::move(plan);
}

void PlayTogether::clearPlan(const std::shared_ptr<const GlidePlan>& mine)
{
    QMutexLocker lock(&m_Lock);
    if (mine && m_Plan == mine) {
        m_Plan.reset();
    }
}

QString PlayTogether::describe() const
{
    QMutexLocker lock(&m_Lock);
    int delay = m_Move.toMs();
    if (!m_Synced) {
        return "Together: this player is not counted";
    }
    if (delay <= 0) {
        return m_Tvs > 1 ? "Together: measuring" : "Together: this player alone";
    }
    return QString("Together: %1 players, %2 ms behind the host; this one %3 ms, %4%5 ms off")
            .arg(m_Tvs)
            .arg(delay)
            .arg(m_LatencyMs, 0, 'f', 0)
            .arg(m_ErrorNs >= 0 ? "+" : "")
            .arg(m_ErrorNs / 1e6, 0, 'f', 2);
}

}
