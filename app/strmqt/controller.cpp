#include "controller.h"
#include "computerstore.h"
#include "moonlightpairer.h"

#include "core/certpin.h"
#include "core/firstrun.h"
#include "core/hostmove.h"
#include "core/playtogether.h"
#include "core/remotenav.h"
#include "core/serialexecutor.h"
#include "core/streampreset.h"
#include "core/syncsession.h"
#include "core/sunshinevouch.h"

#include "backend/nvhttp.h"
#include "settings/streamingpreferences.h"
#include "streaming/session.h"

#include <QCoreApplication>
#include <QTimeZone>
#include <QLocale>
#include <QPointer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QQmlEngine>
#include <QStandardPaths>
#include <QSysInfo>
#include <QtDebug>

#ifdef HAVE_FFMPEG
extern "C" {
#include <libavcodec/avcodec.h>
}
#endif

using namespace StrmQt;

namespace {

StrmLightController* s_Instance = nullptr;

constexpr int kWakeTries = 10;
// How long a host may stay unanswered before the attempt counts as failed.
constexpr int kAttemptTimeoutMs = 20000;
constexpr int kRepollMs = 3000;
// The "Connected" screen stays this long before the stream starts.
constexpr int kConnectedPauseMs = 1500;

QString deviceName()
{
    QString name = QSysInfo::machineHostName();
    return name.isEmpty() ? QStringLiteral("StrmLight") : name;
}

// What this computer decodes. Moonlight Qt decodes in software when the GPU
// cannot, so a codec counts when FFmpeg has a decoder for it; "auto" leaves
// the choice to Moonlight, which prefers what the GPU decodes.
bool canDecode(const QString& codec, int, int, int)
{
    if (codec == QLatin1String(HostStream::kCodecAuto)) {
        return true;
    }
#ifdef HAVE_FFMPEG
    AVCodecID id = codec == QLatin1String(HostStream::kCodecHevc) ? AV_CODEC_ID_HEVC
            : codec == QLatin1String(HostStream::kCodecAv1) ? AV_CODEC_ID_AV1 : AV_CODEC_ID_H264;
    return avcodec_find_decoder(id) != nullptr;
#else
    return codec == QLatin1String(HostStream::kCodecH264);
#endif
}

void applyStream(const StreamPreset::Settings& settings)
{
    StreamingPreferences* prefs = StreamingPreferences::get();
    if (settings.width && settings.height) {
        prefs->width = *settings.width;
        prefs->height = *settings.height;
    }
    if (settings.fps) {
        prefs->fps = *settings.fps;
    }
    if (settings.bitrateKbps) {
        prefs->bitrateKbps = *settings.bitrateKbps;
    }
    if (settings.codec == QLatin1String(HostStream::kCodecHevc)) {
        prefs->videoCodecConfig = StreamingPreferences::VCC_FORCE_HEVC;
    }
    else if (settings.codec == QLatin1String(HostStream::kCodecAv1)) {
        prefs->videoCodecConfig = StreamingPreferences::VCC_FORCE_AV1;
    }
    else if (settings.codec == QLatin1String(HostStream::kCodecH264)) {
        prefs->videoCodecConfig = StreamingPreferences::VCC_FORCE_H264;
    }
    else if (settings.codec == QLatin1String(HostStream::kCodecAuto)) {
        prefs->videoCodecConfig = StreamingPreferences::VCC_AUTO;
    }
    if (settings.audio == QLatin1String(HostStream::kAudio51)) {
        prefs->audioConfig = StreamingPreferences::AC_51_SURROUND;
    }
    else if (settings.audio == QLatin1String(HostStream::kAudio71)) {
        prefs->audioConfig = StreamingPreferences::AC_71_SURROUND;
    }
    else if (settings.audio == QLatin1String(HostStream::kAudioStereo)) {
        prefs->audioConfig = StreamingPreferences::AC_STEREO;
    }
    prefs->enableHdr = settings.hdr;
    prefs->framePacing = settings.framePacing;
    prefs->save();
}

HostStream currentStream()
{
    StreamingPreferences* prefs = StreamingPreferences::get();
    HostStream current;
    current.width = prefs->width;
    current.height = prefs->height;
    current.fps = prefs->fps;
    current.bitrateKbps = prefs->bitrateKbps;
    return current;
}

// The app to stream: StrmQt by name; failing that, the only app there is.
std::optional<NvApp> pickApp(const QVector<NvApp>& apps, const QString& wanted)
{
    for (const NvApp& app : apps) {
        if (app.name.compare(wanted, Qt::CaseInsensitive) == 0) {
            return app;
        }
    }
    if (apps.size() == 1) {
        return apps.first();
    }
    return std::nullopt;
}

// Start with the session: an XDG autostart entry. Under Flatpak the entry
// is written to the host's ~/.config/autostart (the manifest grants it) and
// runs StrmLight through flatpak; an AppImage starts its own file.
QString autostartFile()
{
    QString dir = QFile::exists(QStringLiteral("/.flatpak-info"))
            ? QDir::homePath() + QStringLiteral("/.config/autostart")
            : QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + QStringLiteral("/autostart");
    return dir + QStringLiteral("/ca.mikesdev.StrmLight.desktop");
}

bool writeAutostart(bool on)
{
    QString path = autostartFile();
    if (!on) {
        return !QFile::exists(path) || QFile::remove(path);
    }
    QString exec;
    if (QFile::exists(QStringLiteral("/.flatpak-info"))) {
        exec = QStringLiteral("flatpak run ca.mikesdev.StrmLight");
    }
    else if (!qEnvironmentVariableIsEmpty("APPIMAGE")) {
        exec = QLatin1Char('"') + qEnvironmentVariable("APPIMAGE") + QLatin1Char('"');
    }
    else {
        exec = QLatin1Char('"') + QCoreApplication::applicationFilePath() + QLatin1Char('"');
    }
    QDir().mkpath(QFileInfo(path).path());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        qWarning() << "StrmLight: cannot write" << path << file.errorString();
        return false;
    }
    file.write("[Desktop Entry]\n"
               "Type=Application\n"
               "Name=StrmLight\n"
               "Comment=Watch StrmQt streamed from its streaming host\n"
               "Icon=ca.mikesdev.StrmLight\n"
               "Exec=" + exec.toUtf8() + "\n"
               "Terminal=false\n"
               "X-GNOME-Autostart-enabled=true\n");
    return true;
}

}

StrmLightController::StrmLightController(QObject* parent)
    : QObject(parent)
{
    s_Instance = this;
    // Settings edits the offset of the route the last stream played to.
    m_HostLive->setRoute(m_Prefs.lastRoute());
    m_QuietSearch.setInterval(FirstRun::kQuietSearchMs);
    m_QuietSearch.setSingleShot(true);
    QObject::connect(&m_QuietSearch, &QTimer::timeout, this, [this]() {
        if (m_Screen == QLatin1String("notFound")) {
            runSearch();
        }
    });
    m_AttemptTimeout.setSingleShot(true);
    m_Retry.setSingleShot(true);
    QObject::connect(&m_Retry, &QTimer::timeout, this, [this]() { beginConnect(false); });
    m_RepollTimer.setSingleShot(true);
    // Connected once: each round only sets the attempt it belongs to.
    QObject::connect(&m_RepollTimer, &QTimer::timeout, this, [this]() {
        if (m_RepollAttempt == m_AttemptId) {
            pollOnce(m_RepollAttempt);
        }
    });
}

StrmLightController::~StrmLightController()
{
    if (m_HostSettingsThread) {
        m_HostSettingsThread->shutdown();
    }
    stopSetup();
    StrmQt::RemoteNav::setActive(nullptr);
    m_Remote.reset();
    if (s_Instance == this) {
        s_Instance = nullptr;
    }
}

StrmLightController* StrmLightController::instance()
{
    return s_Instance;
}

template <class Work, class Done>
void StrmLightController::runAsync(const char* name, Work work, Done done)
{
    QPointer<StrmLightController> self(this);
    SerialExecutor::runDetached(name, [self, work, done]() {
        auto result = work();
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, done, result]() {
            if (self) {
                done(result);
            }
        }, Qt::QueuedConnection);
    });
}

// Properties

QVariantList StrmLightController::hosts() const
{
    QVariantList list;
    for (const DiscoveredHost& host : m_Chooser) {
        QVariantMap entry;
        entry.insert(QStringLiteral("name"), host.name);
        entry.insert(QStringLiteral("address"), host.address);
        entry.insert(QStringLiteral("showAddress"), FirstRun::needsAddress(host, m_Chooser));
        list.append(entry);
    }
    return list;
}

static QString stepName(FirstRun::Step step)
{
    switch (step) {
    case FirstRun::Step::Done: return QStringLiteral("done");
    case FirstRun::Step::Trouble: return QStringLiteral("trouble");
    case FirstRun::Step::Waiting: break;
    }
    return QStringLiteral("waiting");
}

QString StrmLightController::pictureStep() const { return stepName(FirstRun::step(m_StreamState)); }
QString StrmLightController::remoteStep() const { return stepName(FirstRun::step(m_RemoteState)); }

bool StrmLightController::busy() const
{
    return m_Screen == QLatin1String("searching") || m_Screen == QLatin1String("connecting")
            || m_Screen == QLatin1String("connected");
}

bool StrmLightController::canConnect() const
{
    return !m_Prefs.computerUuid().isEmpty();
}

bool StrmLightController::streamFromStrmQt() const { return m_Prefs.streamFromStrmQt(); }
bool StrmLightController::connectOnLaunch() const { return m_Prefs.connectOnLaunch(); }

void StrmLightController::setConnectOnLaunch(bool on)
{
    m_Prefs.setConnectOnLaunch(on);
    emit settingsChanged();
}

bool StrmLightController::startWithSession() const { return m_Prefs.startWithSession(); }

void StrmLightController::setStartWithSession(bool on)
{
    if (writeAutostart(on)) {
        m_Prefs.setStartWithSession(on);
    }
    emit settingsChanged();
}

int StrmLightController::soundOffsetMs() const { return m_Prefs.soundOffsetMs(); }

void StrmLightController::setSoundOffsetMs(int ms)
{
    m_Prefs.setSoundOffsetMs(ms);
    if (m_Sync) {
        m_Sync->setLocalOffsetMs(m_Prefs.soundOffsetMs());
    }
    emit settingsChanged();
}

// Host settings

void StrmLightController::refreshHostSettings()
{
    // A new pairing since the last: a new HostSettings for it.
    const QString key = m_Prefs.remoteHost() + '|' + m_Prefs.certFingerprint() + '|' + m_Prefs.token();
    if (!m_HostSettings || m_HostSettingsKey != key) {
        // The route and the running stream are read from m_HostLive each
        // time: they change after this is made (streamEnded, startStream).
        m_HostSettings = StrmQt::HostSettings::forLive(m_Prefs.remoteHost(), m_Prefs.remotePort(),
                                                       m_Prefs.certFingerprint(), m_Prefs.token(), m_HostLive);
        m_HostSettingsKey = key;
    }
    onHostSettings([](StrmQt::HostSettings& host) { return host.load(); });
}

void StrmLightController::setHostSynced(bool on)
{
    onHostSettings([on](StrmQt::HostSettings& host) { return host.setSynced(on); });
}

void StrmLightController::setHostOffsetMs(int ms)
{
    ms = qBound(StrmQt::Prefs::kMinSoundOffsetMs, ms, StrmQt::Prefs::kMaxSoundOffsetMs);
    onHostSettings([ms](StrmQt::HostSettings& host) { return host.setOffset(host.route(), ms); });
}

void StrmLightController::setHostFormat(const QString& format)
{
    onHostSettings([format](StrmQt::HostSettings& host) { return host.setFormat(format); });
}

void StrmLightController::onHostSettings(std::function<bool(StrmQt::HostSettings&)> change)
{
    if (!m_HostSettings) {
        refreshHostSettings();
        return;
    }
    if (!m_HostSettingsThread) {
        m_HostSettingsThread = std::make_unique<SerialExecutor>("StrmQt settings");
    }
    std::shared_ptr<StrmQt::HostSettings> host = m_HostSettings;
    QPointer<StrmLightController> self(this);
    m_HostSettingsThread->post([self, host, change]() {
        change(*host);
        HostView view;
        view.online = host->online();
        view.older = host->olderHost();
        view.synced = host->synced();
        view.route = host->route();
        view.offsetMs = host->offsetMs(view.route);
        view.calibrated = StrmQt::HostSettings::calibratedText(host->calibratedAt(view.route), QLocale(),
                                                              QTimeZone::systemTimeZone());
        view.format = host->format();
        view.status = StrmQt::HostSettings::streamStatus();
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, host, view]() {
            // Only the answer of the HostSettings in use now.
            if (self && self->m_HostSettings == host) {
                self->m_Host = view;
                emit self->hostSettingsChanged();
            }
        }, Qt::QueuedConnection);
    });
}

QString StrmLightController::pairedHost() const
{
    if (m_Prefs.remoteHost().isEmpty()) {
        return QString();
    }
    QString name = m_Prefs.hostName().isEmpty() ? m_Prefs.remoteHost() : m_Prefs.hostName();
    return QStringLiteral("%1 (%2)").arg(name, m_Prefs.remoteHost());
}

void StrmLightController::setScreen(const QString& screen, const QString& message)
{
    m_Screen = screen;
    m_Message = message;
    emit changed();
}

QString StrmLightController::hostLabel() const
{
    QString name = m_Prefs.hostName();
    if (name.isEmpty()) {
        name = m_Prefs.computerName();
    }
    return name.isEmpty() ? tr("StrmQt") : name;
}

// Opening the app

void StrmLightController::start()
{
    switch (FirstRun::onLaunch(m_Prefs.remoteNeedsPairing(), canConnect(), m_Prefs.connectOnLaunch())) {
    case FirstRun::Launch::PairAgain:
        pairAgain(tr("StrmQt no longer knows this computer. Pair again with a new code."));
        break;
    case FirstRun::Launch::FirstRun:
        setup();
        break;
    case FirstRun::Launch::Connect:
        m_Backoff.reset();
        beginConnect(false);
        break;
    case FirstRun::Launch::Menu:
        showMenu();
        break;
    }
}

// The setup

void StrmLightController::stopSetup()
{
    m_SetupId++;
    m_QuietSearch.stop();
    if (m_Pairing) {
        m_Pairing->stop();
        m_Pairing.reset();
    }
    m_StreamState.reset();
    m_RemoteState.reset();
}

void StrmLightController::setup()
{
    abandonAttempt();
    stopSetup();
    m_PairNow = false;
    m_AutoPair = true;
    m_SearchesDone = 0;
    setScreen(QStringLiteral("searching"), tr("Looking for StrmQt on your network…"));
    runSearch();
}

void StrmLightController::search()
{
    stopSetup();
    m_SearchesDone = 0;
    setScreen(QStringLiteral("searching"), tr("Looking for StrmQt on your network…"));
    runSearch();
}

void StrmLightController::runSearch()
{
    if (m_Searching) {
        return;
    }
    m_Searching = true;
    int setupId = m_SetupId;
    runAsync("StrmQt search", []() {
        bool ok = false;
        QList<DiscoveredHost> hosts = Discovery::scan(&ok);
        return qMakePair(hosts, ok);
    }, [this, setupId](const QPair<QList<DiscoveredHost>, bool>& answer) {
        m_Searching = false;
        if (setupId != m_SetupId) {
            return;
        }
        searchAnswered(answer.first, answer.second);
    });
}

void StrmLightController::searchAnswered(const QList<DiscoveredHost>& found, bool ok)
{
    m_SearchesDone++;
    m_Found = found;
    FirstRun::Decision decision = FirstRun::afterSearch(found, m_SearchesDone, !ok, m_AutoPair,
                                                        m_Prefs.storedHost(), m_PairNow);
    switch (decision.screen) {
    case FirstRun::Screen::Code:
        startPairing(decision.pairWith);
        break;
    case FirstRun::Screen::Choose:
        m_Chooser = FirstRun::forChooser(found, m_Prefs.remoteHost());
        setScreen(QStringLiteral("choose"), tr("More than one StrmQt answered. Which one is this computer for?"));
        break;
    case FirstRun::Screen::Searching:
        runSearch();
        break;
    case FirstRun::Screen::NotFound:
    default:
        m_NoStreamingHost = decision.noStreamingHost;
        setScreen(QStringLiteral("notFound"), decision.noStreamingHost
                  ? tr("StrmQt answered, but its streaming host is not set up. In StrmQt, open "
                       "Settings › StrmLight › Streaming host.")
                  : tr("Make sure StrmQt 0.9.1 or newer is running on the same network, with its "
                       "streaming host set up (Settings › StrmLight › Streaming host)."));
        m_QuietSearch.start();
        break;
    }
}

void StrmLightController::choose(int index)
{
    if (index < 0 || index >= m_Chooser.size()) {
        return;
    }
    startPairing(m_Chooser.at(index));
}

void StrmLightController::chooseAgain()
{
    stopSetup();
    m_AutoPair = false;
    m_PairNow = false;
    m_Chooser = FirstRun::forChooser(m_Found, m_Prefs.remoteHost());
    if (m_Chooser.isEmpty()) {
        search();
        return;
    }
    setScreen(QStringLiteral("choose"), tr("Which StrmQt is this computer for?"));
}

void StrmLightController::newCode()
{
    if (!m_Pairing) {
        return;
    }
    m_Code = StrmQtClient::newPairingCode();
    m_Pairing->setCode(m_Code);
    emit changed();
}

void StrmLightController::startPairing(const DiscoveredHost& host)
{
    stopSetup();
    m_PairingWith = host;
    m_HostName = host.name;
    m_Code = StrmQtClient::newPairingCode();
    m_Pairer = std::make_shared<MoonlightPairer>();

    OneCodePairing::Target target;
    target.host = host.address;
    target.remotePort = host.remotePort;
    target.sunshinePort = host.sunshinePort;
    target.announcedFingerprint = host.fingerprint;
    if (host.address == m_Prefs.remoteHost()) {
        target.knownToken = m_Prefs.token();
        target.knownFingerprint = m_Prefs.certFingerprint();
    }

    QPointer<StrmLightController> self(this);
    int setupId = m_SetupId;
    auto onMain = [self, setupId](std::function<void(StrmLightController&)> task) {
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, setupId, task]() {
            if (self && setupId == self->m_SetupId) {
                task(*self);
            }
        }, Qt::QueuedConnection);
    };
    OneCodePairing::Listener listener;
    listener.onStream = [onMain](OneCodePairing::StreamState state, const QString& detail) {
        if (!detail.isEmpty()) {
            qInfo() << "StrmQt stream pairing:" << OneCodePairing::name(state) << detail;
        }
        onMain([state](StrmLightController& me) {
            me.m_StreamState = state;
            me.updateTrouble();
        });
    };
    listener.onRemote = [onMain](OneCodePairing::RemoteState state) {
        onMain([state](StrmLightController& me) {
            me.m_RemoteState = state;
            me.updateTrouble();
        });
    };
    listener.onDone = [onMain](const OneCodePairing::Result& result) {
        onMain([result](StrmLightController& me) { me.pairingDone(result); });
    };
    listener.onStopped = [onMain](OneCodePairing::RemoteState why) {
        onMain([why](StrmLightController& me) { me.pairingStopped(why); });
    };

    m_Pairing = std::make_unique<OneCodePairing>(target, m_Code, deviceName(), m_Pairer, listener);
    setScreen(QStringLiteral("code"));
    updateTrouble();
    m_Pairing->start();
}

void StrmLightController::updateTrouble()
{
    if (m_Screen != QLatin1String("code")) {
        return;
    }
    switch (FirstRun::trouble(m_StreamState, m_RemoteState)) {
    case FirstRun::Trouble::WrongCode:
        m_Message = tr("That was not this code. Type %1 into StrmQt.").arg(m_Code);
        break;
    case FirstRun::Trouble::LockedOut:
        m_Message = tr("Too many wrong codes. StrmQt is waiting 30 seconds before it listens again.");
        break;
    case FirstRun::Trouble::Unreachable:
        m_Message = tr("%1 is not answering. Still trying.").arg(m_HostName);
        break;
    case FirstRun::Trouble::Refused:
        m_Message = tr("StrmQt's Sunshine refused the pairing. Trying again.");
        break;
    case FirstRun::Trouble::None:
        m_Message = QString();
        break;
    }
    emit changed();
}

void StrmLightController::pairingStopped(OneCodePairing::RemoteState why)
{
    QString text;
    switch (why) {
    case OneCodePairing::RemoteState::CertChanged:
        text = tr("StrmQt's certificate changed while pairing. Search again to pair with it as it is now.");
        break;
    case OneCodePairing::RemoteState::CertNotAnnounced:
        text = tr("The StrmQt that answered is not presenting the certificate it announced, so StrmLight "
                  "stopped. Search again.");
        break;
    case OneCodePairing::RemoteState::Unsupported:
        text = tr("This StrmQt cannot pair with StrmLight. Update StrmQt to 0.9.1 or newer.");
        break;
    case OneCodePairing::RemoteState::SunshineNotStrmQt:
        text = tr("The Sunshine at that port is not StrmQt's own, so StrmLight will not stream from it.");
        break;
    case OneCodePairing::RemoteState::SunshineUnvouched:
        text = tr("StrmQt does not say which Sunshine is its own, so StrmLight will not stream from it. "
                  "Update StrmQt to 0.9.1 or newer.");
        break;
    default:
        text = tr("Pairing stopped.");
        break;
    }
    if (m_Pairing) {
        m_Pairing.reset();
    }
    setScreen(QStringLiteral("problem"), text);
}

void StrmLightController::pairingDone(const OneCodePairing::Result& result)
{
    std::shared_ptr<NvComputer> computer = m_Pairer ? m_Pairer->pairedComputer() : nullptr;
    m_Pairing.reset();
    if (!computer || computer->uuid != result.computerUuid) {
        setScreen(QStringLiteral("problem"), tr("Pairing finished, but the paired Sunshine was lost. Search again."));
        return;
    }

    // One StrmQt per StrmLight: pairing with another forgets the one before.
    if (!m_Prefs.remoteHost().isEmpty() && m_Prefs.remoteHost() != m_PairingWith.address) {
        m_Prefs.forgetPairing();
    }
    m_Prefs.setHost(m_PairingWith.address, m_PairingWith.name, m_PairingWith.remotePort, m_PairingWith.sunshinePort);
    m_Prefs.setRemotePairing(m_PairingWith.address, m_PairingWith.remotePort, result.token, result.fingerprint);
    m_Prefs.setSunshineFingerprint(result.sunshineFingerprint);
    m_Prefs.setComputer(result.computerUuid, result.computerName);
    m_Prefs.setTimePort(m_PairingWith.timePort);
    ComputerStore::save(*computer);
    m_Computer.reset();
    emit settingsChanged();

    setScreen(QStringLiteral("connected"), tr("Connected to %1.").arg(m_PairingWith.name));
    QTimer::singleShot(kConnectedPauseMs, this, [this]() {
        if (m_Screen == QLatin1String("connected")) {
            m_Backoff.reset();
            beginConnect(false);
        }
    });
}

// The launcher

void StrmLightController::showMenu()
{
    abandonAttempt();
    stopSetup();
    m_WantStream = false;
    QString text;
    if (!canConnect()) {
        text = tr("StrmLight is not set up yet.");
    }
    else if (m_Prefs.remoteNeedsPairing()) {
        text = tr("StrmQt no longer knows this computer. Pair again.");
    }
    setScreen(QStringLiteral("menu"), text);
}

void StrmLightController::connectNow()
{
    m_Backoff.reset();
    beginConnect(false);
}

void StrmLightController::abandonAttempt()
{
    m_AttemptId++;
    m_AttemptTimeout.stop();
    m_AttemptTimeout.disconnect();
    m_Retry.stop();
    m_RepollTimer.stop();
}

void StrmLightController::beginConnect(bool followed)
{
    abandonAttempt();
    stopSetup();
    m_FollowTried = followed;
    if (!canConnect()) {
        showMenu();
        return;
    }
    if (!m_Computer) {
        m_Computer = ComputerStore::load();
    }
    if (!m_Computer || m_Computer->uuid != m_Prefs.computerUuid()) {
        m_Computer.reset();
        pairAgain(tr("StrmLight has forgotten %1's Sunshine. Pair again.").arg(hostLabel()));
        return;
    }
    m_WantStream = true;
    m_WakeTries = kWakeTries;
    setScreen(QStringLiteral("connecting"), tr("Connecting to %1…").arg(hostLabel()));

    int attempt = m_AttemptId;
    QObject::connect(&m_AttemptTimeout, &QTimer::timeout, this, [this, attempt]() {
        if (attempt == m_AttemptId && m_Screen == QLatin1String("connecting")) {
            attemptFailed(tr("%1 is not answering.").arg(hostLabel()));
        }
    });
    m_AttemptTimeout.start(kAttemptTimeoutMs);
    pollOnce(attempt);
}

void StrmLightController::pollOnce(int attempt)
{
    std::shared_ptr<NvComputer> computer = m_Computer;
    runAsync("StrmQt poll", [computer]() { return ComputerStore::poll(*computer); },
             [this, attempt](const ComputerStore::Poll& poll) {
        if (attempt == m_AttemptId) {
            polled(attempt, poll.kind, poll.polled, poll.detail);
        }
    });
}

void StrmLightController::polled(int attempt, int kind, std::shared_ptr<NvComputer> polled, const QString& detail)
{
    switch (kind) {
    case ComputerStore::Poll::Offline:
    case ComputerStore::Poll::OtherHost:
        qInfo() << "StrmQt: the paired Sunshine does not answer where it was paired:" << detail;
        if (!m_FollowTried) {
            m_FollowTried = true;
            followStrmQt(attempt);
            return;
        }
        hostOffline(attempt);
        return;
    case ComputerStore::Poll::NotPaired:
        // The stream half of pairing is gone (Sunshine forgot this client, or
        // presents another certificate): pair again with one code.
        pairAgain(tr("%1's Sunshine no longer knows this computer. Pair again.").arg(hostLabel()));
        return;
    case ComputerStore::Poll::Paired:
    default:
        break;
    }
    m_Computer->update(*polled);
    ComputerStore::save(*m_Computer);
    askStrmQt(attempt);
}

void StrmLightController::hostOffline(int attempt)
{
    if (m_WakeTries-- > 0) {
        if (!m_Computer->macAddress.isEmpty()) {
            m_Computer->wake();
            setScreen(QStringLiteral("connecting"), tr("Waking %1…").arg(hostLabel()));
        }
        // The attempt's timeout bounds the wait.
        m_RepollAttempt = attempt;
        m_RepollTimer.start(kRepollMs);
        return;
    }
    attemptFailed(tr("%1 is not answering.").arg(hostLabel()));
}

void StrmLightController::followStrmQt(int attempt)
{
    setScreen(QStringLiteral("connecting"), tr("Looking for %1 on your network…").arg(hostLabel()));
    NvAddress paired = m_Computer->manualAddress;
    QString storedAddress = paired.isNull() ? m_Prefs.remoteHost() : paired.address();
    int storedPort = paired.isNull() ? m_Prefs.sunshinePort() : paired.port();
    QString cert = m_Prefs.certFingerprint();
    std::shared_ptr<NvComputer> computer = m_Computer;
    runAsync("StrmQt follow", [storedAddress, storedPort, cert, computer]() {
        DiscoveredHost moved = HostMove::follow(storedAddress, storedPort, cert, Discovery::scan());
        ComputerStore::Poll poll;
        if (!moved.isNull()) {
            qInfo() << "StrmQt moved its Sunshine to" << moved.address << moved.sunshinePort;
            // Only the Sunshine with the paired uuid is taken there, with the certificate pinned.
            poll = ComputerStore::pollAt(*computer, moved.address, moved.sunshinePort);
        }
        return qMakePair(moved, poll);
    }, [this, attempt](const QPair<DiscoveredHost, ComputerStore::Poll>& answer) {
        if (attempt != m_AttemptId) {
            return;
        }
        const DiscoveredHost& moved = answer.first;
        const ComputerStore::Poll& poll = answer.second;
        if (!moved.isNull() && poll.kind == ComputerStore::Poll::Paired) {
            // The token, the pinned certificates and the vouched Sunshine stay.
            m_Computer->manualAddress = NvAddress(moved.address, quint16(moved.sunshinePort));
            m_Computer->update(*poll.polled);
            ComputerStore::save(*m_Computer);
            QString name = m_Prefs.hostName().isEmpty() ? moved.name : m_Prefs.hostName();
            m_Prefs.setHost(moved.address, name, moved.remotePort, moved.sunshinePort);
            beginConnect(true);
            return;
        }
        if (!moved.isNull() && poll.kind == ComputerStore::Poll::NotPaired) {
            pairAgain(tr("%1's Sunshine no longer knows this computer. Pair again.").arg(hostLabel()));
            return;
        }
        hostOffline(attempt);
    });
}

void StrmLightController::pairAgain(const QString& why)
{
    abandonAttempt();
    stopSetup();
    m_WantStream = false;
    m_PairNow = true;
    m_AutoPair = true;
    m_SearchesDone = 0;
    setScreen(QStringLiteral("searching"), why);
    runSearch();
}

void StrmLightController::askStrmQt(int attempt)
{
    QString stored = m_Prefs.sunshineFingerprint();
    QString presented = ComputerStore::pinnedFingerprint(*m_Computer);
    QString host = m_Prefs.remoteHost();
    int port = m_Prefs.remotePort();
    QString cert = m_Prefs.certFingerprint();
    QString token = m_Prefs.token();

    auto decided = [this, attempt](SunshineVouch::Launch decision) {
        switch (decision) {
        case SunshineVouch::Launch::Stream:
            findApp(attempt);
            break;
        case SunshineVouch::Launch::NotStrmQt:
            qWarning() << "StrmQt does not vouch for the Sunshine of" << m_Computer->uuid << "; not streaming";
            pairAgain(tr("The Sunshine StrmLight paired with is not %1's own. Pair again.").arg(hostLabel()));
            break;
        case SunshineVouch::Launch::Unvouched:
            // Pairing again would stop for the same reason; StrmQt needs updating.
            setScreen(QStringLiteral("menu"), tr("StrmQt does not say which Sunshine is its own. Update StrmQt "
                                                 "to 0.9.1 or newer."));
            m_WantStream = false;
            break;
        case SunshineVouch::Launch::Unpaired:
            // Removed in StrmQt.
            m_Prefs.forgetToken();
            pairAgain(tr("StrmQt no longer knows this computer. Pair again."));
            break;
        case SunshineVouch::Launch::CertChanged:
            pairAgain(tr("StrmQt's certificate has changed. Pair again."));
            break;
        case SunshineVouch::Launch::Retry:
        case SunshineVouch::Launch::Ask:
        default:
            attemptFailed(tr("StrmQt's remote is not answering."));
            break;
        }
    };

    if (host.isEmpty() || cert.isEmpty()) {
        // No StrmQt to ask: only what is stored can decide.
        SunshineVouch::Launch decision = SunshineVouch::atLaunch(stored, presented);
        decided(decision == SunshineVouch::Launch::Ask ? SunshineVouch::Launch::NotStrmQt : decision);
        return;
    }

    HostStream current = currentStream();
    runAsync("StrmQt vouch", [host, port, cert, token, current]() {
        Vouch answer = StrmQtClient::askSunshine(host, port, cert, token);
        qInfo() << "StrmQt vouches for:" << answer.toString();
        std::optional<StreamPreset::Settings> settings;
        if (answer.stream) {
            settings = StreamPreset::prefsFor(*answer.stream, current, canDecode);
        }
        return qMakePair(answer, settings);
    }, [this, attempt, stored, presented, decided](const QPair<Vouch, std::optional<StreamPreset::Settings>>& result) {
        if (attempt != m_AttemptId) {
            return;
        }
        const Vouch& answer = result.first;
        if (CertPin::normalize(stored).isEmpty() && answer.kind == Vouch::Vouched) {
            m_Prefs.setSunshineFingerprint(answer.fingerprint);
        }
        if (answer.kind == Vouch::Vouched || answer.kind == Vouch::None) {
            // StrmQt answered: whether it sets the stream is now known.
            m_Prefs.setStreamFromStrmQt(answer.stream.has_value());
            m_Prefs.setTimePort(answer.timePort);
            emit settingsChanged();
        }
        SunshineVouch::Launch decision = SunshineVouch::atEveryLaunch(stored, answer, presented);
        if (decision == SunshineVouch::Launch::Stream && result.second) {
            qInfo() << "StrmQt sets the stream:" << result.second->toString();
            applyStream(*result.second);
        }
        decided(decision);
    });
}

void StrmLightController::findApp(int attempt)
{
    std::shared_ptr<NvComputer> computer = m_Computer;
    QString wanted = m_Prefs.appName();
    runAsync("StrmQt apps", [computer, wanted]() {
        std::optional<NvApp> app;
        QString error;
        try {
            NvHTTP http(computer.get());
            app = pickApp(http.getAppList(), wanted);
            if (!app) {
                error = QCoreApplication::translate("StrmLightController", "%1 has no app named %2.")
                        .arg(computer->name, wanted);
            }
        }
        catch (const std::exception& e) {
            qWarning() << "StrmQt: could not read the app list:" << e.what();
            error = QCoreApplication::translate("StrmLightController", "%1 is not answering.").arg(computer->name);
        }
        return qMakePair(app, error);
    }, [this, attempt](const QPair<std::optional<NvApp>, QString>& result) {
        if (attempt != m_AttemptId) {
            return;
        }
        if (!result.first) {
            attemptFailed(result.second);
            return;
        }
        startStream(*result.first);
    });
}

void StrmLightController::startStream(const NvApp& app)
{
    abandonAttempt();
    NvApp launch = app;
    // StrmLight never quits StrmQt on the host when it leaves.
    StreamingPreferences::get()->quitAppAfter = false;
    // Play together: the host's clock, this player's time responder and the
    // reporter run before the stream, so its sound and picture can be held
    // to D from the first frame.
    m_Sync.reset();
    m_Sync = StrmQt::SyncSession::forStream(m_Prefs);
    if (m_Sync) {
        m_Sync->start();
    }
    m_HostLive->setTogether(m_Sync ? m_Sync->sharedTogether() : nullptr);
    auto* session = new Session(m_Computer.get(), launch, StreamingPreferences::get());
    QQmlEngine::setObjectOwnership(session, QQmlEngine::JavaScriptOwnership);
    // Session keeps a raw pointer to the computer, and pairing again may
    // replace m_Computer while the old session is still being torn down (it
    // is freed by QML's garbage collector). The connection holds a reference
    // until the session is destroyed.
    std::shared_ptr<NvComputer> computer = m_Computer;
    QObject::connect(session, &QObject::destroyed, [computer]() {});
    m_StreamWasUp = false;
    setScreen(QStringLiteral("streaming"), tr("Starting the stream from %1…").arg(hostLabel()));
    emit launchStream(session, app.name);
}

void StrmLightController::streamStarted()
{
    m_StreamWasUp = true;
    m_StreamUp.start();
    if (!m_Prefs.token().isEmpty() || m_Prefs.remotePaired()) {
        m_Remote = std::make_shared<StrmQtClient>(m_Prefs.remoteHost(), m_Prefs.remotePort(), m_Prefs.certFingerprint(),
                                                  m_Prefs.token());
        m_Remote->start();
        // The keyboard and mouse go to StrmQt's remote: its headless screen
        // reads neither from Sunshine (remotenav.h).
        std::weak_ptr<StrmQtClient> remote = m_Remote;
        StrmQt::RemoteNav::setActive(std::make_shared<StrmQt::RemoteNav>([remote](const QString& action, bool repeat) {
            if (auto client = remote.lock()) {
                client->send(action, repeat);
            }
        }));
    }
}

void StrmLightController::streamEnded(int reason, const QString& error)
{
    StrmQt::RemoteNav::setActive(nullptr);
    m_Remote.reset();
    if (m_Sync && m_Sync->together()) {
        // Settings edits this route's offset until the next stream.
        m_Prefs.setLastRoute(m_Sync->together()->route());
        m_HostLive->setRoute(m_Prefs.lastRoute());
    }
    m_HostLive->setTogether(nullptr);
    m_Sync.reset();
    if (m_StreamWasUp && m_StreamUp.elapsed() >= Backoff::kStableStreamMs) {
        m_Backoff.reset();
    }
    m_StreamWasUp = false;
    if (reason == 0 && error.isEmpty()) {
        // The user left the stream.
        showMenu();
        return;
    }
    attemptFailed(!error.isEmpty() ? error : tr("The stream ended."));
}

void StrmLightController::attemptFailed(const QString& why)
{
    abandonAttempt();
    long long delay = m_Backoff.nextDelayMs();
    if (delay < 0) {
        m_Backoff.reset();
        m_WantStream = false;
        setScreen(QStringLiteral("menu"), tr("%1 StrmLight stopped trying.").arg(why));
        return;
    }
    m_WantStream = true;
    setScreen(QStringLiteral("connecting"), tr("%1 Trying again in %2 s (%3 of %4).")
              .arg(why).arg(qMax(1LL, delay / 1000)).arg(m_Backoff.attempt()).arg(m_Backoff.maxAttempts()));
    m_Retry.start(int(delay));
}
