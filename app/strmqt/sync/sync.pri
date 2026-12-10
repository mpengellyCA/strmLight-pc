# StrmQt fork: Play together's clock and delay logic, ported from StrmLight
# for Android (synced-audio). QtCore only: no sockets, no GUI, no OS calls,
# so the browser build compiles it unchanged.
INCLUDEPATH += $$PWD

SOURCES += \
    $$PWD/clockestimate.cpp \
    $$PWD/delaymove.cpp \
    $$PWD/glideplan.cpp \
    $$PWD/joingate.cpp \
    $$PWD/latencystats.cpp \
    $$PWD/mediaschedule.cpp \
    $$PWD/planfloor.cpp \
    $$PWD/synctunables.cpp \
    $$PWD/timestretch.cpp \
    $$PWD/timepacket.cpp

HEADERS += \
    $$PWD/clockestimate.h \
    $$PWD/delaymove.h \
    $$PWD/glideplan.h \
    $$PWD/joingate.h \
    $$PWD/latencystats.h \
    $$PWD/mediaschedule.h \
    $$PWD/monotonic.h \
    $$PWD/planfloor.h \
    $$PWD/synctunables.h \
    $$PWD/timestretch.h \
    $$PWD/timepacket.h
