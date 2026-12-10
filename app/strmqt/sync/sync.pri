# StrmQt fork: Play together's clock and delay logic, ported from StrmLight
# for Android (synced-audio). QtCore only: no sockets, no GUI, no OS calls,
# so the browser build compiles it unchanged.
INCLUDEPATH += $$PWD

SOURCES += \
    $$PWD/timepacket.cpp

HEADERS += \
    $$PWD/monotonic.h \
    $$PWD/timepacket.h
