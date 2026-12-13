# StrmQt fork: Play together's clock and delay logic, ported from StrmLight
# for Android (synced-audio). QtCore only: no sockets, no GUI, no OS calls,
# so the browser build compiles it unchanged.
INCLUDEPATH += $$PWD

SOURCES += \
    $$PWD/capturehelpers.cpp \
    $$PWD/chirp.cpp \
    $$PWD/chirpschedule.cpp \
    $$PWD/clockestimate.cpp \
    $$PWD/delaymove.cpp \
    $$PWD/drifttrim.cpp \
    $$PWD/flacframes.cpp \
    $$PWD/glideplan.cpp \
    $$PWD/joingate.cpp \
    $$PWD/pictureglide.cpp \
    $$PWD/latencystats.cpp \
    $$PWD/mediaschedule.cpp \
    $$PWD/modeplayhead.cpp \
    $$PWD/modeswitch.cpp \
    $$PWD/planfloor.cpp \
    $$PWD/rebuildatd.cpp \
    $$PWD/routeoffset.cpp \
    $$PWD/synctunables.cpp \
    $$PWD/timestretch.cpp \
    $$PWD/timepacket.cpp

HEADERS += \
    $$PWD/capturehelpers.h \
    $$PWD/chirp.h \
    $$PWD/chirpschedule.h \
    $$PWD/clockestimate.h \
    $$PWD/delaymove.h \
    $$PWD/drifttrim.h \
    $$PWD/flacframes.h \
    $$PWD/glideplan.h \
    $$PWD/joingate.h \
    $$PWD/latencystats.h \
    $$PWD/mediaschedule.h \
    $$PWD/modeplayhead.h \
    $$PWD/modeswitch.h \
    $$PWD/monotonic.h \
    $$PWD/pictureglide.h \
    $$PWD/planfloor.h \
    $$PWD/rebuildatd.h \
    $$PWD/routeoffset.h \
    $$PWD/synctunables.h \
    $$PWD/timestretch.h \
    $$PWD/timepacket.h
