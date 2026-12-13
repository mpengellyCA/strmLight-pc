// StrmQt fork: runs every test class; the exit code is the number that failed.
#include <QCoreApplication>
#include <QTest>

int runDiscoveryTests(int argc, char** argv);
int runLogicTests(int argc, char** argv);
int runClientTests(int argc, char** argv);
int runOneCodeTests(int argc, char** argv);
int runSyncTests(int argc, char** argv);
int runPlayTogetherTests(int argc, char** argv);
int runClockTests(int argc, char** argv);
int runAudioSchedulerTests(int argc, char** argv);
int runAudioPacketTests(int argc, char** argv);
int runFlacFramesTests(int argc, char** argv);
int runAudioDecoderTests(int argc, char** argv);
int runChirpTests(int argc, char** argv);
int runCaptureTests(int argc, char** argv);
int runAudioSubscribeTests(int argc, char** argv);
int runStrmQtAudioTests(int argc, char** argv);
int runHostSoundTests(int argc, char** argv);
int runHostSettingsTests(int argc, char** argv);
int runRemoteNavTests(int argc, char** argv);

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    int failed = 0;
    failed += runDiscoveryTests(argc, argv) != 0;
    failed += runLogicTests(argc, argv) != 0;
    failed += runClientTests(argc, argv) != 0;
    failed += runOneCodeTests(argc, argv) != 0;
    failed += runSyncTests(argc, argv) != 0;
    failed += runPlayTogetherTests(argc, argv) != 0;
    failed += runClockTests(argc, argv) != 0;
    failed += runAudioSchedulerTests(argc, argv) != 0;
    failed += runAudioPacketTests(argc, argv) != 0;
    failed += runFlacFramesTests(argc, argv) != 0;
    failed += runAudioDecoderTests(argc, argv) != 0;
    failed += runChirpTests(argc, argv) != 0;
    failed += runCaptureTests(argc, argv) != 0;
    failed += runAudioSubscribeTests(argc, argv) != 0;
    failed += runStrmQtAudioTests(argc, argv) != 0;
    failed += runHostSoundTests(argc, argv) != 0;
    failed += runHostSettingsTests(argc, argv) != 0;
    failed += runRemoteNavTests(argc, argv) != 0;
    return failed;
}
