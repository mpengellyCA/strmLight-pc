# StrmQt fork: unit tests for StrmLight's protocol and scheduling logic
# (app/strmqt/core). No network beyond loopback; StrmQt is played by a
# stand-in (fakestrmqt.cpp) after StrmQt's WebRemoteServer.
TEMPLATE = app
TARGET = strmlight-tests
QT += core network testlib
QT -= gui
CONFIG += c++17 console testcase no_testcase_installs
CONFIG -= app_bundle

CONFIG += link_pkgconfig
PKGCONFIG += openssl opus

include(../app/strmqt/core/core.pri)
include(../app/strmqt/sync/sync.pri)
include(../app/strmqt/platform/platform.pri)

SOURCES += \
    main.cpp \
    testcert.cpp \
    fakeaudiohost.cpp \
    fakestrmqt.cpp \
    tst_discovery.cpp \
    tst_logic.cpp \
    tst_client.cpp \
    tst_onecode.cpp \
    tst_sync.cpp \
    tst_playtogether.cpp \
    tst_clock.cpp \
    tst_audioscheduler.cpp \
    tst_audiopacket.cpp \
    tst_flacframes.cpp \
    tst_audiodecoder.cpp \
    tst_chirp.cpp \
    tst_capture.cpp \
    tst_audiosubscribe.cpp \
    tst_strmqtaudio.cpp \
    tst_hostsound.cpp \
    tst_hostsettings.cpp \
    tst_remotenav.cpp

RESOURCES += vectors/vectors.qrc

HEADERS += \
    testcert.h \
    fakeaudiohost.h \
    fakestrmqt.h \
    javarandom.h \
    testutil.h \
    flacvectors.h
