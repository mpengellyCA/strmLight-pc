# StrmQt fork: StrmLight's own code. The protocol and scheduling logic is
# QtCore/QtNetwork only, so tests/ builds it without the GUI.
include(core/core.pri)
include(sync/sync.pri)

SOURCES += \
    $$PWD/brand.cpp

HEADERS += \
    $$PWD/brand.h

RESOURCES += $$PWD/strmqt.qrc
