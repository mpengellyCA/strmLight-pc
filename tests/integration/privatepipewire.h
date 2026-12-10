// StrmQt fork: a private, throwaway PipeWire for the integration tests: its
// own daemon on its own socket in a temporary runtime directory, with one
// null sink and no session manager, so nothing here reaches the desktop's
// PipeWire, its devices or its settings.
#pragma once

#include <QProcess>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

class PrivatePipeWire
{
public:
    // Points this process at the private instance: call first thing in
    // main(), before anything opens PipeWire. False (and why) when pipewire
    // or pw-link is not installed; the PipeWire tests are then skipped.
    static bool isolate(QString* why);
    static bool isolated();
    // Removes the temporary directory: last thing in main().
    static void cleanUp();

    ~PrivatePipeWire();

    // Starts the daemon, and waits for its socket.
    bool start(QString* why);
    // Stops it (the desktop's own PipeWire is never touched).
    void stop();
    // Links the stream node `node` to a null sink, channel by channel
    // (there is no session manager to do it); waits for its ports. The sinks:
    // strmlight-test-null, alsa_output.strmlight-test.hdmi-stereo,
    // strmlight-test-bt (device.bus bluetooth) and strmlight-test-speaker
    // (device.form-factor internal).
    bool link(const QString& node, int timeoutMs = 3000, const QString& sink = "strmlight-test-null");
    bool unlink(const QString& node, const QString& sink);

private:
    bool pwLink(const QString& node, const QString& sink, const QStringList& flags, int timeoutMs);

    QProcess m_Daemon;
};
