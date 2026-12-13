#pragma once

#include "delaymove.h"
#include "modeswitch.h"
#include "glideplan.h"
#include "serialexecutor.h"
#include "synctunables.h"

#include <QByteArray>
#include <QJsonObject>
#include <QMap>
#include <QMutex>
#include <QString>
#include <QStringList>

#include <atomic>
#include <functional>
#include <memory>
#include <optional>

namespace StrmQt {

class PinnedHttp;

// This player's part in playing together with the other players streaming
// from the same StrmQt host: about once a second it tells the host how late
// it typically is (p50/p95), its route and counters (Report), and is told the
// delay to play behind the host as a scheduled DelayMove, the same for every
// player; hold(0) when it is the only one. Its settings (counts or not, sound
// offset per route) live on the host.
//
// A host from before this answers 404, and is not asked again. A host that
// does not answer keeps the move it gave for kKeepMs, then hold(0): D(t) is
// one function of host time, so the move it gave holds through a short
// silence, where dropping to 0 would jump and leave a gap when the answers
// come back.
//
// Every request goes out on the reporter's own thread, over one pinned
// connection. The getters are safe from any thread.
//
// A port of PlayTogether.java in StrmLight for Android.
class PlayTogether
{
public:
    static constexpr int kReportMs = 1000;
    // How often it reports until it has a picture, so the host draws its
    // screen again soon.
    static constexpr int kNoPictureReportMs = 250;
    static constexpr qint64 kKeepMs = 30'000;

    // What this player reports each time (the v2 report); negative numbers
    // are not measured, except errorMs, which is signed (negative is early)
    // and NaN when not measured.
    struct Report
    {
        double p50Ms = -1;
        double p95Ms = -1;
        double jitterMs = -1;
        QString route;
        double errorMs = 0;
        qint64 late = 0;
        qint64 underruns = 0;
        double asSoonMs = -1;
        bool held = false;
    };

    // This player's settings on the host.
    struct Settings
    {
        bool synced = true;
        QMap<QString, int> offsets;
        bool migrated = false;
        // The sound format on the host: auto, flac, opus, pcm, ac3 or eac3.
        QString format = "auto";
        // The families the host offers now; unset when it says none, as an
        // older host.
        std::optional<QStringList> formats;
        // Whether to pass the film's own track through.
        bool passthrough = false;
        // What the host can pass through now; unset when it says none.
        std::optional<QStringList> passthroughCodecs;
        // When each route's offset was calibrated (ISO 8601).
        QMap<QString, QString> calibratedAt;

        // Tolerant: what makes no sense reads as its default.
        static Settings fromJson(const QJsonObject& json);
    };

    // What this player says about its own sound and picture (report v4
    // `av`). A delay or ease that is not known is NaN; mode is one of asSoon,
    // atD, easing, down.
    struct Av
    {
        QString mode;
        double soundMs = qQNaN();
        double pictureMs = qQNaN();
        double pictureTargetMs = qQNaN();
        double easeMs = qQNaN();
        int offsetMs = 0;
    };
    // How long a player that left D without coming down to its floor still
    // reports its last mode at D (soundMode): two reports.
    static constexpr qint64 kAvAsSoonAfterNs = 2'000'000'000LL;

    // The host's answer to a report.
    struct Answer
    {
        DelayMove move = DelayMove::hold(0);
        // The move in force before move.atHostNs; unset when the answer
        // carried none.
        std::optional<DelayMove> prev;
        // The host's mode switch and the one before it; unset when the
        // answer carried none.
        std::optional<ModeSwitch> mode;
        std::optional<ModeSwitch> prevMode;
        int tvs = 0;
        bool synced = true;
        bool playing = false;
        SyncTunables tunables;
        // Unset when the answer carried none.
        std::optional<Settings> settings;
        // Unset when the answer carried none (an older host, or a player that
        // did not report v4).
        std::optional<PictureTarget> target;
    };

    // `localOffsetMs` is the sound offset set on this device before the host
    // kept it; `clockNs` the local monotonic clock (nowNs). Nothing is sent
    // until start(), or tick() in a test.
    PlayTogether(QString host, int port, QString certFingerprint, QString token, std::function<int()> localOffsetMs,
                 std::function<qint64()> clockNs);
    ~PlayTogether(); // stops

    PlayTogether(const PlayTogether&) = delete;
    PlayTogether& operator=(const PlayTogether&) = delete;

    // Reports every kNoPictureReportMs until setPicture(), then every kReportMs.
    void start();
    // Stops reporting; waits for a request in flight. Nothing is sent afterwards.
    void stop();

    // The host's answer; unset when it is not one (so it is ignored),
    // including a delay over 1500 ms or a move that cannot be read.
    static std::optional<Answer> answer(const QByteArray& body);

    // One report and its answer, on the reporter's thread (waiting for it).
    // False when this host does not know playing together, so there is
    // nothing more to do.
    bool tick();
    // Posts settings and takes the host's new settings as the truth, on the
    // reporter's thread (waiting for it).
    bool postNow(const QByteArray& json);

    // The v4 report (v2 plus `av`) as JSON.
    QByteArray reportJson() const;
    // The `av` object as report v4 writes it: one decimal in the C locale,
    // keys not known left out, an ease that rounds to nothing left out (never
    // -0.0).
    static QByteArray avJson(const Av& av);
    // Report v4's av mode for the sound. At D: "down" while it glides down to
    // its floor, else "easing" while an ease takes it onto the line, else
    // "atD". Off D: "asSoon"; but a player that left D without coming down to
    // its floor (a clock estimate or the sink's time briefly lost) still says
    // lastAtDMode (empty: none, it came down) until it has been off D for
    // kAvAsSoonAfterNs (offDNs), so the host does not end its solo glide on a
    // blip.
    static QString soundMode(bool atD, bool down, bool easing, const QString& lastAtDMode, qint64 offDNs);
    // The sound's side of `av`; an empty mode clears it (the stream stopped).
    // From the audio writer, once a second.
    void setAudioAv(const QString& mode, double soundMs, double easeMs, int offsetMs);
    // The picture's side of `av`: NaN when not playing. From the picture
    // hold, once a second.
    void setPictureAv(double pictureMs, double pictureTargetMs);
    // The target of the host's latest answer; unset when it had none, and
    // once this is stopped.
    std::optional<PictureTarget> target() const;
    // What the picture waits behind capture so it is seen when its sound is
    // heard, while the sound plays as soon as it can: the writer's own delay,
    // only while the host says something plays (in its menus the picture
    // shows at once); 0 then.
    qint64 lipSyncNs() const;
    // The writer's own measured delay, host capture to heard, whether or not
    // the host says something plays (its target says when to use it); 0 for
    // none.
    qint64 ownSoundNs() const;
    // The writer's own delay while it plays as soon as it can; 0 for none.
    void setLipSyncNs(qint64 ns);

    // This player's own path, host to speaker, as the audio renderer measures it.
    void setLatencyMs(double latency);
    // This player's own video path, host to screen; logged only.
    void setVideoLatencyMs(double latency);
    // What the next report says; the scheduler sets it about once a second.
    void setReport(const Report& report);
    // The host says this player counts toward the shared delay.
    bool synced() const;
    // The sound offset for an output route: the host's once it has answered,
    // the local preference until then.
    int offsetMsFor(const QString& route) const;
    // When each route's offset was calibrated, as the host last said.
    QMap<QString, QString> calibratedAt() const;
    // Whether the host has told this player its settings yet.
    bool hasSettings() const;
    // The output route this player last reported; "other" before its first report.
    QString route() const;
    // Switches counting on or off, on the host.
    void setSyncedByUser(bool on);
    // Sets the sound offset for one route, on the host.
    void setOffsetByUser(const QString& route, int ms);
    // How far off its due time the audio plays, for the overlay; positive is late.
    void setErrorNs(qint64 error);
    // This player has decoded its first picture: the host need not draw its
    // screen again for it.
    void setPicture();
    // Whether the host has answered yet, so that a delay of 0 is its.
    bool answered() const;
    // Whether this player is held while it joins; the audio renderer's.
    void setHeld(bool hold);
    bool holding() const;

    // The host's current move; hold(0) when there is none, this player is
    // unsynced, or the host is old.
    DelayMove move() const;
    // The move in force before move()'s atHostNs; unset when there is none.
    std::optional<DelayMove> prevMove() const;
    // The delay the host is moving every player to, in ms.
    int delayMs() const;
    SyncTunables tunables() const;

    // A move the host sent in-band with its own sound, which reaches the
    // player sooner than the next sync answer. Taken only when it is not
    // older than the move held and differs from it; whether it was.
    bool setMoveFromStream(const std::optional<DelayMove>& next, const std::optional<DelayMove>& before);

    // The host's instant/synced switches, read whole; unset when it sent none
    // (an older host, or a group with a player that cannot play them).
    std::optional<ModeSwitch::Pair> modes() const;
    // A mode switch from the host's control or answer. Taken only when it is
    // not older than the one held and differs from it; whether it was.
    bool setModeFromStream(const std::optional<ModeSwitch>& next, const std::optional<ModeSwitch>& before);
    // The host sent a move without a mode: it runs no modes now.
    void clearModes();
    // The host's modes for the picture: modes() while the audio writer plays
    // the host's own sound (the switches are that sound's), none otherwise,
    // so the picture keeps to the sound it is heard with. The writer sets it.
    std::optional<ModeSwitch::Pair> pictureModes() const;
    void setModesApply(bool apply) { m_ModesApply = apply; }
    // Whether this player's sound passes through on an output of its own, so
    // the PCM writer's plan is not what is heard (the picture does not jump
    // on it). The PC has no passthrough yet: its writer only clears it.
    bool soundPassing() const { return m_SoundPassing.load(); }
    void setSoundPassing(bool passing) { m_SoundPassing = passing; }

    // The plan the audio writer follows, for the picture to follow too.
    std::shared_ptr<const GlidePlan> plan() const;
    void setPlan(std::shared_ptr<const GlidePlan> plan);
    // A writer that stopped clears its plan `mine`, only while it is still
    // the one set.
    void clearPlan(const std::shared_ptr<const GlidePlan>& mine);

    // One line for the performance overlay.
    QString describe() const;

private:
    bool tickHere();
    bool postHere(const QByteArray& json);
    void migrateOnce(const Settings& settings);
    void postLater(const QByteArray& json);
    void scheduleNext();
    QString currentRoute() const; // with m_Lock held
    bool onReporter(const std::function<bool()>& work);

    const QString m_Token;
    const std::function<int()> m_LocalOffsetMs;
    const std::function<qint64()> m_ClockNs;

    SerialExecutor m_Executor;
    // Created here, used and destroyed on the executor's thread only.
    std::unique_ptr<PinnedHttp> m_Http;
    std::atomic<bool> m_Stopped{false};
    std::atomic<bool> m_Started{false};

    mutable QMutex m_Lock;
    double m_LatencyMs = -1;
    double m_VideoLatencyMs = -1;
    DelayMove m_Move = DelayMove::hold(0);
    std::optional<DelayMove> m_Prev;
    std::optional<ModeSwitch::Pair> m_Modes;
    // m_Lock held.
    bool takeModeLocked(const std::optional<ModeSwitch>& next, const std::optional<ModeSwitch>& before);
    std::atomic<bool> m_SoundPassing{false};
    std::atomic<bool> m_ModesApply{false};
    std::shared_ptr<const GlidePlan> m_Plan;
    SyncTunables m_Tunables;
    std::optional<Settings> m_Settings;
    std::optional<Report> m_Report;
    int m_Tvs = 0;
    bool m_Synced = true;
    bool m_Playing = false;
    qint64 m_ErrorNs = 0;
    bool m_Held = false;
    bool m_Picture = false;
    bool m_MigrationSent = false;
    qint64 m_AnsweredAtNs = 0;
    std::optional<PictureTarget> m_Target;
    // What the sound and the picture say of themselves (report v4 av); the
    // audio writer and the picture hold publish about once a second.
    QString m_AvMode;
    double m_AvSoundMs = qQNaN();
    double m_AvEaseMs = qQNaN();
    int m_AvOffsetMs = 0;
    double m_AvPictureMs = qQNaN();
    double m_AvPictureTargetMs = qQNaN();
    std::atomic<qint64> m_LipSyncNs{0};
};

}
