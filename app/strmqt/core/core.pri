# StrmQt fork: the StrmQt protocol and decision logic. QtCore and QtNetwork
# only, so tests/ builds and tests it without Moonlight's GUI or streaming.
INCLUDEPATH += $$PWD

SOURCES += \
    $$PWD/audiodecoder.cpp \
    $$PWD/audiopacket.cpp \
    $$PWD/audiosubscribe.cpp \
    $$PWD/audioscheduler.cpp \
    $$PWD/certpin.cpp \
    $$PWD/discovery.cpp \
    $$PWD/firstrun.cpp \
    $$PWD/hostclock.cpp \
    $$PWD/idrwait.cpp \
    $$PWD/hostmove.cpp \
    $$PWD/hoststream.cpp \
    $$PWD/json.cpp \
    $$PWD/onecodepairing.cpp \
    $$PWD/pinnedhttp.cpp \
    $$PWD/playtogether.cpp \
    $$PWD/prefs.cpp \
    $$PWD/remotenav.cpp \
    $$PWD/serialexecutor.cpp \
    $$PWD/streampreset.cpp \
    $$PWD/hostsettings.cpp \
    $$PWD/hostsound.cpp \
    $$PWD/strmqtaudio.cpp \
    $$PWD/strmqtclient.cpp \
    $$PWD/sunshinevouch.cpp \
    $$PWD/syncsession.cpp \
    $$PWD/videohold.cpp \
    $$PWD/timeresponder.cpp

HEADERS += \
    $$PWD/audiodecoder.h \
    $$PWD/audiopacket.h \
    $$PWD/audiosubscribe.h \
    $$PWD/audioscheduler.h \
    $$PWD/backoff.h \
    $$PWD/certpin.h \
    $$PWD/discovery.h \
    $$PWD/remotenav.h \
    $$PWD/firstrun.h \
    $$PWD/hostclock.h \
    $$PWD/idrwait.h \
    $$PWD/hostmove.h \
    $$PWD/hoststream.h \
    $$PWD/json.h \
    $$PWD/onecodepairing.h \
    $$PWD/pinnedhttp.h \
    $$PWD/playtogether.h \
    $$PWD/prefs.h \
    $$PWD/serialexecutor.h \
    $$PWD/streampairer.h \
    $$PWD/streampreset.h \
    $$PWD/hostsettings.h \
    $$PWD/hostsound.h \
    $$PWD/strmqtaudio.h \
    $$PWD/strmqtclient.h \
    $$PWD/sunshinevouch.h \
    $$PWD/syncsession.h \
    $$PWD/timeresponder.h \
    $$PWD/videohold.h
