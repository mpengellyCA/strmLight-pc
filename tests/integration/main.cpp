// StrmQt fork: the headless integration tests. They run what the unit tests
// cannot: the PipeWire sink, the synced audio renderer and the video queue,
// against a private PipeWire (see privatepipewire.h) and a fake StrmQt host,
// with moonlight-common-c played by the test. The exit code is the number of
// classes that failed.
#include "privatepipewire.h"

#include <QCoreApplication>
#include <QTest>

int runPipeWireSinkTests(int argc, char** argv);
int runPlayTogetherIntegrationTests(int argc, char** argv);
int runHostSoundIntegrationTests(int argc, char** argv);

int main(int argc, char** argv)
{
    // Before anything can open PipeWire.
    QString why;
    if (!PrivatePipeWire::isolate(&why)) {
        qWarning("PipeWire integration tests skipped: %s", qPrintable(why));
    }
    QCoreApplication app(argc, argv);
    int failed = 0;
    failed += runPipeWireSinkTests(argc, argv) != 0;
    failed += runPlayTogetherIntegrationTests(argc, argv) != 0;
    failed += runHostSoundIntegrationTests(argc, argv) != 0;
    PrivatePipeWire::cleanUp();
    return failed;
}
