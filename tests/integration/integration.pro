# StrmQt fork: headless integration tests for the Linux wiring (PipeWire
# sink, synced audio renderer, video queue). Needs PipeWire's library and
# its pipewire and pw-link programs; the daemon it runs is private.
TEMPLATE = app
TARGET = strmlight-integration-tests
QT += core network testlib
QT -= gui
CONFIG += c++17 console testcase no_testcase_installs
CONFIG -= app_bundle

CONFIG += link_pkgconfig
PKGCONFIG += openssl opus libpipewire-0.3 sdl2

APP = $$PWD/../../app
include($$APP/strmqt/core/core.pri)
include($$APP/strmqt/sync/sync.pri)
include($$APP/strmqt/platform/platform.pri)

INCLUDEPATH += \
    $$PWD/.. \
    $$PWD/../../moonlight-common-c/moonlight-common-c/src \
    $$APP/streaming/audio/renderers \
    $$APP/streaming/video

DEFINES += HAVE_PIPEWIRE

SOURCES += \
    main.cpp \
    privatepipewire.cpp \
    fakelimelight.cpp \
    tst_pipewiresink.cpp \
    tst_playtogether_integration.cpp \
    tst_hostsound_integration.cpp \
    ../fakeaudiohost.cpp \
    ../testcert.cpp \
    ../fakestrmqt.cpp \
    $$APP/strmqt/platform/pipewiresink.cpp \
    $$APP/strmqt/platform/pipewireroute.cpp \
    $$APP/streaming/audio/renderers/syncedaudio.cpp \
    $$APP/streaming/video/syncvideo.cpp

HEADERS += \
    privatepipewire.h \
    fakelimelight.h \
    ../testcert.h \
    ../fakestrmqt.h \
    ../fakeaudiohost.h \
    $$APP/strmqt/platform/pipewiresink.h \
    $$APP/strmqt/platform/pipewireroute.h \
    $$APP/streaming/audio/renderers/syncedaudio.h \
    $$APP/streaming/video/syncvideo.h
