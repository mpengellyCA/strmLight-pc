#include "privatepipewire.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QStandardPaths>
#include <QThread>

#include <csignal>
#include <sys/prctl.h>

namespace {

QTemporaryDir* s_Dir = nullptr;

const char* kName = "strmlight-test-0";

// Only what a stream and a null sink need: no ALSA, no D-Bus, no pulse.
const char* kDaemonConf = R"(
context.properties = {
    core.daemon = true
    core.name = strmlight-test-0
    default.clock.rate = 48000
    default.clock.quantum = 1024
    default.clock.min-quantum = 64
    support.dbus = false
}
context.spa-libs = {
    audio.convert.* = audioconvert/libspa-audioconvert
    audio.adapt = audioconvert/libspa-audioconvert
    support.* = support/libspa-support
}
context.modules = [
    { name = libpipewire-module-protocol-native }
    { name = libpipewire-module-metadata }
    { name = libpipewire-module-spa-node-factory }
    { name = libpipewire-module-client-node }
    { name = libpipewire-module-access args = { } }
    { name = libpipewire-module-adapter }
    { name = libpipewire-module-link-factory }
]
context.objects = [
    { factory = spa-node-factory
        args = { factory.name = support.node.driver node.name = Dummy-Driver priority.driver = 20000 } }
    { factory = adapter
        args = { factory.name = support.null-audio-sink node.name = strmlight-test-null
                 media.class = Audio/Sink audio.position = [ FL FR ] object.linger = true
                 adapter.auto-port-config = { mode = dsp monitor = false control = false position = preserve } } }
    { factory = adapter
        args = { factory.name = support.null-audio-sink node.name = alsa_output.strmlight-test.hdmi-stereo
                 media.class = Audio/Sink audio.position = [ FL FR ] object.linger = true
                 adapter.auto-port-config = { mode = dsp monitor = false control = false position = preserve } } }
    { factory = adapter
        args = { factory.name = support.null-audio-sink node.name = strmlight-test-bt device.bus = bluetooth
                 media.class = Audio/Sink audio.position = [ FL FR ] object.linger = true
                 adapter.auto-port-config = { mode = dsp monitor = false control = false position = preserve } } }
    { factory = adapter
        args = { factory.name = support.null-audio-sink node.name = strmlight-test-speaker device.form-factor = internal
                 media.class = Audio/Sink audio.position = [ FL FR ] object.linger = true
                 adapter.auto-port-config = { mode = dsp monitor = false control = false position = preserve } } }
]
)";

// This process's side: ports for each channel, which a session manager
// would otherwise ask for.
const char* kClientConf = R"(
context.properties = { support.dbus = false }
context.spa-libs = {
    audio.convert.* = audioconvert/libspa-audioconvert
    support.* = support/libspa-support
}
context.modules = [
    { name = libpipewire-module-protocol-native }
    { name = libpipewire-module-client-node }
    { name = libpipewire-module-adapter }
    { name = libpipewire-module-metadata }
]
stream.properties = {
    adapter.auto-port-config = { mode = dsp monitor = false control = false position = preserve }
}
)";

bool writeFile(const QString& path, const char* text)
{
    QFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(text) == qint64(qstrlen(text));
}

}

bool PrivatePipeWire::isolate(QString* why)
{
    // Whatever happens, this process never reaches the desktop's PipeWire:
    // the runtime directory holds only the private socket.
    s_Dir = new QTemporaryDir(QDir::tempPath() + "/strmlight-pw-XXXXXX");
    QString dir = s_Dir->path();
    QFile::setPermissions(dir, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    qputenv("XDG_RUNTIME_DIR", dir.toUtf8());
    qputenv("PIPEWIRE_RUNTIME_DIR", dir.toUtf8());
    qputenv("PIPEWIRE_REMOTE", kName);
    qputenv("PIPEWIRE_CONFIG_DIR", dir.toUtf8());
    qunsetenv("PULSE_SERVER");
    if (!writeFile(dir + "/strmlight-test.conf", kDaemonConf) || !writeFile(dir + "/client.conf", kClientConf)) {
        *why = "cannot write the private PipeWire's configuration";
        return false;
    }
    if (QStandardPaths::findExecutable("pipewire").isEmpty() || QStandardPaths::findExecutable("pw-link").isEmpty()) {
        *why = "pipewire and pw-link are not installed";
        return false;
    }
    return true;
}

bool PrivatePipeWire::isolated()
{
    return s_Dir && qgetenv("PIPEWIRE_RUNTIME_DIR") == s_Dir->path().toUtf8()
            && qgetenv("PIPEWIRE_REMOTE") == kName;
}

void PrivatePipeWire::cleanUp()
{
    delete s_Dir;
    s_Dir = nullptr;
}

PrivatePipeWire::~PrivatePipeWire()
{
    stop();
}

bool PrivatePipeWire::start(QString* why)
{
    if (!isolated()) {
        *why = "not isolated";
        return false;
    }
    QString socket = s_Dir->path() + "/" + kName;
    QFile::remove(socket);
    QFile::remove(socket + ".lock");
    QFile::remove(socket + "-manager");
    QFile::remove(socket + "-manager.lock");
    // Its log goes to a file, never this process's output (a pipe it held
    // would keep a reader waiting), and it dies with this process.
    m_Daemon.setStandardOutputFile(s_Dir->path() + "/pipewire.log", QIODevice::Append);
    m_Daemon.setStandardErrorFile(s_Dir->path() + "/pipewire.log", QIODevice::Append);
    m_Daemon.setChildProcessModifier([]() { ::prctl(PR_SET_PDEATHSIG, SIGTERM); });
    m_Daemon.start("pipewire", {"-c", "strmlight-test.conf"});
    if (!m_Daemon.waitForStarted(3000)) {
        *why = "pipewire did not start: " + m_Daemon.errorString();
        return false;
    }
    QElapsedTimer t;
    t.start();
    while (!QFile::exists(socket)) {
        if (t.elapsed() > 3000 || m_Daemon.state() != QProcess::Running) {
            *why = "pipewire did not open its socket";
            stop();
            return false;
        }
        QThread::msleep(10);
    }
    return true;
}

void PrivatePipeWire::stop()
{
    if (m_Daemon.state() != QProcess::NotRunning) {
        m_Daemon.terminate();
        if (!m_Daemon.waitForFinished(3000)) {
            m_Daemon.kill();
            m_Daemon.waitForFinished(1000);
        }
    }
}

bool PrivatePipeWire::link(const QString& node, int timeoutMs, const QString& sink)
{
    return pwLink(node, sink, {}, timeoutMs);
}

bool PrivatePipeWire::unlink(const QString& node, const QString& sink)
{
    return pwLink(node, sink, {"-d"}, 2000);
}

bool PrivatePipeWire::pwLink(const QString& node, const QString& sink, const QStringList& flags, int timeoutMs)
{
    QElapsedTimer t;
    t.start();
    for (const char* ch : {"FL", "FR"}) {
        for (;;) {
            QProcess p;
            p.start("pw-link", flags + QStringList{node + ":output_" + ch, sink + ":playback_" + ch});
            p.waitForFinished(2000);
            if (p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0) {
                break;
            }
            if (t.elapsed() > timeoutMs) {
                return false;
            }
            QThread::msleep(20);
        }
    }
    return true;
}
