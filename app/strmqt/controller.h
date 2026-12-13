#pragma once

#include "core/backoff.h"
#include "core/hostsettings.h"
#include "core/serialexecutor.h"
#include "core/discovery.h"
#include "core/onecodepairing.h"
#include "core/prefs.h"
#include "core/strmqtclient.h"
#include "core/syncsession.h"

#include "backend/nvapp.h"
#include "backend/nvcomputer.h"

#include <QElapsedTimer>
#include <QObject>
#include <QPointer>
#include <QTimer>
#include <QVariantList>

#include <memory>

class MoonlightPairer;
class Session;

// StrmQt fork: StrmLight's front door, exposed to QML as the StrmLight
// singleton (import StrmQt 1.0). It replaces Moonlight's host list and app
// grid: it finds StrmQt, pairs with one code, and connects on launch,
// reconnecting with a growing wait after a dropped stream (LaunchActivity
// and SetupActivity in StrmLight for Android).
//
// Everything here runs on the main thread; the network work runs on worker
// threads and reports back through queued calls.
class StrmLightController : public QObject
{
    Q_OBJECT

    // searching, choose, notFound, code, problem, connected, menu, connecting, streaming
    Q_PROPERTY(QString screen READ screen NOTIFY changed)
    Q_PROPERTY(QString code READ code NOTIFY changed)
    Q_PROPERTY(QString hostName READ hostName NOTIFY changed)
    // [{name, address, showAddress}]
    Q_PROPERTY(QVariantList hosts READ hosts NOTIFY changed)
    // waiting, trouble, done
    Q_PROPERTY(QString pictureStep READ pictureStep NOTIFY changed)
    Q_PROPERTY(QString remoteStep READ remoteStep NOTIFY changed)
    // The one line under the screen's title: trouble, a problem, or the launcher's status.
    Q_PROPERTY(QString message READ message NOTIFY changed)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(bool canConnect READ canConnect NOTIFY changed)
    Q_PROPERTY(bool noStreamingHost READ noStreamingHost NOTIFY changed)

    Q_PROPERTY(bool streamFromStrmQt READ streamFromStrmQt NOTIFY settingsChanged)
    Q_PROPERTY(bool connectOnLaunch READ connectOnLaunch WRITE setConnectOnLaunch NOTIFY settingsChanged)
    Q_PROPERTY(bool startWithSession READ startWithSession WRITE setStartWithSession NOTIFY settingsChanged)
    Q_PROPERTY(int soundOffsetMs READ soundOffsetMs WRITE setSoundOffsetMs NOTIFY settingsChanged)
    Q_PROPERTY(int minSoundOffsetMs READ minSoundOffsetMs CONSTANT)
    Q_PROPERTY(int maxSoundOffsetMs READ maxSoundOffsetMs CONSTANT)
    Q_PROPERTY(QString pairedHost READ pairedHost NOTIFY settingsChanged)
    // This player's settings on the StrmQt host (refreshHostSettings()).
    Q_PROPERTY(bool hostOnline READ hostOnline NOTIFY hostSettingsChanged)
    Q_PROPERTY(bool hostOlder READ hostOlder NOTIFY hostSettingsChanged)
    Q_PROPERTY(bool hostSynced READ hostSynced NOTIFY hostSettingsChanged)
    // hdmi, bt, speaker or other: the route whose offset the host keeps here.
    Q_PROPERTY(QString hostRoute READ hostRoute NOTIFY hostSettingsChanged)
    Q_PROPERTY(int hostOffsetMs READ hostOffsetMs NOTIFY hostSettingsChanged)
    // "calibrated 19 Nov 2026", or empty.
    Q_PROPERTY(QString hostCalibrated READ hostCalibrated NOTIFY hostSettingsChanged)
    Q_PROPERTY(QString hostFormat READ hostFormat NOTIFY hostSettingsChanged)
    Q_PROPERTY(QStringList hostFormatChoices READ hostFormatChoices NOTIFY hostSettingsChanged)
    // What the running stream plays (StrmQtAudio::status), or empty.
    Q_PROPERTY(QString hostSoundStatus READ hostSoundStatus NOTIFY hostSettingsChanged)

public:
    explicit StrmLightController(QObject* parent = nullptr);
    ~StrmLightController() override;

    static StrmLightController* instance();

    QString screen() const { return m_Screen; }
    QString code() const { return m_Code; }
    QString hostName() const { return m_HostName; }
    QVariantList hosts() const;
    QString pictureStep() const;
    QString remoteStep() const;
    QString message() const { return m_Message; }
    bool busy() const;
    bool canConnect() const;
    bool noStreamingHost() const { return m_NoStreamingHost; }

    bool streamFromStrmQt() const;
    bool connectOnLaunch() const;
    void setConnectOnLaunch(bool on);
    bool startWithSession() const;
    void setStartWithSession(bool on);

    bool hostOnline() const { return m_Host.online; }
    bool hostOlder() const { return m_Host.older; }
    bool hostSynced() const { return m_Host.synced; }
    QString hostRoute() const { return m_Host.route; }
    int hostOffsetMs() const { return m_Host.offsetMs; }
    QString hostCalibrated() const { return m_Host.calibrated; }
    QString hostFormat() const { return m_Host.format; }
    QStringList hostFormatChoices() const { return StrmQt::HostSettings::formatChoices(m_Host.format); }
    QString hostSoundStatus() const { return m_Host.status; }
    // Asks the host (on a worker thread); hostSettingsChanged when answered.
    Q_INVOKABLE void refreshHostSettings();
    Q_INVOKABLE void setHostSynced(bool on);
    Q_INVOKABLE void setHostOffsetMs(int ms);
    Q_INVOKABLE void setHostFormat(const QString& format);
    int soundOffsetMs() const;
    void setSoundOffsetMs(int ms);
    int minSoundOffsetMs() const { return StrmQt::Prefs::kMinSoundOffsetMs; }
    int maxSoundOffsetMs() const { return StrmQt::Prefs::kMaxSoundOffsetMs; }
    QString pairedHost() const;

    // Opening the app: the setup, the stream, or the menu.
    Q_INVOKABLE void start();
    // The setup: search for StrmQt (again).
    Q_INVOKABLE void setup();
    Q_INVOKABLE void search();
    Q_INVOKABLE void choose(int index);
    // From the code screen: list the StrmQts found again.
    Q_INVOKABLE void chooseAgain();
    Q_INVOKABLE void newCode();
    Q_INVOKABLE void connectNow();
    // Stops whatever is running and shows the menu.
    Q_INVOKABLE void showMenu();

    // From the stream's segue. `reason`: 0 the user left, 1 the host ended
    // the stream, 2 it failed; `error` is what went wrong, if anything.
    Q_INVOKABLE void streamStarted();
    Q_INVOKABLE void streamEnded(int reason, const QString& error);

    // The remote to StrmQt while a stream runs; null otherwise. Called from
    // the stream's input handling (the main thread, in SDL's loop).
    StrmQt::StrmQtClient* remote() const { return m_Remote.get(); }

signals:
    void changed();
    void settingsChanged();
    void hostSettingsChanged();
    // QML pushes the stream's segue with this session.
    void launchStream(QObject* session, const QString& appName);

private:
    template <class Work, class Done>
    void runAsync(const char* name, Work work, Done done);

    void setScreen(const QString& screen, const QString& message = QString());
    void stopSetup();

    // Setup
    void runSearch();
    void searchAnswered(const QList<StrmQt::DiscoveredHost>& found, bool ok);
    void startPairing(const StrmQt::DiscoveredHost& host);
    void pairingDone(const StrmQt::OneCodePairing::Result& result);
    void pairingStopped(StrmQt::OneCodePairing::RemoteState why);
    void updateTrouble();

    // Launcher
    void beginConnect(bool followed);
    void abandonAttempt();
    void attemptFailed(const QString& why);
    void pollOnce(int attempt);
    void polled(int attempt, int kind, std::shared_ptr<NvComputer> polled, const QString& detail);
    void hostOffline(int attempt);
    void followStrmQt(int attempt);
    void pairAgain(const QString& why);
    void askStrmQt(int attempt);
    void findApp(int attempt);
    void startStream(const NvApp& app);
    QString hostLabel() const;

    // Host settings: one HostSettings for the pairing, used on its own thread.
    struct HostView
    {
        bool online = false;
        bool older = false;
        bool synced = true;
        QString route = QStringLiteral("other");
        int offsetMs = 0;
        QString calibrated;
        QString format = QStringLiteral("auto");
        QString status;
    };
    void onHostSettings(std::function<bool(StrmQt::HostSettings&)> change);

    StrmQt::Prefs m_Prefs;
    QString m_Screen = QStringLiteral("menu");
    QString m_Message;
    QString m_Code;
    QString m_HostName;
    bool m_NoStreamingHost = false;

    // Setup
    int m_SetupId = 0;
    bool m_Searching = false;
    int m_SearchesDone = 0;
    bool m_AutoPair = true;
    bool m_PairNow = false;
    QList<StrmQt::DiscoveredHost> m_Found;
    QList<StrmQt::DiscoveredHost> m_Chooser;
    StrmQt::DiscoveredHost m_PairingWith;
    std::unique_ptr<StrmQt::OneCodePairing> m_Pairing;
    std::shared_ptr<MoonlightPairer> m_Pairer;
    std::optional<StrmQt::OneCodePairing::StreamState> m_StreamState;
    std::optional<StrmQt::OneCodePairing::RemoteState> m_RemoteState;
    QTimer m_QuietSearch;

    // Launcher
    int m_AttemptId = 0;
    StrmQt::Backoff m_Backoff;
    bool m_WantStream = false;
    bool m_FollowTried = false;
    int m_WakeTries = 0;
    QTimer m_AttemptTimeout;
    QTimer m_Retry;
    QTimer m_RepollTimer;
    std::shared_ptr<NvComputer> m_Computer;
    // The attempt the repoll timer polls for when it fires.
    int m_RepollAttempt = -1;
    QElapsedTimer m_StreamUp;
    bool m_StreamWasUp = false;
    // Shared with the stream's RemoteNav, which holds it weakly.
    std::shared_ptr<StrmQt::StrmQtClient> m_Remote;
    // Play together for the stream, when the host gave a time port: made
    // and started before the stream, stopped when it ends.
    std::shared_ptr<StrmQt::SyncSession> m_Sync;

    HostView m_Host;
    std::shared_ptr<StrmQt::HostSettings> m_HostSettings;
    std::shared_ptr<StrmQt::HostSettings::Live> m_HostLive = std::make_shared<StrmQt::HostSettings::Live>();
    QString m_HostSettingsKey;
    std::unique_ptr<StrmQt::SerialExecutor> m_HostSettingsThread;
};
